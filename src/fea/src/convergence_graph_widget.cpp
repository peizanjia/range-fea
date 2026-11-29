#include "convergence_graph_widget.h"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QFontDatabase>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#include "series_plot_widget.h"

namespace
{
constexpr qsizetype maxDisplayedSamples = 1000;
constexpr int linearScale = 0;
constexpr int logScale = 1;
}

ConvergenceGraphWidget::ConvergenceGraphWidget(const QString &convergenceFileName, QWidget *parent) :
    QWidget(parent),
    source(convergenceFileName)
{
    const QFileInfo sourceInfo(convergenceFileName);
    const QString fullPath = sourceInfo.absoluteFilePath();
    sourceId = QString::fromLatin1(QCryptographicHash::hash(fullPath.toUtf8(), QCryptographicHash::Sha256).toHex());

    auto *mainLayout = new QVBoxLayout(this);
    auto *sourceLayout = new QHBoxLayout;
    auto *sourceLabel = new QLabel(tr("Source: %1").arg(sourceInfo.fileName()), this);
    sourceLabel->setObjectName(QStringLiteral("convergenceSourceLabel"));
    sourceLabel->setTextFormat(Qt::PlainText);
    sourceLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    sourceLabel->setToolTip(QStringLiteral("<qt>%1</qt>").arg(fullPath.toHtmlEscaped()));
    sourceLayout->addWidget(sourceLabel, 1);
    auto *copyPath = new QPushButton(tr("Copy path"), this);
    sourceLayout->addWidget(copyPath);
    connect(copyPath, &QPushButton::clicked, this, [fullPath] { QApplication::clipboard()->setText(fullPath); });
    samplesButton = new QPushButton(tr("View samples…"), this);
    samplesButton->setEnabled(false);
    sourceLayout->addWidget(samplesButton);
    connect(samplesButton, &QPushButton::clicked, this, &ConvergenceGraphWidget::showSamples);
    mainLayout->addLayout(sourceLayout);

    auto *optionsLayout = new QHBoxLayout;
    dataColumnCombo = new QComboBox(this);
    dataColumnCombo->setObjectName(QStringLiteral("convergenceDataColumn"));
    dataColumnCombo->setAccessibleName(tr("Convergence data column"));
    dataColumnCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    dataColumnCombo->setMinimumContentsLength(16);
    dataColumnCombo->setEnabled(false);
    optionsLayout->addWidget(dataColumnCombo, 1);

    auto *scaleLabel = new QLabel(tr("Scale"), this);
    scaleCombo = new QComboBox(this);
    scaleCombo->setObjectName(QStringLiteral("convergenceScale"));
    scaleCombo->addItems({tr("Linear"), tr("Logarithmic (base 10)")});
    scaleCombo->setToolTip(tr("Logarithmic plots log10 of positive values. Linear shows the recorded values."));
    scaleCombo->setEnabled(false);
    scaleLabel->setBuddy(scaleCombo);
    optionsLayout->addWidget(scaleLabel);
    optionsLayout->addWidget(scaleCombo);
    mainLayout->addLayout(optionsLayout);

    plot = new SeriesPlotWidget(this);
    plot->setObjectName(QStringLiteral("convergencePlot"));
    if (auto *hold = plot->findChild<QCheckBox *>(QStringLiteral("seriesPlotHold")))
        hold->hide();
    if (auto *exportButton = plot->findChild<QPushButton *>(QStringLiteral("seriesPlotExport")))
        exportButton->hide();
    mainLayout->addWidget(plot, 1);
    statusLabel = new QLabel(this);
    statusLabel->setObjectName(QStringLiteral("convergencePlotStatus"));
    statusLabel->setTextFormat(Qt::PlainText);
    statusLabel->setWordWrap(true);
    mainLayout->addWidget(statusLabel);

    connect(dataColumnCombo, &QComboBox::currentIndexChanged, this, [this](int) {
        selectDefaultScale();
        updatePlot();
    });
    connect(scaleCombo, &QComboBox::currentIndexChanged, this, &ConvergenceGraphWidget::updatePlot);
    refreshSource();

    auto *timer = new QTimer(this);
    connect(timer, &QTimer::timeout, this, &ConvergenceGraphWidget::refreshSource);
    timer->start(1000);
}

void ConvergenceGraphWidget::refreshSource()
{
    if (!source.refresh() && plot->hasDataset())
        return;

    // Keep the selection if the file is temporarily unavailable.
    if (!source.columns().isEmpty() && source.columns() != columnNames)
    {
        const QString selected = dataColumnCombo->currentText();
        const QSignalBlocker blocker(dataColumnCombo);
        dataColumnCombo->clear();
        columnNames = source.columns();
        for (qsizetype index = 0; index < columnNames.size(); ++index)
        {
            const QString &name = columnNames.at(index);
            dataColumnCombo->addItem(name.isEmpty() ? tr("Column %1").arg(index + 2) : name);
        }
        const int previousIndex = dataColumnCombo->findText(selected);
        dataColumnCombo->setCurrentIndex(previousIndex < 0 ? 0 : previousIndex);
        if (previousIndex < 0)
            selectDefaultScale();
    }

    const bool hasColumns = !source.columns().isEmpty();
    dataColumnCombo->setEnabled(hasColumns);
    scaleCombo->setEnabled(hasColumns);
    samplesButton->setEnabled(!source.contents().isEmpty());
    updatePlot();
}

void ConvergenceGraphWidget::selectDefaultScale()
{
    const QSignalBlocker blocker(scaleCombo);
    scaleCombo->setCurrentIndex(dataColumnCombo->currentText().compare(QStringLiteral("Solver residual"), Qt::CaseInsensitive) == 0
                               ? logScale : linearScale);
}

void ConvergenceGraphWidget::updatePlot()
{
    SeriesPlotWidget::Dataset dataset;
    dataset.parsedSnapshot = true;
    dataset.indexAxis = true;
    // This mode permits repeated and decreasing x values while drawing in file order.
    dataset.viewKind = SeriesPlotWidget::ViewKind::Phase;
    dataset.xLabel = source.iterationLabel().isEmpty() ? tr("Iteration number") : source.iterationLabel();
    QStringList status;
    const int column = dataColumnCombo->currentIndex();
    if (!source.error().isEmpty())
    {
        status.append(tr("Could not read the convergence log. %1").arg(source.error()));
    }
    else if (column < 0 || column >= source.columns().size())
    {
        status.append(source.contents().isEmpty() ? tr("Waiting for convergence data.")
                                                   : tr("The convergence log header contains no data columns."));
    }
    else
    {
        const bool logarithmic = scaleCombo->currentIndex() == logScale;
        const QString label = dataColumnCombo->currentText();
        dataset.yLabel = logarithmic ? tr("log10(%1)").arg(label) : label;
        qsizetype malformed = 0;
        auto samples = source.readSamples(column, malformed);
        const bool restarted = std::adjacent_find(samples.cbegin(), samples.cend(), [](const auto &a, const auto &b) {
            return b.iteration < a.iteration;
        }) != samples.cend();
        const qsizetype excluded = logarithmic ? samples.removeIf([](const auto &sample) { return sample.value <= 0.0; }) : 0;

        SeriesPlotWidget::Trace trace;
        trace.id = QStringLiteral("convergence-%1-%2").arg(column).arg(scaleCombo->currentIndex());
        trace.label = dataset.yLabel;
        trace.sourceId = sourceId;
        trace.artifactSha256 = QString::fromLatin1(QCryptographicHash::hash(source.contents(), QCryptographicHash::Sha256).toHex());
        const qsizetype count = qMin(maxDisplayedSamples, samples.size());
        for (qsizetype i = 0; i < count; ++i)
        {
            const qsizetype index = count == 1 ? 0 : qsizetype(qint64(i) * (samples.size() - 1) / (count - 1));
            const auto &sample = samples.at(index);
            trace.points.append(QPointF(sample.iteration, logarithmic ? std::log10(sample.value) : sample.value));
            trace.originalOrdinals.append(sample.ordinal);
        }
        dataset.traces.append(trace);

        if (count < samples.size())
            status.append(tr("Showing %1 of %2 plottable samples in file order.").arg(count).arg(samples.size()));
        if (excluded > 0)
            status.append(tr("Logarithmic view omits %1 zero or negative samples. Linear shows their signed values.").arg(excluded));
        if (malformed > 0)
            status.append(tr("Skipped %1 malformed or non-finite records for this column.").arg(malformed));
        if (restarted)
            status.append(tr("Iteration numbers restart. The line follows file order."));
        if (count > 1 && (malformed > 0 || excluded > 0))
            status.append(tr("The line connects the displayed samples across omitted records."));
    }

    QString error;
    if (!plot->setDataset(dataset, &error))
        status.append(error);
    statusLabel->setText(status.join(QLatin1Char(' ')));
    statusLabel->setVisible(!status.isEmpty());
}

void ConvergenceGraphWidget::showSamples()
{
    QDialog dialog(this);
    dialog.setWindowTitle(tr("Convergence log samples"));
    dialog.resize(600, 400);
    auto *layout = new QVBoxLayout(&dialog);
    auto *samples = new QPlainTextEdit(&dialog);
    samples->setAccessibleName(tr("Recorded convergence log samples"));
    samples->setReadOnly(true);
    samples->setLineWrapMode(QPlainTextEdit::NoWrap);
    samples->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    samples->setPlainText(QString::fromUtf8(source.contents()));
    layout->addWidget(samples);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
}
