#include <QtGui/QCloseEvent>
#include <QApplication>
#include <QActionGroup>
#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QResizeEvent>
#include <QStackedWidget>
#include <QSignalBlocker>
#include <QStyleHints>
#include <QTabBar>
#include <QTimer>
#include <rgl_style.h>
#include <QMenuBar>
#include <QMenu>
#include <QGridLayout>
#include <QStatusBar>
#include <QSplitter>
#include <QScrollBar>
#include <QToolButton>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QSet>
#include <QFileDialog>
#include <QMessageBox>
#include <QPushButton>

#include <rbl_error.h>
#include <rbl_job_manager.h>

#if RANGE_ENABLE_AGENT
#include <ragent_evaluation_capture_store.h>
#endif

#include <rgl_first_run_dialog.h>
#include <rgl_progress_handler.h>
#include <rgl_message_box.h>
#include <rpiezo_experiment_service.h>

#include "action.h"
#include "antenna_control_dialog.h"
#include "bc_manager_tree.h"
#include "bc_tree.h"
#include "document_tree.h"
#include "draw_input_widget.h"
#include "ic_manager_tree.h"
#include "ic_tree.h"
#include "ec_manager_tree.h"
#include "ec_tree.h"
#include "material_manager_tree.h"
#include "material_tree.h"
#include "model_entity_display_properties_tree.h"
#include "model_entity_geometric_properties_tree.h"
#include "model_records_selector.h"
#include "piezo_comparison_widget.h"
#include "coursework_study_widget.h"
#include "project_documents_dialog.h"
#include "problem_tree.h"
#include "solver_manager.h"
#include "series_workbench_widget.h"
#include "results_variable_selector.h"
#include "results_variable_tree.h"
#include "main_window.h"
#include "application.h"
#include "mesh_sensitivity_dialog.h"
#include "study_diagnostics_widget.h"
#include <QUuid>
#include <QScopeGuard>
#include <QStandardPaths>
#include "session.h"
#include "geometry_transform_widget.h"
#include "workflow_widget.h"
#if RANGE_ENABLE_AGENT
#include "agent_widget.h"
#endif
#include "extension_widget.h"
#include "model_io.h"
#include "model_command_host.h"

#if RANGE_ENABLE_AGENT
namespace
{
class AgentEvaluationCaptureSession final
{
public:
    AgentEvaluationCaptureSession(AgentTaskRunner::EvaluationArm arm,
                                  std::shared_ptr<RAgentEvaluationCaptureStore> store,
                                  AgentEvaluationSlotBinding slotBinding)
        : expectedArm(AgentTaskRunner::evaluationArmId(arm)), store(std::move(store)),
          expectedSlotBinding(std::move(slotBinding))
    {
    }

    bool append(const QJsonObject &event)
    {
        const QString kind = event.value(QStringLiteral("kind")).toString();
        const bool isTerminal = kind == QStringLiteral("task_terminal");
        if (!store || terminalSeen) return false;
        const auto reject = [this, isTerminal] {
            if (isTerminal) terminalSeen = true;
            return false;
        };
        const QString task = event.value(QStringLiteral("taskId")).toString();
        const QString conversation = event.value(QStringLiteral("conversationId")).toString();
        if (task.isEmpty() || conversation.isEmpty()
            || event.value(QStringLiteral("evaluationArm")).toString() != expectedArm)
            return reject();
        if (expectedSlotBinding.enabled && slotBindingRejectedSeen && !isTerminal)
            return reject();

        if (taskId.isEmpty())
        {
            taskId = task;
            conversationId = conversation;
        }
        else if (task != taskId || conversation != conversationId)
        {
            return reject();
        }

        if (kind.isEmpty()) return reject();
        if (kind == QStringLiteral("slot_binding"))
        {
            static const QSet<QString> expectedFields{
                QStringLiteral("kind"), QStringLiteral("requestId"), QStringLiteral("taskId"),
                QStringLiteral("conversationId"), QStringLiteral("evaluationArm"), QStringLiteral("runId"),
                QStringLiteral("holdoutId"), QStringLiteral("slotId"), QStringLiteral("caseId"),
                QStringLiteral("repeat"), QStringLiteral("manifestCommitmentSha256"),
                QStringLiteral("promptSha256")};
            bool hasUnknownField = event.size() != expectedFields.size();
            for (auto it = event.constBegin(); !hasUnknownField && it != event.constEnd(); ++it)
                hasUnknownField = !expectedFields.contains(it.key());
            if (!expectedSlotBinding.enabled || slotBindingSeen || slotBindingAwaitingDispatch
                || slotDispatchSeen || isTerminal || hasUnknownField
                || event.value(QStringLiteral("runId")).toString() != expectedSlotBinding.runId
                || event.value(QStringLiteral("holdoutId")).toString() != expectedSlotBinding.holdoutId
                || event.value(QStringLiteral("slotId")).toString() != expectedSlotBinding.slotId
                || event.value(QStringLiteral("caseId")).toString() != expectedSlotBinding.caseId
                || !event.value(QStringLiteral("repeat")).isDouble()
                || event.value(QStringLiteral("repeat")).toDouble() != double(expectedSlotBinding.repeat)
                || event.value(QStringLiteral("promptSha256")).toString() != expectedSlotBinding.promptSha256
                || event.value(QStringLiteral("manifestCommitmentSha256")).toString()
                    != expectedSlotBinding.manifestCommitmentSha256
                || event.value(QStringLiteral("requestId")).toString().isEmpty())
                return reject();
            boundRequestId = event.value(QStringLiteral("requestId")).toString();
            slotBindingSeen = true;
            slotBindingAwaitingDispatch = true;
        }
        else if (expectedSlotBinding.enabled && kind == QStringLiteral("slot_binding_rejected"))
        {
            static const QSet<QString> expectedFields{
                QStringLiteral("kind"), QStringLiteral("requestId"), QStringLiteral("taskId"),
                QStringLiteral("conversationId"), QStringLiteral("evaluationArm"), QStringLiteral("runId"),
                QStringLiteral("holdoutId"), QStringLiteral("slotId"), QStringLiteral("caseId"),
                QStringLiteral("repeat"), QStringLiteral("manifestCommitmentSha256"),
                QStringLiteral("promptSha256"), QStringLiteral("reasonCode")};
            bool hasUnknownField = event.size() != expectedFields.size();
            for (auto it = event.constBegin(); !hasUnknownField && it != event.constEnd(); ++it)
                hasUnknownField = !expectedFields.contains(it.key());
            if (slotBindingSeen || slotBindingAwaitingDispatch || slotDispatchSeen || hasUnknownField
                || event.value(QStringLiteral("reasonCode")).toString().isEmpty()
                || event.value(QStringLiteral("runId")).toString() != expectedSlotBinding.runId
                || event.value(QStringLiteral("holdoutId")).toString() != expectedSlotBinding.holdoutId
                || event.value(QStringLiteral("slotId")).toString() != expectedSlotBinding.slotId
                || event.value(QStringLiteral("caseId")).toString() != expectedSlotBinding.caseId
                || !event.value(QStringLiteral("repeat")).isDouble()
                || event.value(QStringLiteral("repeat")).toDouble() != double(expectedSlotBinding.repeat)
                || event.value(QStringLiteral("manifestCommitmentSha256")).toString()
                    != expectedSlotBinding.manifestCommitmentSha256
                || event.value(QStringLiteral("promptSha256")).toString() != expectedSlotBinding.promptSha256
                || event.value(QStringLiteral("requestId")).toString().isEmpty())
                return reject();
            slotBindingRejectedSeen = true;
        }
        else if (expectedSlotBinding.enabled && kind == QStringLiteral("dispatch_intent"))
        {
            if (!slotBindingSeen)
                return reject();
            if (!slotDispatchSeen)
            {
                if (!slotBindingAwaitingDispatch
                    || event.value(QStringLiteral("requestId")).toString() != boundRequestId)
                    return reject();
                slotBindingAwaitingDispatch = false;
            }
            else if (slotBindingAwaitingDispatch
                     || event.value(QStringLiteral("requestId")).toString() == boundRequestId)
                return reject();
            slotDispatchSeen = true;
        }
        else if (expectedSlotBinding.enabled && slotBindingAwaitingDispatch)
        {
            // The slot binding must be immediately followed by its first dispatch intent.
            return reject();
        }
        QString error;
        const bool accepted = store->append(event, &error);
        if (isTerminal) terminalSeen = true;
        return accepted;
    }

private:
    const QString expectedArm;
    const std::shared_ptr<RAgentEvaluationCaptureStore> store;
    const AgentEvaluationSlotBinding expectedSlotBinding;
    QString taskId;
    QString conversationId;
    QString boundRequestId;
    bool slotBindingSeen = false;
    bool slotBindingAwaitingDispatch = false;
    bool slotDispatchSeen = false;
    bool slotBindingRejectedSeen = false;
    bool terminalSeen = false;
};
}
#endif

MainWindow::MainWindow(Session *session,
                       RCloudSessionManager *cloudSession,
                       RApplicationSettings *applicationSettings,
                       ActionList *actionList,
                       QWidget *parent
#if RANGE_ENABLE_AGENT
                       , AgentTaskRunner::EvaluationArm evaluationArm,
                       std::shared_ptr<RAgentEvaluationCaptureStore> evaluationCaptureStore,
                       AgentEvaluationSlotBinding evaluationSlotBinding
#endif
                       )
    : QMainWindow{parent}
    , session{session}
    , cloudSession{cloudSession}
    , applicationSettings{applicationSettings}
    , actionList{actionList}
    , isFirstRun{true}
{
    R_LOG_TRACE_IN;
    if (this->objectName().isEmpty())
    {
        this->setObjectName(QString::fromUtf8("MainWindow"));
    }

    this->readSettings();

    this->applyShortcutsToActions();

    this->setWindowTitle(RVendor::name() + " :: " + tr("Finite Element Analysis"));
    this->setWindowIcon(QIcon(":/icons/logos/pixmaps/range-fea.svg"));

    int toolbarIconSize = this->applicationSettings->getToolbarIconSize();
    this->setIconSize(QSize(toolbarIconSize,toolbarIconSize));
    this->setToolButtonStyle(Qt::ToolButtonIconOnly);

    this->setDockOptions(QMainWindow::ForceTabbedDocks);

    this->createMenus();
    this->createToolBars();
    this->createStatusBar();
    this->createCentralWidget();

    // A tab stack includes the minimum size of every page, including inactive
    // forms. Keep the original page objects and give long content its own
    // scrolling viewport instead of forcing the entire window to grow.
    const auto scrollable = [](QWidget *widget, const QString &name) {
        auto *scroll = new QScrollArea;
        scroll->setObjectName(name);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setWidget(widget);
        return scroll;
    };

    auto *modelDock = new QDockWidget(this);
    this->workspaceModelDock = modelDock;
    modelDock->setObjectName(QString::fromUtf8("modelDock"));
    modelDock->setWindowTitle(tr("Model tree"));
    modelDock->setTitleBarWidget(new QWidget(modelDock));
    this->addDockWidget(Qt::LeftDockWidgetArea, modelDock);

    QTabWidget *modelDockTabWidget = new QTabWidget;
    modelDockTabWidget->setObjectName("workspaceModelPages");
    modelDock->setWidget(modelDockTabWidget);

    this->modelsTab = this->createModelTab();
    modelDockTabWidget->addTab(scrollable(this->modelsTab,"modelTabScroll"),tr("Model tree"));

    this->documentsTab = this->createDocumentTab();
    modelDockTabWidget->addTab(scrollable(this->documentsTab,"documentsTabScroll"),tr("Documents"));

    this->recordsTab = this->createRecordsTab();
    this->centralTabWidget->setTimeline(this->recordsTab);
    this->recordsTab->hide();

    QDockWidget *solverDock = new QDockWidget(this);
    solverDock->setObjectName(QString::fromUtf8("solverDock"));
    solverDock->setWindowTitle(tr("Properties"));
    solverDock->setTitleBarWidget(new QWidget(solverDock));
    this->addDockWidget(Qt::RightDockWidgetArea, solverDock);

    QTabWidget *solverDockTabWidget = new QTabWidget;
    solverDockTabWidget->setObjectName("workspacePropertiesPages");
    solverDockTabWidget->tabBar()->hide();
    solverDock->setWidget(solverDockTabWidget);

    auto *displayTab = new ModelEntityDisplayPropertiesTree;
    auto *geometryTab = new ModelEntityGeometricPropertiesTree;
    solverDockTabWidget->addTab(scrollable(displayTab, "displayPropertiesScroll"), tr("Display"));
    solverDockTabWidget->addTab(scrollable(geometryTab, "geometryPropertiesScroll"), tr("Geometry"));

    this->problemTab = this->createProblemTab();
    solverDockTabWidget->addTab(scrollable(this->problemTab, "problemTabScroll"),tr("Problem"));

    this->bcTab = this->createBcTab();
    solverDockTabWidget->addTab(scrollable(this->bcTab, "boundaryConditionsTabScroll"),tr("Boundary conditions"));

    this->icTab = this->createIcTab();
    solverDockTabWidget->addTab(scrollable(this->icTab, "initialConditionsTabScroll"),tr("Initial conditions"));

    this->ecTab = this->createEcTab();
    solverDockTabWidget->addTab(scrollable(this->ecTab, "environmentConditionsTabScroll"),tr("Environment conditions"));

    this->materialTab = this->createMaterialTab();
    solverDockTabWidget->addTab(scrollable(this->materialTab, "materialTabScroll"),tr("Material"));

    connect(session, &Session::solverResultAvailable, this,
            [this](const QString &document, quint64, const QString &, bool attached) {
        if (!attached || !this->session->trylock()) return;
        const auto unlock = qScopeGuard([this] { this->session->unlock(); });
        const uint id = this->session->findModelByCommandIdentity(document);
        if (id != RConstants::eod)
            attachedResultRevisions.insert(document, this->session->modelCommandStamp(id).second);
    });
    connect(session,&Session::runtimeDocumentRemoved,this,[this](const QString &id) {
        attachedResultRevisions.remove(id);
    });
    this->resultsTab = this->createResultsTab();
    solverDockTabWidget->addTab(scrollable(this->resultsTab, "resultsTabScroll"),tr("Results"));
    auto *controlDock = new QDockWidget(tr("Dynamics & control"), this);
    controlDock->setObjectName("controlDock");
    auto *workflowWidget = new WorkflowWidget(controlDock);
    workflowWidget->setSession(session);
    controlDock->setWidget(scrollable(workflowWidget, "controlWorkflowScroll"));
    addDockWidget(Qt::BottomDockWidgetArea, controlDock);
    connect(session, &Session::solverResultAvailable, workflowWidget, &WorkflowWidget::showDocumentResult);
    connect(workflowWidget, &WorkflowWidget::openResultRequested, this, [](const QString &path) {
        RJobManager::getInstance().submit(new ModelIO(MODEL_IO_OPEN, path));
    });
    connect(workflowWidget, &WorkflowWidget::openResultRequested, this, [this] {
        if (auto *results = findChild<QToolButton *>("workspaceResults")) results->click();
    });
#if RANGE_ENABLE_AGENT
    auto *agentDock = new QDockWidget(tr("Assistant"), this);
    agentDock->setObjectName("agentDock");
    agentDock->setMinimumWidth(340);
    auto *agent = new AgentWidget(session->getModelCommandHost(), workflowWidget->transport(), agentDock,
                                  nullptr, AgentTaskRunner::AccessPolicy::ReadWrite,
                                  !evaluationSlotBinding.enabled, evaluationArm,
                                  evaluationSlotBinding);
    if (evaluationCaptureStore)
    {
        auto captureSession = std::make_shared<AgentEvaluationCaptureSession>(evaluationArm,
                                                                              evaluationCaptureStore,
                                                                              evaluationSlotBinding);
        if (!agent->setProviderCaptureRecorder([captureSession](const QJsonObject &event) {
                return captureSession->append(event);
            }))
        {
            agent->setEnabled(false);
            if (auto *status = agent->findChild<QLabel *>(QStringLiteral("agentConversationStatus")))
                status->setText(tr("Evaluation capture setup failed; the Assistant is disabled."));
        }
    }
    agentDock->setWidget(agent);
    addDockWidget(Qt::RightDockWidgetArea, agentDock);
    tabifyDockWidget(solverDock, agentDock);
#endif
    setCorner(Qt::BottomRightCorner, Qt::RightDockWidgetArea);
    setCorner(Qt::BottomLeftCorner, Qt::LeftDockWidgetArea);
    solverDockTabWidget->addTab(scrollable(new ExtensionWidget(workflowWidget->transport(), solverDockTabWidget), "extensionsTabScroll"), tr("Extensions"));

    this->createWorkspaceNavigation(modelDockTabWidget, solverDock, solverDockTabWidget,
                                    controlDock, workflowWidget
#if RANGE_ENABLE_AGENT
                                    , agentDock
#endif
                                    );

    if (!this->restoreGeometry(this->applicationSettings->value("mainWindow/geometry").toByteArray()))
        this->resize(1320, 820);
    const bool restoredLayout = this->restoreState(
        this->applicationSettings->value("mainWindow/workspaceState").toByteArray(), 2);

    auto *panelsMenu = menuBar()->addMenu(tr("Panels"));
    auto *toolbarsMenu = panelsMenu->addMenu(tr("Toolbars"));
    for (const char *name : {"mainToolBar", "drawToolBar", "surfaceToolBar"})
        toolbarsMenu->addAction(findChild<QToolBar *>(name)->toggleViewAction());
#if RANGE_ENABLE_AGENT
    for (auto *dock : {modelDock, solverDock, agentDock, controlDock})
#else
    for (auto *dock : {modelDock, solverDock, controlDock})
#endif
    {
        auto *action = dock->toggleViewAction();
        panelsMenu->addAction(action);
        connect(action, &QAction::triggered, dock, [dock](bool visible) {
            if (visible) dock->raise();
        });
    }
    const auto resetWorkspace = [=, this] {
        for (const char *name : {"mainToolBar", "drawToolBar", "surfaceToolBar"})
            findChild<QToolBar *>(name)->hide();
        findChild<QToolBar *>("workspaceToolBar")->show();
        controlDock->setFloating(false);
        controlDock->hide();
        modelDock->setFloating(false);
        solverDock->setFloating(false);
        addDockWidget(Qt::LeftDockWidgetArea, modelDock);
        addDockWidget(Qt::RightDockWidgetArea, solverDock);
#if RANGE_ENABLE_AGENT
        agentDock->hide();
        tabifyDockWidget(solverDock, agentDock);
#endif
        modelDock->setVisible(width() >= compactWorkspaceWidth);
        solverDock->show();
        resizeDocks({modelDock, solverDock}, {224, width() < compactWorkspaceWidth ? 264 : 294}, Qt::Horizontal);
        solverDock->raise();
    };
    panelsMenu->addAction(tr("Reset workspace layout"), this, resetWorkspace);
    panelsMenu->addAction(tr("Extensions"), this, [solverDock, solverDockTabWidget] {
        if (auto *page = solverDockTabWidget->findChild<QScrollArea *>("extensionsTabScroll"))
        {
            solverDockTabWidget->setCurrentWidget(page);
            solverDock->show();
            solverDock->raise();
        }
    });
    const QByteArray previousLayout = this->applicationSettings->value("mainWindow/windowState").toByteArray();
    if (!previousLayout.isEmpty())
    {
        auto *restore = panelsMenu->addAction(tr("Restore previous saved layout"), this, [this, previousLayout] {
            QMainWindow::restoreState(previousLayout);
        });
        restore->setObjectName("restorePreviousWorkspaceLayout");
    }
    if (!restoredLayout)
        resetWorkspace();
    this->compactWorkspace = width() < compactWorkspaceWidth;
#if RANGE_ENABLE_AGENT
    if (evaluationSlotBinding.enabled)
    {
        agentDock->show();
        agentDock->raise();
        controlDock->show();
        resizeDocks({modelDock, agentDock}, {190, 340}, Qt::Horizontal);
        resizeDocks({controlDock}, {220}, Qt::Vertical);
    }
#endif

    // Toolbar icon size changed signal
    QObject::connect(this->applicationSettings,&RApplicationSettings::toolbarIconSizeChanged,this,&MainWindow::onToolbarIconSizeChanged);

    // Main progress signals
    QObject::connect(&RProgressHandler::getInstance(),&RProgressHandler::progress,this,&MainWindow::onMainProgress);
    QObject::connect(&RProgressHandler::getInstance(),&RProgressHandler::progressInitialize,this,&MainWindow::onMainProgressInitialize);
    QObject::connect(&RProgressHandler::getInstance(),&RProgressHandler::progressFinalize,this,&MainWindow::onMainProgressFinalize);

    // Solver manager signals.
    QObject::connect(&SolverManager::getInstance(),&SolverManager::jobBlocking,this,&MainWindow::onJobBlocking);

    // Draw engine signals.
    QObject::connect(this->session->getDrawEngine(),&DrawEngine::objectAdded,this,&MainWindow::onDrawObjectAdded);
    QObject::connect(this->session->getDrawEngine(),&DrawEngine::objectRemoved,this,&MainWindow::onDrawObjectRemoved);
    QObject::connect(this->session->getDrawEngine(),&DrawEngine::objectsRemoved,this,&MainWindow::onDrawObjectRemoved);

    // Job manager signals
    QObject::connect(&RJobManager::getInstance(),&RJobManager::jobBlocking,this,&MainWindow::onJobBlocking);
    QObject::connect(&RJobManager::getInstance(),&RJobManager::jobStarted,this,&MainWindow::onJobStarted);
    QObject::connect(&RJobManager::getInstance(),&RJobManager::jobFinished,this,&MainWindow::onJobEnded);

    // Connect model modification signals
    QObject::connect(this->session,&Session::modelAdded,this,&MainWindow::onModelAdded);
    QObject::connect(this->session,&Session::modelRemoved,this,&MainWindow::onModelRemoved);
    QObject::connect(this->session,&Session::modelChanged,this,&MainWindow::onModelChanged);

    // Connect problem modification signals
    QObject::connect(this->session,&Session::problemChanged,this,&MainWindow::onProblemChanged);

    // Connect results modification signals
    QObject::connect(this->session,&Session::resultsChanged,this,&MainWindow::onResultsChanged);

    // Model selection signals
    QObject::connect(this->session,&Session::entityVisibilityChanged,this,&MainWindow::onEntityVisibilityChanged);

    // Number of history records has changed.
    QObject::connect(this->session,&Session::nHistoryRecordsChanged,this,&MainWindow::onNHistoryRecordsChanged);

    if (this->isFirstRun)
    {
        RFirstRunDialog(this).exec();
    }

    R_LOG_TRACE_OUT;
}

void MainWindow::createWorkspaceNavigation(QTabWidget *modelPages, QDockWidget *propertiesDock,
                                           QTabWidget *propertyPages, QDockWidget *workflowDock,
                                           WorkflowWidget *workflow
#if RANGE_ENABLE_AGENT
                                           , QDockWidget *assistantDock
#endif
                                           )
{
    enum Workspace { ModelWorkspace, MeshWorkspace, PhysicsWorkspace, StudyWorkspace, ResultsWorkspace };
    auto *header = new QWidget;
    header->setObjectName("workspaceHeader");
    header->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Preferred);
    auto *row = new QHBoxLayout(header);
    row->setContentsMargins(12,6,12,6);
    row->setSpacing(6);

    const auto button = [](const QString &text, const char *name = nullptr) {
        auto *widget = new QToolButton;
        if (name) widget->setObjectName(name);
        widget->setText(text);
        widget->setFocusPolicy(Qt::TabFocus);
        widget->setToolButtonStyle(Qt::ToolButtonTextOnly);
        return widget;
    };
    auto *treeToggle = button(tr("Tree"), "workspaceTreeToggle");
    treeToggle->setAccessibleName(tr("Toggle model tree"));
    treeToggle->setCheckable(true);
    connect(treeToggle, &QToolButton::toggled, this->workspaceModelDock, &QDockWidget::setVisible);
    connect(this->workspaceModelDock->toggleViewAction(), &QAction::toggled, treeToggle, [treeToggle](bool visible) {
        const QSignalBlocker block(treeToggle);
        treeToggle->setChecked(visible);
    });
    row->addWidget(treeToggle);

    auto *title = new QLabel;
    title->setObjectName("workspaceDocumentTitle");
    title->setTextFormat(Qt::PlainText);
    title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *project = new QLabel;
    project->setObjectName("workspaceProjectTitle");
    project->setTextFormat(Qt::PlainText);
    project->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *identity = new QWidget;
    auto *identityColumn = new QVBoxLayout(identity);
    identityColumn->setContentsMargins(5,0,2,0);
    identityColumn->setSpacing(0);
    identityColumn->addWidget(title);
    identityColumn->addWidget(project);
    identity->setMinimumWidth(108);
    identity->setMaximumWidth(290);
    row->addWidget(identity, 1);

    auto *workspaces = new QWidget;
    workspaces->setObjectName("workspaceNavigation");
    auto *nav = new QHBoxLayout(workspaces);
    nav->setContentsMargins(3,3,3,3);
    nav->setSpacing(2);
    auto *group = new QButtonGroup(workspaces);
    const QStringList labels{tr("Model"), tr("Mesh"), tr("Physics"), tr("Study"), tr("Results")};
    const QList<const char *> names{"workspaceModel", "workspaceMesh", "workspacePhysics", "workspaceStudy", "workspaceResults"};
    for (int i = 0; i < labels.size(); ++i)
    {
        auto *item = button(labels[i], names[i]);
        item->setCheckable(true);
        group->addButton(item, i);
        nav->addWidget(item);
    }
    row->addStretch(1);
    row->addWidget(workspaces);
    row->addStretch(1);

#if RANGE_ENABLE_AGENT
    auto *assistant = button(tr("Assistant"), "workspaceAssistant");
    connect(assistant, &QToolButton::clicked, assistantDock, [assistantDock, propertiesDock] {
        if (assistantDock->isVisible())
        {
            assistantDock->hide();
            propertiesDock->show();
            propertiesDock->raise();
        }
        else
        {
            assistantDock->show();
            assistantDock->raise();
        }
    });
    row->addWidget(assistant);
#endif
    auto *theme = button(tr("Theme"), "workspaceTheme");
    auto *themes = new QMenu(theme);
    auto *themeGroup = new QActionGroup(themes);
    for (const auto scheme : RApplicationSettings::getColorSchemes())
    {
        auto *action = themes->addAction(RStyle::colorSchemeToText(scheme));
        action->setCheckable(true);
        action->setData(int(scheme));
        themeGroup->addAction(action);
        connect(action, &QAction::triggered, this, [this, scheme] { applicationSettings->setColorScheme(scheme); });
    }
    connect(themes, &QMenu::aboutToShow, this, [this, themeGroup] {
        for (auto *action : themeGroup->actions())
            action->setChecked(action->data().toInt() == int(applicationSettings->getColorScheme()));
    });
    theme->setMenu(themes);
    theme->setPopupMode(QToolButton::InstantPopup);
    row->addWidget(theme);

    auto *primary = button(tr("Check and solve"), "workspacePrimaryAction");
    auto *solve = button(tr("Check and solve"), "workspaceSolve");
    auto *exportCsv = button(tr("Export CSV"), "workspaceExportCsv");
    auto *curveView = workflow->curveWorkspace();
    connect(exportCsv, &QToolButton::clicked, curveView, &SeriesWorkbenchWidget::requestRawExport);
    exportCsv->hide();
    auto *exportControlCsv = button(tr("Export CSV"), "workspaceExportControlCsv");
    auto *controlComparison = new PiezoComparisonWidget(centralTabWidget);
    controlComparison->hide();
    exportControlCsv->hide();
    exportControlCsv->setEnabled(controlComparison->canExport());
    connect(exportControlCsv,&QToolButton::clicked,controlComparison,&PiezoComparisonWidget::requestExport);
    connect(controlComparison,&PiezoComparisonWidget::exportAvailabilityChanged,
            exportControlCsv,&QToolButton::setEnabled);
    auto *exports = new QMenu(primary);
    exports->addAction(tr("Save viewport image…"), this, [this] {
        auto *modelWindow = qobject_cast<SubWindow *>(centralTabWidget->getMdiArea()->activeSubWindow());
        if (modelWindow) modelWindow->onScreenshot();
    });
    exports->addAction(this->actionList->getAction(Action::ACTION_REPORT_CREATE_REPORT));
    primary->setText(tr("Export"));
    primary->setMenu(exports);
    primary->setPopupMode(QToolButton::InstantPopup);
    auto *solveAction = this->actionList->getAction(Action::ACTION_SOLVER_START);
    connect(solve, &QToolButton::clicked, this, [group, solveAction] {
        group->button(StudyWorkspace)->click();
        solveAction->trigger();
    });
    connect(solveAction, &QAction::changed, solve, [solve, solveAction] { solve->setEnabled(solveAction->isEnabled()); });
    solve->setEnabled(solveAction->isEnabled());
    row->addWidget(solve);
    row->addWidget(primary);
    row->addWidget(exportCsv);
    row->addWidget(exportControlCsv);

    auto *toolbar = findChild<QToolBar *>("workspaceToolBar");
    toolbar->addWidget(header);

    auto *routes = new QStackedWidget;
    routes->setObjectName("workspaceContext");
    routes->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    static_cast<QVBoxLayout *>(centralTabWidget->layout())->insertWidget(0,routes);

    const auto revealPage = [propertiesDock, propertyPages](const QString &objectName) {
        for (int index = 0; index < propertyPages->count(); ++index)
        {
            if (propertyPages->widget(index)->objectName() != objectName) continue;
            propertyPages->setCurrentIndex(index);
            propertiesDock->show();
            propertiesDock->raise();
            break;
        }
    };
    auto *heading = new QLabel(propertiesDock);
    heading->setObjectName("workspacePropertiesHeading");
    heading->setMinimumHeight(35);
    propertiesDock->setTitleBarWidget(heading);
    connect(propertyPages, &QTabWidget::currentChanged, heading, [heading, propertyPages](int index) {
        heading->setText(index >= 0 ? propertyPages->tabText(index) : QString());
    });
    heading->setText(propertyPages->tabText(propertyPages->currentIndex()));

    auto *records = qobject_cast<ModelRecordsSelector *>(recordsTab);
    records->setTimelineOnly(true);
    auto *animationProperties = new QScrollArea;
    animationProperties->setObjectName("animationPropertiesScroll");
    animationProperties->setFrameShape(QFrame::NoFrame);
    animationProperties->setWidgetResizable(true);
    animationProperties->setWidget(records->createAnimationProperties());
    propertyPages->addTab(animationProperties,tr("Animation properties"));
    auto *courseworkStudy = new CourseworkStudyWidget(centralTabWidget);
    courseworkStudy->hide();
    auto *residuals = new StudyDiagnosticsWidget(StudyDiagnosticsWidget::View::ResidualDiagnostics,centralTabWidget);
    auto *reliability = new StudyDiagnosticsWidget(StudyDiagnosticsWidget::View::ResultReliability,centralTabWidget);
    residuals->hide();
    reliability->hide();
    const auto leaveDiagnostics = [this,residuals,reliability] {
        for (auto *page : {residuals,reliability})
            if (!page->isHidden()) centralTabWidget->removeWorkspaceView(page);
    };
    const auto leaveCurves = [this, curveView, workflow, exportCsv, exportControlCsv, controlComparison, courseworkStudy, leaveDiagnostics] {
        leaveDiagnostics();
        if (!courseworkStudy->isHidden())
            centralTabWidget->removeWorkspaceView(courseworkStudy);
        if (!exportCsv->isHidden())
        {
            centralTabWidget->removeWorkspaceView(curveView);
            curveView->setWorkspacePresentation(false);
            workflow->restoreCurveComparison();
            exportCsv->hide();
        }
        if (!exportControlCsv->isHidden())
        {
            centralTabWidget->removeWorkspaceView(controlComparison);
            exportControlCsv->hide();
        }
    };
    const auto openWorkflow = [this, workflowDock, workflow](void (WorkflowWidget::*showPage)()) {
        workflowDock->show();
        workflowDock->raise();
        resizeDocks({workflowDock}, {300}, Qt::Vertical);
        (workflow->*showPage)();
    };

    auto *controlSummary = new QWidget;
    controlSummary->setObjectName("piezoSummary");
    auto *controlLayout = new QVBoxLayout(controlSummary);
    auto *controlSource = new QLabel;
    controlSource->setWordWrap(true);
    controlSource->setTextFormat(Qt::PlainText);
    controlLayout->addWidget(controlSource);
    auto *controlSettings = new QWidget;
    auto *controlForm = new QFormLayout(controlSettings);
    controlForm->setContentsMargins(0,0,0,0);
    controlForm->setRowWrapPolicy(QFormLayout::WrapLongRows);
    const auto controlField = [controlForm](const QString &name) {
        auto *value = new QLabel;
        value->setWordWrap(true);
        value->setTextFormat(Qt::PlainText);
        controlForm->addRow(name,value);
        return value;
    };
    auto *controlMethod = controlField(tr("Controller"));
    auto *controlPrediction = controlField(tr("Predictor"));
    auto *controlResponse = controlField(tr("Response"));
    auto *controlFeedback = controlField(tr("Feedback"));
    auto *feStep = controlField(tr("FE step"));
    auto *controlPeriod = controlField(tr("Control period"));
    auto *controlHorizon = controlField(tr("Prediction / moves"));
    auto *controlPorts = controlField(tr("Electrodes"));
    auto *electrodePicker = new QComboBox;
    electrodePicker->setObjectName("piezoElectrodePicker");
    electrodePicker->setAccessibleName(tr("Highlight a beam electrode"));
    controlForm->addRow(tr("Highlight electrode"),electrodePicker);
    controlLayout->addWidget(controlSettings);
    auto *editControl = new QPushButton(tr("Edit experiment…"),controlSummary);
    controlLayout->addWidget(editControl);
    controlLayout->addStretch();
    auto *summaryScroll = new QScrollArea;
    summaryScroll->setObjectName("piezoSummaryScroll");
    summaryScroll->setFrameShape(QFrame::NoFrame);
    summaryScroll->setWidgetResizable(true);
    summaryScroll->setWidget(controlSummary);
    propertyPages->addTab(summaryScroll,tr("Piezo control"));
    connect(editControl, &QPushButton::clicked, this, [=] { openWorkflow(&WorkflowWidget::showPiezoControl); });

    const auto refreshElectrodeHighlight = [=, this] {
        const auto selected = session->getSelectedModelIDs();
        const bool active = selected.size() == 1 && propertyPages->currentWidget() == summaryScroll
                            && !propertiesDock->isHidden() && !electrodePicker->isHidden();
        for (auto *subWindow : centralTabWidget->getMdiArea()->subWindowList())
        {
            auto *modelWindow = qobject_cast<SubWindow *>(subWindow);
            if (!modelWindow) continue;
            const bool match = active && modelWindow->getModelID() == selected.first();
            modelWindow->getGlWidget()->setHighlightedPiezoPort(match ? electrodePicker->currentData().toString() : QString());
        }
    };
    connect(electrodePicker,&QComboBox::currentIndexChanged,this,refreshElectrodeHighlight);
    connect(propertiesDock,&QDockWidget::visibilityChanged,this,refreshElectrodeHighlight);
    const auto refreshControl = [=, this] {
        if (propertyPages->currentWidget() != summaryScroll)
        {
            refreshElectrodeHighlight();
            return;
        }
        const auto selected = session->getSelectedModelIDs();
        const bool hasDocument = selected.size() == 1;
        const auto recipe = hasDocument ? RPiezoExperimentService::recipeFromModel(session->getModel(selected.first()))
                                        : QJsonObject();
        controlSettings->setVisible(!recipe.isEmpty());
        editControl->setEnabled(hasDocument);
        if (recipe.isEmpty())
        {
            const QSignalBlocker block(electrodePicker);
            electrodePicker->clear();
            electrodePicker->setProperty("documentId",QString());
            refreshElectrodeHighlight();
            controlSource->setText(hasDocument ? tr("This model has no saved piezo experiment.")
                                               : tr("Select one model to inspect piezo control."));
            return;
        }

        controlSource->setText(tr("Saved experiment · %1").arg(session->getModel(selected.first()).getName()));
        const auto controller = recipe.value("controller").toObject();
        const auto kind = controller.value("kind").toString();
        const bool mpc = kind == "MPC";
        const bool reducedController = mpc || kind == "LQR";
        const auto modes = recipe.value("design").toObject().value("modeIndices").toArray().size();
        controlMethod->setText(kind == "none" ? tr("Uncontrolled") : kind);
        controlPrediction->setText(reducedController
            ? (modes ? tr("Modal design · %1 retained").arg(modes) : tr("Modal design · automatic modes"))
            : tr("—"));
        controlResponse->setText(tr("Full finite element"));
        const auto stateSource = controller.value("stateSource").toString();
        controlFeedback->setText(kind == "none" ? tr("—")
            : stateSource == "sensor_only" || kind == "external" ? tr("Selected sensor signals")
            : tr("FE state projection"));
        const double dt = recipe.value("dt").toDouble();
        feStep->setText(tr("%1 ms").arg(QLocale().toString(dt * 1000.,'g',6)));
        controlPeriod->setText(kind == "none" ? tr("—")
            : tr("%1 ms").arg(QLocale().toString(dt * 1000. * controller.value("controlEveryFESteps").toInt(1),'g',6)));
        const int prediction = controller.value("horizon").toInt();
        controlHorizon->setText(mpc ? tr("%1 / %2").arg(prediction)
            .arg(controller.value("controlHorizon").toInt(prediction)) : tr("—"));
        QStringList ports;
        for (const auto &entry : recipe.value("ports").toArray())
        {
            const auto port = entry.toObject();
            ports.append(port.value("portId").toString());
        }
        controlPorts->setText(ports.join(", "));
        {
            const QSignalBlocker block(electrodePicker);
            const QString documentId = session->modelCommandStamp(selected.first()).first;
            const QString previous = electrodePicker->property("documentId").toString() == documentId
                ? electrodePicker->currentData().toString() : QString();
            electrodePicker->clear();
            electrodePicker->setProperty("documentId",documentId);
            electrodePicker->addItem(tr("All electrodes"),QString());
            if (recipe.value("family") == "planarBeam")
            {
                QSet<QString> visiblePorts;
                for (const auto &member : recipe.value("members").toArray())
                    for (const auto &layer : member.toObject().value("layers").toArray())
                        visiblePorts.insert(layer.toObject().value("portId").toString());
                for (const auto &port : ports)
                    if (visiblePorts.contains(port)) electrodePicker->addItem(port,port);
            }
            const bool hasBeamElectrodes = electrodePicker->count() > 1;
            controlForm->setRowVisible(electrodePicker,hasBeamElectrodes);
            controlForm->setRowVisible(controlPorts,!hasBeamElectrodes);
            electrodePicker->setCurrentIndex(qMax(0,electrodePicker->findData(previous)));
        }
        refreshElectrodeHighlight();
    };
    connect(propertyPages,&QTabWidget::currentChanged,this,refreshControl);
    connect(session,&Session::modelSelectionChanged,this,refreshControl);
    connect(session,&Session::problemChanged,this,refreshControl);

    const auto addRoute = [routes] {
        auto *page = new QWidget;
        auto *layout = new QHBoxLayout(page);
        layout->setContentsMargins(8,3,8,3);
        layout->setSpacing(4);
        layout->addStretch();
        routes->addWidget(page);
        return layout;
    };
    const auto shortcut = [button,leaveDiagnostics](QHBoxLayout *layout, const QString &name, const auto &slot) {
        auto *item = button(name);
        layout->insertWidget(layout->count() - 1,item);
        QObject::connect(item,&QToolButton::clicked,item,[leaveDiagnostics,slot] {
            leaveDiagnostics();
            slot();
        });
        return item;
    };
    const auto property = [&](QHBoxLayout *layout, const QString &name, const QString &page) {
        return shortcut(layout,name,[=] {
            propertyPages->setProperty("canvasInspectorChoice",page);
            revealPage(page);
        });
    };

    const auto bindDiagnostics = [this](StudyDiagnosticsWidget *page) {
        // currentSubWindow also identifies the document while a central report owns focus.
        const auto selected = session->getSelectedModelIDs();
        const auto *window = qobject_cast<SubWindow *>(centralTabWidget->getMdiArea()->currentSubWindow());
        const uint id = selected.size() == 1 ? selected.first()
                          : selected.isEmpty() && window ? window->getModelID() : RConstants::eod;
        if (id >= session->getNModels()) { page->setDocument(0,{},{}); return; }
        const auto stamp = session->modelCommandStamp(id);
        page->setDocument(id,session->getModel(id).getName(),
            {{"documentId",stamp.first},{"revision",QString::number(stamp.second)},
             {"sessionEpoch",session->getModelCommandHost()->sessionEpoch()}});
    };
    for (auto *page : {residuals,reliability})
    {
#if !RANGE_ENABLE_AGENT
        page->setAssistAvailable(false);
#endif
        page->setQueryHandler([this](const QString &operation,const QJsonObject &parameters) {
            return session->getModelCommandHost()->handleReadOnly({
                {"apiVersion","range.host/v1"},{"requestId",QUuid::createUuid().toString(QUuid::WithoutBraces)},
                {"operation",operation},{"parameters",parameters}});
        });
        page->setValidationHandler([](uint id) { return SolverManager::getInstance().validateRun(id); });
        page->setReportHandler([](uint id) { return SolverManager::getInstance().reportArtifacts(id); });
        auto *refresh = new QTimer(page);
        refresh->setSingleShot(true);
        refresh->setInterval(750);
        const auto schedule = [page,refresh] { if (page->isVisible() && !refresh->isActive()) refresh->start(); };
        connect(refresh,&QTimer::timeout,page,[bindDiagnostics,page] {
            if (page->isVisible()) bindDiagnostics(page);
        });
        connect(session,&Session::modelSelectionChanged,page,schedule);
        connect(session,&Session::modelRemoved,page,schedule);
        connect(session,&Session::documentRevisionChanged,page,schedule);
        connect(&SolverManager::getInstance(),&SolverManager::nativeJobUpdated,page,schedule);
        connect(page,&StudyDiagnosticsWidget::nativeActionRequested,this,
            [=,this](const QString &operation,const QJsonObject &parameters) {
            if (operation == "native.recovery.review")
            {
                openWorkflow(&WorkflowWidget::showDocumentResults);
                workflow->reviewNativeRecovery(parameters.value("jobId").toString());
            }
#if RANGE_ENABLE_AGENT
            else if (operation == "assist.review-diagnostics")
            {
                assistantDock->show();
                assistantDock->raise();
                if (auto *agent = qobject_cast<AgentWidget *>(assistantDock->widget());
                    agent && !agent->prepareDiagnosticReview(parameters.value("question").toString(),
                                                            parameters.value("sourceRuntimeStamp").toObject()))
                    QMessageBox::information(this,tr("Review diagnostics"),
                        tr("Finish the current Assistant task or send or clear its draft, then request the review again."));
            }
#endif
        });
    }
    const auto showDiagnostics = [=,this](StudyDiagnosticsWidget *page) {
        leaveCurves();
        bindDiagnostics(page);
        workflowDock->hide();
        records->hide();
        centralTabWidget->showWorkspaceView(page);
    };
#if RANGE_ENABLE_AGENT
    if (auto *agent = qobject_cast<AgentWidget *>(assistantDock->widget()))
    {
        auto *diagnose = new QAction(tr("Open residual diagnostics"),agent);
        connect(diagnose,&QAction::triggered,this,[=] {
            group->button(StudyWorkspace)->click();
            showDiagnostics(residuals);
        });
        agent->addWorkspaceAction(diagnose);
        auto *localSolve = new QAction(tr("Check and solve locally…"),agent);
        const auto updateLocalSolve = [=] {
            localSolve->setEnabled(solveAction->isEnabled() && !agent->taskRunner()->isActive());
        };
        connect(solveAction,&QAction::changed,localSolve,updateLocalSolve);
        connect(agent->taskRunner(),&AgentTaskRunner::stateChanged,localSolve,updateLocalSolve);
        connect(localSolve,&QAction::triggered,this,[=] {
            if (solveAction->isEnabled() && !agent->taskRunner()->isActive()) solve->click();
        });
        updateLocalSolve();
        agent->addWorkspaceAction(localSolve);
    }
#endif
    auto *model = addRoute();
    shortcut(model,tr("New…"),[this] { actionList->getAction(Action::ACTION_MODEL_NEW)->trigger(); });
    shortcut(model,tr("Open…"),[this] { actionList->getAction(Action::ACTION_MODEL_OPEN)->trigger(); });
    shortcut(model,tr("Documents"),[this, modelPages] {
        modelPages->setCurrentWidget(modelPages->findChild<QScrollArea *>("documentsTabScroll"));
        workspaceModelDock->show();
        workspaceModelDock->raise();
    });
    property(model,tr("Geometry"),"geometryPropertiesScroll");
    property(model,tr("Materials"),"materialTabScroll");
    property(model,tr("Display"),"displayPropertiesScroll");

    auto *mesh = addRoute();
    shortcut(mesh,tr("Generate 2D mesh…"),[this] {
        if (auto *window = qobject_cast<SubWindow *>(centralTabWidget->getMdiArea()->currentSubWindow()))
            window->showPlanarMeshDialog();
        else
            QMessageBox::information(this,tr("Generate 2D mesh"),tr("Open a planar model or choose Model → New… to draw an XY sketch."));
    })->setObjectName("workspaceGeneratePlanarMesh");
    shortcut(mesh,tr("Adaptive refinement"),[this] { openMeshSensitivity(); })
        ->setObjectName("workspaceAdaptiveMesh");
    shortcut(mesh,tr("Generate tetrahedra"),[this] {
        actionList->getAction(Action::ACTION_GEOMETRY_VOLUME_GENERATE_TETRAHEDRA)->trigger();
    });
    shortcut(mesh,tr("Mesh candidates"),[=] { openWorkflow(&WorkflowWidget::showMeshCandidates); });
    property(mesh,tr("Display"),"displayPropertiesScroll");

    auto *physics = addRoute();
    property(physics,tr("Materials"),"materialTabScroll");
    property(physics,tr("Boundary conditions"),"boundaryConditionsTabScroll");
    property(physics,tr("Initial"),"initialConditionsTabScroll");
    property(physics,tr("Environment"),"environmentConditionsTabScroll");
    property(physics,tr("Piezo control"),"piezoSummaryScroll");
    shortcut(physics,tr("Control workbench…"),[this] { openControlWorkbench(); })
        ->setObjectName("workspaceAntennaControl");

    auto *study = addRoute();
    property(study,tr("Analysis setup"),"problemTabScroll");
    shortcut(study,tr("Solver settings"),[this] { actionList->getAction(Action::ACTION_PROBLEM_SOLVER_SETUP)->trigger(); });
    shortcut(study,tr("Residual diagnostics"),[=] { showDiagnostics(residuals); })
        ->setObjectName("workspaceResidualDiagnostics");
    shortcut(study,tr("Jobs"),[=] { openWorkflow(&WorkflowWidget::showDocumentResults); });

    auto *results = addRoute();
    const auto contours = [=] {
        leaveCurves();
        primary->show();
        workflowDock->hide();
        records->hide();
        revealPage("resultsTabScroll");
    };
    auto *resultModes = new QButtonGroup(results->parentWidget());
    auto *contourButton = shortcut(results,tr("Contours"),contours);
    shortcut(results,tr("Reliability"),[=] { showDiagnostics(reliability); })
        ->setObjectName("workspaceResultReliability");
    auto *animationButton = shortcut(results,tr("Animation"),[=] {
        leaveCurves();
        primary->show();
        workflowDock->hide();
        revealPage("animationPropertiesScroll");
        records->show();
    });
    auto *curvesButton = shortcut(results,tr("Curves"),[=, this] {
        leaveCurves();
        workflowDock->hide();
        records->hide();
        propertiesDock->hide();
        workflow->detachCurveComparison();
        curveView->setWorkspacePresentation(true);
        centralTabWidget->showWorkspaceView(curveView);
        primary->hide();
        exportCsv->show();
    });
    auto *controlComparisonButton = shortcut(results,tr("Control comparison"),[=, this] {
        leaveCurves();
        workflowDock->hide();
        records->hide();
        propertiesDock->hide();
        centralTabWidget->showWorkspaceView(controlComparison);
        primary->hide();
        exportControlCsv->show();
    });
    for (auto *mode : {contourButton, animationButton, curvesButton, controlComparisonButton})
    {
        mode->setCheckable(true);
        resultModes->addButton(mode);
    }
    contourButton->setChecked(true);
    animationButton->setObjectName("workspaceAnimation");
    curvesButton->setObjectName("workspaceCurves");
    controlComparisonButton->setObjectName("workspaceControlComparison");
    auto *more = button(tr("More"));
    more->setObjectName("workspaceResultTools");
    auto *resultTools = new QMenu(more);
    resultTools->addAction(tr("Native job results"), this, [=] { openWorkflow(&WorkflowWidget::showDocumentResults); });
    resultTools->addAction(tr("Coursework studies"), this, [=, this] {
        leaveCurves();
        workflowDock->hide();
        propertiesDock->hide();
        records->hide();
        primary->hide();
        centralTabWidget->showWorkspaceView(courseworkStudy);
        resultModes->setExclusive(false);
        if (auto *checked = resultModes->checkedButton()) checked->setChecked(false);
        resultModes->setExclusive(true);
    });
    for (const auto item : {Action::ACTION_REPORT_MONITORING_POINT_GRAPH,
                            Action::ACTION_GEOMETRY_CUT_CREATE, Action::ACTION_GEOMETRY_ISO_CREATE})
        resultTools->addAction(this->actionList->getAction(item));
    more->setPopupMode(QToolButton::InstantPopup);
    more->setMenu(resultTools);
    results->insertWidget(results->count()-1,more);

    const auto activate = [=, this](int index) {
        propertyPages->setProperty("canvasInspectorChoice",QString());
        for (auto *window : centralTabWidget->getMdiArea()->subWindowList())
            if (auto *modelWindow = qobject_cast<SubWindow *>(window))
                modelWindow->setResultsWorkspace(index == ResultsWorkspace);
        leaveCurves();
        routes->setCurrentIndex(index);
        records->hide();
        workflowDock->hide();
        solve->setVisible(index != ResultsWorkspace);
        primary->setVisible(index == ResultsWorkspace);
        const QStringList defaults{"geometryPropertiesScroll", "displayPropertiesScroll",
                                   "boundaryConditionsTabScroll", "problemTabScroll", "resultsTabScroll"};
        revealPage(defaults.at(index));
        if (index == ResultsWorkspace)
            contourButton->setChecked(true);
    };
    connect(modelSubWindows,&SubWindowManager::windowCreated,this,[=, this](uint modelID) {
        for (auto *window : centralTabWidget->getMdiArea()->subWindowList())
        {
            auto *modelWindow = qobject_cast<SubWindow *>(window);
            if (!modelWindow || modelWindow->getModelID() != modelID) continue;
            modelWindow->setResultsWorkspace(group->checkedId() == ResultsWorkspace);
            if (auto *annotations = propertyPages->findChild<QCheckBox *>("boundaryConditionAnnotations"))
            {
                modelWindow->setPlanarAnnotationsVisible(annotations->isChecked());
                connect(annotations,&QCheckBox::toggled,modelWindow,&SubWindow::setPlanarAnnotationsVisible);
            }
            connect(modelWindow,&SubWindow::canvasEntityPicked,this,[=, this](uint pickedModel) {
                const auto ids = session->getSelectedEntityIDs();
                if (ids.isEmpty() || ids.first().getMid() != pickedModel) return;
                const QString choice = propertyPages->property("canvasInspectorChoice").toString();
                if (choice == "materialTabScroll" || choice == "initialConditionsTabScroll" ||
                    choice == "environmentConditionsTabScroll" || choice == "boundaryConditionsTabScroll")
                    revealPage(choice);
                else
                {
                    if (group->checkedId() != PhysicsWorkspace)
                        group->button(PhysicsWorkspace)->click();
                    revealPage(ids.first().getType() == R_ENTITY_GROUP_SURFACE
                               ? "materialTabScroll" : "boundaryConditionsTabScroll");
                }
                if (propertyPages->currentWidget()->objectName() == "boundaryConditionsTabScroll")
                    if (auto *available = propertyPages->findChild<QCheckBox *>("availableBoundaryConditions"))
                        available->setChecked(true);
            });
        }
    });
    connect(group,&QButtonGroup::idClicked,this,activate);
    connect(curveView->plotWidget(), &SeriesPlotWidget::fullExportAvailabilityChanged,
            exportCsv, &QToolButton::setEnabled);
    exportCsv->setEnabled(curveView->canExportRaw());
    group->button(ModelWorkspace)->setChecked(true);
    activate(ModelWorkspace);
    connect(session, &Session::solverResultAvailable, this,
            [this, group](const QString &documentId, quint64, const QString &, bool applied) {
        if (!applied || group->checkedId() != StudyWorkspace) return;
        const auto selected = session->getSelectedModelIDs();
        if (selected.size() == 1 && selected.first() == session->findModelByCommandIdentity(documentId))
            group->button(ResultsWorkspace)->click();
    });
#if RANGE_ENABLE_AGENT
    connect(session->getModelCommandHost(), &ModelCommandHost::eventPublished, group,
            [this, group, assistantDock](const QJsonObject &event) {
        if (event.value("type") != QJsonValue("document.result_field_displayed")) return;
        const auto selected = session->getSelectedModelIDs();
        if (selected.size() != 1) return;
        const auto stamp = session->modelCommandStamp(selected.first());
        if (event.value("documentId") != QJsonValue(stamp.first)
            || event.value("revision") != QJsonValue(QString::number(stamp.second))) return;
        const bool assistantVisible = assistantDock->isVisible() && !assistantDock->visibleRegion().isEmpty();
        group->button(ResultsWorkspace)->click();
        if (assistantVisible) assistantDock->raise();
    }, Qt::QueuedConnection);
#endif

    const auto updateIdentity = [this, title, project] {
        const auto selected = session->getSelectedModelIDs();
        const QString caption = selected.size() == 1 ? session->getModel(selected.first()).getName()
            : selected.isEmpty() ? tr("Range FEA") : tr("%1 selected models").arg(selected.size());
        title->setText(caption);
        title->setToolTip(caption);
        const QString path = session->projectWorkspace();
        const QString location = path.isEmpty() ? tr("Model workspace") : QFileInfo(path).fileName();
        project->setText(location);
        project->setToolTip(path);
    };
    connect(session,&Session::modelSelectionChanged,this,updateIdentity);
    connect(session,&Session::modelRenamed,this,updateIdentity);
    connect(session,&Session::modelAdded,this,updateIdentity);
    connect(session,&Session::modelRemoved,this,updateIdentity);
    updateIdentity();

    int statusPosition = 0;
    const auto statusButton = [&](const QString &label, const auto &slot) {
        auto *item = button(label);
        statusBar()->insertWidget(statusPosition++,item);
        connect(item,&QToolButton::clicked,this,slot);
        return item;
    };
    statusButton(tr("Tasks"),[=] {
        if (workflowDock->isVisible()) workflowDock->hide();
        else openWorkflow(&WorkflowWidget::showDocumentResults);
    });
    statusButton(tr("Diagnostics"),[this] { centralTabWidget->showOutput(CentralTabWidget::PickDetails); });
    statusButton(tr("Log"),[this] { centralTabWidget->showOutput(CentralTabWidget::ApplicationOutput); });
    auto *stopAction = this->actionList->getAction(Action::ACTION_SOLVER_STOP);
    auto *stop = statusButton(tr("Stop solve"),[stopAction] { stopAction->trigger(); });
    auto &solver = SolverManager::getInstance();
    const auto refreshStop = [stop, stopAction, &solver] {
        stop->setVisible(stopAction->isEnabled() && solver.getNRunning() > 0);
    };
    connect(stopAction,&QAction::changed,stop,refreshStop);
    connect(&solver,&SolverManager::jobStarted,stop,refreshStop,Qt::QueuedConnection);
    connect(&solver,&SolverManager::jobFinished,stop,refreshStop,Qt::QueuedConnection);
    connect(&solver,&SolverManager::jobFailed,stop,refreshStop,Qt::QueuedConnection);
    refreshStop();

    const auto refreshTheme = [this] { QTimer::singleShot(0,this,&MainWindow::applyWorkspaceTheme); };
    connect(applicationSettings,&RApplicationSettings::colorSchemeChanged,this,refreshTheme);
    connect(QGuiApplication::styleHints(),&QStyleHints::colorSchemeChanged,this,refreshTheme);
    this->applyWorkspaceTheme();
}

void MainWindow::applyWorkspaceTheme()
{
    const Qt::ColorScheme configured = applicationSettings->getColorScheme();
    const auto effective = configured == Qt::ColorScheme::Unknown
        ? QGuiApplication::styleHints()->colorScheme() : configured;
    const bool dark = effective == Qt::ColorScheme::Dark
        || (effective == Qt::ColorScheme::Unknown && QApplication::palette().window().color().lightness() < 128);

    const QString panel = dark ? "#202A36" : "#FFFFFF";
    const QString surface = dark ? "#26323F" : "#F6F8FA";
    const QString viewport = dark ? "#19232D" : "#F2F6F8";
    const QString border = dark ? "#374655" : "#DCE3E9";
    const QString text = dark ? "#E9F0F7" : "#182738";
    const QString muted = dark ? "#AFBECE" : "#526377";
    const QString accent = dark ? "#A8C9FF" : "#235AAB";
    const QString selection = dark ? "#2B405E" : "#EAF2FE";
    const QString onAccent = dark ? "#132946" : "#FFFFFF";

    auto palette = QApplication::palette();
    palette.setColor(QPalette::Window,surface);
    palette.setColor(QPalette::Base,panel);
    palette.setColor(QPalette::AlternateBase,surface);
    palette.setColor(QPalette::Button,panel);
    palette.setColor(QPalette::WindowText,text);
    palette.setColor(QPalette::Text,text);
    palette.setColor(QPalette::ButtonText,text);
    palette.setColor(QPalette::Highlight,selection);
    palette.setColor(QPalette::HighlightedText,text);
    this->setPalette(palette);
    this->centralTabWidget->getMdiArea()->setBackground(QBrush(QColor(viewport)));
    this->setStyleSheet(QStringLiteral(R"(
        MainWindow { background: %1; color: %5; }
        MainWindow::separator { background: %4; width: 1px; height: 1px; }
        QMenuBar, QStatusBar, QToolBar#workspaceToolBar, #workspaceHeader, #workspaceContext,
        #workspaceModelPages, #workspacePropertiesPages { background: %2; color: %5; }
        QToolBar#workspaceToolBar, #workspaceContext { border: 0; border-bottom: 1px solid %4; }
        QStatusBar { border-top: 1px solid %4; }
        QStatusBar::item { border: 0; }
        QMdiArea#mdiArea { background: %3; }
        #workspaceDocumentTitle { font-size: 17px; font-weight: 600; color: %5; }
        #workspaceProjectTitle { font-size: 11px; color: %6; }
        #workspacePropertiesHeading { padding-left: 12px; color: %5; background: %2;
                                      font-weight: 600; border-bottom: 1px solid %4; }
        #workspaceNavigation { background: %1; border: 1px solid %4; border-radius: 6px; }
        #workspaceHeader QToolButton, #workspaceContext QToolButton, QStatusBar QToolButton {
            border: 1px solid transparent; border-radius: 4px; padding: 4px 8px; min-height: 18px; color: %5;
        }
        #workspaceHeader QToolButton:hover, #workspaceContext QToolButton:hover, QStatusBar QToolButton:hover {
            background: %8;
        }
        #workspaceHeader QToolButton:checked, #workspaceContext QToolButton:checked {
            color: %7; background: %8; border-bottom-color: %7; font-weight: 600;
        }
        #workspaceHeader QToolButton:focus, #workspaceContext QToolButton:focus, QStatusBar QToolButton:focus {
            border-color: %7;
        }
        #workspaceHeader QToolButton#workspacePrimaryAction, #workspaceHeader QToolButton#workspaceSolve,
        #workspaceHeader QToolButton#workspaceExportCsv, #workspaceHeader QToolButton#workspaceExportControlCsv {
            color: %9; background: %7; font-weight: 600; padding-right: 14px; padding-left: 14px;
        }
        #workspaceHeader QToolButton:disabled { color: %6; background: %1; border-color: %4; font-weight: normal; }
        #workspaceHeader QToolButton#workspaceSolve:disabled, #workspaceHeader QToolButton#workspaceExportCsv:disabled,
        #workspaceHeader QToolButton#workspaceExportControlCsv:disabled {
            color: %6; background: %1; border-color: %4;
        }
        QTabWidget::pane { border: 0; }
        QTreeWidget#workspaceModelTree { background: %2; border: 0; }
        QTreeWidget#workspaceModelTree::item { min-height: 27px; }
        QTreeWidget::item:selected { background: %8; color: %5; }
        QTabBar::tab { background: %2; color: %6; border-bottom: 2px solid transparent; padding: 6px 10px; }
        QTabBar::tab:selected { color: %7; border-bottom-color: %7; }
        QLineEdit, QAbstractSpinBox, QComboBox { border: 1px solid %4; border-radius: 4px; padding: 3px; }
        QLineEdit:focus, QAbstractSpinBox:focus, QComboBox:focus { border-color: %7; }
        QToolTip { background: %2; color: %5; border: 1px solid %4; }
    )").arg(surface,panel,viewport,border,text,muted,accent,selection,onAccent));
}

void MainWindow::resizeEvent(QResizeEvent *event)
{
    QMainWindow::resizeEvent(event);
    if (!workspaceModelDock) return;
    const bool compact = event->size().width() < compactWorkspaceWidth;
    if (compact == compactWorkspace) return;
    compactWorkspace = compact;
    workspaceModelDock->setVisible(!compact);
    if (auto *properties = findChild<QDockWidget *>("solverDock"))
        resizeDocks({workspaceModelDock, properties}, {224, compact ? 264 : 294}, Qt::Horizontal);
}

void MainWindow::showTransformGeometryWidget()
{
    R_LOG_TRACE;
    QString dockName = QString::fromUtf8("dockTransform");
    GeometryTransformWidget *transformGeometryWidget = nullptr;

    if (!this->findCustomDockWidget(dockName))
    {
        transformGeometryWidget = new GeometryTransformWidget;

        QObject::connect(transformGeometryWidget,
                         &GeometryTransformWidget::finalize,
                         this,
                         &MainWindow::onGeometryTransformFinalize);
    }
    this->showCustomDockWidget(transformGeometryWidget,dockName,tr("Transform geometry"));
}

void MainWindow::hideTransformGeometryWidget()
{
    R_LOG_TRACE;
    this->hideCustomDockWidget(QString::fromUtf8("dockTransform"));
}

void MainWindow::showDrawWidget()
{
    R_LOG_TRACE;
    QString dockName = QString::fromUtf8("dockDraw");
    DrawInputWidget *drawInputWidget = nullptr;

    if (!this->findCustomDockWidget(dockName))
    {
        drawInputWidget = new DrawInputWidget;
    }
    this->showCustomDockWidget(drawInputWidget,dockName,tr("Draw object"));
}

void MainWindow::hideDrawWidget()
{
    R_LOG_TRACE;
    this->hideCustomDockWidget(QString::fromUtf8("dockDraw"));
}

void MainWindow::progressAutoHideEnable()
{
    R_LOG_TRACE;
    this->mainProgressBar->setAutoHide(true);
}

void MainWindow::progressAutoHideDisable()
{
    R_LOG_TRACE;
    this->mainProgressBar->setAutoHide(false);
}

QDockWidget *MainWindow::findCustomDockWidget(const QString &name)
{
    R_LOG_TRACE;
    return this->findChild<QDockWidget*>(name);
}

void MainWindow::showCustomDockWidget(QWidget *widget, const QString &name, const QString &title)
{
    R_LOG_TRACE;
    QDockWidget *dockWidget = this->findCustomDockWidget(name);

    if (!dockWidget)
    {
        QWidget *layoutWidget;
        QGridLayout *gridLayout;

        layoutWidget = new QWidget();

        gridLayout = new QGridLayout(layoutWidget);

        gridLayout->addWidget(widget);

        dockWidget = new QDockWidget(this);
        dockWidget->setObjectName(name);
        dockWidget->setWindowTitle(title);
        dockWidget->setWidget(layoutWidget);

        this->addDockWidget(Qt::RightDockWidgetArea, dockWidget);

        QDockWidget *firstDockWidget = this->findFirstDockWidget(Qt::RightDockWidgetArea);
        if (firstDockWidget)
        {
            this->tabifyDockWidget(firstDockWidget,dockWidget);
        }
    }

    dockWidget->show();
    dockWidget->raise();
}

void MainWindow::hideCustomDockWidget(const QString &name)
{
    R_LOG_TRACE;
    QDockWidget *dockWidget = this->findCustomDockWidget(name);
    if (dockWidget)
    {
        delete dockWidget;
    }
}

void MainWindow::createMenus()
{
    R_LOG_TRACE_IN;
    QMenuBar *menuBar = new QMenuBar(this);
    menuBar->setNativeMenuBar(!this->applicationSettings->getDontUseNativeMenuBar());
    this->setMenuBar(menuBar);

    QMenu *menuFile = new QMenu(menuBar);
    menuFile->setTitle(tr("File"));
    QMenu *menuProject = menuFile->addMenu(tr("Project"));
    auto *openProject = menuProject->addAction(tr("Open or create project workspace…"));
    openProject->setObjectName(QStringLiteral("openProjectWorkspace"));
    const auto showProjectModels = [this](bool onlyIfPopulated) {
        ProjectDocumentsDialog dialog(*session, this);
        if ((onlyIfPopulated && !dialog.hasDocuments()) || dialog.exec() != QDialog::Accepted) return;

        if (auto *model = findChild<QToolButton *>("workspaceModel")) model->click();
        auto *area = this->centralTabWidget->getMdiArea();
        this->centralTabWidget->closeOutput();
        const auto selected = session->getSelectedModelIDs();
        if (selected.size() != 1) return;
        if (!this->modelSubWindows->windowExists(selected.first()))
            this->modelSubWindows->windowCreate(selected.first());
        for (auto *window : area->subWindowList())
        {
            auto *modelWindow = qobject_cast<SubWindow *>(window);
            if (!modelWindow || modelWindow->getModelID() != selected.first()) continue;
            if (window->isMinimized()) window->showNormal();
            area->setActiveSubWindow(window);
            break;
        }
    };
    connect(openProject, &QAction::triggered, this, [this, showProjectModels] {
        if (session->getNModels() > 0)
        {
            QMessageBox::information(this, tr("Switch project workspace"),
                tr("Save any changes you want to keep and close all open models before opening or creating another project workspace."));
            return;
        }
        const QString directory = QFileDialog::getExistingDirectory(this, tr("Open or create project workspace"), session->projectWorkspace());
        if (directory.isEmpty()) return;
        QString error;
        if (!session->openProject(directory, &error))
        {
            QMessageBox::warning(this, tr("Project"), error);
            return;
        }
        statusBar()->showMessage(tr("Project workspace opened."), 5000);
        showProjectModels(true);
    });
    auto *projectModels = menuProject->addAction(tr("Project models…"));
    projectModels->setObjectName(QStringLiteral("browseProjectModels"));
    connect(projectModels, &QAction::triggered, this, [showProjectModels] { showProjectModels(false); });
    auto *freezeDocument = menuProject->addAction(tr("Freeze selected document snapshot"));
    freezeDocument->setObjectName(QStringLiteral("freezeDocumentSnapshot"));
    connect(freezeDocument, &QAction::triggered, this, [this] {
        const QList<uint> selected = session->getSelectedModelIDs();
        if (selected.size() != 1)
        { QMessageBox::information(this, tr("Project"), tr("Select one document to create its immutable snapshot.")); return; }
        QString error;
        const QJsonObject snapshot = session->createDocumentSnapshot(selected.first(), &error);
        if (snapshot.isEmpty()) QMessageBox::warning(this, tr("Project snapshot"), error);
        else statusBar()->showMessage(tr("Document snapshot saved in the project workspace."), 5000);
    });
    QMenu *menuFileSession = new QMenu(menuFile);
    menuFileSession->setTitle(tr("Session"));
    menuFileSession->setIcon(QIcon(":/icons/file/pixmaps/range-session->svg"));
    menuFileSession->addAction(this->actionList->getAction(Action::ACTION_SESSION_NEW));
    menuFileSession->addAction(this->actionList->getAction(Action::ACTION_SESSION_OPEN));
    menuFileSession->addAction(this->actionList->getAction(Action::ACTION_SESSION_SAVE));
    menuFileSession->addAction(this->actionList->getAction(Action::ACTION_SESSION_SAVE_AS));
    menuFileSession->addAction(this->actionList->getAction(Action::ACTION_SESSION_CLOSE));
    menuFile->addAction(menuFileSession->menuAction());
    menuFile->addAction(this->actionList->getAction(Action::ACTION_MODEL_NEW));
    menuFile->addAction(this->actionList->getAction(Action::ACTION_MODEL_OPEN));
    menuFile->addAction(this->actionList->getAction(Action::ACTION_MODEL_SAVE));
    menuFile->addAction(this->actionList->getAction(Action::ACTION_MODEL_SAVE_AS));
    QMenu *menuFileExport = new QMenu(menuFile);
    menuFileExport->setTitle(tr("Export"));
    menuFileExport->setIcon(QIcon(":/icons/file/pixmaps/range-model_save_as.svg"));
    menuFileExport->addAction(this->actionList->getAction(Action::ACTION_MODEL_EXPORT_MSH));
    menuFileExport->addAction(this->actionList->getAction(Action::ACTION_MODEL_EXPORT_RAW));
    menuFileExport->addAction(this->actionList->getAction(Action::ACTION_MODEL_EXPORT_STL_ASCII));
    menuFileExport->addAction(this->actionList->getAction(Action::ACTION_MODEL_EXPORT_STL_BINARY));
    menuFile->addAction(menuFileExport->menuAction());
    menuFile->addAction(this->actionList->getAction(Action::ACTION_MODEL_RENAME));
    menuFile->addAction(this->actionList->getAction(Action::ACTION_MODEL_CLOSE));
    menuFile->addSeparator();
    menuFile->addAction(this->actionList->getAction(Action::ACTION_MODEL_RELOAD_RESULTS));
    menuFile->addAction(this->actionList->getAction(Action::ACTION_MODEL_DROP_RESULTS));
    menuFile->addSeparator();
    menuFile->addAction(this->actionList->getAction(Action::ACTION_APPLICATION_SETTINGS));
    menuFile->addSeparator();
    menuFile->addAction(this->actionList->getAction(Action::ACTION_APPLICATION_QUIT));
    menuBar->addAction(menuFile->menuAction());

    QMenu *menuGeometry = new QMenu(menuBar);
    menuGeometry->setTitle(tr("Geometry"));
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_UNDO));
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_REDO));
    menuGeometry->addSeparator();
    QMenu *menuGeometryDraw = new QMenu(menuGeometry);
    menuGeometryDraw->setTitle(tr("Draw"));
    menuGeometryDraw->setIcon(QIcon(":/icons/geometry/pixmaps/range-draw_geometry.svg"));
    menuGeometryDraw->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_POINT));
    menuGeometryDraw->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_LINE));
    menuGeometryDraw->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_TRIANGLE));
    menuGeometryDraw->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_QUADRILATERAL));
    menuGeometryDraw->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_CIRCLE));
    menuGeometryDraw->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_ELLIPSE));
    menuGeometryDraw->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_TETRAHEDRON));
    menuGeometryDraw->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_HEXAHEDRON));
    menuGeometryDraw->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_CYLINDER));
    menuGeometryDraw->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_SPHERE));
    menuGeometryDraw->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_RAW));
    menuGeometry->addAction(menuGeometryDraw->menuAction());
    menuGeometry->addSeparator();
//    QMenu *menuGeometryPoint = new QMenu(menuGeometry);
//    menuGeometryPoint->setTitle(tr("Point"));
//    menuGeometryPoint->setIcon(QIcon(":/icons/geometry/pixmaps/range-entity_point.svg"));
//    menuGeometry->addAction(menuGeometryPoint->menuAction());
    QMenu *menuGeometryLine = new QMenu(menuGeometry);
    menuGeometryLine->setTitle(tr("Line"));
    menuGeometryLine->setIcon(QIcon(":/icons/geometry/pixmaps/range-entity_line.svg"));
    menuGeometryLine->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_LINE_GENERATE_FROM_EDGES));
    menuGeometry->addAction(menuGeometryLine->menuAction());
    QMenu *menuGeometrySurface = new QMenu(menuGeometry);
    menuGeometrySurface->setTitle(tr("Surface"));
    menuGeometrySurface->setIcon(QIcon(":/icons/geometry/pixmaps/range-entity_surface.svg"));
    menuGeometrySurface->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SURFACE_MARK));
    menuGeometrySurface->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SURFACE_SWAP_ELEMENT_NORMAL));
    menuGeometrySurface->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SURFACE_SWAP_NORMALS));
    menuGeometrySurface->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SURFACE_SYNC_NORMALS));
    menuGeometrySurface->addSeparator();
    menuGeometrySurface->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SURFACE_CLOSE_HOLE));
    menuGeometrySurface->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SURFACE_COARSEN));
    menuGeometrySurface->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_FIND_INTERSECTED_ELEMENTS));
    menuGeometrySurface->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_BREAK_INTERSECTED_ELEMENTS));
    QMenu *menuGeometryBoolOperations = new QMenu(menuGeometrySurface);
    menuGeometryBoolOperations->setTitle(tr("Boolean operations"));
    menuGeometryBoolOperations->setIcon(QIcon(":/icons/geometry/pixmaps/range-entity_surface_bool_operation.svg"));
    menuGeometryBoolOperations->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_BOOL_UNION));
    menuGeometryBoolOperations->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_BOOL_DIFFERENCE));
    menuGeometryBoolOperations->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_BOOL_INTERSECTION));
    menuGeometrySurface->addAction(menuGeometryBoolOperations->menuAction());
    menuGeometry->addAction(menuGeometrySurface->menuAction());
    QMenu *menuGeometryVolume = new QMenu(menuGeometry);
    menuGeometryVolume->setTitle(tr("Volume"));
    menuGeometryVolume->setIcon(QIcon(":/icons/geometry/pixmaps/range-entity_volume.svg"));
    menuGeometryVolume->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_VOLUME_GENERATE_TETRAHEDRA));
    menuGeometry->addAction(menuGeometryVolume->menuAction());
    menuGeometry->addSeparator();
    QMenu *menuGeometryCut = new QMenu(menuGeometry);
    menuGeometryCut->setTitle(tr("Cut"));
    menuGeometryCut->setIcon(QIcon(":/icons/geometry/pixmaps/range-entity_cut.svg"));
    menuGeometryCut->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_CUT_CREATE));
    menuGeometryCut->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_CUT_EDIT));
    menuGeometry->addAction(menuGeometryCut->menuAction());
    QMenu *menuGeometryIso = new QMenu(menuGeometry);
    menuGeometryIso->setTitle(tr("Iso"));
    menuGeometryIso->setIcon(QIcon(":/icons/geometry/pixmaps/range-entity_iso.svg"));
    menuGeometryIso->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_ISO_CREATE));
    menuGeometryIso->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_ISO_EDIT));
    menuGeometry->addAction(menuGeometryIso->menuAction());
    QMenu *menuGeometryStreamLine = new QMenu(menuGeometry);
    menuGeometryStreamLine->setTitle(tr("Stream line"));
    menuGeometryStreamLine->setIcon(QIcon(":/icons/geometry/pixmaps/range-entity_stream_line.svg"));
    menuGeometryStreamLine->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_STREAM_LINE_CREATE));
    menuGeometryStreamLine->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_STREAM_LINE_EDIT));
    menuGeometry->addAction(menuGeometryStreamLine->menuAction());
    QMenu *menuGeometryScalarField = new QMenu(menuGeometry);
    menuGeometryScalarField->setTitle(tr("Scalar field"));
    menuGeometryScalarField->setIcon(QIcon(":/icons/geometry/pixmaps/range-entity_scalar_field.svg"));
    menuGeometryScalarField->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SCALAR_FIELD_CREATE));
    menuGeometryScalarField->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SCALAR_FIELD_EDIT));
    menuGeometry->addAction(menuGeometryScalarField->menuAction());
    QMenu *menuGeometryVectorField = new QMenu(menuGeometry);
    menuGeometryVectorField->setTitle(tr("Vector field"));
    menuGeometryVectorField->setIcon(QIcon(":/icons/geometry/pixmaps/range-entity_vector_field.svg"));
    menuGeometryVectorField->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_VECTOR_FIELD_CREATE));
    menuGeometryVectorField->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_VECTOR_FIELD_EDIT));
    menuGeometry->addAction(menuGeometryVectorField->menuAction());
    menuGeometry->addSeparator();
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_ENTITY_MERGE));
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_ENTITY_REMOVE));
    menuGeometry->addSeparator();
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_FIND_SLIVER_ELEMENTS));
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_FIX_SLIVER_ELEMENTS));
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_MERGE_NEAR_NODES));
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_MOVE_NODE));
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_REMOVE_NODE));
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_REMOVE_NODE_AND_CLOSE_HOLE));
    menuGeometry->addSeparator();
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_CREATE_ELEMENT));
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_REMOVE_ELEMENT));
    menuGeometry->addSeparator();
    menuGeometry->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_TRANSFORM));
    menuGeometry->addSeparator();
    QMenu *menuGeometryDevelopement = new QMenu(menuGeometry);
    menuGeometryDevelopement->setTitle(tr("Special tools"));
    menuGeometryDevelopement->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DEV_EXPORT_SLIVER_ELEMENTS));
    menuGeometryDevelopement->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DEV_EXPORT_INTERSECTED_ELEMENTS));
    menuGeometryDevelopement->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DEV_PURGE_UNUSED_NODES));
    menuGeometryDevelopement->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DEV_PURGE_UNUSED_ELEMENTS));
    menuGeometryDevelopement->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DEV_REMOVE_DUPLICATE_NODES));
    menuGeometryDevelopement->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DEV_REMOVE_DUPLICATE_ELEMENTS));
    menuGeometryDevelopement->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DEV_POINT_INSIDE_SURFACE));
    menuGeometryDevelopement->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DEV_TETRAHEDRALIZE_SURFACE));
    menuGeometryDevelopement->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DEV_CONSOLIDATE));
    menuGeometry->addAction(menuGeometryDevelopement->menuAction());
    menuBar->addAction(menuGeometry->menuAction());

    QMenu *menuProblem = new QMenu(menuBar);
    menuProblem->setTitle(tr("Problem"));
    menuProblem->addAction(this->actionList->getAction(Action::ACTION_PROBLEM_TASK_FLOW));
    menuProblem->addAction(this->actionList->getAction(Action::ACTION_PROBLEM_SOLVER_SETUP));
    menuProblem->addAction(this->actionList->getAction(Action::ACTION_PROBLEM_DEFINE_MONITORING_POINTS));
    auto *antennaControl = menuProblem->addAction(tr("Control workbench…"));
    antennaControl->setObjectName(QStringLiteral("openAntennaControl"));
    connect(antennaControl, &QAction::triggered, this, &MainWindow::openControlWorkbench);
    menuProblem->addSeparator();
    menuProblem->addAction(this->actionList->getAction(Action::ACTION_PROBLEM_RESET));
    menuBar->addAction(menuProblem->menuAction());

    QMenu *menuSolver = new QMenu(menuBar);
    menuSolver->setTitle(tr("Solution"));
    menuSolver->addAction(this->actionList->getAction(Action::ACTION_SOLVER_START));
    menuSolver->addAction(this->actionList->getAction(Action::ACTION_SOLVER_STOP));
    menuSolver->addAction(this->actionList->getAction(Action::ACTION_SOLVER_KILL));
    menuSolver->addSeparator();
    menuBar->addAction(menuSolver->menuAction());

    QMenu *menuReport = new QMenu(menuBar);
    menuReport->setTitle(tr("Report"));
    menuReport->addAction(this->actionList->getAction(Action::ACTION_REPORT_MODEL_STATISTICS));
    menuReport->addAction(this->actionList->getAction(Action::ACTION_REPORT_SOLVER_LOG));
    menuReport->addAction(this->actionList->getAction(Action::ACTION_REPORT_CONVERGENCE_GRAPH));
    menuReport->addAction(this->actionList->getAction(Action::ACTION_REPORT_MONITORING_POINT_GRAPH));
    menuReport->addAction(this->actionList->getAction(Action::ACTION_REPORT_CREATE_REPORT));
    menuBar->addAction(menuReport->menuAction());

    QMenu *menuCloud = new QMenu(menuBar);
    menuCloud->setTitle(tr("Cloud"));
    menuCloud->addAction(this->actionList->getAction(Action::ACTION_CLOUD_SESSION_MANAGER));
    menuCloud->addAction(this->actionList->getAction(Action::ACTION_CLOUD_FILE_MANAGER));
    menuBar->addAction(menuCloud->menuAction());

    QMenu *menuHelp = new QMenu(menuBar);
    menuHelp->setTitle(tr("Help"));
    menuHelp->addAction(this->actionList->getAction(Action::ACTION_APPLICATION_HELP));
    menuHelp->addAction(this->actionList->getAction(Action::ACTION_APPLICATION_UPDATE));
    menuHelp->addAction(this->actionList->getAction(Action::ACTION_APPLICATION_ABOUT));
    menuHelp->addAction(this->actionList->getAction(Action::ACTION_APPLICATION_ABOUT_QT));
    menuHelp->addAction(this->actionList->getAction(Action::ACTION_APPLICATION_LICENSE));
    menuHelp->addAction(this->actionList->getAction(Action::ACTION_APPLICATION_RELEASE_NOTES));
    menuBar->addAction(menuHelp->menuAction());
    R_LOG_TRACE_OUT;
}

void MainWindow::createToolBars()
{
    R_LOG_TRACE_IN;

    QToolBar *mainToolBar = new QToolBar(this);
    mainToolBar->setObjectName(QString::fromUtf8("mainToolBar"));
    mainToolBar->setWindowTitle(tr("Main toolbar"));
    this->addToolBar(Qt::TopToolBarArea, mainToolBar);

    mainToolBar->addAction(this->actionList->getAction(Action::ACTION_MODEL_NEW));
    mainToolBar->addAction(this->actionList->getAction(Action::ACTION_MODEL_OPEN));
    mainToolBar->addAction(this->actionList->getAction(Action::ACTION_MODEL_SAVE));
    mainToolBar->addSeparator();
    mainToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_UNDO));
    mainToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_REDO));
    mainToolBar->addAction(this->actionList->getAction(Action::ACTION_SOLVER_START));
    mainToolBar->addSeparator();

    QWidget* spacer = new QWidget();
    spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    mainToolBar->addWidget(spacer);

    mainToolBar->addSeparator();
    mainToolBar->addAction(this->actionList->getAction(Action::ACTION_APPLICATION_SETTINGS));
    mainToolBar->addSeparator();
    mainToolBar->addAction(this->actionList->getAction(Action::ACTION_APPLICATION_HELP));

    auto *workspaceToolbar = new QToolBar(tr("Workspaces"), this);
    workspaceToolbar->setObjectName("workspaceToolBar");
    workspaceToolbar->setMovable(false);
    workspaceToolbar->setFloatable(false);
    workspaceToolbar->setAllowedAreas(Qt::TopToolBarArea);
    this->addToolBar(Qt::TopToolBarArea, workspaceToolbar);

    this->addToolBarBreak();

    QToolBar *drawToolBar = new QToolBar(this);
    drawToolBar->setObjectName(QString::fromUtf8("drawToolBar"));
    drawToolBar->setWindowTitle(tr("Draw toolbar"));
    this->addToolBar(Qt::TopToolBarArea, drawToolBar);

    drawToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_POINT));
    drawToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_LINE));
    drawToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_TRIANGLE));
    drawToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_QUADRILATERAL));
    drawToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_CIRCLE));
    drawToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_ELLIPSE));
    drawToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_TETRAHEDRON));
    drawToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_HEXAHEDRON));
    drawToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_CYLINDER));
    drawToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_SPHERE));
    drawToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_DRAW_RAW));

    QToolBar *surfaceToolBar = new QToolBar(this);
    surfaceToolBar->setObjectName(QString::fromUtf8("surfaceToolBar"));
    surfaceToolBar->setWindowTitle(tr("Surface toolbar"));
    this->addToolBar(Qt::TopToolBarArea, surfaceToolBar);

    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SURFACE_MARK));
    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SURFACE_SWAP_ELEMENT_NORMAL));
    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SURFACE_SWAP_NORMALS));
    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SURFACE_SYNC_NORMALS));
    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SURFACE_CLOSE_HOLE));
    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_SURFACE_COARSEN));
    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_FIND_INTERSECTED_ELEMENTS));
    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_BREAK_INTERSECTED_ELEMENTS));
    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_FIND_SLIVER_ELEMENTS));
    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_FIX_SLIVER_ELEMENTS));
    surfaceToolBar->addSeparator();
    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_BOOL_DIFFERENCE));
    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_BOOL_INTERSECTION));
    surfaceToolBar->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_BOOL_UNION));

    R_LOG_TRACE_OUT;
}

void MainWindow::createStatusBar()
{
    R_LOG_TRACE_IN;
    QStatusBar *statusbar;

    statusbar = new QStatusBar(this);
    statusbar->setObjectName(QString::fromUtf8("statusbar"));
    this->setStatusBar(statusbar);

    QWidget *progressBarWidget = new QWidget;
    statusbar->addWidget(progressBarWidget,1);

    QVBoxLayout *progressBarLayout = new QVBoxLayout;
    progressBarLayout->setSpacing(0);
    progressBarLayout->setContentsMargins(0,0,0,0);
    progressBarWidget->setLayout(progressBarLayout);

    this->mainProgressBar = new RProgressBar(this);
    this->mainProgressBar->hide();
    progressBarLayout->addWidget(this->mainProgressBar);
    R_LOG_TRACE_OUT;
}

void MainWindow::createCentralWidget()
{
    R_LOG_TRACE;
    this->centralTabWidget = new CentralTabWidget(this);
    this->setCentralWidget(this->centralTabWidget);
    this->modelSubWindows = new SubWindowManager(this->centralTabWidget->getMdiArea(), this);
}

QWidget *MainWindow::createModelTab()
{
    R_LOG_TRACE;

    this->modelManagerTree = new ModelTree(this->actionList);
    this->modelManagerTree->setObjectName("workspaceModelTree");
    this->modelManagerTree->setHeaderHidden(true);
    this->modelManagerTree->setIndentation(14);
    connect(this->modelManagerTree, &QTreeWidget::itemSelectionChanged, this, [this] {
        // Mirroring Session selection into the tree must not steal the canvas from another document.
        if (!this->modelManagerTree->hasFocus()) return;
        const auto selected = this->modelManagerTree->getSelectedModelIDs();
        if (selected.size() != 1) return;
        auto *area = this->centralTabWidget->getMdiArea();
        for (auto *window : area->subWindowList())
        {
            auto *modelWindow = qobject_cast<SubWindow *>(window);
            if (!modelWindow || modelWindow->getModelID() != selected.first()
                || window == area->activeSubWindow()) continue;
            const bool keepTreeFocus = this->modelManagerTree->hasFocus();
            area->setActiveSubWindow(window);
            if (keepTreeFocus) this->modelManagerTree->setFocus(Qt::OtherFocusReason);
            break;
        }
    });

    return this->modelManagerTree;
}

QWidget *MainWindow::createDocumentTab()
{
    R_LOG_TRACE;

    DocumentTree *treeDocuments = new DocumentTree;

    return treeDocuments;
}

QWidget *MainWindow::createRecordsTab()
{
    R_LOG_TRACE;

    ModelRecordsSelector *treeRecords = new ModelRecordsSelector;

    return treeRecords;
}

QWidget *MainWindow::createProblemTab()
{
    R_LOG_TRACE;

    ProblemTree *treeProblem = new ProblemTree;

    return treeProblem;
}

QWidget *MainWindow::createBcTab()
{
    R_LOG_TRACE;
    QSplitter *splitter = new QSplitter;
    splitter->setOrientation(Qt::Vertical);
    splitter->setChildrenCollapsible(false);

    BCManagerTree *treeBcList = new BCManagerTree(splitter);
    treeBcList->setMaximumHeight(155);

    auto *editor = new QWidget(splitter);
    auto *editorLayout = new QVBoxLayout(editor);
    editorLayout->setContentsMargins(0,0,0,0);
    auto *scope = new QLabel(tr("Select a condition to inspect its scope."), editor);
    scope->setTextFormat(Qt::PlainText);
    scope->setWordWrap(true);
    editorLayout->addWidget(scope);
    auto *treeBc = new BCTree(editor);
    editorLayout->addWidget(treeBc);
    connect(treeBc,&BCTree::scopeChanged,scope,[scope](const QString &value) {
        scope->setText(value.isEmpty() ? tr("Select a condition to inspect its scope.")
                                       : tr("Applied to %1").arg(value));
    });

    QObject::connect(treeBcList,
                     &BCManagerTree::bcSelected,
                     treeBc,
                     &BCTree::onBcSelected);

    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(9,9,9,9);
    auto *available = new QCheckBox(tr("Show available conditions"), page);
    available->setObjectName("availableBoundaryConditions");
    available->setToolTip(tr("Select a region in the canvas or model tree to see compatible conditions."));
    connect(available, &QCheckBox::toggled, treeBcList, [treeBcList](bool all) {
        treeBcList->setAppliedOnly(!all);
    });
    treeBcList->setAppliedOnly(true);
    layout->addWidget(available);
    auto *annotations = new QCheckBox(tr("Viewport annotations"), page);
    annotations->setObjectName("boundaryConditionAnnotations");
    annotations->setChecked(true);
    annotations->setToolTip(tr("Show material and condition symbols on the 2D canvas, or the selected boundary condition in the 3D view. Arrow lengths are symbolic."));
    connect(annotations,&QCheckBox::toggled,treeBc,&BCTree::setAnnotationsEnabled);
    layout->addWidget(annotations);
    layout->addWidget(splitter,1);
    return page;
}

QWidget *MainWindow::createIcTab()
{
    R_LOG_TRACE;
    QSplitter *splitter = new QSplitter;
    splitter->setOrientation(Qt::Vertical);
    splitter->setChildrenCollapsible(false);

    ICManagerTree *treeIcList = new ICManagerTree(splitter);

    ICTree *treeIc = new ICTree(splitter);

    QObject::connect(treeIcList,
                     &ICManagerTree::icSelected,
                     treeIc,
                     &ICTree::onIcSelected);

    return splitter;
}

QWidget *MainWindow::createEcTab()
{
    R_LOG_TRACE;
    QSplitter *splitter = new QSplitter;
    splitter->setOrientation(Qt::Vertical);
    splitter->setChildrenCollapsible(false);

    ECManagerTree *treeEcList = new ECManagerTree(splitter);

    ECTree *treeEc = new ECTree(splitter);

    QObject::connect(treeEcList,
                     &ECManagerTree::ecSelected,
                     treeEc,
                     &ECTree::onEcSelected);

    return splitter;
}

QWidget *MainWindow::createMaterialTab()
{
    R_LOG_TRACE;
    QSplitter *splitter = new QSplitter;
    splitter->setOrientation(Qt::Vertical);
    splitter->setChildrenCollapsible(false);

    MaterialManagerTree *treeMaterialList = new MaterialManagerTree(splitter);

    MaterialTree *treeMaterial = new MaterialTree(splitter);

    QObject::connect(treeMaterialList,&MaterialManagerTree::materialSelected,treeMaterial,&MaterialTree::onMaterialSelected);
    QObject::connect(treeMaterial,&MaterialTree::materialChanged,treeMaterialList,&MaterialManagerTree::onMaterialChanged);

    return splitter;
}

QWidget *MainWindow::createResultsTab()
{
    R_LOG_TRACE;
    QWidget *layoutResults = new QWidget();
    QGridLayout *gridLayout = new QGridLayout(layoutResults);

    ResultsVariableSelector *resultsComboBox = new ResultsVariableSelector;

    gridLayout->addWidget(resultsComboBox,0,0,1,1);

    ResultsVariableTree *treeResultsVariable = new ResultsVariableTree;
    gridLayout->addWidget(treeResultsVariable,1,0,1,1);

    QObject::connect(resultsComboBox,
                     &ResultsVariableSelector::resultsVariableSelected,
                     treeResultsVariable,
                     &ResultsVariableTree::onResultsVariableSelected);

    return layoutResults;
}

void MainWindow::openControlWorkbench()
{
    if (ModelCommandHost::isMutationBlocked() || !session->trylock())
    {
        QMessageBox::information(this, tr("Control workbench"), tr("Wait for the current model operation to finish."));
        return;
    }
    auto unlock = qScopeGuard([this] { session->unlock(); });
    const auto selected = session->getSelectedModelIDs();
    const auto *active = qobject_cast<SubWindow *>(centralTabWidget->getMdiArea()->currentSubWindow());
    const uint id = selected.size() == 1 ? selected.first()
                    : active ? active->getModelID() : session->getNModels() == 1 ? 0 : RConstants::eod;
    const bool hasModel = id < session->getNModels();
    if (!hasModel && session->getNModels() > 0)
    {
        session->unlock(); unlock.dismiss();
        QMessageBox::information(this, tr("Control workbench"), tr("Select one Range model for the control study."));
        return;
    }
    const auto stamp = hasModel ? session->modelCommandStamp(id) : QPair<QString, quint64>();
    AntennaControlDialog *dialog = nullptr;
    for (auto *candidate : findChildren<AntennaControlDialog *>(QString(), Qt::FindDirectChildrenOnly))
    {
        const bool matches = hasModel
            ? candidate->property("controlSourceDocument").toString() == stamp.first
              && candidate->property("controlSourceRevision").toULongLong() == stamp.second
            : candidate->property("controlSourceDocument").toString().isEmpty();
        if (matches) { dialog = candidate; break; }
    }
    std::unique_ptr<RModel> snapshot;
    if (!dialog && hasModel) snapshot = std::make_unique<RModel>(session->getModel(id));
    session->unlock(); unlock.dismiss();
    if (!dialog)
    {
        dialog = new AntennaControlDialog(this, AntennaControlDialog::Start::Empty);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        if (snapshot && dialog->useDocument(*snapshot, stamp.first, stamp.second))
        {
            connect(session, &Session::documentRevisionChanged, dialog,
                    [dialog, stamp](const QString &identity, quint64 revision) {
                if (identity == stamp.first && revision != stamp.second) dialog->sourceChanged(identity);
            });
            connect(session, &Session::modelRemoved, dialog, [this, dialog, stamp] {
                if (session->findModelByCommandIdentity(stamp.first) == RConstants::eod)
                    dialog->sourceChanged(stamp.first);
            });
        }
    }
    dialog->show();
    dialog->raise();
    dialog->activateWindow();
}

void MainWindow::openMeshSensitivity()
{
    if (ModelCommandHost::isMutationBlocked() || !session->trylock())
    {
        QMessageBox::information(this, tr("Mesh sensitivity"), tr("Wait for the current model operation to finish."));
        return;
    }
    auto unlock = qScopeGuard([this] { session->unlock(); });
    const auto *active = qobject_cast<SubWindow *>(centralTabWidget->getMdiArea()->activeSubWindow());
    const auto selected = active ? QList<uint>{active->getModelID()} : session->getSelectedModelIDs();
    if (selected.size() != 1 || selected.first() == RConstants::eod)
    {
        session->unlock();
        unlock.dismiss();
        QMessageBox::information(this, tr("Mesh sensitivity"), tr("Open a model and select its window to start a mesh study."));
        return;
    }
    const auto stamp = session->modelCommandStamp(selected.first());
    if (stamp.first.isEmpty()) return;
    if (meshSensitivity && !meshSensitivity->belongsTo(stamp) && meshSensitivity->isRunning())
    {
        session->unlock();
        unlock.dismiss();
        QMessageBox::information(this,tr("Adaptive mesh refinement"),
            tr("Another mesh study is running. Finish or cancel it before starting one for this model."));
        meshSensitivity->show();
        meshSensitivity->raise();
        return;
    }
    if (meshSensitivity && !meshSensitivity->belongsTo(stamp) && !meshSensitivity->isRunning())
    {
        meshSensitivity->hide();
        meshSensitivity->deleteLater();
        meshSensitivity.clear();
    }
    if (meshSensitivity)
    {
        session->unlock();
        unlock.dismiss();
    }
    else
    {
        const auto &model = session->getModel(selected.first());
        const auto binding = model.getLoadedSourceBinding();
        const RModel source(model);
        const QString project = session->projectWorkspace();
        session->unlock();
        unlock.dismiss();
        const bool knownResult = attachedResultRevisions.contains(stamp.first) &&
                                 attachedResultRevisions.value(stamp.first) == stamp.second;
        const bool verified = knownResult || (binding && MeshSensitivityDialog::hasNativeCompletion(
            binding->resolvedSourcePath, binding->savedArtifactHash) && MeshSensitivityDialog::matchesSolvedSnapshot(
            source, binding->resolvedSourcePath, binding->savedArtifactHash));
        const QString location = project.isEmpty()
            ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) : project;
        const QString artifactRoot = location.isEmpty() ? QString() : QDir(location).filePath(QStringLiteral(".range-runs"));
        auto current = [this, stamp] {
            if (ModelCommandHost::isMutationBlocked() || !session->trylock()) return false;
            const auto guard = qScopeGuard([this] { session->unlock(); });
            const uint id = session->findModelByCommandIdentity(stamp.first);
            return id != RConstants::eod && session->modelCommandStamp(id) == stamp &&
                   !session->hasDocumentDraft(id);
        };
#if RANGE_ENABLE_AGENT
        auto *dock = findChild<QDockWidget *>(QStringLiteral("agentDock"));
        QPointer<AgentWidget> assistant = dock ? qobject_cast<AgentWidget *>(dock->widget()) : nullptr;
        const bool canAsk = assistant && assistant->isEnabled();
#else
        const bool canAsk = false;
#endif
        const QString solver = Application::instance()->getApplicationSettings()->getSolverPath();
        meshSensitivity = new MeshSensitivityDialog(source, solver, artifactRoot, stamp.first,
                                                     stamp.second, current, canAsk, this, verified);
        connect(session, &Session::modelChanged, meshSensitivity, &MeshSensitivityDialog::refresh);
        connect(session, &Session::modelRemoved, meshSensitivity, &MeshSensitivityDialog::refresh);
        connect(session, &Session::modelAdded, meshSensitivity, &MeshSensitivityDialog::refresh);
        connect(session, &Session::documentRevisionChanged, meshSensitivity, &MeshSensitivityDialog::refresh,
                Qt::QueuedConnection);
        connect(session, &Session::documentDraftsCleared, meshSensitivity, &MeshSensitivityDialog::refresh,
                Qt::QueuedConnection);
        connect(meshSensitivity, &MeshSensitivityDialog::openResultRequested, this, [](const QString &path, const QString &root, const QString &sha256) {
            RJobManager::getInstance().submit(ModelIO::openVerifiedResult(path,root,sha256));
        });
#if RANGE_ENABLE_AGENT
        connect(meshSensitivity, &MeshSensitivityDialog::reviewRequested, this, [assistant](const QString &question) {
            if (assistant && assistant->isEnabled()) assistant->startReadOnlyQuestion(question);
        });
#endif
    }
    meshSensitivity->refresh();
    meshSensitivity->show();
    meshSensitivity->raise();
    meshSensitivity->activateWindow();
}

QMenu * MainWindow::createPopupMenu ()
{
    R_LOG_TRACE;
    QMenu *popupMenu = this->QMainWindow::createPopupMenu();
//    Disabled untill toolbar modification is not implemented.
//    popupMenu->addSeparator();
//    popupMenu->addAction(this->actionList->getAction(Action::ACTION_SETTINGS_RESTORE));
    return popupMenu;
}

void MainWindow::applyShortcutsToActions()
{
    R_LOG_TRACE_IN;
    for (uint i=0;i<this->actionList->getNActions();i++)
    {
        RAction *action = this->actionList->getAction(i);
        if (!action || action->isSeparator())
        {
            continue;
        }
        QString key = "shortcuts/shortcut_" + action->getName();
        if (this->applicationSettings->contains(key))
        {
            action->setShortcut(this->applicationSettings->value(key).toString());
        }
    }
    R_LOG_TRACE_OUT;
}

void MainWindow::readSettings()
{
    R_LOG_TRACE_IN;
    this->isFirstRun = (this->applicationSettings->getStoredVersion() != RVendor::version());
    this->applicationSettings->sync();
    R_LOG_TRACE_OUT;
}

void MainWindow::writeSettings() const
{
    R_LOG_TRACE_IN;
    // Main window
    this->applicationSettings->setValue("mainWindow/geometry", this->saveGeometry());
    this->applicationSettings->setValue("mainWindow/workspaceState", this->saveState(2));
    // Session
    QString sessionFileName = this->session->getFileName();
    if (sessionFileName.isEmpty())
    {
        sessionFileName = this->session->getDefaultFileName();
    }
    this->applicationSettings->setValue("session/fileName", sessionFileName.toUtf8().constData());

    // Shortcuts
    for (uint i=0;i<this->actionList->getNActions();i++)
    {
        const RAction *action = this->actionList->getAction(i);
        if (!action || action->isSeparator())
        {
            continue;
        }
        QString key = "shortcuts/shortcut_" + action->getName();
        this->applicationSettings->setValue(key, action->shortcut().toString());
    }

    this->applicationSettings->sync();
    R_LOG_TRACE_OUT;
}

QList<uint> MainWindow::getSelectedModelIDs() const
{
    R_LOG_TRACE;
    return this->modelManagerTree->getSelectedModelIDs();
}

void MainWindow::closeEvent(QCloseEvent *event)
{
    R_LOG_TRACE_IN;

    if (property("shutdownPending").toBool()) { event->ignore(); return; }

    QString quitQuestion;
    if (ModelCommandHost::isBusy())
    {
#if RANGE_ENABLE_AGENT
        quitQuestion = "<b>" + tr("The application will finish queued document jobs before exiting. Assistant steps and reference-workflow connections will stop.") + "</b><br/>";
#else
        quitQuestion = "<b>" + tr("The application will finish queued document jobs before exiting. Reference-workflow connections will stop.") + "</b><br/>";
#endif
    }

    if (RMessageBox::quit(this,quitQuestion) == RMessageBox::Yes)
    {
        this->writeSettings();
#if RANGE_ENABLE_AGENT
        for (auto *agent : findChildren<AgentWidget *>()) agent->taskRunner()->cancel();
#endif
        for (auto *workflow : findChildren<WorkflowWidget *>()) workflow->transport()->stop();
        if (ModelCommandHost::isBusy())
        {
            // Worker result publication uses the GUI event loop. Keep it alive
            // until managers drain; quitting it first can deadlock publication.
            setProperty("shutdownPending", true);
            setEnabled(false);
            statusBar()->showMessage(tr("Waiting for document jobs to finish before exiting…"));
            auto *drain = new QTimer(this);
            connect(drain, &QTimer::timeout, this, [this, drain] {
                if (ModelCommandHost::isBusy()) return;
                drain->stop(); writeSettings(); QCoreApplication::quit();
            });
            drain->start(100);
            event->ignore();
            return;
        }
        // A floating dock may remain a visible top-level window after this
        // native main window closes. The confirmed application Quit must end
        // the event loop, just as the drained-job branch does above.
        event->accept();
        QCoreApplication::quit();
    }
    else
    {
        // Ignore event -> leave window open.
        event->ignore();
    }
    R_LOG_TRACE_OUT;
}

QDockWidget *MainWindow::findFirstDockWidget(Qt::DockWidgetArea area)
{
    R_LOG_TRACE;
    QList<QDockWidget *> dockWidgets = this->findChildren<QDockWidget *>();

    for (int i=0;i<dockWidgets.size();i++)
    {
        if (this->dockWidgetArea(dockWidgets[i]) == area)
        {
            return dockWidgets[i];
        }
    }
    return nullptr;
}

void MainWindow::progressBar(RProgressBar *progressBar, double fraction)
{
    R_LOG_TRACE;
    progressBar->setValue(qRound(fraction*100));
//    progressBar->show();
}

void MainWindow::progressBarInitialize(RProgressBar *progressBar, const QString &message, bool pulseType)
{
    R_LOG_TRACE_IN;
    if (pulseType)
    {
        progressBar->startPulse();
    }
    else
    {
        progressBar->setRange(0,100);
    }
    progressBar->setMessage(message);
    progressBar->setValue(0);
    progressBar->show();
    this->statusBar()->clearMask();
    R_LOG_TRACE_OUT;
}

void MainWindow::progressBarFinalize(RProgressBar *progressBar, const QString &message)
{
    R_LOG_TRACE_IN;
    progressBar->stopPulse();
    progressBar->setRange(0,100);
    progressBar->setValue(100);
    progressBar->setMessage("");
    progressBar->hide();
    this->statusBar()->showMessage(message,5000);
    R_LOG_TRACE_OUT;
}

void MainWindow::setEnabled(bool enabled)
{
    R_LOG_TRACE;
    this->modelsTab->setEnabled(enabled);
    this->documentsTab->setEnabled(enabled);
//    this->dockRecords->setEnabled(enabled);
    this->problemTab->setEnabled(enabled);
    this->bcTab->setEnabled(enabled);
    this->icTab->setEnabled(enabled);
    this->ecTab->setEnabled(enabled);
    this->materialTab->setEnabled(enabled);
    this->resultsTab->setEnabled(enabled);
    this->actionList->setEnabled(enabled);;
}

void MainWindow::enable()
{
    R_LOG_TRACE;
    this->setEnabled(true);
}

void MainWindow::disable()
{
    R_LOG_TRACE;
    this->setEnabled(false);
}

void MainWindow::onMainProgress(double fraction)
{
    R_LOG_TRACE;
    this->progressBar(this->mainProgressBar,fraction);
}

void MainWindow::onMainProgressInitialize(const QString &message, bool pulseType)
{
    R_LOG_TRACE;
    this->progressBarInitialize(this->mainProgressBar,message,pulseType);
}

void MainWindow::onMainProgressFinalize(const QString &message)
{
    R_LOG_TRACE;
    this->progressBarFinalize(this->mainProgressBar,message);
}

void MainWindow::onDrawObjectAdded()
{
    R_LOG_TRACE;
    this->showDrawWidget();
}

void MainWindow::onDrawObjectRemoved()
{
    R_LOG_TRACE;
    if (this->session->getDrawEngine()->getNObjects() == 0)
    {
        this->hideDrawWidget();
    }
}

void MainWindow::onJobBlocking(bool blocking)
{
    R_LOG_TRACE;
    if (blocking)
    {
        this->disable();
    }
    else
    {
        this->enable();
    }
}

void MainWindow::onJobStarted()
{
    R_LOG_TRACE;
}

void MainWindow::onJobEnded()
{
    R_LOG_TRACE;
}

void MainWindow::onModelAdded(uint position)
{
    R_LOG_TRACE;
    this->modelSubWindows->onModelAdded(position);
    this->modelManagerTree->onModelAdded(position);
    for (uint other : session->getSelectedModelIDs())
        if (other != position) session->setModelSelected(other,false);
    if (!this->session->isModelSelected(position))
    {
        this->session->setModelSelected(position,true);
    }
    auto *area = centralTabWidget->getMdiArea();
    for (auto *window : area->subWindowList())
        if (auto *modelWindow = qobject_cast<SubWindow *>(window); modelWindow && modelWindow->getModelID()==position)
        {
            area->setActiveSubWindow(window);
            break;
        }
}

void MainWindow::onModelRemoved(uint position)
{
    R_LOG_TRACE;
    this->modelSubWindows->onModelRemoved(position);
    this->modelManagerTree->onModelRemoved(position);
    this->actionList->processAvailability();
}

void MainWindow::onModelChanged(uint position)
{
    R_LOG_TRACE;
    this->modelSubWindows->onModelChanged(position);
    this->modelManagerTree->onModelChanged(position);
    this->actionList->processAvailability();
}

void MainWindow::onProblemChanged(uint)
{
    R_LOG_TRACE;
    this->actionList->processAvailability();
}

void MainWindow::onResultsChanged(uint)
{
    R_LOG_TRACE;
    this->actionList->processAvailability();
}

void MainWindow::onEntityVisibilityChanged(uint modelID, REntityGroupType, uint, bool visible)
{
    R_LOG_TRACE;
    bool modelIsVisible = false;
    if (visible)
    {
        modelIsVisible = true;
    }
    else
    {
        if (!this->session->getModel(modelID).isVisible(false))
        {
            modelIsVisible = true;
        }
    }
    if (modelIsVisible)
    {
        if (!this->modelSubWindows->windowExists(modelID))
        {
            this->modelSubWindows->windowCreate(modelID);
        }
    }
}

void MainWindow::onGeometryTransformFinalize()
{
    R_LOG_TRACE;
    this->hideTransformGeometryWidget();
}

void MainWindow::onNHistoryRecordsChanged(uint)
{
    R_LOG_TRACE;
    this->actionList->processAvailability();
}

void MainWindow::onToolbarIconSizeChanged(int toolbarIconSize)
{
    R_LOG_TRACE;
    this->setIconSize(QSize(toolbarIconSize,toolbarIconSize));
}
