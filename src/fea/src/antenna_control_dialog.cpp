#include "antenna_control_dialog.h"
#include "antenna_control_views.h"
#include "control_model_bridge.h"
#include "control_project_file.h"

#include <rbl_error.h>
#include <rml_model.h>
#include <rproject_catalog.h>

#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QDoubleValidator>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStandardPaths>
#include <QTableView>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace
{
QStringList installedRoots()
{
    const QDir executable(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    const QString bundle = executable.absoluteFilePath("../..");
    if (executable.dirName() == "MacOS" && QDir(QDir::cleanPath(bundle)).dirName().endsWith(".app"))
    {
        const auto outer = QDir::cleanPath(executable.absoluteFilePath("../../.."));
        QStringList roots{QDir::cleanPath(executable.absoluteFilePath("../Resources")), outer};
        if (QDir(outer).dirName() == "bin")
            roots.append(QDir::cleanPath(QDir(outer).absoluteFilePath("..")));
        return roots;
    }
#endif
    return {QDir::cleanPath(executable.absoluteFilePath(".."))};
}

QString sourceRoot()
{
#ifdef RANGE_WORKFLOW_SOURCE_ROOT
    return QString::fromUtf8(RANGE_WORKFLOW_SOURCE_ROOT);
#else
    return {};
#endif
}

QString checkoutBuildRoot()
{
    const QString source = sourceRoot();
    if (source.isEmpty())
        return {};

    const QDir executable(QCoreApplication::applicationDirPath());
    const auto checkout = QFileInfo(QDir(source).absoluteFilePath("..")).canonicalFilePath();
    if (checkout.isEmpty() || !QFileInfo(QDir(checkout).filePath(".git")).exists())
        return {};
#ifdef Q_OS_WIN
    // A packaged executable under bin must use the files deployed with it.
    if (executable.dirName().compare("bin", Qt::CaseInsensitive) == 0)
        return {};
    constexpr auto pathCase = Qt::CaseInsensitive;
#else
    constexpr auto pathCase = Qt::CaseSensitive;
#endif
    const auto buildPrefix = QDir(checkout).filePath("build") + '/';
    return executable.canonicalPath().startsWith(buildPrefix, pathCase) ? checkout : QString();
}

QString examplePath()
{
    const QString override = qEnvironmentVariable("RANGE_ANTENNA_EXAMPLE_DIR");
    if (!override.isEmpty())
        return QFileInfo(override).absoluteFilePath();
    const auto roots = installedRoots();
    for (const QString &root : roots)
    {
        const QDir candidate(QDir(root).absoluteFilePath("examples/antenna-control"));
        if (candidate.exists("antenna.rbm") || candidate.exists("antenna-ringdown.rcontrol") || candidate.exists("default.json"))
            return candidate.absolutePath();
    }
    if (!checkoutBuildRoot().isEmpty())
        return QDir(sourceRoot()).absoluteFilePath("fea/examples/antenna-control");
    return QDir(roots.front()).absoluteFilePath("examples/antenna-control");
}

struct Runtime
{
    QString python;
    QString modules;
};

Runtime runtimePaths()
{
    Runtime paths;
#ifdef Q_OS_WIN
    const QString privatePython = QStringLiteral("runtime/python/python.exe");
#else
    const QString privatePython = QStringLiteral("runtime/python/bin/python");
#endif
    for (const auto &base : installedRoots())
    {
        const QDir root(base);
        const QString python = root.filePath(privatePython);
        const QString modules = root.filePath("share/range-workflow");
        if (paths.python.isEmpty() && QFileInfo(python).isFile())
            paths.python = python;
        if (paths.modules.isEmpty() && QFileInfo(QDir(modules).filePath("range_workflow/antenna_control.py")).isFile())
            paths.modules = modules;
    }
    if (!checkoutBuildRoot().isEmpty())
    {
        if (paths.modules.isEmpty())
            paths.modules = QDir(sourceRoot()).filePath("range-workflow/python");
#ifdef RANGE_WORKFLOW_DEFAULT_PYTHON
        if (paths.python.isEmpty())
            paths.python = QString::fromUtf8(RANGE_WORKFLOW_DEFAULT_PYTHON);
#endif
    }
#ifndef Q_OS_WIN
    if (paths.python.isEmpty() || !QFileInfo(paths.python).isFile())
        paths.python = QStandardPaths::findExecutable(QStringLiteral("python3"));
#endif
    paths.python = qEnvironmentVariable("RANGE_ANTENNA_PYTHON", paths.python);
    paths.modules = qEnvironmentVariable("RANGE_ANTENNA_MODULE_ROOT", paths.modules);
    return paths;
}

QJsonObject readObject(const QString &path, QString *error = nullptr)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
    {
        if (error)
            *error = file.errorString();
        return {};
    }
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (!document.isObject() && error)
        *error = parseError.error == QJsonParseError::NoError
            ? AntennaControlDialog::tr("Expected a JSON object.") : parseError.errorString();
    return document.object();
}

bool writeFile(const QString &path, const QByteArray &data)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

QJsonObject mergeConfig(QJsonObject original, const QJsonObject &change)
{
    for (auto field = change.begin(); field != change.end(); ++field)
    {
        original[field.key()] = original.value(field.key()).isObject() && field.value().isObject()
            ? QJsonValue(mergeConfig(original.value(field.key()).toObject(), field.value().toObject()))
            : field.value();
    }
    return original;
}

QString displayIds(const QList<int> &ids, QChar prefix)
{
    QStringList result;
    for (int id : ids)
        result.append(prefix + QString::number(id));
    return result.join(", ");
}

QList<int> readIds(const QString &text, QChar prefix, bool *valid = nullptr)
{
    const auto tokens = text.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts);
    QList<int> ids;
    for (QString token : tokens)
    {
        if (token.startsWith(prefix, Qt::CaseInsensitive))
            token.remove(0, 1);
        bool ok;
        const int id = token.toInt(&ok);
        if (!ok || id < 1 || ids.contains(id))
        {
            if (valid)
                *valid = false;
            return {};
        }
        ids.append(id);
    }
    if (valid)
        *valid = !ids.isEmpty();
    return ids;
}

QList<int> arrayIds(const QJsonValue &value)
{
    QList<int> ids;
    for (const auto &id : value.toArray())
        ids.append(id.toInt());
    return ids;
}

QJsonArray idArray(const QList<int> &ids)
{
    QJsonArray result;
    for (int id : ids)
        result.append(id);
    return result;
}

QString displayDirection(QJsonArray components)
{
    if (components.size() != 3)
        components = QJsonArray{0, 0, 1};
    QStringList values;
    for (const auto &component : components)
        values.append(QString::number(component.toDouble(), 'g', 16));
    return values.join(", ");
}

QJsonArray readDirection(const QString &value)
{
    QJsonArray vector;
    const auto parts = value.split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts);
    if (parts.size() != 3)
        return {};
    bool nonzero = false;
    for (const auto &part : parts)
    {
        bool ok;
        const auto component = QLocale::c().toDouble(part, &ok);
        if (!ok || !std::isfinite(component))
            return {};
        nonzero |= component != 0;
        vector.append(component);
    }
    return nonzero ? vector : QJsonArray{};
}

QLabel *plainLabel(const QString &text, QWidget *parent)
{
    auto *label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

QString cleanProcessError(const QByteArray &bytes)
{
    const auto lines = QString::fromUtf8(bytes).trimmed().split('\n', Qt::SkipEmptyParts);
    return lines.isEmpty() ? QString() : lines.constLast().trimmed().left(400);
}
}

class AntennaControlDialog::Impl
{
public:
    explicit Impl(AntennaControlDialog &owner, Start start) : window(owner), trace(&owner), worker(&owner)
    {
        window.setObjectName("antennaControlDialog");
        window.setWindowTitle(tr("Control workbench"));
        window.setProperty("sampleCount", 0);
        window.resize(1160, 835);
        window.setMinimumSize(760, 600);

        auto *layout = new QVBoxLayout(&window);
        layout->setContentsMargins(14, 12, 14, 12);

        auto *actions = new QHBoxLayout;
        run = button(tr("Run"), "antennaRun", actions);
        run->setDefault(true);
        stop = button(tr("Stop"), "antennaStop", actions);
        actions->addStretch();
        open = button(tr("Open project or model…"), "antennaOpenConfig", actions);
        open->setToolTip(tr("Open a control project, a supported Range model, or parameter settings for the current model."));
        save = button(tr("Save project…"), "antennaSaveConfig", actions);
        exportCsv = button(tr("Export traces…"), "antennaExport", actions);
        exportReceipt = button(tr("Export receipt…"), "antennaExportReceipt", actions);
        layout->addLayout(actions);
        source = plainLabel({}, &window);
        source->setObjectName("controlModelSource");
        layout->addWidget(source);

        auto *split = new QSplitter(Qt::Horizontal, &window);
        split->setChildrenCollapsible(false);
        settings = new QTabWidget(split);
        settings->setObjectName("antennaSettings");
        settings->setMinimumWidth(300);
        settings->setMaximumWidth(540);
        addSettings();

        modelViews = new QSplitter(Qt::Vertical, split);
        modelViews->setChildrenCollapsible(false);
        addGeometry(modelViews);
        addScope(modelViews);
        modelViews->setSizes({300, 400});
        split->setSizes({328, 804});
        split->setStretchFactor(1, 1);
        layout->addWidget(split, 1);

        auto *bottom = new QHBoxLayout;
        status = plainLabel({}, &window);
        status->setObjectName("antennaStatus");
        status->setTextInteractionFlags(Qt::TextSelectableByMouse);
        bottom->addWidget(status, 1);
        progress = new QProgressBar(&window);
        progress->setObjectName("antennaProgress");
        progress->setRange(0, 100);
        progress->setValue(0);
        progress->setMaximumWidth(160);
        bottom->addWidget(progress);
        layout->addLayout(bottom);
        summary = plainLabel({}, &window);
        summary->setObjectName("antennaSummary");
        summary->setTextInteractionFlags(Qt::TextSelectableByMouse);
        summary->hide();
        layout->addWidget(summary);

        AntennaControlDialog::connect(run, &QPushButton::clicked, &window, [this] { startRun(); });
        AntennaControlDialog::connect(stop, &QPushButton::clicked, &window, [this] { stopRun(); });
        AntennaControlDialog::connect(open, &QPushButton::clicked, &window, [this] { openConfig(); });
        AntennaControlDialog::connect(save, &QPushButton::clicked, &window, [this] { saveConfig(); });
        AntennaControlDialog::connect(exportCsv, &QPushButton::clicked, &window, [this] { saveTraces(); });
        AntennaControlDialog::connect(exportReceipt, &QPushButton::clicked, &window, [this] { saveReceipt(); });
        AntennaControlDialog::connect(&worker, &QProcess::readyReadStandardOutput, &window, [this] { consume(false); });
        AntennaControlDialog::connect(&worker, &QProcess::readyReadStandardError, &window, [this]
        {
            stderrBuffer += worker.readAllStandardError();
            stderrBuffer = stderrBuffer.right(8192);
        });
        AntennaControlDialog::connect(&worker, &QProcess::finished, &window,
            [this](int code, QProcess::ExitStatus result) { finished(code, result); });
        AntennaControlDialog::connect(&worker, &QProcess::errorOccurred, &window, [this](QProcess::ProcessError error)
        {
            if (error == QProcess::FailedToStart)
                finishState("failed", tr("Could not launch the numerical runtime. %1").arg(worker.errorString()));
        });

        const QDir example(examplePath());
        defaults = readObject(example.filePath("default.json"));
        loading = false;
        source->setText(tr("Open a Range model or a saved control project."));
        updateState("empty", tr("Open a .rbm model or a .rcontrol project to configure its sensors and actuators."));
        if (start == Start::CourseExample)
            openNativeFile(example.filePath("antenna.rbm"), true);
    }

    ~Impl()
    {
        worker.disconnect(&window);
        if (worker.state() != QProcess::NotRunning)
        {
            worker.kill();
            worker.waitForFinished(1000);
        }
        response->setNodalHistory({}, 0);
    }

private:
    using Pick = AntennaGeometryView::Pick;
    struct Field
    {
        QString group;
        QString key;
        QString label;
        QLineEdit *editor;
        bool integer;
        double fallback;
    };

    QPushButton *button(const QString &text, const char *name, QHBoxLayout *row)
    {
        auto *item = new QPushButton(text, &window);
        item->setObjectName(name);
        row->addWidget(item);
        return item;
    }

    QFormLayout *settingsTab(const QString &title)
    {
        auto *area = new QScrollArea(settings);
        auto *panel = new QWidget(area);
        auto *form = new QFormLayout(panel);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form->setFormAlignment(Qt::AlignTop);
        area->setFrameShape(QFrame::NoFrame);
        area->setWidgetResizable(true);
        area->setWidget(panel);
        settings->addTab(area, title);
        return form;
    }

    QLineEdit *edit(QFormLayout *form, const QString &label, const QString &name)
    {
        auto *input = new QLineEdit(form->parentWidget());
        input->setObjectName(name);
        form->addRow(label, input);
        AntennaControlDialog::connect(input, &QLineEdit::textChanged, &window, [this] { markChanged(); });
        return input;
    }

    QComboBox *choice(QFormLayout *form, const QString &label, const QString &name,
                      const QList<QPair<QString, QString>> &options)
    {
        auto *combo = new QComboBox(form->parentWidget());
        combo->setObjectName(name);
        for (const auto &[caption, key] : options)
            combo->addItem(caption, key);
        form->addRow(label, combo);
        AntennaControlDialog::connect(combo, &QComboBox::currentIndexChanged, &window, [this] { markChanged(); });
        return combo;
    }

    QLineEdit *addNumber(QFormLayout *form, const QString &group, const QString &key, const QString &label,
                         double fallback, bool integer = false)
    {
        auto *input = edit(form, label, "antenna_" + key);
        auto *validator = new QDoubleValidator(input);
        validator->setLocale(QLocale::c());
        validator->setNotation(integer ? QDoubleValidator::StandardNotation : QDoubleValidator::ScientificNotation);
        validator->setDecimals(integer ? 0 : -1);
        input->setValidator(validator);
        fields.append({group, key, label, input, integer, fallback});
        return input;
    }

    void addSettings()
    {
        auto *ports = settingsTab(tr("Setup"));
        actuators = edit(ports, tr("Pushrod elements"), "antennaActuatorIds");
        sensors = edit(ports, tr("Sensor elements"), "antennaSensorIds");
        hammer = edit(ports, tr("Load node"), "antennaHammerNode");
        observation = edit(ports, tr("Observation node"), "antennaObservationNode");
        observationDirection = edit(ports, tr("Observation direction X, Y, Z"), "antennaObservationDirection");
        for (auto *entry : {actuators, sensors})
            entry->setPlaceholderText(tr("Element IDs"));
        hammer->setPlaceholderText(tr("Node ID"));
        observation->setPlaceholderText(tr("Use load node"));
        method = choice(ports, tr("Structural solution"), "antennaMethod",
                        {{tr("Full FE tangent"), "full"}, {tr("Modal reduction"), "modal"},
                         {tr("Nonlinear FE"), "nonlinear"}});
        addNumber(ports, {}, "duration_s", tr("Duration (s)"), 2);
        addNumber(ports, {}, "fe_dt_s", tr("FE step (s)"), 0.0005);
        addNumber(ports, {}, "control_dt_s", tr("Control sample (s)"), 0.002);
        addNumber(ports, {}, "output_every_controls", tr("Plot every N samples"), 1, true);
        addNumber(ports, {}, "modal_modes", tr("Plant modes"), 40, true);
        addNumber(ports, "damping", "mass_coefficient_per_s", tr("Mass damping (1/s)"), 0.2);
        addNumber(ports, "damping", "stiffness_coefficient_s", tr("Stiffness damping (s)"), 0.0001);

        auto *device = settingsTab(tr("Pushrod"));
        replacement = choice(device, tr("Mechanical connection"), "antennaReplacement",
                            {{tr("Axial only (EI and GJ released)"), "axial_only"},
                             {tr("Coaxial with lateral guide"), "axial_with_guide"}});
        replacement->setToolTip(tr("The axial-only pushrod replaces the selected beam and releases its bending and torsional stiffness. The guide option retains the original passive flexure and torsion."));
        addNumber(device, {}, "preload_scale", tr("Prestress scale"), 1);
        addNumber(device, "actuator", "active_length_m", tr("Active length (m)"), 0.06);
        addNumber(device, "actuator", "d31_m_per_v", tr("d31 (m/V)"), -180e-12);
        addNumber(device, "actuator", "electrode_spacing_m", tr("Electrode spacing (m)"), 0.0002);
        addNumber(device, "actuator", "active_area_m2", tr("Active area (m²)"), 7.853981633974483e-5);
        addNumber(device, "actuator", "rod_area_m2", tr("Passive rod area (m²)"), 2.8274333882308137e-5);
        addNumber(device, "actuator", "s11e_pa_inv", tr("Elastic compliance (1/Pa)"), 16e-12);
        addNumber(device, "actuator", "relative_permittivity_t", tr("Relative permittivity"), 1700);
        addNumber(device, "actuator", "active_density_kg_m3", tr("Active density (kg/m³)"), 7500);
        addNumber(device, "actuator", "polarity", tr("Polarity (+1 or −1)"), 1, true);

        auto *control = settingsTab(tr("Controller"));
        controller = choice(control, tr("Control law"), "antennaController",
                            {{tr("Automatic"), "auto"}, {tr("Collocated strain-rate feedback"), "collocated"},
                             {tr("Modal observer"), "modal_observer"}});
        addNumber(control, "controller", "gain_v_per_strain_rate", tr("Strain-rate gain (V·s)"), 10000);
        addNumber(control, "controller", "band_low_hz", tr("Band lower limit (Hz)"), 0);
        addNumber(control, "controller", "band_high_hz", tr("Band upper limit (Hz)"), 20);
        addNumber(control, {}, "bias_voltage_v", tr("Bias voltage (V)"), 0);
        addNumber(control, "controller", "voltage_min_v", tr("Minimum voltage (V)"), -150);
        addNumber(control, "controller", "voltage_max_v", tr("Maximum voltage (V)"), 150);
        addNumber(control, "controller", "slew_v_per_s", tr("Voltage slew (V/s)"), 50000);
        addNumber(control, "controller", "driver_rise_time_s", tr("Driver rise time (s)"), 0.0005)
            ->setToolTip(tr("Time for the driver to ramp from its present terminal voltage to a new target. The voltage slew limit also applies."));
        addNumber(control, "controller", "observer_modes", tr("Observer modes"), 12, true);
        addNumber(control, "controller", "observer_process_velocity_std",
                  tr("Process noise σ (√kg·m/s)"), 0.001)
            ->setToolTip(tr("Per-update process noise standard deviation for the mass-normalized modal velocity and frequency-scaled displacement states."));
        addNumber(control, "controller", "observer_noise_floor_strain",
                  tr("Measurement floor (strain)"), 1e-11)
            ->setToolTip(tr("Minimum strain measurement noise standard deviation assumed by the modal observer."));
        addNumber(control, "noise", "mean_strain", tr("Noise mean (strain)"), 0);
        addNumber(control, "noise", "std_strain", tr("Noise deviation (strain)"), 1e-9);
        addNumber(control, "noise", "seed", tr("Noise seed"), 123, true);

        auto *load = settingsTab(tr("Load"));
        excitation = choice(load, tr("Excitation"), "antennaExcitation",
                            {{tr("Hammer impulse"), "impulse"}, {tr("Force history CSV"), "csv"},
                             {tr("None"), "none"}, {tr("External Python callback"), "callback"}});
        addNumber(load, "excitation", "impulse_ns", tr("Impulse (N·s)"), 0.01);
        addNumber(load, "excitation", "width_s", tr("Pulse width (s)"), 0.004);
        addNumber(load, "excitation", "pulse_substeps", tr("FE substeps during impact"), 1, true)
            ->setToolTip(tr("Subdivide each structural step intersecting the hammer pulse. The controller keeps its sampling period."));
        addNumber(load, "excitation", "start_s", tr("Start time (s)"), 0.02);
        direction = edit(load, tr("Direction X, Y, Z"), "antennaForceDirection");
        direction->setToolTip(tr("The impulse and single-column force history act along this global direction."));
        auto *fileRow = new QHBoxLayout;
        forceFile = new QLineEdit(load->parentWidget());
        forceFile->setObjectName("antennaForceCsv");
        forceFile->setPlaceholderText(tr("Force history file"));
        fileRow->addWidget(forceFile, 1);
        auto *browse = button(tr("Browse…"), "antennaBrowseForceCsv", fileRow);
        load->addRow(tr("Load CSV"), fileRow);
        auto *csvHelp = plainLabel(tr("Use time_s,force_n or time_s,fx_n,fy_n,fz_n as CSV headers."),
                                   load->parentWidget());
        load->addRow(csvHelp);
        AntennaControlDialog::connect(forceFile, &QLineEdit::textChanged, &window, [this] { markChanged(); });
        AntennaControlDialog::connect(browse, &QPushButton::clicked, &window, [this]
        {
            const QString path = QFileDialog::getOpenFileName(&window, tr("Import force history"),
                forceFile->text(), tr("CSV files (*.csv);;All files (*)"));
            if (path.isEmpty())
                return;
            forceFile->setText(path);
            excitation->setCurrentIndex(excitation->findData(QStringLiteral("csv")));
        });
        addNumber(load, "initial", "displacement_m", tr("Initial displacement (m)"), 0);
        addNumber(load, "initial", "velocity_m_per_s", tr("Initial velocity (m/s)"), 0);
    }

    void addGeometry(QSplitter *views)
    {
        auto *panel = new QWidget(views);
        auto *layout = new QVBoxLayout(panel);
        layout->setContentsMargins(0, 0, 0, 0);
        auto *tools = new QHBoxLayout;
        auto *select = new QComboBox(panel);
        pickMode = select;
        select->setObjectName("antennaPickMode");
        select->addItems({tr("Pick pushrod"), tr("Pick strain sensor"), tr("Pick load node"), tr("Pick scope node")});
        tools->addWidget(select);
        tools->addStretch();
        auto *view = new QComboBox(panel);
        view->setObjectName("antennaGeometryView");
        view->addItems({tr("Oblique view"), tr("Top view"), tr("Arm and attachments")});
        tools->addWidget(view);
        auto *reset = button(tr("Fit"), "antennaFitGeometry", tools);
        layout->addLayout(tools);
        geometry = new AntennaGeometryView(panel);
        geometry->setToolTip(tr("Left-click to choose a physical entity. Right-drag to rotate, scroll to zoom."));
        layout->addWidget(geometry, 1);
        AntennaControlDialog::connect(select, &QComboBox::currentIndexChanged, &window,
                                    [this](int index) { geometry->setPick(Pick(index)); geometry->update(); });
        const auto frame = [this, view] {
            if (view->currentIndex() == 2) geometry->focusSmallArm();
            else geometry->resetView(view->currentIndex() == 1);
        };
        AntennaControlDialog::connect(view, &QComboBox::currentIndexChanged, &window, frame);
        AntennaControlDialog::connect(reset, &QPushButton::clicked, &window, frame);
        geometry->onPick = [this](Pick selection, int id)
        {
            if (!fixtureAvailable || (worker.state() != QProcess::NotRunning && selection != Pick::Observation))
                return;
            switch (selection)
            {
                case Pick::Actuator: actuators->setText(displayIds({id}, 'E')); break;
                case Pick::Sensor: sensors->setText(displayIds({id}, 'E')); break;
                case Pick::Hammer: hammer->setText(displayIds({id}, 'N')); break;
                case Pick::Observation:
                    probeFollowsSetup = false;
                    probeNode->setText(QStringLiteral("N%1").arg(id));
                    primarySignal->setCurrentIndex(0);
                    setSignals();
                    break;
            }
        };
    }

    void addScope(QSplitter *views)
    {
        auto *tabs = new QTabWidget(views);
        auto *plots = new QWidget(tabs);
        auto *layout = new QVBoxLayout(plots);
        layout->setContentsMargins(0, 6, 0, 0);
        layout->setSpacing(5);
        auto *filters = new QHBoxLayout;
        primarySignal = new QComboBox(plots);
        primarySignal->setObjectName("antennaResponseSignal");
        primarySignal->addItems({tr("Observed displacement"), tr("Cable-net surface RMS"),
                                 tr("Minimum cable tension"), tr("Sensor axial strain")});
        primarySignal->setCurrentIndex(3);
        responseChannel = new QComboBox(plots);
        responseChannel->setObjectName("antennaResponseChannel");
        secondarySignal = new QComboBox(plots);
        secondarySignal->setObjectName("antennaSignal");
        secondarySignal->addItems({tr("Pushrod voltage"), tr("Sensor strain"), tr("Pushrod current"),
                                   tr("Applied force"), tr("Pushrod peak current")});
        channel = new QComboBox(plots);
        channel->setObjectName("antennaSignalChannel");
        filters->addWidget(primarySignal);
        filters->addWidget(responseChannel);
        filters->addStretch(1);
        filters->addWidget(secondarySignal);
        filters->addWidget(channel);
        layout->addLayout(filters);
        probeRow = new QWidget(plots);
        auto *probeLayout = new QHBoxLayout(probeRow);
        probeLayout->setContentsMargins(0, 0, 0, 0);
        probeLayout->addWidget(new QLabel(tr("Probe node"), probeRow));
        probeNode = new QLineEdit(probeRow);
        probeNode->setObjectName("controlProbeNode");
        probeNode->setMaximumWidth(95);
        probeNode->setToolTip(tr("Enter a physical node ID or choose Pick scope node above the geometry."));
        probeLayout->addWidget(probeNode);
        probeLayout->addWidget(new QLabel(tr("Direction"), probeRow));
        probeDirection = new QComboBox(probeRow);
        probeDirection->setObjectName("controlProbeDirection");
        probeDirection->setEditable(true);
        probeDirection->setInsertPolicy(QComboBox::NoInsert);
        probeDirection->addItems({"X", "Y", "Z"});
        probeDirection->setMinimumWidth(96);
        probeDirection->setToolTip(tr("Choose a global axis or enter a vector such as 1, 1, 0."));
        probeLayout->addWidget(probeDirection);
        auto *follow = button(tr("Use setup observation"), "controlFollowObservation", probeLayout);
        AntennaControlDialog::connect(follow, &QPushButton::clicked, &window, [this] {
            probeFollowsSetup = true;
            selectSetupProbe();
            setSignals();
        });
        probeLayout->addStretch();
        layout->addWidget(probeRow);

        response = new AntennaScopeView(trace, plots);
        response->setObjectName("antennaScope");
        response->setAccessibleName(tr("Open-loop and closed-loop response"));
        layout->addWidget(response, 1);
        signalScope = new AntennaScopeView(trace, plots);
        signalScope->setObjectName("antennaSignalScope");
        signalScope->setAccessibleName(tr("Actuator, strain, and load signals"));
        layout->addWidget(signalScope, 1);
        tabs->addTab(plots, tr("Scope"));

        auto *table = new QTableView(tabs);
        table->setObjectName("antennaTraces");
        table->setModel(&trace);
        table->setAlternatingRowColors(true);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
        table->horizontalHeader()->setDefaultSectionSize(165);
        tabs->addTab(table, tr("Samples"));
        AntennaControlDialog::connect(primarySignal, &QComboBox::currentIndexChanged, &window, [this] { setSignals(); });
        AntennaControlDialog::connect(responseChannel, &QComboBox::currentIndexChanged, &window, [this] { setSignals(); });
        AntennaControlDialog::connect(secondarySignal, &QComboBox::currentIndexChanged, &window,
                                    [this] { rebuildChannels(); });
        AntennaControlDialog::connect(channel, &QComboBox::currentIndexChanged, &window, [this] { setSignals(); });
        const auto changeProbe = [this] { probeFollowsSetup = false; setSignals(); };
        AntennaControlDialog::connect(probeNode, &QLineEdit::textChanged, &window, changeProbe);
        AntennaControlDialog::connect(probeDirection, &QComboBox::currentTextChanged, &window, changeProbe);
        probeRow->hide();
    }

    QJsonArray scopeDirection() const
    {
        const auto axis = probeDirection->currentText().trimmed().toUpper();
        if (axis == "X") return {1, 0, 0};
        if (axis == "Y") return {0, 1, 0};
        if (axis == "Z") return {0, 0, 1};
        return readDirection(axis);
    }

    void selectProbe(const QString &node, const QJsonArray &v)
    {
        const QSignalBlocker blockNode(probeNode), blockDirection(probeDirection);
        probeNode->setText(node);
        const QString text = v == QJsonArray{1,0,0} ? QStringLiteral("X")
                           : v == QJsonArray{0,1,0} ? QStringLiteral("Y")
                           : v == QJsonArray{0,0,1} ? QStringLiteral("Z") : displayDirection(v);
        probeDirection->setCurrentText(text);
    }

    void selectSetupProbe()
    {
        selectProbe(observation->text().trimmed().isEmpty() ? hammer->text() : observation->text(),
                    readDirection(observationDirection->text()));
    }

    void rebuildChannels()
    {
        const int selected = channel->currentIndex();
        const int selectedResponse = responseChannel->currentIndex();
        responseChannel->blockSignals(true);
        responseChannel->clear();
        for (int id : runSensors)
            responseChannel->addItem("E" + QString::number(id));
        if (responseChannel->count() != 0)
            responseChannel->setCurrentIndex(std::clamp(selectedResponse, 0, responseChannel->count() - 1));
        responseChannel->blockSignals(false);
        channel->blockSignals(true);
        channel->clear();
        const bool isSensor = secondarySignal->currentIndex() == 1;
        if (secondarySignal->currentIndex() == 3)
            channel->addItems({"X", "Y", "Z"});
        else
            for (int id : isSensor ? runSensors : runActuators)
                channel->addItem("E" + QString::number(id));
        channel->setEnabled(channel->count() != 0);
        if (channel->count() != 0)
            channel->setCurrentIndex(selected < 0 && secondarySignal->currentIndex() == 3
                ? 2 : std::clamp(selected, 0, channel->count() - 1));
        channel->blockSignals(false);
        setSignals();
    }

    void setSignals()
    {
        if (loading) return;
        const int index = std::max(0, channel->currentIndex());
        const int sensorIndex = std::max(0, responseChannel->currentIndex());
        responseChannel->setVisible(primarySignal->currentIndex() == 3);
        const QString openLabel = tr("Open loop");
        const QString closedLabel = tr("Closed loop");
        const bool nodal = primarySignal->currentIndex() == 0;
        probeRow->setVisible(nodal);
        if (!nodal) response->clearObservation();
        QString signalHelp;
        if (secondarySignal->currentIndex() == 2)
            signalHelp = tr("Each signed current sample is averaged over the preceding FE interval. At time zero it shows the initial motion current.");
        else if (secondarySignal->currentIndex() == 4)
            signalHelp = tr("Each value is the largest current magnitude over the FE steps in the preceding control interval.");
        signalScope->setToolTip(signalHelp);
        switch (primarySignal->currentIndex())
        {
            case 1:
                response->setSeries(tr("Surface RMS (mm)"), 1000,
                    {{"open_surface_rms_m", openLabel}, {"closed_surface_rms_m", closedLabel}});
                break;
            case 2:
                response->setSeries(tr("Minimum tension (N)"), 1,
                    {{"open_min_tension_n", openLabel}, {"closed_min_tension_n", closedLabel}});
                break;
            case 3:
                response->setSeries(tr("Axial strain (µε)"), 1e6,
                    {{"open_sensor_strain", openLabel, sensorIndex},
                     {"closed_sensor_strain", closedLabel, sensorIndex}});
                break;
            default:
            {
                const auto ids = readIds(probeNode->text(), 'N');
                const auto v = scopeDirection();
                if (ids.size() != 1 || ids.front() > geometry->nodeCount() || v.isEmpty())
                {
                    geometry->setObservationNode(0);
                    response->clearObservation();
                    response->setSeries(tr("Enter a node and a nonzero direction"), 1, {});
                    break;
                }
                geometry->setObservationNode(ids.front());
                response->setSeries(tr("Displacement (mm)"), 1000,
                    {{"open_displacement_m", openLabel}, {"closed_displacement_m", closedLabel}});
                const double x = v[0].toDouble(), y = v[1].toDouble(), z = v[2].toDouble();
                const double scale = std::max({std::abs(x), std::abs(y), std::abs(z)});
                if (!response->setObservation(ids.front(), QVector3D(x / scale, y / scale, z / scale)))
                    response->clearObservation();
                break;
            }
        }
        switch (secondarySignal->currentIndex())
        {
            case 1:
                signalScope->setSeries(tr("Strain (µε)"), 1e6,
                    {{"closed_sensor_strain", tr("Closed ideal"), index}, {"sensor_strain", tr("Closed measured"), index},
                     {"open_sensor_strain", tr("Open ideal"), index}});
                break;
            case 2:
                signalScope->setSeries(tr("Current (mA)"), 1000,
                    {{"open_current_a", openLabel, index}, {"current_a", closedLabel, index}});
                break;
            case 3:
                signalScope->setSeries(tr("Applied force (N)"), 1,
                    {{"force_n", tr("At sample"), index}, {"interval_mean_force_n", tr("Preceding interval mean"), index}});
                break;
            case 4:
                signalScope->setSeries(tr("Control interval peak current (mA)"), 1000,
                    {{"open_interval_peak_current_a", openLabel, index}, {"interval_peak_current_a", closedLabel, index}});
                break;
            default:
                signalScope->setSeries(tr("Voltage (V)"), 1,
                    {{"open_voltage_v", openLabel, index}, {"voltage_v", closedLabel, index}});
                break;
        }
    }

    void markChanged()
    {
        if (loading || !geometry)
            return;
        const auto hammerIds = readIds(hammer->text(), 'N');
        geometry->setSelection(readIds(actuators->text(), 'E'), readIds(sensors->text(), 'E'),
                               hammerIds.isEmpty() ? 0 : hammerIds.front());
        if (probeFollowsSetup && !trace.rowCount())
        {
            selectSetupProbe();
            setSignals();
        }
        if (fixtureAvailable && worker.state() == QProcess::NotRunning)
            updateState("dirty", trace.rowCount() ? tr("Settings changed. Run to update the displayed traces.")
                                                  : tr("Settings changed. Run to calculate the response."));
    }

    static void selectValue(QComboBox *combo, const QJsonValue &value, bool allowUnknown = false)
    {
        const auto option = value.toString();
        if (option.isEmpty())
            return;
        int index = combo->findData(option);
        if (index < 0 && allowUnknown)
        {
            combo->addItem(option, option);
            index = combo->count() - 1;
        }
        combo->setCurrentIndex(index < 0 ? 0 : index);
    }

    void applyConfig(const QJsonObject &value, const QString &directory)
    {
        loading = true;
        config = mergeConfig(defaults, value);
        configDirectory = directory;
        for (const auto &field : fields)
        {
            const auto scope = field.group.isEmpty() ? config : config.value(field.group).toObject();
            field.editor->setText(QString::number(scope.value(field.key).toDouble(field.fallback), 'g', 16));
        }
        actuators->setText(displayIds(arrayIds(config.value("actuator_ids")), 'E'));
        sensors->setText(displayIds(arrayIds(config.value("sensor_ids")), 'E'));
        const auto hammerId = config.value("hammer_node_id").toInt(geometry->defaultHammerNodeId());
        hammer->setText(hammerId > 0 ? displayIds({hammerId}, 'N') : QString());
        const auto observationId = config.value("observation_node_id").toInt();
        observation->setText(observationId > 0 ? displayIds({observationId}, 'N') : QString());
        observationDirection->setText(displayDirection(config.value("observation_direction").toArray()));
        selectValue(method, config.value("method"), true);
        selectValue(replacement, config.value("replacement"), true);
        selectValue(controller, config.value("controller").toObject().value("kind"), true);
        const auto load = config.value("excitation").toObject();
        const auto kind = load.value("kind");
        if (load.contains("kind") && kind.toString().isEmpty())
        {
            int invalid = excitation->findData(kind.toVariant());
            if (invalid < 0)
            {
                excitation->addItem(tr("Invalid excitation kind"), kind.toVariant());
                invalid = excitation->count() - 1;
            }
            excitation->setCurrentIndex(invalid);
        }
        else
            selectValue(excitation, kind, true);
        direction->setText(displayDirection(load.value("direction").toArray()));
        auto path = load.value("file").toString();
        if (!path.isEmpty())
            path = QDir(directory).absoluteFilePath(path);
        forceFile->setText(path);
        loading = false;
        markChanged();
        if (trace.rowCount() == 0)
        {
            runActuators = arrayIds(config.value("actuator_ids"));
            runSensors = arrayIds(config.value("sensor_ids"));
            rebuildChannels();
        }
    }

    QJsonObject gatheredConfig(QString &error)
    {
        QJsonObject combined = config;
        for (const auto &field : fields)
        {
            bool ok;
            const double value = QLocale::c().toDouble(field.editor->text(), &ok);
            if (!ok || !std::isfinite(value) || (field.integer && (std::floor(value) != value
                || std::abs(value) > 9007199254740991.0)))
            {
                error = tr("Enter a valid value for %1.").arg(field.label);
                return {};
            }
            const QJsonValue jsonValue = field.integer ? QJsonValue(qint64(value)) : QJsonValue(value);
            if (field.group.isEmpty())
                combined[field.key] = jsonValue;
            else
            {
                auto group = combined.value(field.group).toObject();
                group[field.key] = jsonValue;
                combined[field.group] = group;
            }
        }
        const auto beamSelection = [this, &error](QLineEdit *input, const QString &label)
        {
            bool valid;
            const auto ids = readIds(input->text(), 'E', &valid);
            if (!valid || std::any_of(ids.begin(), ids.end(), [this](int id) { return !geometry->selectable().contains(id); }))
                error = tr("Enter eligible element IDs for %1, separated by commas.").arg(label);
            return idArray(ids);
        };
        combined["actuator_ids"] = beamSelection(actuators, tr("pushrods"));
        if (!error.isEmpty())
            return {};
        combined["sensor_ids"] = beamSelection(sensors, tr("strain sensors"));
        if (!error.isEmpty())
            return {};
        const auto hammerIds = readIds(hammer->text(), 'N');
        if (hammerIds.size() != 1 || hammerIds.front() > geometry->nodeCount()
            || hammerIds.front() == geometry->fixedNodeId())
        {
            error = tr("Enter one movable load-node ID.");
            return {};
        }
        combined["hammer_node_id"] = hammerIds.front();
        const auto observationIds = readIds(observation->text(), 'N');
        if (!observation->text().trimmed().isEmpty()
            && (observationIds.size() != 1 || observationIds.front() > geometry->nodeCount()
                || observationIds.front() == geometry->fixedNodeId()))
        {
            error = tr("Enter one movable observation-node ID or leave it empty to use the load node.");
            return {};
        }
        combined["observation_node_id"] = observationIds.isEmpty() ? QJsonValue(QJsonValue::Null)
                                                                   : QJsonValue(observationIds.front());
        const auto observationVector = readDirection(observationDirection->text());
        if (observationVector.isEmpty())
        {
            error = tr("Enter three observation direction components with a nonzero length.");
            return {};
        }
        combined["observation_direction"] = observationVector;
        combined["method"] = method->currentData().toString();
        combined["replacement"] = replacement->currentData().toString();
        auto control = combined.value("controller").toObject();
        control["kind"] = controller->currentData().toString();
        combined["controller"] = control;
        auto load = combined.value("excitation").toObject();
        load["kind"] = QJsonValue::fromVariant(excitation->currentData());
        const auto vector = readDirection(direction->text());
        if (vector.isEmpty())
        {
            error = tr("Enter three global load direction components with a nonzero length.");
            return {};
        }
        load["direction"] = vector;
        if (!forceFile->text().trimmed().isEmpty())
            load["file"] = QDir(configDirectory).absoluteFilePath(forceFile->text().trimmed());
        else
            load.remove("file");
        if (load["kind"] == QJsonValue("csv") && !QFileInfo(load.value("file").toString()).isFile())
        {
            error = tr("Choose an existing force history CSV.");
            return {};
        }
        combined["excitation"] = load;
        return combined;
    }

    QString workingRoot() const
    {
        const QString override = qEnvironmentVariable("RANGE_ANTENNA_RUN_DIR");
        if (!override.isEmpty())
            return QFileInfo(override).absoluteFilePath();
        const QString profile = qEnvironmentVariable("RANGE_APPLICATION_PROFILE_DIR");
        if (!profile.isEmpty())
            return QDir(profile).absoluteFilePath("application-data/antenna-control");
        const auto checkout = checkoutBuildRoot();
        if (!checkout.isEmpty())
            return QDir(checkout).filePath("artifacts/control-workbench/jobs");
        return QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation))
            .absoluteFilePath("antenna-control");
    }

    std::unique_ptr<QTemporaryDir> newModelDirectory()
    {
        const QDir root(workingRoot());
        if (QDir().mkpath(root.path()))
        {
            auto result = std::make_unique<QTemporaryDir>(root.filePath("model-XXXXXX"));
            if (result->isValid()) return result;
        }
        status->setText(tr("Could not create a model snapshot in %1.").arg(root.path()));
        return {};
    }

    QJsonObject scopeSettings() const
    {
        return {{"response", primarySignal->currentIndex()}, {"signal", secondarySignal->currentIndex()},
                {"sensor", responseChannel->currentText()}, {"channel", channel->currentText()},
                {"node", probeNode->text()}, {"direction", scopeDirection()}, {"followSetup", probeFollowsSetup}};
    }

    void restoreScope(const QJsonObject &saved, bool courseExample)
    {
        const int primary = saved.value("response").toInt(courseExample ? 3 : 0);
        const int secondary = saved.value("signal").toInt(0);
        primarySignal->setCurrentIndex(std::clamp(primary, 0, primarySignal->count() - 1));
        secondarySignal->setCurrentIndex(std::clamp(secondary, 0, secondarySignal->count() - 1));
        rebuildChannels();
        const int sensor = responseChannel->findText(saved.value("sensor").toString());
        const int port = channel->findText(saved.value("channel").toString());
        if (sensor >= 0) responseChannel->setCurrentIndex(sensor);
        if (port >= 0) channel->setCurrentIndex(port);
        if (saved.contains("node"))
        {
            probeFollowsSetup = saved.value("followSetup").toBool(
                saved.value("node").toString() == probeNode->text() && saved.value("direction").toArray() == scopeDirection());
            selectProbe(saved.value("node").toString(), saved.value("direction").toArray());
        }
        setSignals();
    }

    bool installModel(const RModel &model, std::unique_ptr<QTemporaryDir> directory, const QJsonObject &settingsValue,
                      const QJsonObject &scope, const QString &caption, bool courseExample = false)
    {
        const auto binding = AntennaControlModel::bind(model);
        if (!binding)
        {
            status->setText(binding.error);
            return false;
        }
        const auto input = directory->filePath("mechanics.json");
        if (!writeFile(input, QJsonDocument(binding.mechanics).toJson(QJsonDocument::Compact)))
        {
            status->setText(tr("Could not prepare the finite-element model for this control study."));
            return false;
        }
        const QString nativePath = directory->filePath("model.rbm");
        if (!QFileInfo::exists(nativePath))
        {
            try { model.write(nativePath, false); }
            catch (const RError &error) { status->setText(error.getMessage()); return false; }
        }
        if (!geometry->load(binding.geometry))
        {
            status->setText(tr("The structural model has no usable geometry for this solver."));
            return false;
        }
        response->setNodalHistory({}, 0);
        trace.reset({}, {});
        runDirectory.reset();
        receiptPath.clear();
        configFileName.clear();
        window.setProperty("sampleCount", 0);
        window.setProperty("controlSourceDocument", QString());
        window.setProperty("controlSourceRevision", QVariant());
        window.setProperty("controlModelFingerprint", binding.fingerprint);
        modelDirectory = std::move(directory);
        modelPath = input;
        modelCaption = caption;
        source->setText(caption);
        fixtureAvailable = true;
        outdated = false;
        probeFollowsSetup = true;
        stats = {};
        summary->hide();
        progress->resetFormat();
        progress->setValue(0);
        response->setDuration(settingsValue.value("duration_s").toDouble(1));
        signalScope->setDuration(settingsValue.value("duration_s").toDouble(1));
        applyConfig(settingsValue, modelDirectory->path());
        restoreScope(scope, courseExample);
        updateState("ready", tr("Choose sensors, actuators and a load. Run to compare the open and closed loop."));
        return true;
    }

public:
    bool useDocument(const RModel &model, const QString &identity, quint64 revision)
    {
        if (worker.state() != QProcess::NotRunning) return false;
        auto directory = newModelDirectory();
        if (!directory) return false;
        const QString caption = tr("Range model · %1 · revision %2").arg(model.getName()).arg(revision);
        const auto preset = readObject(QDir(examplePath()).filePath("n5-ringdown.json"));
        if (!installModel(model, std::move(directory), preset, {}, caption))
        {
            outdated = true;
            run->setEnabled(false);
            source->setText(fixtureAvailable ? tr("Could not bind %1. The displayed study is %2.").arg(caption, modelCaption)
                                             : caption);
            return false;
        }
        window.setProperty("controlSourceDocument", identity);
        window.setProperty("controlSourceRevision", QVariant::fromValue(revision));
        return true;
    }

    void sourceChanged(const QString &identity)
    {
        if (identity.isEmpty() || window.property("controlSourceDocument").toString() != identity) return;
        outdated = true;
        source->setText(tr("%1 · source changed or closed. Reopen Control workbench from Range for the current revision.").arg(modelCaption));
        run->setEnabled(false);
    }

    bool openNativeFile(const QString &filename, bool courseExample = false)
    {
        auto directory = newModelDirectory();
        if (!directory) return false;
        const bool project = QFileInfo(filename).suffix().compare("rcontrol", Qt::CaseInsensitive) == 0;
        QJsonObject settingsValue, scope;
        QString error;
        RModel model;
        try
        {
            if (project)
            {
                if (!ControlProjectFile::unpack(filename, QDir(directory->path()), settingsValue, scope, error))
                {
                    status->setText(error);
                    return false;
                }
            }
            else
            {
                settingsValue = courseExample ? defaults : readObject(QDir(examplePath()).filePath("n5-ringdown.json"));
            }
            QString nativePath = directory->filePath("model.rbm");
            if (!project)
            {
                auto resolved = RProjectCatalog::resolveSourceBinding(filename, &error);
                if (!resolved) { status->setText(error); return false; }
                nativePath = resolved->resolvedSourcePath;
            }
            QFile file(nativePath);
            if (!file.open(QIODevice::ReadOnly)) { status->setText(file.errorString()); return false; }
            model.readFromVerifiedFile(file.fileName(), file);
        }
        catch (const RError &e) { status->setText(e.getMessage()); return false; }
        const QString caption = project ? tr("Control project · %1 · %2").arg(QFileInfo(filename).fileName(), model.getName())
                                        : tr("Range model · %1").arg(model.getName());
        if (!installModel(model, std::move(directory), settingsValue, scope, caption, courseExample)) return false;
        configFileName = project ? filename : QString();
        return true;
    }

    bool openFile(const QString &filename)
    {
        if (worker.state() != QProcess::NotRunning) return false;
        if (QFileInfo(filename).suffix().compare("json", Qt::CaseInsensitive) != 0)
            return openNativeFile(filename);
        if (!fixtureAvailable)
        {
            status->setText(tr("These are parameter settings. Open their Range model or a complete control project first."));
            return false;
        }
        QString error;
        const auto loaded = readObject(filename, &error);
        if (!error.isEmpty() || loaded.contains("nodes") || loaded.contains("schema") || loaded.contains("format"))
        {
            status->setText(error.isEmpty() ? tr("Choose a control-parameter JSON file.") : error);
            return false;
        }
        configFileName = filename;
        applyConfig(loaded, QFileInfo(filename).absolutePath());
        if (excitation->currentData().toString() == "callback")
            status->setText(tr("Configuration uses an external Python load callback."));
        return true;
    }

private:
    void startRun()
    {
        if (!fixtureAvailable || outdated || worker.state() != QProcess::NotRunning)
            return;
        const auto kind = excitation->currentData().toString();
        if (kind == "callback")
        {
            updateState("failed", tr("The external load requires a Python force_callback. Use the Python API or select a force history CSV."));
            return;
        }
        if (kind != "impulse" && kind != "csv" && kind != "none")
        {
            updateState("failed", kind.isEmpty() ? tr("Choose a valid excitation from the Load tab.")
                : tr("Unknown excitation kind %1. Choose an excitation from the Load tab.").arg(kind));
            return;
        }
        QString error;
        const auto requested = gatheredConfig(error);
        if (!error.isEmpty())
        {
            updateState("failed", error);
            return;
        }
        const auto runtime = runtimePaths();
        if (!QFileInfo(runtime.python).isFile()
            || !QFileInfo(QDir(runtime.modules).filePath("range_workflow/antenna_control.py")).isFile())
        {
            updateState("failed", tr("The control solver runtime is missing from this installation."));
            return;
        }
        const auto root = workingRoot();
        if (!QDir().mkpath(root))
        {
            updateState("failed", tr("Could not create the control run directory at %1.").arg(root));
            return;
        }
        auto candidate = std::make_unique<QTemporaryDir>(QDir(root).filePath("run-XXXXXX"));
        const QString configPath = candidate->filePath("configuration.json");
        if (!candidate->isValid() || !writeFile(configPath, QJsonDocument(requested).toJson()))
        {
            updateState("failed", tr("Could not write the run configuration at %1.").arg(root));
            return;
        }
        response->setNodalHistory({}, 0);
        runDirectory = std::move(candidate);
        receiptPath = runDirectory->filePath("receipt.json");
        runActuators = arrayIds(requested.value("actuator_ids"));
        runSensors = arrayIds(requested.value("sensor_ids"));
        trace.reset(runActuators, runSensors);
        if (probeFollowsSetup) selectSetupProbe();
        const auto history = runDirectory->filePath("nodal-history.bin");
        response->setNodalHistory(history, geometry->nodeCount());
        rebuildChannels();
        pickMode->setCurrentIndex(int(Pick::Observation));
        const auto duration = requested.value("duration_s").toDouble();
        for (auto *scope : {response, signalScope})
            scope->setDuration(duration);
        window.setProperty("sampleCount", 0);
        stopRequested = false;
        processError.clear();
        stdoutBuffer.clear();
        stderrBuffer.clear();
        stats = {};
        summary->clear();
        summary->hide();
        progress->resetFormat();
        progress->setValue(0);

        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        for (const auto key : {"OPENBLAS_NUM_THREADS", "OMP_NUM_THREADS", "MKL_NUM_THREADS"})
            env.insert(key, "1");
        for (const auto key : {"TEMPDIR", "TMPDIR", "TEMP", "TMP"})
            env.insert(key, runDirectory->path());
        worker.setProcessEnvironment(env);
        worker.setWorkingDirectory(runDirectory->path());
        worker.setProgram(QFileInfo(runtime.python).absoluteFilePath());
        worker.setArguments({"-I", "-B", "-u", "-c",
            "import runpy,sys; sys.path.insert(0,sys.argv.pop(1)); "
            "runpy.run_module('range_workflow.antenna_control',run_name='__main__',alter_sys=True)",
            QFileInfo(runtime.modules).absoluteFilePath(), "--model", modelPath, "--config", configPath,
            "--receipt", receiptPath, "--nodal-history", history});
        updateState("running", tr("Starting the structural solver…"));
        worker.start();
    }

    void stopRun()
    {
        if (stopRequested || worker.state() == QProcess::NotRunning)
            return;
        stopRequested = true;
        stop->setEnabled(false);
        status->setText(tr("Stopping the structural solver…"));
        worker.terminate();
        QTimer::singleShot(800, &worker, [this]
        {
            if (stopRequested && worker.state() != QProcess::NotRunning)
                worker.kill();
        });
    }

    void consume(bool final)
    {
        stdoutBuffer += worker.readAllStandardOutput();
        if (final && !stdoutBuffer.isEmpty() && !stdoutBuffer.endsWith('\n'))
            stdoutBuffer += '\n';
        QList<QJsonObject> samples;
        qsizetype start = 0;
        qsizetype end;
        while ((end = stdoutBuffer.indexOf('\n', start)) >= 0)
        {
            const auto bytes = QByteArrayView(stdoutBuffer).sliced(start, end - start).toByteArray().trimmed();
            start = end + 1;
            if (bytes.isEmpty())
                continue;
            const auto decoded = QJsonDocument::fromJson(bytes);
            if (!decoded.isObject())
            {
                processError = tr("The solver returned an invalid stream record.");
                continue;
            }
            const auto event = decoded.object();
            const auto type = event.value("type").toString();
            if (type == "sample")
                samples.append(event);
            else if (type == "summary")
                stats = event;
            else if (type == "error")
                processError = event.value("message").toString(tr("The structural solver reported an error."));
            else if (type == "progress" && !stopRequested)
            {
                progress->setValue(int(100 * std::clamp(event.value("fraction").toDouble(), 0., 1.)));
                const auto text = event.value("message").toString();
                if (!text.isEmpty())
                    status->setText(text);
            }
        }
        stdoutBuffer.remove(0, start);
        if (stdoutBuffer.size() > 1024 * 1024)
        {
            processError = tr("The solver returned an oversized stream record.");
            stdoutBuffer.clear();
            worker.kill();
        }
        if (!trace.append(samples))
            processError = tr("The solver returned invalid or out-of-order response samples.");
        window.setProperty("sampleCount", trace.rowCount());
        exportCsv->setEnabled(trace.rowCount() > 0);
    }

    void finished(int code, QProcess::ExitStatus result)
    {
        consume(true);
        stderrBuffer += worker.readAllStandardError();
        if (stopRequested)
        {
            finishState("stopped", tr("Stopped after %1 samples.").arg(trace.rowCount()));
            return;
        }
        if (!processError.isEmpty() || code != 0 || result != QProcess::NormalExit
            || stats.isEmpty() || trace.rowCount() == 0)
        {
            const auto detail = processError.isEmpty() ? cleanProcessError(stderrBuffer) : processError;
            finishState("failed", tr("Calculation failed after %1 samples. %2").arg(trace.rowCount()).arg(detail));
            return;
        }

        const auto closed = stats.value("closed").toObject();
        const auto opened = stats.value("open").toObject();
        const QString globalMetrics = tr("Peak displacement (mm)   Open %1   Closed %2    ·    Surface RMS at end (mm)   Open %3   Closed %4")
            .arg(opened.value("peak_displacement_m").toDouble() * 1000, 0, 'g', 5)
            .arg(closed.value("peak_displacement_m").toDouble() * 1000, 0, 'g', 5)
            .arg(opened.value("final_surface_rms_m").toDouble() * 1000, 0, 'g', 5)
            .arg(closed.value("final_surface_rms_m").toDouble() * 1000, 0, 'g', 5);
        const auto openStrain = opened.value("rms_sensor_strain").toArray();
        const auto closedStrain = closed.value("rms_sensor_strain").toArray();
        QString metrics;
        if (!runSensors.isEmpty() && !openStrain.isEmpty() && !closedStrain.isEmpty())
        {
            const double openRms = openStrain.at(0).toDouble() * 1e6;
            const double closedRms = closedStrain.at(0).toDouble() * 1e6;
            metrics = tr("E%1 axial strain RMS (µε)   Open %2   Closed %3").arg(runSensors.front())
                .arg(openRms, 0, 'g', 5).arg(closedRms, 0, 'g', 5);
            if (openRms > 0)
                metrics += tr("   %1% change").arg((closedRms / openRms - 1) * 100, 0, 'f', 2);
            metrics += '\n';
        }
        metrics += globalMetrics;
        const auto tail = stats.value("tail_displacement").toObject();
        if (!tail.isEmpty())
        {
            const int node = tail.value("observation_node_id").toInt();
            const auto openRange = tail.value("open_peak_to_peak_m");
            const auto closedRange = tail.value("closed_peak_to_peak_m");
            metrics += '\n' + tr("N%1 tail displacement (%2–%3 s)").arg(node)
                .arg(tail.value("start_time_s").toDouble(), 0, 'g', 9)
                .arg(tail.value("end_time_s").toDouble(), 0, 'g', 9);
            if (openRange.isDouble() && closedRange.isDouble())
                metrics += tr("   Peak-to-peak (mm)   Open %1   Closed %2")
                    .arg(openRange.toDouble() * 1000, 0, 'g', 5)
                    .arg(closedRange.toDouble() * 1000, 0, 'g', 5);
            else
                metrics += tr("   Fewer than two structural samples in this window");
        }
        const auto diagnostics = stats.value("diagnostics").toObject();
        QStringList warnings;
        for (const auto &item : diagnostics.value("warnings").toArray())
            warnings.append(item.toString());
        summary->setText(warnings.isEmpty() ? metrics : metrics + "\n" + warnings.join(" · "));
        summary->show();
        progress->setValue(100);
        finishState("complete", tr("Completed with %1 samples%2.")
            .arg(trace.rowCount()).arg(warnings.isEmpty() ? QString() : tr(" and solver warnings")));
    }

    void updateState(const QString &state, const QString &message)
    {
        const bool active = state == "running";
        window.setProperty("runState", state);
        settings->setEnabled(fixtureAvailable && !active);
        modelViews->setEnabled(fixtureAvailable);
        run->setEnabled(fixtureAvailable && !active && !outdated);
        stop->setEnabled(active);
        open->setEnabled(!active);
        save->setEnabled(fixtureAvailable && !active);
        exportCsv->setEnabled(trace.rowCount() > 0);
        exportReceipt->setEnabled(!active && !receiptPath.isEmpty() && QFileInfo(receiptPath).isFile());
        status->setText(message);
    }

    void finishState(const QString &state, const QString &message)
    {
        updateState(state, message);
        if (state == "failed")
            progress->setFormat(tr("Failed"));
        else if (state == "stopped")
            progress->setFormat(tr("Stopped"));
        else
            progress->resetFormat();
    }

    void openConfig()
    {
        const auto filename = QFileDialog::getOpenFileName(&window, tr("Open control project or model"),
            configFileName.isEmpty() ? examplePath() : configFileName,
            tr("Control projects, Range models and settings (*.rcontrol *.rbm *.ram *.json);;Control projects (*.rcontrol);;Range models (*.rbm *.ram);;Parameter settings (*.json)"));
        if (filename.isEmpty())
            return;
        openFile(filename);
    }

    void saveConfig()
    {
        QString error;
        const auto settingsObject = gatheredConfig(error);
        if (!error.isEmpty())
        {
            status->setText(error);
            return;
        }
        QString selectedFilter;
        const auto projectFilter = tr("Control project with model (*.rcontrol)");
        const auto jsonFilter = tr("Parameter settings only (*.json)");
        const auto initial = QFileInfo(configFileName).suffix().compare("rcontrol", Qt::CaseInsensitive) == 0
            ? configFileName : QStringLiteral("control-study.rcontrol");
        auto filename = QFileDialog::getSaveFileName(&window, tr("Save control project"), initial,
                                                      projectFilter + ";;" + jsonFilter, &selectedFilter);
        if (filename.isEmpty())
            return;
        if (QFileInfo(filename).suffix().isEmpty()) filename += selectedFilter == jsonFilter ? ".json" : ".rcontrol";
        if (QFileInfo(filename).suffix().compare("json", Qt::CaseInsensitive) == 0)
        {
            if (!writeFile(filename, QJsonDocument(settingsObject).toJson())) error = tr("Could not write %1.").arg(filename);
        }
        else if (QFileInfo(filename).suffix().compare("rcontrol", Qt::CaseInsensitive) == 0)
        {
            ControlProjectFile::save(filename, modelDirectory->filePath("model.rbm"), settingsObject, scopeSettings(), error);
        }
        else error = tr("Use .rcontrol for a project or .json for parameter settings.");
        if (!error.isEmpty()) { status->setText(error); return; }
        configFileName = filename;
        status->setText(tr("Saved %1.").arg(filename));
    }

    void saveTraces()
    {
        const auto filename = QFileDialog::getSaveFileName(&window, tr("Export control traces"),
            "control-traces.csv", tr("CSV files (*.csv)"));
        if (filename.isEmpty())
            return;
        QSaveFile output(filename);
        const bool includeProbe = primarySignal->currentIndex() == 0;
        auto header = trace.csvHeader();
        if (includeProbe)
        {
            double opened, closed;
            if (!response->observationMetres(trace.rowCount() - 1, &opened, &closed))
            {
                status->setText(tr("The selected nodal history is not ready to export."));
                return;
            }
            header.chop(1);
            const auto unitVector = scopeDirection();
            const auto ids = readIds(probeNode->text(), 'N');
            if (ids.size() != 1) return;
            const auto label = 'N' + QByteArray::number(ids.front()) + "_dir_"
                + displayDirection(unitVector).replace(", ", "_").toLatin1() + "_m";
            header += ",open_probe_" + label + ",closed_probe_" + label + '\n';
        }
        bool ok = output.open(QIODevice::WriteOnly) && output.write(header) == header.size();
        for (int row = 0; row < trace.rowCount() && ok; ++row)
        {
            auto csv = trace.csvRow(row);
            if (includeProbe)
            {
                double opened, closed;
                if (!response->observationMetres(row, &opened, &closed)) { ok = false; break; }
                csv.chop(1);
                csv += ',' + QByteArray::number(opened, 'g', 15) + ',' + QByteArray::number(closed, 'g', 15) + '\n';
            }
            ok = output.write(csv) == csv.size();
        }
        ok = ok && output.commit();
        status->setText(ok ? tr("Traces exported to %1.").arg(filename)
                           : tr("Could not write %1.").arg(filename));
    }

    void saveReceipt()
    {
        const auto filename = QFileDialog::getSaveFileName(&window, tr("Export control run receipt"),
            "control-receipt.json", tr("JSON files (*.json)"));
        if (filename.isEmpty())
            return;
        QFile receipt(receiptPath);
        if (receipt.open(QIODevice::ReadOnly) && writeFile(filename, receipt.readAll()))
            status->setText(tr("Receipt exported to %1.").arg(filename));
        else
            status->setText(tr("Could not write %1.").arg(filename));
    }

    AntennaControlDialog &window;
    AntennaTraceModel trace;
    QProcess worker;
    std::unique_ptr<QTemporaryDir> modelDirectory, runDirectory;
    QList<Field> fields;
    QJsonObject defaults;
    QJsonObject config;
    QJsonObject stats;
    QList<int> runActuators, runSensors;
    QByteArray stdoutBuffer, stderrBuffer;
    QString modelPath, modelCaption, configDirectory, configFileName, receiptPath, processError;
    bool fixtureAvailable = false;
    bool outdated = false;
    bool probeFollowsSetup = true;
    bool loading = true;
    bool stopRequested = false;
    QPushButton *run, *stop, *open, *save, *exportCsv, *exportReceipt;
    QLineEdit *actuators, *sensors, *hammer, *observation, *observationDirection, *forceFile, *direction;
    QComboBox *method, *replacement, *controller, *excitation, *primarySignal, *secondarySignal;
    QComboBox *channel, *responseChannel, *probeDirection, *pickMode;
    QLineEdit *probeNode;
    QWidget *probeRow;
    QLabel *source, *status, *summary;
    QProgressBar *progress;
    QTabWidget *settings;
    QSplitter *modelViews;
    AntennaGeometryView *geometry = nullptr;
    AntennaScopeView *response, *signalScope;
};

AntennaControlDialog::AntennaControlDialog(QWidget *parent, Start start)
    : QDialog(parent), impl(std::make_unique<Impl>(*this, start))
{
}

AntennaControlDialog::~AntennaControlDialog() = default;

bool AntennaControlDialog::useDocument(const RModel &model, const QString &identity, quint64 revision)
{
    return impl->useDocument(model, identity, revision);
}

bool AntennaControlDialog::openFile(const QString &path) { return impl->openFile(path); }

void AntennaControlDialog::sourceChanged(const QString &identity) { impl->sourceChanged(identity); }
