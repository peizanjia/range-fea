#include "piezo_comparison_widget.h"
#include "series_plot_widget.h"

#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QSignalSpy>
#include <QSlider>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>

namespace
{
QByteArray fixture(int count = 3, double factor = 1.0, double timeOffset = 0.0)
{
    QByteArray payload = "\"completedFE [1]\",\"time [s]\",\"controlTick [1]\",\"controlPhase [1]\",\"stateSha256\",\"node:5:displacement:Z [m]\",\"piezo:action:drive:requested [V]\",\"piezo:action:drive:applied [V]\"\n";
    for (int i = 0; i < count; ++i) payload += QByteArray::number(i) + ',' + QByteArray::number(timeOffset + i * 0.01, 'g', 17)
        + ',' + QByteArray::number(i) + ",0,\"" + QByteArray(64, 'd') + "\"," + QByteArray::number(factor * (i + 1) * 0.001, 'g', 17)
        + ',' + QByteArray::number(3 * i) + ',' + QByteArray::number(i) + '\n';
    QJsonArray channels{
        QJsonObject{{"channelId", "node:5:displacement:Z"}, {"unit", "m"}, {"quantity", "displacement"}, {"axis", "Z"}, {"physicalNodeId", 5}},
        QJsonObject{{"channelId", "piezo:action:drive:requested"}, {"unit", "V"}, {"quantity", "voltageAction"}, {"axis", "requested"}, {"portId", "drive"}, {"actionRecord", true}},
        QJsonObject{{"channelId", "piezo:action:drive:applied"}, {"unit", "V"}, {"quantity", "voltageAction"}, {"axis", "applied"}, {"portId", "drive"}, {"actionRecord", true}}};
    QJsonObject metadata{{"schema", "range.piezo-accepted-trace-timeseries/v1"}, {"baseModelSha256", QString(64, 'a')},
        {"artifactSha256", QString(64, 'b')}, {"family", "layered"}, {"modelFamily", "planarBeam"}, {"dt", 0.01},
        {"recordCount", count}, {"firstTime", timeOffset}, {"lastTime", timeOffset + (count - 1) * 0.01},
        {"coverage", "selected imported samples"}, {"channels", channels},
        {"csvPayloadSha256", QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex())}};
    return "# " + QJsonDocument(metadata).toJson(QJsonDocument::Compact) + '\n' + payload;
}

QByteArray acceptedRecords()
{
    QByteArray payload = "completedFE [1],time [s],controlTick [1],controlPhase [1],"
        "node:5:Z:q.absolute [m],action:drive patch:heldRequested [V],action:drive patch:applied [V]\n"
        "0,0,0,0,0.001,0,0\n1,0.01,1,0,0.002,9,4\n2,0.02,2,0,0.003,8,5\n";
    QJsonArray records;
    for (int step = 0; step < 3; ++step)
        records.append(QJsonObject{{"completedFE",step}, {"sha256",QString(64,'e')}});
    const QJsonObject metadata{{"schema","range.piezo-accepted-timeseries/v1"}, {"family","planarBeam"},
        {"modelFamily","planarBeam"}, {"recordCount",3}, {"firstTime",0}, {"lastTime",0.02},
        {"records",records}, {"physicalNodeIds",QJsonArray{5}}, {"sourceFingerprint",QString(64,'a')},
        {"csvPayloadSha256",QString::fromLatin1(QCryptographicHash::hash(payload,QCryptographicHash::Sha256).toHex())}};
    return "# " + QJsonDocument(metadata).toJson(QJsonDocument::Compact) + '\n' + payload;
}

QByteArray edited(QByteArray bytes, const QByteArray &from, const QByteArray &to, bool rehash = true)
{
    const int first = bytes.indexOf('\n');
    auto metadata = QJsonDocument::fromJson(bytes.left(first).mid(2)).object();
    QByteArray payload = bytes.mid(first + 1);
    payload.replace(from, to);
    if (rehash) metadata["csvPayloadSha256"] = QString::fromLatin1(QCryptographicHash::hash(payload, QCryptographicHash::Sha256).toHex());
    return "# " + QJsonDocument(metadata).toJson(QJsonDocument::Compact) + '\n' + payload;
}

QString writeFile(const QTemporaryDir &directory, const QString &name, const QByteArray &bytes)
{
    const QString path = directory.filePath(name);
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size()) return {};
    return path;
}

bool loadThree(PiezoComparisonWidget &widget, const QTemporaryDir &directory, int count, QString *error)
{
    for (int i = 0; i < 3; ++i) {
        const QString path = writeFile(directory, QStringLiteral("source-%1.csv").arg(i), fixture(count, 1.0 / (i + 1)));
        if (!widget.importCsv(PiezoComparisonWidget::Slot(i), path, error)) return false;
    }
    return true;
}
}

class TestPiezoComparisonWidget : public QObject
{
    Q_OBJECT
private slots:
    void linkedPlotsAndRawTable()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        PiezoComparisonWidget widget;
        QSignalSpy availability(&widget, &PiezoComparisonWidget::exportAvailabilityChanged);
        QString error;
        QVERIFY2(loadThree(widget, directory, 3, &error), qPrintable(error));
        QVERIFY(widget.canExport());
        QCOMPARE(availability.count(), 1);
        auto *upper = widget.findChild<SeriesPlotWidget *>("comparisonDisplacementPlot");
        auto *lower = widget.findChild<SeriesPlotWidget *>("comparisonVoltagePlot");
        QVERIFY(upper && lower);
        QCOMPARE(upper->dataset().traces.size(), 3);
        QCOMPARE(lower->dataset().traces.size(), 2);
        QCOMPARE(upper->dataset().yUnit, QString("mm"));
        QCOMPARE(lower->dataset().yUnit, QString("V"));
        QCOMPARE(upper->dataset().traces[0].points[0], QPointF(0, 1));
        QCOMPARE(upper->dataset().traces[1].points[0], QPointF(0, .5));
        QCOMPARE(upper->dataset().traces[2].originalOrdinals, lower->dataset().traces[0].originalOrdinals);
        QVERIFY(lower->setCursor({"applied", 2}, &error));
        QCOMPARE(upper->cursor()->ordinal, quint64(2));
        auto *slider = widget.findChild<QSlider *>("comparisonCursor");
        QCOMPARE(slider->value(), 2);
        slider->setValue(1);
        QCOMPARE(lower->cursor()->ordinal, quint64(1));
        upper->setDisplayHeld(true);
        QVERIFY(lower->isDisplayHeld());
        lower->setDisplayHeld(false);
        QVERIFY(!upper->isDisplayHeld());
        auto *table = widget.findChild<QTableView *>("comparisonRawSamples");
        QCOMPARE(table->model()->rowCount(), 3);
        QCOMPARE(table->model()->index(0, 2).data().toString().toDouble(), .001);
        auto *metrics = widget.findChild<QTableWidget *>("comparisonMetrics");
        QCOMPARE(metrics->item(1, 2)->text(), QString("-50.00%"));
        widget.clearSources();
        QVERIFY(!widget.canExport());
        QCOMPARE(availability.count(), 2);
        QCOMPARE(table->model()->rowCount(), 0);
        QVERIFY(upper->dataset().traces.isEmpty());
    }

    void decimationAndCompleteExport()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        PiezoComparisonWidget widget;
        QString error;
        QVERIFY2(loadThree(widget, directory, 2001, &error), qPrintable(error));
        auto *upper = widget.findChild<SeriesPlotWidget *>("comparisonDisplacementPlot");
        auto *lower = widget.findChild<SeriesPlotWidget *>("comparisonVoltagePlot");
        QCOMPARE(upper->dataset().traces[0].points.size(), 1000);
        QCOMPARE(upper->dataset().traces[0].originalOrdinals.first(), quint64(0));
        QCOMPARE(upper->dataset().traces[0].originalOrdinals.last(), quint64(2000));
        QCOMPARE(upper->dataset().traces[2].originalOrdinals, lower->dataset().traces[1].originalOrdinals);
        const QString path = directory.filePath("comparison.csv");
        QVERIFY2(widget.exportCsv(path, &error), qPrintable(error));
        QFile output(path); QVERIFY(output.open(QIODevice::ReadOnly));
        const auto bytes = output.readAll();
        QCOMPARE(bytes.count('\n'), 2003);
        const auto metadata = QJsonDocument::fromJson(bytes.left(bytes.indexOf('\n')).mid(2)).object();
        QCOMPARE(metadata.value("recordCount").toInt(), 2001);
        QCOMPARE(metadata.value("sources").toArray().size(), 3);
        QVERIFY(bytes.contains("Baseline:node:5:displacement:Z [m]"));
        QVERIFY(bytes.contains("MPC:piezo:action:drive:applied [V]"));
        QVERIFY(!widget.exportCsv(directory.filePath("source-0.csv"), &error));
        QVERIFY(error.contains("overwrite"));
    }

    void acceptedRecordAndTraceUseTheSamePhysicalChannels()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        PiezoComparisonWidget widget;
        QString error;
        QVERIFY2(widget.importCsv(PiezoComparisonWidget::Slot::Baseline,
                                 writeFile(directory,"baseline-records.csv",acceptedRecords()),&error),qPrintable(error));
        QVERIFY2(widget.importCsv(PiezoComparisonWidget::Slot::Lqr,
                                 writeFile(directory,"lqr-trace.csv",fixture()),&error),qPrintable(error));
        QVERIFY2(widget.importCsv(PiezoComparisonWidget::Slot::Mpc,
                                 writeFile(directory,"mpc-records.csv",acceptedRecords()),&error),qPrintable(error));
        auto *voltage = widget.findChild<SeriesPlotWidget *>("comparisonVoltagePlot");
        auto *table = widget.findChild<QTableView *>("comparisonRawSamples")->model();
        QCOMPARE(table->rowCount(),3);
        QCOMPARE(voltage->dataset().traces[0].points[1],QPointF(0.01,9));
        QCOMPARE(voltage->dataset().traces[1].points[1],QPointF(0.01,4));
        QCOMPARE(table->index(1,5).data().toDouble(),9.0);
        QCOMPARE(table->index(1,6).data().toDouble(),4.0);
        const QString path = directory.filePath("snapshot-comparison.csv");
        QVERIFY2(widget.exportCsv(path,&error),qPrintable(error));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto output = file.readAll();
        QVERIFY(output.contains("MPC:node:5:Z:q.absolute [m]"));
        QVERIFY(output.contains("LQR:stateSha256"));
        QVERIFY(!output.contains("MPC:stateSha256"));
        auto invalid = acceptedRecords();
        invalid.replace(QByteArray(64,'e'),"bad hash");
        QVERIFY(!widget.importCsv(PiezoComparisonWidget::Slot::Mpc,writeFile(directory,"bad-record.csv",invalid),&error));
        QVERIFY2(error.contains("record identity"),qPrintable(error));
        QCOMPARE(voltage->dataset().traces[0].points[1],QPointF(0.01,9));
    }

    void invalidReplacementRetainsPriorComparison_data()
    {
        QTest::addColumn<QByteArray>("bytes");
        QTest::addColumn<QString>("message");
        QTest::newRow("hash") << edited(fixture(), ",0.001,", ",0.009,", false) << QString("SHA-256 mismatch");
        QTest::newRow("time-grid") << fixture(3, 1, .01) << QString("physical times differ");
        QTest::newRow("nonfinite") << edited(fixture(), ",0.001,", ",nan,") << QString("nonfinite");
        QTest::newRow("missing") << edited(fixture(), ",0.001,", ",,") << QString("Missing");
        QTest::newRow("state-hash") << edited(fixture(), QByteArray(64, 'd'), "bad") << QString("state hash");
        QTest::newRow("row-shape") << edited(fixture(), ",0.001,0,0", ",0.001,0") << QString("Malformed");
        QTest::newRow("fractional-step") << edited(fixture(), "0,0,0,0,", "0.1,0,0,0,") << QString("integers");
        QTest::newRow("duplicate-time") << edited(fixture(), "1,0.01,1,0", "1,0,1,0") << QString("increase strictly");
        auto modelBytes = fixture(); modelBytes.replace("planarBeam", "flatPlate");
        QTest::newRow("model-family") << modelBytes << QString("modelFamily differs");
        auto units = fixture(); units.replace("\"unit\":\"m\"", "\"unit\":\"mm\"");
        QTest::newRow("units") << units << QString("units");
    }

    void invalidReplacementRetainsPriorComparison()
    {
        QFETCH(QByteArray, bytes); QFETCH(QString, message);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        PiezoComparisonWidget widget;
        QString error;
        QVERIFY2(loadThree(widget, directory, 3, &error), qPrintable(error));
        auto *plot = widget.findChild<SeriesPlotWidget *>("comparisonDisplacementPlot");
        const auto generation = plot->datasetGeneration();
        const QString path = writeFile(directory, "invalid.csv", bytes);
        QVERIFY(!widget.importCsv(PiezoComparisonWidget::Slot::Lqr, path, &error));
        QVERIFY2(error.contains(message, Qt::CaseInsensitive), qPrintable(error));
        QVERIFY(widget.canExport());
        QCOMPARE(plot->datasetGeneration(), generation);
        QVERIFY2(widget.exportCsv(directory.filePath("retained.csv"), &error), qPrintable(error));
    }

    void realFixtureSmoke()
    {
        const QString fixturePath = qEnvironmentVariable("RANGE_PIEZO_COMPARISON_FIXTURES");
        if (fixturePath.isEmpty()) QSKIP("Opt-in accepted-trace fixtures were not supplied.");
        const QDir fixtureDirectory(fixturePath);
        QVERIFY2(fixtureDirectory.exists("cantilever-none.csv"), qPrintable(fixturePath));
        PiezoComparisonWidget widget;
        QString error;
        const QStringList names{"none", "LQR", "MPC"};
        for (int i = 0; i < 3; ++i) QVERIFY2(widget.importCsv(PiezoComparisonWidget::Slot(i), fixtureDirectory.filePath("cantilever-" + names[i] + ".csv"), &error), qPrintable(error));
        QVERIFY(widget.canExport());
        QCOMPARE(widget.findChild<QTableView *>("comparisonRawSamples")->model()->rowCount(), 1661);
        widget.resize(1360, 1040);
        widget.show();
        QTest::qWait(50);
        const QString output = qEnvironmentVariable("RANGE_PIEZO_COMPARISON_SCREENSHOT");
        if (!output.isEmpty()) QVERIFY(widget.grab().save(output));
    }

    void recomputedNativeRecordsSmoke()
    {
        const QString fixturePath = qEnvironmentVariable("RANGE_PIEZO_COMPARISON_RECORD_FIXTURES");
        if (fixturePath.isEmpty()) QSKIP("Opt-in native-record fixtures were not supplied.");
        const QDir fixtureDirectory(fixturePath);
        PiezoComparisonWidget widget;
        QString error;
        const QStringList names{"none","LQR","MPC"};
        for (int i = 0; i < names.size(); ++i)
            QVERIFY2(widget.importCsv(PiezoComparisonWidget::Slot(i),fixtureDirectory.filePath("cantilever-" + names[i] + ".csv"),&error),qPrintable(error));
        QVERIFY(widget.canExport());
        auto *raw = widget.findChild<QTableView *>("comparisonRawSamples")->model();
        QCOMPARE(raw->rowCount(),1660);
        QCOMPARE(raw->index(0,1).data().toDouble(),0.0002);
        QCOMPARE(raw->index(1659,1).data().toDouble(),0.332);
        auto *metrics = widget.findChild<QTableWidget *>("comparisonMetrics");
        QCOMPARE(metrics->item(1,2)->text(),QString("-30.07%"));
        QCOMPARE(metrics->item(2,2)->text(),QString("-34.73%"));
    }
};

QTEST_MAIN(TestPiezoComparisonWidget)
#include "tst_piezo_comparison_widget.moc"
