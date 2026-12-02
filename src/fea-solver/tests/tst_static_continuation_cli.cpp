#include <QtTest>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QTemporaryDir>

#include <rbl_error.h>
#include <rml_model.h>
#include "rnative_result_broker.h"
#include "rsolver.h"
#include "rstructural_truss_arc_length.h"
#include "stage9_test_models.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace
{
using Run = RStructuralTrussArcLength;
constexpr double rise = .15;
constexpr double referenceLoad = 337.5;

QByteArray bytes(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return file.readAll();
}

bool writeBytes(const QString &path, const QByteArray &contents)
{
    QFile file(path);
    return !contents.isEmpty() && file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           file.write(contents) == contents.size();
}

QString digest(const QByteArray &data)
{
    return QString::fromLatin1(QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex());
}

QJsonObject object(const QString &path)
{
    return QJsonDocument::fromJson(bytes(path)).object();
}

RModel fixture(double rightEA)
{
    RModel model;
    model.addNode(RNode(-1.,0.,0.));
    model.addNode(RNode(1.,0.,0.));
    model.addNode(RNode(0.,rise,0.));
    for (uint bar=0;bar<2;++bar)
    {
        RElement element(R_ELEMENT_TRUSS1);
        element.setNodeId(0,bar);
        element.setNodeId(1,2);
        model.addElement(element,true,bar);
        RMaterial material(RMaterial::Solid);
        RMaterialProperty modulus(RMaterialProperty::ModulusOfElasiticity);
        modulus.add(293.15,bar == 0 ? 100000. : rightEA);
        material.add(modulus);
        model.getLine(bar).setCrossArea(1.);
        model.getLine(bar).setMaterial(material);
    }
    for (uint node=0;node<3;++node)
    {
        Stage9TestModels::addPoint(model,node,node);
        model.getPoint(node).addBoundaryCondition(Stage9TestModels::displacement(
            {{node != 2,node != 2,true}},{{0.,0.,0.}}));
    }
    RBoundaryCondition force(R_BOUNDARY_CONDITION_FORCE);
    Stage9TestModels::setComponent(force,R_VARIABLE_FORCE_X,false);
    Stage9TestModels::setComponent(force,R_VARIABLE_FORCE_Y,true,-referenceLoad);
    Stage9TestModels::setComponent(force,R_VARIABLE_FORCE_Z,false);
    model.getPoint(2).addBoundaryCondition(force);
    Stage9TestModels::setZeroGravity(model);
    model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
    return model;
}

QJsonObject settings(int increments)
{
    return {{"enabled",true},{"unitSI",true},{"displacementScaleM",rise},
            {"arcIncrement",.02},{"normalizedTolerance",5e-13},
            {"acceptedIncrements",increments},{"maximumCorrections",12}};
}

QJsonObject jobProvenance(const QString &jobId, const QString &sourceHash)
{
    return {{"jobId",jobId}, {"proofScope","solver-and-declared-controller-runtime/v1"},
        {"sourceRuntimeStamp",QJsonObject{{"documentId","source-document"},{"revision","1"}}},
        {"sourceSnapshotRef",QJsonObject{{"projectId","same-project"},{"sourceRevision","1"}}},
        {"inputSnapshotSha256",sourceHash}, {"inputPackageSha256",digest("same-package")},
        {"runtime",QJsonObject{{"scope","native-solver-build/v1"},{"fingerprintSha256",digest("runtime-description")}}},
        {"control",QJsonObject{{"enabled",false},{"controllerId",""},{"controllerVersionSha256",""}}}};
}

struct ProcessResult
{
    bool success = false;
    bool completed = false;
    QString diagnostic;
    QByteArray standardOutput;
};

ProcessResult execute(const QString &program,const QStringList &arguments,const QString &workingDirectory)
{
    QProcess process;
    process.setWorkingDirectory(workingDirectory);
    auto environment = QProcessEnvironment::systemEnvironment();
    // Child applications may write preferences and scratch data: keep those in this run.
    for (const auto &name : {"HOME","USERPROFILE","TMPDIR","TMP","TEMP","XDG_CONFIG_HOME",
                             "XDG_CACHE_HOME","XDG_DATA_HOME","XDG_RUNTIME_DIR","APPDATA","LOCALAPPDATA"})
        environment.insert(QString::fromLatin1(name),workingDirectory);
    process.setProcessEnvironment(environment);
    process.start(program,arguments);
    ProcessResult result;
    if (process.waitForStarted(5000))
    {
        result.completed = process.waitForFinished(120000);
        if (!result.completed)
        {
            process.kill();
            process.waitForFinished(5000);
        }
        result.completed = result.completed && process.exitStatus() == QProcess::NormalExit;
        result.success = result.completed && process.exitCode() == 0;
    }
    result.standardOutput = process.readAllStandardOutput();
    result.diagnostic = program + QLatin1Char(' ') + arguments.join(QLatin1Char(' '))
        + QStringLiteral("\nexit=%1 error=%2\n").arg(process.exitCode()).arg(process.errorString())
        + QString::fromUtf8(result.standardOutput)
        + QString::fromUtf8(process.readAllStandardError());
    return result;
}

ProcessResult solve(const QString &source,const QString &output,const QString &workingDirectory,
                    const QStringList &extra = {})
{
    return execute(QStringLiteral(RANGE_FEA_SOLVER_EXECUTABLE),
                   QStringList{QStringLiteral("--file=")+source,
                               QStringLiteral("--continuation-output=")+output}+extra,
                   workingDirectory);
}

struct Trace
{
    std::vector<QByteArray> checkpoints;
    std::vector<Run::Point> points;
};
}

class TestStaticContinuationCli : public QObject
{
    Q_OBJECT
private:
    void verifyTrace(const QString &directory,const QString &source,int lastSequence,
                     double rightEA,Trace &trace);
private slots:
    void legacyConstructorPreservesResults();
    void continuation_data();
    void continuation();
};

void TestStaticContinuationCli::verifyTrace(const QString &directory,const QString &source,
                                           int lastSequence,double rightEA,Trace &trace)
{
    const auto run = object(QDir(directory).filePath("run.json"));
    QCOMPARE(run.value("schema").toString(),QStringLiteral("range.static-continuation-run/v1"));
    const auto runId = run.value("runId").toString();
    QVERIFY(!runId.isEmpty());
    QCOMPARE(run.value("sourceFile").toString(),QStringLiteral("source.")+QFileInfo(source).suffix());
    QCOMPARE(bytes(QDir(directory).filePath(run.value("sourceFile").toString())),bytes(source));
    QCOMPARE(run.value("sourceSha256").toString(),digest(bytes(source)));
    const auto runtimeHash = run.value("runtimeSha256").toString();
    QVERIFY(QRegularExpression(QStringLiteral("^[0-9a-f]{64}$")).match(runtimeHash).hasMatch());
    QCOMPARE(runtimeHash,digest(bytes(QStringLiteral(RANGE_FEA_SOLVER_EXECUTABLE))));
    auto expectedSettings = settings(rightEA == 100000. ? 130 : 120);
    expectedSettings.remove("unitSI");
    QCOMPARE(run.value("settings").toObject(),expectedSettings);
    QVERIFY(!run.contains("timeS"));

    RModel sourceModel;
    sourceModel.read(source);
    Run reference(sourceModel,{rise,5e-13});
    QJsonObject pointer = object(QDir(directory).filePath("accepted.json"));
    std::vector<QJsonObject> reversed;
    for (int sequence=lastSequence;sequence>=0;--sequence)
    {
        QCOMPARE(pointer.value("schema").toString(),QStringLiteral("range.static-continuation-latest/v1"));
        QCOMPARE(pointer.value("runId").toString(),runId);
        QCOMPARE(pointer.value("sequence").toInteger(-1),qint64(sequence));
        const QString name = pointer.value("pointDirectory").toString();
        QVERIFY(!name.isEmpty() && !name.contains('/') && !name.contains('\\') && name != "." && name != "..");
        const auto pointPath = QDir(directory).filePath("points/"+name+"/point.json");
        QVERIFY(!bytes(pointPath).isEmpty());
        QCOMPARE(pointer.value("pointSha256").toString(),digest(bytes(pointPath)));
        auto point = object(pointPath);
        QCOMPARE(point.value("schema").toString(),QStringLiteral("range.static-continuation-point/v1"));
        QCOMPARE(point.value("runId").toString(),runId);
        QCOMPARE(point.value("sourceSha256"),run.value("sourceSha256"));
        QCOMPARE(point.value("runtimeSha256"),run.value("runtimeSha256"));
        QCOMPARE(point.value("sequence").toInteger(-1),qint64(sequence));
        QVERIFY(!point.contains("timeS"));
        const QDir pointDirectory(QFileInfo(pointPath).absolutePath());
        for (const auto &pair : {qMakePair("model.rbm","modelSha256"),
                                 qMakePair("accepted.arc","checkpointSha256")})
        {
            const auto contents = bytes(pointDirectory.filePath(QString::fromLatin1(pair.first)));
            QVERIFY(!contents.isEmpty());
            QCOMPARE(point.value(QString::fromLatin1(pair.second)).toString(),digest(contents));
        }
        point.insert("testDirectory",pointDirectory.path());
        reversed.push_back(point);
        if (sequence == 0) QVERIFY(point.value("previous").isNull());
        else QVERIFY(point.value("previous").isObject());
        pointer = point.value("previous").toObject();
    }
    std::reverse(reversed.begin(),reversed.end());
    for (int sequence=0;sequence<=lastSequence;++sequence)
    {
        if (sequence) reference.commit(reference.prepare(.02));
        const auto &expected = reference.accepted();
        const auto &point = reversed.at(sequence);
        const QDir pointDirectory(point.value("testDirectory").toString());
        const auto checkpoint = bytes(pointDirectory.filePath("accepted.arc"));
        QCOMPARE(checkpoint,reference.checkpoint());
        QCOMPARE(point.value("arcLength").toDouble(-1.),expected.arcLength);
        QCOMPARE(point.value("increment").toDouble(-1.),expected.lastIncrement);
        QCOMPARE(point.value("loadFactor").toDouble(),expected.coordinates.back());
        QCOMPARE(point.value("correctionIterations").toInt(-1),int(expected.correctionIterations));
        QCOMPARE(point.value("equilibriumResidualN").toDouble(-1.),expected.equilibriumResidualN);
        QVERIFY(expected.equilibriumResidualN < 2e-7);
        RModel result;
        result.read(pointDirectory.filePath("model.rbm"));
        const uint displacement = result.findVariable(R_VARIABLE_DISPLACEMENT);
        const uint stress = result.findVariable(R_VARIABLE_STRESS_NORMAL);
        const uint nodalForce = result.findVariable(R_VARIABLE_FORCE);
        QVERIFY(displacement != RConstants::eod);
        QVERIFY(stress != RConstants::eod);
        QVERIFY(nodalForce != RConstants::eod);
        const auto q = reference.displacements();
        for (uint node=0;node<3;++node)
            for (uint axis=0;axis<3;++axis)
                QCOMPARE(result.getVariable(displacement).getValue(axis,node),q[3*node+axis]);
        // Engineering-strain bar equilibrium, independent of native assembly.
        const double x = q[6], y = rise+q[7], originalLength = std::hypot(1.,rise);
        double fx = 0., fy = referenceLoad*expected.coordinates.back();
        for (uint bar=0;bar<2;++bar)
        {
            const double dx = x+(bar == 0 ? 1. : -1.);
            const double length = std::hypot(dx,y);
            const double force = (bar == 0 ? 100000. : rightEA)*(length-originalLength)/originalLength;
            QVERIFY(std::abs(result.getVariable(stress).getValue(0,bar)-force) < 1e-8);
            QVERIFY(std::abs(result.getVariable(nodalForce).getValue(0,bar)+force*dx/length) < 1e-8);
            QVERIFY(std::abs(result.getVariable(nodalForce).getValue(1,bar)+force*y/length) < 1e-8);
            fx += force*dx/length;
            fy += force*y/length;
        }
        QVERIFY(std::hypot(fx,fy) < 2e-7);
        trace.checkpoints.push_back(checkpoint);
        trace.points.push_back(expected);
    }
}

void TestStaticContinuationCli::legacyConstructorPreservesResults()
{
    auto model = fixture(65000.);
    model.getProblemSetup().getStructuralStaticContinuationSetup().enabled = true;
    const uint index = model.addVariable(RVariable(R_VARIABLE_DISPLACEMENT));
    auto &field = model.getVariable(index);
    field.setApplyType(R_VARIABLE_APPLY_NODE);
    field.resize(3,model.getNNodes());
    field.setValue(1,2,0.125);
    QVERIFY_EXCEPTION_THROWN((RSolver{model,QString(),QString()}),RError);
    QCOMPARE(model.findVariable(R_VARIABLE_DISPLACEMENT),index);
    QCOMPARE(model.getVariable(index).getValue(1,2),0.125);
}

void TestStaticContinuationCli::continuation_data()
{
    QTest::addColumn<double>("rightEA");
    QTest::addColumn<int>("beforeFold");
    QTest::addColumn<int>("target");
    QTest::addColumn<QString>("extension");
    QTest::newRow("symmetric-binary") << 100000. << 29 << 130 << QString("rbm");
    QTest::newRow("unequal-ascii") << 65000. << 27 << 120 << QString("ram");
}

void TestStaticContinuationCli::continuation()
{
    QFETCH(double,rightEA);
    QFETCH(int,beforeFold);
    QFETCH(int,target);
    QFETCH(QString,extension);
    // CTest supplies an in-checkout template, so even QTemporaryDir never uses /tmp.
    const QString artifactRoot = qEnvironmentVariable("RANGE_CONTINUATION_TEST_ARTIFACTS");
    QVERIFY(!artifactRoot.isEmpty() && QDir(artifactRoot).exists());
    QTemporaryDir directory(QDir(artifactRoot).filePath("run-XXXXXX"));
    QVERIFY(directory.isValid());
    const QString seed = fixture(rightEA).write(directory.filePath("seed.")+extension,false);
    const auto seedHash = digest(bytes(seed));
    const QString source = directory.filePath("configured.")+extension;
    const QString parameters = directory.filePath("parameters.json");
    QFile parameterFile(parameters);
    QVERIFY(parameterFile.open(QIODevice::WriteOnly));
    const auto parameterBytes = QJsonDocument(QJsonObject{{"sourceSha256",seedHash},
                                                         {"parameters",settings(target)}}).toJson();
    QCOMPARE(parameterFile.write(parameterBytes),parameterBytes.size());
    parameterFile.close();
    const auto preview = execute(QStringLiteral(RANGE_MODEL_COMMAND_EXECUTABLE),
        {"--input",seed,"--parameters",parameters,"--dry-run",
         "--command","analysis.static_continuation.configure"},directory.path());
    QVERIFY2(preview.success,qPrintable(preview.diagnostic));
    const auto proposal = QJsonDocument::fromJson(preview.standardOutput).object();
    QCOMPARE(proposal.value("status").toString(),QString("preview"));
    QCOMPARE(proposal.value("units").toObject().value("displacementScaleM").toString(),QString("m"));
    QVERIFY(proposal.value("invalidation").toObject().value("results").toBool());
    QCOMPARE(proposal.value("readSet").toObject().value("supportedStateSha256").toString().size(),64);
    const auto configured = execute(QStringLiteral(RANGE_MODEL_COMMAND_EXECUTABLE),
        {"--input",seed,"--parameters",parameters,"--output",source,
         "--command","analysis.static_continuation.configure"},directory.path());
    QVERIFY2(configured.success,qPrintable(configured.diagnostic));
    QCOMPARE(digest(bytes(seed)),seedHash);
    QVERIFY(!bytes(source).isEmpty());
    const auto sourceHash = digest(bytes(source));
    const auto solverHash = digest(bytes(QStringLiteral(RANGE_FEA_SOLVER_EXECUTABLE)));
    const QString full = directory.filePath("full");
    const QString split = directory.filePath("split");
    const QString fullId = QStringLiteral("1045c0454c1a483299a9eec3a86f9908");
    const QString splitId = QStringLiteral("dc54a4bc392042f58253eb45166dd1fc");
    const QString fullJob = QStringLiteral("same-model-full-job");
    const QString splitJob = QStringLiteral("same-model-split-job");
    QVERIFY(QDir().mkdir(full));
    auto result = solve(seed,full,directory.path());
    QVERIFY2(result.completed && !result.success,qPrintable(result.diagnostic));
    QVERIFY(QDir(full).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot));
    result = execute(QStringLiteral(RANGE_FEA_SOLVER_EXECUTABLE),{"--file="+source},directory.path());
    QVERIFY2(result.completed && !result.success,qPrintable(result.diagnostic));
    QVERIFY2(result.diagnostic.contains("--continuation-output"),qPrintable(result.diagnostic));
    QCOMPARE(digest(bytes(source)),sourceHash);
    result = solve(source,full,directory.path(),{"--continuation-run-id=invalid"});
    QVERIFY2(result.completed && !result.success,qPrintable(result.diagnostic));
    QVERIFY2(result.diagnostic.contains("32 lowercase hexadecimal digits"),qPrintable(result.diagnostic));
    QVERIFY(QDir(full).isEmpty(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot));
    result = solve(source,full,directory.path(),{"--continuation-run-id="+fullId});
    QVERIFY2(result.success,qPrintable(result.diagnostic));
    QCOMPARE(object(QDir(full).filePath("run.json")).value("runId").toString(),fullId);
    Trace uninterrupted;
    verifyTrace(full,source,target,rightEA,uninterrupted);
    QCOMPARE(uninterrupted.points.size(),std::size_t(target+1));
    int folds = 0;
    for (std::size_t i=1;i<uninterrupted.points.size();++i)
        if (uninterrupted.points[i-1].tangent.back()*uninterrupted.points[i].tangent.back() < 0.) ++folds;
    QCOMPARE(folds,2);
    QVERIFY(-rise*uninterrupted.points.back().coordinates[1] >= 2.*rise);

    result = solve(source,split,directory.path(),{"--continuation-stop-after="+QString::number(beforeFold),
        "--continuation-run-id="+splitId});
    QVERIFY2(result.success,qPrintable(result.diagnostic));
    QCOMPARE(object(QDir(split).filePath("run.json")).value("runId").toString(),splitId);
    Trace prefix;
    verifyTrace(split,source,beforeFold,rightEA,prefix);
    QCOMPARE(prefix.checkpoints.size(),std::size_t(beforeFold+1));
    const QString latest = QDir(split).filePath("accepted.json");
    const auto retained = bytes(latest);
    const auto retainedRun = bytes(QDir(split).filePath("run.json"));
    const auto incomplete = RNativeResultBroker::publishStaticContinuation(
        split,jobProvenance(splitJob,sourceHash),splitId,solverHash);
    QVERIFY(!incomplete.valid);
    QCOMPARE(incomplete.code,QString("STATIC_CONTINUATION_INCOMPLETE"));
    result = solve(source,split,directory.path(),{"--continuation-resume","--continuation-run-id="+fullId});
    QVERIFY2(result.completed && !result.success,qPrintable(result.diagnostic));
    QVERIFY2(result.diagnostic.contains("differs from the expected job identity"),qPrintable(result.diagnostic));
    QCOMPARE(bytes(latest),retained);
    result = solve(source,split,directory.path(),{"--continuation-resume",
        "--continuation-stop-after="+QString::number(beforeFold+1),"--continuation-max-corrections=1"});
    QVERIFY2(result.completed && !result.success,qPrintable(result.diagnostic));
    QVERIFY2(result.diagnostic.contains("arc-length corrector did not converge"),qPrintable(result.diagnostic));
    QCOMPARE(bytes(latest),retained);
    QCOMPARE(bytes(QDir(split).filePath("run.json")),retainedRun);
    Trace afterFailure;
    verifyTrace(split,source,beforeFold,rightEA,afterFailure);
    QCOMPARE(afterFailure.checkpoints,prefix.checkpoints);

    result = solve(source,split,directory.path(),{"--continuation-resume","--continuation-run-id="+splitId});
    QVERIFY2(result.success,qPrintable(result.diagnostic));
    Trace resumed;
    verifyTrace(split,source,target,rightEA,resumed);
    QCOMPARE(resumed.checkpoints,uninterrupted.checkpoints);
    QCOMPARE(digest(bytes(source)),sourceHash);
    QCOMPARE(digest(bytes(seed)),seedHash);
    QCOMPARE(bytes(parameters),parameterBytes);

    const auto switched = RNativeResultBroker::publishStaticContinuation(
        split,jobProvenance(fullJob,sourceHash),fullId,solverHash);
    QVERIFY(!switched.valid);
    QCOMPARE(switched.code,QString("STATIC_CONTINUATION_JOB_MISMATCH"));
    const auto wrongRuntime = RNativeResultBroker::publishStaticContinuation(
        full,jobProvenance(fullJob,sourceHash),fullId,digest("other-executable"));
    QVERIFY(!wrongRuntime.valid);
    QCOMPARE(wrongRuntime.code,QString("STATIC_CONTINUATION_JOB_MISMATCH"));

    const QString fullCursorPath = QDir(full).filePath("accepted.json");
    const auto fullCursorBytes = bytes(fullCursorPath);
    const auto fullCursor = object(fullCursorPath);
    const QDir fullPoints(QDir(full).filePath("points"));
    const QDir terminalDir(fullPoints.filePath(fullCursor.value("pointDirectory").toString()));
    const QString terminalReceiptPath = terminalDir.filePath("point.json");
    const auto terminalReceiptBytes = bytes(terminalReceiptPath);
    const auto terminalReceipt = object(terminalReceiptPath);
    auto installRehashedReceipt = [&](const QJsonObject &replacement)
    {
        const auto replacementBytes = QJsonDocument(replacement).toJson(QJsonDocument::Compact);
        auto replacementCursor = fullCursor;
        replacementCursor["pointSha256"] = digest(replacementBytes);
        return writeBytes(terminalReceiptPath,replacementBytes) &&
               writeBytes(fullCursorPath,QJsonDocument(replacementCursor).toJson(QJsonDocument::Compact));
    };
    auto alteredReceipt = terminalReceipt;
    alteredReceipt["loadFactor"] = terminalReceipt.value("loadFactor").toDouble()+1.0;
    QVERIFY(installRehashedReceipt(alteredReceipt));
    const auto alteredLoad = RNativeResultBroker::publishStaticContinuation(
        full,jobProvenance(fullJob,sourceHash),fullId,solverHash);
    QVERIFY(!alteredLoad.valid);
    QCOMPARE(alteredLoad.code,QString("STATIC_CONTINUATION_CERTIFICATION_FAILED"));

    const QString terminalModelPath = terminalDir.filePath("model.rbm");
    const auto terminalModelBytes = bytes(terminalModelPath);
    const auto previousDir = terminalReceipt.value("previous").toObject().value("pointDirectory").toString();
    const auto previousModelBytes = bytes(fullPoints.filePath(previousDir+"/model.rbm"));
    QVERIFY(writeBytes(terminalModelPath,previousModelBytes));
    alteredReceipt = terminalReceipt;
    alteredReceipt["modelSha256"] = digest(previousModelBytes);
    QVERIFY(installRehashedReceipt(alteredReceipt));
    const auto alteredModel = RNativeResultBroker::publishStaticContinuation(
        full,jobProvenance(fullJob,sourceHash),fullId,solverHash);
    QVERIFY(!alteredModel.valid);
    QCOMPARE(alteredModel.code,QString("STATIC_CONTINUATION_CERTIFICATION_FAILED"));
    QVERIFY(writeBytes(terminalModelPath,terminalModelBytes));
    QVERIFY(writeBytes(terminalReceiptPath,terminalReceiptBytes));
    QVERIFY(writeBytes(fullCursorPath,fullCursorBytes));

    const auto fullManifest = RNativeResultBroker::publishStaticContinuation(
        full,jobProvenance(fullJob,sourceHash),fullId,solverHash);
    QVERIFY2(fullManifest.valid,qPrintable(fullManifest.code+" "+fullManifest.message));
    const auto splitManifest = RNativeResultBroker::publishStaticContinuation(
        split,jobProvenance(splitJob,sourceHash),splitId,solverHash);
    QVERIFY2(splitManifest.valid,qPrintable(splitManifest.code+" "+splitManifest.message));
    QVERIFY(fullManifest.artifactId != splitManifest.artifactId);
    QCOMPARE(fullManifest.manifest.value("sourceSnapshotRef"),splitManifest.manifest.value("sourceSnapshotRef"));
    QCOMPARE(fullManifest.manifest.value("jobId").toString(),fullJob);
    QCOMPARE(fullManifest.manifest.value("targetSequence").toInt(),target);
    const auto repeated = RNativeResultBroker::publishStaticContinuation(
        full,jobProvenance(fullJob,sourceHash),fullId,solverHash);
    QVERIFY(!repeated.valid);
    QCOMPARE(repeated.code,QString("MANIFEST_ALREADY_PUBLISHED"));

    const auto page = RNativeResultBroker::queryStaticContinuation(
        fullManifest.manifestPath,fullManifest.manifestSha256,fullJob,0,target+1);
    QVERIFY2(page.value("valid").toBool(),qPrintable(QString::fromUtf8(QJsonDocument(page).toJson())));
    QCOMPARE(page.value("coordinate").toObject().value("unit").toString(),QString("1"));
    QCOMPARE(page.value("analysisType").toString(),QString("static-continuation"));
    QCOMPARE(page.value("artifactId").toString(),fullManifest.artifactId);
    QVERIFY(!page.contains("timeS") && !page.contains("sourcePath"));
    QCOMPARE(page.value("total").toInt(),target+1);
    const auto entries = page.value("points").toArray();
    QCOMPARE(entries.size(),target+1);
    for (int index=0;index<=target;++index)
    {
        const auto point = entries[index].toObject();
        const auto &baseline = uninterrupted.points[index];
        QCOMPARE(point.value("sequence").toInt(-1),index);
        QCOMPARE(point.value("arcLength").toDouble(-1),baseline.arcLength);
        QCOMPARE(point.value("loadFactor").toDouble(),baseline.coordinates.back());
        QVERIFY(!point.contains("timeS") && !point.contains("modelPath"));
    }
    const auto middlePage = RNativeResultBroker::queryStaticContinuation(
        fullManifest.manifestPath,fullManifest.manifestSha256,fullJob,beforeFold,1);
    QVERIFY(middlePage.value("hasMore").toBool());
    QCOMPARE(middlePage.value("points").toArray(),QJsonArray{entries[beforeFold]});
    const auto wrongJob = RNativeResultBroker::queryStaticContinuation(
        fullManifest.manifestPath,fullManifest.manifestSha256,splitJob,0,1);
    QVERIFY(!wrongJob.value("valid").toBool());
    QCOMPARE(wrongJob.value("code").toString(),QString("STATIC_CONTINUATION_JOB_MISMATCH"));
    const auto wrongManifest = RNativeResultBroker::queryStaticContinuation(
        fullManifest.manifestPath,splitManifest.manifestSha256,fullJob,0,1);
    QVERIFY(!wrongManifest.value("valid").toBool());
    QCOMPARE(wrongManifest.value("code").toString(),QString("STATIC_CONTINUATION_DIGEST_MISMATCH"));

    const auto pointRef = entries[beforeFold].toObject();
    const auto pointSha = pointRef.value("pointSha256").toString();
    const auto modelSha = pointRef.value("modelSha256").toString();
    const auto point = RNativeResultBroker::readStaticContinuationPoint(
        fullManifest.manifestPath,fullManifest.manifestSha256,fullJob,beforeFold,pointSha,modelSha);
    QVERIFY2(point.valid,qPrintable(point.code+" "+point.message));
    QVERIFY(point.model);
    QCOMPARE(point.point,pointRef);
    QCOMPARE(point.artifactId,fullManifest.artifactId);
    const uint displacement = point.model->findVariable(R_VARIABLE_DISPLACEMENT);
    QVERIFY(displacement != RConstants::eod);
    QCOMPARE(point.model->getVariable(displacement).getValue(1,2),
             rise*uninterrupted.points[beforeFold].coordinates[1]);
    const auto wrongPoint = RNativeResultBroker::readStaticContinuationPoint(
        splitManifest.manifestPath,splitManifest.manifestSha256,splitJob,beforeFold,pointSha,modelSha);
    QVERIFY(!wrongPoint.valid && !wrongPoint.model);
    QCOMPARE(wrongPoint.code,QString("STATIC_CONTINUATION_POINT_MISMATCH"));

    const auto finalPointer = bytes(latest);
    RModel changedModel;
    changedModel.read(source);
    changedModel.setDescription(QStringLiteral("Different source bytes for the same structure"));
    const QString changedSource = changedModel.write(directory.filePath("changed.")+extension,false);
    result = solve(changedSource,split,directory.path(),{"--continuation-resume"});
    QVERIFY2(result.completed && !result.success,qPrintable(result.diagnostic));
    QVERIFY2(result.diagnostic.contains("Continuation MODEL digest mismatch"),qPrintable(result.diagnostic));
    QCOMPARE(bytes(latest),finalPointer);
    const QDir points(QDir(split).filePath("points"));
    const auto oldest = points.entryList(QStringList{"00001-*"},QDir::Dirs | QDir::NoDotAndDotDot);
    QCOMPARE(oldest.size(),qsizetype(1));
    const QString sealedPoint = points.filePath(oldest.front());
    const QString removed = directory.filePath("removed-accepted-point");
    QVERIFY(QDir().rename(sealedPoint,removed));
    const QString orphan = QStringLiteral("00001-eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee");
    QVERIFY(points.mkdir(orphan));
    result = solve(source,split,directory.path(),{"--continuation-resume"});
    QVERIFY2(result.completed && !result.success,qPrintable(result.diagnostic));
    QVERIFY2(result.diagnostic.contains("Invalid accepted continuation directory"),qPrintable(result.diagnostic));
    QCOMPARE(bytes(latest),finalPointer);
    const auto incompleteHistory = RNativeResultBroker::queryStaticContinuation(
        splitManifest.manifestPath,splitManifest.manifestSha256,splitJob,beforeFold,1);
    QVERIFY(!incompleteHistory.value("valid").toBool());
    QVERIFY(QDir().rename(removed,sealedPoint));

    // A corrupted accepted checkpoint must be denied before a new publication.
    const auto finalReceipt = object(latest);
    const QString checkpoint = QDir(split).filePath("points/"+finalReceipt.value("pointDirectory").toString()+"/accepted.arc");
    QFile corrupt(checkpoint);
    QVERIFY(corrupt.open(QIODevice::ReadWrite));
    const qint64 corruptOffset = corrupt.size()/2;
    QVERIFY(corrupt.seek(corruptOffset));
    const auto oldByte = corrupt.read(1);
    QCOMPARE(oldByte.size(),qsizetype(1));
    QVERIFY(corrupt.seek(corruptOffset));
    const char changedByte = char(oldByte.at(0)^1);
    QCOMPARE(corrupt.write(&changedByte,1),qint64(1));
    corrupt.close();
    result = solve(source,split,directory.path(),{"--continuation-resume"});
    QVERIFY2(result.completed && !result.success,qPrintable(result.diagnostic));
    QCOMPARE(bytes(latest),finalPointer);
    QCOMPARE(digest(bytes(source)),sourceHash);
    const auto corruptHistory = RNativeResultBroker::queryStaticContinuation(
        splitManifest.manifestPath,splitManifest.manifestSha256,splitJob,0,1);
    QVERIFY(!corruptHistory.value("valid").toBool());
    QCOMPARE(corruptHistory.value("code").toString(),QString("STATIC_CONTINUATION_DIGEST_MISMATCH"));
}

QTEST_GUILESS_MAIN(TestStaticContinuationCli)
#include "tst_static_continuation_cli.moc"
