#ifndef STUDY_DIAGNOSTICS_WIDGET_H
#define STUDY_DIAGNOSTICS_WIDGET_H

#include <QJsonObject>
#include <QStringList>
#include <QWidget>
#include <functional>

class QLabel;
class QPushButton;
class QTableWidget;
class QTabWidget;
class QTextBrowser;

//! Current-document evidence view. Providers must be trusted GUI-owned routes;
//! arbitrary paths and numerical evidence are never accepted from a user form.
class StudyDiagnosticsWidget : public QWidget
{
    Q_OBJECT
public:
    enum class View { ResidualDiagnostics, ResultReliability };
    using QueryHandler = std::function<QJsonObject(const QString &, const QJsonObject &)>;
    using ReportHandler = std::function<QJsonObject(uint)>;
    explicit StudyDiagnosticsWidget(View view, QWidget *parent = nullptr);
    //! Query handler returns the raw ModelCommandHost envelope (status/result).
    void setQueryHandler(QueryHandler handler);
    //! Report handler returns SolverManager::reportArtifacts(modelID) unchanged.
    void setReportHandler(ReportHandler handler);
    //! Optional SolverManager::validateRun(modelID), for native setup errors/
    //! warnings beyond the trusted rod/beam analysis-inspection scope.
    void setValidationHandler(ReportHandler handler);
    void setAssistAvailable(bool available);
    //! sourceRuntimeStamp must contain documentId, revision and sessionEpoch.
    //! Empty stamp clears the old document, plots, evidence and actions.
    void setDocument(uint modelID, const QString &name, const QJsonObject &sourceRuntimeStamp);
    QJsonObject displaySnapshot() const;
public slots:
    void refresh();
signals:
    //! native.recovery.review {jobId}: open the existing native recovery check/
    //! preview UI for exactly this registered job. Never submit automatically.
    //! assist.review-diagnostics {jobId, sourceRuntimeStamp, question}: open a
    //! normal, unapproved Assist task. Its usual proposal/approval rules apply.
    void nativeActionRequested(const QString &operation, const QJsonObject &parameters);
private:
    View view;
    QueryHandler queryHandler;
    ReportHandler reportHandler, validationHandler;
    uint modelID = 0;
    QString modelName;
    QJsonObject sourceStamp, report, job, inspection, experiment, recovery, validation, verification, failureDiagnosis;
    QStringList queryErrors, optionalReadbackMessages;
    bool refreshing = false;
    bool assistAvailable = true;
    QLabel *sourceLabel, *statusLabel, *limitsLabel;
    QPushButton *refreshButton, *recoveryButton, *repairButton;
    QTabWidget *tabs, *residualPlots;
    QTableWidget *metricsTable, *issuesTable;
    QTextBrowser *evidenceText, *solverLogText;
    QStringList plottedFiles;
    QJsonObject query(const QString &operation, const QJsonObject &parameters);
    void clearEvidence();
    void updateView();
    void updateResiduals();
    void requestRecovery();
    void requestRepairReview();
};

#endif
