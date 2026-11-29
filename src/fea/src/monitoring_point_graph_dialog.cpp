#include <QVBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPushButton>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QMessageBox>
#include <QSaveFile>
#include <QTextStream>
#include <QCryptographicHash>
#include <QDataStream>
#include <QCheckBox>
#include <algorithm>

#include <rbl_error.h>
#include <rbl_logger.h>

#include "monitoring_point_graph_dialog.h"
#include "graph_data.h"

MonitoringPointGraphDialog::MonitoringPointGraphDialog(const QString &monitoringFileName, QWidget *parent) :
    QDialog(parent),
    sourceFileName(monitoringFileName)
{
    try
    {
        this->readDataFromFile(monitoringFileName);
    }
    catch (const RError &error)
    {
        RLogger::error("Failed to read monitoring point data from file \'%s\'. %s.\n",
                       monitoringFileName.toUtf8().constData(),
                       error.getMessage().toUtf8().constData());
    }

    QIcon closeIcon(":/icons/action/pixmaps/range-close.svg");

    this->setWindowTitle(tr("Monitoring point"));
    this->resize(600,400);

    QVBoxLayout *mainLayout = new QVBoxLayout;
    this->setLayout (mainLayout);

    QLabel *label = new QLabel(tr("Source: %1").arg(QFileInfo(monitoringFileName).fileName()));
    label->setObjectName("monitoringSourceLabel");
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::TextSelectableByMouse);
    label->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    label->setToolTip(QStringLiteral("<qt>%1</qt>").arg(monitoringFileName.toHtmlEscaped()));
    mainLayout->addWidget(label);

    this->monitoringPointsCombo = new QComboBox;
    QList<RMonitoringPoint> keys = this->data.keys();
    for (int i=0;i<keys.size();i++)
    {
        QString text(RVariable::getName(keys[i].getVariableType())
                     + " [" + QLocale().toString(keys[i].getPosition()[0])
                     + "; " + QLocale().toString(keys[i].getPosition()[1])
                     + "; " + QLocale().toString(keys[i].getPosition()[2]) + "]");
        this->monitoringPointsCombo->addItem(text);
    }
    mainLayout->addWidget(this->monitoringPointsCombo);

    this->valuesTree = new QTreeWidget;
    this->populateValuesTree();
    mainLayout->addWidget(this->valuesTree);

    QPushButton *showGraphButton = new QPushButton(tr("Display in graph"));
    QHBoxLayout *actionsLayout = new QHBoxLayout;
    actionsLayout->addWidget(showGraphButton);
    QPushButton *exportButton = new QPushButton(tr("Export CSV…"));
    exportButton->setObjectName("monitoringExportCsvButton");
    exportButton->setEnabled(!this->data.isEmpty());
    showGraphButton->setEnabled(!this->data.isEmpty());
    actionsLayout->addWidget(exportButton);
    actionsLayout->addStretch();
    mainLayout->addLayout(actionsLayout);
    QObject::connect(exportButton,&QPushButton::clicked,this,[this]() {
        const QString fileName = QFileDialog::getSaveFileName(this,tr("Export monitoring history"),
                                                             QString(),tr("CSV files (*.csv)"));
        if (fileName.isEmpty()) return;
        QString error;
        if (!this->exportCsv(fileName,&error))
            QMessageBox::warning(this,tr("Export monitoring history"),error);
    });

    QObject::connect(showGraphButton,&QPushButton::clicked,this,&MonitoringPointGraphDialog::onDisplayInGraphClicked);

    QDialogButtonBox *buttonBox = new QDialogButtonBox;
    mainLayout->addWidget(buttonBox);

    QPushButton *closeButton = new QPushButton(closeIcon, tr("Close"));
    buttonBox->addButton(closeButton,QDialogButtonBox::AcceptRole);

    QObject::connect(buttonBox,&QDialogButtonBox::accepted,this,&QDialog::accept);

    QObject::connect(this->monitoringPointsCombo,&QComboBox::currentIndexChanged,this,&MonitoringPointGraphDialog::onCurrentIndexChanged);
}

int MonitoringPointGraphDialog::exec()
{
    int retVal = QDialog::exec();

    return retVal;
}

void MonitoringPointGraphDialog::readDataFromFile(const QString &fileName)
{
    if (fileName.isEmpty())
    {
        throw RError(RError::Type::InvalidFileName,R_ERROR_REF,"Empty file name was provided");
    }

    RFile file(fileName,RFile::ASCII);

    if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
    {
        throw RError(RError::Type::OpenFile,R_ERROR_REF,"Failed to open the file \'%s\'.",fileName.toUtf8().constData());
    }

    RMonitoringPoint monitoringPoint;
    while (!file.getTextStream().atEnd())
    {
        uint iteration;
        RRVector valueVector;
        try
        {
            monitoringPoint.readRecordFromFile(file,iteration,valueVector);
        }
        catch (const RError &error)
        {
            if (file.getTextStream().atEnd())
            {
                continue;
            }
            file.close();
            throw error;
        }
        this->data[monitoringPoint].append({iteration,valueVector});
    }

    file.close();
}

void MonitoringPointGraphDialog::populateValuesTree()
{
    this->valuesTree->clear();

    int index = this->monitoringPointsCombo->currentIndex();
    if (index < 0)
    {
        return;
    }
    QList<RMonitoringPoint> keys = this->data.keys();
    const QVector<Sample> &values = this->data[keys[index]];
    const QStringList labels = this->valueLabels();
    const uint nColumns = uint(labels.size());
    this->valuesTree->setColumnCount(nColumns+1);
    this->valuesTree->setHeaderLabels(QStringList{tr("Recorded sample index")} + labels);

    for (int i=0;i<values.size();i++)
    {
        QTreeWidgetItem *item = new QTreeWidgetItem(this->valuesTree);
        item->setText(0,QLocale().toString(values[i].index));
        for (uint j=0;j<values[i].values.size();j++)
        {
            item->setText(j+1,QLocale().toString(values[i].values[j]));
        }
    }

    for (uint i=0;i<nColumns+1;i++)
    {
        this->valuesTree->resizeColumnToContents(i);
    }
}

QStringList MonitoringPointGraphDialog::valueLabels() const
{
    const int index = this->monitoringPointsCombo->currentIndex();
    if (index < 0) return {};
    const auto point = this->data.keys()[index];
    const auto type = point.getVariableType();
    uint count = 0;
    for (const Sample &sample : this->data.value(point))
        count = std::max(count,uint(sample.values.size()));

    // Only assign physical component names for vector types defined by the model library.
    bool cartesian = false;
    switch (type)
    {
        case R_VARIABLE_ACCELERATION:
        case R_VARIABLE_ANGULAR_ACCELERATION:
        case R_VARIABLE_ANGULAR_VELOCITY:
        case R_VARIABLE_CURRENT_DENSITY:
        case R_VARIABLE_DISPLACEMENT:
        case R_VARIABLE_ELECTRIC_FIELD:
        case R_VARIABLE_FORCE:
        case R_VARIABLE_FORCE_UNIT_AREA:
        case R_VARIABLE_G_ACCELERATION:
        case R_VARIABLE_HEAT_FLUX:
        case R_VARIABLE_MAGNETIC_FIELD:
        case R_VARIABLE_MASS_FLOW_RATE:
        case R_VARIABLE_VELOCITY:
            cartesian = true;
            break;
        default: break;
    }
    QStringList labels;
    const QStringList axes{"X", "Y", "Z"};
    const QString units = RVariable::getUnits(type);
    for (uint i=0;i<count;i++)
    {
        QString label = RVariable::getName(type);
        if (cartesian && count == 3) label += " " + axes[int(i)];
        else if (type == R_VARIABLE_STRESS_NORMAL && count == 3) label += " " + axes[int(i)];
        else if (type == R_VARIABLE_STRESS_SHEAR && count == 3)
            label += " " + QStringList{"XY", "XZ", "YZ"}[int(i)];
        else if (count > 1) label += tr(" component %1").arg(i+1);
        if (!units.isEmpty()) label += " [" + units + "]";
        labels.append(label);
    }
    return labels;
}

GraphData MonitoringPointGraphDialog::selectedGraphData() const
{
    GraphData graphData;
    graphData.setTitle(this->monitoringPointsCombo->currentText());
    graphData.setTypeMask(GRAPH_LINES);
    graphData.setXLabel(tr("Recorded sample index"));
    graphData.setYLabel(this->valueLabels().join("; "));
    const int index = this->monitoringPointsCombo->currentIndex();
    if (index >= 0)
    {
        const auto samples = this->data.value(this->data.keys()[index]);
        bool useSampleOrder = false;
        for (int i=1;i<samples.size();i++)
            if (samples[i].index <= samples[i-1].index) useSampleOrder = true;
        // GraphData has unique x keys. Use explicit sequence order when recorded
        // indices repeat so every sample survives, including restarted histories.
        if (useSampleOrder)
            graphData.setXLabel(tr("Sample order (recorded indices repeat or restart; see table/CSV)"));
        for (int i=0;i<samples.size();i++)
            graphData[useSampleOrder ? double(i+1) : double(samples[i].index)] = samples[i].values;
    }
    return graphData;
}

bool MonitoringPointGraphDialog::exportCsv(const QString &fileName, QString *errorMessage) const
{
    const int index = this->monitoringPointsCombo->currentIndex();
    if (index < 0)
    {
        if (errorMessage) *errorMessage = tr("No monitoring point selected.");
        return false;
    }
    QSaveFile file(fileName);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text))
    {
        if (errorMessage) *errorMessage = file.errorString();
        return false;
    }
    QTextStream stream(&file);
    stream.setLocale(QLocale::c());
    stream.setRealNumberPrecision(17);
    const QStringList labels = this->valueLabels();
    const auto quote = [](QString value) {
        value.replace('"',"\"\"");
        return '"' + value + '"';
    };
    const auto point = this->data.keys()[index];
    const auto &position = point.getPosition();
    const QJsonObject metadata{
        {"schema", "range-monitoring-history-csv-v1"},
        {"sourceFile", this->sourceFileName},
        {"variableId", RVariable::getId(point.getVariableType())},
        {"position", QJsonArray{position[0],position[1],position[2]}},
        {"positionUnits", "m"}
    };
    stream << "# " << QString::fromUtf8(QJsonDocument(metadata).toJson(QJsonDocument::Compact)) << '\n';
    stream << quote(tr("Recorded sample index"));
    for (const QString &label : labels) stream << ',' << quote(label);
    stream << '\n';
    for (const Sample &sample : this->data.value(this->data.keys()[index]))
    {
        stream << sample.index;
        for (int j=0;j<labels.size();j++)
        {
            stream << ',';
            if (uint(j) < sample.values.size()) stream << sample.values[uint(j)];
        }
        stream << '\n';
    }
    stream.flush();
    if (stream.status() != QTextStream::Ok || !file.commit())
    {
        if (errorMessage) *errorMessage = file.errorString();
        return false;
    }
    return true;
}

SeriesPlotWidget::Dataset MonitoringPointGraphDialog::selectedPlotDataset(int component) const
{
    SeriesPlotWidget::Dataset dataset;
    dataset.parsedSnapshot = true;
    dataset.indexAxis = true;
    const int selected = monitoringPointsCombo->currentIndex();
    const auto labels = valueLabels();
    if (selected < 0 || component < 0 || component >= labels.size()) return dataset;
    const auto point = data.keys()[selected];
    const auto samples = data.value(point);
    const auto graph = selectedGraphData();
    const auto keys = graph.keys();
    dataset.title = monitoringPointsCombo->currentText();
    dataset.xLabel = graph.getXLabel();
    dataset.xUnit = "1";
    dataset.yUnit = RVariable::getUnits(point.getVariableType());
    dataset.yLabel = labels[component];
    const QString suffix = " [" + dataset.yUnit + "]";
    if (dataset.yLabel.endsWith(suffix)) dataset.yLabel.chop(suffix.size());
    SeriesPlotWidget::Trace trace;
    trace.id = QString("monitor-component-%1").arg(component);
    trace.label = dataset.yLabel;
    trace.unit = dataset.yUnit;
    trace.sourceId = QString::fromLatin1(QCryptographicHash::hash(sourceFileName.toUtf8(), QCryptographicHash::Sha256).toHex());
    // Identity of the parsed snapshot, not an authenticity claim about the log.
    QCryptographicHash snapshot(QCryptographicHash::Sha256);
    snapshot.addData(sourceFileName.toUtf8());
    QByteArray pointBytes;
    QDataStream pointStream(&pointBytes, QIODevice::WriteOnly);
    pointStream << quint32(point.getVariableType()) << point.getPosition()[0] << point.getPosition()[1] << point.getPosition()[2];
    snapshot.addData(pointBytes);
    for (const auto &sample : samples)
    {
        QByteArray bytes;
        QDataStream stream(&bytes, QIODevice::WriteOnly);
        stream << quint32(sample.index) << quint32(sample.values.size());
        for (uint j = 0; j < sample.values.size(); ++j) stream << sample.values[j];
        snapshot.addData(bytes);
    }
    trace.artifactSha256 = QString::fromLatin1(snapshot.result().toHex());
    const int count = std::min(1000, int(keys.size()));
    for (int i = 0; i < count; ++i)
    {
        const int ordinal = count == 1 ? 0 : int(qint64(i) * (keys.size()-1) / (count-1));
        const auto values = graph.value(keys[ordinal]);
        if (uint(component) >= values.size()) continue;
        trace.points.append(QPointF(keys[ordinal], values[uint(component)]));
        trace.originalOrdinals.append(quint64(ordinal));
    }
    dataset.traces.append(trace);
    return dataset;
}

void MonitoringPointGraphDialog::displayInGraph()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Monitoring history"));
    dialog.resize(800, 520);
    auto *layout = new QVBoxLayout(&dialog);
    auto *component = new QComboBox(&dialog);
    component->setObjectName("monitoringGraphComponent");
    component->setAccessibleName(tr("Displayed component"));
    component->addItems(valueLabels());
    layout->addWidget(component);
    auto *plot = new SeriesPlotWidget(&dialog);
    plot->setObjectName("monitoringHistoryPlot");
    // This is a fixed snapshot; complete CSV export stays in the source table.
    if (auto *hold = plot->findChild<QCheckBox *>("seriesPlotHold")) hold->hide();
    if (auto *exportButton = plot->findChild<QPushButton *>("seriesPlotExport")) exportButton->hide();
    layout->addWidget(plot, 1);
    auto *coverage = new QLabel(&dialog);
    coverage->setWordWrap(true);
    layout->addWidget(coverage);
    const auto update = [this, component, plot, coverage] {
        QString error;
        if (!plot->setDataset(selectedPlotDataset(component->currentIndex()), &error))
            coverage->setText(error);
        else
        {
            const int selected = monitoringPointsCombo->currentIndex();
            const int total = selected < 0 ? 0 : data.value(data.keys()[selected]).size();
            coverage->setText(tr("%1 recorded samples; up to 1000 shown without interpolation. Table and CSV retain every sample. The horizontal axis is a sample index or sample order, not physical time.").arg(total));
        }
    };
    connect(component, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [update](int) { update(); });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    update();
    dialog.exec();
}

void MonitoringPointGraphDialog::onCurrentIndexChanged(int)
{
    this->populateValuesTree();
}

void MonitoringPointGraphDialog::onDisplayInGraphClicked()
{
    this->displayInGraph();
}
