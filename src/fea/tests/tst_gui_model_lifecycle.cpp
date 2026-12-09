#include <QtTest>
#include <QFile>
#include <QFileDialog>
#include <QImage>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QSemaphore>
#include <QSpinBox>
#include <QSlider>
#include <QScrollArea>
#include <QScrollBar>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThreadPool>
#include <QProcess>
#include <QProcessEnvironment>
#include <QElapsedTimer>
#include <QSaveFile>
#include <QScopeGuard>
#include <QTextDocument>
#include <QTextCursor>
#include <QUuid>
#include <QUrl>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

#include <rmodel_command_session.h>
#include <rtrusted_mechanics_service.h>
#include <rmodel_command_service.h>
#if RANGE_ENABLE_AGENT
#include <ragent_conversation_store.h>
#include <rpiezo_agent_contract.h>
#include <rpiezo_experiment_service.h>
#include "../../range-application-lib/tests/pzt_prestress_fixture.h"
#endif
#include <rbl_utils.h>
#include <rgl_logger_handler.h>
#include <rml_file_utils.h>
#include "agent_planar_model.h"
#include "application.h"
#include "central_tab_widget.h"
#include "action.h"
#include "bc_manager_tree.h"
#include "bc_tree.h"
#include "ec_tree.h"
#include "coursework_study_widget.h"
#include "series_plot_widget.h"
#include "model_command_host.h"
#include "model_io.h"
#include "modal_setup_widget.h"
#include "problem_tree.h"
#include "results_variable_selector.h"
#include "results_variable_tree.h"
#include "solver_manager.h"
#include "solver_start_dialog.h"
#include "workflow_widget.h"
#include "control_monitor_widget.h"
#include <QDockWidget>
#if RANGE_ENABLE_AGENT
#include "agent_widget.h"
#endif
#include "extension_widget.h"
#include <QTableWidget>
#include <QTabWidget>
#include <QTreeWidget>
#include <QPlainTextEdit>
#include <QComboBox>
#include <QCheckBox>
#include <QPushButton>
#include <QDialog>
#include <QDialogButtonBox>
#include <QPointer>
#include <QMenu>
#include <QTabBar>
#include <QVBoxLayout>
#include <QToolButton>
#include <QStackedWidget>
#include <QAccessible>
#include "gl_widget.h"
#include "model_records_selector.h"

namespace
{
void lifecycleBootTrace(const char *stage)
{
    if (std::getenv("RANGE_LIFECYCLE_BOOT_TRACE")) {
        std::fprintf(stderr,"LIFECYCLE_BOOT %s\n",stage);
        std::fflush(stderr);
    }
}
int &lifecycleBootArgc(int &argc)
{
    lifecycleBootTrace("before QApplication constructor");
    return argc;
}
// Only startup dependencies are prepared here. The Application constructor,
// initialize(), MainWindow, Session, ProblemTree, actions and IO jobs are real.
class WindowApplication : public Application
{
public:
    WindowApplication(int &argc, char **argv) : Application(lifecycleBootArgc(argc), argv)
    {
        lifecycleBootTrace("after Application constructor");
        disconnect(this, &RApplication::started, this, nullptr);
        cloudSessionManager = new RCloudSessionManager(this);
        cloudConnectionHandler = new RCloudConnectionHandler(cloudSessionManager, applicationSettings, this);
#if RANGE_ENABLE_AGENT
        aiAgentSettingsManager = new RAgentSettingsManager(this);
#endif
        // QSettings isolation does not isolate QStandardPaths-based native jobs.
        // Ordinary invocations must not scan previous test runs' durable ledgers.
        QCoreApplication::setApplicationName(QStringLiteral("RangeFEA-Integration-")
            + QUuid::createUuid().toString(QUuid::WithoutBraces));
        const QStringList testArguments = QCoreApplication::arguments();
        if (testArguments.contains(QStringLiteral("--recovery-interaction"))
            || testArguments.contains(QStringLiteral("--model-commit-recovery")))
            for (const QString &role : {QStringLiteral("--producer"), QStringLiteral("--consumer"),
                                       QStringLiteral("--contender")})
            {
                const int roleIndex = testArguments.indexOf(role);
                if (roleIndex >= 0 && roleIndex + 1 < testArguments.size())
                    QCoreApplication::setApplicationName(QStringLiteral("RangeFEA-WF05-")
                        + QFileInfo(testArguments.at(roleIndex + 1)).fileName());
            }
        lifecycleBootTrace("before initialize");
        initialize(false);
        lifecycleBootTrace("after initialize");
        setQuitOnLastWindowClosed(false);
    }
};

Model fixture(const QString &name)
{
    Model model;
    model.setName(name);
    model.setNNodes(2);
    model.setNode(0, RNode(0., 0., 0.));
    model.setNode(1, RNode(1., 0., 0.));
    model.setNElements(1);
    RElement element(R_ELEMENT_TRUSS1);
    element.setNodeId(0, 0);
    element.setNodeId(1, 1);
    model.setElement(0, element);
    model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS_MODAL));
    auto &modal = model.getProblemSetup().getModalSetup();
    modal.setMethod(R_MODAL_MULTIPLE_MODES);
    modal.setNIterations(12);
    modal.setNModesToExtract(2);
    return model;
}

QString currentDockTabTitle(const QMainWindow *window,
                            const QDockWidget *dock,
                            const QDockWidget *companion)
{
    for (auto *tabBar : window->findChildren<QTabBar *>(QString(), Qt::FindDirectChildrenOnly))
    {
        int dockIndex = -1;
        bool hasCompanion = false;
        for (int index = 0; index < tabBar->count(); ++index)
        {
            if (tabBar->tabText(index) == dock->windowTitle())
                dockIndex = index;
            if (tabBar->tabText(index) == companion->windowTitle())
                hasCompanion = true;
        }
        if (dockIndex >= 0 && hasCompanion)
        {
            const int currentIndex = tabBar->currentIndex();
            return currentIndex >= 0 ? tabBar->tabText(currentIndex) : QString();
        }
    }
    return {};
}

QJsonObject request(const QJsonObject &current, uint iterations = 31, bool dryRun = false)
{
    auto parameters = current.value("modal").toObject();
    parameters.insert("iterations", int(iterations));
    return {{"apiVersion", "range.application/v1"}, {"commandId", "analysis.modal.configure"}, {"commandVersion", 1},
        {"modelId", current.value("modelId")}, {"expectedRevision", current.value("revision")},
        {"requestId", QUuid::createUuid().toString()}, {"idempotencyKey", QUuid::createUuid().toString()},
        {"parameters", parameters}, {"dryRun", dryRun}};
}

QJsonObject trustedLiveRodProblemSpec()
{
    const auto q = [](double value, const char *unit) {
        return QJsonObject{{QStringLiteral("value"), value}, {QStringLiteral("unit"), QString::fromLatin1(unit)}};
    };
    return {{QStringLiteral("schemaVersion"), 1}, {QStringLiteral("modelType"), QStringLiteral("axialRod")},
        {QStringLiteral("geometry"), QJsonObject{{QStringLiteral("length"), q(1.0, "m")},
            {QStringLiteral("segments"), 4}}},
        {QStringLiteral("material"), QJsonObject{{QStringLiteral("name"), QStringLiteral("Steel")},
            {QStringLiteral("source"), QStringLiteral("fixture")},
            {QStringLiteral("youngModulus"), q(210e9, "Pa")},
            {QStringLiteral("poissonRatio"), 0.3}, {QStringLiteral("density"), q(7850.0, "kg/m3")}}},
        {QStringLiteral("section"), QJsonObject{{QStringLiteral("area"), q(1e-4, "m2")}}},
        {QStringLiteral("analysis"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("static")}}},
        {QStringLiteral("supports"), QJsonArray{
            QJsonObject{{QStringLiteral("selector"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("fixedEnd")}}},
                {QStringLiteral("dofs"), QJsonArray{QStringLiteral("ux"), QStringLiteral("uy"), QStringLiteral("uz")}}},
            QJsonObject{{QStringLiteral("selector"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("allNodes")}}},
                {QStringLiteral("dofs"), QJsonArray{QStringLiteral("uy"), QStringLiteral("uz")}}}}},
        {QStringLiteral("loads"), QJsonArray{QJsonObject{{QStringLiteral("kind"), QStringLiteral("pointForce")},
            {QStringLiteral("selector"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("freeEnd")}}},
            {QStringLiteral("components"), QJsonArray{q(1000.0, "N"), q(0.0, "N"), q(0.0, "N")}}}}},
        {QStringLiteral("initialConditions"), QJsonArray{}},
        {QStringLiteral("observables"), QJsonArray{QJsonObject{
            {QStringLiteral("selector"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("freeEnd")}}},
            {QStringLiteral("quantity"), QStringLiteral("displacement")},
            {QStringLiteral("component"), QStringLiteral("ux")}}}},
        {QStringLiteral("precision"), QJsonObject{{QStringLiteral("displacementRelative"), 0.01}}}};
}

bool closeReportedMetric(double actual, double reference)
{
    const double tolerance = qMax(1e-24, qAbs(reference) * 5e-4);
    return qIsFinite(actual) && qAbs(actual - reference) <= tolerance;
}

bool exactTrustedRodPreview(const QString &origin, const QJsonObject &preview,
                            const QJsonObject &normalizedProblem, const QJsonObject &budgets,
                            const QString &documentId, quint64 revision)
{
    const QJsonObject arguments = preview.value(QStringLiteral("arguments")).toObject();
    const QJsonObject target = preview.value(QStringLiteral("target")).toObject();
    const QJsonValue ranges = arguments.value(QStringLiteral("allowedNumericalRanges"));
    const bool rangesUnchanged = ranges.isUndefined()
        || (ranges.isArray() && ranges.toArray().isEmpty());
    const QJsonObject after = preview.value(QStringLiteral("after")).toObject();
    return origin == QStringLiteral("experiment")
        && preview.value(QStringLiteral("command")) == QJsonValue(QStringLiteral("experiment.run"))
        && arguments.value(QStringLiteral("problemSpec")).toObject() == normalizedProblem
        && arguments.value(QStringLiteral("budgets")).toObject() == budgets
        && rangesUnchanged
        && target.value(QStringLiteral("documentId")).toString() == documentId
        && preview.value(QStringLiteral("expectedDocumentRevision")).toDouble(-1.0) == static_cast<double>(revision)
        && preview.value(QStringLiteral("requiresHostApproval")).toBool()
        && after.value(QStringLiteral("sourceDocumentModified")) == QJsonValue(false)
        && after.value(QStringLiteral("maximumAttemptsThisRun")).toInt(-1) == 1;
}

class GateJob : public RJob
{
public:
    explicit GateJob(const std::shared_ptr<QSemaphore> &gate) : gate(gate) {}
protected:
    int perform() override { return gate->tryAcquire(1, 10000) ? 0 : 1; }
private:
    std::shared_ptr<QSemaphore> gate;
};

class RecordingSelectorFixture : public ModelRecordsSelector
{
public:
    void arm(uint count) { ++playbackGeneration; pendingRecordUpdates = count; markNextIndicator = true; recordIndicator = true; }
    void loaded(uint modelID) { onUpdateJobFinished(modelID, playbackGeneration); }
    void cancel() { stopPlayback(); }
    bool recording() const { return recordIndicator; }
    uint pending() const { return pendingRecordUpdates; }
};
}

class TestGuiModelLifecycle : public QObject
{
    Q_OBJECT
private slots:
    void antennaWorkbenchOpensFromPhysicsAndProblemMenu()
    {
        auto *application = Application::instance();
        auto *window = application->getMainWindow();
        auto *session = application->getSession();
        auto *physics = window->findChild<QToolButton *>("workspaceAntennaControl");
        auto *menu = window->findChild<QAction *>("openAntennaControl");
        QVERIFY(physics && menu);
        QVERIFY(physics->isEnabled() && menu->isEnabled());
        QVERIFY(menu->text().contains("Control workbench"));
        const auto closeDialogs = qScopeGuard([window] {
            for (auto *item : window->findChildren<QDialog *>("antennaControlDialog")) item->close();
        });
        physics->click();
        QPointer<QDialog> dialog = window->findChild<QDialog *>("antennaControlDialog");
        QVERIFY(dialog && dialog->isVisible());
        QCOMPARE(dialog->property("runState").toString(), QString("empty"));
        menu->trigger();
        QCOMPARE(window->findChildren<QDialog *>("antennaControlDialog").size(), 1);
        dialog->close();
        QTRY_VERIFY(dialog.isNull());

        QTemporaryDir modelFiles;
        QVERIFY(modelFiles.isValid());
        const QDir examples(qEnvironmentVariable("RANGE_ANTENNA_EXAMPLE_DIR",
            QStringLiteral(RANGE_WORKFLOW_SOURCE_ROOT "/fea/examples/antenna-control")));
        const QString nativeInput = modelFiles.filePath("Renamed antenna.rbm");
        QVERIFY(QFile::copy(examples.filePath("antenna.rbm"), nativeInput));
        const auto nativeDialogs = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        const auto restoreDialogPreference = qScopeGuard([nativeDialogs] {
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, nativeDialogs);
        });
        QTimer::singleShot(0, [nativeInput] {
            if (auto *chooser = qobject_cast<QFileDialog *>(QApplication::activeModalWidget()))
            {
                chooser->selectFile(nativeInput);
                QMetaObject::invokeMethod(chooser, "accept", Qt::QueuedConnection);
            }
        });
        application->getActionList()->getAction(Action::ACTION_MODEL_OPEN)->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(session->getNModels(), 1u, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(!ModelCommandHost::isBusy(), 15000);
        session->setModelSelected(0, true);
        const auto findCurrentDialog = [window, session] {
            const auto revision = session->modelCommandStamp(0);
            for (auto *candidate : window->findChildren<QDialog *>("antennaControlDialog"))
                if (candidate->property("controlSourceDocument").toString() == revision.first
                    && candidate->property("controlSourceRevision").toULongLong() == revision.second)
                    return candidate;
            return static_cast<QDialog *>(nullptr);
        };
        menu->trigger();
        dialog = findCurrentDialog();
        QVERIFY(dialog && dialog->isVisible());
        QCOMPARE(dialog->property("runState").toString(), QString("ready"));
        auto *run = dialog->findChild<QPushButton *>("antennaRun");
        QVERIFY(run && run->isEnabled());
        const QString original = dialog->property("controlModelFingerprint").toString();
        QCOMPARE(original.size(), 64);
        const QString capture = qEnvironmentVariable("RANGE_CONTROL_ENTRY_CAPTURE");
        if (!capture.isEmpty())
        {
            QVERIFY(dialog->grab().save(QDir(capture).filePath("control-from-native-model.png")));
            if (QGuiApplication::platformName() == "xcb")
            {
                window->resize(1440, 900);
                window->show();
                const auto hideWindow = qScopeGuard([window] { window->hide(); });
                QVERIFY(QTest::qWaitForWindowExposed(window));
                auto *canvas = window->findChild<GLWidget *>();
                QVERIFY(canvas);
                QTRY_VERIFY_WITH_TIMEOUT(canvas->isValid(), 10000);
                QVERIFY(window->grab().save(QDir(capture).filePath("native-antenna-in-range.png")));
            }
        }

        auto &line = session->getModel(0).getLine(0);
        const double originalArea = line.getCrossArea();
        QVERIFY(originalArea > 0.);
        line.setCrossArea(1.25 * originalArea);
        session->setModelInputsChanged(0);
        QTRY_VERIFY(!run->isEnabled());
        menu->trigger();
        auto *changed = findCurrentDialog();
        QVERIFY(changed && changed != dialog.data());
        QCOMPARE(changed->property("runState").toString(), QString("ready"));
        QVERIFY(changed->property("controlModelFingerprint").toString() != original);

        line.setCrossArea(originalArea);
        session->setModelInputsChanged(0);
        menu->trigger();
        auto *restored = findCurrentDialog();
        QVERIFY(restored && restored != changed && restored != dialog.data());
        QCOMPARE(restored->property("controlModelFingerprint").toString(), original);
        auto *restoredRun = restored->findChild<QPushButton *>("antennaRun");
        QVERIFY(restoredRun && restoredRun->isEnabled());

        session->addModel(fixture("Unsupported structural model"));
        session->setModelSelected(0, false);
        session->setModelSelected(1, true);
        QSet<QDialog *> existing;
        for (auto *candidate : window->findChildren<QDialog *>("antennaControlDialog")) existing.insert(candidate);
        menu->trigger();
        QDialog *unsupported = nullptr;
        for (auto *candidate : window->findChildren<QDialog *>("antennaControlDialog"))
            if (!existing.contains(candidate)) unsupported = candidate;
        QVERIFY(unsupported);
        auto *failedStatus = unsupported->findChild<QLabel *>("antennaStatus");
        auto *failedRun = unsupported->findChild<QPushButton *>("antennaRun");
        QVERIFY(failedStatus && failedRun);
        QVERIFY(failedStatus->text().contains("antenna control reference"));
        QVERIFY(!failedRun->isEnabled());
        QVERIFY(restoredRun->isEnabled());
        session->removeModel(0);
        QTRY_VERIFY(!restoredRun->isEnabled());
    }

    void lineForceEditorAppliesValuesAndExplainsPerElementScope()
    {
        auto *application = Application::instance();
        auto *session = application->getSession();
        Model model;
        model.setName("Per-element line force");
        model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        model.setNNodes(3);
        for (uint i = 0; i < 3; ++i) model.setNode(i,RNode(i,0,0));
        model.setNLines(1);
        for (uint i = 0; i < 2; ++i)
        {
            RElement element(R_ELEMENT_TRUSS1);
            element.setNodeId(0,i); element.setNodeId(1,i+1);
            model.addElement(element,true,0);
        }
        session->addModel(model);
        session->setEntitySelected(0,R_ENTITY_GROUP_LINE,0,true);
        auto *manager = application->getMainWindow()->findChild<BCManagerTree *>();
        auto *editor = application->getMainWindow()->findChild<BCTree *>();
        QVERIFY(manager && editor);
        QTRY_VERIFY(session->canMutateDocument(0));
        manager->setAppliedOnly(false);
        auto rows = manager->findItems(RBoundaryCondition::getName(R_BOUNDARY_CONDITION_FORCE),Qt::MatchExactly);
        QCOMPARE(rows.size(),1);
        rows.first()->setCheckState(0,Qt::Checked);
        QVERIFY(session->getModel(0).getLine(0).hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE));
        auto *hint = editor->findChild<QLabel *>("lineForceScopeHint");
        QVERIFY(hint && hint->text().contains("per line element (N)") && hint->text().contains("2"));
        QTRY_VERIFY(session->canMutateDocument(0));
        auto *numeric = editor->findChild<QLineEdit *>();
        QVERIFY(numeric);
        numeric->setText("125"); numeric->setModified(true);
        QVERIFY(QMetaObject::invokeMethod(numeric,"editingFinished",Qt::DirectConnection));
        const auto &force = session->getModel(0).getLine(0).getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
        const uint component = force.findComponentPosition(R_VARIABLE_FORCE_X);
        QVERIFY(component != RConstants::eod);
        QCOMPARE(force.getComponent(component).getValue(0),125.0);
        QCoreApplication::processEvents();
        QTRY_VERIFY(session->canMutateDocument(0));
        rows = manager->findItems(RBoundaryCondition::getName(R_BOUNDARY_CONDITION_FORCE),Qt::MatchExactly);
        QCOMPARE(rows.size(),1);
        rows.first()->setCheckState(0,Qt::Unchecked);
        QVERIFY(!session->getModel(0).getLine(0).hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE));
    }

    void initialAndEnvironmentConditionsSupportEmptyGroupsAndBusySession()
    {
        auto *application = Application::instance();
        auto *session = application->getSession();
        Model model = fixture("Editable physics");
        model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        model.setNLines(1);
        session->addModel(model);
        session->setEntitySelected(0,R_ENTITY_GROUP_LINE,0,true);
        QTreeWidget *initial = nullptr, *environment = nullptr;
        for (auto *widget : application->getMainWindow()->findChildren<QTreeWidget *>())
        {
            if (QByteArray(widget->metaObject()->className()) == "ICManagerTree") initial = widget;
            if (QByteArray(widget->metaObject()->className()) == "ECManagerTree") environment = widget;
        }
        QVERIFY(initial && environment);
        const auto initialRows = initial->findItems(RInitialCondition::getName(R_INITIAL_CONDITION_DISPLACEMENT),Qt::MatchExactly);
        QCOMPARE(initialRows.size(),1);
        QTRY_VERIFY(session->canMutateDocument(0));
        {
            session->lock();
            const auto unlock = qScopeGuard([session] { session->unlock(); });
            initialRows.first()->setCheckState(0,Qt::Checked);
            QVERIFY(!session->getModel(0).getLine(0).hasInitialCondition(R_INITIAL_CONDITION_DISPLACEMENT));
            QVERIFY(!session->trylock()); // A failed guard must not release another owner's lock.
        }
        QCoreApplication::processEvents();
        auto rows = initial->findItems(RInitialCondition::getName(R_INITIAL_CONDITION_DISPLACEMENT),Qt::MatchExactly);
        QCOMPARE(rows.size(),1);
        rows.first()->setCheckState(0,Qt::Checked);
        QVERIFY(session->getModel(0).getLine(0).hasInitialCondition(R_INITIAL_CONDITION_DISPLACEMENT));
        QCoreApplication::processEvents();
        QTRY_VERIFY(session->canMutateDocument(0));
        rows = initial->findItems(RInitialCondition::getName(R_INITIAL_CONDITION_DISPLACEMENT),Qt::MatchExactly);
        rows.first()->setCheckState(0,Qt::Unchecked);
        QVERIFY(!session->getModel(0).getLine(0).hasInitialCondition(R_INITIAL_CONDITION_DISPLACEMENT));
        QCoreApplication::processEvents();
        QTRY_VERIFY(session->canMutateDocument(0));
        auto environmentRows = environment->findItems(REnvironmentCondition::getName(R_ENVIRONMENT_CONDITION_G_ACCELERATION),Qt::MatchExactly);
        QCOMPARE(environmentRows.size(),1);
        environmentRows.first()->setCheckState(0,Qt::Unchecked);
        QVERIFY(!session->getModel(0).getLine(0).hasEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION));
        QCoreApplication::processEvents();
        QTRY_VERIFY(session->canMutateDocument(0));
        environmentRows = environment->findItems(REnvironmentCondition::getName(R_ENVIRONMENT_CONDITION_G_ACCELERATION),Qt::MatchExactly);
        environmentRows.first()->setCheckState(0,Qt::Checked);
        QVERIFY(session->getModel(0).getLine(0).hasEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION));
    }

    void environmentInspectorIdentifiesValueSourceAndEditTargets()
    {
        auto *session = Application::instance()->getSession();
        Model model;
        model.setName("Gravity scope");
        model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        model.setNSurfaces(1);
        model.setNVolumes(1);
        model.getSurface(0).setName("Outer shell");
        model.getVolume(0).setName("Solid core");
        REnvironmentCondition gravity(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
        const uint x = gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_X);
        QVERIFY(x != RConstants::eod);
        gravity.getComponent(x).add(0,1.25);
        model.getSurface(0).addEnvironmentCondition(gravity);
        gravity.getComponent(x).add(0,2.5);
        const uint y = gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_Y);
        QVERIFY(y != RConstants::eod);
        gravity.getComponent(y).setEnabled(false);
        model.getVolume(0).addEnvironmentCondition(gravity);
        session->addModel(model);
        session->setEntitySelected(0,R_ENTITY_GROUP_SURFACE,0,true);
        session->setEntitySelected(0,R_ENTITY_GROUP_VOLUME,0,true);
        auto *editor = Application::instance()->getMainWindow()->findChild<ECTree *>();
        QVERIFY(editor);
        editor->onEcSelected(R_ENVIRONMENT_CONDITION_G_ACCELERATION,true);
        auto *hint = qobject_cast<QLabel *>(editor->itemWidget(editor->topLevelItem(0),0));
        QVERIFY(hint);
        const QStringList lines = hint->text().split('\n');
        QCOMPARE(lines.size(),2);
        QVERIFY(lines[0].contains("surface group \"Outer shell\""));
        QVERIFY(!lines[0].contains("Solid core"));
        QVERIFY(lines[1].contains("surface group \"Outer shell\""));
        QVERIFY(lines[1].contains("volume group \"Solid core\""));
        QVERIFY(lines[1].contains("Selected with this condition"));
        for (const QString &axis : {QString("X"),QString("Y"),QString("Z")})
        {
            const auto rows = editor->findItems(axis,Qt::MatchExactly);
            QCOMPARE(rows.size(),1);
            QVERIFY(rows.first()->toolTip(0).contains(axis));
            QVERIFY(rows.first()->toolTip(0).size() > axis.size());
        }
        auto *numeric = editor->itemWidget(editor->findItems("X",Qt::MatchExactly).first(),1)->findChild<QLineEdit *>();
        QVERIFY(numeric);
        QCOMPARE(QLocale().toDouble(numeric->text()),1.25);
        QVERIFY(numeric->accessibleName().contains("Gravitational"));
        QTRY_VERIFY(session->canMutateDocument(0));
        numeric->setText("3.75");
        numeric->setModified(true);
        QVERIFY(QMetaObject::invokeMethod(numeric,"editingFinished",Qt::DirectConnection));
        QCOMPARE(session->getModel(0).getSurface(0).getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION).getComponent(x).getValue(0),3.75);
        QCOMPARE(session->getModel(0).getVolume(0).getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION).getComponent(x).getValue(0),3.75);
        editor->onEcSelected(R_ENVIRONMENT_CONDITION_G_ACCELERATION,true);
        auto *editY = editor->itemWidget(editor->findItems("Y",Qt::MatchExactly).first(),1)->findChild<QLineEdit *>();
        QVERIFY(editY);
        editY->setText("-9.81");
        editY->setModified(true);
        QVERIFY(QMetaObject::invokeMethod(editY,"editingFinished",Qt::DirectConnection));
        QCOMPARE(session->getModel(0).getSurface(0).getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION).getComponent(y).getValue(0),-9.81);
        const auto &disabledY = session->getModel(0).getVolume(0).getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION).getComponent(y);
        QVERIFY(!disabledY.getEnabled());
        QCOMPARE(disabledY.getValue(0),0.);
        session->setEntitySelected(0,R_ENTITY_GROUP_SURFACE,0,false);
        editor->onEcSelected(R_ENVIRONMENT_CONDITION_G_ACCELERATION,true);
        hint = qobject_cast<QLabel *>(editor->itemWidget(editor->topLevelItem(0),0));
        QVERIFY(hint && hint->text().startsWith("Values from: volume group \"Solid core\""));
        QVERIFY(!hint->text().contains("Outer shell"));
        editor->onEcSelected(R_ENVIRONMENT_CONDITION_G_ACCELERATION,false);
        QCOMPARE(editor->topLevelItemCount(),0);
    }

    void materialImportKeepsAssignedProperties_data()
    {
        QTest::addColumn<bool>("existingLibrary");
        QTest::addColumn<bool>("acceptImport");
        QTest::addColumn<bool>("sameIdentity");
        QTest::newRow("unknown-declined") << false << false << false;
        QTest::newRow("same-name-different-id-declined") << true << false << false;
        QTest::newRow("same-name-different-id-imported") << true << true << false;
        QTest::newRow("same-name-same-id-declined") << true << false << true;
        QTest::newRow("same-name-same-id-imported") << true << true << true;
    }

    void materialImportKeepsAssignedProperties()
    {
        QFETCH(bool,existingLibrary);
        QFETCH(bool,acceptImport);
        QFETCH(bool,sameIdentity);
        auto *application = Application::instance();
        auto *session = application->getSession();
        const QString name = "Material-preservation-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QDir directory(application->getApplicationSettings()->getMaterialsDir());
        RMaterial assigned = RMaterial::generateDefault();
        assigned.setName(name);
        QVERIFY(assigned.size() > 0);
        RMaterial library(assigned);
        if (!sameIdentity) library.setID(QUuid::createUuid());
        library.get(0).add(library.get(0).getKey(0),library.get(0).getValue(0)+17.0);
        const QString libraryPath = directory.filePath(library.getID().toString(QUuid::WithoutBraces)+".json");
        const auto cleanupMaterials = qScopeGuard([directory,name,application] {
            for (const QString &path : directory.entryList({"*.json"},QDir::Files))
            {
                QFile file(directory.filePath(path));
                if (!file.open(QIODevice::ReadOnly)) continue;
                const auto object = QJsonDocument::fromJson(file.readAll()).object();
                file.close();
                if (object.value("name").toString().startsWith(name)) QFile::remove(file.fileName());
            }
            // Retire removed fixture rows before Session cleanup repaints the inspector.
            for (auto *widget : application->getMainWindow()->findChildren<QWidget *>())
                if (QByteArray(widget->metaObject()->className()) == "MaterialManagerTree")
                    QMetaObject::invokeMethod(widget,"onDirectoryChanged",Qt::DirectConnection,Q_ARG(QString,directory.absolutePath()));
        });
        if (existingLibrary)
        {
            QSaveFile file(libraryPath);
            QVERIFY(file.open(QIODevice::WriteOnly));
            const auto data = QJsonDocument(library.toJson()).toJson();
            QCOMPARE(file.write(data),data.size());
            QVERIFY(file.commit());
            QTest::qWait(80);
        }
        int questions = 0;
        QTimer answer;
        answer.setInterval(10);
        connect(&answer,&QTimer::timeout,this,[&] {
            for (auto *widget : QApplication::topLevelWidgets())
            {
                auto *dialog = qobject_cast<QDialog *>(widget);
                if (!dialog || !dialog->isVisible() || (dialog->windowTitle() != "Unknown materials" && dialog->windowTitle() != "Different materials")) continue;
                for (auto *button : dialog->findChildren<QPushButton *>())
                {
                    QString text = button->text(); text.remove('&');
                    if (text == (acceptImport ? "Yes" : "No")) { ++questions; button->click(); return; }
                }
            }
        });
        answer.start();
        Model model = fixture(name);
        model.setNLines(1);
        model.getLine(0).setMaterial(assigned);
        session->addModel(model);
        RMaterial otherMaterial(assigned);
        if (!sameIdentity) otherMaterial.setID(QUuid::createUuid());
        Model other = model;
        other.setName(name+" other document");
        other.getLine(0).setMaterial(otherMaterial);
        session->addModel(other);
        answer.stop();
        QCOMPARE(questions,2);
        QCOMPARE(session->getNModels(),2u);
        const auto &actual = session->getModel(0).getLine(0).getMaterial();
        QCOMPARE(actual.getName(),assigned.getName());
        QCOMPARE(actual.getID(),assigned.getID());
        QVERIFY(actual.propertiesEqual(assigned));
        if (existingLibrary)
        {
            RMaterial saved; saved.read(libraryPath);
            QVERIFY(saved.propertiesEqual(library));
        }
        QWidget *manager = nullptr;
        for (auto *widget : application->getMainWindow()->findChildren<QWidget *>())
            if (QByteArray(widget->metaObject()->className()) == "MaterialManagerTree") { manager = widget; break; }
        QVERIFY(manager);
        qRegisterMetaType<RMaterial>("RMaterial");
        QSignalSpy selected(manager,SIGNAL(materialSelected(RMaterial)));
        QVERIFY(selected.isValid());
        // New documents preserve their default selected entities. Make the
        // intended single-document edit scope explicit before testing isolation.
        session->setModelSelected(0,false);
        session->setModelSelected(1,false);
        session->setEntitySelected(0,R_ENTITY_GROUP_LINE,0,true);
        const auto selectedEntities = session->getSelectedEntityIDs();
        QCOMPARE(selectedEntities.size(),1);
        QCOMPARE(selectedEntities.first(),SessionEntityID(0,R_ENTITY_GROUP_LINE,0));
        QVERIFY(!selected.isEmpty());
        QVERIFY(selected.last().at(0).value<RMaterial>().propertiesEqual(assigned));
        RMaterial edited(assigned);
        edited.get(0).add(edited.get(0).getKey(0),edited.get(0).getValue(0)+31.0);
        QTRY_VERIFY(session->canMutateDocument(0));
        QVERIFY(QMetaObject::invokeMethod(manager,"onMaterialChanged",Qt::DirectConnection,Q_ARG(RMaterial,edited)));
        QVERIFY(session->getModel(0).getLine(0).getMaterial().propertiesEqual(edited));
        QVERIFY(session->getModel(1).getLine(0).getMaterial().propertiesEqual(otherMaterial));
        QCOMPARE(session->getModel(1).getLine(0).getMaterial().getID(),otherMaterial.getID());
        if (!existingLibrary) QVERIFY(!QFileInfo::exists(directory.filePath(assigned.getID().toString(QUuid::WithoutBraces)+".json")));
        if (existingLibrary)
        {
            RMaterial saved; saved.read(libraryPath);
            QVERIFY(saved.propertiesEqual(library)); // Entity edits never overwrite same-name or same-ID library data.
            auto *tree = manager->findChild<QTreeWidget *>();
            QVERIFY(tree);
            const auto rows = tree->findItems(name,Qt::MatchExactly);
            QVERIFY(!rows.isEmpty());
            tree->setCurrentItem(rows.first(),0,QItemSelectionModel::ClearAndSelect);
            QVERIFY(selected.last().at(0).value<RMaterial>().propertiesEqual(library));
            auto *hint = manager->findChild<QLabel *>("materialInspectorSource");
            QVERIFY(hint && hint->text().contains("Local library"));
            RMaterial editedLibrary(library);
            editedLibrary.get(0).add(editedLibrary.get(0).getKey(0),editedLibrary.get(0).getValue(0)+43.0);
            QTRY_VERIFY(session->canMutateDocument(0));
            QVERIFY(QMetaObject::invokeMethod(manager,"onMaterialChanged",Qt::DirectConnection,Q_ARG(RMaterial,editedLibrary)));
            saved.read(libraryPath);
            QVERIFY(saved.propertiesEqual(editedLibrary));
            QVERIFY(session->getModel(0).getLine(0).getMaterial().propertiesEqual(edited));
            QVERIFY(session->getModel(1).getLine(0).getMaterial().propertiesEqual(otherMaterial));
            rows.first()->setCheckState(0,Qt::Checked);
            QVERIFY(session->getModel(0).getLine(0).getMaterial().propertiesEqual(editedLibrary));
            QCOMPARE(session->getModel(0).getLine(0).getMaterial().getID(),editedLibrary.getID());
            QCoreApplication::processEvents();
            QTRY_VERIFY(session->canMutateDocument(0));
            const auto refreshedRows = tree->findItems(name,Qt::MatchExactly);
            QCOMPARE(refreshedRows.size(),1);
            refreshedRows.first()->setCheckState(0,Qt::Unchecked);
            QVERIFY(session->getModel(0).getLine(0).getMaterial().getName().isEmpty());
            QVERIFY(session->getModel(1).getLine(0).getMaterial().propertiesEqual(otherMaterial));
        }
    }

    void verifiedMeshResultRejectsQueuedFileReplacement()
    {
        auto *session = Application::instance()->getSession();
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString path = directory.filePath("accepted.rbm");
        auto original = fixture("Accepted mesh");
        ModelIO::save(original,path,false);
        QFile bytes(path);
        QVERIFY(bytes.open(QIODevice::ReadOnly));
        const QByteArray accepted = bytes.readAll();
        bytes.close();
        const QString hash = QString::fromLatin1(QCryptographicHash::hash(accepted,QCryptographicHash::Sha256).toHex());
        const auto count = session->getNModels();
        const auto run = [](ModelIO *job, bool success) {
            QSignalSpy finished(job,&RJob::finished);
            QSignalSpy failed(job,&RJob::failed);
            RJobManager::getInstance().submit(job);
            QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty() || !failed.isEmpty(),15000);
            QCOMPARE(failed.isEmpty(),success);
        };
        auto *queued = ModelIO::openVerifiedResult(path,directory.path(),hash);
        auto replacement = fixture("Replacement mesh");
        ModelIO::save(replacement,path,false);
        run(queued,false);
        QCOMPARE(session->getNModels(),count);
        QVERIFY(bytes.open(QIODevice::WriteOnly|QIODevice::Truncate));
        QCOMPARE(bytes.write(accepted),accepted.size());
        bytes.close();
        run(ModelIO::openVerifiedResult(path,directory.path(),{}),false);
        QCOMPARE(session->getNModels(),count);
        run(ModelIO::openVerifiedResult(path,directory.path(),hash),true);
        QCOMPARE(session->getNModels(),count + 1);
        const auto &binding = session->getModel(count).getLoadedSourceBinding();
        QVERIFY(binding);
        QCOMPARE(binding->savedArtifactHash,hash);
        QCOMPARE(binding->resolvedSourcePath,path);
    }

    void courseworkStudyKeepsVerifiedSamplesWhenAReplacementFails()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto write = [&](const QString &name, const QByteArray &bytes) {
            QFile file(directory.filePath(name));
            return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
        };
        const QByteArray source = "{}\n";
        QVERIFY(write("verification.json", source));
        const auto hash = QString::fromLatin1(QCryptographicHash::hash(source, QCryptographicHash::Sha256).toHex());
        const QJsonObject view{
            {"title","Verified trajectory"}, {"headers",QJsonArray{"Time","Displacement"}},
            {"units",QJsonArray{"s","m"}}, {"rows",QJsonArray{QJsonArray{0,0},QJsonArray{1,0.125}}},
            {"charts",QJsonArray{QJsonArray{1}}}};
        const QJsonObject package{
            {"schema","range.coursework-results/v1"}, {"kind","nonlinear"},
            {"sources",QJsonObject{{"verification.json",hash}}}, {"views",QJsonArray{view}}};
        const auto input = directory.filePath("study.json");
        QVERIFY(write("study.json", QJsonDocument(package).toJson()));
        CourseworkStudyWidget widget;
        QString error;
        QVERIFY2(widget.openStudy(input, &error), qPrintable(error));
        auto *table = widget.findChild<QTableWidget *>("courseworkSamples");
        QVERIFY(table);
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(1,1)->text(), QString("0.125"));
        QVERIFY(write("verification.json", "changed"));
        QVERIFY(!widget.openStudy(input, &error));
        QVERIFY(error.contains("verification.json"));
        QCOMPARE(table->rowCount(), 2);
        const auto csv = directory.filePath("export.csv");
        QVERIFY2(widget.exportSamples(csv, &error), qPrintable(error));
        QFile exported(csv);
        QVERIFY(exported.open(QIODevice::ReadOnly));
        QVERIFY(exported.readLine().contains(hash.toUtf8()));
        QVERIFY(exported.readAll().endsWith("1,0.125\n"));
    }

    void courseworkCablePreviewKeepsTimeAndCableStateAligned()
    {
        const QString path = qEnvironmentVariable("RANGE_COURSEWORK_CABLE_PREVIEW");
        if (path.isEmpty()) QSKIP("Provide a generated cable-forecasts.json for this integration check");
        QFile input(path);
        QVERIFY(input.open(QIODevice::ReadOnly));
        const QByteArray packageBytes = input.readAll();
        const auto expected = QJsonDocument::fromJson(packageBytes).object().value("views").toArray();
        QCOMPARE(expected.size(), 2);

        CourseworkStudyWidget widget;
        QString error;
        QVERIFY2(widget.openStudy(path, &error), qPrintable(error));
        widget.resize(960,760);
        widget.show();
        auto *views = widget.findChild<QComboBox *>("courseworkView");
        auto *table = widget.findChild<QTableWidget *>("courseworkSamples");
        auto *slider = widget.findChild<QSlider *>();
        QVERIFY(views && table && slider);
        QCOMPARE(views->count(), 2);
        QCOMPARE(table->rowCount(), 51);
        QCOMPARE(table->item(0,12)->text(), QString("1"));
        views->setCurrentIndex(1);
        auto *tabs = widget.findChild<QTabWidget *>();
        QVERIFY(tabs);
        tabs->setCurrentIndex(1);
        slider->setValue(2);
        QCOMPARE(table->currentRow(), 2);
        QCOMPARE(table->item(2,11)->text(), QString("47"));
        QCOMPARE(table->item(2,12)->text(), QString("0"));
        const auto plots = widget.findChildren<SeriesPlotWidget *>();
        QCOMPARE(plots.size(), 3);
        for (const auto *plot : plots)
        {
            QVERIFY(plot->cursor().has_value());
            QCOMPARE(plot->cursor()->ordinal, quint64(2));
            QVERIFY(qFuzzyCompare(plot->dataset().traces.front().points.at(2).x(), 0.47));
        }
        tabs->setCurrentIndex(0);
        QCoreApplication::processEvents();
        for (const auto *plot : plots)
        {
            const auto *canvas = plot->findChild<QWidget *>("seriesPlotCanvas");
            QVERIFY(canvas);
            const auto area = canvas->geometry();
            const auto detail = QString("Plot %1×%2, canvas %3×%4 at %5,%6")
                .arg(plot->width()).arg(plot->height()).arg(area.width()).arg(area.height()).arg(area.x()).arg(area.y());
            QVERIFY2(plot->rect().contains(area), qPrintable(detail));
        }
        const QDir output(QFileInfo(path).absolutePath());
        QVERIFY2(widget.exportSamples(output.filePath("qt-100mm-samples.csv"), &error), qPrintable(error));
        QFile exported(output.filePath("qt-100mm-samples.csv"));
        QVERIFY(exported.open(QIODevice::ReadOnly));
        const auto hash = QCryptographicHash::hash(packageBytes,QCryptographicHash::Sha256).toHex();
        QVERIFY(exported.readLine().contains(hash));
        QVERIFY(exported.readLine().contains("Cable taut"));
        const auto row = expected.at(1).toObject().value("rows").toArray().at(2).toArray();
        const auto samples = exported.readAll().split('\n');
        QCOMPARE(samples.size(), 52);
        const auto values = samples.at(2).split(',');
        QCOMPARE(values.size(), row.size());
        for (qsizetype i = 0; i < row.size(); ++i) QCOMPARE(values[i].toDouble(), row[i].toDouble());
        QVERIFY(widget.grab().save(output.filePath("qt-100mm-shared-cursor.png")));
    }

    void boundaryConditionScopeFollowsSelectionAndNewAssignments()
    {
        auto *application = Application::instance();
        auto *window = application->getMainWindow();
        auto *modelTree = window->findChild<QTreeWidget *>("workspaceModelTree");
        auto *conditionList = window->findChild<BCManagerTree *>();
        auto *conditionEditor = window->findChild<BCTree *>();
        QVERIFY(modelTree && conditionList && conditionEditor);

        auto model = fixture("Boundary condition selection");
        model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        model.setNNodes(3);
        model.setNode(2, RNode(2.0, 0.0, 0.0));
        auto second = model.getElement(0);
        second.setNodeId(0, 1);
        second.setNodeId(1, 2);
        model.setNElements(2);
        model.setElement(1, second);
        model.setNLines(2);
        model.getLine(0).setName("Support span");
        model.getLine(0).add(0);
        model.getLine(1).setName("Loaded span");
        model.getLine(1).add(1);
        application->getSession()->addModel(model);

        QSignalSpy scope(conditionEditor, &BCTree::scopeChanged);
        const auto selection = [modelTree](const QString &name) {
            return modelTree->findItems(name, Qt::MatchExactly | Qt::MatchRecursive);
        };
        const auto support = selection("Support span");
        const auto loaded = selection("Loaded span");
        QVERIFY(support.size() == 1 && loaded.size() == 1);
        modelTree->setCurrentItem(support.first(), 0, QItemSelectionModel::ClearAndSelect);
        const auto displacement = conditionList->findItems(RBoundaryCondition::getName(R_BOUNDARY_CONDITION_DISPLACEMENT), Qt::MatchExactly);
        QCOMPARE(displacement.size(), 1);
        displacement.first()->setCheckState(0, Qt::Checked);
        QVERIFY(!scope.isEmpty());
        QCOMPARE(scope.last().first().toString(), QString("Support span"));

        modelTree->setCurrentItem(loaded.first(), 0, QItemSelectionModel::ClearAndSelect);
        QVERIFY(scope.last().first().toString().isEmpty());
        const auto weight = conditionList->findItems(RBoundaryCondition::getName(R_BOUNDARY_CONDITION_WEIGHT), Qt::MatchExactly);
        QCOMPARE(weight.size(), 1);
        weight.first()->setCheckState(0, Qt::Checked);
        QCOMPARE(conditionList->currentItem(), weight.first());
        QCOMPARE(scope.last().first().toString(), QString("Loaded span"));
    }

    void resultVariableSelectionSurvivesEntityAndDocumentChanges()
    {
        auto *session = Application::instance()->getSession();
        auto *window = Application::instance()->getMainWindow();
        auto *tree = window->findChild<QTreeWidget *>("workspaceModelTree");
        auto *selector = window->findChild<ResultsVariableSelector *>();
        QVERIFY(tree);
        QVERIFY(selector);
        auto first = fixture("First result source");
        first.setNLines(1);
        first.getLine(0).setName("Beam span");
        first.getLine(0).add(0);
        RVariable displacement(R_VARIABLE_DISPLACEMENT, R_VARIABLE_APPLY_NODE);
        displacement.resize(3, first.getNNodes());
        first.addVariable(displacement);
        RVariable stress(R_VARIABLE_STRESS_VON_MISES, R_VARIABLE_APPLY_ELEMENT);
        stress.resize(1, first.getNElements());
        first.addVariable(stress);
        auto second = first;
        second.setName("Second result source");
        session->addModel(first);
        session->addModel(second);
        const auto firstItems = tree->findItems("First result source", Qt::MatchExactly);
        const auto secondItems = tree->findItems("Second result source", Qt::MatchExactly);
        QVERIFY(firstItems.size() == 1 && secondItems.size() == 1);
        auto *firstItem = firstItems.first();
        auto *secondItem = secondItems.first();
        QVERIFY(firstItem->childCount() != 0);
        auto *line = firstItem->child(0)->child(0);
        QVERIFY(line && line->text(0) == "Beam span");
        const auto select = [tree](QTreeWidgetItem *item) {
            tree->setCurrentItem(item, 0, QItemSelectionModel::ClearAndSelect);
        };
        select(firstItem);
        QCOMPARE(session->getSelectedModelIDs(), QList<uint>{0});

        QList<RVariableType> notifications;
        const auto connection = connect(selector, &ResultsVariableSelector::resultsVariableSelected, this,
                [&notifications](RVariableType type) { notifications.append(type); });
        const auto disconnectAtExit = qScopeGuard([connection] { QObject::disconnect(connection); });
        QVERIFY(selector->setCurrentVariableType(R_VARIABLE_STRESS_VON_MISES));
        tree->clearSelection();
        QVERIFY(session->getSelectedModelIDs().isEmpty());
        QCOMPARE(selector->getCurrentVariableType(), R_VARIABLE_NONE);
        select(line);
        QCOMPARE(selector->getCurrentVariableType(), R_VARIABLE_STRESS_VON_MISES);

        notifications.clear();
        session->setResultsChanged(0);
        QCOMPARE(notifications, QList<RVariableType>{R_VARIABLE_STRESS_VON_MISES});

        select(secondItem);
        QCOMPARE(selector->getCurrentVariableType(), R_VARIABLE_DISPLACEMENT);
        select(firstItem);
        QCOMPARE(selector->getCurrentVariableType(), R_VARIABLE_STRESS_VON_MISES);

        auto &current = session->getModel(0);
        current.removeVariable(current.findVariable(R_VARIABLE_STRESS_VON_MISES));
        session->setResultsChanged(0);
        QCOMPARE(selector->getCurrentVariableType(), R_VARIABLE_DISPLACEMENT);
        current.addVariable(stress);
        session->setResultsChanged(0);
        QCOMPARE(selector->getCurrentVariableType(), R_VARIABLE_STRESS_VON_MISES);

        session->removeModel(0);
        const auto remaining = tree->findItems("Second result source", Qt::MatchExactly);
        QCOMPARE(remaining.size(), 1);
        select(remaining.first());
        QCOMPARE(selector->getCurrentVariableType(), R_VARIABLE_DISPLACEMENT);
    }

    void resultFieldSelectionAppliesContourAndMatchingLegendOnce()
    {
        auto *session = Application::instance()->getSession();
        auto *window = Application::instance()->getMainWindow();
        auto *selector = window->findChild<ResultsVariableSelector *>();
        auto *editor = window->findChild<ResultsVariableTree *>();
        QVERIFY(selector); QVERIFY(editor);
        auto model = fixture("Static contour source");
        model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        model.setNLines(1);
        model.getLine(0).add(0);
        RVariable displacement(R_VARIABLE_DISPLACEMENT, R_VARIABLE_APPLY_NODE);
        displacement.resize(3, 2);
        displacement.setValue(0, 1, 0.003);
        displacement.setValue(1, 1, 0.004);
        model.addVariable(displacement);
        RVariable stress(R_VARIABLE_STRESS_VON_MISES, R_VARIABLE_APPLY_NODE);
        stress.resize(1, 2);
        stress.setValue(0, 0, 10.0);
        stress.setValue(0, 1, 30.0);
        model.addVariable(stress);
        model.markResultsCurrent();
        session->addModel(model);
        session->setModelSelected(0, true);
        session->setEntitySelected(0, R_ENTITY_GROUP_LINE, 0, true);
        const auto stamp = session->modelCommandStamp(0);
        const auto physicalFingerprint = [](RModel model) {
            // Compare geometry, analysis inputs and result values independently
            // of the visualization metadata exercised by this test.
            for (uint i = 0; i < model.getNElementGroups(); ++i)
                model.getElementGroupPtr(i)->getData().getVariableData().clear();
            for (uint i = 0; i < model.getNVariables(); ++i)
                model.getVariable(i).getVariableData() = RVariableData();
            return RModelCommandService::stateFingerprint(model);
        };
        const auto inputFingerprint = physicalFingerprint(session->getModel(0));
        QVERIFY(selector->setCurrentVariableType(R_VARIABLE_STRESS_VON_MISES));
        const auto scalarType = [&] {
            const auto &data = session->getModel(0).getLine(0).getData().getVariableData();
            RVariableType active = R_VARIABLE_NONE;
            for (const auto &entry : data)
                if (entry.second & R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR)
                {
                    if (active != R_VARIABLE_NONE) return R_VARIABLE_NONE;
                    active = entry.first;
                }
            return active;
        };
        const auto variable = [&](RVariableType type) -> const RVariable & {
            const auto &current = session->getModel(0);
            return current.getVariable(current.findVariable(type));
        };
        const auto checkbox = [editor](const QString &text) -> QCheckBox * {
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            for (auto *box : editor->findChildren<QCheckBox *>())
                if (box->text() == text) return box;
            return nullptr;
        };
        QCOMPARE(scalarType(), R_VARIABLE_STRESS_VON_MISES);
        QVERIFY(variable(R_VARIABLE_STRESS_VON_MISES).getVariableData().getDisplayValueRange());
        QCOMPARE(variable(R_VARIABLE_STRESS_VON_MISES).getVariableData().getMinDisplayValue(), 10.0);
        QCOMPARE(variable(R_VARIABLE_STRESS_VON_MISES).getVariableData().getMaxDisplayValue(), 30.0);
        QVERIFY(!QImage(variable(R_VARIABLE_STRESS_VON_MISES).getVariableData().getValueRangeName()).isNull());
        auto *summary = qobject_cast<QLabel *>(editor->itemWidget(editor->topLevelItem(0), 0));
        QVERIFY(summary);
        QVERIFY(summary->text().contains(variable(R_VARIABLE_STRESS_VON_MISES).getUnits()));
        auto *legend = checkbox("Display value range");
        QVERIFY(legend); QVERIFY(legend->isChecked());
        legend->setChecked(false);
        QVERIFY(!variable(R_VARIABLE_STRESS_VON_MISES).getVariableData().getDisplayValueRange());
        // Repopulation happens for entity/results notifications too. It must not
        // undo an explicit legend toggle or repeatedly invalidate render lists.
        QSignalSpy changes(session, &Session::displayPropertiesChanged);
        session->setResultsChanged(0);
        session->setResultsChanged(0);
        QVERIFY(!variable(R_VARIABLE_STRESS_VON_MISES).getVariableData().getDisplayValueRange());
        QCOMPARE(changes.count(), 0);
        QVERIFY(selector->setCurrentVariableType(R_VARIABLE_DISPLACEMENT));
        QCOMPARE(scalarType(), R_VARIABLE_DISPLACEMENT);
        QVERIFY(variable(R_VARIABLE_DISPLACEMENT).getVariableData().getDisplayValueRange());
        QVERIFY(!variable(R_VARIABLE_STRESS_VON_MISES).getVariableData().getDisplayValueRange());
        QCOMPARE(variable(R_VARIABLE_DISPLACEMENT).getVariableData().getMinDisplayValue(), 0.0);
        QVERIFY(qAbs(variable(R_VARIABLE_DISPLACEMENT).getVariableData().getMaxDisplayValue() - 0.005) < 1e-15);
        auto *contour = checkbox(REntityGroupData::getVariableDisplayName(R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR));
        QVERIFY(contour); QVERIFY(contour->isChecked());
        contour->setChecked(false);
        QCOMPARE(scalarType(), R_VARIABLE_NONE);
        session->setResultsChanged(0);
        QCOMPARE(scalarType(), R_VARIABLE_NONE);
        contour = checkbox(REntityGroupData::getVariableDisplayName(R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR));
        QVERIFY(contour); contour->setChecked(true);
        QCOMPARE(scalarType(), R_VARIABLE_DISPLACEMENT);
        QVERIFY(selector->setCurrentVariableType(R_VARIABLE_STRESS_VON_MISES));
        QCOMPARE(scalarType(), R_VARIABLE_STRESS_VON_MISES);
        QVERIFY(!variable(R_VARIABLE_STRESS_VON_MISES).getVariableData().getDisplayValueRange());
        QVERIFY(selector->setCurrentVariableType(R_VARIABLE_DISPLACEMENT));
        QCOMPARE(scalarType(), R_VARIABLE_DISPLACEMENT);
        QVERIFY(variable(R_VARIABLE_DISPLACEMENT).getVariableData().getDisplayValueRange());
        QCOMPARE(variable(R_VARIABLE_DISPLACEMENT).getValue(0, 1), 0.003);
        QCOMPARE(variable(R_VARIABLE_DISPLACEMENT).getValue(1, 1), 0.004);
        QCOMPARE(variable(R_VARIABLE_STRESS_VON_MISES).getValue(0, 1), 30.0);
        // The three explicit result notifications simulate publication and
        // advance the runtime revision. Field and display operations do not.
        QCOMPARE(session->modelCommandStamp(0), std::make_pair(stamp.first, stamp.second + 3));
        QCOMPARE(physicalFingerprint(session->getModel(0)), inputFingerprint);
        QVERIFY(!session->getModel(0).hasStaleResults());
        session->getModel(0).setNVariables(0);
        session->setResultsChanged(0);
        QCOMPARE(selector->getCurrentVariableType(), R_VARIABLE_NONE);
        QCOMPARE(editor->topLevelItemCount(), 0);
    }

    void fitDeformationShowsSelectedEntitiesWithoutChangingResults()
    {
        auto *session = Application::instance()->getSession();
        auto model = fixture("Fit display");
        model.setNLines(2);
        model.getLine(1).add(0);
        RVariable displacement(R_VARIABLE_DISPLACEMENT, R_VARIABLE_APPLY_NODE);
        displacement.resize(3, 2);
        displacement.setValue(0, 1, 0.006);
        displacement.setValue(2, 1, -0.008);
        model.addVariable(displacement);
        model.setNVectorFields(1);
        model.getVectorField(0).setVariableType(R_VARIABLE_DISPLACEMENT);
        model.getLine(0).getData().getVariableData()[R_VARIABLE_DISPLACEMENT] = R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR;
        model.getLine(1).getData().getVariableData()[R_VARIABLE_STRESS] = R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR;
        model.markResultsCurrent();
        session->addModel(model);
        session->addModel(fixture("Other source"));
        session->setModelSelected(1, false);
        session->setModelSelected(0, true);
        session->setEntitySelected(0, R_ENTITY_GROUP_LINE, 0, true);
        session->setEntitySelected(0, R_ENTITY_GROUP_LINE, 1, true);
        QVERIFY(!session->getModelCommandHost()->query(0).value("modelId").toString().isEmpty());
        const auto stamp = session->modelCommandStamp(0);
        ResultsVariableTree tree;
        tree.onResultsVariableSelected(R_VARIABLE_DISPLACEMENT);
        auto *fit = tree.findChild<QPushButton *>("fitResultDeformation");
        QVERIFY(fit);
        QSignalSpy displayChanges(session, &Session::displayPropertiesChanged);
        fit->click();
        QVERIFY(QMetaObject::invokeMethod(&tree, "onRangeMaxValueChanged", Qt::DirectConnection, Q_ARG(double, 0.02)));
        QVERIFY(QMetaObject::invokeMethod(&tree, "onRangeDisplayStateChanged", Qt::DirectConnection, Q_ARG(Qt::CheckState, Qt::Checked)));
        const auto &result = session->getModel(0);
        const auto &actual = result.getVariable(result.findVariable(R_VARIABLE_DISPLACEMENT));
        QCOMPARE(actual.getVariableData().getScale(), 10.0);
        QCOMPARE(actual.getValue(0, 1), 0.006);
        QCOMPARE(actual.getValue(2, 1), -0.008);
        QVERIFY(!result.hasStaleResults());
        QVERIFY(!result.hasUnverifiedResults());
        QVERIFY(!session->getModelCommandHost()->query(0).value("modelId").toString().isEmpty());
        QCOMPARE(session->modelCommandStamp(0), stamp);
        const auto &first = result.getLine(0).getData().getVariableData();
        const auto &second = result.getLine(1).getData().getVariableData();
        QVERIFY(first.at(R_VARIABLE_DISPLACEMENT) & R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR);
        QVERIFY(first.at(R_VARIABLE_DISPLACEMENT) & R_ENTITY_GROUP_VARIABLE_DISPLAY_DISPLACEMENT);
        QVERIFY(second.at(R_VARIABLE_STRESS) & R_ENTITY_GROUP_VARIABLE_DISPLAY_SCALAR);
        QVERIFY(second.at(R_VARIABLE_DISPLACEMENT) & R_ENTITY_GROUP_VARIABLE_DISPLAY_DISPLACEMENT);
        QCOMPARE(session->getModel(1).getNVariables(), 0u);
        bool refreshedDerivedField = false;
        for (const auto &event : displayChanges)
            if (event[0].toUInt() == 0 && event[1].value<REntityGroupType>() == R_ENTITY_GROUP_VECTOR_FIELD)
                refreshedDerivedField = true;
        QVERIFY(refreshedDerivedField);
    }

    void staticDeformationPlaysAndPausesWithoutLoadingAnotherRecord()
    {
        auto *application = Application::instance();
        auto *session = application->getSession();
        auto *window = application->getMainWindow();
        auto model = fixture("Static animation source");
        model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        model.setNLines(1);
        model.getLine(0).add(0);
        RVariable displacement(R_VARIABLE_DISPLACEMENT, R_VARIABLE_APPLY_NODE);
        displacement.resize(3, 2);
        displacement.setValue(1, 1, 0.05);
        displacement.getVariableData().setScale(5);
        model.addVariable(displacement);
        model.markResultsCurrent();
        session->addModel(model);
        session->setModelSelected(0, true);
        auto *results = window->findChild<QToolButton *>("workspaceResults");
        auto *animation = window->findChild<QToolButton *>("workspaceAnimation");
        auto *selector = window->findChild<ModelRecordsSelector *>();
        QVERIFY(results && animation && selector);
        const bool visible = window->isVisible();
        const auto restore = qScopeGuard([&] {
            results->click();
            if (!visible) window->hide();
        });
        window->show();
        results->click();
        animation->click();
        auto *play = selector->findChild<QAction *>("modalPhasePlay");
        auto *phase = selector->findChild<QSlider *>("modalPhaseSlider");
        QVERIFY(play && phase);
        QTRY_VERIFY(phase->isVisible());
        QCOMPARE(play->text(), ModelRecordsSelector::tr("Play deformation"));
        const auto stamp = session->modelCommandStamp(0);
        QSignalSpy loads(selector, &ModelRecordsSelector::recordFinished);
        QSignalSpy phaseChanges(phase, &QSlider::valueChanged);
        play->trigger();
        QTRY_VERIFY(phaseChanges.count() >= 2);
        QCOMPARE(play->text(), ModelRecordsSelector::tr("Pause deformation"));
        play->trigger();
        const int paused = phase->value();
        QTest::qWait(150);
        QCOMPARE(phase->value(), paused);
        QCOMPARE(loads.count(), 0);
        QCOMPARE(session->modelCommandStamp(0), stamp);
        const auto &result = session->getModel(0).getVariable(0);
        QCOMPARE(result.getValue(1, 1), 0.05);
        QCOMPARE(result.getVariableData().getScale(), 5.0);
    }

    void recordTimelineSeeksSparseFramesAndShowsPhysicalTime()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QString source = directory.filePath("transient.rbm");
        auto model = fixture("Sparse transient frames");
        model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        auto &time = model.getTimeSolver();
        time.setEnabled(true);
        time.setTimes({0.0, 0.25, 0.5, 0.75});
        time.setCurrentTimeStep(3);
        time.setComputedTime(0.8);
        model.write(source, true);
        time.setCurrentTimeStep(0);
        time.setComputedTime(0.0);
        model.write(source, true);
        const QString lastFile = RFileUtils::getFileNameWithTimeStep(source, 4);
        QVERIFY(QFileInfo::exists(lastFile));

        auto *session = Application::instance()->getSession();
        session->readModels({source});
        QTRY_COMPARE_WITH_TIMEOUT(session->getNModels(), 1u, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!ModelCommandHost::isBusy(), 15000);
        session->setModelSelected(0, true);

        ModelRecordsSelector selector;
        auto *tree = selector.findChild<ModelRecordsTree *>();
        auto *slider = selector.findChild<QSlider *>("resultFrameSlider");
        auto *status = selector.findChild<QLabel *>("resultFrameStatus");
        auto *speed = selector.findChild<QComboBox *>("resultPlaybackSpeed");
        auto *play = selector.findChild<QAction *>("resultPlaybackToggle");
        auto *record = selector.findChild<QAction *>("resultVideoRecord");
        QVERIFY(tree && slider && status && speed && play && record);
        QCOMPARE(tree->getRecordNumbers(0), (QList<uint>{1u, 4u}));
        QVERIFY(slider->isEnabled());
        QVERIFY(!slider->hasTracking());
        QCOMPARE(slider->maximum(), 1);
        QCOMPARE(slider->value(), 0);
        QCOMPARE(speed->currentData().toInt(), 1000);
        speed->setCurrentIndex(speed->findData(200));
        QCOMPARE(speed->currentData().toInt(), 200);

        QSignalSpy selected(tree, &ModelRecordsTree::recordMarked);
        slider->setValue(1);
        QCOMPARE(selected.count(), 1);
        QCOMPARE(selected.first().at(1).toString(), lastFile);
        QVERIFY(!play->isEnabled());
        QVERIFY(!record->isEnabled());
        QVERIFY(status->text().contains(ModelRecordsSelector::tr(" · Loading")));
        play->trigger();
        record->trigger();
        QCOMPARE(selected.count(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(slider->isEnabled(), 15000);
        QVERIFY(play->isEnabled());
        QVERIFY(record->isEnabled());
        QCOMPARE(session->getModel(0).getTimeSolver().getCurrentTimeStep(), 3u);
        QVERIFY(status->text().contains(ModelRecordsSelector::tr("Frame %1 / %2 · Record %3").arg(2).arg(2).arg(4)));
        QVERIFY(status->text().contains(ModelRecordsSelector::tr(" · Time %1 s").arg(QLocale().toString(0.8, 'g', 9))));

        slider->setValue(0);
        QTRY_VERIFY_WITH_TIMEOUT(slider->isEnabled(), 15000);
        QCOMPARE(session->getModel(0).getTimeSolver().getCurrentTimeStep(), 0u);
        QVERIFY(status->text().contains(ModelRecordsSelector::tr("Frame %1 / %2 · Record %3").arg(1).arg(2).arg(1)));
        QVERIFY(status->text().contains(ModelRecordsSelector::tr(" · Time %1 s").arg(QLocale().toString(0.0, 'g', 9))));

        // The stale tree row can outlive a removed record. Do not report that
        // frame's physical time when its load is rejected.
        QSignalSpy failed(&RJobManager::getInstance(), &RJobManager::jobFailed);
        QVERIFY(QFile::remove(lastFile));
        slider->setValue(1);
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!ModelCommandHost::isBusy(), 15000);
        QCOMPARE(session->getModel(0).getTimeSolver().getCurrentTimeStep(), 0u);
        QVERIFY(status->text().contains(ModelRecordsSelector::tr(" · Load failed")));
        QVERIFY(!status->text().contains(ModelRecordsSelector::tr(" · Time %1 s").arg(QLocale().toString(0.8, 'g', 9))));

        session->addModel(fixture("Other model"));
        session->setModelSelected(1, true);
        QVERIFY(!slider->isEnabled());
    }

    void recordVideoWaitsForEachRenderedAndSavedFrame()
    {
        auto *session = Application::instance()->getSession();
        auto *window = Application::instance()->getMainWindow();
        for (uint id = 0; id < 2; ++id)
        {
            auto model = fixture(QStringLiteral("record-frame-%1").arg(id));
            model.setFileName(QUuid::createUuid().toString(QUuid::WithoutBraces) + ".rbm");
            session->addModel(model);
        }
        QMap<uint, GLWidget *> views;
        for (auto *subWindow : window->findChildren<SubWindow *>())
        {
            // This ordering test supplies the image writer explicitly; the
            // separate installed test exercises the actual OpenGL framebuffer.
            QObject::disconnect(session, nullptr, subWindow, nullptr);
            views.insert(subWindow->getModelID(), subWindow->getGlWidget());
        }
        QCOMPARE(views.size(), 2);
        QStringList files;
        for (uint id = 0; id < 2; ++id)
        {
            const auto path = session->getModel(id).buildScreenShotFileName();
            QVERIFY(QDir().mkpath(QFileInfo(path).absolutePath()));
            QImage stale(2, 2, QImage::Format_RGB32); stale.fill(Qt::black);
            QVERIFY(stale.save(path));
            files.append(path);
        }
        RecordingSelectorFixture selector;
        QSignalSpy completed(&selector, &ModelRecordsSelector::recordFinished);
        QSignalSpy captures(session, &Session::takeScreenShot);
        const auto writer = QObject::connect(session, &Session::takeScreenShot, &selector,
            [](uint modelID, const QString &path) {
                QImage image(2, 2, QImage::Format_RGB32);
                image.fill(modelID == 0 ? Qt::red : Qt::blue);
                image.save(path);
            });
        selector.arm(2);
        selector.loaded(0); selector.loaded(1);
        QCOMPARE(captures.count(), 0);
        QCOMPARE(completed.count(), 0);
        QVERIFY(!QFileInfo::exists(files.at(0)));
        QVERIFY(!QFileInfo::exists(files.at(1)));
        QVERIFY(QMetaObject::invokeMethod(views.value(0), "frameSwapped", Qt::DirectConnection));
        QCOMPARE(captures.count(), 1);
        QCOMPARE(completed.count(), 0);
        QCOMPARE(selector.pending(), 1u);
        QCOMPARE(QImage(files.at(0)).pixelColor(0, 0), QColor(Qt::red));
        QVERIFY(QMetaObject::invokeMethod(views.value(1), "frameSwapped", Qt::DirectConnection));
        QCOMPARE(captures.count(), 2);
        QCOMPARE(completed.count(), 1);
        QCOMPARE(selector.pending(), 0u);
        QCOMPARE(QImage(files.at(1)).pixelColor(0, 0), QColor(Qt::blue));
        selector.cancel(); // Invalidate the queued advance before processing events.
        QCoreApplication::processEvents();
        QCOMPARE(completed.count(), 1);
        QObject::disconnect(writer);
    }

    void recordVideoTimeoutCannotAdvanceOrUseStaleFrame()
    {
        auto *session = Application::instance()->getSession();
        auto model = fixture("record-timeout");
        model.setFileName(QUuid::createUuid().toString(QUuid::WithoutBraces) + ".rbm");
        session->addModel(model);
        auto *view = Application::instance()->getMainWindow()->findChild<GLWidget *>();
        QVERIFY(view);
        const QString screenshot = session->getModel(0).buildScreenShotFileName();
        QImage stale(2, 2, QImage::Format_RGB32);
        stale.fill(Qt::black);
        QVERIFY(stale.save(screenshot));
        RecordingSelectorFixture selector;
        QSignalSpy completed(&selector, &ModelRecordsSelector::recordFinished);
        QSignalSpy captures(session, &Session::takeScreenShot);
        selector.arm(1); selector.loaded(0);
        QVERIFY(!QFileInfo::exists(screenshot));
        auto *timeout = selector.findChild<QTimer *>("recordFrameTimeout");
        QVERIFY(timeout);
        QVERIFY(QMetaObject::invokeMethod(timeout, "timeout", Qt::DirectConnection));
        QVERIFY(!selector.recording());
        QCOMPARE(selector.pending(), 0u);
        QVERIFY(QMetaObject::invokeMethod(view, "frameSwapped", Qt::DirectConnection));
        QCOMPARE(captures.count(), 0);
        QCOMPARE(completed.count(), 0);
    }

    void recordVideoSaveFailureStopsBeforeAdvance()
    {
        auto *session = Application::instance()->getSession();
        auto model = fixture("record-save-failure");
        model.setFileName(QUuid::createUuid().toString(QUuid::WithoutBraces) + ".rbm");
        session->addModel(model);
        GLWidget *view = nullptr;
        for (auto *subWindow : Application::instance()->getMainWindow()->findChildren<SubWindow *>())
        {
            QObject::disconnect(session, nullptr, subWindow, nullptr);
            view = subWindow->getGlWidget();
        }
        QVERIFY(view);
        const QString screenshot = session->getModel(0).buildScreenShotFileName();
        QImage stale(2, 2, QImage::Format_RGB32);
        stale.fill(Qt::black);
        QVERIFY(stale.save(screenshot));
        RecordingSelectorFixture selector;
        QSignalSpy completed(&selector, &ModelRecordsSelector::recordFinished);
        QSignalSpy captures(session, &Session::takeScreenShot);
        selector.arm(1); selector.loaded(0);
        QVERIFY(QMetaObject::invokeMethod(view, "frameSwapped", Qt::DirectConnection));
        QCOMPARE(captures.count(), 1);
        QCOMPARE(completed.count(), 0);
        QVERIFY(!selector.recording());
        QCOMPARE(selector.pending(), 0u);
        QVERIFY(!QFileInfo::exists(screenshot));
    }

    void inspectSavedVideoDisplacements()
    {
        const QString directory = qEnvironmentVariable("RANGE_VIDEO_FIXTURE_DIR");
        const QString outputPath = qEnvironmentVariable("RANGE_VIDEO_DISPLACEMENT_RECEIPT");
    if (directory.isEmpty() || outputPath.isEmpty())
        QSKIP("external saved-video displacement fixture pair is not configured");
        QVERIFY(!directory.isEmpty());
        QVERIFY(!outputPath.isEmpty());
        QJsonArray frames;
        QStringList physicalIds;
        for (uint record = 1; record <= 20; ++record)
        {
            Model model;
            const QString fileName = QDir(directory).filePath(
                QStringLiteral("trusted-candidate-%1.rbm").arg(record, 5, 10, QLatin1Char('0')));
            model.read(fileName);
            QCOMPARE(model.getNNodes(), 5u);
            QJsonArray nodes;
            uint displacementPosition = RConstants::eod;
            for (uint variable = 0; variable < model.getNVariables(); ++variable)
                if (model.getVariable(variable).getType() == R_VARIABLE_DISPLACEMENT)
                    displacementPosition = variable;
            QVERIFY(displacementPosition != RConstants::eod);
            const RVariable &displacement = model.getVariable(displacementPosition);
            QCOMPARE(displacement.getNVectors(), 3u);
            QCOMPARE(displacement.getNValues(), model.getNNodes());
            for (uint node = 0; node < model.getNNodes(); ++node)
            {
                const RNode &geometry = model.getNode(node);
                QCOMPARE(geometry.getPhysicalId(), node + 1);
                if (record == 1) physicalIds.append(QString::number(geometry.getPhysicalId()));
                RRVector value = displacement.getValueVector(node);
                QCOMPARE(value.size(), uint(3));
                nodes.append(QJsonObject{{QStringLiteral("physicalNodeId"), int(geometry.getPhysicalId())},
                    {QStringLiteral("x"), geometry.getX()}, {QStringLiteral("y"), geometry.getY()},
                    {QStringLiteral("z"), geometry.getZ()}, {QStringLiteral("ux"), value[0]},
                    {QStringLiteral("uy"), value[1]}, {QStringLiteral("uz"), value[2]}});
            }
            frames.append(QJsonObject{{QStringLiteral("recordNo"), int(record)},
                {QStringLiteral("variableType"), QStringLiteral("var-displacement")},
                {QStringLiteral("nodes"), nodes}});
        }
        QCOMPARE(physicalIds, QStringList({"1", "2", "3", "4", "5"}));
        const QByteArray bytes = QJsonDocument(QJsonObject{{QStringLiteral("schema"),
            QStringLiteral("range.stage8.saved-video-displacements/v1")},
            {QStringLiteral("source"), directory}, {QStringLiteral("frames"), frames}})
            .toJson(QJsonDocument::Indented);
        QSaveFile file(outputPath);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
        QVERIFY(file.commit());
    }

    void missingApplicationLogDirectoryDoesNotReenterLogger()
    {
        if (!qEnvironmentVariableIsSet("RANGE_TEST_MISSING_LOG_DIRECTORY_CHILD"))
        {
            QProcess child;
            QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
            environment.remove("RANGE_APPLICATION_PROFILE_DIR");
            environment.insert("RANGE_TEST_MISSING_LOG_DIRECTORY_CHILD", "1");
            child.setProcessEnvironment(environment);
            child.start(QCoreApplication::applicationFilePath(),
                        {QStringLiteral("missingApplicationLogDirectoryDoesNotReenterLogger"),
                         QStringLiteral("-silent")});
            QVERIFY(child.waitForStarted(5000));
            const bool finished = child.waitForFinished(30000);
            if (!finished)
            {
                child.kill();
                child.waitForFinished(5000);
            }
            const QByteArray diagnostic = child.readAllStandardOutput() + child.readAllStandardError();
            QVERIFY2(finished, "Isolated missing-log-directory child timed out (possible logger reentry)");
            QCOMPARE(child.exitStatus(), QProcess::NormalExit);
            QVERIFY2(child.exitCode() == 0, diagnostic.constData());
            return;
        }

        // main() gives this child its own temporary QSettings/test-runtime tree.
        auto *central = Application::instance()->getMainWindow()->findChild<CentralTabWidget *>();
        QVERIFY(central);
        auto *output = central->findChild<RTextBrowser *>("applicationOutputBrowser");
        QVERIFY(output);
        const QString configuredLog = Application::instance()->getApplicationSettings()->getLogFileName();
        const QString configuredDirectory = QFileInfo(configuredLog).absolutePath();
        const QSettings settings;
        const QString settingsRoot = QFileInfo(settings.fileName()).absolutePath();
        QCOMPARE(QDir::cleanPath(configuredDirectory),
                 QDir::cleanPath(QDir(settingsRoot).filePath("test-runtime/log")));
        const QString movedDirectory = configuredDirectory + "-moved";
        QVERIFY(!QFileInfo::exists(movedDirectory));
        auto &logger = RLogger::getInstance();
        struct RestoreLogger {
            RLogger &logger;
            QString file;
            RLogLevelMask level;
            bool halted;
            ~RestoreLogger() {
                logger.setFile(file);
                logger.setLevel(level);
                logger.setHalted(halted);
            }
        } restore{logger, logger.getFile(), logger.getLevel(), logger.getHalted()};
        logger.setFile(configuredLog);
        logger.setLevel(R_LOG_LEVEL_DETAIL);
        logger.setHalted(false);
        logger.print(QStringLiteral("original-file-line-before-directory-move\n"));
        // Close before moving, so this test does not depend on Windows file
        // share-delete behavior. Reopen the same physical file at its new path.
        logger.setFile(QString());
        QVERIFY(QDir().rename(configuredDirectory, movedDirectory));
        const QString movedLog = movedDirectory + QDir::separator() + QFileInfo(configuredLog).fileName();
        logger.setFile(movedLog);
        QElapsedTimer timer;
        timer.start();
        logger.print(QStringLiteral("next-gui-message-after-directory-move\n"));
        QVERIFY(timer.elapsed() < 1000);
        QVERIFY(!QFileInfo::exists(configuredDirectory));
        QVERIFY(output->toPlainText().contains("next-gui-message-after-directory-move"));
        logger.setFile(restore.file);
        QFile file(movedLog);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray fullLog = file.readAll();
        QVERIFY(fullLog.contains("original-file-line-before-directory-move"));
        QVERIFY(fullLog.contains("next-gui-message-after-directory-move"));
    }

    void liveOutputKeepsBoundedRecentDiagnostics()
    {
        auto *central = Application::instance()->getMainWindow()->findChild<CentralTabWidget *>();
        QVERIFY(central);
        auto *output = central->findChild<RTextBrowser *>("processOutputBrowser");
        QVERIFY(output);
        output->clear();
        QVERIFY(!output->document()->isUndoRedoEnabled());
        int peakCharacters = 0;
        int peakBlocks = 0;
        const auto connection = connect(output->document(), &QTextDocument::contentsChanged, output, [&] {
            peakCharacters = qMax(peakCharacters, output->document()->characterCount());
            peakBlocks = qMax(peakBlocks, output->document()->blockCount());
        });
        // Disconnect even when a QtTest assertion returns early.
        struct DisconnectOnExit {
            QMetaObject::Connection connection;
            ~DisconnectOnExit() { QObject::disconnect(connection); }
        } disconnectOnExit{connection};
        auto &manager = SolverManager::getInstance();
        QSignalSpy stdoutSpy(&manager, &SolverManager::readyReadStandardOutput);
        QSignalSpy stderrSpy(&manager, &SolverManager::readyReadStandardError);
        const QString padding(144, QLatin1Char('x'));
        for (int index = 0; index < 2400; ++index)
        {
            manager.readyReadStandardOutput(QString("stdout-%1 %2\n").arg(index).arg(padding));
            if (index % 8 == 0)
                manager.readyReadStandardError(QString("stderr-%1\n").arg(index));
        }
        QCOMPARE(stdoutSpy.count(), 2400);
        QCOMPARE(stderrSpy.count(), 300);
        QVERIFY(output->toPlainText().contains("stdout-2399"));
        QVERIFY(!output->toPlainText().contains("stdout-0 "));
        QCOMPARE(stdoutSpy.first().first().toString(), QString("stdout-0 %1\n").arg(padding));

        QString huge(2 * 1024 * 1024, QLatin1Char('x'));
        huge += "newest-huge-line";
        const qsizetype cutoff = huge.size() - (256 * 1024 - 1);
        huge[cutoff - 1] = QChar(0xd83d);
        huge[cutoff] = QChar(0xde00);
        manager.readyReadStandardOutput(huge);
        QVERIFY(output->toPlainText().endsWith("newest-huge-line"));
        QVERIFY(!output->toPlainText().front().isLowSurrogate());
        QCOMPARE(stdoutSpy.last().first().toString(), huge);

        // Also cover a surrogate pair straddling the old-document trim point.
        output->clear();
        QString existing = QString(QChar(0xd83d)) + QChar(0xde00);
        existing += QString(256 * 1024 - 3, QLatin1Char('x'));
        manager.readyReadStandardOutput(existing);
        manager.readyReadStandardOutput("x");
        QVERIFY(!output->toPlainText().front().isLowSurrogate());

        // Exercise every paragraph separator interpreted by QTextCursor, CRLF
        // pairs, and a huge multi-line chunk. Record every observable document
        // mutation as well as the final state.
        QString manyLines;
        manyLines.reserve(400000);
        for (int index = 0; index < 30000; ++index)
            manyLines += QString("line-%1\r\n").arg(index);
        manyLines += QChar::ParagraphSeparator;
        manyLines += QChar(0xfdd0);
        manyLines += QChar(0xfdd1);
        manyLines += "newest-many-lines";
        manager.readyReadStandardOutput(manyLines);
        QVERIFY(output->toPlainText().endsWith("newest-many-lines"));

        manager.readyReadStandardError("final-error-diagnostic");
        QTextCursor error = output->document()->find("final-error-diagnostic");
        QVERIFY(!error.isNull());
        QCOMPARE(error.charFormat().foreground().color(), QColor(255, 255, 255));
        QCOMPARE(error.charFormat().background().color(), QColor(170, 0, 0));
        QCOMPARE(output->verticalScrollBar()->value(), output->verticalScrollBar()->maximum());
        manager.readyReadStandardOutput(" final-normal-diagnostic");
        QTextCursor normal = output->document()->find("final-normal-diagnostic");
        QCOMPARE(normal.charFormat().foreground().color(), QApplication::palette().text().color());
        QCOMPARE(normal.charFormat().background().color(), QApplication::palette().base().color());
        QVERIFY(output->toPlainText().endsWith("final-error-diagnostic final-normal-diagnostic"));
        QVERIFY(peakCharacters <= 256 * 1024);
        QVERIFY(peakBlocks <= 2000);
        QVERIFY(output->toolTip().contains("Recent output only"));
    }

    void checkAndSolveOpensJobMonitorOnlyAfterAcceptance()
    {
        auto *application = Application::instance();
        auto *session = application->getSession();
        auto *window = application->getMainWindow();
        auto *settings = application->getApplicationSettings();
        auto &manager = SolverManager::getInstance();
        QTRY_VERIFY_WITH_TIMEOUT(!ModelCommandHost::isBusy(), 15000);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
#ifdef RANGE_WORKFLOW_SOURCE_ROOT
        const QString source = QDir(QStringLiteral(RANGE_WORKFLOW_SOURCE_ROOT))
            .filePath("fea-solver/examples/stage9/stage9_truss4.ram");
#else
        QFAIL("The checkout-local stage9 fixture path is required.");
        const QString source;
#endif
        const QString input = directory.filePath("monitor-source.ram");
        QVERIFY2(QFile::copy(source, input), qPrintable(source));
        Model model;
        ModelIO::open(model, input);
        // Match the existing native-job tiny-truss fixture: its external
        // controller is a CLI benchmark setting, outside this GUI submission.
        model.getProblemSetup().setStructuralControlSetup(RStructuralControlSetup());
        model.getProblemSetup().getStructuralDynamicsSetup().setEnabled(false);
        model.getProblemSetup().setRestart(false);
        model.getTimeSolver().setEnabled(false);
        QVERIFY(model.getNLines() > 0);
        for (uint index = 0; index < model.getNPoints(); ++index)
            model.getPoint(index).setMaterial(model.getLine(0).getMaterial());
        ModelIO::save(model, input, false);
        const QString previousSolver = settings->getSolverPath();
        const QByteArray previousLogMode = qgetenv("RANGE_TEST_TRUSTED_FAILURE_LOG_MODE");
        const bool wasVisible = window->isVisible();
        const QByteArray previousGeometry = window->saveGeometry();
        const QByteArray previousLayout = window->saveState();
        auto *workflow = window->findChild<WorkflowWidget *>("workflowWidget");
        QVERIFY(workflow);
        auto *pages = workflow->findChild<QTabWidget *>("workflowPages");
        QVERIFY(pages);
        QPointer<QWidget> previousPage = pages->currentWidget();
        const auto restore = qScopeGuard([&] {
            settings->setSolverPath(previousSolver);
            if (previousLogMode.isNull()) qunsetenv("RANGE_TEST_TRUSTED_FAILURE_LOG_MODE");
            else qputenv("RANGE_TEST_TRUSTED_FAILURE_LOG_MODE", previousLogMode);
            for (auto *dialog : window->findChildren<QDialog *>("solverMonitorDialog")) dialog->close();
            if (previousPage) pages->setCurrentWidget(previousPage);
            window->restoreState(previousLayout);
            window->restoreGeometry(previousGeometry);
            // cleanup() waits for jobs to stop, then clears the Session, including
            // this selected fixture model, on success and on assertion failure.
            if (!wasVisible) window->hide();
        });
        // main() handles --file= before QApplication and writes a real log,
        // advertising the same transport capability as a native solver.
        settings->setSolverPath(QCoreApplication::applicationFilePath());
        qputenv("RANGE_TEST_TRUSTED_FAILURE_LOG_MODE", "monitor-pause");
        session->addModel(model);
        const uint modelID = session->getNModels() - 1;
        session->setModelSelected(modelID, true);
        const auto validation = manager.validateRun(modelID);
        QVERIFY2(validation.value("valid").toBool(), QJsonDocument(validation).toJson().constData());
        window->resize(1440, 1000);
        window->show();
        auto *solve = window->findChild<QToolButton *>("workspaceSolve");
        QVERIFY(solve);
        QTRY_VERIFY(solve->isEnabled());
        const int jobsBefore = manager.jobsQuery(0, 200).value("jobs").toArray().size();
        bool accept = false;
        int answered = 0;
        QString unexpectedDialog;
        QElapsedTimer wait;
        QTimer answer;
        answer.setInterval(10);
        connect(&answer, &QTimer::timeout, this, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto *start = qobject_cast<SolverStartDialog *>(dialog);
            if (!start || wait.elapsed() > 10000)
            {
                unexpectedDialog = dialog->windowTitle();
                dialog->reject();
                return;
            }
            auto *buttons = start->findChild<QDialogButtonBox *>();
            if (!buttons) return;
            for (auto *button : buttons->buttons())
                if ((!accept && buttons->standardButton(button) == QDialogButtonBox::Cancel)
                    || (accept && buttons->buttonRole(button) == QDialogButtonBox::AcceptRole))
                {
                    ++answered;
                    QTest::mouseClick(button, Qt::LeftButton);
                    return;
                }
        });
        wait.start(); answer.start();
        QTest::mouseClick(solve, Qt::LeftButton);
        answer.stop();
        QCOMPARE(unexpectedDialog, QString());
        QCOMPARE(answered, 1);
        QCOMPARE(manager.jobsQuery(0, 200).value("jobs").toArray().size(), jobsBefore);
        QVERIFY(!window->findChild<QDialog *>("solverMonitorDialog"));

        accept = true;
        wait.restart(); answer.start();
        QTest::mouseClick(solve, Qt::LeftButton);
        answer.stop();
        QCOMPARE(unexpectedDialog, QString());
        QCOMPARE(answered, 2);
        QPointer<QDialog> monitor = window->findChild<QDialog *>("solverMonitorDialog");
        QVERIFY(monitor);
        QVERIFY(monitor->isVisible());
        QVERIFY(!monitor->isModal());
        QCOMPARE(monitor->windowModality(), Qt::NonModal);
        QVERIFY(!QApplication::activeModalWidget());
        auto *status = monitor->findChild<QLabel *>("solverMonitorStatus");
        auto *log = monitor->findChild<QPlainTextEdit *>("solverMonitorLog");
        QVERIFY(status); QVERIFY(log);
        const auto jobs = manager.jobsQuery(0, 200).value("jobs").toArray();
        QCOMPARE(jobs.size(), jobsBefore + 1);
        QString jobId;
        const QString documentId = session->modelCommandStamp(modelID).first;
        for (const auto &value : jobs)
        {
            const auto job = value.toObject();
            if (job.value("sourceRuntimeStamp").toObject().value("documentId").toString() == documentId)
                jobId = job.value("jobId").toString();
        }
        QVERIFY(!jobId.isEmpty());
        // The controlled solver remains quiet for 3.5 seconds. Its clock must
        // advance even when no process output or lifecycle update arrives.
        QTRY_VERIFY_WITH_TIMEOUT(status->text().contains("Running"), 10000);
        const auto elapsedText = [status] {
            return status->text().section("Elapsed ", 1).section(QChar(0x00b7), 0, 0).trimmed();
        };
        const QString initialElapsed = elapsedText();
        QVERIFY(!initialElapsed.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(elapsedText() != initialElapsed, 2500);
        QCOMPARE(manager.jobQuery(jobId).value("state").toString(), QString("running"));
        QVERIFY(log->toPlainText().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(manager.jobQuery(jobId).value("state").toString(), QString("failed"), 15000);
        QTRY_VERIFY_WITH_TIMEOUT(status->text().contains("Failed", Qt::CaseInsensitive), 5000);
        const QString message = manager.jobQuery(jobId).value("message").toString();
        QVERIFY(!message.isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(status->text().contains(message), 5000);
        QVERIFY(status->text().contains("23"));
        QTRY_VERIFY_WITH_TIMEOUT(log->toPlainText().contains("TRUSTED_FAILURE_LOG_SENTINEL"), 5000);
        const QString terminalStatus = status->text();
        const QString unrelated = QStringLiteral("UNRELATED_GLOBAL_SOLVER_OUTPUT_SENTINEL");
        manager.readyReadStandardOutput(unrelated);
        manager.jobStarted();
        manager.jobFinished();
        QTest::qWait(1200); // Cross the monitor refresh interval after terminal state.
        QCOMPARE(status->text(), terminalStatus);
        QVERIFY(!log->toPlainText().contains(unrelated));
        monitor->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);

        auto *choice = workflow->findChild<QComboBox *>("nativeResultJobChoice");
        auto *reopen = workflow->findChild<QPushButton *>("nativeJobMonitor");
        QVERIFY(choice); QVERIFY(reopen);
        QToolButton *jobsButton = nullptr;
        for (auto *button : window->findChildren<QToolButton *>())
            if (button->text() == "Jobs" && button->isVisible()) jobsButton = button;
        QVERIFY(jobsButton);
        QTest::mouseClick(jobsButton, Qt::LeftButton);
        // The Study shortcut exposes the dock and Document FE output page;
        // hidden workflow widgets deliberately do not refresh their job list.
        QTRY_VERIFY(workflow->isVisible());
        QCOMPARE(pages->currentWidget(), reopen->parentWidget());
        QTRY_VERIFY_WITH_TIMEOUT(choice->findData(jobId) >= 0, 5000);
        choice->setCurrentIndex(choice->findData(jobId));
        QTRY_VERIFY(reopen->isEnabled());
        QTest::mouseClick(reopen, Qt::LeftButton);
        QTRY_VERIFY(window->findChild<QDialog *>("solverMonitorDialog")
            && window->findChild<QDialog *>("solverMonitorDialog")->isVisible());
        auto *reopened = window->findChild<QDialog *>("solverMonitorDialog");
        auto *reopenedStatus = reopened->findChild<QLabel *>("solverMonitorStatus");
        auto *reopenedLog = reopened->findChild<QPlainTextEdit *>("solverMonitorLog");
        QVERIFY(reopenedStatus); QVERIFY(reopenedLog);
        QTRY_VERIFY(reopenedStatus->text().contains(message));
        QTRY_VERIFY(reopenedLog->toPlainText().contains("TRUSTED_FAILURE_LOG_SENTINEL"));
    }

    void solverOutputAlertsPreserveSelectedView()
    {
        auto *central = Application::instance()->getMainWindow()->findChild<CentralTabWidget *>();
        QVERIFY(central);
        auto *modelView = central->findChild<QMdiArea *>("mdiArea");
        auto *output = central->findChild<RTextBrowser *>("processOutputBrowser");
        QVERIFY(modelView); QVERIFY(output);
        auto *tabs = central->findChild<QTabWidget *>("workspaceOutputTabs");
        QVERIFY(tabs);
        const int processOutputIndex = tabs->indexOf(output);
        QCOMPARE(processOutputIndex, int(CentralTabWidget::ProcessOutput));

        central->closeOutput();
        central->showOutput(CentralTabWidget::ProcessOutput);
        QVERIFY(!tabs->isHidden());
        QVERIFY(!modelView->isHidden());
        central->closeOutput();

        auto &manager = SolverManager::getInstance();
        manager.jobStarted();
        QVERIFY(tabs->isHidden());
        QVERIFY(tabs->tabText(processOutputIndex).startsWith("* "));
        manager.jobFinished();

        const QString diagnostic = QStringLiteral("selection-preserving-failure-sentinel");
        manager.readyReadStandardError(diagnostic);
        manager.jobFailed();
        QVERIFY(tabs->isHidden());
        QVERIFY(!modelView->isHidden());
        QVERIFY(output->toPlainText().contains(diagnostic));
        QVERIFY(tabs->tabText(processOutputIndex).contains("!!!"));
        central->showOutput(CentralTabWidget::ProcessOutput);
        QCOMPARE(tabs->currentWidget(), output);
        QVERIFY(!modelView->isHidden());
        central->closeOutput();
    }

    void applicationOutputLimitPreservesCompleteLogFile()
    {
        auto *central = Application::instance()->getMainWindow()->findChild<CentralTabWidget *>();
        QVERIFY(central);
        auto *output = central->findChild<RTextBrowser *>("applicationOutputBrowser");
        QVERIFY(output);
        output->clear();
        QVERIFY(!output->document()->isUndoRedoEnabled());
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto &logger = RLogger::getInstance();
        struct RestoreLogger {
            RLogger &logger;
            QString file;
            RLogLevelMask level;
            bool halted;
            ~RestoreLogger() {
                logger.setFile(file);
                logger.setLevel(level);
                logger.setHalted(halted);
            }
        } restore{logger, logger.getFile(), logger.getLevel(), logger.getHalted()};
        const QString fullLog = directory.filePath("complete-output.log");
        logger.setFile(fullLog);
        logger.setLevel(R_LOG_LEVEL_DETAIL);
        logger.setHalted(false);
        QSignalSpy infoSpy(&RLoggerHandler::getInstance(), &RLoggerHandler::infoPrinted);
        const QString padding(144, QLatin1Char('x'));
        for (int index = 0; index < 2400; ++index)
            logger.print(QString("bounded-live-record-%1 %2\n").arg(index).arg(padding));
        QCOMPARE(infoSpy.count(), 2400);
        QVERIFY(output->toPlainText().contains("bounded-live-record-2399"));
        QVERIFY(!output->toPlainText().contains("bounded-live-record-0 "));
        logger.print(QStringLiteral("application-warning-sentinel\n"), RMessage::Type::Warning);
        QTextCursor warning = output->document()->find("application-warning-sentinel");
        QVERIFY(!warning.isNull());
        QCOMPARE(warning.charFormat().foreground().color(), QColor(170, 0, 0));
        logger.print(QStringLiteral("application-error-sentinel\n"), RMessage::Type::Error);
        QTextCursor error = output->document()->find("application-error-sentinel");
        QVERIFY(!error.isNull());
        QCOMPARE(error.charFormat().foreground().color(), QColor(255, 255, 255));
        QCOMPARE(error.charFormat().background().color(), QColor(170, 0, 0));
        QVERIFY(output->document()->characterCount() <= 256 * 1024);
        QVERIFY(output->document()->blockCount() <= 2000);
        // setFile closes and flushes the fixture's persistent file handle.
        logger.setFile(restore.file);
        QFile file(fullLog);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QByteArray log = file.readAll();
        QCOMPARE(log.count("bounded-live-record-"), 2400);
        QVERIFY(log.contains("bounded-live-record-0 "));
        QVERIFY(log.contains("bounded-live-record-2399 "));
        QVERIFY(log.contains("application-warning-sentinel"));
        QVERIFY(log.contains("application-error-sentinel"));
    }

    void workspaceSelectionTakesOneClickAndPreservesViewport()
    {
        auto *window = Application::instance()->getMainWindow();
        auto *context = window->findChild<QStackedWidget *>("workspaceContext");
        auto *physics = window->findChild<QToolButton *>("workspacePhysics");
        auto *results = window->findChild<QToolButton *>("workspaceResults");
        auto *model = window->findChild<QToolButton *>("workspaceModel");
        auto *animation = window->findChild<QToolButton *>("workspaceAnimation");
        auto *properties = window->findChild<QTabWidget *>("workspacePropertiesPages");
        auto *timeline = window->findChild<ModelRecordsSelector *>();
        auto *mdi = window->findChild<QMdiArea *>("mdiArea");
        QVERIFY(context); QVERIFY(physics); QVERIFY(results); QVERIFY(model);
        QVERIFY(animation); QVERIFY(properties); QVERIFY(timeline); QVERIFY(mdi);
        physics->click();
        QVERIFY(physics->isChecked());
        QVERIFY(!physics->menu());
        QCOMPARE(properties->currentWidget()->objectName(), QString("boundaryConditionsTabScroll"));
        QVERIFY(!mdi->isHidden());
        results->click();
        QVERIFY(results->isChecked());
        QCOMPARE(properties->currentWidget()->objectName(), QString("resultsTabScroll"));
        animation->click();
        QVERIFY(!timeline->isHidden());
        QVERIFY(!mdi->isHidden());
        model->click();
        QVERIFY(model->isChecked());
        QVERIFY(timeline->isHidden());
        QVERIFY(!mdi->isHidden());
    }

    void visibleViewportRenders()
    {
        const auto output = qEnvironmentVariable("RANGE_TEST_GUI_RENDER_OUTPUT");
        if (output.isEmpty()) QSKIP("Opt-in real Windows/OpenGL rendering acceptance.");
        QVERIFY(QGuiApplication::platformName() != "offscreen");
        auto *app = Application::instance();
        Model model;
        model.read(WorkflowProcess::defaultConfiguration(QDir::tempPath()).examples + "/stage10_beam.ram");
        app->getSession()->addModel(model);
        app->getSession()->setModelSelected(0, true);
        auto *window = app->getMainWindow();
        window->resize(1440, 900); window->show();
        QTRY_VERIFY_WITH_TIMEOUT(window->findChild<GLWidget *>() != nullptr, 10000);
        auto *viewport = window->findChild<GLWidget *>();
        QTRY_VERIFY_WITH_TIMEOUT(viewport->isValid(), 10000);
        const auto frame = viewport->grabFramebuffer();
        QVERIFY(!frame.isNull()); QVERIFY(frame.width() > 100); QVERIFY(frame.height() > 100);
        QVERIFY(window->grab().save(output));
        QStringList featureDockNames{"controlDock"};
#if RANGE_ENABLE_AGENT
        featureDockNames.prepend("agentDock");
#endif
        for (const auto &name : featureDockNames)
        {
            auto *featureDock = window->findChild<QDockWidget *>(name);
            QVERIFY(featureDock); featureDock->show(); featureDock->raise();
            QTest::qWait(100);
            QVERIFY(window->grab().save(output + QString(".%1.png").arg(name)));
        }
        auto *dock = window->findChild<QWidget *>("solverDock");
        QVERIFY(dock);
        qobject_cast<QDockWidget *>(dock)->raise();
        auto *tabs = dock->findChild<QTabWidget *>();
        QVERIFY(tabs);
        for (int index = 6; index < tabs->count(); ++index)
        {
            tabs->setCurrentIndex(index);
            QTest::qWait(100);
            QVERIFY(tabs->currentWidget()->isVisible());
            QVERIFY(window->grab().save(output + QString(".panel-%1.png").arg(index)));
        }
        window->hide();
    }

#if RANGE_ENABLE_AGENT
    void previousDockLayoutCanBeRestoredAndFreshProfileUsesDefaults()
    {
        auto *application = Application::instance();
        auto *settings = application->getApplicationSettings();
        auto *layoutSource = application->getMainWindow();
        QVERIFY(settings); QVERIFY(layoutSource);

        const QString geometryKey = QStringLiteral("mainWindow/geometry");
        const QString stateKey = QStringLiteral("mainWindow/windowState");
        const QString workspaceStateKey = QStringLiteral("mainWindow/workspaceState");
        struct SavedSetting { QString key; QVariant value; bool present; };
        const QVector<SavedSetting> savedSettings = {
            {geometryKey, settings->value(geometryKey), settings->contains(geometryKey)},
            {stateKey, settings->value(stateKey), settings->contains(stateKey)},
            {workspaceStateKey, settings->value(workspaceStateKey), settings->contains(workspaceStateKey)}};
        struct RestoreSettings
        {
            QSettings *settings;
            QVector<SavedSetting> saved;
            ~RestoreSettings()
            {
                for (const auto &entry : saved)
                {
                    if (entry.present) settings->setValue(entry.key, entry.value);
                    else settings->remove(entry.key);
                }
                settings->sync();
            }
        } restoreSettings{settings, savedSettings};

        const QByteArray originalGeometry = layoutSource->saveGeometry();
        const QByteArray originalState = layoutSource->saveState();
        const bool sourceWasVisible = layoutSource->isVisible();
        struct RestoreSourceLayout
        {
            MainWindow *window;
            QByteArray geometry;
            QByteArray state;
            bool wasVisible;
            ~RestoreSourceLayout()
            {
                window->restoreState(state);
                window->restoreGeometry(geometry);
                if (!wasVisible) window->hide();
            }
        } restoreSource{layoutSource, originalGeometry, originalState, sourceWasVisible};

        auto *sourceModel = layoutSource->findChild<QDockWidget *>("modelDock");
        auto *sourceSolver = layoutSource->findChild<QDockWidget *>("solverDock");
        auto *sourceAgent = layoutSource->findChild<QDockWidget *>("agentDock");
        auto *sourceControl = layoutSource->findChild<QDockWidget *>("controlDock");
        QVERIFY(sourceModel); QVERIFY(sourceSolver); QVERIFY(sourceAgent); QVERIFY(sourceControl);

        // Build a real, valid pre-feature layout with visible semantic differences
        // from the fresh-profile defaults: the model and solver are tabified on the
        // left, the assistant floats, and the control dock is hidden.
        layoutSource->addDockWidget(Qt::LeftDockWidgetArea, sourceModel);
        layoutSource->addDockWidget(Qt::LeftDockWidgetArea, sourceSolver);
        layoutSource->tabifyDockWidget(sourceModel, sourceSolver);
        sourceAgent->setFloating(true);
        sourceAgent->resize(420, 320);
        sourceAgent->show();
        sourceControl->hide();
        layoutSource->resize(1180, 760);
        layoutSource->show();
        QTRY_VERIFY_WITH_TIMEOUT(sourceSolver->isVisible(), 3000);
        QTRY_VERIFY_WITH_TIMEOUT(sourceAgent->isVisible(), 3000);
        sourceSolver->raise();
        QTRY_COMPARE_WITH_TIMEOUT(currentDockTabTitle(layoutSource, sourceSolver, sourceModel),
                                  sourceSolver->windowTitle(), 3000);
        QVERIFY(currentDockTabTitle(layoutSource, sourceSolver, sourceModel)
                != sourceModel->windowTitle());
        QVERIFY(sourceControl->isHidden());
        QVERIFY(layoutSource->tabifiedDockWidgets(sourceModel).contains(sourceSolver));

        const QByteArray legacyState = layoutSource->saveState();
        const QByteArray legacyGeometry = layoutSource->saveGeometry();
        const QSize legacyAssistantSize = sourceAgent->size();
        QVERIFY(!legacyState.isEmpty());
        QVERIFY(legacyAssistantSize.width() >= 340);
        QVERIFY(legacyAssistantSize.height() >= 160);

        settings->setValue(geometryKey, legacyGeometry);
        settings->setValue(stateKey, legacyState);
        settings->remove(workspaceStateKey);
        settings->sync();
        QVERIFY(!settings->contains(workspaceStateKey));

        {
            MainWindow restored(application->getSession(), application->getCloudSessionManager(),
                                settings, application->getActionList());
            auto *model = restored.findChild<QDockWidget *>("modelDock");
            auto *solver = restored.findChild<QDockWidget *>("solverDock");
            auto *agent = restored.findChild<QDockWidget *>("agentDock");
            auto *control = restored.findChild<QDockWidget *>("controlDock");
            QVERIFY(model); QVERIFY(solver); QVERIFY(agent); QVERIFY(control);
            QCOMPARE(settings->value(stateKey).toByteArray(), legacyState);
            const auto restoreLayout = restored.findChild<QAction *>("restorePreviousWorkspaceLayout");
            QVERIFY(restoreLayout);
            restored.show();
            restoreLayout->trigger();
            QTRY_VERIFY_WITH_TIMEOUT(solver->isVisible(), 3000);
            QTRY_VERIFY_WITH_TIMEOUT(agent->isVisible(), 3000);
            QTRY_COMPARE_WITH_TIMEOUT(currentDockTabTitle(&restored, solver, model),
                                      solver->windowTitle(), 3000);
            QVERIFY(currentDockTabTitle(&restored, solver, model) != model->windowTitle());
            QCOMPARE(restored.dockWidgetArea(model), Qt::LeftDockWidgetArea);
            QCOMPARE(restored.dockWidgetArea(solver), Qt::LeftDockWidgetArea);
            QVERIFY(restored.tabifiedDockWidgets(model).contains(solver));
            QVERIFY(!model->isFloating());
            QVERIFY(!solver->isFloating());
            QVERIFY(solver->isVisible());
            QVERIFY(agent->isFloating());
            QVERIFY(control->isHidden());
            QVERIFY(qAbs(agent->width() - legacyAssistantSize.width()) <= 40);
            QVERIFY(qAbs(agent->height() - legacyAssistantSize.height()) <= 40);
        }

        settings->remove(geometryKey);
        settings->remove(stateKey);
        settings->remove(workspaceStateKey);
        settings->sync();
        {
            MainWindow fresh(application->getSession(), application->getCloudSessionManager(),
                             settings, application->getActionList());
            auto *model = fresh.findChild<QDockWidget *>("modelDock");
            auto *solver = fresh.findChild<QDockWidget *>("solverDock");
            auto *agent = fresh.findChild<QDockWidget *>("agentDock");
            auto *control = fresh.findChild<QDockWidget *>("controlDock");
            QVERIFY(model); QVERIFY(solver); QVERIFY(agent); QVERIFY(control);

            fresh.resize(1280, 800);
            fresh.show();
            QTRY_VERIFY_WITH_TIMEOUT(solver->isVisible(), 3000);
            QVERIFY(agent->isHidden());
            QVERIFY(control->isHidden());
            QVERIFY(!model->isHidden());
            QCOMPARE(fresh.dockWidgetArea(model), Qt::LeftDockWidgetArea);
            QCOMPARE(fresh.dockWidgetArea(solver), Qt::RightDockWidgetArea);
            QCOMPARE(fresh.dockWidgetArea(agent), Qt::RightDockWidgetArea);
            QCOMPARE(fresh.dockWidgetArea(control), Qt::BottomDockWidgetArea);

            agent->toggleViewAction()->trigger();
            QTRY_COMPARE_WITH_TIMEOUT(currentDockTabTitle(&fresh, agent, solver),
                                      agent->windowTitle(), 3000);
            control->toggleViewAction()->trigger();
            QTRY_VERIFY_WITH_TIMEOUT(control->isVisible(), 3000);
            QVERIFY(!control->isFloating());
            solver->raise();
            QTRY_COMPARE_WITH_TIMEOUT(currentDockTabTitle(&fresh, solver, agent),
                                      solver->windowTitle(), 3000);
        }
    }

    void dockLayoutsShrinkWithoutLosingControls()
    {
        auto *window = Application::instance()->getMainWindow();
        auto *session = Application::instance()->getSession();
        auto *controlDock = window->findChild<QDockWidget *>("controlDock");
        auto *agentDock = window->findChild<QDockWidget *>("agentDock");
        auto *workflow = window->findChild<WorkflowWidget *>();
        auto *agent = window->findChild<AgentWidget *>();
        QVERIFY(controlDock); QVERIFY(agentDock); QVERIFY(workflow); QVERIFY(agent);
        auto *controlScroll = qobject_cast<QScrollArea *>(controlDock->widget());
        auto *historyScroll = agent->findChild<QScrollArea *>("agentHistoryScroll");
        auto *pages = workflow->findChild<QTabWidget *>("workflowPages");
        auto *goal = agent->findChild<QPlainTextEdit *>("agentGoal");
        auto *preview = workflow->findChild<QPushButton *>("piezoPreview");
        auto *run = workflow->findChild<QPushButton *>("piezoRun");
        auto *confirm = workflow->findChild<QPushButton *>("piezoConfirm");
        auto *previewPanel = workflow->findChild<QWidget *>("piezoPreviewPanel");
        QVERIFY(controlScroll); QCOMPARE(controlScroll->widget(), workflow);
        QVERIFY(historyScroll); QVERIFY(pages); QVERIFY(goal); QVERIFY(preview); QVERIFY(run); QVERIFY(confirm); QVERIFY(previewPanel);
        QVERIFY(!historyScroll->isAncestorOf(goal));
        QCOMPARE(goal->parentWidget(), agent);
        QVERIFY(pages->count() > 2);
        const auto savedGeometry = window->saveGeometry(), savedState = window->saveState();
        QWidget *inactivePage = pages->widget(1);
        const auto savedMinimum = inactivePage->minimumSize();
        const auto savedHistoryMinimum = historyScroll->widget()->minimumSize();
        const auto savedGoal = goal->toPlainText();
        struct Restore {
            MainWindow *window; QByteArray geometry, state; QWidget *page, *history;
            QSize pageMinimum, historyMinimum; QPlainTextEdit *goal; QString goalText; bool visible;
            ~Restore() {
                page->setMinimumSize(pageMinimum); history->setMinimumSize(historyMinimum);
                goal->setPlainText(goalText); window->restoreState(state); window->restoreGeometry(geometry);
                if (!visible) window->hide();
            }
        } restore{window, savedGeometry, savedState, inactivePage, historyScroll->widget(),
                  savedMinimum, savedHistoryMinimum, goal, savedGoal, window->isVisible()};
        // The real session creates its ordinary source viewport and refreshes
        // all feature pages; the inactive-page bound then reproduces growth
        // from a long form without depending on font/driver-specific hints.
        session->addModel(fixture("Responsive dock source"));
        session->setModelSelected(0, true);
        auto *piezoPage = workflow->findChild<QWidget *>("piezoWorkbench");
        QVERIFY(piezoPage); QVERIFY(pages->indexOf(piezoPage) >= 0);
        pages->setCurrentWidget(piezoPage);
        inactivePage->setMinimumSize(1700, 1500);
        historyScroll->widget()->setMinimumHeight(1500);
        window->show(); agentDock->show(); agentDock->raise();
        controlDock->setFloating(true); controlDock->show();
        // Retain enough width for the application's actual toolbars/composer;
        // both sizes remain well below the inactive page's forced minimum.
        for (const auto &size : {QSize(1000, 600), QSize(900, 480)}) {
            window->resize(size); controlDock->resize(size);
            QTRY_COMPARE_WITH_TIMEOUT(window->size(), size, 3000);
            QTRY_COMPARE_WITH_TIMEOUT(controlDock->size(), size, 3000);
            QVERIFY(window->isVisible()); QVERIFY(controlDock->isVisible());
            QVERIFY(!window->isMinimized()); QVERIFY(!controlDock->isMinimized());
            QVERIFY(controlScroll->verticalScrollBar()->maximum() > 0);
            QVERIFY(historyScroll->verticalScrollBar()->maximum() > 0);
            QVERIFY(goal->isVisible());
            const auto goalRect = QRect(goal->mapTo(agent, QPoint()), goal->size());
            QVERIFY(agent->rect().contains(goalRect));
            for (const auto *name : {"agentSend", "agentStop", "agentAskReadOnly"}) {
                auto *button = agent->findChild<QPushButton *>(name); QVERIFY(button);
                QVERIFY(!historyScroll->isAncestorOf(button));
                // Stop is intentionally hidden while no assistant task runs.
                if (QByteArray(name) == "agentStop") { QVERIFY(button->isHidden()); continue; }
                QVERIFY(button->isVisible());
                QVERIFY(agent->rect().contains(QRect(button->mapTo(agent, QPoint()), button->size())));
            }
            const auto composerPosition = goal->mapTo(agent, QPoint());
            historyScroll->verticalScrollBar()->setValue(historyScroll->verticalScrollBar()->maximum());
            QCoreApplication::processEvents();
            QCOMPARE(goal->mapTo(agent, QPoint()), composerPosition);
            goal->setPlainText("Composer remains usable while history scrolls.");
            QCOMPARE(goal->toPlainText(), QString("Composer remains usable while history scrolls."));
            // Initial Preview and Run controls must be visible without a
            // scroll-to-button repair, even when another workflow page is wide.
            for (auto *button : {preview, run}) {
                QTRY_VERIFY_WITH_TIMEOUT(controlScroll->viewport()->rect().contains(
                    QRect(button->mapTo(controlScroll->viewport(), QPoint()), button->size())), 3000);
                QVERIFY(button->isVisible());
            }
            QCOMPARE(confirm->parentWidget(), previewPanel);
            QVERIFY(previewPanel->isHidden());
            QVERIFY(!confirm->isVisible());
            QCOMPARE(workflow->findChild<QPushButton *>("piezoPreview"), preview);
            QCOMPARE(workflow->findChild<QPushButton *>("piezoRun"), run);
            QCOMPARE(workflow->findChild<QPushButton *>("piezoConfirm"), confirm);
            auto *accessible = QAccessible::queryAccessibleInterface(run); QVERIFY(accessible);
            QVERIFY(!accessible->text(QAccessible::Name).isEmpty());
        }
        for (const auto *name : {"modelDock", "solverDock"}) {
            auto *dock = window->findChild<QDockWidget *>(name); QVERIFY(dock);
            auto *tabs = dock->findChild<QTabWidget *>(); QVERIFY(tabs);
            for (int index = 0; index < tabs->count(); ++index) {
                auto *scroll = qobject_cast<QScrollArea *>(tabs->widget(index));
                QVERIFY(scroll); QVERIFY(scroll->widget()); QVERIFY(scroll->widgetResizable());
            }
        }
    }
#endif

    void workflowModuleMenuNavigatesEveryExistingPage()
    {
        auto *window = Application::instance()->getMainWindow();
        auto *workflow = window->findChild<WorkflowWidget *>();
        auto *controlDock = window->findChild<QDockWidget *>("controlDock");
        QVERIFY(workflow); QVERIFY(controlDock);
        auto *pages = workflow->findChild<QTabWidget *>("workflowPages");
        auto *moduleButton = workflow->findChild<QToolButton *>("workflowModuleMenu");
        auto *workspace = workflow->findChild<QLineEdit *>("workflowWorkspace");
        QVERIFY(pages); QVERIFY(moduleButton); QVERIFY(workspace);
        auto *menu = moduleButton->menu();
        QVERIFY(menu);
        QVERIFY(pages->count() > 1);
        QCOMPARE(menu->actions().size(), pages->count());
        const auto *accessible = QAccessible::queryAccessibleInterface(moduleButton);
        QVERIFY(accessible);
        QVERIFY(!accessible->text(QAccessible::Name).isEmpty());
        QVERIFY(moduleButton->focusPolicy() != Qt::NoFocus);

        const QByteArray savedState = window->saveState();
        const QByteArray savedGeometry = window->saveGeometry();
        const int originalPage = pages->currentIndex();
        const QString originalWorkspace = workspace->text();
        const bool windowWasVisible = window->isVisible();
        const bool controlDockWasHidden = controlDock->isHidden();
        struct Restore {
            MainWindow *window;
            QByteArray state;
            QByteArray geometry;
            QTabWidget *pages;
            int page;
            QLineEdit *workspace;
            QString workspaceText;
            QDockWidget *controlDock;
            QMenu *menu;
            bool controlDockWasHidden;
            bool windowWasVisible;
            ~Restore() {
                menu->close();
                pages->setCurrentIndex(page);
                workspace->setText(workspaceText);
                window->restoreState(state);
                window->restoreGeometry(geometry);
                controlDock->setVisible(!controlDockWasHidden);
                if (!windowWasVisible) window->hide();
            }
        } restore{window, savedState, savedGeometry, pages, originalPage, workspace,
                  originalWorkspace, controlDock, menu, controlDockWasHidden, windowWasVisible};

        const QString stateMarker = QStringLiteral("module-menu-state-preserved");
        workspace->setText(stateMarker);
        window->show();
        window->activateWindow();
        controlDock->show();
        controlDock->raise();
        QTRY_VERIFY_WITH_TIMEOUT(moduleButton->isVisible(), 3000);

        moduleButton->setFocus(Qt::OtherFocusReason);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(moduleButton));

        bool popupAboutToShow = false;
        bool popupObserved = false;
        bool escapeDismissedPopup = false;
        bool popupWatchdogExpired = false;
        QTimer escapePoll;
        escapePoll.setSingleShot(false);
        escapePoll.setInterval(10);
        QTimer popupWatchdog;
        popupWatchdog.setSingleShot(true);
        popupWatchdog.setInterval(3000);
        // The application's menu outlives this test, but the observation does
        // not. A later test opening the menu must not write our retired stack.
        QObject menuObservationScope;
        connect(menu, &QMenu::aboutToShow, &menuObservationScope, [&popupAboutToShow] {
            popupAboutToShow = true;
        });
        connect(&escapePoll, &QTimer::timeout, menu, [&] {
            if (!menu->isVisible()) return;
            popupObserved = true;
            escapePoll.stop();
            QTest::keyClick(menu, Qt::Key_Escape);
            escapeDismissedPopup = !menu->isVisible();
            if (menu->isVisible()) menu->close();
            popupWatchdog.stop();
        });
        connect(&popupWatchdog, &QTimer::timeout, menu, [&] {
            popupWatchdogExpired = true;
            escapePoll.stop();
            menu->close();
        });
        escapePoll.start();
        popupWatchdog.start();
        // Let the repeating check observe the closed state before the Space
        // event starts QToolButton::showMenu's nested event loop.
        QTest::qWait(25);
        QTest::keyClick(moduleButton, Qt::Key_Space);
        escapePoll.stop();
        popupWatchdog.stop();
        QVERIFY2(popupAboutToShow, "Keyboard activation did not open the module menu");
        QVERIFY2(popupObserved, "The module popup was not observed before its watchdog");
        QVERIFY2(!popupWatchdogExpired, "The module popup needed the watchdog to close");
        QVERIFY2(escapeDismissedPopup, "Escape did not dismiss the keyboard-opened module menu");
        QVERIFY(!menu->isVisible());

        for (int index = 0; index < pages->count(); ++index)
        {
            auto *page = pages->widget(index);
            auto *action = menu->actions().at(index);
            QCOMPARE(action->text(), pages->tabText(index));
            const auto popupPoint = moduleButton->mapToGlobal(
                QPoint(moduleButton->width() / 2, moduleButton->height()));
            menu->popup(popupPoint);
            QTRY_VERIFY_WITH_TIMEOUT(menu->isVisible(), 3000);

            int checkedCount = 0;
            for (auto *candidate : menu->actions())
                if (candidate->isChecked()) ++checkedCount;
            QCOMPARE(checkedCount, 1);
            QCOMPARE(action->isChecked(), pages->currentWidget() == page);

            const QRect actionRect = menu->actionGeometry(action);
            QVERIFY(actionRect.isValid());
            QTest::mouseClick(menu, Qt::LeftButton, Qt::NoModifier, actionRect.center());
            QTRY_COMPARE_WITH_TIMEOUT(pages->currentWidget(), page, 3000);
            QVERIFY(action->isChecked());
            QCOMPARE(workspace->text(), stateMarker);
        }
        QCOMPARE(pages->count(), menu->actions().size());
    }

#if RANGE_ENABLE_AGENT
    void agentComposerFollowsVisualKeyboardTabOrder()
    {
        auto *window = Application::instance()->getMainWindow();
        auto *workflow = window->findChild<WorkflowWidget *>();
        auto *session = Application::instance()->getSession();
        QVERIFY(workflow); QVERIFY(session);

        QDialog dialog;
        auto *layout = new QVBoxLayout(&dialog);
        AgentWidget agent(session->getModelCommandHost(), workflow->transport(), &dialog,
                          nullptr, AgentTaskRunner::AccessPolicy::ReadWrite, false);
        layout->addWidget(&agent);
        dialog.resize(720, 640);
        dialog.show();

        auto *goal = agent.findChild<QPlainTextEdit *>("agentGoal");
        auto *send = agent.findChild<QPushButton *>("agentSend");
        auto *readOnly = agent.findChild<QPushButton *>("agentAskReadOnly");
        auto *model = agent.findChild<QComboBox *>("agentModel");
        auto *effort = agent.findChild<QComboBox *>("agentThinkingEffort");
        auto *stream = agent.findChild<QCheckBox *>("agentStreamResponses");
        auto *automatic = agent.findChild<QCheckBox *>("agentAutomaticChanges");
        QVERIFY(goal); QVERIFY(send); QVERIFY(readOnly); QVERIFY(model); QVERIFY(effort);
        QVERIFY(stream); QVERIFY(automatic);
        QVERIFY(goal->tabChangesFocus());
        const auto focusedModelWidget = [model]() -> QWidget * {
            QWidget *focus = QApplication::focusWidget();
            return focus == model || focus == model->lineEdit() ? focus : nullptr;
        };
        goal->setPlainText("Tab order acceptance draft.");

        goal->setFocus(Qt::OtherFocusReason);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(goal));
        QTest::keyClick(goal, Qt::Key_Tab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(send));
        QTest::keyClick(send, Qt::Key_Tab); // Hidden Stop is skipped.
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(readOnly));
        QTest::keyClick(readOnly, Qt::Key_Tab);
        QTRY_VERIFY(focusedModelWidget());
        QTest::keyClick(focusedModelWidget(), Qt::Key_Tab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(effort));
        QTest::keyClick(effort, Qt::Key_Tab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(stream));
        QTest::keyClick(stream, Qt::Key_Tab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(automatic));

        QTest::keyClick(automatic, Qt::Key_Backtab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(stream));
        QTest::keyClick(stream, Qt::Key_Backtab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(effort));
        QTest::keyClick(effort, Qt::Key_Backtab);
        QTRY_VERIFY(focusedModelWidget());
        QTest::keyClick(focusedModelWidget(), Qt::Key_Backtab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(readOnly));
        QTest::keyClick(readOnly, Qt::Key_Backtab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(send));
        QTest::keyClick(send, Qt::Key_Backtab);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget *>(goal));
    }
#endif

    void workflowControlsExposeAccessibleNames()
    {
        auto *window = Application::instance()->getMainWindow();
        for (const auto &name : {"workflowWorkspace", "workflowJobs", "workflowResults", "workflowAudit"})
        {
            auto *widget = window->findChild<QWidget *>(QString::fromLatin1(name));
            QVERIFY(widget);
            auto *accessible = QAccessible::queryAccessibleInterface(widget);
            QVERIFY(accessible);
            QVERIFY2(!accessible->text(QAccessible::Name).isEmpty(), name);
        }
    }

#if RANGE_ENABLE_AGENT
    void trustedRodPreviewGateRejectsChangedInputs()
    {
        const QJsonObject input = trustedLiveRodProblemSpec();
        const auto validation = RTrustedMechanicsService::validate(input);
        QVERIFY(validation.valid);
        const QJsonObject budgets{{QStringLiteral("solves"), 1},
            {QStringLiteral("repairs"), 0}, {QStringLiteral("modelTurns"), 12}};
        const QString documentId = QStringLiteral("fixture-source-document");
        QJsonObject preview{{QStringLiteral("command"), QStringLiteral("experiment.run")},
            {QStringLiteral("experimentId"), QStringLiteral("fixture-experiment")},
            {QStringLiteral("target"), QJsonObject{{QStringLiteral("documentId"), documentId},
                {QStringLiteral("sessionEpoch"), QStringLiteral("fixture-session")}}},
            {QStringLiteral("expectedDocumentRevision"), 3},
            {QStringLiteral("arguments"), QJsonObject{{QStringLiteral("problemSpec"), validation.normalizedSpec},
                {QStringLiteral("allowedNumericalRanges"), QJsonArray{}}, {QStringLiteral("budgets"), budgets}}},
            {QStringLiteral("requiresHostApproval"), true},
            {QStringLiteral("after"), QJsonObject{{QStringLiteral("sourceDocumentModified"), false},
                {QStringLiteral("maximumAttemptsThisRun"), 1}}}};
        QVERIFY(exactTrustedRodPreview(QStringLiteral("experiment"), preview,
            validation.normalizedSpec, budgets, documentId, 3));
        QVERIFY(!exactTrustedRodPreview(QStringLiteral("document"), preview,
            validation.normalizedSpec, budgets, documentId, 3));
        QVERIFY(!exactTrustedRodPreview(QStringLiteral("experiment"), preview,
            validation.normalizedSpec, budgets, documentId, 4));

        // Omission and an explicitly empty array mean no repair authorization.
        // Other JSON types must not silently convert to an empty array.
        auto withoutRanges = preview;
        auto withoutRangesArguments = withoutRanges.value(QStringLiteral("arguments")).toObject();
        withoutRangesArguments.remove(QStringLiteral("allowedNumericalRanges"));
        withoutRanges.insert(QStringLiteral("arguments"), withoutRangesArguments);
        QVERIFY(exactTrustedRodPreview(QStringLiteral("experiment"), withoutRanges,
            validation.normalizedSpec, budgets, documentId, 3));
        const QJsonArray forbiddenRanges{QJsonValue::Null, QJsonObject{},
            QStringLiteral("not-an-array"), true, 1,
            QJsonArray{QJsonObject{{QStringLiteral("path"), QStringLiteral("/geometry/segments")},
                {QStringLiteral("minimum"), 4}, {QStringLiteral("maximum"), 8}}}};
        for (const QJsonValue &ranges : forbiddenRanges)
        {
            auto changedRanges = preview;
            auto changedArguments = changedRanges.value(QStringLiteral("arguments")).toObject();
            changedArguments.insert(QStringLiteral("allowedNumericalRanges"), ranges);
            changedRanges.insert(QStringLiteral("arguments"), changedArguments);
            QVERIFY(!exactTrustedRodPreview(QStringLiteral("experiment"), changedRanges,
                validation.normalizedSpec, budgets, documentId, 3));
        }

        auto changed = preview;
        changed.insert(QStringLiteral("requiresHostApproval"), false);
        QVERIFY(!exactTrustedRodPreview(QStringLiteral("experiment"), changed,
            validation.normalizedSpec, budgets, documentId, 3));
        changed = preview;
        changed.insert(QStringLiteral("after"), QJsonObject{{QStringLiteral("sourceDocumentModified"), true},
            {QStringLiteral("maximumAttemptsThisRun"), 1}});
        QVERIFY(!exactTrustedRodPreview(QStringLiteral("experiment"), changed,
            validation.normalizedSpec, budgets, documentId, 3));
        changed = preview;
        changed.insert(QStringLiteral("after"), QJsonObject{{QStringLiteral("sourceDocumentModified"), false},
            {QStringLiteral("maximumAttemptsThisRun"), 2}});
        QVERIFY(!exactTrustedRodPreview(QStringLiteral("experiment"), changed,
            validation.normalizedSpec, budgets, documentId, 3));
        changed = preview;
        QJsonObject arguments = changed.value(QStringLiteral("arguments")).toObject();
        QJsonObject changedBudgets = budgets;
        changedBudgets.insert(QStringLiteral("solves"), 2);
        arguments.insert(QStringLiteral("budgets"), changedBudgets);
        changed.insert(QStringLiteral("arguments"), arguments);
        QVERIFY(!exactTrustedRodPreview(QStringLiteral("experiment"), changed,
            validation.normalizedSpec, budgets, documentId, 3));
        changed = preview;
        arguments = changed.value(QStringLiteral("arguments")).toObject();
        QJsonObject changedProblem = arguments.value(QStringLiteral("problemSpec")).toObject();
        QJsonObject material = changedProblem.value(QStringLiteral("material")).toObject();
        material.insert(QStringLiteral("youngModulus"), 200e9);
        changedProblem.insert(QStringLiteral("material"), material);
        arguments.insert(QStringLiteral("problemSpec"), changedProblem);
        changed.insert(QStringLiteral("arguments"), arguments);
        QVERIFY(!exactTrustedRodPreview(QStringLiteral("experiment"), changed,
            validation.normalizedSpec, budgets, documentId, 3));
        changed = preview;
        QJsonObject target = changed.value(QStringLiteral("target")).toObject();
        target.insert(QStringLiteral("documentId"), QStringLiteral("other-document"));
        changed.insert(QStringLiteral("target"), target);
        QVERIFY(!exactTrustedRodPreview(QStringLiteral("experiment"), changed,
            validation.normalizedSpec, budgets, documentId, 3));
    }

    void deepSeekRepairsFailedNativeFrameFromMonitor()
    {
        const QString inputPath = qEnvironmentVariable("RANGE_TEST_NATIVE_REPAIR_INPUT");
        const QString credentialsPath = qEnvironmentVariable("RANGE_TEST_DEEPSEEK_CREDENTIALS_FILE");
        if (inputPath.isEmpty() || credentialsPath.isEmpty())
            QSKIP("Opt-in private native-frame repair with a live provider.");
        const QString modelName = qEnvironmentVariable("RANGE_TEST_DEEPSEEK_MODEL");
        QCOMPARE(modelName, QStringLiteral("deepseek-v4-pro"));
        const QString evidencePath = qEnvironmentVariable("RANGE_TEST_EVIDENCE_EXPORT");
        QVERIFY(!evidencePath.isEmpty());
        QFile credentials(credentialsPath);
        QVERIFY(credentials.open(QIODevice::ReadOnly));
        QVERIFY(credentials.size() < 65536);
        QString apiKey;
        for (auto line : QString::fromUtf8(credentials.readAll()).split('\n'))
        {
            line = line.trimmed();
            if (line.startsWith("DEEPSEEK_API_KEY=")) apiKey = line.mid(17).trimmed();
            else if (line.startsWith("sk-") && !line.contains(' ')) apiKey = line;
        }
        QVERIFY(!apiKey.isEmpty());
        const QUrl proxy(qEnvironmentVariable("HTTPS_PROXY", qEnvironmentVariable("https_proxy")));
        QVERIFY(proxy.isEmpty() || (proxy.isValid() && proxy.scheme() == "http" && !proxy.host().isEmpty()
            && proxy.port(80) > 0 && proxy.port(80) <= 65535));
        auto *application = Application::instance();
        auto *session = application->getSession();
        auto *window = application->getMainWindow();
        auto *widget = window->findChild<AgentWidget *>();
        QVERIFY(widget);
        auto *runner = widget->taskRunner();
        auto *applicationSettings = application->getApplicationSettings();
        const uint previousThreads = applicationSettings->getNThreads();
        const auto previousProvider = widget->getProviderSettings();
        const QByteArray previousLayout = window->saveState();
        const QByteArray previousGeometry = window->saveGeometry();
        const bool wasVisible = window->isVisible();
        const auto restore = qScopeGuard([&] {
            if (runner->isActive()) runner->cancel();
            widget->setProviderSettings(previousProvider);
            applicationSettings->setNThreads(previousThreads);
            for (auto *dialog : window->findChildren<QDialog *>("solverMonitorDialog")) dialog->close();
            window->restoreState(previousLayout); window->restoreGeometry(previousGeometry);
            if (!wasVisible) window->hide();
        });
        applicationSettings->setNThreads(4);
        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        workspace.setAutoRemove(false); // Retain the actual native logs and receipts for this opt-in rehearsal.
        QString failedJob, repairedJob;
        int repairApprovals = 0, runApprovals = 0;
        auto &manager = SolverManager::getInstance();
        QElapsedTimer rehearsalTime; rehearsalTime.start();
        const auto progress = [&](const QString &stage) {
            // Deliberately exclude provider messages, tool arguments, original
            // source paths, credentials and raw solver output from progress.
            QJsonObject report{{"stage", stage}, {"elapsedMs", double(rehearsalTime.elapsed())},
                {"retainedWorkspace", workspace.path()}, {"failedJobId", failedJob},
                {"repairedJobId", repairedJob}, {"repairApprovals", repairApprovals},
                {"runApprovals", runApprovals}};
            for (const auto &entry : {qMakePair(QString("initialJob"), failedJob),
                                      qMakePair(QString("rerunJob"), repairedJob)})
                if (!entry.second.isEmpty())
                {
                    const auto record = manager.jobMonitorSnapshot(entry.second);
                    report.insert(entry.first, QJsonObject{{"state", record.value("state")},
                        {"processExited", record.value("processExited")},
                        {"processExitCode", record.value("processExitCode")}});
                }
            QSaveFile file(evidencePath + ".progress.json");
            if (file.open(QIODevice::WriteOnly)) { file.write(QJsonDocument(report).toJson()); file.commit(); }
            qInfo().noquote() << "Native repair rehearsal:" << stage << "elapsed-ms" << rehearsalTime.elapsed()
                             << "repair-approvals" << repairApprovals << "run-approvals" << runApprovals;
            std::fflush(stdout); std::fflush(stderr);
        };
        const auto finalProgress = qScopeGuard([&] {
            progress(QTest::currentTestFailed() ? "test-failed" : "test-finished");
        });
        QTimer heartbeat;
        heartbeat.setInterval(30000);
        connect(&heartbeat, &QTimer::timeout, &heartbeat, [&] { progress("heartbeat"); });
        heartbeat.start();
        progress("workspace-retained");
        QString error;
        QVERIFY(session->openProject(workspace.path(), &error));
        Model model;
        ModelIO::open(model, inputPath);
        model.setName("Private frame repair rehearsal");
        ModelIO::save(model, workspace.filePath("frame-source.rbm"), false);
        // Keep the embedded model material without importing it into the private library.
        QTimer materialPrompt;
        materialPrompt.setInterval(20);
        connect(&materialPrompt, &QTimer::timeout, &materialPrompt, [] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog || (dialog->windowTitle() != "Unknown materials" && dialog->windowTitle() != "Different materials")) return;
            for (auto *button : dialog->findChildren<QPushButton *>())
                if (button->text().remove('&') == "No") { button->click(); return; }
        });
        materialPrompt.start();
        session->addModel(model);
        const uint modelID = session->getNModels() - 1;
        session->setModelSelected(modelID, true);
        const QString documentId = session->modelCommandStamp(modelID).first;
        QObject jobObservationScope;
        QHash<QString, QString> observedStates;
        connect(&manager, &SolverManager::nativeJobUpdated, &jobObservationScope,
            [&](const QString &id, const QJsonObject &) {
                const auto record = manager.jobMonitorSnapshot(id);
                if (record.value("sourceRuntimeStamp").toObject().value("documentId") != QJsonValue(documentId)) return;
                if (failedJob.isEmpty()) failedJob = id;
                else if (id != failedJob && runApprovals > 0) repairedJob = id;
                const QString state = record.value("state").toString();
                if (observedStates.value(id) == state) return;
                observedStates.insert(id, state);
                const QString safeState = QStringList{"queued", "running", "cancelling", "failed", "succeeded", "cancelled"}
                    .contains(state) ? state : QString("other");
                progress("native-job:" + safeState);
            });
        const auto targets = RModelCommandService::targets(session->getModel(modelID), documentId,
            QString::number(session->modelCommandStamp(modelID).second), {{"limit", 200}});
        QCOMPARE(targets.value("status").toString(), QString("ok"));
        QString supportTarget;
        for (const auto &value : targets.value("targets").toArray())
        {
            const auto target = value.toObject();
            if (target.value("label").toString() != "Clamped feet (y = 0)") continue;
            QVERIFY(supportTarget.isEmpty());
            QCOMPARE(target.value("nodeCount").toInt(), 51);
            QVERIFY(target.value("boundaryConditions").toArray().isEmpty());
            supportTarget = target.value("id").toString();
        }
        QVERIFY(!supportTarget.isEmpty());
        const auto validation = manager.validateRun(modelID);
        QVERIFY(validation.value("valid").toBool());
        window->resize(1440, 1000); window->show();
        auto *solve = window->findChild<QToolButton *>("workspaceSolve");
        QVERIFY(solve); QTRY_VERIFY(solve->isEnabled());
        QTimer accept;
        accept.setInterval(20);
        QElapsedTimer dialogWait; dialogWait.start();
        int accepted = 0;
        connect(&accept, &QTimer::timeout, this, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto *start = qobject_cast<SolverStartDialog *>(dialog);
            if (!start || dialogWait.elapsed() > 10000) { dialog->reject(); return; }
            auto *buttons = start->findChild<QDialogButtonBox *>();
            if (!buttons) return;
            for (auto *button : buttons->buttons())
                if (buttons->buttonRole(button) == QDialogButtonBox::AcceptRole)
                { ++accepted; QTest::mouseClick(button, Qt::LeftButton); return; }
        });
        accept.start(); QTest::mouseClick(solve, Qt::LeftButton); accept.stop();
        QCOMPARE(accepted, 1);
        for (const auto &value : manager.jobsQuery(0, 200).value("jobs").toArray())
        {
            const auto job = value.toObject();
            if (job.value("sourceRuntimeStamp").toObject().value("documentId") == QJsonValue(documentId))
                failedJob = job.value("jobId").toString();
        }
        QVERIFY(!failedJob.isEmpty());
        progress("initial-manual-job-submitted");
        QTRY_COMPARE_WITH_TIMEOUT(manager.jobQuery(failedJob).value("state").toString(), QString("failed"), 900000);
        progress("initial-manual-job-failed");
        const QJsonObject boundaryArguments{{"targetId", supportTarget}, {"kind", "displacement"},
            {"values", QJsonArray{0, 0, 0}}, {"unit", "m"}};
        const auto expected = RModelCommandService::preview(session->getModel(modelID),
            "entity.boundary.set", boundaryArguments);
        QVERIFY(expected.valid);
        const QString expectedFingerprint = RModelCommandService::stateFingerprint(expected.candidate);
        RAgentSettings provider(RAgentSettings::Type::DeepSeek);
        provider.setApiUrl("https://api.deepseek.com/chat/completions");
        provider.setModel(modelName); provider.setApiKey(apiKey);
        if (!proxy.isEmpty())
        {
            provider.setProxyHost(proxy.host());
            provider.setProxyPort(proxy.port(80));
            provider.setProxyUser(proxy.userName());
            provider.setProxyPassword(proxy.password());
        }
        provider.setRetryCount(0); provider.setTimeout(120000);
        widget->setProviderSettings(provider);
        QCOMPARE(widget->getProviderSettings().getModel(), modelName);
        QCOMPARE(widget->getProviderSettings().getApiUrl(), QString("https://api.deepseek.com/chat/completions"));
        auto *automatic = widget->findChild<QCheckBox *>("agentAutomaticChanges");
        QVERIFY(automatic); automatic->setChecked(false);
        auto *streaming = widget->findChild<QCheckBox *>("agentStreamResponses");
        QVERIFY(streaming); streaming->setChecked(false);
        auto *effort = widget->findChild<QComboBox *>("agentThinkingEffort");
        QVERIFY(effort); effort->setCurrentIndex(effort->findData("off"));
        QSignalSpy finished(runner, &AgentTaskRunner::finished);
        QSignalSpy toolResults(runner, &AgentTaskRunner::toolResultObserved);
        QSignalSpy actions(runner, &AgentTaskRunner::actionCompleted);
        bool unexpectedProposal = false, unchangedOtherInputs = false;
        QObject scope;
        connect(runner, &AgentTaskRunner::toolResultObserved, &scope, [&](const QJsonObject &result) {
            const QString name = result.value("toolName").toString();
            const QString status = result.value("status").toString();
            const QStringList permitted{"native_job_diagnose", "document_inputs", "document_targets",
                "document_propose", "context_query", "native_job", "native_jobs", "native_job_wait"};
            if (!permitted.contains(name)) return;
            const QString safeStatus = QStringList{"ok", "error", "accepted", "rejected", "pending"}.contains(status)
                ? status : QString("other");
            progress("tool:" + name + ":" + safeStatus);
        });
        connect(runner, &AgentTaskRunner::userInputRequested, &scope,
            [&, runner](const QString &id, const QString &, const QJsonArray &) {
                progress("answering-authorized-support-intent");
                QTimer::singleShot(0, runner, [runner, id] {
                    runner->answerQuestion(id, "The intended supports are all three clamped feet: the existing "
                        "Clamped feet (y = 0) group contains all 51 support nodes. Fix global displacement "
                        "X, Y and Z to zero metres for that group only. This exact support repair and one "
                        "rerun are authorized. Keep every other applied input unchanged.");
                });
            });
        connect(runner, &AgentTaskRunner::proposalReady, &scope,
            [&](const QString &, const QString &id, const QJsonObject &preview) {
                const QString command = preview.value("command").toString();
                const auto args = preview.value("arguments").toObject();
                const bool sameDocument = preview.value("target").toObject().value("documentId") == QJsonValue(documentId);
                bool allowed = false;
                if (sameDocument && command == "entity.boundary.set" && repairApprovals == 0 && runApprovals == 0)
                {
                    auto exact = args; exact.remove("timeS");
                    allowed = exact == boundaryArguments && (!args.contains("timeS") || args.value("timeS").toDouble(-1) == 0);
                    if (allowed) ++repairApprovals;
                }
                else if (sameDocument && command == "analysis.run" && repairApprovals == 1 && runApprovals == 0)
                {
                    unchangedOtherInputs = RModelCommandService::stateFingerprint(session->getModel(modelID)) == expectedFingerprint;
                    allowed = unchangedOtherInputs && args.size() == 1 && args.value("warningsAccepted").isBool();
                    if (allowed) ++runApprovals;
                }
                if (!allowed) unexpectedProposal = true;
                progress(allowed ? "exact-preview-approved" : "unexpected-preview-rejected");
                QTimer::singleShot(0, runner, [runner, id, allowed] {
                    runner->authorizePending(id, allowed);
                    if (!allowed) runner->cancel();
                });
            });
        QPointer<QDialog> monitor;
        const auto findFailedMonitor = [&] {
            for (auto *dialog : window->findChildren<QDialog *>("solverMonitorDialog"))
                for (auto *label : dialog->findChildren<QLabel *>())
                    if (dialog->isVisible() && label->text().contains(failedJob))
                    { monitor = dialog; return true; }
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(findFailedMonitor(), 10000);
        QPointer<QPushButton> repair = monitor->findChild<QPushButton *>("solverMonitorRepair");
        QTRY_VERIFY_WITH_TIMEOUT(monitor && repair && repair->isEnabled(), 10000);
        progress("starting-assistant-from-failed-job-monitor");
        QTest::mouseClick(repair, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty(), 600000);
        QVERIFY(!unexpectedProposal);
        QCOMPARE(repairApprovals, 1); QCOMPARE(runApprovals, 1);
        QVERIFY(unchangedOtherInputs);
        QCOMPARE(finished.last()[0].toString(), QString("completed"));
        bool diagnosed = false;
        for (const auto &event : toolResults)
        {
            const auto result = event[0].toJsonObject();
            if (result.value("toolName") == "native_job_diagnose" && result.value("status") == "ok") diagnosed = true;
        }
        QVERIFY(diagnosed);
        for (const auto &value : manager.jobsQuery(0, 200).value("jobs").toArray())
        {
            const auto job = value.toObject();
            if (job.value("jobId").toString() != failedJob
                && job.value("sourceRuntimeStamp").toObject().value("documentId") == QJsonValue(documentId))
                repairedJob = job.value("jobId").toString();
        }
        QVERIFY(!repairedJob.isEmpty()); QVERIFY(repairedJob != failedJob);
        progress("corrected-job-observed");
        QTRY_COMPARE_WITH_TIMEOUT(manager.jobQuery(repairedJob).value("state").toString(), QString("succeeded"), 300000);
        progress("corrected-job-succeeded");
        QCOMPARE(manager.jobQuery(failedJob).value("state").toString(), QString("failed"));
        const QJsonObject report{{"schema", "range.live-native-repair-rehearsal/v1"}, {"model", modelName},
            {"failedJobId", failedJob}, {"failedState", "failed"}, {"repairedJobId", repairedJob},
            {"repairedState", "succeeded"}, {"supportNodes", 51}, {"threads", 4},
            {"boundaryArguments", boundaryArguments}, {"nativeJobDiagnosed", diagnosed},
            {"otherInputsUnchangedBeforeRerun", unchangedOtherInputs}, {"actions", actions.size()}};
        const QByteArray bytes = QJsonDocument(report).toJson();
        QVERIFY(!bytes.contains(apiKey.toUtf8()));
        QFile evidence(evidencePath); QVERIFY(evidence.open(QIODevice::WriteOnly));
        QCOMPARE(evidence.write(bytes), qint64(bytes.size()));
    }

    void deepSeekAppliesLiveGuiCommand()
    {
        const auto credentialsPath = qEnvironmentVariable("RANGE_TEST_DEEPSEEK_CREDENTIALS_FILE");
        if (credentialsPath.isEmpty()) QSKIP("Opt-in remote-provider acceptance; credentials remain local.");
        QFile credentials(credentialsPath);
        QVERIFY(credentials.open(QIODevice::ReadOnly));
        QVERIFY(credentials.size() < 65536);
        QString apiKey;
        for (auto line : QString::fromUtf8(credentials.readAll()).split('\n'))
        {
            line = line.trimmed();
            if (line.startsWith("DEEPSEEK_API_KEY=")) apiKey = line.mid(17).trimmed();
        }
        QVERIFY(!apiKey.isEmpty());
        auto *session = Application::instance()->getSession();
        QTemporaryDir conversationWorkspace;
        QVERIFY(conversationWorkspace.isValid());
        QString workspaceError;
        QVERIFY2(session->openProject(conversationWorkspace.path(), &workspaceError), qPrintable(workspaceError));
        session->addModel(fixture("Remote model acceptance"));
        session->setModelSelected(0, true);
        auto *widget = Application::instance()->getMainWindow()->findChild<AgentWidget *>();
        QVERIFY(widget);
        RAgentSettings settings(RAgentSettings::Type::DeepSeek);
        settings.setModel(qEnvironmentVariable("RANGE_TEST_DEEPSEEK_MODEL", settings.getModel()));
        settings.setApiKey(apiKey);
        widget->setProviderSettings(settings);
        if (qEnvironmentVariableIsSet("RANGE_TEST_DEEPSEEK_STREAM"))
        {
            auto *streaming = widget->findChild<QCheckBox *>("agentStreamResponses");
            QVERIFY(streaming);
            streaming->setChecked(true);
        }
        auto *effort = widget->findChild<QComboBox *>("agentThinkingEffort");
        QVERIFY(effort);
        const auto effortName = qEnvironmentVariable("RANGE_TEST_DEEPSEEK_EFFORT", "off");
        const int effortIndex = effort->findData(effortName);
        QVERIFY(effortIndex >= 0); effort->setCurrentIndex(effortIndex);
        QSignalSpy finished(widget->taskRunner(), &AgentTaskRunner::finished);
        QSignalSpy applied(widget->taskRunner(), &AgentTaskRunner::actionCompleted);
        QSignalSpy usage(widget, &AgentWidget::providerUsage);
        widget->startTask("For the selected open GUI document, use document_propose to set only modal iterations to 53, keeping method, modes, tolerance and unit exactly as in the supplied live context. This task authorizes that edit. After a successful host result, query context once to verify, then finish with a short summary. Do not use workflow tools or propose additional changes.", true);
        QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty(), 180000);
        QVERIFY2(finished.last().at(0).toString() == "completed", qPrintable(finished.last().at(1).toString()));
        QCOMPARE(finished.last().at(0).toString(), QString("completed"));
        QCOMPARE(applied.size(), 1);
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 53u);
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNModesToExtract(), 2u);
        QVERIFY(session->getModel(0).getUndoStackSize() > 0);
        if (qEnvironmentVariableIsSet("RANGE_TEST_DEEPSEEK_READONLY"))
        {
            const auto acceptedStamp = session->modelCommandStamp(0);
            const auto acceptedProposal = widget->taskRunner()->pendingProposal();
            auto *composer = widget->findChild<QPlainTextEdit *>("agentGoal");
            QVERIFY(composer);
            composer->setPlainText(QStringLiteral("Preserved main draft during the independent question."));
            widget->startReadOnlyQuestion(QStringLiteral("Using the selected GUI document's current supplied context or document_query, report its modal iteration count. Reply with the decimal integer only. Do not propose or execute changes."));
            auto *readOnly = widget->readOnlyWidget();
            QVERIFY(readOnly);
            QSignalSpy readOnlyFinished(readOnly->taskRunner(), &AgentTaskRunner::finished);
            QSignalSpy readOnlyActions(readOnly->taskRunner(), &AgentTaskRunner::actionCompleted);
            QTRY_COMPARE_WITH_TIMEOUT(readOnlyFinished.size(), 1, 180000);
            QCOMPARE(readOnlyFinished.last().at(0).toString(), QStringLiteral("completed"));
            QCOMPARE(readOnlyFinished.last().at(1).toString().trimmed(), QStringLiteral("53"));
            QCOMPARE(readOnlyActions.size(), 0);
            QCOMPARE(session->modelCommandStamp(0), acceptedStamp);
            QCOMPARE(widget->taskRunner()->pendingProposal(), acceptedProposal);
            QCOMPARE(composer->toPlainText(), QStringLiteral("Preserved main draft during the independent question."));
            QVERIFY(readOnly->conversationId() != widget->conversationId());
            RAgentConversationStore store;
            const auto identity = session->getModelCommandHost()->handle(
                {{"apiVersion", "range.host/v1"}, {"requestId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                 {"operation", "project.query"}, {"parameters", QJsonObject{}}}).value("result").toObject();
            QVERIFY2(store.configure(session->getModelCommandHost()->projectWorkspace(),
                                    identity.value("projectId").toString(), &workspaceError), qPrintable(workspaceError));
            const auto saved = store.exportConversation(readOnly->conversationId(), &workspaceError);
            QVERIFY2(!saved.isEmpty(), qPrintable(workspaceError));
            QVERIFY(!QJsonDocument(saved).toJson(QJsonDocument::Compact).contains(apiKey.toUtf8()));
            qInfo("DeepSeek live read-only answer: source unchanged, no action, independent conversation persisted.");
        }
        if (qEnvironmentVariableIsSet("RANGE_TEST_DEEPSEEK_FOLLOWUP"))
        {
            finished.clear();
            auto *composer = widget->findChild<QPlainTextEdit *>("agentGoal");
            auto *send = widget->findChild<QPushButton *>("agentSend");
            QVERIFY(composer); QVERIFY(send);
            composer->setPlainText("Using our preceding conversation only, what modal iteration count did you just set? Reply with that decimal integer only. Do not call any tools or make changes.");
            send->click();
            QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty(), 180000);
            QCOMPARE(finished.last().at(0).toString(), QString("completed"));
            QCOMPARE(finished.last().at(1).toString().trimmed(), QString("53"));
            QCOMPARE(applied.size(), 1);
        }
        QVERIFY(!usage.isEmpty());
        int tokens = 0;
        for (const auto &entry : usage) tokens += entry.at(0).toJsonObject().value("totalTokens").toInt();
        qInfo("DeepSeek live GUI acceptance: requests=%d total_tokens=%d", int(usage.size()), tokens);
        settings.setApiKey({}); widget->setProviderSettings(settings);
    }

    void deepSeekRunsTrustedRodExperiment()
    {
        const auto credentialsPath = qEnvironmentVariable("RANGE_TEST_DEEPSEEK_CREDENTIALS_FILE");
        if (credentialsPath.isEmpty()) QSKIP("Opt-in live DeepSeek trusted-experiment acceptance; credentials remain local.");
        const auto modelName = qEnvironmentVariable("RANGE_TEST_DEEPSEEK_MODEL");
        if (modelName != QStringLiteral("deepseek-v4-pro"))
            QSKIP("This acceptance requires the explicitly configured DeepSeek Pro model.");
        const auto evidencePath = qEnvironmentVariable("RANGE_TEST_EVIDENCE_EXPORT");
        if (evidencePath.isEmpty()) QSKIP("Set RANGE_TEST_EVIDENCE_EXPORT to preserve the Host and Agent evidence.");

        QFile credentials(credentialsPath);
        QVERIFY(credentials.open(QIODevice::ReadOnly));
        QVERIFY(credentials.size() < 65536);
        QString apiKey;
        for (auto line : QString::fromUtf8(credentials.readAll()).split('\n'))
        {
            line = line.trimmed();
            if (line.startsWith("DEEPSEEK_API_KEY=")) apiKey = line.mid(17).trimmed();
        }
        QVERIFY(!apiKey.isEmpty());

        Session *session = Application::instance()->getSession();
        QTemporaryDir projectWorkspace;
        QVERIFY(projectWorkspace.isValid());
        QString workspaceError;
        qInfo("Trusted rod live acceptance: opening isolated project.");
        QVERIFY2(session->openProject(projectWorkspace.path(), &workspaceError), qPrintable(workspaceError));
        session->addModel(fixture("Disposable trusted rod source"));
        session->setModelSelected(0, true);
        ModelCommandHost *host = session->getModelCommandHost();
        const auto sourceStamp = session->modelCommandStamp(0);
        const QString sourceFingerprint = RModelCommandService::stateFingerprint(session->getModel(0));
        qInfo("Trusted rod live acceptance: source fixture ready.");

        auto *widget = Application::instance()->getMainWindow()->findChild<AgentWidget *>();
        QVERIFY(widget);
        RAgentSettings settings(RAgentSettings::Type::DeepSeek);
        settings.setModel(modelName);
        settings.setApiKey(apiKey);
        widget->setProviderSettings(settings);
        const auto clearProviderKey = qScopeGuard([widget, settings]() mutable {
            settings.setApiKey({});
            widget->setProviderSettings(settings);
        });
        auto *effort = widget->findChild<QComboBox *>("agentThinkingEffort");
        QVERIFY(effort);
        const int effortIndex = effort->findData(qEnvironmentVariable("RANGE_TEST_DEEPSEEK_EFFORT", "off"));
        QVERIFY(effortIndex >= 0);
        effort->setCurrentIndex(effortIndex);
        auto *streaming = widget->findChild<QCheckBox *>("agentStreamResponses");
        QVERIFY(streaming);
        streaming->setChecked(false);

        AgentTaskRunner *runner = widget->taskRunner();
        QVERIFY(runner);
        const QJsonObject expectedProblem = trustedLiveRodProblemSpec();
        const QJsonObject expectedBudgets{{QStringLiteral("solves"), 1},
            {QStringLiteral("repairs"), 0}, {QStringLiteral("modelTurns"), 12}};
        QSignalSpy finished(runner, &AgentTaskRunner::finished);
        QSignalSpy actions(runner, &AgentTaskRunner::actionCompleted);
        QSignalSpy activity(runner, &AgentTaskRunner::toolActivity);
        QSignalSpy observed(runner, &AgentTaskRunner::experimentObserved);
        QSignalSpy assistantMessages(runner, &AgentTaskRunner::assistantMessage);
        QSignalSpy questions(runner, &AgentTaskRunner::userInputRequested);
        QSignalSpy usage(widget, &AgentWidget::providerUsage);
        int proposalCount = 0;
        int acceptedProposalCount = 0;
        QString experimentId;
        QString proposalError;
        QJsonObject acceptedPreview;
        const auto expectedValidation = RTrustedMechanicsService::validate(expectedProblem);
        QVERIFY(expectedValidation.valid);
        const QJsonObject expectedNormalizedProblem = expectedValidation.normalizedSpec;
        QObject approvalScope;
        connect(runner, &AgentTaskRunner::userInputRequested, &approvalScope,
            [runner](const QString &, const QString &, const QJsonArray &) {
                // A live acceptance test cannot answer a physical clarification
                // on the user's behalf. Stop immediately and preserve that fact.
                qInfo("Trusted rod live acceptance: Agent requested clarification; cancelling without guessing.");
                QTimer::singleShot(0, runner, [runner] { runner->cancel(); });
            });
        connect(runner, &AgentTaskRunner::toolActivity, &approvalScope,
            [](const QString &, const QString &, const QString &toolName, const QString &phase,
               const QString &, const QJsonObject &) {
                // Log only fixed tool names and phases; never prompt or tool data.
                qInfo().noquote() << "Trusted rod live acceptance tool activity:" << toolName << phase;
            });
        const auto approvalConnection = connect(runner, &AgentTaskRunner::proposalReady,
            &approvalScope, [&, runner](const QString &origin, const QString &proposalId,
                                        const QJsonObject &preview) {
                ++proposalCount;
                const bool exact = proposalCount == 1 && exactTrustedRodPreview(origin, preview,
                    expectedNormalizedProblem, expectedBudgets, sourceStamp.first, sourceStamp.second);
                if (exact && actions.isEmpty())
                {
                    ++acceptedProposalCount;
                    acceptedPreview = preview;
                    experimentId = preview.value(QStringLiteral("experimentId")).toString();
                    if (experimentId.isEmpty())
                        proposalError = QStringLiteral("Host preview omitted experimentId.");
                }
                else
                {
                    proposalError = QStringLiteral("Rejected unexpected or changed experiment preview.");
                }
                const bool allowed = exact && actions.isEmpty() && !experimentId.isEmpty();
                QTimer::singleShot(0, runner, [runner, proposalId, allowed] {
                    runner->authorizePending(proposalId, allowed);
                    if (!allowed) runner->cancel();
                });
            });

        const auto cancelIfStillActive = qScopeGuard([runner] {
            if (runner->isActive()) runner->cancel();
        });
        qInfo("Trusted rod live acceptance: starting Agent task.");
        widget->startTask(QStringLiteral(
            "Run one fully specified trusted mechanics experiment on a detached candidate. "
            "First call trusted_problem_inspect and trusted_problem_diagnose with scope=candidate, "
            "using the current Host documentId and documentRevision. Use this exact SI ProblemSpec: "
            "axialRod; length 1 m; 4 segments; Steel, source fixture, E=210 GPa, nu=0.3, "
            "density 7850 kg/m3; area 1e-4 m2; static; fixedEnd ux,uy,uz and allNodes uy,uz; "
            "freeEnd point force [1000,0,0] N; no initial conditions; observe freeEnd ux displacement; "
            "requested relative displacement precision 0.01. Never change or solve the source document. "
            "Then call experiment_run with this exact ProblemSpec and budgets solves=1, repairs=0, modelTurns=12. "
            "Wait for the accepted experiment to finish, query it, and report only Host verification facts. "
            "Finish with one JSON object and no markdown: {\"schema\":\"range.agent.report/v1\","
            "\"experimentId\":string,\"result\":\"pass\",\"solves\":1,\"repairs\":0,"
            "\"displacementRelativeError\":number,\"staticResidual\":number,"
            "\"reactionImbalance\":number}. Copy the three numbers from the passing Host VerificationReport."), true);
        qInfo("Trusted rod live acceptance: Agent task submitted.");

        QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty(), 240000);
        if (!questions.isEmpty())
            QFAIL("The Agent requested a physical clarification; this test stopped without inferring an answer.");
        QVERIFY2(finished.last().at(0).toString() == QStringLiteral("completed"),
                 qPrintable(finished.last().at(1).toString()));
        QCOMPARE(proposalCount, 1);
        QCOMPARE(acceptedProposalCount, 1);
        QVERIFY2(proposalError.isEmpty(), qPrintable(proposalError));
        QCOMPARE(actions.size(), 1);
        QCOMPARE(actions.first().at(0).toString(), QStringLiteral("experiment"));
        QCOMPARE(actions.first().at(1).toJsonObject().value(QStringLiteral("experimentId")).toString(), experimentId);
        QVERIFY(!experimentId.isEmpty());

        const QJsonObject queryResponse = host->handle({
            {QStringLiteral("apiVersion"), QStringLiteral("range.host/v1")},
            {QStringLiteral("requestId"), QUuid::createUuid().toString(QUuid::WithoutBraces)},
            {QStringLiteral("operation"), QStringLiteral("experiment.query")},
            {QStringLiteral("parameters"), QJsonObject{{QStringLiteral("experimentId"), experimentId}}}});
        QCOMPARE(queryResponse.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
        const QJsonObject hostSummary = queryResponse.value(QStringLiteral("result")).toObject();
        QCOMPARE(hostSummary.value(QStringLiteral("state")).toString(), QStringLiteral("candidate_ready"));
        QVERIFY(hostSummary.value(QStringLiteral("verificationPassed")).toBool());
        QCOMPARE(hostSummary.value(QStringLiteral("counters")).toObject().value(QStringLiteral("solves")).toInt(), 1);
        QCOMPARE(hostSummary.value(QStringLiteral("counters")).toObject().value(QStringLiteral("repairs")).toInt(), 0);
        bool sawWait = false;
        bool sawQuery = false;
        bool sawReadyObservation = false;
        for (const auto &entry : activity)
        {
            if (entry.at(3).toString() != QStringLiteral("completed")) continue;
            sawWait = sawWait || entry.at(2).toString() == QStringLiteral("experiment_wait");
            sawQuery = sawQuery || entry.at(2).toString() == QStringLiteral("experiment_query");
        }
        for (const auto &entry : observed)
            if (entry.at(1).toString() == experimentId
                && entry.at(2).toJsonObject().value(QStringLiteral("state")).toString()
                    == QStringLiteral("candidate_ready")) sawReadyObservation = true;
        QVERIFY(sawWait);
        QVERIFY(sawQuery);
        QVERIFY(sawReadyObservation);

        const QJsonObject evidence = host->evaluationEvidenceSnapshot(experimentId);
        QCOMPARE(evidence.value(QStringLiteral("schema")).toString(),
                 QStringLiteral("range.trusted-experiment-evidence-snapshot/v1"));
        QCOMPARE(evidence.value(QStringLiteral("experimentId")).toString(), experimentId);
        QCOMPARE(evidence.value(QStringLiteral("sourceRuntimeStamp")).toObject()
                     .value(QStringLiteral("documentId")).toString(), sourceStamp.first);
        QCOMPARE(evidence.value(QStringLiteral("sourceRuntimeStamp")).toObject()
                     .value(QStringLiteral("revision")).toString(), QString::number(sourceStamp.second));
        const QJsonObject childJob = evidence.value(QStringLiteral("childJob")).toObject();
        const QJsonObject solveIdentity = evidence.value(QStringLiteral("latestSolveIdentity")).toObject();
        const QJsonObject verification = evidence.value(QStringLiteral("verificationReport")).toObject();
        QCOMPARE(childJob.value(QStringLiteral("state")).toString(), QStringLiteral("succeeded"));
        QCOMPARE(childJob.value(QStringLiteral("experimentId")).toString(), experimentId);
        QCOMPARE(childJob.value(QStringLiteral("jobId")).toString(), solveIdentity.value(QStringLiteral("jobId")).toString());
        QCOMPARE(childJob.value(QStringLiteral("attemptId")).toString(), evidence.value(QStringLiteral("attemptId")).toString());
        QCOMPARE(verification.value(QStringLiteral("status")).toString(), QStringLiteral("pass"));
        QVERIFY(verification.value(QStringLiteral("passed")).toBool());
        const QJsonObject verificationIdentity = verification.value(QStringLiteral("identity")).toObject();
        for (const QString &key : {QStringLiteral("artifactId"), QStringLiteral("jobId"),
                                   QStringLiteral("inputSnapshotSha256"), QStringLiteral("inputPackageSha256"),
                                   QStringLiteral("sourceSnapshotRef")})
            QCOMPARE(verificationIdentity.value(key), solveIdentity.value(key));
        QCOMPARE(verificationIdentity.value(QStringLiteral("manifestSha256")).toString(),
                 childJob.value(QStringLiteral("resultManifestSha256")).toString());
        const QByteArray verificationBytes = QJsonDocument(verification).toJson(QJsonDocument::Compact);
        QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(verificationBytes, QCryptographicHash::Sha256).toHex()),
                 evidence.value(QStringLiteral("verificationReportSha256")).toString());
        QCOMPARE(session->modelCommandStamp(0), sourceStamp);
        QCOMPARE(RModelCommandService::stateFingerprint(session->getModel(0)), sourceFingerprint);

        const QJsonObject metrics = verification.value(QStringLiteral("metrics")).toObject();
        const double expectedDisplacement = metrics.value(QStringLiteral("displacement")).toObject()
            .value(QStringLiteral("evidence")).toObject().value(QStringLiteral("maximumRelativeError")).toDouble(
                std::numeric_limits<double>::quiet_NaN());
        const double expectedResidual = metrics.value(QStringLiteral("staticResidual")).toObject()
            .value(QStringLiteral("evidence")).toObject().value(QStringLiteral("normalizedResidual")).toDouble(
                std::numeric_limits<double>::quiet_NaN());
        const double expectedReaction = metrics.value(QStringLiteral("reactionBalance")).toObject()
            .value(QStringLiteral("evidence")).toObject().value(QStringLiteral("maximumNormalizedImbalance")).toDouble(
                std::numeric_limits<double>::quiet_NaN());
        QVERIFY(qIsFinite(expectedDisplacement));
        QVERIFY(qIsFinite(expectedResidual));
        QVERIFY(qIsFinite(expectedReaction));
        QVERIFY(!assistantMessages.isEmpty());
        const QString finalReport = assistantMessages.last().at(0).toString();
        const QByteArray reportBytes = finalReport.toUtf8();
        const int reportStart = finalReport.indexOf(QLatin1Char('{'));
        const int reportEnd = finalReport.lastIndexOf(QLatin1Char('}'));
        QJsonParseError parseError;
        const QJsonDocument parsedReport = reportStart >= 0 && reportEnd > reportStart
            ? QJsonDocument::fromJson(finalReport.mid(reportStart, reportEnd - reportStart + 1).toUtf8(), &parseError)
            : QJsonDocument{};
        const QJsonObject modelReport = parsedReport.object();
        const bool reportMatchesHost = parsedReport.isObject()
            && modelReport.value(QStringLiteral("schema")) == QJsonValue(QStringLiteral("range.agent.report/v1"))
            && modelReport.value(QStringLiteral("experimentId")).toString() == experimentId
            && modelReport.value(QStringLiteral("result")) == QJsonValue(QStringLiteral("pass"))
            && modelReport.value(QStringLiteral("solves")).toInt(-1) == 1
            && modelReport.value(QStringLiteral("repairs")).toInt(-1) == 0
            && modelReport.value(QStringLiteral("displacementRelativeError")).isDouble()
            && modelReport.value(QStringLiteral("staticResidual")).isDouble()
            && modelReport.value(QStringLiteral("reactionImbalance")).isDouble()
            && closeReportedMetric(modelReport.value(QStringLiteral("displacementRelativeError")).toDouble(), expectedDisplacement)
            && closeReportedMetric(modelReport.value(QStringLiteral("staticResidual")).toDouble(), expectedResidual)
            && closeReportedMetric(modelReport.value(QStringLiteral("reactionImbalance")).toDouble(), expectedReaction);
        const bool reportContainsCredential = !apiKey.isEmpty() && reportBytes.contains(apiKey.toUtf8());
        QString sanitizedReport = finalReport;
        sanitizedReport.replace(apiKey, QStringLiteral("[REDACTED]"));
        int totalTokens = 0;
        for (const auto &entry : usage) totalTokens += entry.at(0).toJsonObject().value(QStringLiteral("totalTokens")).toInt();
        QJsonObject exported{{QStringLiteral("schema"), QStringLiteral("range.stage8.live-agent-host-evidence/v1")},
            {QStringLiteral("testCase"), QStringLiteral("deepSeekRunsTrustedRodExperiment")},
            {QStringLiteral("provider"), QStringLiteral("DeepSeek")}, {QStringLiteral("model"), modelName},
            {QStringLiteral("sourceUnchanged"), true}, {QStringLiteral("sourceStamp"), QJsonObject{
                {QStringLiteral("documentId"), sourceStamp.first},
                {QStringLiteral("revision"), QString::number(sourceStamp.second)}}},
            {QStringLiteral("approvalBoundary"), QStringLiteral("test harness approved one exact preview in a disposable project")},
            {QStringLiteral("preview"), acceptedPreview}, {QStringLiteral("hostSummary"), hostSummary},
            {QStringLiteral("hostEvidence"), evidence}, {QStringLiteral("agentFinalReport"), sanitizedReport},
            {QStringLiteral("agentReportSha256"), QString::fromLatin1(QCryptographicHash::hash(
                sanitizedReport.toUtf8(), QCryptographicHash::Sha256).toHex())},
            {QStringLiteral("agentReportMatchesHost"), reportMatchesHost},
            {QStringLiteral("agentReportContainedCredential"), reportContainsCredential},
            {QStringLiteral("providerRequests"), usage.size()}, {QStringLiteral("providerTotalTokens"), totalTokens}};
        const QByteArray exportBytes = QJsonDocument(exported).toJson(QJsonDocument::Indented);
        QVERIFY(!exportBytes.contains(apiKey.toUtf8()));
        QSaveFile evidenceFile(evidencePath);
        QVERIFY2(evidenceFile.open(QIODevice::WriteOnly), qPrintable(evidenceFile.errorString()));
        QCOMPARE(evidenceFile.write(exportBytes), qint64(exportBytes.size()));
        QVERIFY2(evidenceFile.commit(), qPrintable(evidenceFile.errorString()));
        qInfo().noquote() << "DeepSeek trusted rod evidence exported; experiment=" << experimentId
                          << "providerRequests=" << usage.size() << "tokens=" << totalTokens
                          << "reportMatchesHost=" << reportMatchesHost;
        QVERIFY(!reportContainsCredential);
        QVERIFY2(reportMatchesHost, qPrintable(QStringLiteral("Agent final report did not match the Host VerificationReport; parse status: %1")
            .arg(parseError.errorString())));
    }

    void deepSeekReplaysQualifiedFourRodPztPrestress()
    {
        const auto evidencePath = qEnvironmentVariable("RANGE_TEST_PZT_PRESTRESS_EVIDENCE");
        const auto credentialsPath = qEnvironmentVariable("RANGE_TEST_DEEPSEEK_CREDENTIALS_FILE");
        const auto modelName = qEnvironmentVariable("RANGE_TEST_DEEPSEEK_MODEL");
        if (evidencePath.isEmpty() || credentialsPath.isEmpty() || modelName != QStringLiteral("deepseek-v4-pro"))
            QSKIP("Opt in with qualified PZT evidence and the explicitly configured DeepSeek Pro provider.");

        QFile evidence(evidencePath);
        QVERIFY(evidence.open(QIODevice::ReadOnly));
        const auto record = QJsonDocument::fromJson(evidence.readAll()).object();
        QCOMPARE(record.value("schema").toString(), QString("range.piezo-representative-case-run/v2"));
        QCOMPARE(record.value("case").toString(), QString("PZT-prestress-LQR-free"));
        QVERIFY(record.value("qualified").toBool());
        const auto originalRecipe = record.value("rawRecipe").toObject();
        auto recipe = originalRecipe;
        const auto recipeBytes = QJsonDocument(originalRecipe).toJson(QJsonDocument::Compact);
        QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(recipeBytes, QCryptographicHash::Sha256).toHex()),
                 record.value("recipeSha256").toString());
        QVERIFY(RPiezoAgentContract::validate(recipe).valid);
        QCOMPARE(recipe.value("family").toString(), QString("axialRod"));
        QCOMPARE(recipe.value("members").toArray().size(), 4);
        QVERIFY(recipe.value("workpoint").toObject().value("available").toBool());
        QCOMPARE(recipe.value("steps").toInt(), 66);
        const auto referenceTrace = record.value("actualNativeFETrace").toArray();
        QCOMPARE(referenceTrace.size(), 67);
        const auto baselinePath = qEnvironmentVariable("RANGE_TEST_PZT_ONLINE_BASELINE");
        const bool refinement = !baselinePath.isEmpty();
        double baselineError = 0;
        QString baselineArtifact;
        constexpr double targetError = 1e-12;
        if (refinement)
        {
            QFile file(baselinePath);
            QVERIFY(file.open(QIODevice::ReadOnly));
            const auto baseline = QJsonDocument::fromJson(file.readAll()).object();
            const auto verification = baseline.value("endpointVerification").toObject();
            baselineError = verification.value("referenceComparison").toObject().value("peakDisplacementErrorM").toDouble();
            baselineArtifact = baseline.value("artifactId").toString();
            QVERIFY(verification.value("referenceIntegrationComputed").toBool());
            QCOMPARE(verification.value("samplesChecked").toInt(), 66);
            QVERIFY(baselineError > targetError && !baselineArtifact.isEmpty());

        }


        QFile credentials(credentialsPath);
        QVERIFY(credentials.open(QIODevice::ReadOnly));
        QVERIFY(credentials.size() < 65536);
        QString apiKey;
        for (auto line : QString::fromUtf8(credentials.readAll()).split('\n'))
        {
            line = line.trimmed();
            if (line.startsWith("DEEPSEEK_API_KEY=")) apiKey = line.mid(17).trimmed();
        }
        QVERIFY(!apiKey.isEmpty());

        const QDir checkout(QDir(QString::fromUtf8(RANGE_WORKFLOW_SOURCE_ROOT)).absoluteFilePath(".."));
        QVERIFY2(QDir(QDir::tempPath()).canonicalPath().startsWith(checkout.canonicalPath() + "/artifacts/"),
                 "Use a checkout-local TMPDIR under artifacts for the live PZT run.");
        const QFileInfo solver(qEnvironmentVariable("RANGE_TEST_PZT_NATIVE_SOLVER"));
        QVERIFY2(solver.isExecutable() && solver.canonicalFilePath().startsWith(checkout.canonicalPath() + "/build/"),
                 "Set RANGE_TEST_PZT_NATIVE_SOLVER to the built checkout-local fea-solver.");
        auto *applicationSettings = Application::instance()->getApplicationSettings();
        const auto previousSolver = applicationSettings->getSolverPath();
        const auto restoreSolver = qScopeGuard([&] { applicationSettings->setSolverPath(previousSolver); });
        applicationSettings->setSolverPath(solver.canonicalFilePath());
        QTemporaryDir workspace;
        QVERIFY(workspace.isValid());
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        auto &manager = SolverManager::getInstance();
        QTRY_VERIFY_WITH_TIMEOUT(manager.getNRunning() == 0 && manager.getNWaiting() == 0, 15000);
        QString workspaceError;
        QVERIFY2(session->openProject(workspace.path(), &workspaceError), qPrintable(workspaceError));
        const auto clearProject = qScopeGuard([session] { session->clear(); });

        Model model;
        static_cast<RModel &>(model) = RPztPrestressFixture::source();
        model.setName("DeepSeek four-rod PZT prestress replay");
        model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        model.getTimeSolver().setInputStartTime(recipe.value("dt").toDouble());
        model.getTimeSolver().setOutputFrequency(1);
        if (refinement)
        {
            const auto previous = RPiezoExperimentService::preview(model, originalRecipe);
            QVERIFY2(previous.valid, qPrintable(previous.message));
            static_cast<RModel &>(model) = previous.candidate;
            recipe = RPiezoExperimentService::recipeFromModel(model);
            QVERIFY(!recipe.isEmpty());
            auto controller = recipe.value("controller").toObject();
            controller["controlEveryFESteps"] = controller.value("controlEveryFESteps").toInt(1) * 2;
            recipe["controller"] = controller;
            recipe["dt"] = recipe.value("dt").toDouble() / 2;
            recipe["steps"] = recipe.value("steps").toInt() * 2;
        }
        session->addModel(model);
        session->setModelSelected(0, true);
        const auto initialStamp = session->modelCommandStamp(0);
        const QString initialFingerprint = RModelCommandService::stateFingerprint(session->getModel(0));

        auto *widget = Application::instance()->getMainWindow()->findChild<AgentWidget *>();
        QVERIFY(widget);
        RAgentSettings settings(RAgentSettings::Type::DeepSeek);
        settings.setModel(modelName);
        settings.setMaxTokens(8192);
        settings.setApiKey(apiKey);
        widget->setProviderSettings(settings);
        const auto clearProviderKey = qScopeGuard([widget, settings]() mutable {
            settings.setApiKey({});
            widget->setProviderSettings(settings);
        });
        auto *effort = widget->findChild<QComboBox *>("agentThinkingEffort");
        auto *streaming = widget->findChild<QCheckBox *>("agentStreamResponses");
        QVERIFY(effort && streaming);
        const int effortIndex = effort->findData(qEnvironmentVariable("RANGE_TEST_DEEPSEEK_EFFORT", "off"));
        QVERIFY(effortIndex >= 0);
        effort->setCurrentIndex(effortIndex);
        streaming->setChecked(false);

        auto *runner = widget->taskRunner();
        QVERIFY(runner);
        QSignalSpy finished(runner, &AgentTaskRunner::finished);
        QSignalSpy actions(runner, &AgentTaskRunner::actionCompleted);
        QSignalSpy activity(runner, &AgentTaskRunner::toolActivity);
        QSignalSpy questions(runner, &AgentTaskRunner::userInputRequested);
        QSignalSpy messages(runner, &AgentTaskRunner::assistantMessage);
        QSignalSpy usage(widget, &AgentWidget::providerUsage);
        const auto completedTool = [&activity](const QString &name) {
            for (const auto &entry : activity)
                if (entry.at(2).toString() == name && entry.at(3).toString() == "completed"
                    && entry.at(5).toJsonObject().value("status").toString()
                        == (name == "piezo_axial_refine_time_grid" ? "accepted" : "ok"))
                    return true;
            return false;
        };
        const QJsonObject runArguments{{"warningsAccepted", true}};
        int proposals = 0;
        int approvals = 0;
        QString epoch;
        QPair<QString, quint64> runStamp;
        QObject approvalScope;
        connect(runner, &AgentTaskRunner::userInputRequested, &approvalScope,
            [runner](const QString &, const QString &, const QJsonArray &) {
                QTimer::singleShot(0, runner, [runner] { runner->cancel(); });
            });
        connect(runner, &AgentTaskRunner::proposalReady, &approvalScope,
            [&](const QString &origin, const QString &id, const QJsonObject &preview) {
                ++proposals;
                const auto stamp = session->getNModels() == 1 ? session->modelCommandStamp(0)
                                                            : QPair<QString, quint64>{};
                const auto target = preview.value("target").toObject();
                const auto command = preview.value("command").toString();
                const auto fingerprint = stamp.first == initialStamp.first
                    ? RModelCommandService::stateFingerprint(session->getModel(0)) : QString{};
                const bool exactSource = origin == "document" && stamp.first == initialStamp.first
                    && target.value("documentId").toString() == stamp.first
                    && preview.value("expectedDocumentRevision") == QJsonValue(double(stamp.second))
                    && preview.value("inputStateFingerprint").toString() == fingerprint
                    && preview.value("requiresHostApproval").toBool();
                const bool configure = proposals == 1 && actions.isEmpty() && stamp == initialStamp
                    && fingerprint == initialFingerprint && command == "piezo.configure-experiment"
                    && preview.value("requiresManualApproval").toBool()
                    && preview.value("submittedArguments").toObject() == recipe
                    && completedTool("piezo_experiment_query")
                    && (refinement || completedTool("piezo_design_inspect"))
                    && !target.value("sessionEpoch").toString().isEmpty();
                const bool run = proposals == 2 && approvals == 1 && actions.size() == 1
                    && actions.first().at(1).toJsonObject().value("command").toString() == "piezo.configure-experiment"
                    && stamp.second > initialStamp.second && target.value("sessionEpoch").toString() == epoch
                    && command == "analysis.run" && preview.value("submittedArguments").toObject() == runArguments
                    && preview.value("sideEffect").toString() == "submit_native_solver_job";
                const bool allowed = exactSource && (configure || run);
                qInfo().noquote() << "Four-rod live proposal" << command
                                  << "approved by fixture:" << allowed;
                if (allowed)
                {
                    ++approvals;
                    if (configure) epoch = target.value("sessionEpoch").toString();
                    if (run) runStamp = stamp;
                }
                QTimer::singleShot(0, runner, [runner, id, allowed] {
                    runner->authorizePending(id, allowed);
                    if (!allowed) runner->cancel();
                });
            });
        const auto cancelTask = qScopeGuard([runner] { if (runner->isActive()) runner->cancel(); });
        QString prompt = QStringLiteral(
            "Replay the supplied qualified synthetic four-rod prestressed PZT LQR-free recipe in the selected "
            "GUI document %1 at revision %2. Treat the recipe JSON below as exact approved input. Do not "
            "infer any physics, substitute an example, adjust numbers or add fields. First read "
            "piezo_experiment_query mode=current, then use piezo_design_inspect with this exact recipe. "
            "Propose only piezo.configure-experiment with the exact JSON as arguments and wait for manual "
            "approval. Continue after the configuration tool result without ending the task. Propose only analysis.run at the actual current revision returned by the configuration "
            "with arguments {\"warningsAccepted\":true} and wait for manual approval. Use native_job_wait "
            "on the returned jobId until the Host reports succeeded. Use native_result_query catalog, channels "
            "and summary to read one actual piezo:port:*:readout:absolute channel, in V or C, for that job. "
            "Then call piezo_verify_result with the exact jobId and terminal artifactId. If a required step "
            "fails, stop. Finish with one JSON object and no Markdown containing jobId, artifactId, "
            "channelId, unit and verificationVerdict copied from the Host.\nExact recipe:\n%3")
            .arg(initialStamp.first, QString::number(initialStamp.second), QString::fromUtf8(recipeBytes));
        if (refinement)
        {
            prompt = QStringLiteral(
                "The verified four-rod prestressed PZT baseline artifact %1 has peak RK4 displacement "
                "error %2 m, above the task target 1e-12 m. The selected GUI document %3 revision %4 "
                "is configured with the original axial LQR recipe. Use piezo_experiment_query mode=current "
                "to confirm it. The only authorized corrective trial is a half-step refinement preserving the "
                "physical interval, control period and all physics. Propose it through piezo_axial_refine_time_grid "
                "using only the current document ID and revision, and wait for manual approval. Then propose "
                "analysis.run with {\"warningsAccepted\":true} at the new revision and wait for manual approval. "
                "Use native_job_wait, native_result_query catalog/channels to identify an absolute piezo readout, "
                "and piezo_verify_result for the exact terminal artifact. Compare the actual new peak displacement "
                "error with the original and the target. Finish with a JSON object containing jobId, artifactId, "
                "channelId, unit and verificationVerdict from the Host.")
                .arg(baselineArtifact, QString::number(baselineError, 'g', 17),
                     initialStamp.first, QString::number(initialStamp.second));
        }
        QVERIFY(prompt.size() <= 16000);
        widget->startTask(prompt, false);

        QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty(), 300000);
        for (const auto &entry : activity)
        {
            const auto facts = entry.at(5).toJsonObject();
            qInfo().noquote() << "Four-rod tool" << entry.at(2).toString() << entry.at(3).toString()
                              << facts.value("status").toString() << facts.value("code").toString();
        }
        qInfo().noquote() << "Four-rod task terminal" << finished.last().at(0).toString()
                          << finished.last().at(1).toString().left(256);
        if (proposals < 2 && !messages.isEmpty())
            qInfo().noquote() << "Four-rod assistant" << messages.last().at(0).toString().left(512);
        QVERIFY(questions.isEmpty());
        QCOMPARE(proposals, 2);
        QCOMPARE(approvals, 2);
        QCOMPARE(actions.size(), 2);
        QVERIFY2(finished.last().at(0).toString() == "completed",
                 qPrintable(finished.last().at(1).toString().left(512)));
        QVERIFY(!usage.isEmpty());
        const auto submitted = actions.last().at(1).toJsonObject();
        QCOMPARE(submitted.value("command").toString(), QString("analysis.run"));
        const QString jobId = submitted.value("jobId").toString();
        QVERIFY(!jobId.isEmpty());
        const QJsonObject binding{{"documentId", runStamp.first}, {"sessionEpoch", epoch},
                                  {"revision", QString::number(runStamp.second)}};
        const auto requestHost = [host](const QString &operation, const QJsonObject &parameters) {
            return host->handle({{"apiVersion", "range.host/v1"},
                {"requestId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                {"operation", operation}, {"parameters", parameters}});
        };
        const auto queried = requestHost("native.job.query", {{"jobId", jobId}});
        QCOMPARE(queried.value("status").toString(), QString("ok"));
        const auto job = queried.value("result").toObject().value("job").toObject();
        QCOMPARE(job.value("jobId").toString(), jobId);
        QCOMPARE(job.value("hostSource").toObject(), binding);
        QCOMPARE(job.value("sourceRuntimeStamp").toObject(), binding);
        QCOMPARE(job.value("state").toString(), QString("succeeded"));
        qInfo().noquote() << "Four-rod live native job succeeded" << jobId;
        QVERIFY(job.value("resultArtifactVerified").toBool());
        QVERIFY(!job.value("resultManifestSha256").toString().isEmpty());

        for (const QString &requiredTool : {QString("piezo_experiment_query"),
                                           refinement ? QString("piezo_axial_refine_time_grid") : QString("piezo_design_inspect"),
                                           QString("native_job_wait"), QString("native_result_query"),
                                           QString("piezo_verify_result")})
            QVERIFY2(completedTool(requiredTool), qPrintable(requiredTool));
        QVERIFY(!messages.isEmpty());
        QJsonObject report;
        const QString answer = messages.last().at(0).toString();
        const auto open = answer.indexOf('{');
        const auto close = answer.lastIndexOf('}');
        if (open >= 0 && close > open)
            report = QJsonDocument::fromJson(answer.mid(open, close - open + 1).toUtf8()).object();
        QCOMPARE(report.value("jobId").toString(), jobId);
        const auto checks = requestHost("native.result.piezoVerification.query",
            {{"jobId", jobId}, {"artifactId", job.value("resultArtifactId")}});
        QVERIFY2(checks.value("status") == QJsonValue("ok"), qPrintable(QJsonDocument(checks).toJson()));
        const auto verification = checks.value("result").toObject().value("verification").toObject();
        QCOMPARE(report.value("verificationVerdict"), verification.value("verdict"));
        QVERIFY2(verification.value("verdict") == QJsonValue("passed"),
                 qPrintable(QJsonDocument(verification).toJson()));
        QCOMPARE(verification.value("samplesChecked").toInt(), refinement ? 132 : 66);
        QVERIFY(verification.value("referenceIntegrationComputed").toBool());
        QVERIFY(verification.value("cumulativeEnergyBalanceComputed").toBool());
        const QString artifactId = report.value("artifactId").toString();
        const QString channelId = report.value("channelId").toString();
        const QString unit = report.value("unit").toString();
        const QString prefix = "piezo:port:";
        const QString suffix = ":readout:absolute";
        QVERIFY(!artifactId.isEmpty() && channelId.startsWith(prefix) && channelId.endsWith(suffix));
        QVERIFY(unit == "V" || unit == "C");
        const auto catalogReply = requestHost("native.result.catalog.query", {{"jobId", jobId}});
        QCOMPARE(catalogReply.value("status").toString(), QString("ok"));
        const auto catalog = catalogReply.value("result").toObject();
        QCOMPARE(catalog.value("artifactId").toString(), artifactId);
        QCOMPARE(catalog.value("sourceRuntimeStamp").toObject(), binding);
        QVERIFY(catalog.value("frameCount").toInt() > 0);
        if (refinement)
        {
            QVERIFY(artifactId != baselineArtifact);
            const auto error = verification.value("referenceComparison").toObject().value("peakDisplacementErrorM");
            QVERIFY(error.isDouble() && error.toDouble() <= targetError && error.toDouble() < baselineError);
            const auto frames = catalog.value("frames").toArray();
            QVERIFY(!frames.isEmpty());
            const auto frame = frames.last().toObject();
            QCOMPARE(frame.value("recordNo").toInt(), 132);
            QVERIFY(frame.value("timeS").isDouble());
            QVERIFY(std::abs(frame.value("timeS").toDouble()
                - referenceTrace.last().toObject().value("time").toDouble()) < 1e-12);
            qInfo().noquote() << "Four-rod live numerical repair passed" << baselineArtifact
                              << artifactId << baselineError << error.toDouble();
            return;
        }
        const QString port = QUrl::fromPercentEncoding(
            channelId.mid(prefix.size(), channelId.size() - prefix.size() - suffix.size()).toLatin1());
        const auto reply = requestHost("native.result.series.query", {{"jobId", jobId},
            {"artifactId", artifactId}, {"channelId", channelId}, {"limit", int(referenceTrace.size() - 1)}});
        QCOMPARE(reply.value("status").toString(), QString("ok"));
        const auto series = reply.value("result").toObject();
        QCOMPARE(series.value("artifactId").toString(), artifactId);
        QCOMPARE(series.value("channelId").toString(), channelId);
        QCOMPARE(series.value("unit").toString(), unit);
        const auto samples = series.value("samples").toArray();
        QCOMPARE(samples.size(), catalog.value("frameCount").toInt());
        for (qsizetype index = 0; index < samples.size(); ++index)
        {
            const auto sample = samples.at(index).toObject();
            const auto recordNo = sample.value("recordNo").toInt(-1);
            QVERIFY(recordNo > 0 && recordNo < referenceTrace.size());
            const auto reference = referenceTrace.at(recordNo).toObject();
            QCOMPARE(sample.value("origin").toObject().value("jobId").toString(), jobId);
            QVERIFY(sample.value("timeS").isDouble() && reference.value("time").isDouble());
            QVERIFY(std::abs(sample.value("timeS").toDouble() - reference.value("time").toDouble()) < 1e-12);
            bool matched = false;
            for (const auto &entry : reference.value("actualAcceptedElectrical").toArray())
            {
                const auto electrical = entry.toObject();
                if (electrical.value("portId").toString() != port) continue;
                QVERIFY(sample.value("value").isDouble() && electrical.value("absoluteValue").isDouble());
                const double expected = electrical.value("absoluteValue").toDouble();
                QVERIFY(std::abs(sample.value("value").toDouble() - expected)
                        <= 1e-9 * qMax(std::abs(expected), 1e-12));
                matched = true;
                break;
            }
            QVERIFY(matched);
        }
        qInfo().noquote() << "Four-rod live reference matched" << artifactId << channelId
                          << unit << samples.size() << "samples";
    }

    void deepSeekGeneratesValidatedExtension()
    {
        const auto credentialsPath = qEnvironmentVariable("RANGE_TEST_DEEPSEEK_CREDENTIALS_FILE");
        if (credentialsPath.isEmpty()) QSKIP("Opt-in remote extension acceptance; credentials remain local.");
        QFile credentials(credentialsPath);
        QVERIFY(credentials.open(QIODevice::ReadOnly));
        QVERIFY(credentials.size() < 65536);
        QString apiKey;
        for (auto line : QString::fromUtf8(credentials.readAll()).split('\n'))
            if (line.trimmed().startsWith("DEEPSEEK_API_KEY=")) apiKey = line.trimmed().mid(17).trimmed();
        QVERIFY(!apiKey.isEmpty());
        QTemporaryDir directory(qEnvironmentVariable("RANGE_TEST_EXTENSION_OUTPUT",
            QDir::tempPath() + "/range-agent-extension-XXXXXX"));
        QVERIFY(directory.isValid());
        if (qEnvironmentVariableIsSet("RANGE_TEST_EXTENSION_OUTPUT")) directory.setAutoRemove(false);
        auto *window = Application::instance()->getMainWindow();
        auto *workflow = window->findChild<WorkflowWidget *>();
        auto *widget = window->findChild<AgentWidget *>();
        QVERIFY(workflow); QVERIFY(widget);
        auto config = WorkflowProcess::defaultConfiguration(directory.path());
        config.trustedExtensions = true;
        workflow->openWorkspace(config);
        auto *service = workflow->transport();
        QTRY_VERIFY_WITH_TIMEOUT(service->isReady(), 15000);
        RAgentSettings settings(RAgentSettings::Type::DeepSeek);
        settings.setApiKey(apiKey); widget->setProviderSettings(settings);
        QSignalSpy finished(widget->taskRunner(), &AgentTaskRunner::finished);
        QSignalSpy usage(widget, &AgentWidget::providerUsage);
        int approvals = 0;
        QObject approvalScope;
        // This opt-in test explicitly authorizes staging in its disposable workspace.
        // Production proposals still require the user's review button.
        const auto approvalConnection = connect(widget->taskRunner(), &AgentTaskRunner::proposalReady,
            &approvalScope, [&, runner = widget->taskRunner()](const QString &origin, const QString &id, const QJsonObject &preview) {
                const bool allowed = origin == "extension" && preview.value("normalized").toObject().value("command") == "extension.stage";
                if (allowed) ++approvals;
                QTimer::singleShot(0, runner, [runner, id, allowed] { runner->authorizePending(id, allowed); });
            });
        widget->startTask("Create one new Python numeric-series-statistics extension named acceptance.generated, version 1.0.0, in the connected workspace. First read workflow_capabilities, schema_get for range.extension/v1/manifest, and knowledge_query for extension. Generate your own process(series) source to compute sample RMS, peakAbs and earliest peakTime with explicit unchanged units; use scaled RMS to avoid overflow. Generate at least one numerical test case (tests is an object with cases, each case has id, input and expected). Propose only extension.stage with manifest, source and tests. Wait for the staged job using workflow_wait, then finish. Do not validate, activate, run, rollback or change GUI documents; the acceptance host will do those separately. No third-party imports, file access, network or subprocesses.", false);
        QTRY_VERIFY_WITH_TIMEOUT(!finished.isEmpty(), 300000);
        disconnect(approvalConnection);
        QVERIFY2(finished.last().at(0).toString() == "completed", qPrintable(finished.last().at(1).toString()));
        QCOMPARE(finished.last().at(0).toString(), QString("completed"));
        QCOMPARE(approvals, 1);
        qInfo().noquote() << "Generated extension workspace:" << directory.path();
        settings.setApiKey({}); widget->setProviderSettings(settings);
        int tokens = 0;
        for (const auto &entry : usage) tokens += entry.at(0).toJsonObject().value("totalTokens").toInt();
        qInfo("DeepSeek generated extension: requests=%d total_tokens=%d", int(usage.size()), tokens);

        QString rpcError;
        const auto rpc = [&](const QString &operation, const QJsonObject &parameters = QJsonObject{}) {
            QEventLoop loop;
            QJsonObject result;
            QString id;
            rpcError.clear();
            const auto success = connect(service, &WorkflowProcess::replyReceived, &loop,
                [&](const QString &received, const QString &, const QJsonObject &value) {
                    if (received == id) { result = value; loop.quit(); }
                });
            const auto failure = connect(service, &WorkflowProcess::requestFailed, &loop,
                [&](const QString &received, const QString &, const QString &code, const QString &message) {
                    if (received == id) { rpcError = code + ": " + message; loop.quit(); }
                });
            QTimer timer;
            timer.setSingleShot(true);
            connect(&timer, &QTimer::timeout, &loop, [&] { rpcError = "RPC timeout"; loop.quit(); });
            id = service->request(operation, parameters); timer.start(30000); loop.exec();
            disconnect(success); disconnect(failure);
            return result;
        };
        const auto listing = rpc("extension.list", {{"extensionId", "acceptance.generated"}});
        QVERIFY2(rpcError.isEmpty(), qPrintable(rpcError));
        const auto entries = listing.value("extensions").toArray();
        QCOMPARE(entries.size(), 1);
        const auto candidates = entries.first().toObject().value("candidates").toArray();
        QCOMPARE(candidates.size(), 1);
        const auto candidate = candidates.first().toObject();
        const QJsonObject identity{{"candidateId", candidate.value("candidateId")}, {"bundleHash", candidate.value("bundleHash")}};
        const auto execute = [&](const QString &command, const QJsonObject &parameters) {
            const auto project = rpc("project.query");
            if (!rpcError.isEmpty()) return QJsonObject{};
            const auto preview = rpc("command.preview", {{"command", command}, {"parameters", parameters}, {"expectedRevision", project.value("revision")}});
            if (!rpcError.isEmpty()) return QJsonObject{};
            const auto approval = rpc("host.approve", {{"previewId", preview.value("previewId")}, {"previewHash", preview.value("previewHash")}});
            if (!rpcError.isEmpty()) return QJsonObject{};
            const auto submitted = rpc("command.execute", {{"previewId", preview.value("previewId")}, {"approvalToken", approval.value("approvalToken")}});
            if (!rpcError.isEmpty()) return QJsonObject{};
            QElapsedTimer deadline; deadline.start();
            QJsonObject job;
            while (deadline.elapsed() < 30000) {
                job = rpc("jobs.query", {{"jobId", submitted.value("jobId")}}).value("job").toObject();
                if (!rpcError.isEmpty()) return QJsonObject{};
                const auto state = job.value("state").toString();
                if (state != "queued" && state != "running" && state != "cancelling") return job;
                QTest::qWait(30);
            }
            rpcError = "Job timeout"; return job;
        };
        const auto validation = execute("extension.validate", identity);
        QVERIFY2(rpcError.isEmpty(), qPrintable(rpcError));
        QVERIFY2(validation.value("state") == "succeeded", QJsonDocument(validation).toJson().constData());
        const auto activation = execute("extension.activate", identity);
        QVERIFY2(activation.value("state") == "succeeded", QJsonDocument(activation).toJson().constData());
        const QJsonObject series{{"times", QJsonArray{0, 1}}, {"values", QJsonArray{3, 4}}, {"timeUnit", "s"}, {"valueUnit", "m"}};
        const auto run = execute("extension.run", {{"extensionId", "acceptance.generated"}, {"bundleHash", candidate.value("bundleHash")}, {"series", series}});
        QVERIFY2(run.value("state") == "succeeded", QJsonDocument(run).toJson().constData());
        const auto metrics = run.value("result").toObject().value("metrics").toObject();
        QVERIFY(qAbs(metrics.value("rms").toDouble() - 3.5355339059327378) < 1e-12);
        QCOMPARE(metrics.value("peakAbs").toDouble(), 4.0);
        QCOMPARE(metrics.value("peakTime").toDouble(), 1.0);
        QCOMPARE(metrics.value("valueUnit").toString(), QString("m"));
        qInfo("Generated extension independently validated, activated and executed successfully.");
        service->stop();
        QTRY_VERIFY_WITH_TIMEOUT(service->isStopped(), 5000);
    }
#endif

    void generatedExtensionRunsThroughGui()
    {
        const auto workspace = qEnvironmentVariable("RANGE_TEST_GENERATED_EXTENSION_WORKSPACE");
        if (workspace.isEmpty()) QSKIP("Opt-in GUI acceptance of the retained real-model-generated candidate.");
        auto *window = Application::instance()->getMainWindow();
        auto *workflow = window->findChild<WorkflowWidget *>();
        auto *widget = window->findChild<ExtensionWidget *>();
        QVERIFY(workflow); QVERIFY(widget);
        auto config = WorkflowProcess::defaultConfiguration(workspace);
        config.trustedExtensions = true;
        workflow->openWorkspace(config);
        QTRY_VERIFY_WITH_TIMEOUT(workflow->transport()->isReady(), 15000);
        auto *tree = widget->findChild<QTreeWidget *>("extensionList");
        QVERIFY(tree);
        const auto activeItem = [&]() -> QTreeWidgetItem * {
            QTreeWidgetItemIterator it(tree);
            while (*it) {
                auto *item = *it;
                if (item->text(0) == "Version 1.0.0" && item->text(1) == "active") return item;
                ++it;
            }
            return nullptr;
        };
        QTRY_VERIFY_WITH_TIMEOUT(activeItem(), 15000);
        tree->setCurrentItem(activeItem());
        auto *times = widget->findChild<QPlainTextEdit *>("extensionSeriesTimes");
        auto *values = widget->findChild<QPlainTextEdit *>("extensionSeriesValues");
        auto *unit = widget->findChild<QComboBox *>("extensionValueUnit");
        auto *run = widget->findChild<QPushButton *>("extensionRun");
        auto *approve = widget->findChild<QPushButton *>("extensionApprove");
        auto *metrics = widget->findChild<QTableWidget *>("extensionMetrics");
        QVERIFY(times && values && unit && run && approve && metrics);
        times->setPlainText("0, 1"); values->setPlainText("3, 4"); unit->setCurrentText("m");
        QTRY_VERIFY_WITH_TIMEOUT(run->isEnabled(), 15000);
        run->click();
        QTRY_VERIFY_WITH_TIMEOUT(approve->isEnabled(), 15000);
        approve->click();
        QTRY_VERIFY_WITH_TIMEOUT(metrics->rowCount() == 3 && metrics->item(0, 1)
            && qAbs(metrics->item(0, 1)->text().toDouble() - 3.5355339059327378) < 1e-9, 30000);
        QCOMPARE(metrics->item(0, 2)->text(), QString("m"));
        QCOMPARE(metrics->item(1, 1)->text().toDouble(), 4.0);
        QCOMPARE(metrics->item(2, 1)->text().toDouble(), 1.0);
        qInfo("Real-model-generated extension ran through the GUI preview, approval and result table.");
        workflow->transport()->stop();
        QTRY_VERIFY_WITH_TIMEOUT(workflow->transport()->isStopped(), 5000);
    }

    void solverPublicationDoesNotOverwriteNewerEdits()
    {
        QTemporaryDir directory;
        auto *session = Application::instance()->getSession();
        auto source = fixture("publication");
        const QString sourcePath = directory.filePath("source.rbm");
        ModelIO::save(source, sourcePath, true);
        ModelIO::open(source, sourcePath);
        session->addModel(source);
        session->addModel(fixture("Other document with history"));
        auto *host = session->getModelCommandHost();
        QCOMPARE(host->execute(0, request(host->query(0), 33)).value("status").toString(), QString("accepted"));
        QCOMPARE(host->execute(1, request(host->query(1), 44)).value("status").toString(), QString("accepted"));
        const auto previousHistory = session->getModel(0).getUndoStackSize();
        const auto otherHistory = session->getModel(1).getUndoStackSize();
        const auto stamp = session->modelCommandStamp(0);
        auto result = source;
        RVariable displacement(R_VARIABLE_DISPLACEMENT, R_VARIABLE_APPLY_NODE);
        displacement.resize(3, result.getNNodes());
        result.addVariable(displacement);
        result.getProblemSetup().getModalSetup().setNIterations(58);
        result.setFileName(directory.filePath("result.rbm"));
        QSignalSpy events(session, &Session::solverResultAvailable);
        QString error;
        QVERIFY(session->acceptSolverResult(stamp, result, result.getFileName(), &error));
        QVERIFY2(error.isEmpty(), qPrintable(error));
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 58u);
        QCOMPARE(session->getModel(0).getFileName(), source.getFileName());
        QVERIFY(session->getModel(0).getUndoStackSize() > 0);
        QCOMPARE(session->getModel(0).getUndoStackSize(), previousHistory + 1);
        QCOMPARE(session->getModel(1).getUndoStackSize(), otherHistory);
        QCOMPARE(session->getModel(1).getProblemSetup().getModalSetup().getNIterations(), 44u);
        QVERIFY(!session->acceptSolverResult(stamp, source, source.getFileName(), &error));
        QVERIFY(error.isEmpty());
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 58u);
        QCOMPARE(events.count(), 2);
        QCOMPARE(events.last().at(3).toBool(), false);
        session->setModelSelected(0, true);
        auto *actions = Application::instance()->getActionList();
        actions->processAvailability();
        actions->getAction(Action::ACTION_GEOMETRY_UNDO)->trigger();
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 33u);
        actions->processAvailability();
        actions->getAction(Action::ACTION_GEOMETRY_REDO)->trigger();
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 58u);
        QVERIFY(!session->getModel(0).hasStaleResults());
        const auto solved = session->modelCommandStamp(0);
        session->storeCurentModelVersion(0, QStringLiteral("Change analysis input"));
        session->getModel(0).getProblemSetup().getModalSetup().setNIterations(60);
        session->setProblemChanged(0);
        QVERIFY(session->getModel(0).hasStaleResults());
        QVERIFY(session->getModel(0).getNVariables() > 0);
        QVERIFY(!session->getModel(1).hasStaleResults());
        Model savedWithOldResults = session->getModel(0);
        const QString retainedPath = directory.filePath("saved-with-old-results.rbm");
        ModelIO::save(savedWithOldResults, retainedPath, false);
        Model reopenedWithOldResults;
        ModelIO::open(reopenedWithOldResults, retainedPath);
        QVERIFY(reopenedWithOldResults.hasUnverifiedResults());
        QCOMPARE(reopenedWithOldResults.getNVariables(), session->getModel(0).getNVariables());
        QVERIFY(!session->acceptSolverResult(solved, result, result.getFileName(), &error));
        QVERIFY(session->getModel(0).hasStaleResults());
        actions->processAvailability();
        actions->getAction(Action::ACTION_GEOMETRY_UNDO)->trigger();
        QVERIFY(!session->getModel(0).hasStaleResults());
        actions->processAvailability();
        actions->getAction(Action::ACTION_GEOMETRY_REDO)->trigger();
        QVERIFY(session->getModel(0).hasStaleResults());
        QVERIFY(session->acceptSolverResult(session->modelCommandStamp(0), result, result.getFileName(), &error));
        QVERIFY(!session->getModel(0).hasStaleResults());
        session->clear();
        session->addModel(fixture("new incarnation"));
        QVERIFY(!session->acceptSolverResult(stamp, result, result.getFileName(), &error));
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 12u);
    }

    void workflowPanelRunsAndResumesRealBeam()
    {
        QTemporaryDir directory;
        const int testSteps = qEnvironmentVariableIntValue("RANGE_TEST_CONTROL_STEPS") > 0
            ? qBound(20, qEnvironmentVariableIntValue("RANGE_TEST_CONTROL_STEPS"), 100) : 20;
        auto *widget = Application::instance()->getMainWindow()->findChild<WorkflowWidget *>();
        QVERIFY(widget);
        const auto config = WorkflowProcess::defaultConfiguration(directory.path());
        QSignalSpy errors(widget->transport(), &WorkflowProcess::serviceError);
        QSignalSpy accepted(widget, &WorkflowWidget::jobAccepted);
        QSignalSpy results(widget, &WorkflowWidget::resultDisplayed);
        auto *monitor = widget->findChild<ControlMonitorWidget *>();
        QVERIFY(monitor);
        QSignalSpy samples(monitor, &ControlMonitorWidget::samplesUpdated);
        widget->openWorkspace(config);
        QTRY_VERIFY_WITH_TIMEOUT(widget->transport()->isReady(), 15000);
        widget->previewCommand("workflow.configure", {{"model", "cantilever-beam"},
            {"dt", .005}, {"steps", testSteps}, {"targetDamping", .1}});
        QTRY_VERIFY_WITH_TIMEOUT(!widget->currentPreview().isEmpty(), 15000);
        widget->applyPreview();
        QTRY_VERIFY_WITH_TIMEOUT(!results.isEmpty(), 15000);
        results.clear();
        widget->previewCommand("workflow.run", {{"mode", "both"}, {"independentReference", true}});
        QTRY_VERIFY_WITH_TIMEOUT(!widget->currentPreview().isEmpty(), 15000);
        widget->applyPreview();
        QTRY_VERIFY_WITH_TIMEOUT(!results.isEmpty(), 60000);
        auto first = results.last().at(0).toJsonObject();
        QCOMPARE(first.value("totalSteps").toInt(), testSteps);
        QVERIFY(first.contains("active")); QVERIFY(first.contains("passive"));
        QVERIFY(first.value("active").toObject().value("maxDisplacementErrorM").toDouble() < 1e-8);
        QTRY_VERIFY_WITH_TIMEOUT(monitor->sampleCount() >= testSteps, 5000);
        QCOMPARE(monitor->currentJob(), first.value("jobId").toString());
        bool sawRunningSamples = false;
        for (const auto &event : samples)
            sawRunningSamples |= event.at(1).toInt() > 0 && event.at(2).toString() == "running";
        QVERIFY2(sawRunningSamples, "Native samples must arrive before the job finishes");
        auto *table = widget->findChild<QTableWidget *>("workflowResults");
        QVERIFY(table); QCOMPARE(table->rowCount(), 5);
        results.clear();
        widget->previewCommand("workflow.resume", {{"jobId", first.value("jobId")}, {"additionalSteps", testSteps}});
        QTRY_VERIFY_WITH_TIMEOUT(!widget->currentPreview().isEmpty(), 15000);
        widget->applyPreview();
        QTRY_VERIFY_WITH_TIMEOUT(!results.isEmpty(), 60000);
        const auto resumed = results.last().at(0).toJsonObject();
        QCOMPARE(resumed.value("totalSteps").toInt(), 2 * testSteps);
        QVERIFY(resumed.value("active").toObject().value("maxRotationErrorRad").toDouble() < 1e-8);
        QTRY_VERIFY_WITH_TIMEOUT(monitor->sampleCount() >= testSteps, 5000);
        QCOMPARE(monitor->currentJob(), resumed.value("jobId").toString());
        auto *holdDisplay = monitor->findChild<QPushButton *>("controlHold");
        QVERIFY(holdDisplay); holdDisplay->setChecked(true);
        QVERIFY(holdDisplay->text().contains("Resume")); holdDisplay->setChecked(false);
        const auto render = qEnvironmentVariable("RANGE_TEST_CONTROL_RENDER_OUTPUT");
        if (!render.isEmpty())
        {
            auto *window = Application::instance()->getMainWindow();
            auto *session = Application::instance()->getSession();
            if (session->getNModels() == 0)
            {
                Model model; model.read(config.examples + "/stage10_beam.ram");
                session->addModel(model); session->setModelSelected(0, true);
            }
            window->resize(1600, 1000); window->show();
#if RANGE_ENABLE_AGENT
            window->findChild<QDockWidget *>("agentDock")->raise();
#endif
            window->findChild<QDockWidget *>("controlDock")->show();
            widget->findChild<QTabWidget *>("workflowPages")->setCurrentIndex(0);
            QTest::qWait(200);
            QVERIFY(window->grab().save(render));
            window->hide();
        }
        QCOMPARE(accepted.count(), 3);
        QCOMPARE(errors.count(), 0);
        widget->transport()->stop();
        QTRY_VERIFY_WITH_TIMEOUT(widget->transport()->isStopped(), 5000);
    }

    void cleanup()
    {
        auto *window = Application::instance()->getMainWindow();
#if RANGE_ENABLE_AGENT
        for (auto *agent : window->findChildren<AgentWidget *>()) agent->taskRunner()->cancel();
#endif
        for (auto *workflow : window->findChildren<WorkflowWidget *>())
        {
            workflow->transport()->stop();
            QTRY_VERIFY_WITH_TIMEOUT(workflow->transport()->isStopped(), 5000);
        }
        QTRY_VERIFY_WITH_TIMEOUT(!ModelCommandHost::isBusy(), 15000);
        Application::instance()->getSession()->clear();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
    }

    void approvedPlanarPolygonCreatesOneDocumentFromEmptyProject()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        QCOMPARE(session->getNModels(), 0u);
        QTemporaryDir workspaces;
        QVERIFY(workspaces.isValid());
        const QString originalPath = workspaces.filePath("original");
        const QString clonePath = workspaces.filePath("clone");
        const QString previousPath = session->projectWorkspace();
        const auto restore = qScopeGuard([&] {
            session->clear();
            session->openProject(previousPath);
        });
        QString error;
        QVERIFY2(session->openProject(originalPath, &error), qPrintable(error));
        const QString originalProjectId = session->getProjectCatalog()->projectId();
        // At this stage the empty catalog is entirely described by its manifest.
        // Clone its project ID before it records any operation in the original location.
        QVERIFY(QDir().mkpath(clonePath));
        QVERIFY(QFile::copy(QDir(originalPath).filePath("project.json"), QDir(clonePath).filePath("project.json")));
        const auto token = [] { return QUuid::createUuid().toString(QUuid::WithoutBraces); };
        const auto call = [&](const QString &operation, const QJsonObject &parameters) {
            return host->handle({{"apiVersion", "range.host/v1"}, {"requestId", token()},
                                 {"operation", operation}, {"parameters", parameters}});
        };
        QJsonObject parameters{{"command", "planar.model.create"}, {"commandVersion", 1},
            {"arguments", QJsonObject{{"name", "Rectangle"}, {"thicknessM", 0.01}, {"targetEdgeLengthM", 0.25},
                {"verticesM", QJsonArray{QJsonArray{0, 0}, QJsonArray{2, 0}, QJsonArray{2, 1}, QJsonArray{0, 1}}}}}};
        auto withTarget = parameters;
        withTarget.insert("target", QJsonObject{{"documentId", token()}, {"sessionEpoch", host->sessionEpoch()}});
        QCOMPARE(call("command.preview", withTarget).value("code").toString(), QString("INVALID_PARAMETERS"));
        auto withRevision = parameters;
        withRevision.insert("expectedDocumentRevision", 0);
        QCOMPARE(call("command.preview", withRevision).value("code").toString(), QString("INVALID_PARAMETERS"));
        const auto prepared = call("command.preview", parameters);
        QVERIFY2(prepared.value("status") == QJsonValue("preview"), qPrintable(prepared.value("message").toString()));
        const auto receipt = prepared.value("result").toObject();
        QVERIFY(!receipt.value("summary").toObject().isEmpty());
        QCOMPARE(session->getNModels(), 0u);
        const auto previewId = receipt.value("previewId").toString();
        const QJsonObject execution{{"previewId", previewId}, {"idempotencyKey", token()}};
        QCOMPARE(call("command.execute", execution).value("code").toString(), QString("AUTHORIZATION_REQUIRED"));
        QCOMPARE(session->getNModels(), 0u);
        QVERIFY(host->approvePreview(previewId));
        const auto committed = call("command.execute", execution);
        QVERIFY2(committed.value("status") == QJsonValue("accepted"), qPrintable(committed.value("message").toString()));
        const auto created = committed.value("result").toObject();
        QCOMPARE(session->getNModels(), 1u);
        const auto stamp = session->modelCommandStamp(0);
        QCOMPARE(created.value("documentId").toString(), stamp.first);
        QCOMPARE(created.value("documentRevision").toString(), QString::number(stamp.second));
        QCOMPARE(created.value("summary"), receipt.value("summary"));
        QVERIFY(session->getModel(0).getFileName().isEmpty());
        QVERIFY(session->getModel(0).getNSurfaces() > 0);
        QVERIFY(session->isModelSelected(0));
        QVERIFY(!created.value("acceptedSnapshotRef").toObject().value("modelSha256").toString().isEmpty());
        QCOMPARE(call("command.execute", execution).value("result").toObject(), created);
        QCOMPARE(call("command.execute", {{"previewId", previewId}, {"idempotencyKey", token()}}).value("code").toString(), QString("PREVIEW_ALREADY_EXECUTED"));
        QCOMPARE(session->getNModels(), 1u);
        const QJsonObject operationLookup{{"operationId", created.value("operationId")}};
        const QJsonObject keyLookup{{"idempotencyKey", execution.value("idempotencyKey")}};
        QCOMPARE(call("operation.query", operationLookup).value("status").toString(), QString("ok"));
        session->clear();
        const auto verifyIsolated = [&] {
            QCOMPARE(call("operation.query", operationLookup).value("code").toString(), QString("OPERATION_NOT_FOUND"));
            QCOMPARE(call("operation.query", keyLookup).value("code").toString(), QString("OPERATION_NOT_FOUND"));
            QCOMPARE(call("command.execute", execution).value("code").toString(), QString("STALE_PROJECT"));
            QCOMPARE(session->getNModels(), 0u);
        };
        QVERIFY2(session->openProject(clonePath, &error), qPrintable(error));
        QCOMPARE(session->getProjectCatalog()->projectId(), originalProjectId);
        verifyIsolated();
        // Replacing the original project at the same location independently exercises the project ID gate.
        QVERIFY(QDir(workspaces.path()).rename("original", "archived"));
        QVERIFY2(session->openProject(originalPath, &error), qPrintable(error));
        QVERIFY(session->getProjectCatalog()->projectId() != originalProjectId);
        verifyIsolated();
    }

    void readOnlyPlanarAssessmentRecognizesReopenedProjectSnapshot()
    {
        auto *application = Application::instance();
        auto *session = application->getSession();
        auto *host = session->getModelCommandHost();
        auto &manager = SolverManager::getInstance();
        auto *settings = application->getApplicationSettings();
        const auto previousSolver = settings->getSolverPath();
        QString executable = QStringLiteral("fea-solver");
#ifdef Q_OS_WIN
        executable += ".exe";
#endif
        const QFileInfo solver(qEnvironmentVariable("RANGE_TEST_GUI_SOLVER",
            QDir(QCoreApplication::applicationDirPath()).filePath("../fea-solver/" + executable)));
        if (!solver.isExecutable()) QSKIP("This case requires the checkout's built fea-solver.");
        QTemporaryDir files;
        QVERIFY(files.isValid());
        const auto previousProject = session->projectWorkspace();
        const auto restore = qScopeGuard([&] {
            session->clear();
            session->openProject(previousProject);
            settings->setSolverPath(previousSolver);
        });
        settings->setSolverPath(solver.canonicalFilePath());
        QString error;
        QVERIFY2(session->openProject(files.filePath("project"), &error), qPrintable(error));
        const QJsonValue off = QJsonValue::Null;
        const QJsonObject input{{"name", "Rectangle"}, {"thicknessM", 0.01}, {"targetEdgeLengthM", 0.25},
            {"verticesM", QJsonArray{QJsonArray{0, 0}, QJsonArray{2, 0}, QJsonArray{2, 1}, QJsonArray{0, 1}}},
            {"material", QJsonObject{{"youngModulusPa", 210e9}, {"poissonRatio", 0.3}, {"densityKgM3", 7850}}},
            {"boundaries", QJsonArray{
                QJsonObject{{"edgeIndex", 3}, {"kind", "displacement"}, {"values", QJsonArray{0, 0, off}}},
                QJsonObject{{"vertexIndex", 2}, {"kind", "force"}, {"values", QJsonArray{off, -1000, off}}}}}};
        Model model;
        QJsonObject summary;
        QVERIFY2(AgentPlanarModel::create(input, model, summary, error), qPrintable(error));
        model.initializeMeshInput();
        ModelIO::save(model, files.filePath("rectangle.rbm"), false);
        QVERIFY(model.getLoadedSourceBinding());
        auto *project = session->getProjectCatalog();
        const QString persistentId = project->registerDocument(*model.getLoadedSourceBinding(), model.getName(), {}, &error);
        QVERIFY2(!persistentId.isEmpty(), qPrintable(error));
        QVERIFY2(session->openProjectDocument(project->projectId(), persistentId, false, &error), qPrintable(error));
        const auto original = session->modelCommandStamp(0);
        const auto frozen = session->createDocumentSnapshot(0, &error);
        QVERIFY2(!frozen.isEmpty(), qPrintable(error));
        const auto jobId = manager.submitValidated(uint(0), frozen, true, &error);
        QVERIFY2(!jobId.isEmpty(), qPrintable(error));
        // Close the original runtime instance before result publication so the saved input stays clean.
        session->clear();
        QJsonObject job;
        const QStringList terminal{"succeeded", "failed", "cancelled", "interrupted"};
        QTRY_VERIFY_WITH_TIMEOUT(terminal.contains((job = manager.jobQuery(jobId)).value("state").toString()), 90000);
        QVERIFY2(job.value("state") == QJsonValue("succeeded"), qPrintable(job.value("message").toString()));
        QVERIFY2(session->openProjectDocument(project->projectId(), persistentId, false, &error), qPrintable(error));
        QVERIFY(session->modelCommandStamp(0).first != original.first);
        const auto pin = [&] {
            const auto stamp = session->modelCommandStamp(0);
            return QJsonObject{{"documentId", stamp.first}, {"sessionEpoch", host->sessionEpoch()},
                {"documentRevision", double(stamp.second)}, {"persistentProject", session->documentProjectContext(0)}};
        };
        const auto assess = [&](const QJsonObject &pinned) {
            return host->handleReadOnly({{"apiVersion", "range.host/v1"}, {"requestId", QUuid::createUuid().toString(QUuid::WithoutBraces)},
                {"operation", "planar.result.assess"}, {"parameters", QJsonObject{{"jobId", jobId},
                    {"artifactId", job.value("resultArtifactId")}}}}, {pinned});
        };
        const auto reopened = pin();
        const auto first = assess(reopened);
        QVERIFY2(first.value("status") == QJsonValue("ok"), qPrintable(first.value("message").toString()));
        QCOMPARE(first.value("result").toObject().value("sourceRuntimeStamp").toObject().value("documentId").toString(), original.first);
        session->getModel(0).getSurface(0).setThickness(0.02);
        session->setProblemChanged(0);
        QCOMPARE(assess(reopened).value("code").toString(), QString("STALE_SOURCE_SNAPSHOT"));
        const auto changed = pin();
        QVERIFY(changed.value("persistentProject").toObject().value("sourceRevision") != frozen.value("sourceRevision"));
        QCOMPARE(assess(changed).value("code").toString(), QString("READ_ONLY_SCOPE_DENIED"));
    }

    void documentListChangesPreserveEachHistory()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(fixture("First history"));
        QCOMPARE(host->execute(0, request(host->query(0), 31)).value("status").toString(), QString("accepted"));
        const auto firstDepth = session->getModel(0).getUndoStackSize();
        QVERIFY(firstDepth > 0);
        session->addModel(fixture("Second history"));
        QCOMPARE(session->getModel(0).getUndoStackSize(), firstDepth);
        QCOMPARE(host->execute(1, request(host->query(1), 42)).value("status").toString(), QString("accepted"));
        QCOMPARE(host->execute(1, request(host->query(1), 43)).value("status").toString(), QString("accepted"));
        const auto secondDepth = session->getModel(1).getUndoStackSize();
        QVERIFY(secondDepth > firstDepth);
        session->addModel(fixture("Third document"));
        QCOMPARE(session->getModel(1).getUndoStackSize(), secondDepth);
        session->removeModel(0);
        QCOMPARE(session->getModel(0).getName(), QString("Second history"));
        QCOMPARE(session->getModel(0).getUndoStackSize(), secondDepth);
        session->getModel(0).undo(0);
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 42u);
        QCOMPARE(session->getModel(1).getUndoStackSize(), 0u);
    }

    void windowEditHistorySaveReopen()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto *app = Application::instance();
        QVERIFY(app->getMainWindow());
        QVERIFY(!app->getMainWindow()->isVisible());
        auto *session = app->getSession();
        auto *host = session->getModelCommandHost();
        auto first = fixture("first");
        auto second = fixture("second");
        first.write(directory.filePath("first.rbm"));
        second.write(directory.filePath("second.rbm"));
        session->readModels({first.getFileName(), second.getFileName()});
        QTRY_VERIFY_WITH_TIMEOUT(!ModelCommandHost::isBusy(), 15000);
        QCOMPARE(session->getNModels(), 2u);
        session->setModelSelected(0, true);
        session->setModelSelected(1, false);
        auto *tree = app->getMainWindow()->findChild<ProblemTree *>();
        QVERIFY(tree);
        const auto activeIterations = [tree]() -> QSpinBox * {
            for (QTreeWidgetItemIterator row(tree); *row; ++row)
                if (auto *editor = tree->itemWidget(*row, 0))
                    if (auto *spin = editor->findChild<QSpinBox *>("modalIterations")) return spin;
            return nullptr;
        };
        auto *iterations = activeIterations();
        QVERIFY(iterations);
        const auto before = host->query(0);
        QCOMPARE(before.value("modelId"), host->query(0).value("modelId"));
        iterations->setValue(24);
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 24u);
        QCOMPARE(session->getModel(1).getProblemSetup().getModalSetup().getNIterations(), 12u);
        const auto edited = host->query(0);
        QCOMPARE(edited.value("modelId"), before.value("modelId"));
        QVERIFY(edited.value("revision") != before.value("revision"));
        auto stale = request(edited);
        auto preview = stale;
        preview.insert("dryRun", true);
        QCOMPARE(host->execute(0, preview).value("status").toString(), QString("preview"));

        app->getActionList()->processAvailability();
        auto *undo = app->getActionList()->getAction(Action::ACTION_GEOMETRY_UNDO);
        QVERIFY(undo->isEnabled());
        undo->trigger();
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 12u);
        QCOMPARE(host->execute(0, stale).value("status").toString(), QString("rejected"));
        const auto undone = host->query(0);
        QVERIFY(undone.value("modelId") != edited.value("modelId"));
        app->getActionList()->processAvailability();
        auto *redo = app->getActionList()->getAction(Action::ACTION_GEOMETRY_REDO);
        QVERIFY(redo->isEnabled());
        redo->trigger();
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 24u);
        QCOMPARE(host->execute(0, request(undone)).value("status").toString(), QString("rejected"));

        session->setModelSelected(1, true);
        QVERIFY(!activeIterations());
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 24u);
        QCOMPARE(session->getModel(1).getProblemSetup().getModalSetup().getNIterations(), 12u);

        session->setModelSelected(0, false);
        iterations = activeIterations();
        QVERIFY(iterations);
        iterations->setValue(24);
        session->setModelSelected(0, true);
        iterations = activeIterations();
        QVERIFY(iterations); // Identical settings have one active bulk editor.
        iterations->setValue(42);
        for (uint id = 0; id < 2; ++id)
            QCOMPARE(session->getModel(id).getProblemSetup().getModalSetup().getNIterations(), 42u);
        app->getActionList()->processAvailability();
        undo->trigger();
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 24u);
        QCOMPARE(session->getModel(1).getProblemSetup().getModalSetup().getNIterations(), 24u);
        app->getActionList()->processAvailability();
        redo->trigger();
        for (uint id = 0; id < 2; ++id)
            QCOMPARE(session->getModel(id).getProblemSetup().getModalSetup().getNIterations(), 42u);

        session->setModelSelected(1, false);
        stale = request(host->query(0));
        const QString saved = directory.filePath("saved.rbm");
        session->getModel(0).setFileName(saved);
        app->getActionList()->processAvailability();
        QSignalSpy failed(&RJobManager::getInstance(), &RJobManager::jobFailed);
        QSignalSpy finished(&RJobManager::getInstance(), &RJobManager::jobFinished);
        app->getActionList()->getAction(Action::ACTION_MODEL_SAVE)->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(finished.count() + failed.count(), 1, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!ModelCommandHost::isBusy(), 15000);
        QCOMPARE(failed.count(), 0);
        QVERIFY(QFileInfo::exists(saved));
        QCOMPARE(host->execute(0, stale).value("status").toString(), QString("rejected"));
        const auto savedState = host->query(0);
        session->removeModel(0); // Positional ID 0 is now the other document.
        QCOMPARE(host->execute(0, request(savedState)).value("status").toString(), QString("rejected"));
        session->readModels({saved});
        QTRY_VERIFY_WITH_TIMEOUT(!ModelCommandHost::isBusy(), 15000);
        QCOMPARE(session->getNModels(), 2u);
        QCOMPARE(session->getModel(1).getProblemSetup().getModalSetup().getNIterations(), 42u);
        QCOMPARE(host->execute(1, request(savedState)).value("status").toString(), QString("rejected"));
        QVERIFY(host->query(1).value("modelId") != savedState.value("modelId"));

        QFile journal(host->journalPath());
        QVERIFY(journal.open(QIODevice::ReadOnly));
        const auto records = QJsonDocument::fromJson(journal.readAll()).object().value("records").toArray();
        bool published = false, publishedModelBytes = false, auditedUndo = false, auditedRedo = false;
        for (const auto &record : records)
        {
            published |= record.toObject().value("commandId").toString() == "model.artifact.published";
            if (record.toObject().value("commandId").toString() == "model.artifact.published")
            {
                const auto artifact = record.toObject().value("selectionSnapshot").toObject();
                const QString path = artifact.value("outputPath").toString();
                if (QFileInfo(path).canonicalFilePath() != QFileInfo(saved).canonicalFilePath())
                {
                    QFile bytes(path);
                    QVERIFY(bytes.open(QIODevice::ReadOnly));
                    QCOMPARE(artifact.value("outputSha256").toString(),
                        QString::fromLatin1(QCryptographicHash::hash(bytes.readAll(), QCryptographicHash::Sha256).toHex()));
                    publishedModelBytes = true;
                }
            }
            auditedUndo |= record.toObject().value("commandId").toString() == "model.external.undo";
            auditedRedo |= record.toObject().value("commandId").toString() == "model.external.redo";
        }
        QVERIFY(published);
        QVERIFY(publishedModelBytes);
        QVERIFY(auditedUndo);
        QVERIFY(auditedRedo);
    }

    void legacyReloadAndBatchValidation()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(fixture("compatible"));
        auto other = fixture("incompatible");
        other.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        session->addModel(other);
        auto setup = session->getModel(0).getProblemSetup().getModalSetup();
        setup.setNIterations(70);
        QString failure;
        QVERIFY(!host->configureModal({0, 1}, setup, &failure));
        QVERIFY(!failure.isEmpty());
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 12u);
        QCOMPARE(session->getModel(0).getUndoStackSize(), 0u);
        session->setModelSelected(0, true);
        session->setModelSelected(1, true);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!Application::instance()->getMainWindow()->findChild<ProblemTree *>()->findChild<ModalSetupWidget *>());

        auto old = request(host->query(0));
        session->getModel(0).getProblemSetup().getModalSetup().setNIterations(18);
        session->setProblemChanged(0);
        QCOMPARE(host->execute(0, old).value("status").toString(), QString("rejected"));
        old = request(host->query(0));
        session->setModelChanged(0);
        QCOMPARE(host->execute(0, old).value("status").toString(), QString("rejected"));

        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto disk = fixture("reload");
        disk.getProblemSetup().getModalSetup().setNIterations(77);
        disk.write(directory.filePath("reload.rbm"));
        old = request(host->query(0));
        QSignalSpy failed(&RJobManager::getInstance(), &RJobManager::jobFailed);
        QSignalSpy finished(&RJobManager::getInstance(), &RJobManager::jobFinished);
        RJobManager::getInstance().submit(new ModelIO(MODEL_IO_UPDATE, disk.getFileName(), session->getModelPtr(0)));
        QTRY_COMPARE_WITH_TIMEOUT(finished.count() + failed.count(), 1, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!ModelCommandHost::isBusy(), 15000);
        QCOMPARE(failed.count(), 0);
        QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 77u);
        QCOMPARE(host->execute(0, old).value("status").toString(), QString("rejected"));

        // Reload already changed memory if auditing fails: the job must report
        // failure and retire its old revision instead of claiming full success.
        old = request(host->query(0));
        QLockFile auditLock(host->journalPath() + ".lock");
        auditLock.setStaleLockTime(0);
        QVERIFY(auditLock.tryLock(0));
        failed.clear();
        finished.clear();
        auto *reloadJob = new ModelIO(MODEL_IO_UPDATE, disk.getFileName(), session->getModelPtr(0));
        QSignalSpy reloadFailed(reloadJob, &RJob::failed);
        QSignalSpy reloadFinished(reloadJob, &RJob::finished);
        RJobManager::getInstance().submit(reloadJob);
        QTRY_COMPARE_WITH_TIMEOUT(reloadFinished.count() + reloadFailed.count(), 1, 15000);
        QTRY_VERIFY_WITH_TIMEOUT(!ModelCommandHost::isBusy(), 15000);
        auditLock.unlock();
        QCOMPARE(reloadFailed.count(), 1);
        QCOMPARE(host->execute(0, old).value("status").toString(), QString("rejected"));
    }

    void failedCloseAuditIsReportedAndRetried()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(fixture("removed"));
        session->addModel(fixture("remaining"));
        const auto removed = host->query(0);
        const auto remaining = host->query(1);
        QSignalSpy failed(host, &ModelCommandHost::commandRejected);
        QLockFile lock(host->journalPath() + ".lock");
        lock.setStaleLockTime(0);
        QVERIFY(lock.tryLock(0));
        session->removeModel(0);
        QVERIFY(!failed.isEmpty());
        lock.unlock();
        QCOMPARE(host->query(0).value("guiModelIdentity"), remaining.value("guiModelIdentity"));
        host->query(0); // A successful retry must not duplicate the close.
        QFile journal(host->journalPath());
        QVERIFY(journal.open(QIODevice::ReadOnly));
        const auto records = QJsonDocument::fromJson(journal.readAll()).object()["records"].toArray();
        int closes = 0;
        for (const auto &value : records)
        {
            const auto record = value.toObject();
            if (record["commandId"] == QJsonValue("model.session.close")
                && QUuid(record["modelId"].toString()) == QUuid(removed["modelId"].toString())) ++closes;
        }
        QCOMPARE(closes, 1);
    }

    void bothManagersRejectBusyAndQueuedEdits()
    {
        auto *session = Application::instance()->getSession();
        auto *host = session->getModelCommandHost();
        session->addModel(fixture("busy"));
        for (auto *manager : {&RJobManager::getInstance(), static_cast<RJobManager *>(&SolverManager::getInstance())})
        {
            const auto command = request(host->query(0), 91);
            auto gate = std::make_shared<QSemaphore>();
            manager->submit(new GateJob(gate));
            manager->submit(new GateJob(gate));
            QVERIFY(manager->getNWaiting() > 0);
            const auto result = host->execute(0, command);
            gate->release(2); // Release before assertions, so failure cannot strand a worker.
            QCOMPARE(result.value("status").toString(), QString("rejected"));
            QCOMPARE(session->getModel(0).getProblemSetup().getModalSetup().getNIterations(), 12u);
            QTRY_VERIFY_WITH_TIMEOUT(!ModelCommandHost::isBusy(), 15000);
            QCOMPARE(host->query(0).value("busy").toBool(), false);
        }
    }
};

int runGuiHostContextTests(int argc, char **argv);
#if RANGE_ENABLE_AGENT
int runAgentTaskRunnerTests(int argc, char **argv);
int runAgentPlanarWorkflowTests(int argc, char **argv);
int runAgentPlanarLiveTests(int argc, char **argv);
int runAgentReadOnlyRunnerTests(int argc, char **argv);
int runAgentConversationHistoryWidgetTests(int argc, char **argv);
int runAgentObservationBoundaryTests(int argc, char **argv);
#endif
int runTaskPlanWidgetTests(int argc, char **argv);
int runRuntimeControlWidgetTests(int argc, char **argv);
int runSeriesWorkbenchWidgetTests(int argc, char **argv);
int runGeometryCommandWidgetTests(int argc, char **argv);
int runMeshJobControllerTests(int argc, char **argv);
int runMeshBindingWidgetTests(int argc, char **argv);
#if RANGE_ENABLE_AGENT
int runScientificProviderTests(int argc, char **argv);
#endif
int runSolverSnapshotTests(int argc, char **argv);
int runExtensionWidgetTests(int argc, char **argv);
#if RANGE_ENABLE_AGENT
int runAgentEventViewTests(int argc, char **argv);
int runAgentConversationWidgetTests(int argc, char **argv);
#endif
int runProjectSessionTests(int argc, char **argv);
int runNativeJobRegistryTests(int argc, char **argv);
int runGuiModelOperationsTests(int argc, char **argv);
int runNativeResultsWidgetTests(int argc, char **argv);
int runPlanarCanvasTests(int argc, char **argv);
int runPlanarEditTests(int argc, char **argv);
int runCurrentModelWorkflowTests(int argc, char **argv);
int runRecoveryInteractionTests(int argc, char **argv);
int runModelCommitRecoveryTests(int argc, char **argv);
int runPiezoExperimentHistoryTests(int argc, char **argv);
int runPiezoWorkbenchWidgetTests(int argc, char **argv);
int runPiezoSolverRecoveryTests(int argc, char **argv);

namespace
{
int runTrustedFailureSolver(int argc, char **argv)
{
    const QByteArray logArgumentPrefix = QByteArrayLiteral("--log-file=");
    QString logPath;
    for (int i = 1; i < argc; ++i)
    {
        const QByteArray argument(argv[i]);
        if (argument.startsWith(logArgumentPrefix))
        {
            logPath = QString::fromLocal8Bit(argument.mid(logArgumentPrefix.size()));
            break;
        }
    }
    if (logPath.isEmpty()) return 90;
    const QByteArray failureLogMode = qgetenv("RANGE_TEST_TRUSTED_FAILURE_LOG_MODE");
    if (failureLogMode == QByteArrayLiteral("missing")) return 23;

    QFile logFile(logPath);
    if (!logFile.open(QIODevice::WriteOnly | QIODevice::Append)) return 91;
    if (failureLogMode == QByteArrayLiteral("empty")) return 23;
    if (failureLogMode == QByteArrayLiteral("unicode-whitespace-tail"))
    {
        const QByteArray prefix = QByteArrayLiteral("log prefix before the captured tail\n");
        const QByteArray nonBreakingSpace = QByteArray::fromHex("c2a0");
        QByteArray whitespaceTail;
        whitespaceTail.reserve(256 * 1024);
        for (int i = 0; i < 128 * 1024; ++i) whitespaceTail.append(nonBreakingSpace);
        if (logFile.write(prefix) != prefix.size()
            || logFile.write(whitespaceTail) != whitespaceTail.size()
            || !logFile.flush()) return 92;
        return 23;
    }
    if (failureLogMode == QByteArrayLiteral("monitor-pause")) QThread::msleep(3500);
    const QByteArray sentinel = QByteArrayLiteral("TRUSTED_FAILURE_LOG_SENTINEL\n");
    if (logFile.write(sentinel) != sentinel.size() || !logFile.flush()) return 92;
    return 23;
}
}

int main(int argc, char **argv)
{
    // This executable also acts as the deterministic failing solver in GUI tests.
    if (argc == 2 && QByteArray(argv[1]) == "--task-transport-capabilities")
    {
#ifdef Q_OS_LINUX
        std::fputs("range-task-transport:abstract-v1\n", stdout);
#else
        std::fputs("range-task-transport:filesystem-v1\n", stdout);
#endif
        return 0;
    }
    if (argc > 1 && QByteArray(argv[1]).startsWith("--file="))
        return runTrustedFailureSolver(argc, argv);
    if (qEnvironmentVariableIsSet("RANGE_TEST_NATIVE_REPAIR_INPUT") && !qEnvironmentVariableIsSet("QTEST_FUNCTION_TIMEOUT"))
        qputenv("QTEST_FUNCTION_TIMEOUT", "1800000");
    lifecycleBootTrace("main entered");
    const QString runtimeTemplate = qEnvironmentVariable("RANGE_TEST_RUNTIME_TEMPLATE");
    QTemporaryDir settingsDirectory(runtimeTemplate);
    if (!settingsDirectory.isValid()) return 2;
    bool trustedRepairDiagnostics = false;
    for (int i = 1; i < argc; ++i)
        if (QByteArray(argv[i]).startsWith("trustedExperimentAuthorizedMeshRefinementConverges"))
            trustedRepairDiagnostics = true;
    if (qEnvironmentVariableIsSet("RANGE_TEST_PRESERVE_RUNTIME") || trustedRepairDiagnostics)
        settingsDirectory.setAutoRemove(false);
    if (trustedRepairDiagnostics)
    {
        qputenv("RANGE_TEST_TRUSTED_RUNTIME_DIRECTORY", settingsDirectory.path().toUtf8());
        std::fprintf(stderr, "Persistent trusted-repair runtime: %s\n", qPrintable(settingsDirectory.path()));
        std::fflush(stderr);
    }
    QStandardPaths::setTestModeEnabled(true);
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsDirectory.path());
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, settingsDirectory.path());
    {
        QSettings settings(QSettings::IniFormat, QSettings::UserScope, RVendor::familyName(), RVendor::shortName());
        settings.setValue("version", RVendor::version().toString());
        settings.setValue("cloud/softwareCheckUpdates", false);
        settings.setValue("cloud/softwareSendUsageInfo", false);
        settings.setValue("cloud/syncDataDirectory", false);
        // Bound native child parallelism in this isolated test settings directory.
        settings.setValue("application/nThreads", 4);
        const QString solverPath = qEnvironmentVariable("RANGE_TEST_GUI_SOLVER");
        if (!solverPath.isEmpty())
            settings.setValue("application/solverPath", solverPath);
        lifecycleBootTrace("before settings sync");
        settings.sync();
        lifecycleBootTrace("after settings sync");
    }
    // A caller's profile directory would override the isolated test-mode data root.
    qunsetenv("RANGE_APPLICATION_PROFILE_DIR");
    WindowApplication application(argc, argv);
    if (qEnvironmentVariableIsSet("RANGE_LIFECYCLE_TRACE")) RLogger::getInstance().setLevel(R_LOG_LEVEL_TRACE);
    TestGuiModelLifecycle test;
    const bool hostContext = argc > 1 && QByteArray(argv[1]) == "--host-context";
#if RANGE_ENABLE_AGENT
    const bool agentRunner = argc > 1 && QByteArray(argv[1]) == "--agent-runner";
    const bool agentPlanarStudy = argc > 1 && QByteArray(argv[1]) == "--agent-planar-study";
    const bool agentPlanarLive = argc > 1 && QByteArray(argv[1]) == "--agent-planar-live";
    const bool agentReadOnly = argc > 1 && QByteArray(argv[1]) == "--agent-readonly-runner";
    const bool agentHistory = argc > 1 && QByteArray(argv[1]) == "--agent-conversation-history";
    const bool observationBoundaries = argc > 1 && QByteArray(argv[1]) == "--agent-observation-boundaries";
#endif
    const bool taskPlans = argc > 1 && QByteArray(argv[1]) == "--task-plans-widget";
    const bool runtimeControl = argc > 1 && QByteArray(argv[1]) == "--runtime-control-widget";
    const bool seriesWorkbench = argc > 1 && QByteArray(argv[1]) == "--series-workbench-widget";
    const bool geometryCommands = argc > 1 && QByteArray(argv[1]) == "--geometry-command-widget";
    const bool meshJobs = argc > 1 && QByteArray(argv[1]) == "--mesh-job-controller";
    const bool meshBinding = argc > 1 && QByteArray(argv[1]) == "--mesh-binding-widget";
#if RANGE_ENABLE_AGENT
    const bool scientificProvider = argc > 1 && QByteArray(argv[1]) == "--scientific-provider";
#endif
    const bool solverSnapshot = argc > 1 && QByteArray(argv[1]) == "--solver-snapshot";
    const bool extensionWidget = argc > 1 && QByteArray(argv[1]) == "--extension-widget";
#if RANGE_ENABLE_AGENT
    const bool agentEventView = argc > 1 && QByteArray(argv[1]) == "--agent-event-view";
    const bool agentConversation = argc > 1 && QByteArray(argv[1]) == "--agent-conversation";
#endif
    const bool projectSession = argc > 1 && QByteArray(argv[1]) == "--project-session";
    const bool nativeJobs = argc > 1 && QByteArray(argv[1]) == "--native-jobs";
    const bool modelOperations = argc > 1 && QByteArray(argv[1]) == "--model-operations";
    const bool nativeResults = argc > 1 && QByteArray(argv[1]) == "--native-results-widget";
    const bool planarCanvas = argc > 1 && QByteArray(argv[1]) == "--planar-canvas";
    const bool planarEdit = argc > 1 && QByteArray(argv[1]) == "--planar-edit";
    const bool currentModelWorkflow = argc > 1 && QByteArray(argv[1]) == "--current-model-workflow";
    const bool recoveryInteraction = argc > 1 && QByteArray(argv[1]) == "--recovery-interaction";
    const bool modelCommitRecovery = argc > 1 && QByteArray(argv[1]) == "--model-commit-recovery";
    const bool piezoHistory = argc > 1 && QByteArray(argv[1]) == "--piezo-experiment-history";
    const bool piezoWorkbench = argc > 1 && QByteArray(argv[1]) == "--piezo-workbench-widget";
    const bool piezoSolverRecovery = argc > 1 && QByteArray(argv[1]) == "--piezo-solver-recovery";
    bool selectedSuite = hostContext || taskPlans || runtimeControl || seriesWorkbench || geometryCommands
        || meshJobs || meshBinding || solverSnapshot || extensionWidget || projectSession
        || nativeJobs || modelOperations || nativeResults || planarCanvas || planarEdit || currentModelWorkflow || recoveryInteraction
        || modelCommitRecovery || piezoHistory || piezoWorkbench || piezoSolverRecovery;
#if RANGE_ENABLE_AGENT
    selectedSuite = selectedSuite || agentRunner || agentPlanarStudy || agentPlanarLive || agentReadOnly || agentHistory || observationBoundaries
        || agentEventView || agentConversation || scientificProvider;
#endif
    if (selectedSuite)
    {
        for (int i = 1; i < argc - 1; ++i) argv[i] = argv[i + 1];
        --argc; argv[argc] = nullptr;
    }
    const int result = hostContext ? runGuiHostContextTests(argc, argv)
#if RANGE_ENABLE_AGENT
        : agentRunner ? runAgentTaskRunnerTests(argc, argv)
        : agentPlanarStudy ? runAgentPlanarWorkflowTests(argc, argv)
        : agentPlanarLive ? runAgentPlanarLiveTests(argc, argv)
        : agentReadOnly ? runAgentReadOnlyRunnerTests(argc, argv)
        : agentHistory ? runAgentConversationHistoryWidgetTests(argc, argv)
        : observationBoundaries ? runAgentObservationBoundaryTests(argc, argv)
#endif
        : taskPlans ? runTaskPlanWidgetTests(argc, argv)
        : runtimeControl ? runRuntimeControlWidgetTests(argc, argv)
        : seriesWorkbench ? runSeriesWorkbenchWidgetTests(argc, argv)
        : geometryCommands ? runGeometryCommandWidgetTests(argc, argv)
        : meshJobs ? runMeshJobControllerTests(argc, argv)
        : meshBinding ? runMeshBindingWidgetTests(argc, argv)
#if RANGE_ENABLE_AGENT
        : scientificProvider ? runScientificProviderTests(argc, argv)
#endif
        : solverSnapshot ? runSolverSnapshotTests(argc, argv)
        : extensionWidget ? runExtensionWidgetTests(argc, argv)
#if RANGE_ENABLE_AGENT
        : agentEventView ? runAgentEventViewTests(argc, argv)
        : agentConversation ? runAgentConversationWidgetTests(argc, argv)
#endif
        : projectSession ? runProjectSessionTests(argc, argv)
        : nativeJobs ? runNativeJobRegistryTests(argc, argv)
        : modelOperations ? runGuiModelOperationsTests(argc, argv)
        : nativeResults ? runNativeResultsWidgetTests(argc, argv)
        : planarCanvas ? runPlanarCanvasTests(argc, argv)
        : planarEdit ? runPlanarEditTests(argc, argv)
        : currentModelWorkflow ? runCurrentModelWorkflowTests(argc, argv)
        : recoveryInteraction ? runRecoveryInteractionTests(argc, argv)
        : modelCommitRecovery ? runModelCommitRecoveryTests(argc, argv)
        : piezoHistory ? runPiezoExperimentHistoryTests(argc, argv)
        : piezoWorkbench ? runPiezoWorkbenchWidgetTests(argc, argv)
        : piezoSolverRecovery ? runPiezoSolverRecoveryTests(argc, argv) : QTest::qExec(&test, argc, argv);
    application.getSession()->clear();
    delete application.getMainWindow();
    SolverManager::getInstance().stopServer();
    return result;
}

#include "tst_gui_model_lifecycle.moc"
