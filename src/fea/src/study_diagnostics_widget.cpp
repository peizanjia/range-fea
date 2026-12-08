#include "study_diagnostics_widget.h"
#include "convergence_graph_widget.h"

#include <QCryptographicHash>
#include <QFileInfo>
#include <QFile>
#include <QDir>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QTableWidget>
#include <QTabWidget>
#include <QTextBrowser>
#include <QTimer>
#include <QVBoxLayout>
#include <cmath>
#include <utility>

namespace
{
bool validStamp(const QJsonObject &stamp)
{
    return !stamp.value("documentId").toString().isEmpty()
        && !stamp.value("revision").toString().isEmpty()
        && !stamp.value("sessionEpoch").toString().isEmpty();
}

bool jsonRevision(const QJsonObject &stamp, double &number)
{
    const QString revision = stamp.value("revision").toString();
    if (revision.isEmpty()) return false;
    for (const auto character : revision)
        if (character < QLatin1Char('0') || character > QLatin1Char('9')) return false;
    bool valid = false;
    const quint64 integer = revision.toULongLong(&valid);
    constexpr quint64 maximumExactJsonInteger = 9007199254740991ULL;
    if (!valid || integer > maximumExactJsonInteger) return false;
    number = double(integer);
    return true;
}

QString text(const QJsonValue &value)
{
    if (value.isString()) return value.toString().left(2048);
    if (value.isBool()) return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (value.isDouble()) return std::isfinite(value.toDouble()) ? QString::number(value.toDouble(),'g',10) : QString();
    if (value.isObject()) return QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact)).left(2048);
    if (value.isArray()) return QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact)).left(2048);
    return {};
}

QJsonObject select(const QJsonObject &object, const QStringList &keys)
{
    QJsonObject result;
    for (const auto &key : keys) if (object.contains(key)) result.insert(key,object.value(key));
    return result;
}

QTableWidget *table(QWidget *parent, const QString &name, const QStringList &headers)
{
    auto *result = new QTableWidget(0,headers.size(),parent);
    result->setObjectName(name);
    result->setHorizontalHeaderLabels(headers);
    result->setEditTriggers(QAbstractItemView::NoEditTriggers);
    result->setSelectionBehavior(QAbstractItemView::SelectRows);
    result->setWordWrap(true);
    result->verticalHeader()->hide();
    result->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    result->horizontalHeader()->setSectionResizeMode(headers.size()-1,QHeaderView::Stretch);
    result->setMinimumWidth(0);
    return result;
}

void row(QTableWidget *table, const QStringList &values)
{
    const int index = table->rowCount();
    table->insertRow(index);
    for (int column = 0; column < values.size(); ++column)
    {
        auto *item = new QTableWidgetItem(values[column]);
        item->setToolTip(values[column]);
        table->setItem(index,column,item);
    }
}

QJsonObject failureReport(const QJsonObject &job, const QJsonObject &source)
{
    const auto bound = job.value("trustedFailureDiagnosis").toObject();
    const auto package = bound.value("package").toObject();
    const auto bytes = QJsonDocument(package).toJson(QJsonDocument::Compact);
    if (package.isEmpty() || bytes.size() > 24*1024*1024
        || package.value("jobId") != job.value("jobId")
        || package.value("sourceId") != source.value("documentId")
        || package.value("modelRevision") != source.value("revision")
        || package.value("inputSnapshotSha256").toString().isEmpty()
        || package.value("inputSnapshotSha256") != job.value("inputSnapshotSha256")
        || package.value("inputPackageSha256").toString().isEmpty()
        || package.value("inputPackageSha256") != job.value("inputPackageSha256")
        || QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex()) != bound.value("packageSha256").toString()) return {};
    return package.value("diagnosticReport").toObject();
}

bool verificationMatches(const QJsonObject &verification, const QJsonObject &job)
{
    const auto identity = verification.value("identity").toObject();
    return job.value("state") == QJsonValue("succeeded") && job.value("eligibility") != QJsonValue("conflict")
        && job.value("resultArtifactVerified").toBool() && job.value("resultSourceBindingVerified").toBool()
        && job.value("resultManifestVerified").toBool()
        && verification.value("schema") == QJsonValue("range.verification-report/v1")
        && !job.value("jobId").toString().isEmpty()
        && identity.value("jobId") == job.value("jobId")
        && !job.value("resultArtifactId").toString().isEmpty()
        && identity.value("artifactId") == job.value("resultArtifactId")
        && !job.value("resultManifestSha256").toString().isEmpty()
        && identity.value("manifestSha256") == job.value("resultManifestSha256")
        && !job.value("inputSnapshotSha256").toString().isEmpty()
        && identity.value("inputSnapshotSha256") == job.value("inputSnapshotSha256")
        && !job.value("inputPackageSha256").toString().isEmpty()
        && identity.value("inputPackageSha256") == job.value("inputPackageSha256");
}
}

StudyDiagnosticsWidget::StudyDiagnosticsWidget(View view, QWidget *parent) : QWidget(parent), view(view)
{
    this->setObjectName(view == View::ResidualDiagnostics ? "studyResidualDiagnostics" : "resultsReliability");
    auto *layout = new QVBoxLayout(this);
    auto *top = new QHBoxLayout;
    sourceLabel = new QLabel(this);
    sourceLabel->setObjectName("diagnosticsSource");
    sourceLabel->setTextFormat(Qt::PlainText);
    sourceLabel->setWordWrap(true);
    sourceLabel->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    top->addWidget(sourceLabel,1);
    refreshButton = new QPushButton(tr("Refresh"),this);
    refreshButton->setObjectName("diagnosticsRefresh");
    top->addWidget(refreshButton);
    layout->addLayout(top);
    statusLabel = new QLabel(this);
    statusLabel->setObjectName("diagnosticsStatus");
    statusLabel->setTextFormat(Qt::PlainText);
    statusLabel->setWordWrap(true);
    layout->addWidget(statusLabel);
    tabs = new QTabWidget(this);
    tabs->setObjectName("diagnosticsPages");
    residualPlots = new QTabWidget(this);
    residualPlots->setObjectName("diagnosticsResidualPlots");
    metricsTable = table(this,"diagnosticsMetrics",{tr("Check"),tr("Recorded status"),tr("Evidence / scope")});
    issuesTable = table(this,"diagnosticsIssues",{tr("Severity"),tr("Diagnostic"),tr("Observation / allowed next step")});
    for (auto *grid : {metricsTable,issuesTable})
    {
        grid->horizontalHeader()->setSectionResizeMode(0,QHeaderView::Interactive);
        grid->horizontalHeader()->setSectionResizeMode(1,QHeaderView::Interactive);
        grid->setColumnWidth(0,grid == metricsTable ? 220 : 90);
        grid->setColumnWidth(1,grid == metricsTable ? 140 : 220);
    }
    evidenceText = new QTextBrowser(this);
    evidenceText->setObjectName("diagnosticsEvidence");
    evidenceText->setOpenExternalLinks(false);
    if (view == View::ResidualDiagnostics)
    {
        tabs->addTab(residualPlots,tr("Solver residuals"));
        tabs->addTab(issuesTable,tr("Diagnostics"));
        tabs->addTab(metricsTable,tr("Verification checks"));
    }
    else
    {
        tabs->addTab(metricsTable,tr("Reliability evidence"));
        tabs->addTab(issuesTable,tr("Diagnostics"));
        tabs->addTab(residualPlots,tr("Solver residuals"));
    }
    solverLogText = new QTextBrowser(this);
    solverLogText->setObjectName("diagnosticsSolverLog");
    solverLogText->setOpenExternalLinks(false);
    tabs->addTab(solverLogText,tr("Solver log"));
    tabs->addTab(evidenceText,tr("Sources and history"));
    layout->addWidget(tabs,1);
    limitsLabel = new QLabel(this);
    limitsLabel->setObjectName("diagnosticsLimits");
    limitsLabel->setTextFormat(Qt::PlainText);
    limitsLabel->setWordWrap(true);
    layout->addWidget(limitsLabel);
    auto *actions = new QHBoxLayout;
    recoveryButton = new QPushButton(tr("Review native continuation…"),this);
    recoveryButton->setObjectName("diagnosticsRecovery");
    recoveryButton->setToolTip(tr("Check the exact registered accepted checkpoint, then use the existing native preview and approval."));
    repairButton = new QPushButton(tr("Review improvements in Assist…"),this);
    repairButton->setObjectName("diagnosticsRepairReview");
    repairButton->setToolTip(tr("Open a normal Assist request containing these observations. Proposed changes follow the existing approval process."));
    actions->addWidget(recoveryButton);
    actions->addWidget(repairButton);
    actions->addStretch();
    layout->addLayout(actions);
    connect(refreshButton,&QPushButton::clicked,this,&StudyDiagnosticsWidget::refresh);
    connect(recoveryButton,&QPushButton::clicked,this,&StudyDiagnosticsWidget::requestRecovery);
    connect(repairButton,&QPushButton::clicked,this,&StudyDiagnosticsWidget::requestRepairReview);
    clearEvidence();
    updateView();
    auto *timer = new QTimer(this);
    timer->setInterval(2000);
    connect(timer,&QTimer::timeout,this,[this] {
        const auto state = job.value("state").toString();
        if (this->isVisible() && (state == "running" || state == "queued" || state == "cancelling")) this->refresh();
    });
    timer->start();
}

void StudyDiagnosticsWidget::setQueryHandler(QueryHandler handler) { queryHandler = std::move(handler); }
void StudyDiagnosticsWidget::setReportHandler(ReportHandler handler) { reportHandler = std::move(handler); }
void StudyDiagnosticsWidget::setValidationHandler(ReportHandler handler) { validationHandler = std::move(handler); }
void StudyDiagnosticsWidget::setAssistAvailable(bool available)
{
    assistAvailable = available;
    repairButton->setVisible(available);
    updateView();
}

void StudyDiagnosticsWidget::setDocument(uint id, const QString &name, const QJsonObject &stamp)
{
    if (modelID == id && modelName == name && sourceStamp == stamp) { refresh(); return; }
    modelID = id; modelName = name; sourceStamp = stamp;
    clearEvidence();
    updateView();
    if (refreshing) QTimer::singleShot(0,this,&StudyDiagnosticsWidget::refresh);
    else refresh();
}

void StudyDiagnosticsWidget::clearEvidence()
{
    report = {}; job = {}; inspection = {}; experiment = {}; recovery = {}; validation = {}; verification = {}; failureDiagnosis = {};
    queryErrors.clear();
    optionalReadbackMessages.clear();
    plottedFiles.clear();
    while (residualPlots->count()) { auto *widget = residualPlots->widget(0); residualPlots->removeTab(0); delete widget; }
    metricsTable->setRowCount(0); issuesTable->setRowCount(0); evidenceText->clear(); solverLogText->clear();
    recoveryButton->setEnabled(false); repairButton->setEnabled(false);
}

QJsonObject StudyDiagnosticsWidget::query(const QString &operation, const QJsonObject &parameters)
{
    if (!queryHandler) return {};
    const auto response = queryHandler(operation,parameters);
    if (response.value("status") != QJsonValue("ok"))
    {
        if (operation == "analysis.inspect" && response.value("code") == QJsonValue("READBACK_LIMIT_EXCEEDED"))
            optionalReadbackMessages.append(tr("Optional analysis readback unavailable (host limit). Native setup validation, registered jobs and residual logs remain available."));
        else queryErrors.append(operation + ": " + response.value("message").toString(tr("Evidence unavailable.")));
        return {};
    }
    return response.value("result").toObject();
}

void StudyDiagnosticsWidget::refresh()
{
    if (refreshing || !validStamp(sourceStamp)) return;
    QScopedValueRollback<bool> guard(refreshing,true);
    const auto selectedStamp = sourceStamp;
    const uint selectedModel = modelID;
    queryErrors.clear();
    optionalReadbackMessages.clear();
    QJsonObject nextReport = reportHandler ? reportHandler(selectedModel) : QJsonObject{};
    QJsonObject nextValidation = validationHandler ? validationHandler(selectedModel) : QJsonObject{};
    if (selectedStamp != sourceStamp || selectedModel != modelID) return;
    if (!nextValidation.isEmpty() && nextValidation.value("sourceStamp").toObject() != selectedStamp)
    {
        for (const auto &error : nextValidation.value("errors").toArray()) queryErrors.append(error.toString());
        nextValidation = {};
    }
    QJsonObject nextJob, nextInspection, nextExperiment, nextRecovery, nextVerification, nextFailure;
    if (nextReport.value("found").toBool() && !nextReport.value("jobId").toString().isEmpty())
    {
        const QString jobId = nextReport.value("jobId").toString();
        nextJob = query("native.job.query",{{"jobId",jobId}}).value("job").toObject();
        if (nextJob.value("jobId").toString() != jobId || !nextJob.value("found").toBool()
            || !validStamp(nextReport.value("sourceRuntimeStamp").toObject())
            || nextJob.value("sourceRuntimeStamp") != nextReport.value("sourceRuntimeStamp"))
        {
            queryErrors.append(tr("The registered job identity changed; its evidence was discarded."));
            nextJob = {};
            nextReport = {{"found",false},{"message",tr("Refresh the current document's registered job evidence.")}};
        }
        else
        {
            nextRecovery = query("native.job.recovery.query",{{"jobId",jobId}});
            if (nextRecovery.value("jobId").toString() != jobId) nextRecovery = {};
            const QString experimentId = nextJob.value("trustedExperimentId").toString();
            if (!experimentId.isEmpty())
            {
                nextExperiment = query("experiment.query",{{"experimentId",experimentId}});
                if (nextExperiment.value("experimentId").toString() != experimentId
                    || nextExperiment.value("sourceRuntimeStamp") != nextReport.value("sourceRuntimeStamp"))
                {
                    queryErrors.append(tr("The trusted experiment does not match this job source."));
                    nextExperiment = {};
                }
                const auto candidate = nextExperiment.value("verification").toObject();
                if (verificationMatches(candidate,nextJob)) nextVerification = candidate;
                else if (!candidate.isEmpty()) queryErrors.append(tr("Independent verification belongs to another job or artifact; no pass is inferred."));
            }
            nextFailure = failureReport(nextJob,nextReport.value("sourceRuntimeStamp").toObject());
            if (!nextJob.value("trustedFailureDiagnosis").toObject().isEmpty() && nextFailure.isEmpty())
                queryErrors.append(tr("The failure diagnosis package did not match its registered source and digest."));
        }
    }
    double expectedRevision = 0;
    if (jsonRevision(selectedStamp,expectedRevision))
    {
        QJsonObject inspectParameters{{"target",QJsonObject{{"documentId",selectedStamp.value("documentId")},{"sessionEpoch",selectedStamp.value("sessionEpoch")}}},
                                     {"expectedDocumentRevision",expectedRevision},{"basis","document"}};
        if (!nextJob.isEmpty()) inspectParameters.insert("jobId",nextJob.value("jobId"));
        nextInspection = query("analysis.inspect",inspectParameters);
    }
    else queryErrors.append(tr("The source revision cannot be represented exactly by the native analysis interface."));
    if (!nextInspection.isEmpty() && nextInspection.value("sourceRuntimeStamp").toObject() != selectedStamp)
    { queryErrors.append(tr("The physical readback is stale; refresh the selected document.")); nextInspection = {}; }
    const QString association = nextInspection.value("resultSource").toObject().value("status").toString();
    if (association == "stale" || association == "mismatch")
    {
        nextVerification = {};
        queryErrors.append(tr("The selected document does not match this result; no independent pass is applied to it."));
    }
    if (selectedStamp != sourceStamp || selectedModel != modelID) return;
    report = nextReport; validation = nextValidation; job = nextJob; inspection = nextInspection;
    experiment = nextExperiment; recovery = nextRecovery; verification = nextVerification; failureDiagnosis = nextFailure;
    updateResiduals();
    updateView();
}

void StudyDiagnosticsWidget::updateResiduals()
{
    QStringList files;
    if (report.value("found").toBool() && !job.isEmpty())
        for (const auto &value : report.value("convergence").toArray())
            if (!value.toString().isEmpty() && files.size() < 16) files.append(value.toString());
    files.removeDuplicates();
    if (files == plottedFiles && residualPlots->count() > 0) return;
    plottedFiles = files;
    while (residualPlots->count()) { auto *widget = residualPlots->widget(0); residualPlots->removeTab(0); delete widget; }
    for (const auto &file : files)
        residualPlots->addTab(new ConvergenceGraphWidget(file,residualPlots),QFileInfo(file).fileName());
    if (files.isEmpty())
    {
        auto *missing = new QLabel(report.value("message").toString(tr("No residual log is registered for this document revision.")),residualPlots);
        missing->setObjectName("diagnosticsResidualUnavailable"); missing->setTextFormat(Qt::PlainText); missing->setWordWrap(true); missing->setMargin(16);
        residualPlots->addTab(missing,tr("No recorded residuals"));
    }
}

void StudyDiagnosticsWidget::updateView()
{
    metricsTable->setRowCount(0); issuesTable->setRowCount(0);
    const bool selected = validStamp(sourceStamp);
    sourceLabel->setText(selected ? tr("%1 · document %2 · revision %3").arg(modelName,sourceStamp.value("documentId").toString(),sourceStamp.value("revision").toString())
                                  : tr("Select one document to inspect its native diagnostics and result evidence."));
    const QString jobId = job.value("jobId").toString();
    const QString state = job.value("state").toString();
    statusLabel->setText(!selected ? tr("No document selected.") : job.isEmpty()
        ? report.value("message").toString(tr("No registered job matches the selected document revision."))
        : tr("Job %1 · %2 · independent verification: %3").arg(jobId,state,verification.isEmpty() ? tr("not recorded for this result") : verification.value("status").toString()));
    if (!selected)
    {
        limitsLabel->clear(); evidenceText->clear(); recoveryButton->setEnabled(false); repairButton->setEnabled(false); return;
    }
    if (!validation.isEmpty())
        row(metricsTable,{tr("Native setup"),validation.value("valid").toBool() ? tr("Ready to solve") : tr("Needs attention"),
            tr("Current source setup validation; this is not a result-accuracy check.")});
    const bool artifactVerified = !job.isEmpty() && job.value("resultArtifactVerified").toBool()
        && job.value("resultSourceBindingVerified").toBool() && job.value("resultManifestVerified").toBool();
    row(metricsTable,{tr("Registered result identity"),artifactVerified ? tr("Verified") : tr("Not verified"),
        tr("Native artifact, source binding and manifest checks. Job: %1").arg(jobId.isEmpty() ? tr("none") : jobId)});
    row(metricsTable,{tr("Current document/result association"),inspection.value("resultSource").toObject().value("status").toString(tr("Unavailable")),
        tr("Read back from analysis.inspect for this exact document revision.")});
    const auto metrics = verification.value("metrics").toObject();
    int displayedMetrics = 0;
    for (auto it = metrics.constBegin(); it != metrics.constEnd() && displayedMetrics < 32; ++it,++displayedMetrics)
    {
        const auto metric = it.value().toObject();
        const QString detail = text(select(metric,{"value","limit","tolerance","required","evidence"}));
        row(metricsTable,{it.key(),metric.value("status").toString(tr("Not computed")),detail});
    }
    if (verification.isEmpty()) row(metricsTable,{tr("Independent numerical verification"),tr("Not recorded"),tr("A successful solver process and a small algebraic residual do not establish result accuracy.")});
    const auto convergence = verification.isEmpty() ? QJsonObject{} : experiment.value("convergence").toObject();
    row(metricsTable,{tr("Mesh / time-step convergence"),convergence.value("status").toString(tr("Not recorded")),
        convergence.isEmpty() ? tr("A separate native refinement study is needed before claiming discretization accuracy.")
                              : text(select(convergence,{"kind","levelsCompleted","toleranceRelative","adjacentChanges","stopReason"}))});
    row(metricsTable,{tr("Physical experiment validation"),tr("Not recorded"),tr("No experimental validation is supplied by these native numerical records.")});
    if (state == "failed" || state == "interrupted" || state == "cancelled")
        row(issuesTable,{state == "failed" ? tr("Error") : tr("Information"),tr("Native job: %1").arg(state),
            job.value("message").toString(tr("No cause is determined by the recorded terminal state alone."))});
    for (const auto &severity : {QStringLiteral("errors"),QStringLiteral("warnings")})
        for (const auto &value : validation.value(severity).toArray())
            if (issuesTable->rowCount() < 64) row(issuesTable,{severity == "errors" ? tr("Error") : tr("Warning"),tr("Native setup"),value.toString().left(2048)});
    for (const auto &value : failureDiagnosis.value("issues").toArray())
    {
        if (issuesTable->rowCount() >= 64) break;
        const auto issue = value.toObject();
        QStringList allowed;
        for (const auto &operation : issue.value("allowedOperations").toArray()) allowed.append(operation.toString());
        row(issuesTable,{issue.value("severity").toString(),issue.value("code").toString(),
            issue.value("message").toString() + (allowed.isEmpty() ? QString() : tr("\nSuggested operation: %1").arg(allowed.join(", ")))});
    }
    for (const auto &message : queryErrors)
        if (issuesTable->rowCount() < 64) row(issuesTable,{tr("Unavailable"),tr("Evidence readback"),message});
    for (const auto &message : optionalReadbackMessages)
        if (issuesTable->rowCount() < 64) row(issuesTable,{tr("Information"),tr("Optional analysis readback"),message});
    if (issuesTable->rowCount() == 0) row(issuesTable,{tr("Information"),tr("No recorded issues"),tr("No native setup or bound failure issue is recorded here. This is not a reliability certificate.")});
    metricsTable->resizeRowsToContents(); issuesTable->resizeRowsToContents();
    QStringList limits = optionalReadbackMessages;
    if (plottedFiles.isEmpty()) limits << tr("Residual evidence is absent for this revision; no convergence is inferred.");
    if (verification.isEmpty()) limits << tr("Independent verification is unavailable for this exact result.");
    if (convergence.isEmpty()) limits << tr("Next: review mesh and time-step sensitivity using a native refinement study.");
    if (!recovery.isEmpty()) limits << tr("Native continuation: %1 · %2").arg(recovery.value("eligibility").toString(),recovery.value("reason").toString(recovery.value("message").toString()));
    limitsLabel->setText(limits.join("\n"));
    const auto checkpoint = recovery.value("checkpoint").toObject();
    recoveryButton->setEnabled(!jobId.isEmpty() && recovery.value("eligibility") == QJsonValue("recoverable")
        && checkpoint.value("remainingSteps").toInt() > 0 && !checkpoint.value("checkpointSha256").toString().isEmpty());
    bool failedMetric = false;
    for (auto it = metrics.constBegin(); it != metrics.constEnd(); ++it) failedMetric |= it.value().toObject().value("status") == QJsonValue("fail");
    const bool manualFailure = state == "failed" && job.value("documentRepairEligible").toBool() && !job.contains("trustedFailureDiagnosis");
    repairButton->setEnabled(assistAvailable && (manualFailure || !validation.value("errors").toArray().isEmpty() || !validation.value("warnings").toArray().isEmpty()
                             || !failureDiagnosis.value("issues").toArray().isEmpty() || failedMetric));
    const QJsonObject evidence{{"selectedDocument",sourceStamp},{"registeredReport",select(report,{"jobId","scope","sourceRuntimeStamp","solverLog","convergence","message"})},
        {"job",select(job,{"jobId","state","message","inputSnapshotSha256","inputPackageSha256","resultArtifactId","resultManifestSha256","resultArtifactSha256","resultArtifactVerified","resultSourceBindingVerified","resultManifestVerified","nativeJobRecordRef"})},
        {"independentVerificationIdentity",verification.value("identity")},{"trustedExperimentId",experiment.value("experimentId")},
        {"numericalRepairs",experiment.value("repairs")},{"convergence",convergence},
        {"failureDiagnosisPackage",select(job.value("trustedFailureDiagnosis").toObject(),{"status","packageSha256","packageBytes"})},
        {"nativeRecovery",select(recovery,{"jobId","eligibility","reason","checkpoint"})}};
    evidenceText->setPlainText(QString::fromUtf8(QJsonDocument(evidence).toJson(QJsonDocument::Indented)).left(65536));
    const QString logPath = !job.isEmpty() && report.value("found").toBool() ? report.value("solverLog").toString() : QString();
    const QFileInfo logInfo(logPath);
    QFile log(logPath);
    if (!logPath.isEmpty() && logInfo.isAbsolute() && logInfo.isFile() && !logInfo.isSymLink()
        && logInfo.canonicalFilePath() == QDir::cleanPath(logInfo.absoluteFilePath()) && log.open(QIODevice::ReadOnly))
    {
        constexpr qint64 tailLimit = 64*1024;
        const qint64 size = log.size();
        log.seek(qMax<qint64>(0,size-tailLimit));
        const auto tail = log.read(tailLimit);
        solverLogText->setPlainText(tr("Registered job %1 · %2\nRecorded solver output (%3 of %4 bytes; diagnostic evidence, not an independent verification).\n\n")
            .arg(jobId,logPath).arg(tail.size()).arg(size)+QString::fromUtf8(tail));
    }
    else solverLogText->setPlainText(tr("No readable solver log is registered for this document revision."));
}

QJsonObject StudyDiagnosticsWidget::displaySnapshot() const
{
    return {{"sourceRuntimeStamp",sourceStamp},{"report",report},
        {"job",select(job,{"jobId","state","sourceRuntimeStamp","resultArtifactId"})},
        {"verification",verification},{"validation",validation},{"failureDiagnosis",failureDiagnosis},
        {"recovery",recovery},{"convergence",verification.isEmpty() ? QJsonObject{} : experiment.value("convergence").toObject()},
        {"repairHistory",experiment.value("repairs")},{"status",statusLabel->text()},{"limitations",limitsLabel->text()},
        {"readbackSource",inspection.value("sourceRuntimeStamp")},{"association",inspection.value("resultSource")},
        {"readErrors",QJsonArray::fromStringList(queryErrors)},
        {"optionalReadback",QJsonArray::fromStringList(optionalReadbackMessages)}};
}

void StudyDiagnosticsWidget::requestRecovery()
{
    const auto expectedStamp = sourceStamp;
    const QString expectedJob = job.value("jobId").toString();
    refresh();
    if (sourceStamp != expectedStamp || job.value("jobId").toString() != expectedJob || !recoveryButton->isEnabled()) return;
    emit nativeActionRequested("native.recovery.review",{{"jobId",expectedJob}});
}

void StudyDiagnosticsWidget::requestRepairReview()
{
    const auto expectedStamp = sourceStamp;
    const QString expectedJob = job.value("jobId").toString();
    refresh();
    if (sourceStamp != expectedStamp || job.value("jobId").toString() != expectedJob || !repairButton->isEnabled()) return;
    QStringList observations;
    for (int i = 0; i < issuesTable->rowCount() && i < 16; ++i)
        observations << issuesTable->item(i,1)->text()+": "+issuesTable->item(i,2)->text();
    const QString scope = expectedJob.isEmpty()
        ? tr("the pre-solve setup for %1 (document %2, revision %3)").arg(modelName,sourceStamp.value("documentId").toString(),sourceStamp.value("revision").toString())
        : tr("the recorded native diagnostics for %1 (document %2, revision %3, job %4)").arg(modelName,sourceStamp.value("documentId").toString(),sourceStamp.value("revision").toString(),expectedJob);
    const QString question = job.value("state") == "failed" && job.value("documentRepairEligible").toBool()
        ? tr("Repair %1. Use native_job_diagnose to read the recorded failure, inspect the affected model inputs, "
             "and propose a targeted edit. After approval, rerun the edited model and report the new job outcome.").arg(scope)
        : tr("Review %1. Explain the evidence and propose improvements for review through the existing approval workflow.\n%2")
              .arg(scope,observations.join("\n"));
    emit nativeActionRequested("assist.review-diagnostics",{{"jobId",expectedJob},{"sourceRuntimeStamp",sourceStamp},{"question",question}});
}
