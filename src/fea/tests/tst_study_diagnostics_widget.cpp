#include <QtTest>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPushButton>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QCryptographicHash>
#include <cmath>
#include "study_diagnostics_widget.h"
#include "convergence_graph_widget.h"
#include "series_plot_widget.h"

namespace
{
QJsonObject stamp(const QString &id = "document-a", const QString &revision = "7")
{
    return {{"documentId",id},{"revision",revision},{"sessionEpoch","session-a"}};
}
QJsonObject ok(const QJsonObject &result) { return {{"status","ok"},{"result",result}}; }

struct Evidence
{
    QJsonObject source = stamp();
    QJsonObject report{{"found",true},{"jobId","job-a"},{"sourceRuntimeStamp",source},{"convergence",QJsonArray{}}};
    QJsonObject job{{"found",true},{"jobId","job-a"},{"state","succeeded"},{"sourceRuntimeStamp",source},
        {"resultArtifactId","artifact-a"},{"resultManifestSha256",QString(64,'a')},
        {"inputSnapshotSha256",QString(64,'b')},{"inputPackageSha256",QString(64,'c')},
        {"resultArtifactVerified",true},{"resultSourceBindingVerified",true},{"resultManifestVerified",true},
        {"trustedExperimentId","experiment-a"}};
    QJsonObject verification{{"schema","range.verification-report/v1"},{"status","pass"},{"passed",true},
        {"identity",QJsonObject{{"jobId","job-a"},{"artifactId","artifact-a"},{"manifestSha256",QString(64,'a')},
            {"inputSnapshotSha256",QString(64,'b')},{"inputPackageSha256",QString(64,'c')}}},
        {"metrics",QJsonObject{{"staticResidual",QJsonObject{{"status","pass"},{"value",1.e-11},{"limit",1.e-7}}},
                               {"strainEnergy",QJsonObject{{"status","notComputed"},{"required",false}}}}}};
    QJsonObject experiment{{"experimentId","experiment-a"},{"sourceRuntimeStamp",source},{"verification",verification},
        {"convergence",QJsonObject{{"status","converged"},{"kind","mesh"},{"levelsCompleted",3}}}};
    QJsonObject recovery{{"found",true},{"jobId","job-a"},{"eligibility","recompute_required"},{"reason","No accepted checkpoint."}};
    QJsonObject validation{{"sourceStamp",source},{"valid",true},{"errors",QJsonArray{}},{"warnings",QJsonArray{}}};
    QStringList operations;
    QJsonObject query(const QString &operation, const QJsonObject &parameters)
    {
        operations << operation;
        if (operation == "native.job.query") return ok({{"job",job}});
        if (operation == "native.job.recovery.query") return ok(recovery);
        if (operation == "experiment.query") return ok(experiment);
        if (operation == "analysis.inspect")
        {
            const auto target = parameters.value("target").toObject();
            const auto revisionValue = parameters.value("expectedDocumentRevision");
            const double revision = revisionValue.toDouble(-1);
            // ModelCommandHost requires an exact numeric JSON unsigned integer;
            // sourceRuntimeStamp stores the same revision as a decimal string.
            if (target.size() != 2 || !target.value("documentId").isString() || !target.value("sessionEpoch").isString()
                || !revisionValue.isDouble() || !std::isfinite(revision) || revision < 0 || std::floor(revision) != revision
                || revision > 9007199254740991.0 || parameters.value("basis") != QJsonValue("document"))
                return {{"status","rejected"},{"message","Analysis source identity or basis is malformed."}};
            QJsonObject observed = stamp(target.value("documentId").toString(),QString::number(quint64(revision)));
            observed.insert("sessionEpoch",target.value("sessionEpoch"));
            return ok({{"sourceRuntimeStamp",observed},{"resultSource",QJsonObject{{"status","matched"}}}});
        }
        return {{"status","rejected"},{"message","Unsupported test read."}};
    }
    void connect(StudyDiagnosticsWidget &widget)
    {
        widget.setReportHandler([this](uint) { return report; });
        widget.setValidationHandler([this](uint) { return validation; });
        widget.setQueryHandler([this](const auto &op,const auto &params) { return query(op,params); });
        widget.setDocument(0,"Native specimen",source);
    }
};
}

class StudyDiagnosticsWidgetTest : public QObject
{
    Q_OBJECT
private slots:
    void inspectUsesStrictHostParameterTypes()
    {
        Evidence evidence;
        StudyDiagnosticsWidget widget(StudyDiagnosticsWidget::View::ResidualDiagnostics);
        evidence.connect(widget);
        QCOMPARE(widget.displaySnapshot().value("readbackSource").toObject(),evidence.source);
        QCOMPARE(widget.displaySnapshot().value("association").toObject().value("status").toString(),QString("matched"));
        QVERIFY(widget.displaySnapshot().value("readErrors").toArray().isEmpty());
        // The maximum exact JSON integer must also round-trip without truncation.
        evidence.source = stamp("document-max","9007199254740991");
        evidence.report = {{"found",false}};
        evidence.validation = {};
        widget.setDocument(1,"Maximum exact revision",evidence.source);
        QCOMPARE(widget.displaySnapshot().value("readbackSource").toObject(),evidence.source);
        evidence.operations.clear();
        widget.setDocument(1,"Unrepresentable revision",stamp("document-max","9007199254740992"));
        QVERIFY(!evidence.operations.contains("analysis.inspect"));
        QVERIFY(widget.displaySnapshot().value("readbackSource").toObject().isEmpty());
    }

    void preSolveAssistQuestionHasNoEmptyJobLabel()
    {
        Evidence evidence;
        evidence.report = {{"found",false}};
        evidence.validation.insert("valid",false);
        evidence.validation.insert("errors",QJsonArray{"A support is missing."});
        StudyDiagnosticsWidget widget(StudyDiagnosticsWidget::View::ResidualDiagnostics);
        evidence.connect(widget);
        QSignalSpy actions(&widget,&StudyDiagnosticsWidget::nativeActionRequested);
        auto *button = widget.findChild<QPushButton *>("diagnosticsRepairReview");
        QVERIFY(button->isEnabled()); button->click();
        QCOMPARE(actions.size(),1);
        const auto question = actions.first().at(1).toJsonObject().value("question").toString();
        QVERIFY(question.contains("pre-solve setup"));
        QVERIFY(!question.contains(", job "));
    }

    void optionalHostReadbackLimitPreservesNativeEvidence()
    {
        Evidence evidence;
        StudyDiagnosticsWidget widget(StudyDiagnosticsWidget::View::ResultReliability);
        widget.setReportHandler([&](uint) { return evidence.report; });
        widget.setValidationHandler([&](uint) { return evidence.validation; });
        widget.setQueryHandler([&](const QString &operation,const QJsonObject &parameters) {
            if (operation == "analysis.inspect") return QJsonObject{{"status","rejected"},{"code","READBACK_LIMIT_EXCEEDED"},
                {"message","Trusted analysis evidence exceeds the host readback limit."}};
            return evidence.query(operation,parameters);
        });
        widget.setDocument(0,"Large native model",evidence.source);
        const auto snapshot = widget.displaySnapshot();
        QCOMPARE(snapshot.value("job").toObject().value("jobId").toString(),QString("job-a"));
        QCOMPARE(snapshot.value("verification").toObject(),evidence.verification);
        QVERIFY(snapshot.value("validation").toObject().value("valid").toBool());
        QVERIFY(snapshot.value("readErrors").toArray().isEmpty());
        QCOMPARE(snapshot.value("optionalReadback").toArray().size(),1);
        QVERIFY(snapshot.value("limitations").toString().contains("Optional analysis readback unavailable (host limit)"));
        auto *issues = widget.findChild<QTableWidget *>("diagnosticsIssues");
        QVERIFY(issues);
        QCOMPARE(issues->rowCount(),1);
        QCOMPARE(issues->item(0,0)->text(),QString("Information"));
        QCOMPARE(issues->item(0,1)->text(),QString("Optional analysis readback"));
    }

    void exactVerificationPreservesComputedAndMissingMetrics()
    {
        Evidence evidence;
        StudyDiagnosticsWidget widget(StudyDiagnosticsWidget::View::ResultReliability);
        evidence.connect(widget);
        const auto snapshot = widget.displaySnapshot();
        QCOMPARE(snapshot.value("verification").toObject(),evidence.verification);
        QCOMPARE(snapshot.value("convergence").toObject().value("status").toString(),QString("converged"));
        QCOMPARE(snapshot.value("verification").toObject().value("metrics").toObject().value("strainEnergy").toObject().value("status").toString(),QString("notComputed"));
        QVERIFY(snapshot.value("limitations").toString().contains("Residual evidence is absent"));
        QVERIFY(!widget.findChild<QPushButton *>("diagnosticsRecovery")->isEnabled());
        for (const auto &operation : evidence.operations) QVERIFY(!operation.startsWith("command."));
    }

    void changedArtifactCannotReuseIndependentPass()
    {
        Evidence evidence;
        StudyDiagnosticsWidget widget(StudyDiagnosticsWidget::View::ResultReliability);
        evidence.connect(widget);
        evidence.job.insert("resultArtifactId","artifact-other");
        widget.refresh();
        QVERIFY(widget.displaySnapshot().value("verification").toObject().isEmpty());
        QVERIFY(widget.displaySnapshot().value("convergence").toObject().isEmpty());
        QVERIFY(widget.displaySnapshot().value("status").toString().contains("not recorded"));
        evidence.job.insert("resultArtifactId","artifact-a");
        evidence.job.insert("resultManifestVerified",false);
        widget.refresh();
        QVERIFY(widget.displaySnapshot().value("verification").toObject().isEmpty());
    }

    void documentSwitchClearsOldRunAndResiduals()
    {
        Evidence evidence;
        StudyDiagnosticsWidget widget(StudyDiagnosticsWidget::View::ResidualDiagnostics);
        evidence.connect(widget);
        evidence.report = {{"found",false},{"message","No job belongs to this revision."},{"convergence",QJsonArray{"/wrong/old.cvg"}}};
        evidence.validation.insert("sourceStamp",stamp("document-b"));
        widget.setDocument(1,"Other document",stamp("document-b"));
        const auto snapshot = widget.displaySnapshot();
        QVERIFY(snapshot.value("job").toObject().isEmpty());
        QVERIFY(snapshot.value("verification").toObject().isEmpty());
        QVERIFY(widget.findChildren<ConvergenceGraphWidget *>().isEmpty());
        widget.setDocument(0,{},{});
        QVERIFY(widget.displaySnapshot().value("sourceRuntimeStamp").toObject().isEmpty());
        QVERIFY(!widget.findChild<QPushButton *>("diagnosticsRepairReview")->isEnabled());
    }

    void nativeRecoveryRoutesExactJobAndRechecksBeforeAction()
    {
        Evidence evidence;
        evidence.recovery = {{"found",true},{"jobId","job-a"},{"eligibility","recoverable"},
            {"checkpoint",QJsonObject{{"checkpointSha256",QString(64,'d')},{"remainingSteps",9}}}};
        StudyDiagnosticsWidget widget(StudyDiagnosticsWidget::View::ResidualDiagnostics);
        evidence.connect(widget);
        QSignalSpy actions(&widget,&StudyDiagnosticsWidget::nativeActionRequested);
        auto *button = widget.findChild<QPushButton *>("diagnosticsRecovery");
        QVERIFY(button->isEnabled());
        button->click();
        QCOMPARE(actions.size(),1);
        QCOMPARE(actions.first().at(0).toString(),QString("native.recovery.review"));
        QCOMPARE(actions.first().at(1).toJsonObject(),(QJsonObject{{"jobId","job-a"}}));
        evidence.recovery.insert("eligibility","conflict");
        button->click();
        QCOMPARE(actions.size(),1);
        QVERIFY(!button->isEnabled());
        for (const auto &operation : evidence.operations) QVERIFY(!operation.startsWith("command."));
    }

    void sameDocumentRevisionRefreshesANewRegisteredJob()
    {
        Evidence evidence;
        StudyDiagnosticsWidget widget(StudyDiagnosticsWidget::View::ResultReliability);
        evidence.connect(widget);
        evidence.report.insert("jobId","job-b");
        evidence.job.insert("jobId","job-b");
        widget.setDocument(0,"Native specimen",evidence.source);
        QCOMPARE(widget.displaySnapshot().value("job").toObject().value("jobId").toString(),QString("job-b"));
        QVERIFY(widget.displaySnapshot().value("verification").toObject().isEmpty());
    }

    void boundFailureDiagnosisRequiresItsRegisteredDigest()
    {
        Evidence evidence;
        evidence.job.insert("state","failed");
        evidence.job.remove("trustedExperimentId");
        QJsonObject package{{"jobId","job-a"},{"sourceId","document-a"},{"modelRevision","7"},
            {"inputSnapshotSha256",QString(64,'b')},{"inputPackageSha256",QString(64,'c')},
            {"diagnosticReport",QJsonObject{{"issues",QJsonArray{QJsonObject{{"code","BC_UNDERCONSTRAINED"},{"severity","error"},
                {"message","Support direction is missing."},{"allowedOperations",QJsonArray{"proposeSupportChange"}}}}}}}};
        const auto digest = QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(package).toJson(QJsonDocument::Compact),QCryptographicHash::Sha256).toHex());
        QJsonObject bound{{"status","complete"},{"packageSha256",digest},{"package",package}};
        evidence.job.insert("trustedFailureDiagnosis",bound);
        StudyDiagnosticsWidget widget(StudyDiagnosticsWidget::View::ResidualDiagnostics);
        evidence.connect(widget);
        QVERIFY(!widget.displaySnapshot().value("failureDiagnosis").toObject().isEmpty());
        QVERIFY(widget.findChild<QPushButton *>("diagnosticsRepairReview")->isEnabled());
        package.insert("modelRevision","6");
        bound.insert("package",package); evidence.job.insert("trustedFailureDiagnosis",bound);
        widget.refresh();
        QVERIFY(widget.displaySnapshot().value("failureDiagnosis").toObject().isEmpty());
        QVERIFY(!widget.findChild<QPushButton *>("diagnosticsRepairReview")->isEnabled());
        evidence.job.remove("trustedFailureDiagnosis");
        evidence.job.insert("documentRepairEligible", true);
        widget.refresh();
        auto *repair = widget.findChild<QPushButton *>("diagnosticsRepairReview");
        QVERIFY(repair->isEnabled());
        QSignalSpy actions(&widget, &StudyDiagnosticsWidget::nativeActionRequested);
        repair->click();
        QCOMPARE(actions.size(), 1);
        QVERIFY(actions.first().at(1).toJsonObject().value("question").toString().contains("native_job_diagnose"));
    }

    void realResidualLogUsesExistingNativePlot()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QFile log(directory.filePath("native.cvg"));
        QVERIFY(log.open(QIODevice::WriteOnly));
        QVERIFY(log.write("Iteration;Solver residual\n1;1e-2\n2;1e-5\n3;1e-9\n") > 0);
        log.close();
        QFile solverLog(directory.filePath("native.log"));
        QVERIFY(solverLog.open(QIODevice::WriteOnly));
        QVERIFY(solverLog.write(QByteArray(80*1024,'A')+"NATIVE_LOG_TAIL_SENTINEL") > 0);
        solverLog.close();
        Evidence evidence;
        evidence.report.insert("convergence",QJsonArray{log.fileName()});
        evidence.report.insert("solverLog",solverLog.fileName());
        StudyDiagnosticsWidget widget(StudyDiagnosticsWidget::View::ResidualDiagnostics);
        evidence.connect(widget);
        const auto plots = widget.findChildren<ConvergenceGraphWidget *>();
        QCOMPARE(plots.size(),1);
        auto *plot = plots.first()->findChild<SeriesPlotWidget *>("convergencePlot");
        QVERIFY(plot && plot->hasDataset());
        QCOMPARE(plot->dataset().traces.first().points.size(),3);
        QCOMPARE(plot->dataset().traces.first().points.last().y(),-9.0);
        const auto *logView = widget.findChild<QTextBrowser *>("diagnosticsSolverLog");
        QVERIFY(logView && logView->toPlainText().contains("NATIVE_LOG_TAIL_SENTINEL"));
        QVERIFY(logView->toPlainText().size() < 70*1024);
        widget.resize(1000,720); widget.show(); QTest::qWait(20);
        const QString output = qEnvironmentVariable("RANGE_DIAGNOSTICS_TEST_RENDER");
        if (!output.isEmpty()) QVERIFY(widget.grab().save(output));
    }

    void setupObservationsOpenNormalAssistReview()
    {
        Evidence evidence;
        evidence.validation.insert("valid",false);
        evidence.validation.insert("errors",QJsonArray{"Structural material is missing."});
        StudyDiagnosticsWidget widget(StudyDiagnosticsWidget::View::ResidualDiagnostics);
        evidence.connect(widget);
        QSignalSpy actions(&widget,&StudyDiagnosticsWidget::nativeActionRequested);
        auto *button = widget.findChild<QPushButton *>("diagnosticsRepairReview");
        QVERIFY(button->isEnabled()); button->click();
        QCOMPARE(actions.size(),1);
        QCOMPARE(actions.first().at(0).toString(),QString("assist.review-diagnostics"));
        const auto parameters = actions.first().at(1).toJsonObject();
        QCOMPARE(parameters.value("sourceRuntimeStamp").toObject(),evidence.source);
        QVERIFY(parameters.value("question").toString().contains("Structural material is missing"));
        widget.setAssistAvailable(false);
        QVERIFY(!button->isEnabled());
        QVERIFY(button->isHidden());
    }
};

QTEST_MAIN(StudyDiagnosticsWidgetTest)
#include "tst_study_diagnostics_widget.moc"
