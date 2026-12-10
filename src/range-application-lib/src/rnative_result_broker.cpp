#include "rnative_result_broker.h"
#include "piezo_result_series.h"
#include "piezo_runtime_identity.h"
#include <rstructural_truss_arc_length.h>
#include <rstructural_truss_native_run.h>
#include <map>
#include <memory>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <vector>

#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStringList>
#include <QTemporaryDir>

#include <rml_file_header.h>
#include <rml_file_io.h>
#include <rml_file_utils.h>
#include <rml_model.h>
#include <rml_element_descriptor.h>

#if defined(RANGE_APPLICATION_TEST_HOOKS)
#include "rnative_result_broker_test_support.h"

namespace
{
std::mutex frameParseHookMutex;
RNativeResultBrokerTestSupport::FrameParseHook frameParseHook;

void notifyFrameParseHook(const QString &path, RNativeResultBrokerTestSupport::FrameParsePhase phase)
{
    RNativeResultBrokerTestSupport::FrameParseHook hook;
    {
        std::lock_guard<std::mutex> lock(frameParseHookMutex);
        hook = frameParseHook;
    }
    if (hook) hook(path, phase);
}
}

void RNativeResultBrokerTestSupport::setFrameParseHookForTesting(FrameParseHook hook)
{
    std::lock_guard<std::mutex> lock(frameParseHookMutex);
    frameParseHook = std::move(hook);
}
#endif

namespace
{

constexpr qint64 MaxManifestBytes = 16 * 1024 * 1024;
constexpr qint64 MaxFrameBytes = 256 * 1024 * 1024;
constexpr int MaxFrames = 10000;
constexpr qint64 MaxExpandedOriginBytes = 128 * 1024 * 1024;
// Allow meshes from the planar Gmsh backend (up to 220,000 nodes) while
// keeping the node maps bounded independently of the manifest byte limit.
constexpr uint MaxNodes = 250000;
constexpr int MaxPageSize = 200;
constexpr int MaxSnapshotChannels = 16;
constexpr qint64 MaxSnapshotBytes = 32 * 1024 * 1024;
constexpr qint64 MaxVerifiedModelBytes = MaxSnapshotBytes;
constexpr int MaxSnapshotValidatedFiles = 100000;
const QString ManifestName = QStringLiteral("native-result.manifest.json");
const QString ManifestApiVersion = QStringLiteral("range.native-results/v1");
const QString RequiredProofScope = QStringLiteral("solver-and-declared-controller-runtime/v1");
const QString OriginEncoding = QStringLiteral("range.native-origin-table/v1");

struct BrokerFailure
{
    QString code;
    QString message;
};

[[noreturn]] void fail(const QString &code, const QString &message)
{
    throw BrokerFailure{code, message};
}

QByteArray compactArray(const QJsonArray &array)
{
    return QJsonDocument(array).toJson(QJsonDocument::Compact);
}

QString digestBytes(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

bool isSha256(const QString &value)
{
    if (value.size() != 64) return false;
    for (const QChar character : value)
    {
        if (!((character >= QLatin1Char('0') && character <= QLatin1Char('9')) ||
              (character >= QLatin1Char('a') && character <= QLatin1Char('f'))))
        {
            return false;
        }
    }
    return true;
}

struct ValidatedFileHash
{
    QString sha256;
    QString canonicalPath;
    qint64 maximumBytes = 0;
};
using ValidatedHashLedger = QHash<QString, ValidatedFileHash>;
thread_local ValidatedHashLedger *snapshotHashLedger = nullptr;

// Explicit diagnostic opt-in: one bounded, path-free stderr record per query.
// Timings are inclusive (for example manifest validation contains hashing).
enum ProfilePhase { ProfileManifest, ProfileHash, ProfilePath, ProfileModelRead,
                    ProfileFrame, ProfileFinal, ProfileLedger, ProfileHashData, ProfilePhaseCount };
struct QueryProfile
{
    qint64 nanoseconds[ProfilePhaseCount] = {};
    qint64 calls[ProfilePhaseCount] = {};
    QElapsedTimer total;
};
thread_local QueryProfile *queryProfile = nullptr;
struct ProfileTimer
{
    QueryProfile *profile;
    ProfilePhase phase;
    QElapsedTimer timer;
    explicit ProfileTimer(ProfilePhase value) : profile(queryProfile), phase(value)
    { if (profile) timer.start(); }
    ~ProfileTimer()
    { if (profile) { profile->nanoseconds[phase] += timer.nsecsElapsed(); ++profile->calls[phase]; } }
};
struct QueryProfileGuard
{
    QueryProfile profile;
    QueryProfile *previous = queryProfile;
    bool enabled = qEnvironmentVariable("RANGE_NATIVE_RESULTS_PROFILE") == QLatin1String("1");
    QueryProfileGuard() { if (enabled) { profile.total.start(); queryProfile = &profile; } }
    ~QueryProfileGuard()
    {
        queryProfile = previous;
        if (!enabled) return;
        const QStringList names{QStringLiteral("manifest"), QStringLiteral("hash"), QStringLiteral("path"),
            QStringLiteral("modelRead"), QStringLiteral("frame"), QStringLiteral("final"),
            QStringLiteral("ledger"), QStringLiteral("hashData")};
        QJsonObject phases;
        for (int i = 0; i < ProfilePhaseCount; ++i)
            phases.insert(names[i], QJsonObject{{QStringLiteral("seconds"), double(profile.nanoseconds[i]) / 1.0e9},
                {QStringLiteral("calls"), double(profile.calls[i])}});
        const QByteArray bytes = QJsonDocument(QJsonObject{{QStringLiteral("nativeResultsProfile"), phases},
            {QStringLiteral("totalSeconds"), double(profile.total.nsecsElapsed()) / 1.0e9}}).toJson(QJsonDocument::Compact) + '\n';
        std::fwrite(bytes.constData(), 1, size_t(bytes.size()), stderr);
    }
};

struct SnapshotHashGuard
{
    ValidatedHashLedger *previous;
    explicit SnapshotHashGuard(ValidatedHashLedger *ledger) : previous(snapshotHashLedger)
    { snapshotHashLedger = ledger; }
    ~SnapshotHashGuard() { snapshotHashLedger = previous; }
};

void recordValidatedHash(const QString &path, const QString &sha256, qint64 maximumBytes)
{
    ProfileTimer timing(ProfileLedger);
    if (!snapshotHashLedger) return;
    const QFileInfo info(path);
    const QString absolutePath = QDir::cleanPath(info.absoluteFilePath());
    auto existing = snapshotHashLedger->find(absolutePath);
    if (existing != snapshotHashLedger->end())
    {
        if (existing->sha256 != sha256)
            fail(QStringLiteral("RESULT_CHANGED_DURING_READ"), QStringLiteral("A validated snapshot file changed during extraction."));
        existing->maximumBytes = std::min(maximumBytes, existing->maximumBytes);
        // Keep the INITIAL canonical identity. Every observation still hashes
        // the file; safeChildPath rejects links before MODEL reads and the
        // final ledger pass verifies every original canonical path again.
        return;
    }
    const QString canonicalPath = info.canonicalFilePath();
    if (info.isSymLink() || canonicalPath.isEmpty())
        fail(QStringLiteral("RESULT_CHANGED_DURING_READ"), QStringLiteral("A validated snapshot file changed its path identity."));
    if (snapshotHashLedger->size() >= MaxSnapshotValidatedFiles)
        fail(QStringLiteral("UNSUPPORTED_SIZE_LIMIT"), QStringLiteral("Snapshot ancestry exceeds the 100000 validated-file limit."));
    snapshotHashLedger->insert(absolutePath, {sha256, canonicalPath, maximumBytes});
}

QString hashFile(const QString &path, qint64 maximumBytes, const QString &code)
{
    ProfileTimer timing(ProfileHash);
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        fail(code, QStringLiteral("Could not read a published result file."));
    if (file.size() < 0 || file.size() > maximumBytes)
        fail(QStringLiteral("UNSUPPORTED_SIZE_LIMIT"),
             QStringLiteral("A result file exceeds the broker's explicit size limit."));

    QCryptographicHash hash(QCryptographicHash::Sha256);
    qint64 totalBytes = 0;
    QString sha256;
    {
        ProfileTimer dataTiming(ProfileHashData);
        while (!file.atEnd())
        {
            const QByteArray chunk = file.read(1024 * 1024);
            if (chunk.isEmpty() && file.error() != QFile::NoError)
                fail(code, QStringLiteral("Could not read a published result file."));
            totalBytes += chunk.size();
            if (totalBytes > maximumBytes)
                fail(QStringLiteral("UNSUPPORTED_SIZE_LIMIT"),
                     QStringLiteral("A result file grew beyond the broker's explicit size limit while being read."));
            hash.addData(chunk);
        }
        sha256 = QString::fromLatin1(hash.result().toHex());
    }
    recordValidatedHash(path, sha256, maximumBytes);
    return sha256;
}

void recheckValidatedFiles(const ValidatedHashLedger &ledger)
{
    SnapshotHashGuard suspend(nullptr);
    for(auto it=ledger.constBegin();it!=ledger.constEnd();++it){const QFileInfo info(it.key());
        if(info.isSymLink() || info.canonicalFilePath()!=it->canonicalPath ||
           hashFile(it.key(),it->maximumBytes,QStringLiteral("RESULT_CHANGED_DURING_READ"))!=it->sha256)
            fail(QStringLiteral("RESULT_CHANGED_DURING_READ"),QStringLiteral("A validated native result or ancestry artifact changed before the operation completed."));
    }
}

QString canonicalDirectory(const QString &path)
{
    const QFileInfo info(path);
    if (info.isSymLink() || !info.exists() || !info.isDir())
        fail(QStringLiteral("INVALID_RESULT_DIRECTORY"),
             QStringLiteral("The result directory must be an existing non-symbolic-link directory."));
    const QString canonical = info.canonicalFilePath();
    if (canonical.isEmpty())
        fail(QStringLiteral("INVALID_RESULT_DIRECTORY"),
             QStringLiteral("The result directory has no canonical path."));
    return QDir::cleanPath(canonical);
}

QString safeChildPath(const QString &canonicalRoot,
                      const QString &path,
                      const QString &code,
                      bool mustExist = true)
{
    ProfileTimer timing(ProfilePath);
    const QFileInfo info(path);
    if (info.isSymLink())
        fail(code, QStringLiteral("A result artifact cannot be a symbolic link."));
    if (mustExist && (!info.exists() || !info.isFile()))
        fail(code, QStringLiteral("A result artifact is missing or is not a regular file."));

    const QString parent = QFileInfo(info.absoluteFilePath()).absoluteDir().canonicalPath();
    if (parent.isEmpty() || QDir::cleanPath(parent) != canonicalRoot)
        fail(code, QStringLiteral("A result artifact must be a direct child of the canonical result directory."));
    return QDir(canonicalRoot).filePath(info.fileName());
}

void preflightVerifiedModelByteBudget(const QString &manifestPath,
                                     const QString &expectedManifestSha256)
{
    if (!isSha256(expectedManifestSha256))
        fail(QStringLiteral("INVALID_EXPECTED_SHA256"), QStringLiteral("expectedSha256 must be a lowercase SHA-256 digest."));

    const QFileInfo manifestInfo(manifestPath);
    if (manifestInfo.isSymLink() || QFileInfo(manifestInfo.absolutePath()).isSymLink() ||
        !manifestInfo.exists() || !manifestInfo.isFile() || manifestInfo.fileName() != ManifestName)
        fail(QStringLiteral("INVALID_MANIFEST_PATH"), QStringLiteral("The manifest must be the published regular native result manifest."));
    const QString root = manifestInfo.absoluteDir().canonicalPath();
    if (root.isEmpty())
        fail(QStringLiteral("INVALID_MANIFEST_PATH"), QStringLiteral("The manifest directory has no canonical path."));
    const QString checkedManifest = safeChildPath(QDir::cleanPath(root), manifestInfo.absoluteFilePath(),
        QStringLiteral("INVALID_MANIFEST_PATH"));

    QFile manifestFile(checkedManifest);
    if (!manifestFile.open(QIODevice::ReadOnly) || manifestFile.size() < 0 ||
        manifestFile.size() > MaxManifestBytes)
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The manifest is unreadable or exceeds 16 MiB."));
    const QByteArray bytes = manifestFile.read(MaxManifestBytes + 1);
    if (bytes.size() > MaxManifestBytes || !manifestFile.atEnd() || manifestFile.error() != QFile::NoError)
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The manifest exceeds 16 MiB while being read."));
    if (digestBytes(bytes) != expectedManifestSha256)
        fail(QStringLiteral("STALE_MANIFEST_SHA256"), QStringLiteral("The manifest bytes do not match expectedSha256."));
    recordValidatedHash(checkedManifest, expectedManifestSha256, MaxManifestBytes);

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The hash-bound manifest is not a JSON object."));
    const QJsonObject manifest = document.object();
    const QString analysisType = manifest.value(QStringLiteral("analysis")).toObject()
        .value(QStringLiteral("type")).toString();
    QStringList relativePaths;
    if (analysisType == QLatin1String("structural-dynamics"))
    {
        const QJsonArray frames = manifest.value(QStringLiteral("frames")).toArray();
        if (frames.isEmpty() || frames.size() > MaxFrames)
            fail(QStringLiteral("UNSUPPORTED_FRAME_LIMIT"),
                 QStringLiteral("Verified extraction requires 1 through 10000 persisted MODEL frames."));
        relativePaths.reserve(frames.size());
        for (const QJsonValue &value : frames)
        {
            if (!value.isObject() || !value.toObject().value(QStringLiteral("relativePath")).isString())
                fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("A transient frame has no bounded MODEL path."));
            relativePaths.append(value.toObject().value(QStringLiteral("relativePath")).toString());
        }
    }
    else if (analysisType == QLatin1String("static") || analysisType == QLatin1String("modal"))
    {
        const QJsonObject terminal = manifest.value(QStringLiteral("terminalModel")).toObject();
        if (!terminal.value(QStringLiteral("relativePath")).isString())
            fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The terminal MODEL path is missing."));
        relativePaths.append(terminal.value(QStringLiteral("relativePath")).toString());
    }
    else
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The manifest analysis type is unsupported."));

    qint64 aggregateBytes = 0;
    for (const QString &relativePath : relativePaths)
    {
        const QString modelPath = safeChildPath(root, QDir(root).filePath(relativePath),
            QStringLiteral("UNSAFE_RESULT_PATH"));
        const QFileInfo modelInfo(modelPath);
        const qint64 modelBytes = modelInfo.size();
        if (modelBytes <= 0 || modelBytes > MaxFrameBytes)
            fail(QStringLiteral("UNSUPPORTED_SIZE_LIMIT"),
                 QStringLiteral("A MODEL exceeds the broker's 256 MiB per-record limit."));
        if (modelBytes > MaxVerifiedModelBytes - aggregateBytes)
            fail(QStringLiteral("UNSUPPORTED_SIZE_LIMIT"),
                 QStringLiteral("Verified extraction exceeds the 32 MiB aggregate MODEL byte limit."));
        aggregateBytes += modelBytes;
    }
}

bool isBinaryModelPath(const QString &path)
{
    const QString extension = QFileInfo(path).suffix().toLower();
    if (extension == QLatin1String("rbm")) return true;
    if (extension == QLatin1String("ram")) return false;
    fail(QStringLiteral("UNSUPPORTED_NATIVE_FILE"),
         QStringLiteral("Native result artifacts must use .ram or .rbm."));
}

RFileHeader readHeader(const QString &path)
{
    const bool binary = isBinaryModelPath(path);
    if (binary)
    {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            fail(QStringLiteral("INVALID_NATIVE_FILE"), QStringLiteral("A native result artifact could not be opened."));
        const QByteArray fixedHeader = file.read(24);
        if (fixedHeader.size() != 24)
            fail(QStringLiteral("PARTIAL_NATIVE_FILE"), QStringLiteral("A native result artifact has an incomplete header."));
        const auto nativeInt = [&fixedHeader](int offset)
        {
            qint32 value = 0;
            std::memcpy(&value, fixedHeader.constData() + offset, sizeof(value));
            return value;
        };
        const qint32 major = nativeInt(0);
        const qint32 minor = nativeInt(4);
        const qint32 release = nativeInt(8);
        const qint32 fileType = nativeInt(16);
        const qint32 informationBytes = nativeInt(20);
        if (major < 0 || minor < 0 || release < 0 || fileType < R_FILE_TYPE_NONE ||
            fileType >= R_FILE_N_TYPES || informationBytes < 0 || informationBytes > 4096 ||
            qint64(informationBytes) > file.size() - 24)
            fail(QStringLiteral("PARTIAL_NATIVE_FILE"), QStringLiteral("A native result artifact has an invalid bounded header."));
        const QByteArray information = file.read(informationBytes);
        if (information.size() != informationBytes)
            fail(QStringLiteral("PARTIAL_NATIVE_FILE"), QStringLiteral("A native result artifact has an incomplete header."));
        return RFileHeader(RFileType(fileType), RVersion(uint(major), uint(minor), uint(release)),
                           QString::fromUtf8(information));
    }

    RFile file(path, binary ? RFile::BINARY : RFile::ASCII);
    const QIODevice::OpenMode mode = binary ? QIODevice::ReadOnly
                                            : QIODevice::ReadOnly | QIODevice::Text;
    if (!file.open(mode))
        fail(QStringLiteral("INVALID_NATIVE_FILE"), QStringLiteral("A native result artifact could not be opened."));
    RFileHeader header;
    try
    {
        if (binary) RFileIO::readBinary(file, header);
        else RFileIO::readAscii(file, header);
    }
    catch (...)
    {
        fail(QStringLiteral("PARTIAL_NATIVE_FILE"), QStringLiteral("A native result artifact has an incomplete header."));
    }
    return header;
}

QString resolveLinkTarget(const QString &canonicalRoot,
                          const QString &logicalPath,
                          const RFileHeader &header)
{
    if (header.getType() != R_FILE_TYPE_LINK)
        fail(QStringLiteral("LATEST_ARTIFACT_NOT_LINK"),
             QStringLiteral("The latest artifact must be the native logical LINK file."));
    const QString information = header.getInformation().trimmed();
    if (information.isEmpty())
        fail(QStringLiteral("INVALID_RESULT_LINK"), QStringLiteral("The latest LINK has no target."));
    QString targetName = information;
    if (targetName.size() >= 2 && targetName.front() == QLatin1Char('"') && targetName.back() == QLatin1Char('"'))
        targetName = targetName.mid(1, targetName.size() - 2);
    if (targetName.isEmpty() || QFileInfo(targetName).isAbsolute())
        fail(QStringLiteral("UNSAFE_RESULT_PATH"),
             QStringLiteral("The latest LINK target must be a relative path inside the result directory."));
    const QString resolved = QDir(QFileInfo(logicalPath).absolutePath()).filePath(targetName);
    return safeChildPath(canonicalRoot, resolved, QStringLiteral("UNSAFE_RESULT_PATH"));
}

struct Provenance
{
    QJsonObject json;
    QString jobId;
    QString inputPackageSha256;
    QString mode;
    QString sourceKind;
    bool controlEnabled = false;
    QString controllerId;
};

Provenance validateProvenance(const QJsonObject &value)
{
    const QString jobId = value.value(QStringLiteral("jobId")).toString();
    const QString inputSnapshotSha256 = value.value(QStringLiteral("inputSnapshotSha256")).toString();
    const QString inputPackageSha256 = value.value(QStringLiteral("inputPackageSha256")).toString();
    const QString proofScope = value.value(QStringLiteral("proofScope")).toString();
    const QJsonObject sourceRuntimeStamp = value.value(QStringLiteral("sourceRuntimeStamp")).toObject();
    const QJsonObject sourceSnapshotRef = value.value(QStringLiteral("sourceSnapshotRef")).toObject();
    const QJsonObject runtime = value.value(QStringLiteral("runtime")).toObject();
    const QJsonObject control = value.value(QStringLiteral("control")).toObject();
    const bool controlEnabled = control.value(QStringLiteral("enabled")).toBool(false);
    const QString controllerId = control.value(QStringLiteral("controllerId")).toString();
    const QString controllerVersionSha256 = control.value(QStringLiteral("controllerVersionSha256")).toString();

    if (jobId.isEmpty() || jobId.size() > 256 || jobId.trimmed() != jobId ||
        sourceRuntimeStamp.isEmpty() || sourceSnapshotRef.isEmpty() ||
        !isSha256(inputSnapshotSha256) || !isSha256(inputPackageSha256) ||
        proofScope != RequiredProofScope ||
        !isSha256(runtime.value(QStringLiteral("fingerprintSha256")).toString()) ||
        runtime.value(QStringLiteral("scope")).toString().isEmpty() ||
        control.isEmpty() || !control.value(QStringLiteral("enabled")).isBool() ||
        !control.value(QStringLiteral("controllerId")).isString() ||
        !control.value(QStringLiteral("controllerVersionSha256")).isString())
    {
        fail(QStringLiteral("INVALID_PROVENANCE"),
             QStringLiteral("Required source, input, runtime, control, or proof-scope provenance is missing or invalid."));
    }
    if (controlEnabled)
    {
        if (controllerId.isEmpty() || controllerId.size() > 128 ||
            !isSha256(controllerVersionSha256))
            fail(QStringLiteral("INVALID_PROVENANCE"),
                 QStringLiteral("Enabled control requires a controller ID and version fingerprint."));
    }
    else if (!controllerId.isEmpty() || !controllerVersionSha256.isEmpty())
    {
        fail(QStringLiteral("INVALID_PROVENANCE"),
             QStringLiteral("Disabled control must not claim a controller identity."));
    }

    const QString mode = controlEnabled ? QStringLiteral("active") : QStringLiteral("passive");
    return Provenance{value, jobId, inputPackageSha256, mode,
                      controlEnabled ? QStringLiteral("native-active-fe")
                                     : QStringLiteral("native-passive-fe"),
                      controlEnabled, controllerId};
}

QJsonArray idsToJson(const QVector<uint> &ids)
{
    QJsonArray array;
    for (uint id : ids) array.append(double(id));
    return array;
}

QString physicalMapSha256(const QJsonArray &ids)
{
    return digestBytes(compactArray(ids));
}

struct FieldDefinition
{
    RVariableType type;
    const char *id;
    const char *quantity;
    bool angular;
};

const std::vector<FieldDefinition> &fieldDefinitions()
{
    static const std::vector<FieldDefinition> values{
        {R_VARIABLE_DISPLACEMENT, "var-displacement", "displacement", false},
        {R_VARIABLE_VELOCITY, "var-velocity", "velocity", false},
        {R_VARIABLE_ACCELERATION, "var-acceleration", "acceleration", false},
        {R_VARIABLE_ROTATION, "var-rotation", "rotation", true},
        {R_VARIABLE_ANGULAR_VELOCITY, "var-angular_velocity", "angularVelocity", true},
        {R_VARIABLE_ANGULAR_ACCELERATION, "var-angular_acceleration", "angularAcceleration", true}
    };
    return values;
}

QSet<uint> computableStressElements(const RModel &model)
{
    QSet<uint> computable;
    QList<RMaterialProperty::Type> requiredProperties;
    for (uint property = 0; property < RMaterialProperty::nTypes; ++property)
        if (R_PROBLEM_STRESS & RMaterialProperty::getProblemTypeMask(RMaterialProperty::Type(property)))
            requiredProperties.append(RMaterialProperty::Type(property));
    for (uint groupIndex = 0; groupIndex < model.getNElementGroups(); ++groupIndex)
    {
        const RElementGroup *group = model.getElementGroupPtr(groupIndex);
        bool active = group->getMaterial().hasProperties(requiredProperties);
        for (uint boundary = 0; !active && boundary < group->getNBoundaryConditions(); ++boundary)
            active = (R_PROBLEM_STRESS & RBoundaryCondition::getProblemTypeMask(group->getBoundaryCondition(boundary).getType())) != 0;
        if (!active) continue;
        for (uint local = 0; local < group->size(); ++local)
        {
            if (group->get(local) >= model.getNElements())
                fail(QStringLiteral("INVALID_ROTATION_NODE_MAPPING"), QStringLiteral("A structural group references an unavailable element."));
            computable.insert(group->get(local));
        }
    }
    return computable;
}

QVector<uint> translationNodePhysicalIds(const RModel &model, const QSet<uint> &computable)
{
    QSet<uint> positions;
    for (uint index = 0; index < model.getNElements(); ++index)
    {
        if (!computable.contains(index)) continue;
        const RElement &element = model.getElement(index);
        const RElementDescriptor &descriptor = RElementDescriptor::get(element.getType());
        if (!descriptor.hasDof(RDofType::UX) || !descriptor.hasDof(RDofType::UY) ||
            !descriptor.hasDof(RDofType::UZ))
            continue;
        if (element.size() != descriptor.getNNodes())
            fail(QStringLiteral("INVALID_TRANSLATION_NODE_MAPPING"), QStringLiteral("A structural element has an invalid node count."));
        for (uint local = 0; local < element.size(); ++local)
        {
            const uint position = element.getNodeId(local);
            if (position >= model.getNNodes())
                fail(QStringLiteral("INVALID_TRANSLATION_NODE_MAPPING"), QStringLiteral("A structural element references an unavailable node."));
            positions.insert(position);
        }
    }
    QVector<uint> ids;
    for (uint position = 0; position < model.getNNodes(); ++position)
        if (positions.contains(position)) ids.append(model.getNode(position).getPhysicalId());
    return ids;
}

QVector<uint> rotationNodePhysicalIds(const RModel &model, const QSet<uint> &computable)
{
    QSet<uint> positions;
    for (uint index = 0; index < model.getNElements(); ++index)
    {
        const RElement &element = model.getElement(index);
        if (!computable.contains(index)) continue;
        if (element.getType() != R_ELEMENT_BEAM1 && element.getType() != R_ELEMENT_BEAM2) continue;
        const RElementDescriptor &descriptor = RElementDescriptor::get(element.getType());
        if (!descriptor.hasDof(RDofType::RX) || !descriptor.hasDof(RDofType::RY) || !descriptor.hasDof(RDofType::RZ)) continue;
        if (element.size() != (element.getType() == R_ELEMENT_BEAM1 ? 2U : 3U))
            fail(QStringLiteral("INVALID_ROTATION_NODE_MAPPING"), QStringLiteral("A beam has an invalid node count."));
        for (uint local = 0; local < element.size(); ++local)
        {
            const uint position = element.getNodeId(local);
            if (position >= model.getNNodes())
                fail(QStringLiteral("INVALID_ROTATION_NODE_MAPPING"), QStringLiteral("A beam references an unavailable node."));
            positions.insert(position);
        }
    }
    QVector<uint> ids;
    // Beam nodes carry all three physical rotations, including constrained
    // rotations. Truss-only nodes have no rotational DOFs; their scattered
    // zero values are not measurements.
    for (uint position = 0; position < model.getNNodes(); ++position)
        if (positions.contains(position)) ids.append(model.getNode(position).getPhysicalId());
    return ids;
}

QVector<uint> idsFromJson(const QJsonArray &ids)
{
    QVector<uint> result;
    result.reserve(ids.size());
    for (const QJsonValue &value : ids) result.append(uint(value.toDouble()));
    return result;
}

QVector<uint> physicalNodeIds(const RModel &model)
{
    if (model.getNNodes() == 0 || model.getNNodes() > MaxNodes)
        fail(QStringLiteral("UNSUPPORTED_NODE_LIMIT"),
             QStringLiteral("A result model must contain between 1 and %1 nodes.").arg(MaxNodes));

    QVector<uint> ids;
    ids.reserve(int(model.getNNodes()));
    QSet<uint> seen;
    for (uint position = 0; position < model.getNNodes(); ++position)
    {
        const uint id = model.getNode(position).getPhysicalId();
        if (id == 0 || seen.contains(id))
            fail(QStringLiteral("INVALID_NODE_MAPPING"),
                 QStringLiteral("Result node physical identifiers must be nonzero and unique."));
        ids.append(id);
        seen.insert(id);
    }
    return ids;
}

QSet<QString> inspectSupportedVariables(const RModel &model, bool beamModel)
{
    QSet<QString> valid;
    const uint nodeCount = model.getNNodes();
    QHash<int, int> counts;
    for (uint index = 0; index < model.getNVariables(); ++index)
        ++counts[int(model.getVariable(index).getType())];

    for (const FieldDefinition &field : fieldDefinitions())
    {
        if (field.angular && !beamModel) continue;
        const uint position = model.findVariable(field.type);
        const QString id = QString::fromLatin1(field.id);
        if (position == RConstants::eod)
            continue;
        if (counts.value(int(field.type)) != 1)
            fail(QStringLiteral("INVALID_RESULT_FIELD"),
                 QStringLiteral("A supported nodal field is duplicated in a native MODEL."));

        const RVariable &variable = model.getVariable(position);
        const QString enumUnits = RVariable::getUnits(field.type);
        if (variable.getApplyType() != R_VARIABLE_APPLY_NODE ||
            variable.getNVectors() != 3 || variable.getNValues() != nodeCount ||
            enumUnits.isEmpty() || variable.getUnits() != enumUnits)
        {
            fail(QStringLiteral("INVALID_RESULT_FIELD"),
                 QStringLiteral("A supported nodal field has invalid dimensions, apply type, or enum units."));
        }
        for (uint component = 0; component < 3; ++component)
        {
            for (uint node = 0; node < nodeCount; ++node)
            {
                if (!std::isfinite(variable.getValue(component, node)))
                    fail(QStringLiteral("NONFINITE_RESULT_FIELD"),
                         QStringLiteral("A supported nodal field contains a non-finite value."));
            }
        }
        valid.insert(id);
    }

    return valid;
}

bool closeTime(double a, double b)
{
    return std::fabs(a - b) <= 1.0e-10 * std::max(1.0, std::max(std::fabs(a), std::fabs(b)));
}

// A provider cache exists only inside one public owner-thread operation.
// Nested ancestry validation borrows that scope; no provider survives a query.
struct NativeReaderScope;
thread_local NativeReaderScope *nativeReaders=nullptr;
struct NativeReaderScope
{
    NativeReaderScope *previous=nativeReaders;
    std::map<QString,std::unique_ptr<PiezoResultSeries::Reader>> readers;
    NativeReaderScope(){nativeReaders=this;}
    ~NativeReaderScope(){nativeReaders=previous;}
};
std::shared_ptr<const PiezoResultSeries::Frame> certifyPiezo(const RModel &model)
{
    if(!nativeReaders)fail(QStringLiteral("INVALID_ACCEPTED_CHECKPOINT"),QStringLiteral("Native result certification has no owner-thread query scope."));
    const auto &p=model.getProblemSetup();const bool axial=p.getStructuralPiezoAxialSetup().enabled;
    const QString source=axial?p.getStructuralPiezoAxialSetup().computeSourceFingerprint(model):p.getStructuralPiezoLayeredSetup().computeSourceFingerprint(model);
    const auto key=(axial?QStringLiteral("axial:"):QStringLiteral("layered:"))+source;
    auto &reader=nativeReaders->readers[key];if(!reader)reader=std::make_unique<PiezoResultSeries::Reader>(model);
    return reader->certifyAcceptedModel(model);
}
QJsonObject piezoIdentity(const PiezoResultSeries::Frame &f)
{
    return {{"family",f.family},{"sourceFingerprint",f.sourceFingerprint},{"configurationIdentity",f.configurationIdentity},
            {"backendIdentity",f.backendIdentity},{"backendControlSha256",f.backendControlSha256},
            {"targetSteps",double(f.targetSteps)},{"dtS",f.dtS},{"initialTimeS",f.initialTimeS},
            {"identityScope","compatibility-not-authentication"},{"electricalWorkSource",f.electricalWorkSource}};
}
QJsonArray piezoChannels(const PiezoResultSeries::Frame &f)
{
    QJsonArray result;
    for(const auto &signal:f.channels){QString variable;
        for(const auto &field:fieldDefinitions())if(signal.quantity==QLatin1String(field.quantity))variable=QString::fromLatin1(field.id);
        if(variable.isEmpty())variable="native-"+signal.quantity;
        result.append(QJsonObject{{"channelId",signal.channelId},{"variableId",variable},{"quantity",signal.quantity},{"axis",signal.axis},
            {"unit",signal.unit},{"nodeTarget",signal.nodeTarget},{"nodePhysicalId",double(signal.physicalNodeId)},
            {"portId",signal.portId},{"actionRecord",signal.actionRecord}});
    }
    return result;
}

QJsonObject acceptedCoverage(const QJsonArray &frames)
{
    bool continuous=true;for(qsizetype i=1;i<frames.size();++i)if(frames[i].toObject().value("recordNo").toInt()!=frames[i-1].toObject().value("recordNo").toInt()+1)continuous=false;
    return {{"coverage","exact selected certified accepted records; no interpolation or claim of complete FE history"},{"sampledCoverage",true},{"continuousBetweenSelectedRecords",continuous}};
}

struct ModelInfo
{
    QString analysisType;
    int modeIndex = -1;
    int recordNo = -1;
    double timeS = 0.0;
    QString sha256;
    QString meshFingerprint;
    QVector<uint> nodeIds;
    QString nodeMapSha256;
    QSet<QString> variables;
    bool beamModel = false;
    QVector<uint> translationNodeIds;
    QVector<uint> rotationNodeIds;
    std::shared_ptr<const PiezoResultSeries::Frame> piezo;
    bool nativeMixed=false;
};

QString readNativeModelSnapshot(const QString &path, const QString &expectedFileSha, RModel &model)
{
    QFile sourceFile(path);
    if (!sourceFile.open(QIODevice::ReadOnly))
        fail(QStringLiteral("INVALID_NATIVE_FILE"), QStringLiteral("A native MODEL frame could not be opened."));
    const qint64 sourceSize = sourceFile.size();
    if (sourceSize <= 0 || sourceSize > MaxFrameBytes)
        fail(QStringLiteral("UNSUPPORTED_FRAME_SIZE"),
             QStringLiteral("A native MODEL frame exceeds the 256 MiB broker limit."));

    QTemporaryDir snapshotDirectory;
    if (!snapshotDirectory.isValid())
        fail(QStringLiteral("FRAME_SNAPSHOT_UNAVAILABLE"),
             QStringLiteral("A private immutable snapshot for the native MODEL frame could not be created."));
    const QString suffix = QFileInfo(path).suffix();
    const QString snapshotPath = QDir(snapshotDirectory.path()).filePath(
        QStringLiteral("verified-frame.") + suffix);
    QFile snapshotFile(snapshotPath);
    if (!snapshotFile.open(QIODevice::WriteOnly | QIODevice::Truncate))
        fail(QStringLiteral("FRAME_SNAPSHOT_UNAVAILABLE"),
             QStringLiteral("A private snapshot file for the native MODEL frame could not be created."));

    QCryptographicHash snapshotHash(QCryptographicHash::Sha256);
    qint64 copiedBytes = 0;
    while (!sourceFile.atEnd())
    {
        const QByteArray chunk = sourceFile.read(1024 * 1024);
        if (chunk.isEmpty())
        {
            if (sourceFile.error() != QFile::NoError)
                fail(QStringLiteral("INVALID_NATIVE_FILE"),
                     QStringLiteral("A native MODEL frame could not be read completely."));
            break;
        }
        copiedBytes += chunk.size();
        if (copiedBytes > MaxFrameBytes)
            fail(QStringLiteral("UNSUPPORTED_FRAME_SIZE"),
                 QStringLiteral("A native MODEL frame grew beyond the 256 MiB broker limit while being captured."));
        if (snapshotFile.write(chunk) != chunk.size())
            fail(QStringLiteral("FRAME_SNAPSHOT_UNAVAILABLE"),
                 QStringLiteral("A private native MODEL snapshot could not be written completely."));
        snapshotHash.addData(chunk);
    }
    if (sourceFile.error() != QFile::NoError || copiedBytes != sourceSize)
        fail(QStringLiteral("RESULT_CHANGED_DURING_READ"),
             QStringLiteral("A native MODEL frame changed size while its byte snapshot was captured."));
    sourceFile.close();
    if (!snapshotFile.flush() || snapshotFile.size() != copiedBytes)
        fail(QStringLiteral("FRAME_SNAPSHOT_UNAVAILABLE"),
             QStringLiteral("The private native MODEL snapshot is incomplete."));
    snapshotFile.close();

    const QString beforeSha = QString::fromLatin1(snapshotHash.result().toHex());
    if (!expectedFileSha.isEmpty() && beforeSha != expectedFileSha)
        fail(QStringLiteral("RESULT_FRAME_TAMPERED"), QStringLiteral("A MODEL frame no longer matches its published SHA-256."));
    recordValidatedHash(path, beforeSha, MaxFrameBytes);
    if (!snapshotFile.open(QIODevice::ReadOnly))
        fail(QStringLiteral("FRAME_SNAPSHOT_UNAVAILABLE"),
             QStringLiteral("The private native MODEL snapshot could not be reopened for parsing."));
    const RFileHeader header = readHeader(snapshotPath);
    if (header.getType() != R_FILE_TYPE_MODEL)
        fail(QStringLiteral("NUMBERED_RECORD_NOT_MODEL"),
             QStringLiteral("Every numbered result record must be a raw MODEL, never a LINK."));

    try
    {
        ProfileTimer timing(ProfileModelRead);
        #if defined(RANGE_APPLICATION_TEST_HOOKS)
        notifyFrameParseHook(path, RNativeResultBrokerTestSupport::FrameParsePhase::BeforeParse);
        #endif
        model.readFromVerifiedFile(snapshotPath, snapshotFile);
        #if defined(RANGE_APPLICATION_TEST_HOOKS)
        notifyFrameParseHook(path, RNativeResultBrokerTestSupport::FrameParsePhase::AfterParse);
        #endif
    }
    catch (...)
    {
        fail(QStringLiteral("PARTIAL_NATIVE_FILE"),
             QStringLiteral("A numbered native MODEL is partial or malformed."));
    }
    if (hashFile(path, MaxFrameBytes, QStringLiteral("INVALID_NATIVE_FILE")) != beforeSha)
        fail(QStringLiteral("RESULT_CHANGED_DURING_READ"),
             QStringLiteral("A native MODEL changed while the broker was reading it."));
    return beforeSha;
}

ModelInfo inspectModel(const QString &path,
                       int expectedRecordNo,
                       const Provenance &provenance,
                       bool verifyPersistedFrame,
                       RModel *parsedModel = nullptr,
                       const QString &expectedFileSha = QString())
{
    RModel temporaryModel;
    RModel &model = parsedModel ? *parsedModel : temporaryModel;
    const QString beforeSha = readNativeModelSnapshot(path, expectedFileSha, model);
    if (model.getProblemSetup().getStructuralStaticContinuationSetup().enabled)
        fail(QStringLiteral("UNSUPPORTED_ANALYSIS_MODE"),
             QStringLiteral("Static continuation requires its dedicated result manifest."));
    const RProblemTypeMask taskTypes = model.getProblemTaskTree().getProblemTypeMask();
    const RStructuralDynamicsSetup &dynamics = model.getProblemSetup().getStructuralDynamicsSetup();
    const RStructuralControlSetup &control = model.getProblemSetup().getStructuralControlSetup();
    ModelInfo info;info.sha256=beforeSha;info.nodeIds=physicalNodeIds(model);info.nodeMapSha256=physicalMapSha256(idsToJson(info.nodeIds));
    const auto &setup=model.getProblemSetup();
    const bool nativePiezo=setup.getStructuralPiezoAxialSetup().enabled || setup.getStructuralPiezoLayeredSetup().enabled;
    info.nativeMixed=setup.getStructuralTrussDynamicsSetup().enabled && !nativePiezo;
    try {
        control.validate();
        if(nativePiezo){
            info.piezo=certifyPiezo(model);const auto &f=*info.piezo;const bool active=f.controlKind!=QLatin1String("none");
            if(control.enabled || active!=provenance.controlEnabled ||
               (active && (provenance.controllerId!=QStringLiteral("internal-native-piezo/")+f.controlKind ||
                 provenance.json.value(QStringLiteral("control")).toObject().value(QStringLiteral("controllerVersionSha256")).toString()!=f.backendControlSha256)))
                fail(QStringLiteral("CONTROL_PROVENANCE_MISMATCH"),QStringLiteral("The actual internal piezo controller and backend identity disagree with frozen provenance."));
            QSet<uint> translations,rotations;
            for(const auto &signal:f.channels)if(signal.physicalNodeId){
                bool angular=false;for(const auto &field:fieldDefinitions())if(signal.quantity==QLatin1String(field.quantity)){info.variables.insert(QString::fromLatin1(field.id));angular=field.angular;break;}
                (angular?rotations:translations).insert(signal.physicalNodeId);
            }
            for(uint id:info.nodeIds){if(translations.contains(id))info.translationNodeIds.append(id);if(rotations.contains(id))info.rotationNodeIds.append(id);}
        }else {
            if(control.enabled!=provenance.controlEnabled || (control.enabled && control.controllerId!=provenance.controllerId))
                fail(QStringLiteral("CONTROL_PROVENANCE_MISMATCH"),QStringLiteral("The MODEL control setup disagrees with caller-declared control provenance."));
            if(info.nativeMixed){
                const auto certificate=rPiezoRuntimeCertify(model,true);info.meshFingerprint=certificate.sourceFingerprint;
                const auto &ids=setup.getStructuralTrussDynamicsRestartData().orderedPhysicalNodeIds;
                for(uint id:info.nodeIds)if(std::find(ids.begin(),ids.end(),id)!=ids.end())info.translationNodeIds.append(id);
                info.variables={QStringLiteral("var-displacement"),QStringLiteral("var-velocity"),QStringLiteral("var-acceleration")};
            }else {const QSet<uint> computable=computableStressElements(model);info.translationNodeIds=translationNodePhysicalIds(model,computable);info.rotationNodeIds=rotationNodePhysicalIds(model,computable);}
        }
    }catch(const RError &error){fail(QStringLiteral("INVALID_ACCEPTED_CHECKPOINT"),error.getMessage());}
     catch(const std::exception &error){fail(QStringLiteral("INVALID_ACCEPTED_CHECKPOINT"),QString::fromUtf8(error.what()));}
    info.beamModel=!info.rotationNodeIds.isEmpty();

    if (taskTypes == R_PROBLEM_STRESS && dynamics.getEnabled())
    {
        try { dynamics.validate(); }
        catch (...) { fail(QStringLiteral("INVALID_TRANSIENT_METADATA"),
                           QStringLiteral("The native MODEL has invalid structural-dynamics settings.")); }
        if (!model.getTimeSolver().getEnabled() || model.getTimeSolver().getNTimeSteps() == 0 ||
            model.getTimeSolver().getCurrentTimeStep() >= model.getTimeSolver().getNTimeSteps())
            fail(QStringLiteral("INVALID_TRANSIENT_METADATA"),
                 QStringLiteral("A dynamics result must persist an actual accepted time and step."));
        const uint step = model.getTimeSolver().getCurrentTimeStep();
        if (step >= uint(std::numeric_limits<int>::max()) || int(step + 1) != expectedRecordNo)
            fail(QStringLiteral("RECORD_STEP_MISMATCH"),
                 QStringLiteral("A numbered MODEL record does not match its persisted accepted step."));
        info.timeS = model.getTimeSolver().getCurrentTime();
        if (!std::isfinite(info.timeS))
            fail(QStringLiteral("INVALID_TRANSIENT_METADATA"),
                 QStringLiteral("A dynamics frame has no finite persisted simulation time."));

        if (verifyPersistedFrame)
        {
            if(info.piezo){const auto &f=*info.piezo;
                if(f.completedFE!=uint(expectedRecordNo) || !closeTime(f.timeS,info.timeS) || !closeTime(f.dtS,dynamics.getTimeStep()))
                    fail(QStringLiteral("INVALID_ACCEPTED_CHECKPOINT"),QStringLiteral("The complete piezo runtime differs from this persisted record sequence, time or step."));
                info.timeS=f.timeS;info.meshFingerprint=f.sourceFingerprint;
            }else if(info.nativeMixed){const auto certificate=rPiezoRuntimeCertify(model,true);
                if(!certificate.available || certificate.completedSteps!=uint(expectedRecordNo) || !closeTime(certificate.time,info.timeS) || !closeTime(certificate.fixedTimeStep,dynamics.getTimeStep()))
                    fail(QStringLiteral("INVALID_ACCEPTED_CHECKPOINT"),QStringLiteral("The complete mixed runtime differs from this persisted record sequence, time or step."));
                info.timeS=certificate.time;
            }else {
            const RStructuralDynamicsRestartData &checkpoint =
                model.getProblemSetup().getStructuralDynamicsRestartData();
            try { checkpoint.validate(); }
            catch (...) { fail(QStringLiteral("INVALID_ACCEPTED_CHECKPOINT"),
                               QStringLiteral("A dynamics MODEL does not contain a valid persisted accepted checkpoint.")); }
            if (!checkpoint.available || checkpoint.completedSteps != uint(expectedRecordNo) ||
                checkpoint.meshNodeCount != model.getNNodes() ||
                checkpoint.meshElementCount != model.getNElements() ||
                checkpoint.meshFingerprint != RStructuralDynamicsRestartData::computeMeshFingerprint(model) ||
                !closeTime(checkpoint.time, info.timeS) ||
                !closeTime(checkpoint.fixedTimeStep, dynamics.getTimeStep()) ||
                checkpoint.controlAvailable != control.enabled)
            {
                fail(QStringLiteral("INVALID_ACCEPTED_CHECKPOINT"),
                     QStringLiteral("A dynamics MODEL lacks checkpoint metadata for this persisted accepted step."));
            }
            // The accepted checkpoint is the persisted solver time source. The
            // RTimeSolver array is used only as a consistency check above.
            info.timeS = checkpoint.time;
            info.meshFingerprint = checkpoint.meshFingerprint;
            }
        }
        info.analysisType = QStringLiteral("structural-dynamics");
        info.recordNo = expectedRecordNo;
        if(!info.piezo && !info.nativeMixed)info.variables = inspectSupportedVariables(model, info.beamModel);
        if (!info.variables.contains(QStringLiteral("var-displacement")))
            fail(QStringLiteral("MISSING_REQUIRED_FIELD"),
                 QStringLiteral("A structural dynamics frame must persist nodal displacement values."));
    }
    else if (taskTypes == R_PROBLEM_STRESS_MODAL && !dynamics.getEnabled())
    {
        const uint modeIndex = model.getProblemSetup().getModalSetup().getMode();
        if (modeIndex >= uint(std::numeric_limits<int>::max()) || int(modeIndex + 1) != expectedRecordNo)
            fail(QStringLiteral("RECORD_STEP_MISMATCH"),
                 QStringLiteral("The modal MODEL record does not match its persisted mode index."));
        info.analysisType = QStringLiteral("modal");
        info.modeIndex = int(modeIndex);
        info.recordNo = expectedRecordNo;
        info.variables = inspectSupportedVariables(model, info.beamModel);
    }
    else if (taskTypes == R_PROBLEM_STRESS && !dynamics.getEnabled() &&
             !model.getTimeSolver().getEnabled())
    {
        if (expectedRecordNo != 0)
            fail(QStringLiteral("RECORD_STEP_MISMATCH"),
                 QStringLiteral("A static MODEL must use native record number zero."));
        info.analysisType = QStringLiteral("static");
        info.recordNo = 0;
        info.variables = inspectSupportedVariables(model, info.beamModel);
    }
    else
    {
        fail(QStringLiteral("UNSUPPORTED_ANALYSIS_MODE"),
             QStringLiteral("Only stress static, stress modal, and persisted stress structural-dynamics results are supported."));
    }
    if(hashFile(path,MaxFrameBytes,QStringLiteral("INVALID_NATIVE_FILE"))!=beforeSha)
        fail(QStringLiteral("RESULT_CHANGED_DURING_READ"),QStringLiteral("A native MODEL changed during source and accepted-state certification."));
    return info;
}

struct NumberedFile
{
    int recordNo = -1;
    QString path;
    QString relativePath;
};

QVector<NumberedFile> enumerateNumberedModels(const QString &canonicalRoot,
                                             const QString &logicalPath,
                                             const QString &terminalPath)
{
    const QString extension = QFileInfo(logicalPath).suffix().toLower();
    QString logicalBase = RFileUtils::getFileNameWithOutTimeStep(QFileInfo(logicalPath).fileName(), 5);
    static const QRegularExpression directRecord(QStringLiteral("^(.*)-(\\d{5,10})\\.(ram|rbm)$"));
    const QRegularExpressionMatch directMatch = directRecord.match(QFileInfo(logicalPath).fileName());
    if (directMatch.hasMatch()) logicalBase = directMatch.captured(1) + QLatin1Char('.') + directMatch.captured(3);
    const int dot = logicalBase.lastIndexOf(QLatin1Char('.'));
    const QString stem = dot < 0 ? logicalBase : logicalBase.left(dot);
    const QString expression = QLatin1Char('^') + QRegularExpression::escape(stem) +
        QStringLiteral("-(\\d{5,10})\\.") + QRegularExpression::escape(extension) + QLatin1Char('$');
    const QRegularExpression pattern(expression);
    if (!pattern.isValid())
        fail(QStringLiteral("INVALID_RESULT_NAME"), QStringLiteral("The latest artifact name is invalid."));

    QVector<NumberedFile> files;
    const QDir dir(canonicalRoot);
    const QStringList names = dir.entryList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
    for (const QString &name : names)
    {
        const QRegularExpressionMatch match = pattern.match(name);
        if (!match.hasMatch()) continue;
        bool parsed = false;
        const int recordNo = match.captured(1).toInt(&parsed);
        if (!parsed || recordNo < 0 || recordNo > 1000000)
            fail(QStringLiteral("INVALID_RECORD_NAME"), QStringLiteral("A numbered native MODEL filename is invalid."));
        const QString path = safeChildPath(canonicalRoot, dir.filePath(name),
                                           QStringLiteral("UNSAFE_RESULT_PATH"));
        files.append(NumberedFile{recordNo, path, name});
    }
    std::sort(files.begin(), files.end(), [](const NumberedFile &left, const NumberedFile &right)
    {
        return left.recordNo < right.recordNo;
    });
    if (files.isEmpty())
        fail(QStringLiteral("NO_NUMBERED_MODEL_RECORDS"),
             QStringLiteral("No actual numbered MODEL records were found for the latest LINK."));
    if (files.size() > MaxFrames)
        fail(QStringLiteral("UNSUPPORTED_FRAME_LIMIT"),
             QStringLiteral("A result contains more than 10000 numbered MODEL frames."));
    if (files.back().path != terminalPath)
        fail(QStringLiteral("STALE_NUMBERED_RECORD"),
             QStringLiteral("The latest LINK does not target the highest numbered native MODEL record."));
    return files;
}

QString artifactIdFor(const Provenance &provenance)
{
    const QByteArray seed = provenance.jobId.toUtf8() + '\n' + provenance.mode.toUtf8() + '\n' +
                            provenance.inputPackageSha256.toLatin1();
    return QStringLiteral("artifact-") + digestBytes(seed).left(32);
}

QStringList sortedVariableIds(const QSet<QString> &values)
{
    QStringList sorted = values.values();
    std::sort(sorted.begin(), sorted.end());
    return sorted;
}

struct Channel
{
    QString id;
    QString variableId;
    QString quantity;
    QString axis;
    QString unit;
    QString nodeTarget = QStringLiteral("persistent-node-physical-id");
};

bool hasControlWorkChannel(const QJsonObject &manifest)
{
    return !manifest.contains("nativeAcceptedChannels") && manifest.value(QStringLiteral("analysis")).toObject().value(QStringLiteral("type")).toString() ==
               QLatin1String("structural-dynamics") &&
           manifest.value(QStringLiteral("sourceKind")).toString() == QLatin1String("native-active-fe") &&
           manifest.value(QStringLiteral("control")).toObject().value(QStringLiteral("enabled")).toBool(false);
}

QVector<FieldDefinition> availableChannelFields(const QJsonObject &manifest)
{
    const QString analysisType = manifest.value(QStringLiteral("analysis")).toObject()
                                     .value(QStringLiteral("type")).toString();
    if (analysisType != QLatin1String("structural-dynamics")) return {};

    const QJsonArray available = manifest.value(QStringLiteral("availableVariables")).toArray();
    QVector<FieldDefinition> fields;
    for (const FieldDefinition &field : fieldDefinitions())
    {
        const QString variableId = QString::fromLatin1(field.id);
        if (!available.contains(variableId)) continue;
        fields.append(field);
    }
    return fields;
}

int totalChannelCount(const QJsonObject &manifest)
{
    if(manifest.contains("nativeAcceptedChannels"))return manifest.value("nativeAcceptedChannels").toArray().size();
    qint64 count = 0;
    for (const FieldDefinition &field : availableChannelFields(manifest))
        count += 3 * qint64(manifest.value(field.angular ? QStringLiteral("rotationNodePhysicalIds")
                                                       : QStringLiteral("translationNodePhysicalIds")).toArray().size());
    if (hasControlWorkChannel(manifest)) ++count;
    if (count > std::numeric_limits<int>::max())
        fail(QStringLiteral("UNSUPPORTED_CHANNEL_LIMIT"), QStringLiteral("The channel catalog exceeds its explicit index limit."));
    return int(count);
}

QVector<Channel> channelPage(const QJsonObject &manifest, int offset, int limit)
{
    if(manifest.contains("nativeAcceptedChannels")){
        QVector<Channel> page;const auto all=manifest.value("nativeAcceptedChannels").toArray();
        for(int i=offset;i<std::min(int(all.size()),offset+limit);++i){const auto c=all[i].toObject();page.append({c["channelId"].toString(),c["variableId"].toString(),c["quantity"].toString(),c["axis"].toString(),c["unit"].toString(),c["nodeTarget"].toString()});}
        return page;
    }
    const QVector<FieldDefinition> fields = availableChannelFields(manifest);
    const QStringList axes{QStringLiteral("X"), QStringLiteral("Y"), QStringLiteral("Z")};
    QVector<Channel> page;
    page.reserve(limit);
    int fieldOffset = 0;
    for (const FieldDefinition &field : fields)
    {
        const QJsonArray nodeIds = manifest.value(field.angular ? QStringLiteral("rotationNodePhysicalIds")
                                                               : QStringLiteral("translationNodePhysicalIds")).toArray();
        const int fieldCount = nodeIds.size() * 3;
        for (int index = std::max(offset, fieldOffset);
             index < std::min(fieldOffset + fieldCount, offset + limit); ++index)
        {
            const int withinField = index - fieldOffset;
            const int axisIndex = withinField / nodeIds.size();
            const int nodeIndex = withinField % nodeIds.size();
            const uint nodeId = uint(nodeIds.at(nodeIndex).toDouble());
            const QString quantity = QString::fromLatin1(field.quantity);
            const QString axis = axes.at(axisIndex);
            page.append(Channel{QStringLiteral("node:%1:%2:%3").arg(nodeId).arg(quantity, axis),
                                QString::fromLatin1(field.id), quantity, axis,
                                RVariable::getUnits(field.type)});
        }
        fieldOffset += fieldCount;
    }
    if (hasControlWorkChannel(manifest) && fieldOffset >= offset && fieldOffset < offset + limit)
        page.append(Channel{QStringLiteral("control:work"), QStringLiteral("control-cumulative-work"),
            QStringLiteral("controlWork"), QStringLiteral("scalar"), QStringLiteral("J"),
            QStringLiteral("accepted-control-ledger")});
    return page;
}

bool parseChannelId(const QString &id, uint *nodeId, QString *quantity, QString *axis)
{
    static const QRegularExpression pattern(QStringLiteral("^node:([1-9][0-9]{0,9}):([A-Za-z]+):(X|Y|Z)$"));
    const QRegularExpressionMatch match = pattern.match(id);
    if (!match.hasMatch()) return false;
    bool parsed = false;
    const qulonglong value = match.captured(1).toULongLong(&parsed);
    if (!parsed || value == 0 || value >= quint64(RConstants::eod)) return false;
    const QString parsedQuantity = match.captured(2);
    const QStringList allowed{QStringLiteral("displacement"), QStringLiteral("velocity"),
                              QStringLiteral("acceleration"), QStringLiteral("rotation"),
                              QStringLiteral("angularVelocity"), QStringLiteral("angularAcceleration")};
    if (!allowed.contains(parsedQuantity)) return false;
    *nodeId = uint(value);
    *quantity = parsedQuantity;
    *axis = match.captured(3);
    return true;
}

QString variableIdForQuantity(const QString &quantity)
{
    for (const FieldDefinition &field : fieldDefinitions())
        if (QString::fromLatin1(field.quantity) == quantity) return QString::fromLatin1(field.id);
    return QString();
}

QJsonObject frameOrigin(const QJsonObject &value)
{
    QJsonObject origin;
    const QStringList keys{QStringLiteral("jobId"), QStringLiteral("proofScope"), QStringLiteral("sourceRuntimeStamp"),
        QStringLiteral("sourceSnapshotRef"), QStringLiteral("inputSnapshotSha256"), QStringLiteral("inputPackageSha256"),
        QStringLiteral("runtime"), QStringLiteral("control")};
    for (const QString &key : keys) origin.insert(key, value.value(key));
    return origin;
}

RVariableType variableTypeForId(const QString &variableId)
{
    for (const FieldDefinition &field : fieldDefinitions())
        if (QString::fromLatin1(field.id) == variableId) return field.type;
    return R_VARIABLE_NONE;
}

QJsonObject framePublic(const QJsonObject &frame)
{
    return QJsonObject{{QStringLiteral("recordNo"), frame.value(QStringLiteral("recordNo"))},
                       {QStringLiteral("timeS"), frame.value(QStringLiteral("timeS"))},
                       {QStringLiteral("relativePath"), frame.value(QStringLiteral("relativePath"))},
                       {QStringLiteral("sha256"), frame.value(QStringLiteral("sha256"))},
                       {QStringLiteral("originKind"), frame.value(QStringLiteral("originKind"))},
                       {QStringLiteral("origin"), frame.value(QStringLiteral("origin"))},
                       {QStringLiteral("historyProof"), frame.value(QStringLiteral("historyProof"))}};
}

QString encodeCursor(const QString &artifactId, int offset)
{
    const QByteArray cursor = artifactId.toUtf8() + '\n' + QByteArray::number(offset);
    return QString::fromLatin1(cursor.toBase64(QByteArray::Base64UrlEncoding | QByteArray::OmitTrailingEquals));
}

int pageOffset(const QJsonObject &arguments, const QString &artifactId, int count)
{
    if (arguments.contains(QStringLiteral("cursor")) && arguments.contains(QStringLiteral("offset")))
        fail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("Specify either offset or cursor, not both."));
    if (arguments.contains(QStringLiteral("cursor")))
    {
        const QString token = arguments.value(QStringLiteral("cursor")).toString();
        const QByteArray decoded = QByteArray::fromBase64(token.toLatin1(),
            QByteArray::Base64UrlEncoding | QByteArray::AbortOnBase64DecodingErrors);
        const QList<QByteArray> parts = decoded.split('\n');
        bool parsed = false;
        if (parts.size() != 2 || QString::fromUtf8(parts.at(0)) != artifactId)
            fail(QStringLiteral("INVALID_CURSOR"), QStringLiteral("The cursor does not belong to this artifact."));
        const int offset = parts.at(1).toInt(&parsed);
        if (!parsed || offset < 0 || offset > count)
            fail(QStringLiteral("INVALID_CURSOR"), QStringLiteral("The cursor offset is invalid."));
        return offset;
    }
    if (!arguments.contains(QStringLiteral("offset"))) return 0;
    const QJsonValue offsetValue = arguments.value(QStringLiteral("offset"));
    const double raw = offsetValue.toDouble(-1.0);
    if (!offsetValue.isDouble() || !std::isfinite(raw) || std::floor(raw) != raw || raw < 0.0 || raw > count)
        fail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("offset must be a bounded nonnegative integer."));
    return int(raw);
}

int pageLimit(const QJsonObject &arguments)
{
    if (!arguments.contains(QStringLiteral("limit"))) return MaxPageSize;
    const QJsonValue limitValue = arguments.value(QStringLiteral("limit"));
    const double raw = limitValue.toDouble(-1.0);
    if (!limitValue.isDouble() || !std::isfinite(raw) || std::floor(raw) != raw || raw < 1.0 || raw > MaxPageSize)
        fail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("limit must be an integer from 1 through 200."));
    return int(raw);
}

void requireOnlyKeys(const QJsonObject &arguments, const QStringList &keys)
{
    for (auto it = arguments.constBegin(); it != arguments.constEnd(); ++it)
        if (!keys.contains(it.key()))
            fail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("The query contains an unsupported argument."));
}

void validateManifestShape(const QString &root, const QJsonObject &manifest);

// Entries retain the exact original Qt JSON bytes, so origin/proof identities
// do not depend on a consumer's JSON number formatting. The table hash uses
// sorted SHA keys and length-delimited UTF-8 entries (also mirrored in Python).
QString originTableIdentity(const QJsonObject &table)
{
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(QByteArrayLiteral("range.native-origin-table/v1\n"));
    for (auto it = table.constBegin(); it != table.constEnd(); ++it)
    {
        const QByteArray bytes = it.value().toString().toUtf8();
        hash.addData(it.key().toLatin1() + '\n' + QByteArray::number(bytes.size()) + ':' + bytes + '\n');
    }
    return QString::fromLatin1(hash.result().toHex());
}

void rejectUndeclaredOriginReferences(const QJsonValue &value, int depth = 0)
{
    if (depth > 64)
        fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("Origin metadata exceeds its nesting bound."));
    if (value.isObject())
    {
        const QJsonObject object = value.toObject();
        if (object.contains(QStringLiteral("originRef")))
            fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("An origin reference occurs outside the declared records."));
        for (auto it = object.constBegin(); it != object.constEnd(); ++it)
            rejectUndeclaredOriginReferences(it.value(), depth + 1);
    }
    else if (value.isArray())
        for (const QJsonValue &item : value.toArray()) rejectUndeclaredOriginReferences(item, depth + 1);
}

QJsonObject mapManifestOrigins(QJsonObject manifest,
                              const std::function<QJsonObject(QJsonObject)> &map)
{
    const auto mapArray = [&map](const QJsonArray &array, bool frames)
    {
        QJsonArray mapped;
        for (const QJsonValue &raw : array)
        {
            if (!raw.isObject())
                fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("An origin-bearing record must be an object."));
            QJsonObject entry = map(raw.toObject());
            if (frames && entry.contains(QStringLiteral("historyProof")))
            {
                if (!entry.value(QStringLiteral("historyProof")).isObject())
                    fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("A frame history proof must be an object."));
                const QJsonObject proof = map(entry.value(QStringLiteral("historyProof")).toObject());
                for (auto it = proof.constBegin(); it != proof.constEnd(); ++it)
                    if (it.key() != QLatin1String("origin") && it.key() != QLatin1String("originRef"))
                        rejectUndeclaredOriginReferences(it.value());
                entry.insert(QStringLiteral("historyProof"), proof);
            }
            for (auto it = entry.constBegin(); it != entry.constEnd(); ++it)
                if (it.key() != QLatin1String("origin") && it.key() != QLatin1String("originRef") &&
                    !(frames && it.key() == QLatin1String("historyProof")))
                    rejectUndeclaredOriginReferences(it.value());
            mapped.append(entry);
        }
        return mapped;
    };
    if (!manifest.value(QStringLiteral("frames")).isArray() ||
        manifest.value(QStringLiteral("frames")).toArray().size() > MaxFrames ||
        (manifest.contains(QStringLiteral("reusedHistory")) &&
         (!manifest.value(QStringLiteral("reusedHistory")).isArray() ||
          manifest.value(QStringLiteral("reusedHistory")).toArray().size() > MaxFrames)))
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The origin index exceeds the bounded frame count or is malformed."));
    manifest.insert(QStringLiteral("frames"), mapArray(manifest.value(QStringLiteral("frames")).toArray(), true));
    if (manifest.contains(QStringLiteral("reusedHistory")))
        manifest.insert(QStringLiteral("reusedHistory"), mapArray(manifest.value(QStringLiteral("reusedHistory")).toArray(), false));
    return manifest;
}

QJsonObject compactManifestOrigins(const QJsonObject &manifest)
{
    QJsonObject table;
    QJsonObject compact = mapManifestOrigins(manifest, [&table](QJsonObject entry)
    {
        const QJsonValue origin = entry.value(QStringLiteral("origin"));
        if (entry.contains(QStringLiteral("originRef")) || (!origin.isObject() && !origin.isNull()))
            fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("A compact origin must be an unambiguous object or null."));
        const QByteArray bytes = origin.isNull() ? QByteArrayLiteral("null") :
            QJsonDocument(origin.toObject()).toJson(QJsonDocument::Compact);
        rejectUndeclaredOriginReferences(origin);
        const QString key = digestBytes(bytes);
        const QString encoded = QString::fromUtf8(bytes);
        if (table.contains(key) && table.value(key).toString() != encoded)
            fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("Origin identities collide."));
        table.insert(key, encoded);
        entry.remove(QStringLiteral("origin"));
        entry.insert(QStringLiteral("originRef"), key);
        return entry;
    });
    // Static/modal terminal results have no time-frame origin records. Their
    // existing legacy representation requires no origin-table encoding.
    if (table.isEmpty()) return manifest;
    compact.insert(QStringLiteral("originEncoding"), OriginEncoding);
    compact.insert(QStringLiteral("originTable"), table);
    compact.insert(QStringLiteral("originTableSha256"), originTableIdentity(table));
    return compact;
}

QJsonObject normalizeManifestOrigins(QJsonObject manifest)
{
    const bool compact = manifest.contains(QStringLiteral("originEncoding")) ||
        manifest.contains(QStringLiteral("originTable")) || manifest.contains(QStringLiteral("originTableSha256"));
    if (!compact)
    {
        rejectUndeclaredOriginReferences(manifest);
        return manifest;
    }
    if (manifest.value(QStringLiteral("originEncoding")).toString() != OriginEncoding ||
        !manifest.value(QStringLiteral("originTable")).isObject() ||
        !isSha256(manifest.value(QStringLiteral("originTableSha256")).toString()))
        fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("The compact origin encoding is invalid."));
    const QJsonObject table = manifest.value(QStringLiteral("originTable")).toObject();
    if (table.isEmpty() || table.size() > MaxFrames)
        fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("The compact origin table exceeds its bounded entry count."));
    QHash<QString, QJsonValue> origins;
    QHash<QString, qint64> originBytes;
    for (auto it = table.constBegin(); it != table.constEnd(); ++it)
    {
        if (!isSha256(it.key()) || !it.value().isString())
            fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("A compact origin table entry is invalid."));
        const QByteArray bytes = it.value().toString().toUtf8();
        if (digestBytes(bytes) != it.key())
            fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("A compact origin no longer matches its original SHA-256."));
        QJsonValue origin(QJsonValue::Null);
        if (bytes != QByteArrayLiteral("null"))
        {
            QJsonParseError error;
            const QJsonDocument document = QJsonDocument::fromJson(bytes, &error);
            if (error.error != QJsonParseError::NoError || !document.isObject() ||
                document.toJson(QJsonDocument::Compact) != bytes)
                fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("A compact origin must retain canonical original JSON bytes."));
            origin = document.object();
        }
        origins.insert(it.key(), origin);
        rejectUndeclaredOriginReferences(origin);
        originBytes.insert(it.key(), bytes.size());
    }
    if (originTableIdentity(table) != manifest.value(QStringLiteral("originTableSha256")).toString())
        fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("The compact origin table SHA-256 does not match."));
    QSet<QString> used;
    qint64 expandedBytes = 0;
    manifest = mapManifestOrigins(manifest, [&origins, &originBytes, &used, &expandedBytes](QJsonObject entry)
    {
        const QString key = entry.value(QStringLiteral("originRef")).toString();
        if (entry.contains(QStringLiteral("origin")) || !entry.value(QStringLiteral("originRef")).isString() || !origins.contains(key))
            fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("A compact record has ambiguous or missing origin references."));
        expandedBytes += originBytes.value(key);
        if (expandedBytes > MaxExpandedOriginBytes)
            fail(QStringLiteral("UNSUPPORTED_MANIFEST_SIZE"), QStringLiteral("Expanded origin references exceed the 128 MiB budget."));
        used.insert(key);
        entry.remove(QStringLiteral("originRef"));
        entry.insert(QStringLiteral("origin"), origins.value(key));
        return entry;
    });
    if (used.size() != table.size())
        fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("The compact origin table contains unreferenced entries."));
    manifest.remove(QStringLiteral("originEncoding"));
    manifest.remove(QStringLiteral("originTable"));
    manifest.remove(QStringLiteral("originTableSha256"));
    for (auto it = manifest.constBegin(); it != manifest.constEnd(); ++it)
        if (it.key() != QLatin1String("frames") && it.key() != QLatin1String("reusedHistory"))
            rejectUndeclaredOriginReferences(it.value());
    return manifest;
}

QJsonObject loadManifest(const QString &manifestPath,
                         const QString &expectedSha256,
                         QString *canonicalRoot)
{
    ProfileTimer timing(ProfileManifest);
    static thread_local int ancestryDepth = 0;
    if (ancestryDepth >= 64)
        fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("Result history ancestry exceeds the bounded depth or contains a cycle."));
    struct DepthGuard { int &depth; DepthGuard(int &value) : depth(value) { ++depth; } ~DepthGuard() { --depth; } } guard(ancestryDepth);
    if (!isSha256(expectedSha256))
        fail(QStringLiteral("INVALID_EXPECTED_SHA256"), QStringLiteral("expectedSha256 must be a lowercase SHA-256 digest."));
    const QFileInfo info(manifestPath);
    if (info.isSymLink() || QFileInfo(info.absolutePath()).isSymLink() || !info.exists() || !info.isFile())
        fail(QStringLiteral("INVALID_MANIFEST_PATH"), QStringLiteral("The manifest must be a regular non-symbolic-link file."));
    const QString root = info.absoluteDir().canonicalPath();
    if (root.isEmpty())
        fail(QStringLiteral("INVALID_MANIFEST_PATH"), QStringLiteral("The manifest directory has no canonical path."));
    if (info.fileName() != ManifestName)
        fail(QStringLiteral("INVALID_MANIFEST_PATH"), QStringLiteral("The manifest filename is not the published native result manifest."));

    QFile file(info.absoluteFilePath());
    if (!file.open(QIODevice::ReadOnly) || file.size() < 0 || file.size() > MaxManifestBytes)
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The manifest is unreadable or exceeds 16 MiB."));
    const QByteArray bytes = file.read(MaxManifestBytes + 1);
    if (bytes.size() > MaxManifestBytes || !file.atEnd())
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The manifest exceeds 16 MiB while being read."));
    if (file.error() != QFile::NoError || digestBytes(bytes) != expectedSha256)
        fail(QStringLiteral("STALE_MANIFEST_SHA256"), QStringLiteral("The manifest bytes do not match expectedSha256."));
    recordValidatedHash(info.absoluteFilePath(), expectedSha256, MaxManifestBytes);

    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(bytes, &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject())
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The hash-bound manifest is not a JSON object."));
    // New storage is canonical. This also rejects duplicate/ambiguous JSON
    // keys without changing the legacy expanded-v1 reader's accepted syntax.
    if ((document.object().contains(QStringLiteral("originEncoding")) ||
         document.object().contains(QStringLiteral("originTable")) ||
         document.object().contains(QStringLiteral("originTableSha256"))) &&
        document.toJson(QJsonDocument::Compact) != bytes)
        fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("Compact manifest storage is not canonical JSON."));
    const QJsonObject manifest = normalizeManifestOrigins(document.object());
    if (manifest.value(QStringLiteral("apiVersion")).toString() != ManifestApiVersion ||
        manifest.value(QStringLiteral("validationScope")).toString() != QLatin1String("caller-file-owner"))
        fail(QStringLiteral("UNSUPPORTED_MANIFEST_SCHEMA"), QStringLiteral("The manifest schema or validation scope is unsupported."));

    *canonicalRoot = QDir::cleanPath(root);
    validateManifestShape(*canonicalRoot, manifest);
    return manifest;
}

QHash<int, QJsonObject> validateReusedHistory(const QJsonObject &value)
{
    if (value.contains(QStringLiteral("reusedHistory")) && !value.value(QStringLiteral("reusedHistory")).isArray())
        fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("The reused history index must be an array."));
    const QJsonArray entries = value.value(QStringLiteral("reusedHistory")).toArray();
    if (entries.size() > MaxFrames)
        fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("The reused history index exceeds the frame limit."));
    QHash<int, QJsonObject> result;
    QHash<QString, QHash<int, QJsonObject>> ancestors;
    for (const QJsonValue &rawEntry : entries)
    {
        const QJsonObject entry = rawEntry.toObject();
        const double rawRecord = entry.value(QStringLiteral("recordNo")).toDouble(-1.0);
        if (!rawEntry.isObject() || !std::isfinite(rawRecord) || std::floor(rawRecord) != rawRecord ||
            rawRecord < 1.0 || rawRecord > 1000000.0 || result.contains(int(rawRecord)) ||
            !isSha256(entry.value(QStringLiteral("sha256")).toString()) ||
            !isSha256(entry.value(QStringLiteral("originalFrameSha256")).toString()) ||
            entry.value(QStringLiteral("relativePath")).toString().isEmpty())
            fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("A reused history entry has invalid record or file hashes."));
        if (entry.value(QStringLiteral("originKind")).toString() == QLatin1String("legacy-history-unattributed"))
        {
            if (!entry.value(QStringLiteral("origin")).isNull() ||
                !isSha256(entry.value(QStringLiteral("sourceRestartSha256")).toString()) ||
                entry.contains(QStringLiteral("originManifestPath")) || entry.contains(QStringLiteral("originManifestSha256")))
                fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("Legacy history must declare unavailable origin and a hash-bound restart source."));
        }
        else
        {
            if (entry.value(QStringLiteral("originKind")).toString() != QLatin1String("reused-history"))
                fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("A reused frame has no explicit origin kind."));
            const QString ancestorKey = entry.value(QStringLiteral("originManifestPath")).toString() + QLatin1Char('\n') +
                                        entry.value(QStringLiteral("originManifestSha256")).toString();
            if (!ancestors.contains(ancestorKey))
            {
                QString originalRoot;
                const QJsonObject original = loadManifest(entry.value(QStringLiteral("originManifestPath")).toString(),
                    entry.value(QStringLiteral("originManifestSha256")).toString(), &originalRoot);
                QHash<int, QJsonObject> ancestorFrames;
                for (const QJsonValue &rawFrame : original.value(QStringLiteral("frames")).toArray())
                {
                    const QJsonObject frame = rawFrame.toObject();
                    ancestorFrames.insert(frame.value(QStringLiteral("recordNo")).toInt(), frame);
                }
                ancestors.insert(ancestorKey, ancestorFrames);
            }
            const QJsonObject frame = ancestors.value(ancestorKey).value(int(rawRecord));
            if (frame.isEmpty())
                fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("The ancestor manifest does not contain the reused frame."));
            if (frame.value(QStringLiteral("sha256")) != entry.value(QStringLiteral("originalFrameSha256")) ||
                frame.value(QStringLiteral("origin")) != entry.value(QStringLiteral("origin")))
                fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("A reused frame disagrees with its hash-bound ancestor."));
        }
        result.insert(int(rawRecord), entry);
    }
    return result;
}

void validateManifestShape(const QString &root, const QJsonObject &manifest)
{
    const QHash<int, QJsonObject> reusedHistory = validateReusedHistory(manifest);
    const QString artifactId = manifest.value(QStringLiteral("artifactId")).toString();
    const QString jobId = manifest.value(QStringLiteral("jobId")).toString();
    const QString sourceKind = manifest.value(QStringLiteral("sourceKind")).toString();
    const QJsonObject analysis = manifest.value(QStringLiteral("analysis")).toObject();
    const QJsonObject logicalLatest = manifest.value(QStringLiteral("logicalLatest")).toObject();
    const QJsonObject terminalModel = manifest.value(QStringLiteral("terminalModel")).toObject();
    const QJsonArray nodeIds = manifest.value(QStringLiteral("nodePhysicalIds")).toArray();
    const QJsonArray frames = manifest.value(QStringLiteral("frames")).toArray();
    const QJsonArray available = manifest.value(QStringLiteral("availableVariables")).toArray();
    const QJsonObject control = manifest.value(QStringLiteral("control")).toObject();
    const bool controlEnabled = control.value(QStringLiteral("enabled")).toBool(false);
    const QString mode = controlEnabled ? QStringLiteral("active") : QStringLiteral("passive");
    const QByteArray expectedArtifactSeed = jobId.toUtf8() + '\n' + mode.toUtf8() + '\n' +
        manifest.value(QStringLiteral("inputPackageSha256")).toString().toLatin1();
    if (!artifactId.startsWith(QStringLiteral("artifact-")) ||
        artifactId != QStringLiteral("artifact-") + digestBytes(expectedArtifactSeed).left(32) ||
        manifest.value(QStringLiteral("mode")).toString() != mode || jobId.isEmpty() || jobId.size() > 256 ||
        jobId.trimmed() != jobId ||
        manifest.value(QStringLiteral("sourceRuntimeStamp")).toObject().isEmpty() ||
        manifest.value(QStringLiteral("sourceSnapshotRef")).toObject().isEmpty() ||
        (sourceKind != QLatin1String("native-active-fe") && sourceKind != QLatin1String("native-passive-fe")) ||
        !isSha256(manifest.value(QStringLiteral("inputSnapshotSha256")).toString()) ||
        !isSha256(manifest.value(QStringLiteral("inputPackageSha256")).toString()) ||
        !isSha256(manifest.value(QStringLiteral("runtime")).toObject()
                      .value(QStringLiteral("fingerprintSha256")).toString()) ||
        manifest.value(QStringLiteral("runtime")).toObject().value(QStringLiteral("scope")).toString().isEmpty() ||
        manifest.value(QStringLiteral("proofScope")).toString() != RequiredProofScope ||
        control.isEmpty() || !control.value(QStringLiteral("enabled")).isBool() ||
        (controlEnabled && (control.value(QStringLiteral("controllerId")).toString().isEmpty() ||
                            !isSha256(control.value(QStringLiteral("controllerVersionSha256")).toString()))) ||
        (!controlEnabled && (!control.value(QStringLiteral("controllerId")).toString().isEmpty() ||
                             !control.value(QStringLiteral("controllerVersionSha256")).toString().isEmpty())) ||
        (controlEnabled != (sourceKind == QLatin1String("native-active-fe"))) ||
        manifest.value(QStringLiteral("sampleScope")).toString() !=
            (analysis.value(QStringLiteral("type")).toString() == QLatin1String("structural-dynamics")
                ? QStringLiteral("all-persisted-numbered-model-records")
                : QStringLiteral("single-terminal-model")) ||
        !logicalLatest.value(QStringLiteral("relativePath")).isString() ||
        !isSha256(logicalLatest.value(QStringLiteral("sha256")).toString()) ||
        (logicalLatest.value(QStringLiteral("type")).toString() != QLatin1String("LINK") &&
         logicalLatest.value(QStringLiteral("type")).toString() != QLatin1String("MODEL")) ||
        !terminalModel.value(QStringLiteral("relativePath")).isString() ||
        !isSha256(terminalModel.value(QStringLiteral("sha256")).toString()) ||
        nodeIds.isEmpty() || nodeIds.size() > int(MaxNodes) ||
        !isSha256(manifest.value(QStringLiteral("nodePhysicalIdMapSha256")).toString()) ||
        frames.size() > MaxFrames || available.size() > int(fieldDefinitions().size()))
    {
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The manifest is missing required bounded result metadata."));
    }

    QSet<uint> seenIds;
    for (const QJsonValue &value : nodeIds)
    {
        const double raw = value.toDouble(-1.0);
        if (!value.isDouble() || !std::isfinite(raw) || std::floor(raw) != raw || raw < 1.0 ||
            raw >= double(RConstants::eod) || seenIds.contains(uint(raw)))
            fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The manifest node map is invalid."));
        seenIds.insert(uint(raw));
    }
    if (physicalMapSha256(nodeIds) != manifest.value(QStringLiteral("nodePhysicalIdMapSha256")).toString())
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The manifest node-map digest is invalid."));
    if (!manifest.value(QStringLiteral("translationNodePhysicalIds")).isArray())
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The physical translation node map is missing."));
    QSet<uint> translationIds;
    for (const QJsonValue &value : manifest.value(QStringLiteral("translationNodePhysicalIds")).toArray())
    {
        const double raw = value.toDouble(-1.0);
        if (!value.isDouble() || !std::isfinite(raw) || std::floor(raw) != raw || raw < 1.0 ||
            raw >= double(RConstants::eod) || !seenIds.contains(uint(raw)) || translationIds.contains(uint(raw)))
            fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The physical translation node map is invalid."));
        translationIds.insert(uint(raw));
    }
    if (!manifest.value(QStringLiteral("rotationNodePhysicalIds")).isArray())
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The physical rotation node map is missing."));
    QSet<uint> rotationIds;
    for (const QJsonValue &value : manifest.value(QStringLiteral("rotationNodePhysicalIds")).toArray())
    {
        const double raw = value.toDouble(-1.0);
        if (!value.isDouble() || !std::isfinite(raw) || std::floor(raw) != raw || raw < 1.0 ||
            raw >= double(RConstants::eod) || !seenIds.contains(uint(raw)) || rotationIds.contains(uint(raw)))
            fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The physical rotation node map is invalid."));
        rotationIds.insert(uint(raw));
    }

    const QString analysisType = analysis.value(QStringLiteral("type")).toString();
    if (analysis.value(QStringLiteral("domain")).toString() != QLatin1String("structural-fe") ||
        (analysisType != QLatin1String("structural-dynamics") && analysisType != QLatin1String("static") &&
         analysisType != QLatin1String("modal")))
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The manifest analysis classification is invalid."));
    if (logicalLatest.value(QStringLiteral("type")).toString() == QLatin1String("MODEL") &&
        analysisType != QLatin1String("static"))
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("Only a static result may use a raw MODEL as logicalLatest."));
    if (analysisType == QLatin1String("structural-dynamics") && frames.isEmpty())
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("A dynamics manifest must contain actual MODEL frames."));
    if (analysisType != QLatin1String("structural-dynamics") && !frames.isEmpty())
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("A static or modal result cannot be promoted to a time history."));
    if (analysisType == QLatin1String("modal"))
    {
        const double modeIndex = analysis.value(QStringLiteral("modeIndex")).toDouble(-1.0);
        if (!std::isfinite(modeIndex) || std::floor(modeIndex) != modeIndex || modeIndex < 0.0 || modeIndex > 1000.0)
            fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The modal index is invalid."));
    }
    else if (!analysis.value(QStringLiteral("modeIndex")).isNull())
    {
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("A non-modal result cannot claim a mode index."));
    }
    const QJsonValue terminalRecordValue = terminalModel.value(QStringLiteral("recordNo"));
    const double terminalRecordRaw = terminalRecordValue.toDouble(-1.0);
    if (!terminalRecordValue.isDouble() || !std::isfinite(terminalRecordRaw) ||
        std::floor(terminalRecordRaw) != terminalRecordRaw || terminalRecordRaw < 0.0 || terminalRecordRaw > 1000000.0)
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The terminal MODEL record number is invalid."));
    const int terminalRecordNo = int(terminalRecordRaw);
    if ((analysisType == QLatin1String("static") && terminalRecordNo != 0) ||
        (analysisType == QLatin1String("modal") && terminalRecordNo != analysis.value(QStringLiteral("modeIndex")).toInt() + 1))
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The terminal MODEL record does not match its analysis type."));

    const QString latestPath = safeChildPath(root, QDir(root).filePath(logicalLatest.value(QStringLiteral("relativePath")).toString()),
                                             QStringLiteral("UNSAFE_RESULT_PATH"));
    const qint64 latestMaxBytes = logicalLatest.value(QStringLiteral("type")).toString() == QLatin1String("MODEL")
        ? MaxFrameBytes : 1024 * 1024;
    if (hashFile(latestPath, latestMaxBytes, QStringLiteral("RESULT_ARTIFACT_TAMPERED")) !=
        logicalLatest.value(QStringLiteral("sha256")).toString())
        fail(QStringLiteral("RESULT_ARTIFACT_TAMPERED"), QStringLiteral("The logical LINK no longer matches its published SHA-256."));
    const RFileHeader linkHeader = readHeader(latestPath);
    QString targetPath;
    if (logicalLatest.value(QStringLiteral("type")).toString() == QLatin1String("LINK"))
    {
        targetPath = resolveLinkTarget(root, latestPath, linkHeader);
        if (linkHeader.getType() != R_FILE_TYPE_LINK)
            fail(QStringLiteral("RESULT_ARTIFACT_TAMPERED"), QStringLiteral("The logical artifact is no longer a LINK."));
    }
    else
    {
        if (linkHeader.getType() != R_FILE_TYPE_MODEL)
            fail(QStringLiteral("RESULT_ARTIFACT_TAMPERED"), QStringLiteral("The logical artifact is no longer a raw MODEL."));
        targetPath = latestPath;
        if (latestPath != QDir(root).filePath(terminalModel.value(QStringLiteral("relativePath")).toString()))
            fail(QStringLiteral("RESULT_ARTIFACT_TAMPERED"), QStringLiteral("A raw logical MODEL must be its terminal MODEL."));
    }
    if (QFileInfo(targetPath).fileName() != terminalModel.value(QStringLiteral("relativePath")).toString())
        fail(QStringLiteral("RESULT_ARTIFACT_TAMPERED"), QStringLiteral("The logical LINK no longer targets its published terminal MODEL."));
    if (QFileInfo(targetPath).suffix() != QFileInfo(latestPath).suffix())
        fail(QStringLiteral("RESULT_ARTIFACT_TAMPERED"), QStringLiteral("The logical artifact and terminal MODEL extensions disagree."));
    if ((logicalLatest.value(QStringLiteral("type")).toString() == QLatin1String("MODEL") &&
         logicalLatest.value(QStringLiteral("sha256")).toString() !=
             terminalModel.value(QStringLiteral("sha256")).toString()) ||
        (logicalLatest.value(QStringLiteral("type")).toString() == QLatin1String("LINK") &&
         hashFile(targetPath, MaxFrameBytes, QStringLiteral("RESULT_ARTIFACT_TAMPERED")) !=
             terminalModel.value(QStringLiteral("sha256")).toString()))
        fail(QStringLiteral("RESULT_ARTIFACT_TAMPERED"), QStringLiteral("The terminal MODEL no longer matches its published SHA-256."));

    ModelInfo terminalNative;
    if(analysisType==QLatin1String("structural-dynamics")){
        terminalNative=inspectModel(targetPath,terminalRecordNo,validateProvenance(frameOrigin(manifest)),true);
        if(terminalNative.piezo){
            if(!manifest.value("nativeAcceptedIdentity").isObject() || !manifest.value("nativeAcceptedChannels").isArray() ||
               manifest.value("nativeAcceptedIdentity").toObject()!=piezoIdentity(*terminalNative.piezo) ||
               manifest.value("nativeAcceptedChannels").toArray()!=piezoChannels(*terminalNative.piezo))
                fail(QStringLiteral("INVALID_MANIFEST"),QStringLiteral("The certified native source or physical/named-port channel metadata differs from the actual terminal state."));
        }else if(manifest.contains("nativeAcceptedIdentity") || manifest.contains("nativeAcceptedChannels"))
            fail(QStringLiteral("INVALID_MANIFEST"),QStringLiteral("A legacy result cannot claim native piezo signal metadata."));
    }
    QString resultStem = RFileUtils::getFileNameWithOutTimeStep(
        logicalLatest.value(QStringLiteral("relativePath")).toString(), 5);
    static const QRegularExpression directRecord(QStringLiteral("^(.*)-(\\d{5,10})\\.(ram|rbm)$"));
    const QRegularExpressionMatch directMatch = directRecord.match(
        logicalLatest.value(QStringLiteral("relativePath")).toString());
    if (directMatch.hasMatch())
        resultStem = directMatch.captured(1) + QLatin1Char('.') + directMatch.captured(3);
    const QString resultExtension = QFileInfo(resultStem).suffix();
    const QString baseName = QFileInfo(resultStem).completeBaseName();
    const QString expectedTerminalName = baseName + QLatin1Char('-') +
        QString::number(terminalRecordNo).rightJustified(5, QLatin1Char('0')) + QLatin1Char('.') + resultExtension;
    if (analysisType != QLatin1String("structural-dynamics") &&
        terminalModel.value(QStringLiteral("relativePath")).toString() != expectedTerminalName)
        fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The terminal MODEL filename does not match its persisted record number."));
    int previousRecord = -1;
    double previousTime = -std::numeric_limits<double>::infinity();
    for (const QJsonValue &value : frames)
    {
        if (!value.isObject()) fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("A manifest frame entry is invalid."));
        const QJsonObject frame = value.toObject();
        const double recordRaw = frame.value(QStringLiteral("recordNo")).toDouble(-1.0);
        const double timeS = frame.value(QStringLiteral("timeS")).toDouble(std::numeric_limits<double>::quiet_NaN());
        const QString relativePath = frame.value(QStringLiteral("relativePath")).toString();
        const QString sha = frame.value(QStringLiteral("sha256")).toString();
        if (!std::isfinite(recordRaw) || std::floor(recordRaw) != recordRaw || recordRaw < 1.0 || recordRaw > 1000000.0)
            fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("A frame record number is invalid."));
        const int recordNo = int(recordRaw);
        const bool reused = reusedHistory.contains(recordNo);
        if (reused)
        {
            const QJsonObject proof = reusedHistory.value(recordNo);
            if (proof.value(QStringLiteral("relativePath")) != frame.value(QStringLiteral("relativePath")) ||
                proof.value(QStringLiteral("sha256")) != frame.value(QStringLiteral("sha256")) ||
                proof.value(QStringLiteral("originKind")) != frame.value(QStringLiteral("originKind")) ||
                proof.value(QStringLiteral("origin")) != frame.value(QStringLiteral("origin")) ||
                frame.value(QStringLiteral("historyProof")).toObject() != proof)
                fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("The copied frame does not match its reused history proof."));
        }
        else if (frame.value(QStringLiteral("originKind")).toString() != QLatin1String("produced") ||
                 frame.value(QStringLiteral("origin")).toObject() != frameOrigin(manifest))
            fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("A newly produced frame must identify this job's frozen provenance."));
        if (recordNo <= previousRecord || !std::isfinite(timeS) || timeS <= previousTime || !isSha256(sha) ||
            frame.value(QStringLiteral("nodePhysicalIdMapSha256")).toString() !=
                manifest.value(QStringLiteral("nodePhysicalIdMapSha256")).toString())
            fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("A frame record, time, SHA, or physical node map is invalid."));
        const QString expectedFrameName = baseName + QLatin1Char('-') +
            QString::number(recordNo).rightJustified(5, QLatin1Char('0')) + QLatin1Char('.') + resultExtension;
        if (!frame.value(QStringLiteral("relativePath")).isString() || relativePath != expectedFrameName)
            fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("A frame path does not follow the native numbered MODEL pattern."));
        const QString framePath = safeChildPath(root, QDir(root).filePath(relativePath),
                                                QStringLiteral("UNSAFE_RESULT_PATH"));
        if (hashFile(framePath, MaxFrameBytes, QStringLiteral("RESULT_FRAME_TAMPERED")) != sha)
            fail(QStringLiteral("RESULT_FRAME_TAMPERED"), QStringLiteral("A MODEL frame no longer matches its published SHA-256."));
        if(terminalNative.piezo || terminalNative.nativeMixed){
            const bool unattributed = reused &&
                frame.value(QStringLiteral("originKind")).toString() == QLatin1String("legacy-history-unattributed") &&
                frame.value(QStringLiteral("origin")).isNull();
            // The validated legacy proof retains unavailable producer attribution.
            // Physical inspection still uses this manifest's complete frozen authority.
            const QJsonObject inspectionOrigin = unattributed
                ? frameOrigin(manifest) : frame.value(QStringLiteral("origin")).toObject();
            const ModelInfo actual=inspectModel(framePath,recordNo,validateProvenance(inspectionOrigin),true,nullptr,sha);
            if(actual.meshFingerprint!=terminalNative.meshFingerprint || actual.nativeMixed!=terminalNative.nativeMixed ||
               !closeTime(actual.timeS,timeS) || bool(actual.piezo)!=bool(terminalNative.piezo) ||
               (actual.piezo && (piezoIdentity(*actual.piezo)!=piezoIdentity(*terminalNative.piezo) || piezoChannels(*actual.piezo)!=piezoChannels(*terminalNative.piezo))))
                fail(QStringLiteral("INCONSISTENT_FRAME_METADATA"),QStringLiteral("Native frames disagree on their actual source, runtime, ports or physical domain."));
        }
        previousRecord = recordNo;
        previousTime = timeS;
    }
    for (auto it = reusedHistory.constBegin(); it != reusedHistory.constEnd(); ++it)
    {
        bool found = false;
        for (const QJsonValue &frame : frames)
            if (frame.toObject().value(QStringLiteral("recordNo")).toInt() == it.key()) { found = true; break; }
        if (!found) fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("The history proof names a frame outside this result."));
    }
    if (analysisType == QLatin1String("structural-dynamics"))
    {
        if (frames.last().toObject().value(QStringLiteral("recordNo")).toInt() !=
                terminalRecordNo ||
            frames.last().toObject().value(QStringLiteral("sha256")).toString() !=
                terminalModel.value(QStringLiteral("sha256")).toString() ||
            frames.last().toObject().value(QStringLiteral("relativePath")).toString() !=
                terminalModel.value(QStringLiteral("relativePath")).toString())
            fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The terminal MODEL is not the last listed dynamics frame."));
        if (!available.contains(QStringLiteral("var-displacement")))
            fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("A dynamics result cannot omit nodal displacement."));
    }

    QSet<QString> seenVariables;
    for (const QJsonValue &value : available)
    {
        if (!value.isString() || seenVariables.contains(value.toString()) ||
            variableTypeForId(value.toString()) == R_VARIABLE_NONE)
            fail(QStringLiteral("INVALID_MANIFEST"), QStringLiteral("The available-variable catalog is invalid."));
        seenVariables.insert(value.toString());
    }
}

struct ParsedQueryChannel
{
    uint nodeId = 0;
    QString quantity;
    QString axis;
    QString variableId;
    RVariableType type = R_VARIABLE_NONE;
    uint component = 0;
    QString unit;
    bool angular = false;
    bool controlWork = false;
    QString nativeChannelId,nodeTarget=QStringLiteral("persistent-node-physical-id");
};

ParsedQueryChannel resolveQueryChannel(const QJsonObject &manifest, const QJsonObject &arguments)
{
    const QString id = arguments.value(QStringLiteral("channelId")).toString();
    ParsedQueryChannel channel;
    if(manifest.contains("nativeAcceptedChannels")){
        const auto all=manifest.value("nativeAcceptedChannels").toArray();
        for(const auto &entry:all){const auto c=entry.toObject();if(c["channelId"].toString()!=id)continue;
            channel.nativeChannelId=id;channel.quantity=c["quantity"].toString();channel.axis=c["axis"].toString();
            channel.variableId=c["variableId"].toString();channel.unit=c["unit"].toString();channel.nodeTarget=c["nodeTarget"].toString();channel.nodeId=uint(c["nodePhysicalId"].toDouble());
            if(arguments.contains("nodePhysicalId")){
                const auto node=arguments.value("nodePhysicalId");if(!channel.nodeId || !node.isDouble() || node.toDouble()!=double(channel.nodeId))
                    fail(QStringLiteral("INVALID_ARGUMENTS"),QStringLiteral("The requested node identity does not match this actual native channel."));
            }
            return channel;
        }
        fail(QStringLiteral("CHANNEL_UNAVAILABLE"),QStringLiteral("This native source has no certified channel with the requested physical component or named port."));
    }
    if (id == QLatin1String("control:work"))
    {
        if (!hasControlWorkChannel(manifest))
            fail(QStringLiteral("CHANNEL_UNAVAILABLE"), QStringLiteral("Actual control work is available only for controlled dynamics results."));
        if (arguments.contains(QStringLiteral("nodePhysicalId")))
            fail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("The control work scalar has no node physical identifier."));
        channel.controlWork = true;
        channel.nodeTarget=QStringLiteral("accepted-control-ledger");
        channel.quantity = QStringLiteral("controlWork");
        channel.variableId = QStringLiteral("control-cumulative-work");
        channel.axis = QStringLiteral("scalar");
        channel.unit = QStringLiteral("J");
        return channel;
    }
    if (!parseChannelId(id, &channel.nodeId, &channel.quantity, &channel.axis))
        fail(QStringLiteral("INVALID_CHANNEL_ID"), QStringLiteral("channelId must identify a known node, quantity, and global axis."));
    channel.variableId = variableIdForQuantity(channel.quantity);
    channel.type = variableTypeForId(channel.variableId);
    channel.component = channel.axis == QLatin1String("X") ? 0U
                      : channel.axis == QLatin1String("Y") ? 1U : 2U;
    channel.unit = RVariable::getUnits(channel.type);
    for (const FieldDefinition &field : fieldDefinitions())
        if (field.type == channel.type) { channel.angular = field.angular; break; }

    const QJsonObject analysis = manifest.value(QStringLiteral("analysis")).toObject();
    if (analysis.value(QStringLiteral("type")).toString() != QLatin1String("structural-dynamics"))
        fail(QStringLiteral("UNSUPPORTED_ANALYSIS_MODE"),
             QStringLiteral("Series and summary are available only for structural-dynamics results."));
    if (!manifest.value(QStringLiteral("availableVariables")).toArray().contains(channel.variableId))
        fail(QStringLiteral("CHANNEL_UNAVAILABLE"), QStringLiteral("The requested native result field is unavailable."));
    const QJsonArray nodeIds = manifest.value(channel.angular ? QStringLiteral("rotationNodePhysicalIds")
                                                              : QStringLiteral("translationNodePhysicalIds")).toArray();
    bool nodeFound = false;
    for (const QJsonValue &value : nodeIds)
        if (uint(value.toDouble()) == channel.nodeId) { nodeFound = true; break; }
    if (!nodeFound)
        fail(QStringLiteral("CHANNEL_UNAVAILABLE"), QStringLiteral("The requested node physical identifier is unavailable."));
    if (arguments.contains(QStringLiteral("nodePhysicalId")))
    {
        const QJsonValue optionalId = arguments.value(QStringLiteral("nodePhysicalId"));
        const double raw = optionalId.toDouble(-1.0);
        if (!optionalId.isDouble() || !std::isfinite(raw) || std::floor(raw) != raw || raw != double(channel.nodeId))
            fail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("nodePhysicalId must match the node encoded by channelId."));
    }
    return channel;
}

ModelInfo readQueryFrame(const QString &root,
                         const QJsonObject &manifest,
                         const QJsonObject &frame,
                         RModel *model)
{
    ProfileTimer timing(ProfileFrame);
    const QString framePath = safeChildPath(root,
        QDir(root).filePath(frame.value(QStringLiteral("relativePath")).toString()),
        QStringLiteral("UNSAFE_RESULT_PATH"));
    const int recordNo = frame.value(QStringLiteral("recordNo")).toInt(-1);
    const ModelInfo info = inspectModel(framePath, recordNo,
        validateProvenance(frame.value(QStringLiteral("origin")).isObject()
            ? frame.value(QStringLiteral("origin")).toObject() : frameOrigin(manifest)),
        true, model, frame.value(QStringLiteral("sha256")).toString());
    if (info.analysisType != QLatin1String("structural-dynamics") ||
        !closeTime(info.timeS, frame.value(QStringLiteral("timeS")).toDouble()) ||
        info.nodeMapSha256 != frame.value(QStringLiteral("nodePhysicalIdMapSha256")).toString() ||
        info.nodeIds != idsFromJson(manifest.value(QStringLiteral("nodePhysicalIds")).toArray()) ||
        info.translationNodeIds != idsFromJson(manifest.value(QStringLiteral("translationNodePhysicalIds")).toArray()) ||
        info.rotationNodeIds != idsFromJson(manifest.value(QStringLiteral("rotationNodePhysicalIds")).toArray()))
        fail(QStringLiteral("RESULT_FRAME_METADATA_CHANGED"), QStringLiteral("A MODEL frame's persisted time or domain changed."));
    if(info.piezo && (manifest.value("nativeAcceptedIdentity").toObject()!=piezoIdentity(*info.piezo) || manifest.value("nativeAcceptedChannels").toArray()!=piezoChannels(*info.piezo)))
        fail(QStringLiteral("RESULT_FRAME_METADATA_CHANGED"),QStringLiteral("The actual native source, backend or named channel catalog differs from its manifest."));
    return info;
}

double valueFromModel(const RModel &model, const ModelInfo &info,
                      const ParsedQueryChannel &channel)
{
    if(!channel.nativeChannelId.isEmpty()){
        if(!info.piezo)fail(QStringLiteral("CHANNEL_UNAVAILABLE"),QStringLiteral("The accepted native piezo channel has no complete state authority."));
        for(const auto &signal:info.piezo->channels)if(signal.channelId==channel.nativeChannelId){
            if(signal.unit!=channel.unit || signal.quantity!=channel.quantity || signal.axis!=channel.axis || signal.nodeTarget!=channel.nodeTarget || signal.physicalNodeId!=channel.nodeId)
                fail(QStringLiteral("RESULT_FRAME_METADATA_CHANGED"),QStringLiteral("The accepted native signal identity or SI unit changed."));
            return signal.value;
        }
        fail(QStringLiteral("CHANNEL_UNAVAILABLE"),QStringLiteral("The complete accepted state has no requested named native signal."));
    }
    if(info.nativeMixed){
        const auto &state=model.getProblemSetup().getStructuralTrussDynamicsRestartData();
        const auto it=std::find(state.orderedPhysicalNodeIds.begin(),state.orderedPhysicalNodeIds.end(),channel.nodeId);
        if(it==state.orderedPhysicalNodeIds.end() || channel.angular || channel.controlWork)
            fail(QStringLiteral("CHANNEL_UNAVAILABLE"),QStringLiteral("The complete mixed state has no requested physical translation channel."));
        const auto &values=channel.quantity=="displacement"?state.q:channel.quantity=="velocity"?state.v:state.a;
        const size_t index=3*size_t(it-state.orderedPhysicalNodeIds.begin())+channel.component;
        if(index>=values.size() || !std::isfinite(values[index]))fail(QStringLiteral("INVALID_ACCEPTED_CHECKPOINT"),QStringLiteral("The complete mixed physical vector is invalid."));
        return values[index];
    }
    if (channel.controlWork)
    {
        const RStructuralDynamicsRestartData &checkpoint = model.getProblemSetup().getStructuralDynamicsRestartData();
        if (!checkpoint.controlAvailable || checkpoint.controlChannelIds.empty() ||
            checkpoint.cumulativeControlWork.size() != checkpoint.controlChannelIds.size())
            fail(QStringLiteral("CHANNEL_UNAVAILABLE"), QStringLiteral("This persisted accepted frame has no complete control work ledger."));
        // cumulativeControlWork is already physical joules (restart contract),
        // ordered by controlChannelIds. Aggregate every actuator without nodal
        // unit conversion, synthetic passive zeros, or controller recomputation.
        double scale = 0.0;
        for (double work : checkpoint.cumulativeControlWork)
        {
            if (!std::isfinite(work))
                fail(QStringLiteral("NONFINITE_RESULT_FIELD"), QStringLiteral("The persisted control work ledger contains a non-finite value."));
            scale = std::max(scale, std::fabs(work));
        }
        double sum = 0.0;
        double compensation = 0.0;
        for (double work : checkpoint.cumulativeControlWork)
        {
            const double adjusted = (scale == 0.0 ? 0.0 : work / scale) - compensation;
            const double next = sum + adjusted;
            compensation = (next - sum) - adjusted;
            sum = next;
        }
        const double value = scale * sum;
        if (!std::isfinite(value))
            fail(QStringLiteral("NONFINITE_RESULT_FIELD"), QStringLiteral("The aggregate persisted control work cannot be represented as finite joules."));
        return value;
    }
    const QVector<uint> &availableNodeIds = channel.angular ? info.rotationNodeIds : info.translationNodeIds;
    if (!availableNodeIds.contains(channel.nodeId))
        fail(QStringLiteral("CHANNEL_UNAVAILABLE"), QStringLiteral("The requested node does not carry the queried physical degrees of freedom."));
    const int nodeIndex = info.nodeIds.indexOf(channel.nodeId);
    if (nodeIndex < 0)
        fail(QStringLiteral("CHANNEL_UNAVAILABLE"), QStringLiteral("The requested node physical identifier is unavailable in this MODEL frame."));
    const uint nodePosition = uint(nodeIndex);
    const uint variablePosition = model.findVariable(channel.type);
    if (variablePosition == RConstants::eod)
        fail(QStringLiteral("CHANNEL_UNAVAILABLE"), QStringLiteral("The requested nodal field is missing from a frame."));
    const RVariable &variable = model.getVariable(variablePosition);
    if (variable.getApplyType() != R_VARIABLE_APPLY_NODE || variable.getNVectors() != 3 ||
        variable.getNValues() != model.getNNodes() || variable.getUnits() != channel.unit || channel.unit.isEmpty())
        fail(QStringLiteral("RESULT_FRAME_INVALID"), QStringLiteral("A requested field has invalid dimensions or units."));
    const double value = variable.getValue(channel.component, nodePosition);
    if (!std::isfinite(value))
        fail(QStringLiteral("NONFINITE_RESULT_FIELD"), QStringLiteral("A requested native result value is non-finite."));
    return value;
}

double valueAt(const QString &root,
               const QJsonObject &manifest,
               const QJsonObject &frame,
               const ParsedQueryChannel &channel)
{
    RModel model;
    const ModelInfo info = readQueryFrame(root, manifest, frame, &model);
    return valueFromModel(model, info, channel);
}

// Hash scopes are the exact QJsonDocument::Compact bytes of the ORIGINAL
// manifest origin/proof object, including private proof paths. Missing proof
// and unavailable legacy origin hash the literal UTF-8 bytes "null". These
// identities bind to the owned manifest; they are not hashes of sanitized DTOs.
QString snapshotIdentity(const QJsonValue &value)
{
    if (value.isUndefined() || value.isNull()) return digestBytes(QByteArrayLiteral("null"));
    if (!value.isObject())
        fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("A snapshot origin or proof must be an object or null."));
    return digestBytes(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
}

// sourceSnapshotRef is the only caller-shaped object crossing the snapshot
// boundary. Retain its frozen identity exactly, rejecting paths and excessive
// nesting/strings rather than silently rewriting or truncating provenance.
bool snapshotStringIsPath(const QString &value)
{
    const QString text = value.trimmed();
    // Use an explicit platform-independent policy: QFileInfo alone would let
    // Windows paths through on another host, and relative paths on all hosts.
    static const QRegularExpression drivePrefix(QStringLiteral("^[A-Za-z]:"));
    static const QRegularExpression versionedIdentifier(QStringLiteral("^[A-Za-z][A-Za-z0-9_.-]*/v[1-9][0-9]*$"));
    static const QRegularExpression fileName(QStringLiteral("^[^/\\\\]+\\.[A-Za-z0-9]{1,16}$"));
    if (text.startsWith(QStringLiteral("file:"), Qt::CaseInsensitive) ||
        drivePrefix.match(text).hasMatch() || text.contains(QLatin1Char('\\')) ||
        text.startsWith(QLatin1Char('/')) || text == QLatin1String(".") || text == QLatin1String(".."))
        return true;
    // Versioned schema/kind identities are inert identifiers, not filenames.
    // All other separators (including ./, ../ and nested relative files) are
    // rejected, identically in object keys, nested arrays, and string values.
    if (text.contains(QLatin1Char('/')))
        return !versionedIdentifier.match(text).hasMatch();
    return fileName.match(text).hasMatch();
}

void validateSnapshotReference(const QJsonValue &value, int depth = 0)
{
    if (depth > 16)
        fail(QStringLiteral("UNSUPPORTED_SIZE_LIMIT"), QStringLiteral("Snapshot source metadata exceeds its bounded nesting limit."));
    if (value.isObject())
    {
        const QJsonObject object = value.toObject();
        if (object.size() > 128)
            fail(QStringLiteral("UNSUPPORTED_SIZE_LIMIT"), QStringLiteral("Snapshot source metadata has too many fields."));
        for (auto it = object.constBegin(); it != object.constEnd(); ++it)
        {
            if (it.key().size() > 256 || it.key().contains(QStringLiteral("path"), Qt::CaseInsensitive) ||
                snapshotStringIsPath(it.key()))
                fail(QStringLiteral("INVALID_SNAPSHOT_PROVENANCE"), QStringLiteral("Snapshot source metadata cannot expose path fields."));
            validateSnapshotReference(it.value(), depth + 1);
        }
    }
    else if (value.isArray())
    {
        const QJsonArray array = value.toArray();
        if (array.size() > 128)
            fail(QStringLiteral("UNSUPPORTED_SIZE_LIMIT"), QStringLiteral("Snapshot source metadata has too many entries."));
        for (const QJsonValue &entry : array) validateSnapshotReference(entry, depth + 1);
    }
    else if (value.isString())
    {
        const QString text = value.toString();
        if (text.size() > 4096)
            fail(QStringLiteral("UNSUPPORTED_SIZE_LIMIT"), QStringLiteral("Snapshot source metadata contains an oversized string."));
        if (snapshotStringIsPath(text))
            fail(QStringLiteral("INVALID_SNAPSHOT_PROVENANCE"), QStringLiteral("Snapshot source metadata cannot expose filesystem paths."));
    }
    else if (value.isDouble() && !std::isfinite(value.toDouble()))
        fail(QStringLiteral("INVALID_SNAPSHOT_PROVENANCE"), QStringLiteral("Snapshot source metadata must contain finite numbers."));
}

QJsonObject querySnapshot(const QString &root, const QJsonObject &manifest,
                          const QString &manifestPath, const QString &manifestSha256,
                          const QJsonObject &arguments, const ValidatedHashLedger &validatedHashes)
{
    requireOnlyKeys(arguments, {QStringLiteral("channelIds")});
    const QJsonValue rawIds = arguments.value(QStringLiteral("channelIds"));
    const QJsonArray ids = rawIds.toArray();
    if (!rawIds.isArray() || ids.isEmpty() || ids.size() > MaxSnapshotChannels)
        fail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("channelIds must contain 1 through 16 unique existing channel IDs."));

    QSet<QString> seen;
    QVector<ParsedQueryChannel> channels;
    QJsonArray channelMetadata;
    for (const QJsonValue &rawId : ids)
    {
        const QString id = rawId.toString();
        if (!rawId.isString() || id.size() > 128 || seen.contains(id))
            fail(QStringLiteral("INVALID_ARGUMENTS"), QStringLiteral("channelIds must contain unique bounded strings."));
        const ParsedQueryChannel channel = resolveQueryChannel(manifest, {{QStringLiteral("channelId"), id}});
        channels.append(channel);
        seen.insert(id);
        channelMetadata.append(QJsonObject{{QStringLiteral("channelId"), id},
            {QStringLiteral("variableId"), channel.variableId},
            {QStringLiteral("quantity"), channel.quantity},
            {QStringLiteral("axis"), channel.axis}, {QStringLiteral("unit"), channel.unit},
            {QStringLiteral("nodeTarget"), channel.nodeTarget}});
    }
    const QJsonArray frames = manifest.value(QStringLiteral("frames")).toArray();
    if (frames.isEmpty() || frames.size() > MaxFrames)
        fail(QStringLiteral("UNSUPPORTED_FRAME_LIMIT"), QStringLiteral("Snapshot requires 1 through 10000 persisted frames."));
    const QJsonValue sourceRef = manifest.value(QStringLiteral("sourceSnapshotRef"));
    validateSnapshotReference(sourceRef);
    if (QJsonDocument(sourceRef.toObject()).toJson(QJsonDocument::Compact).size() > 64 * 1024)
        fail(QStringLiteral("UNSUPPORTED_SIZE_LIMIT"), QStringLiteral("Snapshot source reference exceeds 64 KiB."));

    QJsonObject response{{QStringLiteral("valid"), true}, {QStringLiteral("operation"), QStringLiteral("snapshot")},
        {QStringLiteral("apiVersion"), QStringLiteral("range.native-series-snapshot/v1")},
        {QStringLiteral("schemaId"), QStringLiteral("range.native-series-snapshot/v1")},
        {QStringLiteral("completed"), true}, {QStringLiteral("live"), false},
        {QStringLiteral("artifactId"), manifest.value(QStringLiteral("artifactId"))},
        {QStringLiteral("jobId"), manifest.value(QStringLiteral("jobId"))},
        {QStringLiteral("sourceKind"), manifest.value(QStringLiteral("sourceKind"))},
        {QStringLiteral("sourceSnapshotRef"), sourceRef},
        {QStringLiteral("proofScope"), manifest.value(QStringLiteral("proofScope"))},
        {QStringLiteral("manifestSha256"), manifestSha256},
        {QStringLiteral("frameCount"), frames.size()}, {QStringLiteral("channels"), channelMetadata}};
    if(manifest.contains("nativeAcceptedIdentity"))response.insert("nativeAcceptedCoverage",acceptedCoverage(frames));
    qint64 outputBytes = QJsonDocument(response).toJson(QJsonDocument::Compact).size() + 12;
    QJsonArray samples;
    for (const QJsonValue &rawFrame : frames)
    {
        const QJsonObject frame = rawFrame.toObject();
        // loadManifest validated record/time/order, all original hashes, and
        // ancestry before any sample is read. Parse each MODEL once for ALL
        // requested channels, retaining the existing checkpoint/domain checks.
        const QString originSha = snapshotIdentity(frame.value(QStringLiteral("origin")));
        const QString proofSha = snapshotIdentity(frame.value(QStringLiteral("historyProof")));
        RModel model;
        const ModelInfo info = readQueryFrame(root, manifest, frame, &model);
        QJsonArray values;
        for (const ParsedQueryChannel &channel : channels)
            values.append(valueFromModel(model, info, channel));
        // inspectModel hashes immediately before and after its only MODEL
        // read. Extraction below uses that parsed object; the final ledger
        // rechecks all files, including ancestry, before returning any DTO.
        const QJsonObject sample{{QStringLiteral("recordNo"), frame.value(QStringLiteral("recordNo"))},
            {QStringLiteral("timeS"), frame.value(QStringLiteral("timeS"))}, {QStringLiteral("modelSha256"), info.sha256},
            {QStringLiteral("originKind"), frame.value(QStringLiteral("originKind"))},
            {QStringLiteral("originSha256"), originSha}, {QStringLiteral("historyProofSha256"), proofSha},
            {QStringLiteral("values"), values}};
        outputBytes += QJsonDocument(sample).toJson(QJsonDocument::Compact).size() + 1;
        if (outputBytes > MaxSnapshotBytes)
            fail(QStringLiteral("UNSUPPORTED_SIZE_LIMIT"), QStringLiteral("Snapshot exceeds its 32 MiB output limit."));
        samples.append(sample);
    }
    // Recheck every unique file validated in this invocation, including the
    // original ancestor MODELs/manifests of reused history and the latest LINK.
    // The ledger is scoped to this call and never trusts timestamps. Capturing
    // is disabled so later observations cannot replace the initial identity.
    SnapshotHashGuard disableCapture(nullptr);
    ProfileTimer finalTiming(ProfileFinal);
    for (auto it = validatedHashes.constBegin(); it != validatedHashes.constEnd(); ++it)
    {
        const QFileInfo current(it.key());
        if (current.isSymLink() || !current.isFile() || current.canonicalFilePath() != it.value().canonicalPath ||
            hashFile(it.key(), it.value().maximumBytes, QStringLiteral("RESULT_CHANGED_DURING_READ")) != it.value().sha256)
            fail(QStringLiteral("RESULT_CHANGED_DURING_READ"), QStringLiteral("A validated snapshot artifact changed during extraction."));
    }
    const QString checkedManifest = safeChildPath(root, manifestPath, QStringLiteral("INVALID_MANIFEST_PATH"));
    if (hashFile(checkedManifest, MaxManifestBytes, QStringLiteral("INVALID_MANIFEST")) != manifestSha256)
        fail(QStringLiteral("STALE_MANIFEST_SHA256"), QStringLiteral("The manifest changed during snapshot extraction."));
    response.insert(QStringLiteral("frames"), samples);
    if (QJsonDocument(response).toJson(QJsonDocument::Compact).size() > MaxSnapshotBytes)
        fail(QStringLiteral("UNSUPPORTED_SIZE_LIMIT"), QStringLiteral("Snapshot exceeds its 32 MiB output limit."));
    return response;
}

QJsonObject failureJson(const QString &code, const QString &message)
{
    return QJsonObject{{QStringLiteral("valid"), false},
                       {QStringLiteral("code"), code},
                       {QStringLiteral("message"), message}};
}

const QString continuationManifestName = QStringLiteral("native-static-continuation.manifest.json");
const QString continuationManifestSchema = QStringLiteral("range.native-static-continuation/v1");
const QString continuationInvalid = QStringLiteral("INVALID_STATIC_CONTINUATION");
const QString continuationDigestMismatch = QStringLiteral("STATIC_CONTINUATION_DIGEST_MISMATCH");
constexpr qint64 maxContinuationReceiptBytes = 65536;
constexpr qint64 maxContinuationCheckpointBytes = 8192;
constexpr qint64 maxContinuationVerifiedBytes = 1024LL * 1024 * 1024;
constexpr int maxContinuationIncrements = 10000;

bool isContinuationId(const QString &id)
{
    static const QRegularExpression pattern(QStringLiteral("\\A[0-9a-f]{32}\\z"));
    return pattern.match(id).hasMatch();
}

QString continuationArtifactId(const QString &jobId, const QString &runId, const QString &packageSha256)
{
    const QByteArray seed = continuationManifestSchema.toUtf8() + '\n' + jobId.toUtf8() + '\n' +
                           runId.toLatin1() + '\n' + packageSha256.toLatin1();
    return QStringLiteral("artifact-") + digestBytes(seed).left(32);
}

struct ContinuationReceipt
{
    QJsonObject json;
    QString sha256;
    qint64 bytes = 0;
};

ContinuationReceipt readContinuationReceipt(const QString &path, qint64 maximumBytes,
                                              const QString &expectedSha256)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() <= 0 || file.size() > maximumBytes)
        fail(continuationInvalid, QStringLiteral("A static continuation receipt is unreadable or exceeds its byte limit."));
    const QByteArray bytes = file.read(maximumBytes + 1);
    if (bytes.isEmpty() || bytes.size() > maximumBytes || !file.atEnd() || file.error() != QFile::NoError)
        fail(continuationInvalid, QStringLiteral("A static continuation receipt changed size while being read."));
    const QString sha256 = digestBytes(bytes);
    if (!expectedSha256.isEmpty() && sha256 != expectedSha256)
        fail(continuationDigestMismatch, QStringLiteral("A static continuation receipt differs from its registered digest."));
    recordValidatedHash(path, sha256, maximumBytes);
    const auto document = QJsonDocument::fromJson(bytes);
    if (!document.isObject())
        fail(continuationInvalid, QStringLiteral("A static continuation receipt must be a JSON object."));
    return {document.object(), sha256, bytes.size()};
}

struct ContinuationPointFile
{
    QJsonObject point;
    QString modelPath;
    QString checkpointPath;
    QString checkpointSha256;
};

struct ContinuationFiles
{
    QString contextSha256;
    QString cursorSha256;
    QString sourcePath;
    QJsonObject settings;
    QVector<ContinuationPointFile> points;
};

ContinuationFiles readContinuationFiles(const QString &root, const QString &runId,
                                        const QString &sourceSha256, const QString &solverSha256,
                                        const QString &expectedContextSha256 = {},
                                        const QString &expectedCursorSha256 = {})
{
    const QDir directory(root);
    const auto context = readContinuationReceipt(safeChildPath(root, directory.filePath("run.json"), continuationInvalid),
                                                  maxContinuationReceiptBytes, expectedContextSha256);
    const auto settings = context.json.value("settings").toObject();
    const int finalSequence = settings.value("acceptedIncrements").toInt(-1);
    const double increment = settings.value("arcIncrement").toDouble(-1.0);
    const QString sourceName = context.json.value("sourceFile").toString();
    if (context.json.size() != 6 || context.json.value("schema") != QJsonValue("range.static-continuation-run/v1") ||
        context.json.value("runId") != QJsonValue(runId) || context.json.value("sourceSha256") != QJsonValue(sourceSha256) ||
        context.json.value("runtimeSha256") != QJsonValue(solverSha256))
        fail(QStringLiteral("STATIC_CONTINUATION_JOB_MISMATCH"),
             QStringLiteral("The static run differs from the registered job, input or solver executable."));
    if (settings.size() != 6 || settings.value("enabled") != QJsonValue(true) ||
        finalSequence <= 0 || finalSequence > maxContinuationIncrements || !std::isfinite(increment) || increment <= 0.0 ||
        (sourceName != QLatin1String("source.ram") && sourceName != QLatin1String("source.rbm")))
        fail(continuationInvalid, QStringLiteral("The static run settings or frozen source file name are invalid."));

    qint64 remainingBytes = maxContinuationVerifiedBytes - context.bytes;
    const auto verifyFile = [&remainingBytes](const QString &path, qint64 maximum, const QString &expected)
    {
        const qint64 limit = std::min(remainingBytes, maximum);
        const QFileInfo info(path);
        if (info.size() <= 0)
            fail(continuationInvalid, QStringLiteral("A static continuation file is empty."));
        if (!isSha256(expected) || hashFile(path, limit, continuationInvalid) != expected)
            fail(continuationDigestMismatch, QStringLiteral("A static continuation file differs from its registered digest."));
        remainingBytes -= info.size();
    };
    const QString sourcePath = safeChildPath(root, directory.filePath(sourceName), continuationInvalid);
    verifyFile(sourcePath, MaxFrameBytes, sourceSha256);
    const QString pointsRoot = canonicalDirectory(directory.filePath("points"));
    if (QFileInfo(pointsRoot).absolutePath() != root)
        fail(continuationInvalid, QStringLiteral("The static points directory must be a direct child of the run."));
    const auto cursor = readContinuationReceipt(safeChildPath(root, directory.filePath("accepted.json"), continuationInvalid),
                                                 std::min(remainingBytes, maxContinuationReceiptBytes), expectedCursorSha256);
    remainingBytes -= cursor.bytes;
    if (cursor.json.value("sequence").toInt(-1) != finalSequence)
        fail(QStringLiteral("STATIC_CONTINUATION_INCOMPLETE"), QStringLiteral("The accepted path did not reach the frozen target."));

    ContinuationFiles result{context.sha256, cursor.sha256, sourcePath, settings,
                             QVector<ContinuationPointFile>(finalSequence + 1)};
    QJsonObject pointer = cursor.json;
    double nextArcLength = 0.0;
    for (int sequence = finalSequence; sequence >= 0; --sequence)
    {
        const QString receiptSha256 = pointer.value("pointSha256").toString();
        const QString pointName = pointer.value("pointDirectory").toString();
        const QString prefix = QStringLiteral("%1-").arg(sequence,5,10,QLatin1Char('0'));
        if (pointer.size() != 5 || pointer.value("schema") != QJsonValue("range.static-continuation-latest/v1") ||
            pointer.value("runId") != QJsonValue(runId) || pointer.value("sequence").toInt(-1) != sequence ||
            !isSha256(receiptSha256) || !pointName.startsWith(prefix) || !isContinuationId(pointName.mid(prefix.size())))
            fail(continuationInvalid, QStringLiteral("An accepted static pointer has invalid identity or sequence."));
        const QString pointRoot = canonicalDirectory(QDir(pointsRoot).filePath(pointName));
        if (QFileInfo(pointRoot).absolutePath() != pointsRoot)
            fail(continuationInvalid, QStringLiteral("An accepted static directory must be a direct child of points."));
        const QDir pointDirectory(pointRoot);
        const auto receipt = readContinuationReceipt(safeChildPath(pointRoot, pointDirectory.filePath("point.json"), continuationInvalid),
                                                      std::min(remainingBytes, maxContinuationReceiptBytes), receiptSha256);
        remainingBytes -= receipt.bytes;
        const auto &record = receipt.json;
        const auto previous = record.value("previous");
        const double arcLength = record.value("arcLength").toDouble(-1.0);
        const double residual = record.value("equilibriumResidualN").toDouble(-1.0);
        const int corrections = record.value("correctionIterations").toInt(-1);
        if (record.size() != 13 || record.value("schema") != QJsonValue("range.static-continuation-point/v1") ||
            record.value("sequence").toInt(-1) != sequence || record.value("runId") != QJsonValue(runId) ||
            record.value("sourceSha256") != QJsonValue(sourceSha256) || record.value("runtimeSha256") != QJsonValue(solverSha256) ||
            record.value("increment") != QJsonValue(sequence == 0 ? 0.0 : increment) ||
            !std::isfinite(arcLength) || arcLength < 0.0 || !std::isfinite(residual) || residual < 0.0 ||
            !record.value("loadFactor").isDouble() || !std::isfinite(record.value("loadFactor").toDouble()) ||
            corrections < 0 || corrections > 1000 ||
            (sequence == 0 ? (arcLength != 0.0 || record.value("loadFactor").toDouble() != 0.0 ||
                              corrections != 0 || !previous.isNull())
                           : (arcLength == 0.0 || !previous.isObject())) ||
            (sequence < finalSequence && (arcLength >= nextArcLength || arcLength + increment != nextArcLength)))
            fail(continuationInvalid, QStringLiteral("An accepted static point is inconsistent with the frozen run or its predecessor."));
        const QString modelSha256 = record.value("modelSha256").toString();
        const QString modelPath = safeChildPath(pointRoot, pointDirectory.filePath("model.rbm"), continuationInvalid);
        const QString checkpointPath = safeChildPath(pointRoot, pointDirectory.filePath("accepted.arc"), continuationInvalid);
        const QString checkpointSha256 = record.value("checkpointSha256").toString();
        verifyFile(modelPath, MaxFrameBytes, modelSha256);
        verifyFile(checkpointPath, maxContinuationCheckpointBytes, checkpointSha256);
        result.points[sequence] = {{{"sequence", sequence}, {"arcLength", arcLength},
            {"increment", record.value("increment")}, {"loadFactor", record.value("loadFactor")},
            {"equilibriumResidualN", residual}, {"correctionIterations", corrections},
            {"pointSha256", receiptSha256}, {"modelSha256", modelSha256}}, modelPath, checkpointPath, checkpointSha256};
        nextArcLength = arcLength;
        pointer = previous.toObject();
    }
    return result;
}

QJsonObject continuationSettings(const RStructuralStaticContinuationSetup &setup)
{
    return {{"enabled", setup.enabled}, {"displacementScaleM", setup.displacementScaleM},
        {"arcIncrement", setup.arcIncrement}, {"normalizedTolerance", setup.normalizedTolerance},
        {"acceptedIncrements", double(setup.acceptedIncrements)}, {"maximumCorrections", double(setup.maximumCorrections)}};
}

void readContinuationPointModel(const ContinuationPointFile &entry, const QJsonObject &settings, RModel &model)
{
    readNativeModelSnapshot(entry.modelPath, entry.point.value("modelSha256").toString(), model);
    if (continuationSettings(model.getProblemSetup().getStructuralStaticContinuationSetup()) != settings ||
        model.getProblemTaskTree().getProblemTypeMask() != R_PROBLEM_STRESS || model.getTimeSolver().getEnabled() ||
        model.findVariable(R_VARIABLE_DISPLACEMENT) == RConstants::eod)
        fail(continuationInvalid, QStringLiteral("The point MODEL lacks its static displacement field or frozen continuation setup."));
}

void certifyContinuationMechanics(const ContinuationFiles &files, const RModel &source)
{
    const QString errorCode = QStringLiteral("STATIC_CONTINUATION_CERTIFICATION_FAILED");
    const auto &setup = source.getProblemSetup().getStructuralStaticContinuationSetup();
    try
    {
        RStructuralTrussArcLength run(source, {setup.displacementScaleM, setup.normalizedTolerance});
        for (const auto &entry : files.points)
        {
            QFile checkpoint(entry.checkpointPath);
            if (!checkpoint.open(QIODevice::ReadOnly))
                fail(errorCode, QStringLiteral("An accepted checkpoint could not be read for mechanical certification."));
            const auto bytes = checkpoint.read(maxContinuationCheckpointBytes + 1);
            if (bytes.isEmpty() || bytes.size() > maxContinuationCheckpointBytes || !checkpoint.atEnd() ||
                checkpoint.error() != QFile::NoError || digestBytes(bytes) != entry.checkpointSha256)
                fail(continuationDigestMismatch, QStringLiteral("An accepted checkpoint changed during mechanical certification."));
            const auto before = run.accepted();
            run.restore(bytes);
            const auto &point = run.accepted();
            if (entry.point.value("sequence") != QJsonValue(double(point.sequence)) ||
                entry.point.value("arcLength") != QJsonValue(point.arcLength) ||
                entry.point.value("increment") != QJsonValue(point.lastIncrement) ||
                entry.point.value("loadFactor") != QJsonValue(point.coordinates.back()) ||
                entry.point.value("equilibriumResidualN") != QJsonValue(point.equilibriumResidualN) ||
                entry.point.value("correctionIterations") != QJsonValue(double(point.correctionIterations)) ||
                (point.sequence > 0 && (before.sequence + 1 != point.sequence ||
                    before.coordinates != point.previousCoordinates || before.tangent != point.previousTangent ||
                    before.arcLength + point.lastIncrement != point.arcLength)))
                fail(errorCode, QStringLiteral("An accepted path receipt differs from its mechanical checkpoint or predecessor."));
            RModel model;
            readContinuationPointModel(entry, files.settings, model);
            run.verifyResultModel(model);
        }
    }
    catch (const BrokerFailure &) { throw; }
    catch (...)
    {
        fail(errorCode, QStringLiteral("An accepted static checkpoint or MODEL failed mechanical certification."));
    }
}

struct LoadedContinuation
{
    QJsonObject manifest;
    ContinuationFiles files;
};

LoadedContinuation loadContinuation(const QString &manifestPath, const QString &expectedSha256, const QString &jobId)
{
    if (!isSha256(expectedSha256))
        fail(QStringLiteral("INVALID_EXPECTED_SHA256"), QStringLiteral("A static path requires its published manifest digest."));
    const QFileInfo info(manifestPath);
    const QString root = canonicalDirectory(info.absolutePath());
    if (info.fileName() != continuationManifestName)
        fail(continuationInvalid, QStringLiteral("A static path requires the registered manifest file name."));
    const auto receipt = readContinuationReceipt(safeChildPath(root, manifestPath, continuationInvalid),
                                                  maxContinuationReceiptBytes, expectedSha256);
    const auto &manifest = receipt.json;
    const QString runId = manifest.value("runId").toString();
    const QString inputSha256 = manifest.value("inputSnapshotSha256").toString();
    const QString solverSha256 = manifest.value("solverExecutableSha256").toString();
    const QString contextSha256 = manifest.value("runSha256").toString();
    const QString cursorSha256 = manifest.value("acceptedSha256").toString();
    const QString packageSha256 = manifest.value("inputPackageSha256").toString();
    if (manifest.value("jobId") != QJsonValue(jobId) || jobId.isEmpty())
        fail(QStringLiteral("STATIC_CONTINUATION_JOB_MISMATCH"), QStringLiteral("The static result was published for a different job."));
    if (manifest.size() != 11 || manifest.value("schema") != QJsonValue(continuationManifestSchema) ||
        manifest.value("artifactId") != QJsonValue(continuationArtifactId(jobId, runId, packageSha256)) ||
        manifest.value("sourceSnapshotRef").toObject().isEmpty() || !isSha256(packageSha256) || !isContinuationId(runId) ||
        !isSha256(inputSha256) || !isSha256(solverSha256) || !isSha256(contextSha256) || !isSha256(cursorSha256))
        fail(continuationInvalid, QStringLiteral("The static result manifest lacks its registered identities."));
    auto files = readContinuationFiles(root, runId, inputSha256, solverSha256, contextSha256, cursorSha256);
    if (manifest.value("targetSequence").toInt(-1) != files.points.size() - 1)
        fail(continuationInvalid, QStringLiteral("The static result manifest has a different final sequence."));
    return {manifest, std::move(files)};
}

} // namespace

RNativeResultBroker::PublishResult RNativeResultBroker::publishResult(
    const QString &resultDirectory,
    const QString &latestArtifactPath,
    const QJsonObject &provenanceObject)
{
    PublishResult result;
    NativeReaderScope readerScope;
    ValidatedHashLedger validatedFiles;
    SnapshotHashGuard captureFiles(&validatedFiles);
    try
    {
        const QString root = canonicalDirectory(resultDirectory);
        const QString logicalPath = safeChildPath(root,
            QFileInfo(latestArtifactPath).isAbsolute() ? latestArtifactPath : QDir(root).filePath(latestArtifactPath),
            QStringLiteral("UNSAFE_RESULT_PATH"));
        const Provenance provenance = validateProvenance(provenanceObject);
        const QHash<int, QJsonObject> reusedHistory = validateReusedHistory(provenanceObject);
        const QFileInfo logicalInfo(logicalPath);
        const QString logicalShaBefore = hashFile(logicalPath, MaxFrameBytes,
                                                   QStringLiteral("INVALID_LATEST_ARTIFACT"));
        const RFileHeader logicalHeader = readHeader(logicalPath);
        QString terminalPath;
        QString logicalType;
        const qint64 logicalMaxBytes = logicalHeader.getType() == R_FILE_TYPE_MODEL
            ? MaxFrameBytes : 1024 * 1024;
        if (logicalInfo.size() <= 0 || logicalInfo.size() > logicalMaxBytes)
            fail(QStringLiteral("INVALID_LATEST_ARTIFACT"),
                 QStringLiteral("The latest artifact exceeds its explicit native file size limit."));
        const QString logicalSha = hashFile(logicalPath, logicalMaxBytes, QStringLiteral("INVALID_LATEST_ARTIFACT"));
        if (logicalSha != logicalShaBefore)
            fail(QStringLiteral("RESULT_CHANGED_DURING_READ"),
                 QStringLiteral("The logical latest artifact changed while the broker was reading it."));
        if (logicalHeader.getType() == R_FILE_TYPE_LINK)
        {
            logicalType = QStringLiteral("LINK");
            terminalPath = resolveLinkTarget(root, logicalPath, logicalHeader);
        }
        else if (logicalHeader.getType() == R_FILE_TYPE_MODEL)
        {
            logicalType = QStringLiteral("MODEL");
            terminalPath = safeChildPath(root, logicalPath, QStringLiteral("UNSAFE_RESULT_PATH"));
        }
        else
        {
            fail(QStringLiteral("INVALID_LATEST_ARTIFACT"),
                 QStringLiteral("The latest artifact must be a native LINK or MODEL."));
        }
        const QFileInfo terminalInfo(terminalPath);
        if (terminalInfo.size() <= 0 || terminalInfo.size() > MaxFrameBytes)
            fail(QStringLiteral("UNSUPPORTED_FRAME_SIZE"), QStringLiteral("The terminal MODEL exceeds 256 MiB."));
        if (QFileInfo(terminalPath).suffix() != QFileInfo(logicalPath).suffix())
            fail(QStringLiteral("INVALID_RESULT_LINK"), QStringLiteral("The logical artifact and terminal MODEL extensions must match."));
        const QFileInfo terminalName(terminalPath);
        static const QRegularExpression numberedName(QStringLiteral("-(\\d{5,10})\\.(ram|rbm)$"));
        const QRegularExpressionMatch targetMatch = numberedName.match(terminalName.fileName());
        if (!targetMatch.hasMatch())
            fail(QStringLiteral("UNSUPPORTED_RESULT_NAME"),
                 QStringLiteral("The terminal native MODEL must be a numbered 5-digit record."));
        bool recordParsed = false;
        const int linkedRecordNo = targetMatch.captured(1).toInt(&recordParsed);
        if (!recordParsed || linkedRecordNo > 1000000)
            fail(QStringLiteral("INVALID_RECORD_NAME"), QStringLiteral("The terminal MODEL record number is invalid."));

        const ModelInfo terminalModelInfo = inspectModel(terminalPath, linkedRecordNo, provenance, true);
        const QString terminalSha = terminalModelInfo.sha256;
        if (logicalType == QLatin1String("MODEL") && logicalSha != terminalSha)
            fail(QStringLiteral("RESULT_CHANGED_DURING_READ"),
                 QStringLiteral("The raw logical MODEL changed while the broker was reading it."));
        if (logicalType == QLatin1String("LINK") &&
            hashFile(logicalPath, logicalMaxBytes, QStringLiteral("INVALID_LATEST_ARTIFACT")) != logicalSha)
            fail(QStringLiteral("RESULT_CHANGED_DURING_READ"),
                 QStringLiteral("The logical LINK changed while the broker was reading it."));
        const QString terminalAnalysisType = terminalModelInfo.analysisType;
        if (logicalType == QLatin1String("MODEL") && terminalAnalysisType != QLatin1String("static"))
            fail(QStringLiteral("LATEST_ARTIFACT_NOT_LINK"),
                 QStringLiteral("A raw terminal MODEL can identify a single static result; modal and dynamics require the logical LINK."));
        QVector<NumberedFile> actualFiles;
        QVector<QJsonObject> frameObjects;
        QVector<uint> canonicalNodeIds = terminalModelInfo.nodeIds;
        QSet<QString> sharedVariables = terminalModelInfo.variables;

        if (terminalAnalysisType == QLatin1String("structural-dynamics"))
        {
            actualFiles = enumerateNumberedModels(root, logicalPath, terminalPath);
            frameObjects.reserve(actualFiles.size());
            sharedVariables.clear();
            bool firstFrame = true;
            double previousTime = -std::numeric_limits<double>::infinity();
            for (const NumberedFile &file : actualFiles)
            {
                const QJsonObject proof = reusedHistory.value(file.recordNo);
                const ModelInfo frame = inspectModel(file.path, file.recordNo,
                    proof.value(QStringLiteral("origin")).isObject()
                        ? validateProvenance(proof.value(QStringLiteral("origin")).toObject()) : provenance,
                    true, nullptr, proof.value(QStringLiteral("sha256")).toString());
                if (!proof.isEmpty() && proof.value(QStringLiteral("relativePath")).toString() != file.relativePath)
                    fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("The reused frame path does not match the copied history proof."));
                if (frame.analysisType != terminalAnalysisType || frame.nodeIds != canonicalNodeIds ||
                    frame.meshFingerprint != terminalModelInfo.meshFingerprint ||
                    frame.translationNodeIds != terminalModelInfo.translationNodeIds ||
                    frame.rotationNodeIds != terminalModelInfo.rotationNodeIds || frame.timeS <= previousTime)
                    fail(QStringLiteral("INCONSISTENT_FRAME_METADATA"),
                         QStringLiteral("Numbered MODEL frames disagree on analysis, physical node order, or actual time."));
                if(bool(frame.piezo)!=bool(terminalModelInfo.piezo) || (frame.piezo &&
                   (piezoIdentity(*frame.piezo)!=piezoIdentity(*terminalModelInfo.piezo) || piezoChannels(*frame.piezo)!=piezoChannels(*terminalModelInfo.piezo))))
                    fail(QStringLiteral("INCONSISTENT_FRAME_METADATA"),QStringLiteral("Native frames differ in certified configuration, backend or named port metadata."));
                previousTime = frame.timeS;
                if (firstFrame)
                {
                    sharedVariables = frame.variables;
                    firstFrame = false;
                }
                else
                {
                    for (auto it = sharedVariables.begin(); it != sharedVariables.end(); )
                    {
                        if (!frame.variables.contains(*it)) it = sharedVariables.erase(it);
                        else ++it;
                    }
                }
                QJsonObject frameObject{{QStringLiteral("recordNo"), file.recordNo},
                    {QStringLiteral("timeS"), frame.timeS},
                    {QStringLiteral("relativePath"), file.relativePath},
                    {QStringLiteral("sha256"), frame.sha256},
                    {QStringLiteral("nodePhysicalIdMapSha256"), frame.nodeMapSha256},
                    {QStringLiteral("originKind"), proof.isEmpty() ? QJsonValue(QStringLiteral("produced")) : proof.value(QStringLiteral("originKind"))},
                    {QStringLiteral("origin"), proof.isEmpty() ? QJsonValue(frameOrigin(provenanceObject)) : proof.value(QStringLiteral("origin"))}};
                if (!proof.isEmpty()) frameObject.insert(QStringLiteral("historyProof"), proof);
                frameObjects.append(frameObject);
            }
            if (frameObjects.isEmpty() || frameObjects.last().value(QStringLiteral("relativePath")).toString() !=
                    QFileInfo(terminalPath).fileName())
                fail(QStringLiteral("INVALID_RESULT_LINK"),
                     QStringLiteral("The latest LINK target must be the final accepted dynamics frame."));
        }
        else if (terminalAnalysisType == QLatin1String("static"))
        {
            if (linkedRecordNo != 0)
                fail(QStringLiteral("RECORD_STEP_MISMATCH"), QStringLiteral("Static results must use record number zero."));
        }
        else if (terminalAnalysisType == QLatin1String("modal"))
        {
            if (terminalModelInfo.modeIndex < 0 || linkedRecordNo != terminalModelInfo.modeIndex + 1)
                fail(QStringLiteral("RECORD_STEP_MISMATCH"), QStringLiteral("The latest modal record does not match its persisted mode."));
        }

        QJsonArray nodeIds = idsToJson(canonicalNodeIds);
        const QString nodeMapSha = physicalMapSha256(nodeIds);
        QJsonArray variables;
        const QStringList sortedVariables = sortedVariableIds(sharedVariables);
        for (const QString &variableId : sortedVariables) variables.append(variableId);

        const QString artifactId = artifactIdFor(provenance);
        const QString manifestPath = QDir(root).filePath(ManifestName);
        const QFileInfo manifestInfo(manifestPath);
        if (manifestInfo.exists() || manifestInfo.isSymLink())
            fail(QStringLiteral("MANIFEST_ALREADY_PUBLISHED"),
                 QStringLiteral("The result manifest is immutable and already exists."));
        const QString lockPath = manifestPath + QStringLiteral(".lock");
        if (QFileInfo(lockPath).isSymLink())
            fail(QStringLiteral("UNSAFE_MANIFEST_PATH"), QStringLiteral("The manifest lock path cannot be a symbolic link."));
        QLockFile lock(lockPath);
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0))
            fail(QStringLiteral("MANIFEST_PUBLICATION_BUSY"), QStringLiteral("Another publisher is using this result directory."));
        if (QFileInfo(manifestPath).exists())
            fail(QStringLiteral("MANIFEST_ALREADY_PUBLISHED"),
                 QStringLiteral("The result manifest is immutable and already exists."));

        QJsonObject analysis{{QStringLiteral("domain"), QStringLiteral("structural-fe")},
                             {QStringLiteral("type"), terminalAnalysisType}};
        if (terminalModelInfo.modeIndex >= 0)
            analysis.insert(QStringLiteral("modeIndex"), terminalModelInfo.modeIndex);
        else
            analysis.insert(QStringLiteral("modeIndex"), QJsonValue(QJsonValue::Null));
        const QJsonArray framesArray = [&frameObjects]()
        {
            QJsonArray array;
            for (const QJsonObject &frame : frameObjects) array.append(frame);
            return array;
        }();
        QJsonObject manifest{
            {QStringLiteral("apiVersion"), ManifestApiVersion},
            {QStringLiteral("artifactId"), artifactId},
            {QStringLiteral("jobId"), provenance.jobId},
            {QStringLiteral("sourceKind"), provenance.sourceKind},
            {QStringLiteral("mode"), provenance.mode},
            {QStringLiteral("validationScope"), QStringLiteral("caller-file-owner")},
            {QStringLiteral("sampleScope"), terminalAnalysisType == QLatin1String("structural-dynamics")
                ? QStringLiteral("all-persisted-numbered-model-records")
                : QStringLiteral("single-terminal-model")},
            {QStringLiteral("proofScope"), provenanceObject.value(QStringLiteral("proofScope"))},
            {QStringLiteral("sourceRuntimeStamp"), provenanceObject.value(QStringLiteral("sourceRuntimeStamp"))},
            {QStringLiteral("sourceSnapshotRef"), provenanceObject.value(QStringLiteral("sourceSnapshotRef"))},
            {QStringLiteral("inputSnapshotSha256"), provenanceObject.value(QStringLiteral("inputSnapshotSha256"))},
            {QStringLiteral("inputPackageSha256"), provenanceObject.value(QStringLiteral("inputPackageSha256"))},
            {QStringLiteral("runtime"), provenanceObject.value(QStringLiteral("runtime"))},
            {QStringLiteral("control"), provenanceObject.value(QStringLiteral("control"))},
            {QStringLiteral("analysis"), analysis},
            {QStringLiteral("logicalLatest"), QJsonObject{
                {QStringLiteral("relativePath"), QFileInfo(logicalPath).fileName()},
                {QStringLiteral("sha256"), logicalSha},
                {QStringLiteral("type"), logicalType}}},
            {QStringLiteral("terminalModel"), QJsonObject{
                {QStringLiteral("relativePath"), QFileInfo(terminalPath).fileName()},
                {QStringLiteral("sha256"), terminalSha},
                {QStringLiteral("recordNo"), linkedRecordNo}}},
            {QStringLiteral("nodePhysicalIds"), nodeIds},
            {QStringLiteral("translationNodePhysicalIds"), idsToJson(terminalModelInfo.translationNodeIds)},
            {QStringLiteral("rotationNodePhysicalIds"), idsToJson(terminalModelInfo.rotationNodeIds)},
            {QStringLiteral("nodePhysicalIdMapSha256"), nodeMapSha},
            {QStringLiteral("availableVariables"), variables},
            {QStringLiteral("reusedHistory"), provenanceObject.value(QStringLiteral("reusedHistory")).toArray()},
            {QStringLiteral("frames"), framesArray}
        };
        if(terminalModelInfo.piezo){manifest.insert("nativeAcceptedIdentity",piezoIdentity(*terminalModelInfo.piezo));manifest.insert("nativeAcceptedChannels",piezoChannels(*terminalModelInfo.piezo));manifest.insert("nativeAcceptedCoverage",acceptedCoverage(framesArray));}
        validateManifestShape(root, manifest);
        const QJsonObject compactManifest = compactManifestOrigins(manifest);
        // Apply the same bounded normalization before publication as on reads.
        if (normalizeManifestOrigins(compactManifest) != manifest)
            fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("Compact publication changed original provenance."));
        const QByteArray manifestBytes = QJsonDocument(compactManifest).toJson(QJsonDocument::Compact);
        if (manifestBytes.size() > MaxManifestBytes)
            fail(QStringLiteral("UNSUPPORTED_MANIFEST_SIZE"),
                 QStringLiteral("The validated frame index exceeds the 16 MiB manifest limit."));

        recheckValidatedFiles(validatedFiles);
        QSaveFile output(manifestPath);
        output.setDirectWriteFallback(false);
        if (!output.open(QIODevice::WriteOnly) || output.write(manifestBytes) != manifestBytes.size() || !output.commit())
            fail(QStringLiteral("MANIFEST_PUBLISH_FAILED"), QStringLiteral("The immutable result manifest could not be committed atomically."));

        result.valid = true;
        result.code = QStringLiteral("PUBLISHED");
        result.message = QStringLiteral("The hash-bound native result manifest was published.");
        result.manifestPath = manifestPath;
        result.manifestSha256 = digestBytes(manifestBytes);
        result.artifactId = artifactId;
        result.manifest = manifest;
    }
    catch (const BrokerFailure &failure)
    {
        result.code = failure.code;
        result.message = failure.message;
    }
    catch (const std::exception &exception)
    {
        result.code = QStringLiteral("NATIVE_RESULT_ERROR");
        result.message = QString::fromUtf8(exception.what());
    }
    catch (...)
    {
        result.code = QStringLiteral("NATIVE_RESULT_ERROR");
        result.message = QStringLiteral("Native result publication failed.");
    }
    return result;
}

RNativeResultBroker::PublishResult RNativeResultBroker::publishStaticContinuation(
    const QString &resultDirectory, const QJsonObject &provenanceObject,
    const QString &expectedRunId, const QString &expectedSolverSha256)
{
    PublishResult result;
    NativeReaderScope readerScope;
    ValidatedHashLedger validatedFiles;
    SnapshotHashGuard capture(&validatedFiles);
    try
    {
        const auto provenance = validateProvenance(provenanceObject);
        if (provenance.controlEnabled || !isContinuationId(expectedRunId) || !isSha256(expectedSolverSha256))
            fail(QStringLiteral("INVALID_PROVENANCE"),
                 QStringLiteral("A passive static path requires its frozen run ID and solver executable digest."));
        const QString inputSha256 = provenance.json.value("inputSnapshotSha256").toString();
        const QString root = canonicalDirectory(resultDirectory);
        const QString manifestPath = safeChildPath(root, QDir(root).filePath(continuationManifestName),
                                                   continuationInvalid, false);
        const QString lockPath = manifestPath + QStringLiteral(".lock");
        if (QFileInfo(lockPath).isSymLink())
            fail(continuationInvalid, QStringLiteral("The static result manifest lock cannot be a symbolic link."));
        QLockFile lock(lockPath);
        lock.setStaleLockTime(0);
        if (!lock.tryLock(0))
            fail(QStringLiteral("MANIFEST_PUBLICATION_BUSY"), QStringLiteral("Another publisher is using this static run."));
        const QFileInfo manifestInfo(manifestPath);
        if (manifestInfo.exists() || manifestInfo.isSymLink())
            fail(QStringLiteral("MANIFEST_ALREADY_PUBLISHED"), QStringLiteral("The static result manifest is immutable."));

        const auto files = readContinuationFiles(root, expectedRunId, inputSha256, expectedSolverSha256);
        RModel sourceModel;
        readNativeModelSnapshot(files.sourcePath, inputSha256, sourceModel);
        const auto &sourceSetup = sourceModel.getProblemSetup().getStructuralStaticContinuationSetup();
        sourceSetup.validate();
        if (continuationSettings(sourceSetup) != files.settings ||
            sourceModel.getProblemTaskTree().getProblemTypeMask() != R_PROBLEM_STRESS || sourceModel.getTimeSolver().getEnabled())
            fail(continuationInvalid, QStringLiteral("The run settings differ from its frozen static MODEL."));
        certifyContinuationMechanics(files, sourceModel);
        const QString artifactId = continuationArtifactId(provenance.jobId, expectedRunId, provenance.inputPackageSha256);
        const QJsonObject manifest{{"schema", continuationManifestSchema}, {"artifactId", artifactId},
            {"jobId", provenance.jobId}, {"runId", expectedRunId},
            {"inputSnapshotSha256", inputSha256}, {"inputPackageSha256", provenance.inputPackageSha256},
            {"sourceSnapshotRef", provenance.json.value("sourceSnapshotRef")}, {"solverExecutableSha256", expectedSolverSha256},
            {"runSha256", files.contextSha256}, {"acceptedSha256", files.cursorSha256},
            {"targetSequence", int(files.points.size() - 1)}};
        const QByteArray bytes = QJsonDocument(manifest).toJson(QJsonDocument::Compact);
        if (bytes.size() > maxContinuationReceiptBytes)
            fail(continuationInvalid, QStringLiteral("The static result manifest exceeds its byte limit."));
        recheckValidatedFiles(validatedFiles);
        QSaveFile output(manifestPath);
        output.setDirectWriteFallback(false);
        if (!output.open(QIODevice::WriteOnly) || output.write(bytes) != bytes.size() || !output.commit())
            fail(QStringLiteral("MANIFEST_PUBLISH_FAILED"), QStringLiteral("Could not atomically publish the static result manifest."));
        result = {true, QStringLiteral("PUBLISHED"), QStringLiteral("The hash-bound static result manifest was published."),
                  manifestPath, digestBytes(bytes), artifactId, manifest};
    }
    catch (const BrokerFailure &failure)
    {
        result.code = failure.code;
        result.message = failure.message;
    }
    catch (...)
    {
        result.code = QStringLiteral("NATIVE_RESULT_ERROR");
        result.message = QStringLiteral("Static continuation publication failed.");
    }
    return result;
}

QJsonObject RNativeResultBroker::queryStaticContinuation(
    const QString &manifestPath, const QString &expectedManifestSha256,
    const QString &expectedJobId, int offset, int limit)
{
    ValidatedHashLedger validatedFiles;
    SnapshotHashGuard capture(&validatedFiles);
    try
    {
        if (offset < 0 || limit < 1 || limit > MaxPageSize)
            fail(QStringLiteral("INVALID_PAGE"), QStringLiteral("Static path pages require a nonnegative offset and a limit of 1 through 200."));
        const auto loaded = loadContinuation(manifestPath, expectedManifestSha256, expectedJobId);
        const int total = int(loaded.files.points.size());
        if (offset > total)
            fail(QStringLiteral("INVALID_PAGE"), QStringLiteral("The static path page starts after the end of the path."));
        QJsonArray points;
        const int end = std::min(total, offset + limit);
        for (int index = offset; index < end; ++index)
            points.append(loaded.files.points[index].point);
        recheckValidatedFiles(validatedFiles);
        return {{"valid", true}, {"jobId", expectedJobId}, {"manifestSha256", expectedManifestSha256},
            {"artifactId", loaded.manifest.value("artifactId")}, {"analysisType", "static-continuation"},
            {"coordinate", QJsonObject{{"id", "arcLength"}, {"unit", "1"}}}, {"completed", true},
            {"offset", offset}, {"total", total}, {"hasMore", end < total}, {"points", points}};
    }
    catch (const BrokerFailure &failure) { return failureJson(failure.code, failure.message); }
    catch (...) { return failureJson(QStringLiteral("NATIVE_RESULT_ERROR"), QStringLiteral("Static path query failed.")); }
}

RNativeResultBroker::VerifiedContinuationPoint RNativeResultBroker::readStaticContinuationPoint(
    const QString &manifestPath, const QString &expectedManifestSha256, const QString &expectedJobId, int sequence,
    const QString &expectedPointSha256, const QString &expectedModelSha256)
{
    VerifiedContinuationPoint result;
    NativeReaderScope readerScope;
    ValidatedHashLedger validatedFiles;
    SnapshotHashGuard capture(&validatedFiles);
    try
    {
        if (sequence < 0 || !isSha256(expectedPointSha256) || !isSha256(expectedModelSha256))
            fail(QStringLiteral("INVALID_STATIC_POINT"), QStringLiteral("A static point requires its sequence and both published digests."));
        const auto loaded = loadContinuation(manifestPath, expectedManifestSha256, expectedJobId);
        if (sequence >= loaded.files.points.size())
            fail(QStringLiteral("INVALID_STATIC_POINT"), QStringLiteral("The static point is outside the accepted path."));
        const auto &entry = loaded.files.points[sequence];
        if (entry.point.value("pointSha256") != QJsonValue(expectedPointSha256) ||
            entry.point.value("modelSha256") != QJsonValue(expectedModelSha256))
            fail(QStringLiteral("STATIC_CONTINUATION_POINT_MISMATCH"), QStringLiteral("The static point identity does not match the registered sequence."));
        auto model = std::make_shared<RModel>();
        readContinuationPointModel(entry, loaded.files.settings, *model);
        recheckValidatedFiles(validatedFiles);
        result = {true, QStringLiteral("OK"), {}, loaded.manifest.value("artifactId").toString(),
                  expectedJobId, expectedManifestSha256, entry.point, std::move(model)};
    }
    catch (const BrokerFailure &failure)
    {
        result.code = failure.code;
        result.message = failure.message;
    }
    catch (...)
    {
        result.code = QStringLiteral("NATIVE_RESULT_ERROR");
        result.message = QStringLiteral("Static point MODEL verification failed.");
    }
    return result;
}

static QJsonObject queryManifest(const QString &root,
                                const QJsonObject &manifest,
                                const QString &operation,
                                const QJsonObject &arguments)
{
    try
    {
        const QString artifactId = manifest.value(QStringLiteral("artifactId")).toString();
        const QJsonArray frames = manifest.value(QStringLiteral("frames")).toArray();
        const int totalFrames = int(frames.size());
        const QString analysisType = manifest.value(QStringLiteral("analysis")).toObject()
                                         .value(QStringLiteral("type")).toString();

        if (operation == QLatin1String("catalog"))
        {
            requireOnlyKeys(arguments, {QStringLiteral("offset"), QStringLiteral("limit"), QStringLiteral("cursor")});
            const int offset = pageOffset(arguments, artifactId, totalFrames);
            const int limit = pageLimit(arguments);
            QJsonArray page;
            QJsonArray historyPage;
            for (int i = offset; i < std::min(totalFrames, offset + limit); ++i)
            {
                const QJsonObject frame = frames.at(i).toObject();
                page.append(framePublic(frame));
                if (frame.value(QStringLiteral("historyProof")).isObject())
                    historyPage.append(frame.value(QStringLiteral("historyProof")));
            }
            const bool more = offset + int(page.size()) < totalFrames;
            QJsonObject response{{QStringLiteral("valid"), true},
                {QStringLiteral("operation"), operation},
                {QStringLiteral("artifactId"), artifactId},
                {QStringLiteral("jobId"), manifest.value(QStringLiteral("jobId"))},
                {QStringLiteral("sourceKind"), manifest.value(QStringLiteral("sourceKind"))},
                {QStringLiteral("mode"), manifest.value(QStringLiteral("mode"))},
                {QStringLiteral("validationScope"), manifest.value(QStringLiteral("validationScope"))},
                {QStringLiteral("proofScope"), manifest.value(QStringLiteral("proofScope"))},
                {QStringLiteral("sourceRuntimeStamp"), manifest.value(QStringLiteral("sourceRuntimeStamp"))},
                {QStringLiteral("sourceSnapshotRef"), manifest.value(QStringLiteral("sourceSnapshotRef"))},
                {QStringLiteral("inputSnapshotSha256"), manifest.value(QStringLiteral("inputSnapshotSha256"))},
                {QStringLiteral("inputPackageSha256"), manifest.value(QStringLiteral("inputPackageSha256"))},
                {QStringLiteral("runtime"), manifest.value(QStringLiteral("runtime"))},
                {QStringLiteral("nativeAcceptedIdentity"), manifest.value(QStringLiteral("nativeAcceptedIdentity"))},
                {QStringLiteral("nativeAcceptedCoverage"), manifest.value(QStringLiteral("nativeAcceptedCoverage"))},
                {QStringLiteral("control"), manifest.value(QStringLiteral("control"))},
                {QStringLiteral("sampleScope"), manifest.value(QStringLiteral("sampleScope"))},
                {QStringLiteral("reusedHistory"), historyPage},
                {QStringLiteral("reusedHistoryCount"), manifest.value(QStringLiteral("reusedHistory")).toArray().size()},
                {QStringLiteral("reusedHistoryScope"), QStringLiteral("catalog-frame-page")},
                {QStringLiteral("analysis"), manifest.value(QStringLiteral("analysis"))},
                {QStringLiteral("frameCount"), frames.size()},
                {QStringLiteral("frames"), page},
                {QStringLiteral("offset"), offset},
                {QStringLiteral("limit"), limit},
                {QStringLiteral("nodeCount"), manifest.value(QStringLiteral("nodePhysicalIds")).toArray().size()},
                {QStringLiteral("availableVariables"), manifest.value(QStringLiteral("availableVariables"))},
                {QStringLiteral("translationNodePhysicalIds"), manifest.value(QStringLiteral("translationNodePhysicalIds"))},
                {QStringLiteral("rotationNodePhysicalIds"), manifest.value(QStringLiteral("rotationNodePhysicalIds"))},
                {QStringLiteral("logicalLatest"), manifest.value(QStringLiteral("logicalLatest"))},
                {QStringLiteral("terminalModel"), manifest.value(QStringLiteral("terminalModel"))}};
            if (more) response.insert(QStringLiteral("nextCursor"), encodeCursor(artifactId, offset + page.size()));
            return response;
        }

        if (operation == QLatin1String("channels"))
        {
            requireOnlyKeys(arguments, {QStringLiteral("offset"), QStringLiteral("limit"), QStringLiteral("cursor")});
            const int count = totalChannelCount(manifest);
            const int offset = pageOffset(arguments, artifactId, count);
            const int limit = pageLimit(arguments);
            QJsonArray page;
            const QVector<Channel> channels = channelPage(manifest, offset, limit);
            for (const Channel &channel : channels)
            {
                page.append(QJsonObject{{QStringLiteral("channelId"), channel.id},
                    {QStringLiteral("variableId"), channel.variableId},
                    {QStringLiteral("quantity"), channel.quantity},
                    {QStringLiteral("axis"), channel.axis},
                    {QStringLiteral("unit"), channel.unit},
                    {QStringLiteral("nodeTarget"), channel.nodeTarget}});
            }
            const bool more = offset + page.size() < count;
            QJsonObject response{{QStringLiteral("valid"), true},
                {QStringLiteral("operation"), operation},
                {QStringLiteral("artifactId"), artifactId},
                {QStringLiteral("analysis"), manifest.value(QStringLiteral("analysis"))},
                {QStringLiteral("channelCount"), count},
                {QStringLiteral("channels"), page},
                {QStringLiteral("offset"), offset},
                {QStringLiteral("limit"), limit}};
            if (more) response.insert(QStringLiteral("nextCursor"), encodeCursor(artifactId, offset + page.size()));
            return response;
        }

        if (operation == QLatin1String("series"))
        {
            requireOnlyKeys(arguments, {QStringLiteral("channelId"), QStringLiteral("nodePhysicalId"),
                                        QStringLiteral("offset"), QStringLiteral("limit"), QStringLiteral("cursor")});
            const ParsedQueryChannel channel = resolveQueryChannel(manifest, arguments);
            if (channel.controlWork)
                fail(QStringLiteral("CHANNEL_UNAVAILABLE"), QStringLiteral("Control work scalars require the snapshot operation."));
            const int offset = pageOffset(arguments, artifactId, totalFrames);
            const int limit = pageLimit(arguments);
            QJsonArray samples;
            for (int i = offset; i < std::min(totalFrames, offset + limit); ++i)
            {
                const QJsonObject frame = frames.at(i).toObject();
                const double value = valueAt(root, manifest, frame, channel);
                samples.append(QJsonObject{{QStringLiteral("recordNo"), frame.value(QStringLiteral("recordNo"))},
                    {QStringLiteral("timeS"), frame.value(QStringLiteral("timeS"))},
                    {QStringLiteral("originKind"), frame.value(QStringLiteral("originKind"))},
                    {QStringLiteral("origin"), frame.value(QStringLiteral("origin"))},
                    {QStringLiteral("historyProof"), frame.value(QStringLiteral("historyProof")).isObject()
                        ? frame.value(QStringLiteral("historyProof")) : QJsonValue(QJsonValue::Null)},
                    {QStringLiteral("value"), value}});
            }
            const bool more = offset + int(samples.size()) < totalFrames;
            QJsonObject response{{QStringLiteral("valid"), true},
                {QStringLiteral("operation"), operation},
                {QStringLiteral("artifactId"), artifactId},
                {QStringLiteral("channelId"), arguments.value(QStringLiteral("channelId"))},
                {QStringLiteral("nodePhysicalId"), double(channel.nodeId)},
                {QStringLiteral("variableId"), channel.variableId},
                {QStringLiteral("axis"), channel.axis},
                {QStringLiteral("unit"), channel.unit},
                {QStringLiteral("samples"), samples},
                {QStringLiteral("offset"), offset},
                {QStringLiteral("limit"), limit}};
            if(manifest.contains("nativeAcceptedIdentity"))response.insert("nativeAcceptedCoverage",acceptedCoverage(frames));
            if (more) response.insert(QStringLiteral("nextCursor"), encodeCursor(artifactId, offset + samples.size()));
            return response;
        }

        if (operation == QLatin1String("summary"))
        {
            requireOnlyKeys(arguments, {QStringLiteral("channelId"), QStringLiteral("nodePhysicalId")});
            const ParsedQueryChannel channel = resolveQueryChannel(manifest, arguments);
            if (channel.controlWork)
                fail(QStringLiteral("CHANNEL_UNAVAILABLE"), QStringLiteral("Control work scalars require the snapshot operation."));
            QVector<double> values;
            values.reserve(frames.size());
            double minimum = std::numeric_limits<double>::infinity();
            double maximum = -std::numeric_limits<double>::infinity();
            double scale = 0.0;
            for (const QJsonValue &frameValue : frames)
            {
                const QJsonObject frame = frameValue.toObject();
                const double value = valueAt(root, manifest, frame, channel);
                values.append(value);
                minimum = std::min(minimum, value);
                maximum = std::max(maximum, value);
                scale = std::max(scale, std::fabs(value));
            }
            if (values.isEmpty())
                fail(QStringLiteral("NO_RESULT_SAMPLES"), QStringLiteral("No actual native result samples are available."));
            double normalizedSum = 0.0;
            double normalizedCompensation = 0.0;
            double normalizedSquares = 0.0;
            for (double value : values)
            {
                const double normalized = scale == 0.0 ? 0.0 : value / scale;
                const double adjusted = normalized - normalizedCompensation;
                const double next = normalizedSum + adjusted;
                normalizedCompensation = (next - normalizedSum) - adjusted;
                normalizedSum = next;
                normalizedSquares += normalized * normalized;
            }
            const double normalizedMean = std::clamp(normalizedSum / values.size(), -1.0, 1.0);
            const double normalizedRms = std::min(1.0, std::sqrt(normalizedSquares / values.size()));
            const double mean = scale == 0.0 ? 0.0 : scale * normalizedMean;
            const double rms = scale == 0.0 ? 0.0 : scale * normalizedRms;
            if (!std::isfinite(mean) || !std::isfinite(rms))
                fail(QStringLiteral("SUMMARY_RANGE_ERROR"), QStringLiteral("The stable summary could not be represented as finite doubles."));
            return QJsonObject{{QStringLiteral("valid"), true},
                {QStringLiteral("operation"), operation},
                {QStringLiteral("artifactId"), artifactId},
                {QStringLiteral("channelId"), arguments.value(QStringLiteral("channelId"))},
                {QStringLiteral("nodePhysicalId"), double(channel.nodeId)},
                {QStringLiteral("variableId"), channel.variableId},
                {QStringLiteral("axis"), channel.axis},
                {QStringLiteral("unit"), channel.unit},
                {QStringLiteral("sampleCount"), values.size()},
                {QStringLiteral("mean"), mean},
                {QStringLiteral("rms"), rms},
                {QStringLiteral("min"), minimum},
                {QStringLiteral("max"), maximum},
                {QStringLiteral("firstRecordNo"), frames.first().toObject().value(QStringLiteral("recordNo"))},
                {QStringLiteral("lastRecordNo"), frames.last().toObject().value(QStringLiteral("recordNo"))}};
        }

        Q_UNUSED(analysisType);
        fail(QStringLiteral("UNSUPPORTED_OPERATION"),
             QStringLiteral("Supported native result operations are catalog, channels, series, and summary."));
    }
    catch (const BrokerFailure &failure)
    {
        return failureJson(failure.code, failure.message);
    }
    catch (const std::exception &exception)
    {
        return failureJson(QStringLiteral("NATIVE_RESULT_ERROR"), QString::fromUtf8(exception.what()));
    }
    catch (...)
    {
        return failureJson(QStringLiteral("NATIVE_RESULT_ERROR"), QStringLiteral("Native result query failed."));
    }
}

QJsonObject RNativeResultBroker::query(const QString &manifestPath,
                                     const QString &expectedSha256,
                                     const QString &operation,
                                     const QJsonObject &arguments)
{
    QueryProfileGuard profiling;
    NativeReaderScope readerScope;
    try
    {
        ValidatedHashLedger validatedHashes;
        SnapshotHashGuard capture(&validatedHashes);
        QString root;
        const QJsonObject manifest = loadManifest(manifestPath, expectedSha256, &root);
        if (operation == QLatin1String("snapshot"))
            return querySnapshot(root, manifest, manifestPath, expectedSha256, arguments, validatedHashes);
        QJsonObject result = queryManifest(root, manifest, operation, arguments);
        recheckValidatedFiles(validatedHashes);
        result.insert(QStringLiteral("completed"), true);
        result.insert(QStringLiteral("live"), false);
        return result;
    }
    catch (const BrokerFailure &failure) { return failureJson(failure.code, failure.message); }
    catch (...) { return failureJson(QStringLiteral("NATIVE_RESULT_ERROR"), QStringLiteral("Native result query failed.")); }
}

RNativeResultBroker::VerifiedModelsResult RNativeResultBroker::readVerifiedModels(
    const QString &manifestPath, const QString &expectedManifestSha256)
{
    VerifiedModelsResult failure;
    NativeReaderScope readerScope;
    try
    {
        ValidatedHashLedger validatedHashes;
        SnapshotHashGuard capture(&validatedHashes);
        preflightVerifiedModelByteBudget(manifestPath, expectedManifestSha256);
        QString root;
        const QJsonObject manifest = loadManifest(manifestPath, expectedManifestSha256, &root);
        const QJsonObject analysis = manifest.value(QStringLiteral("analysis")).toObject();
        const QString analysisType = analysis.value(QStringLiteral("type")).toString();
        const QJsonObject terminal = manifest.value(QStringLiteral("terminalModel")).toObject();
        QVector<VerifiedRecord> records;

        if (analysisType == QLatin1String("structural-dynamics"))
        {
            const QJsonArray frames = manifest.value(QStringLiteral("frames")).toArray();
            if (frames.isEmpty() || frames.size() > MaxFrames)
                fail(QStringLiteral("UNSUPPORTED_FRAME_LIMIT"),
                     QStringLiteral("Verified extraction requires 1 through 10000 persisted MODEL frames."));
            records.reserve(frames.size());
            for (const QJsonValue &value : frames)
            {
                const QJsonObject frame = value.toObject();
                const int declaredRecordNo = frame.value(QStringLiteral("recordNo")).toInt(-1);
                const double declaredTimeS = frame.value(QStringLiteral("timeS")).toDouble(
                    std::numeric_limits<double>::quiet_NaN());
                auto model = std::make_shared<RModel>();
                const ModelInfo info = readQueryFrame(root, manifest, frame, model.get());
                if (info.analysisType != analysisType || info.recordNo != declaredRecordNo ||
                    !std::isfinite(declaredTimeS) || !closeTime(info.timeS, declaredTimeS) ||
                    info.sha256 != frame.value(QStringLiteral("sha256")).toString())
                    fail(QStringLiteral("RESULT_FRAME_METADATA_CHANGED"),
                         QStringLiteral("A persisted MODEL does not match its hash-bound transient descriptor."));
                records.append(VerifiedRecord{declaredRecordNo, info.timeS, info.sha256,
                    frame.value(QStringLiteral("originKind")).toString(), std::move(model)});
            }
        }
        else
        {
            const int recordNo = terminal.value(QStringLiteral("recordNo")).toInt(-1);
            const QString terminalPath = safeChildPath(root,
                QDir(root).filePath(terminal.value(QStringLiteral("relativePath")).toString()),
                QStringLiteral("UNSAFE_RESULT_PATH"));
            auto model = std::make_shared<RModel>();
            const ModelInfo info = inspectModel(terminalPath, recordNo,
                validateProvenance(frameOrigin(manifest)), true, model.get(),
                terminal.value(QStringLiteral("sha256")).toString());
            QSet<QString> manifestVariables;
            for (const QJsonValue &entry : manifest.value(QStringLiteral("availableVariables")).toArray())
                manifestVariables.insert(entry.toString());
            if (info.analysisType != analysisType || info.recordNo != recordNo ||
                (analysisType == QLatin1String("modal") && info.modeIndex != analysis.value(QStringLiteral("modeIndex")).toInt(-1)) ||
                info.sha256 != terminal.value(QStringLiteral("sha256")).toString() ||
                info.nodeIds != idsFromJson(manifest.value(QStringLiteral("nodePhysicalIds")).toArray()) ||
                info.nodeMapSha256 != manifest.value(QStringLiteral("nodePhysicalIdMapSha256")).toString() ||
                info.translationNodeIds != idsFromJson(manifest.value(QStringLiteral("translationNodePhysicalIds")).toArray()) ||
                info.rotationNodeIds != idsFromJson(manifest.value(QStringLiteral("rotationNodePhysicalIds")).toArray()) ||
                info.variables != manifestVariables)
                fail(QStringLiteral("RESULT_MODEL_METADATA_CHANGED"),
                     QStringLiteral("The terminal MODEL does not match the manifest analysis, variables, or physical node identities."));
            records.append(VerifiedRecord{recordNo, info.timeS, info.sha256,
                QStringLiteral("terminal"), std::move(model)});
        }

        // Re-read the manifest hash explicitly, then recheck every file and
        // ancestor captured by loadManifest/inspectModel before releasing any
        // parsed models to the caller.
        const QString checkedManifest = safeChildPath(root, manifestPath,
            QStringLiteral("INVALID_MANIFEST_PATH"));
        if (hashFile(checkedManifest, MaxManifestBytes, QStringLiteral("INVALID_MANIFEST")) !=
            expectedManifestSha256)
            fail(QStringLiteral("STALE_MANIFEST_SHA256"),
                 QStringLiteral("The manifest changed before verified models could be returned."));
        recheckValidatedFiles(validatedHashes);

        VerifiedModelsResult result;
        result.valid = true;
        result.manifestSha256 = expectedManifestSha256;
        result.artifactId = manifest.value(QStringLiteral("artifactId")).toString();
        result.jobId = manifest.value(QStringLiteral("jobId")).toString();
        result.inputSnapshotSha256 = manifest.value(QStringLiteral("inputSnapshotSha256")).toString();
        result.inputPackageSha256 = manifest.value(QStringLiteral("inputPackageSha256")).toString();
        result.sourceSnapshotRef = manifest.value(QStringLiteral("sourceSnapshotRef")).toObject();
        result.sourceKind = manifest.value(QStringLiteral("sourceKind")).toString();
        result.analysisType = analysisType;
        result.records = std::move(records);
        return result;
    }
    catch (const BrokerFailure &error)
    {
        failure.code = error.code;
        failure.message = error.message;
    }
    catch (...)
    {
        failure.code = QStringLiteral("NATIVE_RESULT_ERROR");
        failure.message = QStringLiteral("Verified native model extraction failed.");
    }
    // `failure` is intentionally a fresh DTO: if any frame or final recheck
    // fails, none of the locally accumulated models escape.
    return failure;
}

QJsonObject RNativeResultBroker::queryLive(const QString &resultDirectory,
                                         const QJsonObject &provenanceObject,
                                         const QJsonArray &journalFrames,
                                         const QString &operation,
                                         const QJsonObject &arguments)
{
    NativeReaderScope readerScope;
    ValidatedHashLedger validatedFiles;
    SnapshotHashGuard captureFiles(&validatedFiles);
    try
    {
        if (operation == QLatin1String("snapshot"))
            fail(QStringLiteral("UNSUPPORTED_OPERATION"), QStringLiteral("Snapshot requires a completed hash-bound result manifest."));
        const QString root = canonicalDirectory(resultDirectory);
        const Provenance provenance = validateProvenance(provenanceObject);
        const QHash<int, QJsonObject> reused = validateReusedHistory(provenanceObject);
        if (journalFrames.size() > MaxFrames)
            fail(QStringLiteral("UNSUPPORTED_FRAME_LIMIT"), QStringLiteral("The live frame index exceeds its explicit limit."));
        QJsonArray frames;
        QSet<QString> sharedVariables;
        ModelInfo first;
        int previousRecord = 0;
        double previousTime = -std::numeric_limits<double>::infinity();
        double previousSeq = 0.0;
        for (const QJsonValue &raw : journalFrames)
        {
            const QJsonObject descriptor = raw.toObject();
            const double record = descriptor.value(QStringLiteral("recordNo")).toDouble(-1.0);
            const double seq = descriptor.value(QStringLiteral("seq")).toDouble(-1.0);
            const QString relativePath = descriptor.value(QStringLiteral("relativePath")).toString();
            const QString sha = descriptor.value(QStringLiteral("sha256")).toString();
            if (!raw.isObject() || !std::isfinite(record) || std::floor(record) != record ||
                record <= previousRecord || record > 1000000 || !std::isfinite(seq) || std::floor(seq) != seq ||
                seq <= previousSeq || seq > 9007199254740991.0 || !isSha256(sha) ||
                relativePath.isEmpty() || QFileInfo(relativePath).fileName() != relativePath)
                fail(QStringLiteral("INVALID_LIVE_FRAME"), QStringLiteral("A live frame descriptor has invalid sequence, record, path, or hash."));
            const QString path = safeChildPath(root, QDir(root).filePath(relativePath), QStringLiteral("UNSAFE_RESULT_PATH"));
            const QJsonObject proof = reused.value(int(record));
            if (!proof.isEmpty() && (proof.value(QStringLiteral("relativePath")).toString() != relativePath ||
                                     proof.value(QStringLiteral("sha256")).toString() != sha))
                fail(QStringLiteral("INVALID_HISTORY_PROVENANCE"), QStringLiteral("The live history frame disagrees with its copy proof."));
            const ModelInfo info = inspectModel(path, int(record),
                proof.value(QStringLiteral("origin")).isObject()
                    ? validateProvenance(proof.value(QStringLiteral("origin")).toObject()) : provenance,
                true, nullptr, sha);
            const double declaredTime = descriptor.value(QStringLiteral("timeS")).toDouble(std::numeric_limits<double>::quiet_NaN());
            if (info.analysisType != QLatin1String("structural-dynamics") || !std::isfinite(declaredTime) ||
                !closeTime(info.timeS, declaredTime) || info.timeS <= previousTime)
                fail(QStringLiteral("INVALID_LIVE_FRAME"), QStringLiteral("The live descriptor does not match a persisted accepted dynamics frame."));
            if (frames.isEmpty()) { first = info; sharedVariables = info.variables; }
            else
            {
                if (info.nodeIds != first.nodeIds || info.rotationNodeIds != first.rotationNodeIds ||
                    info.translationNodeIds != first.translationNodeIds ||
                    info.meshFingerprint != first.meshFingerprint)
                    fail(QStringLiteral("INCONSISTENT_FRAME_METADATA"), QStringLiteral("Live frames disagree on their physical domain."));
                if(bool(info.piezo)!=bool(first.piezo) || (info.piezo &&
                   (piezoIdentity(*info.piezo)!=piezoIdentity(*first.piezo) || piezoChannels(*info.piezo)!=piezoChannels(*first.piezo))))
                    fail(QStringLiteral("INCONSISTENT_FRAME_METADATA"),QStringLiteral("Live native frames differ in their certified source or named channels."));
                sharedVariables.intersect(info.variables);
            }
            QJsonObject frame{{QStringLiteral("recordNo"), int(record)}, {QStringLiteral("seq"), seq},
                {QStringLiteral("timeS"), info.timeS}, {QStringLiteral("relativePath"), relativePath},
                {QStringLiteral("sha256"), info.sha256}, {QStringLiteral("nodePhysicalIdMapSha256"), info.nodeMapSha256},
                {QStringLiteral("originKind"), proof.isEmpty() ? QJsonValue(QStringLiteral("produced")) : proof.value(QStringLiteral("originKind"))},
                {QStringLiteral("origin"), proof.isEmpty() ? QJsonValue(frameOrigin(provenanceObject)) : proof.value(QStringLiteral("origin"))}};
            if (!proof.isEmpty()) frame.insert(QStringLiteral("historyProof"), proof);
            frames.append(frame);
            previousRecord = int(record); previousTime = info.timeS; previousSeq = seq;
        }
        QJsonArray variables;
        for (const QString &id : sortedVariableIds(sharedVariables)) variables.append(id);
        QJsonObject manifest = frameOrigin(provenanceObject);
        manifest.insert(QStringLiteral("artifactId"), artifactIdFor(provenance) + QStringLiteral("-live-%1").arg(previousSeq, 0, 'f', 0));
        manifest.insert(QStringLiteral("sourceKind"), provenance.sourceKind);
        manifest.insert(QStringLiteral("mode"), provenance.mode);
        manifest.insert(QStringLiteral("validationScope"), QStringLiteral("trusted-job-manager-complete-journal-frames"));
        manifest.insert(QStringLiteral("sampleScope"), QStringLiteral("verified-published-journal-model-records"));
        manifest.insert(QStringLiteral("analysis"), QJsonObject{{QStringLiteral("domain"), QStringLiteral("structural-fe")},
            {QStringLiteral("type"), QStringLiteral("structural-dynamics")}, {QStringLiteral("modeIndex"), QJsonValue(QJsonValue::Null)}});
        manifest.insert(QStringLiteral("nodePhysicalIds"), idsToJson(first.nodeIds));
        manifest.insert(QStringLiteral("translationNodePhysicalIds"), idsToJson(first.translationNodeIds));
        manifest.insert(QStringLiteral("rotationNodePhysicalIds"), idsToJson(first.rotationNodeIds));
        manifest.insert(QStringLiteral("availableVariables"), variables);
        manifest.insert(QStringLiteral("frames"), frames);
        manifest.insert(QStringLiteral("reusedHistory"), provenanceObject.value(QStringLiteral("reusedHistory")).toArray());
        if(first.piezo){manifest.insert("nativeAcceptedIdentity",piezoIdentity(*first.piezo));manifest.insert("nativeAcceptedChannels",piezoChannels(*first.piezo));manifest.insert("nativeAcceptedCoverage",acceptedCoverage(frames));}
        QJsonObject result = queryManifest(root, manifest, operation, arguments);
        recheckValidatedFiles(validatedFiles);
        result.insert(QStringLiteral("completed"), false);
        result.insert(QStringLiteral("live"), true);
        result.insert(QStringLiteral("generation"), previousSeq);
        return result;
    }
    catch (const BrokerFailure &failure) { return failureJson(failure.code, failure.message); }
    catch (...) { return failureJson(QStringLiteral("NATIVE_RESULT_ERROR"), QStringLiteral("Native live result query failed.")); }
}
