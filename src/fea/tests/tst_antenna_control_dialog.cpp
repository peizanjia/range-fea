#include "antenna_control_dialog.h"
#include "antenna_control_views.h"
#include <rml_model.h>

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QtEndian>
#include <algorithm>
#include <bit>
#include <cmath>

namespace
{
QByteArray readFile(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

QJsonObject readObject(const QString &path)
{
    return QJsonDocument::fromJson(readFile(path)).object();
}

QString exampleDir()
{
    return qEnvironmentVariable("RANGE_ANTENNA_EXAMPLE_DIR",
        QStringLiteral(RANGE_WORKFLOW_SOURCE_ROOT "/fea/examples/antenna-control"));
}

void chooseFile(QPushButton *button, const QString &path)
{
    // Exercise the same Qt file dialog and atomic export as the interactive button.
    QTimer::singleShot(0, [path] {
        if (auto *chooser = qobject_cast<QFileDialog *>(QApplication::activeModalWidget()))
        {
            if (chooser->acceptMode() == QFileDialog::AcceptSave && path.endsWith(".json"))
            {
                for (const auto &filter : chooser->nameFilters())
                    if (filter.endsWith("(*.json)")) chooser->selectNameFilter(filter);
            }
            chooser->selectFile(path);
            QMetaObject::invokeMethod(chooser, "accept", Qt::QueuedConnection);
        }
    });
    button->click();
}
}

class TestAntennaControlDialog : public QObject
{
    Q_OBJECT
private slots:
    void openStrongHammerPreset_data()
    {
        QTest::addColumn<QString>("fileName");
        QTest::addColumn<double>("impulseNs");
        QTest::addColumn<double>("durationS");
        QTest::newRow("100-fold") << QString("hammer-1Ns.json") << 1.0 << 1.0;
        QTest::newRow("1000-fold-short") << QString("hammer-10Ns-40ms.json") << 10.0 << 0.04;
    }

    void openStrongHammerPreset()
    {
        QFETCH(QString, fileName);
        QFETCH(double, impulseNs);
        QFETCH(double, durationS);
        AntennaControlDialog dialog;
        dialog.show();
        auto *open = dialog.findChild<QPushButton *>("antennaOpenConfig");
        auto *method = dialog.findChild<QComboBox *>("antennaMethod");
        auto *impulse = dialog.findChild<QLineEdit *>("antenna_impulse_ns");
        auto *width = dialog.findChild<QLineEdit *>("antenna_width_s");
        auto *duration = dialog.findChild<QLineEdit *>("antenna_duration_s");
        QVERIFY(open && method && impulse && width && duration);
        const QString preset = QDir(exampleDir()).filePath(fileName);
        QVERIFY2(QFileInfo::exists(preset), qPrintable(preset));
        QString initialDirectory;
        QTimer::singleShot(0, [&initialDirectory] {
            if (auto *chooser = qobject_cast<QFileDialog *>(QApplication::activeModalWidget()))
                initialDirectory = chooser->directory().canonicalPath();
        });
        chooseFile(open, preset);
        QCOMPARE(initialDirectory, QDir(exampleDir()).canonicalPath());
        QCOMPARE(method->currentData().toString(), QString("nonlinear"));
        QCOMPARE(impulse->text().toDouble(), impulseNs);
        QCOMPARE(width->text().toDouble(), 0.004);
        QCOMPARE(duration->text().toDouble(), durationS);
        QCOMPARE(dialog.property("runState").toString(), QString("dirty"));
    }

    void selectPhysicalEntities()
    {
        AntennaControlDialog dialog;
        dialog.show();
        QApplication::processEvents();
        QCOMPARE(dialog.property("runState").toString(), QString("ready"));
        auto *view = dialog.findChild<QWidget *>("antennaGeometry");
        auto *pick = dialog.findChild<QComboBox *>("antennaPickMode");
        auto *rod = dialog.findChild<QLineEdit *>("antennaActuatorIds");
        auto *sensor = dialog.findChild<QLineEdit *>("antennaSensorIds");
        auto *hammer = dialog.findChild<QLineEdit *>("antennaHammerNode");
        auto *run = dialog.findChild<QPushButton *>("antennaRun");
        QVERIFY(view && pick && rod && sensor && hammer && run);
        QVERIFY(run->isEnabled());
        const QJsonObject model = readObject(QDir(exampleDir()).filePath("geometry.json"));
        const auto nodes = model.value("nodes").toArray();
        QCOMPARE(nodes.size(), 6648);
        QCOMPARE(model.value("fixed_node_id").toInt(), 6648);
        // Select the first visible eligible member, exactly as a user can on a resized canvas.
        // Looking it up in the separate physical ID list catches row-index and selection mismatches.
        rod->clear();
        QPoint position;
        for (int y = 12; y < view->height() && rod->text().isEmpty(); y += 18)
        {
            for (int x = 12; x < view->width() && rod->text().isEmpty(); x += 18)
            {
                position = {x, y};
                QTest::mouseClick(view, Qt::LeftButton, Qt::NoModifier, position);
            }
        }
        QVERIFY(rod->text().startsWith('E'));
        QVERIFY(model.value("selectable_beam_ids").toArray().contains(rod->text().mid(1).toInt()));
        pick->setCurrentIndex(1);
        sensor->clear();
        QTest::mouseClick(view, Qt::LeftButton, Qt::NoModifier, position);
        QCOMPARE(sensor->text(), rod->text());
        hammer->setText("N6648");
        run->click();
        QCOMPARE(dialog.property("runState").toString(), QString("failed"));
        QCOMPARE(dialog.property("sampleCount").toInt(), 0);
        QFile callback(QDir::temp().filePath("callback-configuration.json"));
        QVERIFY(callback.open(QIODevice::WriteOnly));
        QVERIFY(callback.write(R"({"excitation":{"kind":"callback"}})") > 0);
        callback.close();
        chooseFile(dialog.findChild<QPushButton *>("antennaOpenConfig"), callback.fileName());
        auto *excitation = dialog.findChild<QComboBox *>("antennaExcitation");
        QVERIFY(excitation);
        QCOMPARE(excitation->currentData().toString(), QString("callback"));
        run->click();
        QCOMPARE(dialog.property("runState").toString(), QString("failed"));
        QCOMPARE(dialog.property("sampleCount").toInt(), 0);
    }

    void openRingdownPreset()
    {
        AntennaControlDialog dialog;
        dialog.show();
        chooseFile(dialog.findChild<QPushButton *>("antennaOpenConfig"), QDir(exampleDir()).filePath("n5-ringdown.json"));
        const auto field = [&dialog](const char *name) { return dialog.findChild<QLineEdit *>(name); };
        QCOMPARE(dialog.property("runState").toString(), QString("dirty"));
        QCOMPARE(field("antennaActuatorIds")->text(), QString("E257, E427"));
        QCOMPARE(field("antennaSensorIds")->text(), QString("E697, E832"));
        QCOMPARE(field("antennaObservationNode")->text(), QString("N5"));
        field("antennaHammerNode")->setText("N15");
        QCOMPARE(field("antennaObservationNode")->text(), QString("N5"));
        QCOMPARE(field("antenna_duration_s")->text().toDouble(), 120.);
        QCOMPARE(field("antenna_pulse_substeps")->text().toInt(), 5);
        QCOMPARE(field("antenna_observer_process_velocity_std")->text().toDouble(), 1e-5);
        QCOMPARE(dialog.findChild<QComboBox *>("antennaMethod")->currentData().toString(), QString("full"));
        QCOMPARE(dialog.findChild<QComboBox *>("antennaController")->currentData().toString(), QString("modal_observer"));
    }

    void openAndSavePortableControlProject()
    {
        QTemporaryDir files;
        QVERIFY(files.isValid());
        const QString modelPath = files.filePath("Renamed antenna.rbm");
        const QString aliasPath = files.filePath("Native alias.rbm");
        const QString forcePath = files.filePath("Field hammer.csv");
        const QString projectPath = files.filePath("portable.rcontrol");
        QVERIFY(QFile::copy(QDir(exampleDir()).filePath("antenna.rbm"), modelPath));
        QVERIFY(QFile::copy(QDir(exampleDir()).filePath("hammer.csv"), forcePath));
        const auto forceBytes = readFile(forcePath);
        QVERIFY(!forceBytes.isEmpty());

        AntennaControlDialog dialog(nullptr, AntennaControlDialog::Start::Empty);
        dialog.show();
        auto *open = dialog.findChild<QPushButton *>("antennaOpenConfig");
        auto *save = dialog.findChild<QPushButton *>("antennaSaveConfig");
        auto *run = dialog.findChild<QPushButton *>("antennaRun");
        auto *status = dialog.findChild<QLabel *>("antennaStatus");
        auto *source = dialog.findChild<QLabel *>("controlModelSource");
        auto *node = dialog.findChild<QLineEdit *>("controlProbeNode");
        auto *direction = dialog.findChild<QComboBox *>("controlProbeDirection");
        auto *follow = dialog.findChild<QPushButton *>("controlFollowObservation");
        auto *setupNode = dialog.findChild<QLineEdit *>("antennaObservationNode");
        auto *setupDirection = dialog.findChild<QLineEdit *>("antennaObservationDirection");
        auto *excitation = dialog.findChild<QComboBox *>("antennaExcitation");
        auto *force = dialog.findChild<QLineEdit *>("antennaForceCsv");
        auto *secondary = dialog.findChild<QComboBox *>("antennaSignal");
        auto *channel = dialog.findChild<QComboBox *>("antennaSignalChannel");
        auto *pick = dialog.findChild<QComboBox *>("antennaPickMode");
        auto *geometry = static_cast<AntennaGeometryView *>(dialog.findChild<QWidget *>("antennaGeometry"));
        QVERIFY(open && save && run && status && source && node && direction && follow && setupNode && setupDirection
                && excitation && force && secondary && channel && pick && geometry);
        QCOMPARE(dialog.property("runState").toString(), QString("empty"));
        QVERIFY(!run->isEnabled() && !save->isEnabled() && !pick->isEnabled());
        chooseFile(open, QDir(exampleDir()).filePath("n5-ringdown.json"));
        QCOMPARE(dialog.property("runState").toString(), QString("empty"));
        QVERIFY(status->text().contains("parameter settings"));

        chooseFile(open, modelPath);
        QVERIFY2(run->isEnabled(), qPrintable(status->text()));
        QVERIFY(pick->isEnabled());
        const QString fingerprint = dialog.property("controlModelFingerprint").toString();
        QCOMPARE(fingerprint.size(), 64);
        QCOMPARE(geometry->nodeCount(), 6648);
        RModel::writeLink(aliasPath, modelPath);
        QVERIFY(dialog.openFile(aliasPath));
        QCOMPARE(dialog.property("controlModelFingerprint").toString(), fingerprint);
        QCOMPARE(geometry->nodeCount(), 6648);

        QCOMPARE(node->text(), QString("N5"));
        setupNode->setText("N1");
        setupDirection->setText("1, 0, 0");
        QCOMPARE(node->text(), QString("N1"));
        QCOMPARE(direction->currentText(), QString("X"));
        node->setText("N19");
        setupNode->setText("N6");
        QCOMPARE(node->text(), QString("N19"));
        follow->click();
        QCOMPARE(node->text(), QString("N6"));
        setupNode->setText("N5");
        setupDirection->setText("0, 0, 1");
        QCOMPARE(node->text(), QString("N5"));
        QCOMPARE(direction->currentText(), QString("Z"));

        excitation->setCurrentIndex(excitation->findData("csv"));
        force->setText(forcePath);
        secondary->setCurrentIndex(secondary->findText("Sensor strain"));
        QVERIFY(channel->findText("E832") >= 0);
        channel->setCurrentText("E832");
        node->setText("N19");
        direction->setEditText("1, 0, 1");
        chooseFile(save, projectPath);
        QVERIFY2(QFileInfo(projectPath).isFile(), qPrintable(status->text()));
        QVERIFY(QFile::remove(modelPath));
        QVERIFY(QFile::remove(aliasPath));
        QVERIFY(QFile::remove(forcePath));
        const QString relocated = files.filePath("relocated.rcontrol");
        QVERIFY(QFile::rename(projectPath, relocated));
        chooseFile(open, relocated);
        QVERIFY2(run->isEnabled(), qPrintable(status->text()));
        QVERIFY(source->text().contains("relocated.rcontrol"));
        QCOMPARE(dialog.property("controlModelFingerprint").toString(), fingerprint);
        QCOMPARE(geometry->nodeCount(), 6648);
        QCOMPARE(excitation->currentData().toString(), QString("csv"));
        QVERIFY(force->text() != forcePath);
        QCOMPARE(readFile(force->text()), forceBytes);
        QCOMPARE(secondary->currentText(), QString("Sensor strain"));
        QCOMPARE(channel->currentText(), QString("E832"));
        QCOMPARE(node->text(), QString("N19"));
        QCOMPARE(direction->currentText(), QString("1, 0, 1"));
        setupNode->setText("N1");
        QCOMPARE(node->text(), QString("N19"));

        const QString loop = files.filePath("self-linked.rbm");
        RModel::writeLink(loop, loop);
        QVERIFY(!dialog.openFile(loop));
        QVERIFY(status->text().contains("cycle", Qt::CaseInsensitive));
        QCOMPARE(dialog.property("controlModelFingerprint").toString(), fingerprint);

        // A damaged embedded CSV must be rejected without replacing the loaded project.
        auto container = readObject(relocated);
        auto asset = container.value("forceHistory").toObject();
        QVERIFY(!asset.value("base64").toString().isEmpty());
        asset["base64"] = QString::fromLatin1(QByteArray("different force history").toBase64());
        container["forceHistory"] = asset;
        QFile damaged(files.filePath("damaged.rcontrol"));
        QVERIFY(damaged.open(QIODevice::WriteOnly));
        const auto damagedBytes = QJsonDocument(container).toJson(QJsonDocument::Compact);
        QCOMPARE(damaged.write(damagedBytes), damagedBytes.size());
        damaged.close();
        chooseFile(open, damaged.fileName());
        QVERIFY(status->text().contains("damaged"));
        QVERIFY(source->text().contains("relocated.rcontrol"));
        QCOMPARE(readFile(force->text()), forceBytes);

        QTemporaryDir emptyExamples;
        QVERIFY(emptyExamples.isValid());
        const auto originalExamples = qgetenv("RANGE_ANTENNA_EXAMPLE_DIR");
        qputenv("RANGE_ANTENNA_EXAMPLE_DIR", QFile::encodeName(emptyExamples.path()));
        const auto restoreExamples = qScopeGuard([originalExamples] {
            if (originalExamples.isNull()) qunsetenv("RANGE_ANTENNA_EXAMPLE_DIR");
            else qputenv("RANGE_ANTENNA_EXAMPLE_DIR", originalExamples);
        });
        AntennaControlDialog detached(nullptr, AntennaControlDialog::Start::Empty);
        QVERIFY(detached.openFile(relocated));
        QCOMPARE(detached.property("controlModelFingerprint").toString(), fingerprint);
        auto *detachedForce = detached.findChild<QLineEdit *>("antennaForceCsv");
        QVERIFY(detachedForce);
        QCOMPARE(readFile(detachedForce->text()), forceBytes);
    }

    void switchLiveProbeAndSignal()
    {
        AntennaControlDialog dialog(nullptr, AntennaControlDialog::Start::Empty);
        dialog.resize(1240, 880);
        dialog.show();
        auto *open = dialog.findChild<QPushButton *>("antennaOpenConfig");
        auto *run = dialog.findChild<QPushButton *>("antennaRun");
        auto *status = dialog.findChild<QLabel *>("antennaStatus");
        auto *table = dialog.findChild<QTableView *>("antennaTraces");
        auto *scope = static_cast<AntennaScopeView *>(dialog.findChild<QWidget *>("antennaScope"));
        auto *node = dialog.findChild<QLineEdit *>("controlProbeNode");
        auto *direction = dialog.findChild<QComboBox *>("controlProbeDirection");
        auto *primary = dialog.findChild<QComboBox *>("antennaResponseSignal");
        auto *secondary = dialog.findChild<QComboBox *>("antennaSignal");
        auto *channel = dialog.findChild<QComboBox *>("antennaSignalChannel");
        auto *hammer = dialog.findChild<QLineEdit *>("antennaHammerNode");
        auto *scene = dialog.findChild<QComboBox *>("antennaGeometryView");
        auto *geometry = dialog.findChild<QWidget *>("antennaGeometry");
        auto *duration = dialog.findChild<QLineEdit *>("antenna_duration_s");
        auto *stride = dialog.findChild<QLineEdit *>("antenna_output_every_controls");
        QVERIFY(open && run && status && table && scope && node && direction && primary && secondary && channel && hammer
                && scene && geometry && duration && stride);
        const QString fullCapture = qEnvironmentVariable("RANGE_CONTROL_FULL_CAPTURE");
        const bool fullRun = !fullCapture.isEmpty();
        chooseFile(open, QDir(exampleDir()).filePath(fullRun ? "antenna-ringdown.rcontrol" : "antenna.rbm"));
        QVERIFY2(run->isEnabled(), qPrintable(status->text()));
        auto *traces = static_cast<AntennaTraceModel *>(table->model());
        const auto state = [&] { return dialog.property("runState").toString(); };
        const QString capture = fullRun ? fullCapture : qEnvironmentVariable("RANGE_CONTROL_TEST_CAPTURE");
        if (!capture.isEmpty()) QVERIFY(QDir().mkpath(capture));
        if (!fullRun)
        {
            duration->setText("0.5");
            stride->setText("1");
        }
        const int expectedRows = fullRun ? 6001 : 51;
        QCOMPARE(hammer->text(), QString("N5"));
        QCOMPARE(primary->currentText(), QString("Observed displacement"));
        node->setText("N6648");
        const auto overview = geometry->grab().toImage();
        const int detail = scene->findText("Arm and attachments");
        QVERIFY(detail >= 0);
        scene->setCurrentIndex(detail);
        QVERIFY(geometry->grab().toImage() != overview);
        if (!capture.isEmpty()) QVERIFY(geometry->grab().save(QDir(capture).filePath("control-arm-and-attachments.png")));

        run->click();
        QVERIFY2(state() == "running", qPrintable(status->text()));
        double openMetres = 0, closedMetres = 0;
        constexpr int previous = 5; // After the hammer pulse at either output stride.
        QTRY_VERIFY_WITH_TIMEOUT(state() != "running" || scope->observationMetres(previous, &openMetres, &closedMetres), 180000);
        QVERIFY2(state() == "running", qPrintable(status->text()));
        QCOMPARE(openMetres, 0.);
        QCOMPARE(closedMetres, 0.);
        QCOMPARE(traces->number(0, traces->column("time_s")), 0.);
        QVERIFY(scope->observationMetres(0, &openMetres, &closedMetres));
        QCOMPARE(openMetres, 0.);
        QCOMPARE(closedMetres, 0.);

        const int strainSignal = secondary->findText("Sensor strain");
        const int voltageSignal = secondary->findText("Pushrod voltage");
        QVERIFY(strainSignal >= 0 && voltageSignal >= 0);
        secondary->setCurrentIndex(strainSignal);
        QVERIFY(channel->findText("E832") >= 0);
        channel->setCurrentText("E832");
        QVERIFY(traces->column("closed_sensor_strain", 1) >= 0);
        node->setText("N19");
        direction->setEditText("1, 0, 1");
        QCOMPARE(hammer->text(), QString("N5"));
        QTRY_VERIFY_WITH_TIMEOUT(scope->observationMetres(previous, &openMetres, &closedMetres), 15000);
        QVERIFY2(state() == "running", qPrintable(status->text()));
        if (!capture.isEmpty()) QVERIFY(dialog.grab().save(QDir(capture).filePath("control-live-node-and-strain.png")));

        const auto jobs = QDir(qEnvironmentVariable("RANGE_ANTENNA_RUN_DIR"));
        const auto runs = jobs.entryList({"run-*"}, QDir::Dirs | QDir::NoDotAndDotDot);
        QCOMPARE(runs.size(), 1);
        QFile history(jobs.filePath(runs.first() + "/nodal-history.bin"));
        QVERIFY(history.open(QIODevice::ReadOnly));
        constexpr qint64 nodeCount = 6648, nodeId = 19, recordWidth = 6 * sizeof(float);
        QVERIFY(history.seek((previous * nodeCount + nodeId - 1) * recordWidth));
        const auto record = history.read(recordWidth);
        QCOMPARE(record.size(), recordWidth);
        const auto component = [&](int index) {
            return double(std::bit_cast<float>(qFromLittleEndian<quint32>(record.constData() + index * sizeof(float))));
        };
        const double expectedOpen = (component(0) + component(2)) / std::sqrt(2.);
        const double expectedClosed = (component(3) + component(5)) / std::sqrt(2.);
        QVERIFY(std::abs(expectedOpen) > 1e-12 && std::abs(expectedClosed) > 1e-12);
        QVERIFY(std::abs(openMetres - expectedOpen) < 1e-14);
        QVERIFY(std::abs(closedMetres - expectedClosed) < 1e-14);
        if (!fullRun)
        {
            direction->setEditText("1e40, 0, 1e40");
            QTRY_VERIFY(scope->observationMetres(previous, &openMetres, &closedMetres));
            QVERIFY(std::abs(openMetres - expectedOpen) < 1e-14);
            QVERIFY(std::abs(closedMetres - expectedClosed) < 1e-14);
        }
        QVERIFY(scope->observationMetres(0, &openMetres, &closedMetres));
        QCOMPARE(openMetres, 0.);
        QCOMPARE(closedMetres, 0.);

        secondary->setCurrentIndex(voltageSignal);
        QVERIFY(channel->findText("E427") >= 0);
        channel->setCurrentText("E427");
        QVERIFY(traces->column("voltage_v", 1) >= 0);
        QCOMPARE(state(), QString("running"));
        if (fullRun)
        {
            scene->setCurrentIndex(0);
            node->setText("N5");
            direction->setCurrentText("Z");
            channel->setCurrentText("E257");
        }
        QTRY_VERIFY_WITH_TIMEOUT(state() != "running", fullRun ? 30 * 60 * 1000 : 180000);
        QVERIFY2(state() == "complete", qPrintable(status->text()));
        QCOMPARE(traces->rowCount(), expectedRows);
        QTRY_VERIFY(scope->observationMetres(expectedRows - 1, &openMetres, &closedMetres));
        if (!capture.isEmpty()) QVERIFY(dialog.grab().save(QDir(capture).filePath("control-node-and-voltage.png")));
        if (fullRun)
        {
            const QString csv = QDir(capture).filePath("control-traces.csv");
            const QString receipt = QDir(capture).filePath("control-receipt.json");
            auto *exportCsv = dialog.findChild<QPushButton *>("antennaExport");
            auto *exportReceipt = dialog.findChild<QPushButton *>("antennaExportReceipt");
            QVERIFY(exportCsv && exportReceipt);
            QVERIFY(!QFileInfo::exists(csv) && !QFileInfo::exists(receipt));
            chooseFile(exportCsv, csv);
            chooseFile(exportReceipt, receipt);
            QFile series(csv);
            QVERIFY2(series.open(QIODevice::ReadOnly), qPrintable(status->text()));
            QVERIFY(series.readLine().contains("closed_probe_N5_dir_0_0_1_m"));
            QCOMPARE(series.readAll().count('\n'), expectedRows);
            QCOMPARE(readObject(receipt).value("config").toObject().value("duration_s").toDouble(), 120.);
        }
    }

    void runLiveAndExport()
    {
        AntennaControlDialog dialog;
        dialog.resize(1240, 880);
        dialog.show();
        auto *run = dialog.findChild<QPushButton *>("antennaRun");
        auto *stop = dialog.findChild<QPushButton *>("antennaStop");
        auto *status = dialog.findChild<QLabel *>("antennaStatus");
        auto *table = dialog.findChild<QTableView *>("antennaTraces");
        auto *duration = dialog.findChild<QLineEdit *>("antenna_duration_s");
        auto *gain = dialog.findChild<QLineEdit *>("antenna_gain_v_per_strain_rate");
        auto *voltageMax = dialog.findChild<QLineEdit *>("antenna_voltage_max_v");
        auto *excitation = dialog.findChild<QComboBox *>("antennaExcitation");
        auto *forceFile = dialog.findChild<QLineEdit *>("antennaForceCsv");
        QVERIFY(run && stop && status && table && duration && gain && voltageMax && excitation && forceFile);
        const auto state = [&dialog] { return dialog.property("runState").toString(); };
        const QString capture = qEnvironmentVariable("RANGE_ANTENNA_TEST_CAPTURE");
        const QString out = capture.isEmpty() ? QDir::tempPath() : capture;
        QVERIFY(QDir().mkpath(out));
        // Capture runs use the selected classroom configuration at its full duration.
        const QString preset = qEnvironmentVariable("RANGE_ANTENNA_TEST_PRESET");
        if (!preset.isEmpty())
        {
            QVERIFY2(QFileInfo(preset).isFile(), qPrintable(preset));
            chooseFile(dialog.findChild<QPushButton *>("antennaOpenConfig"), preset);
            if (QFileInfo(preset).fileName() == QStringLiteral("n5-ringdown.json"))
            {
                auto *response = dialog.findChild<QComboBox *>("antennaResponseSignal");
                QVERIFY(response);
                response->setCurrentIndex(response->findText("Observed displacement"));
                QCOMPARE(response->currentText(), QString("Observed displacement"));
            }
        }
        if (capture.isEmpty()) duration->setText("0.12");
        run->click();
        QCOMPARE(state(), QString("running"));
        const int liveSamples = capture.isEmpty() ? 3 : (preset.isEmpty() ? 150 : 15);
        QTRY_VERIFY_WITH_TIMEOUT(state() != "running" || table->model()->rowCount() > liveSamples, 180000);
        QVERIFY2(state() == "running", qPrintable(status->text()));
        QVERIFY(stop->isEnabled());
        if (!capture.isEmpty()) QVERIFY(dialog.grab().save(QDir(out).filePath("antenna-running.png")));
        const int completionTimeout = !capture.isEmpty() && !preset.isEmpty() ? 30 * 60 * 1000 : 240000;
        QTRY_VERIFY_WITH_TIMEOUT(state() != "running", completionTimeout);
        QVERIFY2(state() == "complete", qPrintable(status->text()));
        if (!capture.isEmpty())
        {
            QVERIFY(dialog.grab().save(QDir(out).filePath("antenna-scope.png")));
            auto *tabs = dialog.findChild<QTabWidget *>("antennaSettings");
            QVERIFY(tabs);
            for (int i = 0; i < tabs->count(); ++i)
                if (tabs->tabText(i) == "Controller") tabs->setCurrentIndex(i);
            QVERIFY(gain->isVisible());
            QVERIFY(dialog.grab().save(QDir(out).filePath("antenna-controller.png")));
            tabs->setCurrentIndex(0);
        }
        auto *traces = static_cast<AntennaTraceModel *>(table->model());
        QCOMPARE(dialog.property("sampleCount").toInt(), traces->rowCount());
        QVERIFY(traces->rowCount() > 1);
        const auto peakDrive = [&] {
            double peak = 0;
            const int voltage = traces->column("voltage_v", 0);
            for (int row = 0; row < traces->rowCount(); ++row)
                peak = std::max(peak, std::abs(traces->number(row, voltage)));
            return peak;
        };
        QVERIFY(peakDrive() > 0);
        const QString csv = QDir(out).filePath("antenna-traces.csv");
        const QString receipt = QDir(out).filePath("antenna-receipt.json");
        const QString configuration = QDir(out).filePath("antenna-configuration.json");
        for (const auto &name : {csv, receipt, configuration})
            QVERIFY2(!QFileInfo::exists(name), qPrintable("Test output already exists: " + name));
        chooseFile(dialog.findChild<QPushButton *>("antennaExport"), csv);
        chooseFile(dialog.findChild<QPushButton *>("antennaExportReceipt"), receipt);
        chooseFile(dialog.findChild<QPushButton *>("antennaSaveConfig"), configuration);
        QFile series(csv);
        QVERIFY(series.open(QIODevice::ReadOnly));
        QVERIFY(series.readLine().contains("closed_displacement_m"));
        QCOMPARE(series.readAll().count('\n'), traces->rowCount());
        const auto report = readObject(receipt);
        QVERIFY(!report.isEmpty());
        const auto actual = report.value("config").toObject();
        const double endTime = duration->text().toDouble();
        const int controls = report.value("control_intervals").toInt();
        const int outputStride = actual.value("output_every_controls").toInt(1);
        QCOMPARE(traces->rowCount(), 1 + (controls + outputStride - 1) / outputStride);
        QCOMPARE(actual.value("duration_s").toDouble(), endTime);
        QCOMPARE(traces->number(traces->rowCount() - 1, traces->column("time_s")), endTime);
        const double feStep = actual.value("fe_dt_s").toDouble();
        const auto hammer = actual.value("excitation").toObject();
        if (QFileInfo(preset).fileName() == QStringLiteral("n5-ringdown.json"))
        {
            QCOMPARE(report.value("fe_steps").toInt(), int(std::lround(endTime / feStep)) + 4);
            const int meanForce = traces->column("interval_mean_force_n", 2);
            QVERIFY(meanForce >= 0);
            double impulse = 0.;
            for (int row = 1; row < traces->rowCount(); ++row)
                impulse += traces->number(row, meanForce) * (traces->number(row, 0) - traces->number(row - 1, 0));
            QVERIFY(std::abs(impulse - 0.01) < 1e-12);
        }
        else if (hammer.value("pulse_substeps").toInt(1) == 1)
            QCOMPARE(report.value("fe_steps").toInt(), int(std::lround(endTime / feStep)));
        if (!preset.isEmpty())
        {
            const auto requested = readObject(preset);
            QCOMPARE(report.value("method"), requested.value("method"));
            const auto load = requested.value("excitation").toObject();
            if (load.value("kind").toString() == "impulse")
            {
                const auto impulse = report.value("force_impulse_ns").toArray();
                QCOMPARE(impulse.size(), 3);
                const double magnitude = std::hypot(impulse[0].toDouble(), impulse[1].toDouble(), impulse[2].toDouble());
                QVERIFY(std::abs(magnitude - load.value("impulse_ns").toDouble()) < 1e-10);
            }
        }
        QVERIFY(!readObject(configuration).value("actuator_ids").toArray().isEmpty());

        // Cancel a fresh real process then rerun with a three-axis external load and zero gain.
        run->click();
        QCOMPARE(state(), QString("running"));
        stop->click();
        QTRY_COMPARE_WITH_TIMEOUT(state(), QString("stopped"), 20000);
        gain->setText("0");
        voltageMax->setText("10");
        duration->setText("0.04");
        // Resolve the 4 ms CSV hammer even when the preceding job used impact-only substeps.
        dialog.findChild<QLineEdit *>("antenna_fe_dt_s")->setText("0.0005");
        excitation->setCurrentIndex(excitation->findData("csv"));
        QTemporaryDir csvProject;
        QVERIFY(csvProject.isValid());
        const QString externalForce = csvProject.filePath("external-force.csv");
        const QString portable = csvProject.filePath("csv-run.rcontrol");
        QVERIFY(QFile::copy(QDir(exampleDir()).filePath("hammer.csv"), externalForce));
        forceFile->setText(externalForce);
        QCOMPARE(state(), QString("dirty"));
        chooseFile(dialog.findChild<QPushButton *>("antennaSaveConfig"), portable);
        QVERIFY2(QFileInfo::exists(portable), qPrintable(status->text()));
        QVERIFY(QFile::remove(externalForce));
        chooseFile(dialog.findChild<QPushButton *>("antennaOpenConfig"), portable);
        QCOMPARE(state(), QString("ready"));
        run->click();
        QTRY_VERIFY_WITH_TIMEOUT(state() != "running", 180000);
        QVERIFY2(state() == "complete", qPrintable(status->text()));
        QCOMPARE(peakDrive(), 0.);
        const int open = traces->column("open_displacement_m");
        const int closed = traces->column("closed_displacement_m");
        double peak = 0;
        for (int row = 0; row < traces->rowCount(); ++row)
        {
            const double displacement = traces->number(row, open);
            QVERIFY(std::abs(displacement - traces->number(row, closed)) < 1e-12);
            peak = std::max(peak, std::abs(displacement));
        }
        QVERIFY(peak > 0.);
        chooseFile(dialog.findChild<QPushButton *>("antennaOpenConfig"), configuration);
        QCOMPARE(state(), QString("dirty"));
        QVERIFY(gain->text().toDouble() > 0.);
    }
};

int main(int argc, char **argv)
{
    if (qEnvironmentVariableIsSet("RANGE_CONTROL_FULL_CAPTURE") && !qEnvironmentVariableIsSet("QTEST_FUNCTION_TIMEOUT"))
        qputenv("QTEST_FUNCTION_TIMEOUT", "2100000");
    const QString root = QStringLiteral(RANGE_WORKFLOW_SOURCE_ROOT "/../artifacts/antenna-dialog-tests");
    if (!QDir().mkpath(root)) return 2;
    QTemporaryDir work(QDir(root).filePath("run-XXXXXX"));
    if (!work.isValid()) return 2;
    const auto env = [&](const char *key, const QString &dir) {
        const auto path = QDir::cleanPath(work.filePath(dir));
        if (!QDir().mkpath(path)) qFatal("Could not create test directory");
        qputenv(key, QFile::encodeName(path));
    };
    for (const char *key : {"TMPDIR", "TMP", "TEMP"}) env(key, "tmp");
    env("RANGE_ANTENNA_RUN_DIR", "jobs");
    env("XDG_CONFIG_HOME", "config");
    env("XDG_CACHE_HOME", "cache");
    env("XDG_DATA_HOME", "data");
    QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
    QApplication application(argc, argv);
    TestAntennaControlDialog test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_antenna_control_dialog.moc"
