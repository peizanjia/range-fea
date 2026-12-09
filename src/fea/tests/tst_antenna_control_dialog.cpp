#include "antenna_control_dialog.h"
#include "antenna_control_views.h"

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTabWidget>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <algorithm>
#include <cmath>

namespace
{
QJsonObject readObject(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object() : QJsonObject{};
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
        forceFile->setText(QDir(exampleDir()).filePath("hammer.csv"));
        QCOMPARE(state(), QString("dirty"));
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
