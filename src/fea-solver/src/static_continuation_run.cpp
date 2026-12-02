#include "static_continuation_run.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLockFile>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QUuid>

#include <rbl_logger.h>
#include <rml_model.h>
#include <rml_problem_setup.h>
#include <rstructural_truss_arc_length.h>

#include <cmath>
#include <memory>
#include <stdexcept>

namespace
{
constexpr auto runSchema = "range.static-continuation-run/v1";
constexpr auto pointSchema = "range.static-continuation-point/v1";
constexpr auto latestSchema = "range.static-continuation-latest/v1";
constexpr qsizetype maxRecordBytes = 65536;
constexpr qsizetype maxCheckpointBytes = 8192;

void require(bool condition, const QString &message)
{
    if (!condition) throw std::runtime_error(message.toStdString());
}

QString uniqueId()
{
    return QUuid::createUuid().toString(QUuid::Id128);
}

QString hash(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
}

QString fileHash(QFile &file)
{
    QCryptographicHash digest(QCryptographicHash::Sha256);
    require(file.seek(0) && digest.addData(&file),QStringLiteral("Unable to hash %1").arg(file.fileName()));
    return QString::fromLatin1(digest.result().toHex());
}

void openRegular(QFile &file)
{
    const QFileInfo info(file.fileName());
    require(info.isFile() && !info.isSymLink() && file.open(QIODevice::ReadOnly),
            QStringLiteral("Unable to open regular continuation file %1").arg(file.fileName()));
}

QString fileHash(const QString &path)
{
    QFile file(path);
    openRegular(file);
    return fileHash(file);
}

QByteArray readBounded(const QString &path, qsizetype maximum)
{
    QFile file(path);
    openRegular(file);
    const QByteArray bytes = file.read(maximum + 1);
    require(!bytes.isEmpty() && bytes.size() <= maximum && file.atEnd(),
            QStringLiteral("Invalid continuation file size for %1").arg(path));
    return bytes;
}

QJsonObject readRecord(const QString &path, const QString &expectedHash = {})
{
    const auto bytes = readBounded(path,maxRecordBytes);
    require(expectedHash.isEmpty() || hash(bytes) == expectedHash,
            QStringLiteral("Continuation record digest mismatch for %1").arg(path));
    const auto parsed = QJsonDocument::fromJson(bytes);
    require(parsed.isObject(),QStringLiteral("Invalid continuation record %1").arg(path));
    return parsed.object();
}

void writeAtomic(const QString &path, const QByteArray &bytes)
{
    const QFileInfo info(path);
    require(!info.isSymLink() && (!info.exists() || info.isFile()),
            QStringLiteral("Invalid continuation output %1").arg(path));
    QSaveFile file(path);
    require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit(),
            QStringLiteral("Could not publish continuation output %1").arg(path));
}

QByteArray recordBytes(const QJsonObject &record)
{
    return QJsonDocument(record).toJson(QJsonDocument::Compact) + '\n';
}

RModel readModel(const QString &path, const QString &expectedHash)
{
    QFile file(path);
    openRegular(file);
    require(fileHash(file) == expectedHash,QStringLiteral("Continuation MODEL digest mismatch for %1").arg(path));
    RModel model;
    model.readFromVerifiedFile(path,file);
    require(fileHash(file) == expectedHash,QStringLiteral("Continuation MODEL changed during reading: %1").arg(path));
    return model;
}

QJsonObject settingsRecord(const RStructuralStaticContinuationSetup &settings)
{
    return {{"enabled",settings.enabled}, {"displacementScaleM",settings.displacementScaleM},
            {"arcIncrement",settings.arcIncrement}, {"normalizedTolerance",settings.normalizedTolerance},
            {"acceptedIncrements",double(settings.acceptedIncrements)},
            {"maximumCorrections",double(settings.maximumCorrections)}};
}

QJsonObject pointRecord(const QJsonObject &context, const RStructuralTrussArcLength::Point &point,
                        const QString &modelSha, const QString &checkpointSha, const QJsonValue &previous)
{
    return {{"schema",pointSchema}, {"runId",context.value("runId")}, {"sourceSha256",context.value("sourceSha256")},
            {"runtimeSha256",context.value("runtimeSha256")}, {"sequence",double(point.sequence)},
            {"arcLength",point.arcLength}, {"increment",point.lastIncrement}, {"loadFactor",point.coordinates.back()},
            {"equilibriumResidualN",point.equilibriumResidualN}, {"correctionIterations",double(point.correctionIterations)},
            {"modelSha256",modelSha}, {"checkpointSha256",checkpointSha}, {"previous",previous}};
}

void verifyModel(const QString &path, const QString &sha, const RStructuralStaticContinuationSetup &settings,
                 const RStructuralTrussArcLength &run)
{
    const auto saved = readModel(path,sha);
    require(settingsRecord(saved.getProblemSetup().getStructuralStaticContinuationSetup()) == settingsRecord(settings),
            QStringLiteral("Accepted continuation MODEL has different study settings"));
    const auto expected = run.resultModel(saved);
    const auto mismatch = QStringLiteral("Accepted continuation MODEL fields differ from its checkpoint");
    require(saved.getNVariables() == expected.getNVariables(),mismatch);
    for (uint index = 0; index < expected.getNVariables(); ++index)
    {
        const auto &want = expected.getVariable(index);
        const uint position = saved.findVariable(want.getType());
        require(position != RConstants::eod,mismatch);
        const auto &got = saved.getVariable(position);
        require(got.getApplyType() == want.getApplyType() && got.getUnits() == want.getUnits()
                && got.getNVectors() == want.getNVectors() && got.getNValues() == want.getNValues(),mismatch);
        for (uint component = 0; component < want.getNVectors(); ++component)
            for (uint row = 0; row < want.getNValues(); ++row)
                require(got.getValue(component,row) == want.getValue(component,row),mismatch);
    }
}

QJsonObject publishPoint(const QDir &output, const QDir &points, const QJsonObject &context,
                         const RModel &source, const RStructuralTrussArcLength &run, const QJsonObject &previous)
{
    const auto &point = run.accepted();
    const QString directory = QStringLiteral("%1-%2").arg(qulonglong(point.sequence),5,10,QLatin1Char('0')).arg(uniqueId());
    QTemporaryDir stage(points.filePath(QStringLiteral(".staging-XXXXXX")));
    require(stage.isValid(),QStringLiteral("Could not stage a continuation point"));

    const auto result = run.resultModel(source);
    const QString modelPath = result.write(stage.filePath(QStringLiteral("model.rbm")),false);
    const QString modelSha = fileHash(modelPath);
    verifyModel(modelPath,modelSha,source.getProblemSetup().getStructuralStaticContinuationSetup(),run);
    const auto checkpoint = run.checkpoint();
    const auto checkpointPath = stage.filePath(QStringLiteral("accepted.arc"));
    writeAtomic(checkpointPath,checkpoint);
    require(readBounded(checkpointPath,maxCheckpointBytes) == checkpoint,
            QStringLiteral("Accepted continuation checkpoint could not be read back"));
    const QByteArray receipt = recordBytes(pointRecord(context,point,modelSha,hash(checkpoint),
        previous.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(previous)));
    writeAtomic(stage.filePath(QStringLiteral("point.json")),receipt);

    const QString directoryPath = points.filePath(directory);
    require(QDir().rename(stage.path(),directoryPath),QStringLiteral("Could not publish continuation point files"));
    auto cleanupOrphan = qScopeGuard([&] { QDir(directoryPath).removeRecursively(); });
    QJsonObject pointer{{"schema",latestSchema}, {"runId",context.value("runId")},
                        {"sequence",double(point.sequence)}, {"pointDirectory",directory}, {"pointSha256",hash(receipt)}};
    writeAtomic(output.filePath(QStringLiteral("accepted.json")),recordBytes(pointer));
    cleanupOrphan.dismiss();
    return pointer;
}

struct SavedPoint
{
    uint sequence = 0;
    QJsonObject record;
    QByteArray checkpoint;
    QString modelPath;
};

SavedPoint readPoint(const QDir &points, const QJsonObject &context, const QJsonObject &pointer,
                     const RStructuralStaticContinuationSetup &settings)
{
    static const QRegularExpression idPattern(QStringLiteral("\\A[0-9a-f]{32}\\z"));
    static const QRegularExpression hashPattern(QStringLiteral("\\A[0-9a-f]{64}\\z"));
    const QString name = pointer.value("pointDirectory").toString();
    const QString sha = pointer.value("pointSha256").toString();
    const int sequence = pointer.value("sequence").toInt(-1);
    const QString prefix = QStringLiteral("%1-").arg(sequence,5,10,QLatin1Char('0'));
    require(pointer.size() == 5 && pointer.value("schema") == QJsonValue(latestSchema)
            && pointer.value("runId") == context.value("runId") && sequence >= 0
            && uint(sequence) <= settings.acceptedIncrements && name.startsWith(prefix)
            && idPattern.match(name.mid(prefix.size())).hasMatch() && hashPattern.match(sha).hasMatch(),
            QStringLiteral("Invalid accepted continuation pointer"));
    const QFileInfo directoryInfo(points.filePath(name));
    require(directoryInfo.isDir() && !directoryInfo.isSymLink(),QStringLiteral("Invalid accepted continuation directory"));
    const QDir directory(directoryInfo.absoluteFilePath());
    auto record = readRecord(directory.filePath(QStringLiteral("point.json")),sha);
    const auto previous = record.value("previous");
    auto checkpoint = readBounded(directory.filePath(QStringLiteral("accepted.arc")),maxCheckpointBytes);
    const QString checkpointSha = hash(checkpoint);
    const QString modelSha = record.value("modelSha256").toString();
    const QString modelPath = directory.filePath(QStringLiteral("model.rbm"));
    require(hashPattern.match(modelSha).hasMatch() && fileHash(modelPath) == modelSha
            && record.value("checkpointSha256") == QJsonValue(checkpointSha),
            QStringLiteral("Invalid accepted continuation artifact digest"));
    const int iterations = record.value("correctionIterations").toInt(-1);
    require(record.size() == 13 && record.value("schema") == QJsonValue(pointSchema)
            && record.value("runId") == context.value("runId") && record.value("sourceSha256") == context.value("sourceSha256")
            && record.value("runtimeSha256") == context.value("runtimeSha256") && record.value("sequence") == pointer.value("sequence")
            && record.value("increment") == QJsonValue(sequence == 0 ? 0.0 : settings.arcIncrement)
            && iterations >= 0 && iterations <= 1000
            && (sequence == 0 ? previous.isNull() : previous.toObject().value("sequence") == QJsonValue(sequence - 1)),
            QStringLiteral("Invalid stored continuation point identity or policy"));
    return {uint(sequence),std::move(record),std::move(checkpoint),modelPath};
}

void restorePoint(const SavedPoint &point, const QJsonObject &context,
                  const RStructuralStaticContinuationSetup &settings, RStructuralTrussArcLength &run)
{
    const QString modelSha = point.record.value("modelSha256").toString();
    run.restore(point.checkpoint);
    require(run.accepted().sequence == std::uint64_t(point.sequence)
            && point.record == pointRecord(context,run.accepted(),modelSha,hash(point.checkpoint),point.record.value("previous")),
            QStringLiteral("Accepted continuation metadata differs from its checkpoint"));
    verifyModel(point.modelPath,modelSha,settings,run);
}
}

void runStaticContinuation(const QString &modelPath, const QString &outputDirectory,
                           std::optional<uint> stopAfter, std::optional<uint> correctionLimit, bool resume)
{
    const QFileInfo input(modelPath);
    const QString sourcePath = input.canonicalFilePath();
    require(!sourcePath.isEmpty() && input.isFile()
            && (input.suffix() == RModel::getDefaultFileExtension(true) || input.suffix() == RModel::getDefaultFileExtension(false)),
            QStringLiteral("Static continuation requires an existing native MODEL input"));
    require(!outputDirectory.isEmpty(),QStringLiteral("Static continuation requires an output directory"));
    const QFileInfo requestedOutput(QDir(outputDirectory).absolutePath());
    require(!requestedOutput.fileName().isEmpty(),QStringLiteral("Invalid continuation output directory"));
    if (!resume)
        require(QDir().mkpath(requestedOutput.absolutePath()),QStringLiteral("Could not create continuation parent directory"));
    const QString canonicalParent = QDir(requestedOutput.absolutePath()).canonicalPath();
    require(!canonicalParent.isEmpty(),QStringLiteral("Invalid continuation parent directory"));
    QDir parent(canonicalParent);
    const QString outputPath = parent.filePath(requestedOutput.fileName());
    QString lockKey = outputPath;
#ifdef Q_OS_WIN
    lockKey = lockKey.toCaseFolded();
#endif
    const QString lockName = QStringLiteral(".continuation-%1.lock").arg(hash(lockKey.toUtf8()).left(32));
    QLockFile lock(parent.filePath(lockName));
    lock.setStaleLockTime(0);
    require(lock.tryLock(0),QStringLiteral("Could not acquire the continuation output directory lock"));
    const QFileInfo outputInfo(outputPath);
    require(!outputInfo.isSymLink() && (outputInfo.isDir() || (!resume && !outputInfo.exists())),
            QStringLiteral("Invalid continuation output directory"));
    const QDir output(outputPath);
    if (!resume)
    {
        require(!outputInfo.exists() || output.isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot),
                QStringLiteral("Use an empty continuation output directory or explicitly resume its accepted state"));
    }

    const QString sourceFile = QStringLiteral("source.") + input.suffix();
    const QString frozenPath = output.filePath(sourceFile);
    const QString sourceSha = fileHash(sourcePath);
    const QString runtimeSha = fileHash(QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath());
    std::unique_ptr<QTemporaryDir> stage;
    QString verifiedSourcePath = frozenPath;
    if (!resume)
    {
        stage = std::make_unique<QTemporaryDir>(parent.filePath(QStringLiteral(".continuation-XXXXXX")));
        require(stage->isValid(),QStringLiteral("Could not stage the continuation source MODEL"));
        verifiedSourcePath = stage->filePath(sourceFile);
        require(QFile::copy(sourcePath,verifiedSourcePath),QStringLiteral("Could not copy the continuation source MODEL"));
    }
    const auto source = readModel(verifiedSourcePath,sourceSha);
    const auto &settings = source.getProblemSetup().getStructuralStaticContinuationSetup();
    settings.validate();
    require(settings.enabled,QStringLiteral("Enable the model's static continuation study before running it"));
    const uint target = stopAfter.value_or(settings.acceptedIncrements);
    const uint corrections = correctionLimit.value_or(settings.maximumCorrections);
    require(target <= settings.acceptedIncrements && corrections > 0 && corrections <= 1000,
            QStringLiteral("Continuation stop or correction budget is outside the configured limits"));
    const RStructuralTrussArcLength::Options options{settings.displacementScaleM,settings.normalizedTolerance};
    RStructuralTrussArcLength run(source,options);

    const QString contextPath = output.filePath(QStringLiteral("run.json"));
    const QDir points(output.filePath(QStringLiteral("points")));
    const auto oldContext = resume ? readRecord(contextPath) : QJsonObject{};
    const QString runId = resume ? oldContext.value("runId").toString() : uniqueId();
    const QJsonObject context{{"schema",runSchema}, {"runId",runId}, {"sourceFile",sourceFile},
                              {"sourceSha256",sourceSha}, {"runtimeSha256",runtimeSha}, {"settings",settingsRecord(settings)}};
    QJsonObject pointer;
    if (resume)
    {
        static const QRegularExpression idPattern(QStringLiteral("\\A[0-9a-f]{32}\\z"));
        const QFileInfo pointsInfo(points.absolutePath());
        require(idPattern.match(runId).hasMatch() && oldContext == context && pointsInfo.isDir() && !pointsInfo.isSymLink(),
                QStringLiteral("Continuation run source, runtime, or settings differ from the frozen identity"));
        pointer = readRecord(output.filePath(QStringLiteral("accepted.json")));
        const auto saved = readPoint(points,context,pointer,settings);
        restorePoint(saved,context,settings,run);
        const auto &accepted = run.accepted();
        if (accepted.sequence > 0)
        {
            auto prior = readPoint(points,context,saved.record.value("previous").toObject(),settings);
            RStructuralTrussArcLength predecessor(source,options);
            restorePoint(prior,context,settings,predecessor);
            const auto &before = predecessor.accepted();
            require(before.sequence + 1 == accepted.sequence && before.coordinates == accepted.previousCoordinates
                    && before.tangent == accepted.previousTangent && before.arcLength + accepted.lastIncrement == accepted.arcLength,
                    QStringLiteral("Accepted continuation predecessor does not match its recorded transition"));
            while (prior.sequence > 0)
                prior = readPoint(points,context,prior.record.value("previous").toObject(),settings);
        }
    }
    else
    {
        const QDir initial(stage->path());
        require(initial.mkdir(QStringLiteral("points")),QStringLiteral("Could not stage continuation point history"));
        writeAtomic(initial.filePath(QStringLiteral("run.json")),recordBytes(context));
        pointer = publishPoint(initial,QDir(initial.filePath(QStringLiteral("points"))),context,source,run,{});
        if (outputInfo.exists())
            require(parent.rmdir(requestedOutput.fileName()),QStringLiteral("Continuation output directory must still be empty"));
        if (!parent.rename(initial.absolutePath(),outputPath))
        {
            if (outputInfo.exists()) parent.mkdir(requestedOutput.fileName());
            require(false,QStringLiteral("Could not publish the initial continuation run"));
        }
    }
    require(run.accepted().sequence <= target,QStringLiteral("Requested stop precedes the last accepted continuation point"));
    while (run.accepted().sequence < target)
    {
        const auto trial = run.prepare(settings.arcIncrement,corrections);
        run.commit(trial);
        pointer = publishPoint(output,points,context,source,run,pointer);
    }
    RLogger::info("Static continuation accepted sequence %llu at load factor %.17g\n",
                  static_cast<unsigned long long>(run.accepted().sequence),run.accepted().coordinates.back());
}
