#include <QtGui/QCloseEvent>
#include <QApplication>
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

#include <rbl_error.h>
#include <rbl_job_manager.h>

#if RANGE_ENABLE_AGENT
#include <ragent_evaluation_capture_store.h>
#endif

#include <rgl_first_run_dialog.h>
#include <rgl_progress_handler.h>
#include <rgl_message_box.h>

#include "action.h"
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
#include "project_documents_dialog.h"
#include "problem_tree.h"
#include "solver_manager.h"
#include "results_variable_selector.h"
#include "results_variable_tree.h"
#include "main_window.h"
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

    QDockWidget *modelDock = new QDockWidget(this);
    modelDock->setObjectName(QString::fromUtf8("modelDock"));
    modelDock->setWindowTitle(tr("Models"));
    modelDock->setTitleBarWidget(new QWidget(modelDock));
    this->addDockWidget(Qt::LeftDockWidgetArea, modelDock);

    QTabWidget *modelDockTabWidget = new QTabWidget;
    modelDockTabWidget->setTabPosition(QTabWidget::West);
    modelDock->setWidget(modelDockTabWidget);

    this->modelsTab = this->createModelTab();
    modelDockTabWidget->addTab(scrollable(this->modelsTab, "modelTabScroll"),tr("Model"));

    this->documentsTab = this->createDocumentTab();
    modelDockTabWidget->addTab(scrollable(this->documentsTab, "documentsTabScroll"),tr("Documents"));

    this->recordsTab = this->createRecordsTab();
    modelDockTabWidget->addTab(scrollable(this->recordsTab, "recordsTabScroll"),tr("Records"));

    QDockWidget *solverDock = new QDockWidget(this);
    solverDock->setObjectName(QString::fromUtf8("solverDock"));
    solverDock->setWindowTitle(tr("Solver"));
    solverDock->setTitleBarWidget(new QWidget(solverDock));
    this->addDockWidget(Qt::RightDockWidgetArea, solverDock);

    QTabWidget *solverDockTabWidget = new QTabWidget;
    solverDockTabWidget->setTabPosition(QTabWidget::East);
    solverDock->setWidget(solverDockTabWidget);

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

    auto *workspaceToolbar = findChild<QToolBar *>("workspaceToolBar");
    const auto workspaceMenu = [workspaceToolbar](const QString &name, const QString &label) {
        auto *button = new QToolButton(workspaceToolbar);
        button->setObjectName(name);
        button->setText(label);
        button->setAccessibleName(label);
        button->setMinimumHeight(28);
        button->setToolButtonStyle(Qt::ToolButtonTextOnly);
        button->setPopupMode(QToolButton::InstantPopup);
        button->setAutoRaise(true);
        auto *menu = new QMenu(button);
        button->setMenu(menu);
        workspaceToolbar->addWidget(button);
        return menu;
    };
    const auto dockPage = [](QMenu *menu, const QString &label, QDockWidget *dock,
                             QTabWidget *tabs, QWidget *content) {
        menu->addAction(label, dock, [dock, tabs, content] {
            for (int index = 0; index < tabs->count(); ++index)
            {
                const auto *page = qobject_cast<QScrollArea *>(tabs->widget(index));
                if (page && page->widget() == content)
                {
                    tabs->setCurrentIndex(index);
                    break;
                }
            }
            dock->show();
            dock->raise();
        });
    };
    const auto addModelPage = [&](QMenu *menu, const QString &label, QWidget *page) {
        dockPage(menu, label, modelDock, modelDockTabWidget, page);
    };
    const auto addSolverPage = [&](QMenu *menu, const QString &label, QWidget *page) {
        dockPage(menu, label, solverDock, solverDockTabWidget, page);
    };
    const auto showControl = [controlDock](auto showPage) {
        controlDock->show();
        controlDock->raise();
        showPage();
    };

    auto *modelMenu = workspaceMenu("workspaceModel", tr("Model"));
    addModelPage(modelMenu, tr("Model tree"), modelsTab);
    addModelPage(modelMenu, tr("Documents"), documentsTab);
    addSolverPage(modelMenu, tr("Materials"), materialTab);

    auto *meshMenu = workspaceMenu("workspaceMesh", tr("Mesh"));
    meshMenu->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_VOLUME_GENERATE_TETRAHEDRA));
    meshMenu->addAction(tr("Mesh candidates"), workflowWidget, [=] {
        showControl([=] { workflowWidget->showMeshCandidates(); });
    });

    auto *physicsMenu = workspaceMenu("workspacePhysics", tr("Physics"));
    addSolverPage(physicsMenu, tr("Boundary conditions"), bcTab);
    addSolverPage(physicsMenu, tr("Initial conditions"), icTab);
    addSolverPage(physicsMenu, tr("Environment conditions"), ecTab);
    physicsMenu->addAction(tr("Piezo control"), workflowWidget, [=] {
        showControl([=] { workflowWidget->showPiezoControl(); });
    });

    auto *studyMenu = workspaceMenu("workspaceStudy", tr("Study"));
    addSolverPage(studyMenu, tr("Analysis setup"), problemTab);
    studyMenu->addAction(this->actionList->getAction(Action::ACTION_SOLVER_START));
    studyMenu->addAction(this->actionList->getAction(Action::ACTION_SOLVER_STOP));
    studyMenu->addAction(this->actionList->getAction(Action::ACTION_REPORT_SOLVER_LOG));

    auto *resultMenu = workspaceMenu("workspaceResults", tr("Results"));
    addSolverPage(resultMenu, tr("Contours and deformation"), resultsTab);
    addModelPage(resultMenu, tr("Animation and records"), recordsTab);
    resultMenu->addAction(tr("Compare curves"), workflowWidget, [=] {
        showControl([=] { workflowWidget->showCurveComparison(); });
    });
    resultMenu->addAction(tr("Native job results"), workflowWidget, [=] {
        showControl([=] { workflowWidget->showDocumentResults(); });
    });
    resultMenu->addAction(this->actionList->getAction(Action::ACTION_REPORT_MONITORING_POINT_GRAPH));
    resultMenu->addSeparator();
    resultMenu->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_CUT_CREATE));
    resultMenu->addAction(this->actionList->getAction(Action::ACTION_GEOMETRY_ISO_CREATE));
    resultMenu->addAction(this->actionList->getAction(Action::ACTION_REPORT_CREATE_REPORT));

    this->restoreGeometry(this->applicationSettings->value("mainWindow/geometry").toByteArray());
    const bool restoredLayout = this->restoreState(this->applicationSettings->value("mainWindow/windowState").toByteArray());
    // Feature panels have their own dock surfaces: the conversation composer
    // stays visible and the control monitor can use the full viewport width.
    auto *panelsMenu = menuBar()->addMenu(tr("Panels"));
    auto *toolbarsMenu = panelsMenu->addMenu(tr("Toolbars"));
    for (const char *name : {"mainToolBar", "workspaceToolBar", "drawToolBar", "surfaceToolBar"})
    {
        toolbarsMenu->addAction(findChild<QToolBar *>(name)->toggleViewAction());
    }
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
    if (!restoredLayout)
    {
        findChild<QToolBar *>("drawToolBar")->hide();
        findChild<QToolBar *>("surfaceToolBar")->hide();
#if RANGE_ENABLE_AGENT
        if (evaluationSlotBinding.enabled)
        {
            resizeDocks({modelDock, agentDock}, {190, 340}, Qt::Horizontal);
            resizeDocks({controlDock}, {220}, Qt::Vertical);
            agentDock->raise();
        }
        else
        {
            agentDock->hide();
            controlDock->hide();
            resizeDocks({modelDock, solverDock}, {190, 300}, Qt::Horizontal);
            solverDock->raise();
        }
#else
        controlDock->hide();
        resizeDocks({modelDock, solverDock}, {190, 300}, Qt::Horizontal);
        solverDock->raise();
#endif
    }
    this->applicationSettings->setValue("mainWindow/featureLayoutVersion", 1);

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

        auto *area = this->centralTabWidget->getMdiArea();
        this->centralTabWidget->setCurrentWidget(area);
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

    QSplitter *splitter = new QSplitter;
    splitter->setOpaqueResize(false);
    splitter->setOrientation(Qt::Vertical);
    splitter->setChildrenCollapsible(false);

    //! Model tree.
    this->modelManagerTree = new ModelTree(this->actionList,splitter);
    connect(this->modelManagerTree, &QTreeWidget::itemSelectionChanged, this, [this] {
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

    //! Model display properties tree.
    ModelEntityDisplayPropertiesTree *treeModelDisplayProperties = new ModelEntityDisplayPropertiesTree;
    splitter->addWidget(treeModelDisplayProperties);

    //! Model geometric properties tree.
    ModelEntityGeometricPropertiesTree *treeModelGeometricProperties = new ModelEntityGeometricPropertiesTree;
    splitter->addWidget(treeModelGeometricProperties);

    splitter->setStretchFactor(0,10);
    splitter->setStretchFactor(1,4);
    splitter->setStretchFactor(2,1);

    return splitter;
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

    BCTree *treeBc = new BCTree(splitter);

    QObject::connect(treeBcList,
                     &BCManagerTree::bcSelected,
                     treeBc,
                     &BCTree::onBcSelected);

    return splitter;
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
    this->applicationSettings->setValue("mainWindow/windowState", this->saveState());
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
    if (!this->session->isModelSelected(position))
    {
        this->session->setModelSelected(position,true);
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
