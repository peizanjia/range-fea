#include "piezo_comparison_widget.h"
#include "series_plot_widget.h"

#include <QAbstractTableModel>
#include <QComboBox>
#include <QCryptographicHash>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGroupBox>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLabel>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QSlider>
#include <QSplitter>
#include <QTableView>
#include <QTableWidget>
#include <QTabWidget>
#include <QVBoxLayout>
#include <QUrl>

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
constexpr qint64 MaximumBytes = 64 * 1024 * 1024;
constexpr qsizetype MaximumRows = 200000;
constexpr qsizetype MaximumCells = 4000000;
constexpr int MaximumColumns = 512;
constexpr int MaximumDisplaySamples = 1000;
const QStringList SlotNames{QStringLiteral("Baseline"), QStringLiteral("LQR"), QStringLiteral("MPC")};

bool fail(QString *error, const QString &message)
{
    if (error) *error = message;
    return false;
}

bool isHash(const QString &value)
{
    return value.size() == 64 && std::all_of(value.cbegin(), value.cend(), [](QChar c) {
        return (c >= QLatin1Char('0') && c <= QLatin1Char('9'))
            || (c >= QLatin1Char('a') && c <= QLatin1Char('f'));
    });
}

// The native writer uses one record per line, quoted text and unquoted binary64 numbers.
// Reject malformed quotes and multiline cells rather than guessing at a damaged export.
bool csvRow(QByteArray line, QStringList &cells)
{
    cells.clear();
    if (line.endsWith('\r')) line.chop(1);
    qsizetype position = 0;
    do {
        QByteArray value;
        if (position < line.size() && line[position] == '"') {
            ++position;
            bool closed = false;
            while (position < line.size()) {
                const char c = line[position++];
                if (c != '"') value += c;
                else if (position < line.size() && line[position] == '"') { value += '"'; ++position; }
                else { closed = true; break; }
                if (value.size() > 1024) return false;
            }
            if (!closed || (position < line.size() && line[position] != ',')) return false;
        } else {
            while (position < line.size() && line[position] != ',') {
                const char c = line[position++];
                if (c == '"' || c == '\r' || c == '\n') return false;
                value += c;
                if (value.size() > 1024) return false;
            }
        }
        if (value.contains('\r') || value.contains('\n') || value.contains('\0')) return false;
        cells.append(QString::fromUtf8(value));
        if (cells.size() > MaximumColumns) return false;
        if (position == line.size()) return true;
        ++position;
    } while (position <= line.size());
    return false;
}

QByteArray quoted(const QString &value)
{
    QByteArray result = value.toUtf8();
    result.replace("\"", "\"\"");
    return '"' + result + '"';
}

QByteArray real(double value)
{
    return value == 0.0 && std::signbit(value) ? QByteArray("-0") : QByteArray::number(value, 'g', 17);
}

double rms(const QVector<double> &values)
{
    // Scaled sum of squares avoids overflow and underflow for finite imported values.
    double scale = 0.0, sum = 0.0;
    for (double value : values) {
        const double magnitude = std::abs(value);
        if (magnitude == 0.0) continue;
        if (scale < magnitude) { sum = 1.0 + sum * std::pow(scale / magnitude, 2); scale = magnitude; }
        else sum += std::pow(magnitude / scale, 2);
    }
    return scale == 0.0 ? 0.0 : scale * std::sqrt(sum / double(values.size()));
}

QLabel *plainLabel(const QString &text, QWidget *parent = nullptr)
{
    auto *label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}
}

class PiezoComparisonTableModel : public QAbstractTableModel
{
public:
    explicit PiezoComparisonTableModel(PiezoComparisonWidget *owner) : QAbstractTableModel(owner), owner(owner) {}
    int rowCount(const QModelIndex &parent = {}) const override
    {
        return !parent.isValid() && owner->canExport() ? int(owner->sources[0]->count()) : 0;
    }
    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : 7; }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override
    {
        if (role != Qt::DisplayRole) return {};
        if (orientation == Qt::Vertical) return section + 1;
        const QStringList labels{QStringLiteral("FE step"), QStringLiteral("Time [s]"),
            QStringLiteral("Baseline [m]"), QStringLiteral("LQR [m]"), QStringLiteral("MPC [m]"),
            QStringLiteral("MPC requested [V]"), QStringLiteral("MPC applied [V]")};
        return labels.value(section);
    }
    QVariant data(const QModelIndex &index, int role) const override
    {
        if (!index.isValid() || index.row() >= rowCount() || index.column() >= 7) return {};
        if (role == Qt::TextAlignmentRole) return int(Qt::AlignRight | Qt::AlignVCenter);
        if (role != Qt::DisplayRole) return {};
        const int row = index.row(), col = index.column();
        double value;
        if (col < 2) value = owner->sources[0]->columns[col][row];
        else if (col < 5) {
            const int slot = col - 2;
            const int column = owner->channelColumn(slot, owner->channelChoice->currentText());
            if (column < 0) return {};
            value = owner->sources[slot]->columns[column][row];
        } else {
            const auto [requested, applied] = owner->voltageColumns(*owner->sources[2], owner->actuatorChoice->currentText());
            const int column = col == 5 ? requested : applied;
            if (column < 0) return {};
            value = owner->sources[2]->columns[column][row];
        }
        return QString::fromLatin1(real(value));
    }
    void refresh() { beginResetModel(); endResetModel(); }
private:
    PiezoComparisonWidget *owner;
};

PiezoComparisonWidget::PiezoComparisonWidget(QWidget *parent) : QWidget(parent)
{
    setObjectName(QStringLiteral("piezoComparisonWidget"));
    auto *layout = new QVBoxLayout(this);
    auto *heading = plainLabel(tr("Piezo control comparison"));
    auto font = heading->font(); font.setPointSize(font.pointSize() + 3); font.setBold(true); heading->setFont(font);
    layout->addWidget(heading);
    layout->addWidget(plainLabel(tr("Shared physical time · displacement in mm · voltage in V")));
    auto *splitter = new QSplitter(Qt::Horizontal, this);
    auto *tabs = new QTabWidget(splitter);
    auto *charts = new QWidget(tabs);
    auto *chartLayout = new QVBoxLayout(charts);
    chartLayout->setContentsMargins(0, 0, 0, 0);
    displacementPlot = new SeriesPlotWidget(charts);
    displacementPlot->setObjectName(QStringLiteral("comparisonDisplacementPlot"));
    voltagePlot = new SeriesPlotWidget(charts);
    voltagePlot->setObjectName(QStringLiteral("comparisonVoltagePlot"));
    for (auto *plot : {displacementPlot,voltagePlot})
    {
        plot->setMinimumPlotGutter(112);
        plot->setExportButtonVisible(false);
    }
    chartLayout->addWidget(displacementPlot, 1);
    chartLayout->addWidget(voltagePlot, 1);
    cursorSlider = new QSlider(Qt::Horizontal, charts);
    cursorSlider->setObjectName(QStringLiteral("comparisonCursor"));
    cursorSlider->setAccessibleName(tr("Shared physical time cursor"));
    cursorSlider->setEnabled(false);
    chartLayout->addWidget(cursorSlider);
    cursorLabel = plainLabel(tr("Import all three sources to compare."));
    cursorLabel->setObjectName(QStringLiteral("comparisonCursorLabel"));
    chartLayout->addWidget(cursorLabel);
    tabs->addTab(charts, tr("Linked plots"));
    sampleTable = new QTableView(tabs);
    sampleTable->setObjectName(QStringLiteral("comparisonRawSamples"));
    tableModel = new PiezoComparisonTableModel(this);
    sampleTable->setModel(tableModel);
    sampleTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    sampleTable->horizontalHeader()->setResizeContentsPrecision(100);
    sampleTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    tabs->addTab(sampleTable, tr("All paired samples"));

    auto *settingsScroll = new QScrollArea(splitter);
    settingsScroll->setWidgetResizable(true);
    settingsScroll->setFrameShape(QFrame::NoFrame);
    settingsScroll->setMinimumWidth(270);
    settingsScroll->setMaximumWidth(370);
    auto *settings = new QWidget;
    settingsScroll->setWidget(settings);
    auto *settingsLayout = new QVBoxLayout(settings);
    settingsLayout->setContentsMargins(8,4,4,4);
    auto *sourceGroup = new QGroupBox(tr("Imported sources"), settings);
    auto *sourceLayout = new QVBoxLayout(sourceGroup);
    sourceLayout->setSpacing(4);
    for (int i = 0; i < 3; ++i) {
        auto *button = new QPushButton(tr("Import %1 CSV…").arg(SlotNames[i]), sourceGroup);
        button->setObjectName(QStringLiteral("comparisonImport%1").arg(SlotNames[i]));
        sourceLayout->addWidget(button);
        sourceLabels[i] = plainLabel(tr("No source selected"));
        sourceLabels[i]->setObjectName(QStringLiteral("comparisonSource%1").arg(SlotNames[i]));
        sourceLayout->addWidget(sourceLabels[i]);
        connect(button, &QPushButton::clicked, this, [this, i] { chooseSource(Slot(i)); });
    }
    auto *clearButton = new QPushButton(tr("Clear sources"), sourceGroup);
    clearButton->setObjectName(QStringLiteral("comparisonClearSources"));
    sourceLayout->addWidget(clearButton);
    connect(clearButton, &QPushButton::clicked, this, &PiezoComparisonWidget::clearSources);
    settingsLayout->addWidget(sourceGroup);
    settingsLayout->addWidget(plainLabel(tr("Common displacement channel")));
    channelChoice = new QComboBox(settings);
    channelChoice->setObjectName(QStringLiteral("comparisonDisplacementChannel"));
    channelChoice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    settingsLayout->addWidget(channelChoice);
    settingsLayout->addWidget(plainLabel(tr("MPC actuator")));
    actuatorChoice = new QComboBox(settings);
    actuatorChoice->setObjectName(QStringLiteral("comparisonActuator"));
    settingsLayout->addWidget(actuatorChoice);
    coverage = plainLabel(tr("Coverage is available after all three files are loaded."));
    coverage->setObjectName(QStringLiteral("comparisonCoverage"));
    settingsLayout->addWidget(coverage);
    metrics = new QTableWidget(3, 3, settings);
    metrics->setObjectName(QStringLiteral("comparisonMetrics"));
    metrics->setHorizontalHeaderLabels({tr("Source"), tr("RMS [mm]"), tr("vs baseline")});
    metrics->verticalHeader()->hide();
    metrics->setEditTriggers(QAbstractItemView::NoEditTriggers);
    metrics->setSelectionMode(QAbstractItemView::NoSelection);
    metrics->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    metrics->verticalHeader()->setDefaultSectionSize(24);
    metrics->setFixedHeight(metrics->horizontalHeader()->sizeHint().height() + 3 * 24 + 4);
    settingsLayout->addWidget(metrics);
    metrics->setToolTip(tr("RMS uses every paired sample. Relative change compares each RMS with the baseline RMS."));
    settingsLayout->addWidget(plainLabel(tr("CSV payloads checked. Source hashes are reported by the files.")));
    exportButton = new QPushButton(tr("Export all paired raw samples…"), settings);
    exportButton->setObjectName(QStringLiteral("comparisonExport"));
    exportButton->setEnabled(false);
    settingsLayout->addWidget(exportButton);
    diagnostic = plainLabel(QString());
    diagnostic->setObjectName(QStringLiteral("comparisonDiagnostic"));
    settingsLayout->addWidget(diagnostic);
    settingsLayout->addStretch();
    splitter->setStretchFactor(0, 1);
    layout->addWidget(splitter, 1);

    connect(channelChoice, &QComboBox::currentIndexChanged, this, &PiezoComparisonWidget::refreshView);
    connect(actuatorChoice, &QComboBox::currentIndexChanged, this, &PiezoComparisonWidget::refreshView);
    connect(exportButton, &QPushButton::clicked, this, &PiezoComparisonWidget::requestExport);
    for (auto *plot : {displacementPlot, voltagePlot}) {
        connect(plot, &SeriesPlotWidget::exportFullSeriesRequested, this, &PiezoComparisonWidget::requestExport);
        connect(plot, &SeriesPlotWidget::cursorChanged, this, [this](const QString &, quint64 ordinal) { showCursor(ordinal); });
    }
    connect(displacementPlot, &SeriesPlotWidget::displayHoldChanged, voltagePlot, &SeriesPlotWidget::setDisplayHeld);
    connect(voltagePlot, &SeriesPlotWidget::displayHoldChanged, displacementPlot, &SeriesPlotWidget::setDisplayHeld);
    connect(cursorSlider, &QSlider::valueChanged, this, [this](int index) {
        if (index >= 0 && index < displayOrdinals.size()) showCursor(displayOrdinals[index]);
    });
}

PiezoComparisonWidget::~PiezoComparisonWidget() = default;

std::shared_ptr<PiezoComparisonWidget::Source> PiezoComparisonWidget::readCsv(const QString &path, QString *error)
{
    auto reject = [error](const QString &message) -> std::shared_ptr<Source> { fail(error, message); return {}; };
    QFile input(path);
    if (!input.open(QIODevice::ReadOnly)) return reject(tr("Cannot open CSV: %1").arg(input.errorString()));
    if (input.size() <= 0 || input.size() > MaximumBytes) return reject(tr("CSV must be nonempty and at most 64 MiB."));
    const QByteArray bytes = input.read(MaximumBytes + 1);
    if (input.error() != QFile::NoError || !input.atEnd() || bytes.size() > MaximumBytes)
        return reject(tr("CSV could not be read within the 64 MiB limit."));
    const qsizetype metadataEnd = bytes.indexOf('\n');
    if (!bytes.startsWith("# ") || metadataEnd < 0 || metadataEnd > 4 * 1024 * 1024)
        return reject(tr("Expected a bounded '# {…}' metadata line from an accepted-result CSV."));
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(bytes.mid(2, metadataEnd - 2), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) return reject(tr("CSV metadata is not a JSON object."));
    auto source = std::make_shared<Source>();
    source->path = QFileInfo(path).canonicalFilePath();
    source->metadata = document.object();
    const auto &metadata = source->metadata;
    const QString schema = metadata.value("schema").toString();
    source->hasStateHashes = schema == "range.piezo-accepted-trace-timeseries/v1";
    if (!source->hasStateHashes && schema != "range.piezo-accepted-timeseries/v1")
        return reject(tr("Use a native accepted-trace or accepted-record CSV export."));
    const QStringList requiredHashes = source->hasStateHashes
        ? QStringList{"csvPayloadSha256", "baseModelSha256", "artifactSha256"}
        : QStringList{"csvPayloadSha256", "sourceFingerprint"};
    for (const auto &key : requiredHashes)
        if (!isHash(metadata.value(key).toString())) return reject(tr("Missing or invalid %1 metadata.").arg(key));
    source->payloadHash = QString::fromLatin1(QCryptographicHash::hash(bytes.mid(metadataEnd + 1), QCryptographicHash::Sha256).toHex());
    if (source->payloadHash != metadata.value("csvPayloadSha256").toString()) return reject(tr("CSV payload SHA-256 mismatch; source was not replaced."));
    const double dt = metadata.value("dt").toDouble(std::numeric_limits<double>::quiet_NaN());
    if ((source->hasStateHashes && (!std::isfinite(dt) || dt <= 0.0))
        || metadata.value("family").toString().isEmpty() || metadata.value("modelFamily").toString().isEmpty())
        return reject(tr("Missing model family or positive finite trace time step."));
    const qsizetype headerEnd = bytes.indexOf('\n', metadataEnd + 1);
    if (headerEnd < 0 || !csvRow(bytes.mid(metadataEnd + 1, headerEnd - metadataEnd - 1), source->headers))
        return reject(tr("CSV header is missing or malformed."));
    const QStringList fixed{"completedFE [1]", "time [s]", "controlTick [1]", "controlPhase [1]"};
    if (source->headers.mid(0, 4) != fixed || source->headers.size() <= 4
        || (source->hasStateHashes && source->headers[4] != "stateSha256"))
        return reject(tr("Missing FE step, physical time [s], control clock or trace state hash column."));
    QSet<QString> headers(source->headers.cbegin(), source->headers.cend());
    if (headers.size() != source->headers.size() || headers.contains(QString()))
        return reject(tr("CSV column names must be nonempty and unique."));
    const auto records = metadata.value("records").toArray();
    QSet<int> displacementColumns;
    if (source->hasStateHashes) {
        const auto channels = metadata.value("channels").toArray();
        if (channels.isEmpty() || channels.size() + 5 != source->headers.size()) return reject(tr("CSV channel catalog does not match the header."));
        QSet<QString> channelIds;
        for (int i = 0; i < channels.size(); ++i) {
            const auto channel = channels[i].toObject();
            const QString id = channel.value("channelId").toString(), unit = channel.value("unit").toString();
            if (id.isEmpty() || id.size() > 400 || unit.isEmpty() || unit.size() > 32 || channelIds.contains(id)
                || source->headers[i + 5] != id + " [" + unit + ']') return reject(tr("CSV channel identities or units are missing, duplicated or inconsistent."));
            channelIds.insert(id);
            const QString quantity = channel.value("quantity").toString();
            const bool displacement = quantity == "displacement" && unit == "m";
            const QString port = channel.value("portId").toString(), action = channel.value("axis").toString();
            const QString actionId = QStringLiteral("piezo:action:%1:%2").arg(QString::fromLatin1(QUrl::toPercentEncoding(port)), action);
            if (displacement) displacementColumns.insert(i + 5);
            if (displacement || (!port.isEmpty() && quantity == "voltageAction" && unit == "V" && id == actionId))
                source->channels.append({id, i + 5, displacement, port, action});
        }
    } else {
        const QRegularExpression displacementPattern(R"(^node:(0|[1-9][0-9]*):([XYZ]):q\.absolute \[m\]$)");
        const QRegularExpression actionPattern(R"(^action:(.+):(heldRequested|applied) \[V\]$)");
        QSet<QString> nodeIds;
        for (const auto &item : metadata.value("physicalNodeIds").toArray()) {
            const double id = item.toDouble(-1);
            if (id < 0 || id > std::numeric_limits<uint>::max() || id != std::floor(id))
                return reject(tr("Accepted records have an invalid physical node identifier."));
            nodeIds.insert(QString::number(uint(id)));
        }
        for (int column = 4; column < source->headers.size(); ++column) {
            const auto displacement = displacementPattern.match(source->headers[column]);
            if (displacement.hasMatch()) {
                const QString node = displacement.captured(1);
                if (!nodeIds.contains(node)) return reject(tr("Displacement column does not name a declared physical node."));
                const QString id = QStringLiteral("node:%1:displacement:%2").arg(node, displacement.captured(2));
                source->channels.append({id, column, true, {}, {}});
                displacementColumns.insert(column);
            }
            const auto action = actionPattern.match(source->headers[column]);
            if (action.hasMatch())
                source->channels.append({source->headers[column], column, false, action.captured(1), action.captured(2)});
        }
    }
    source->columns.resize(source->headers.size());
    qsizetype position = headerEnd + 1;
    while (position < bytes.size()) {
        qsizetype end = bytes.indexOf('\n', position);
        if (end < 0) end = bytes.size();
        QStringList cells;
        if (!csvRow(bytes.mid(position, end - position), cells) || cells.size() != source->headers.size())
            return reject(tr("Malformed or missing CSV values at sample %1.").arg(source->count() + 1));
        const qsizetype row = source->count();
        if (row >= MaximumRows || (row + 1) * cells.size() > MaximumCells)
            return reject(tr("CSV exceeds 200,000 samples or 4,000,000 cells."));
        if (source->hasStateHashes && !isHash(cells[4])) return reject(tr("Invalid state hash at sample %1.").arg(row + 1));
        for (int col = 0; col < cells.size(); ++col) {
            if (source->hasStateHashes && col == 4) continue;
            bool ok = false;
            const double value = cells[col].toDouble(&ok);
            if (!ok || !std::isfinite(value)) return reject(tr("Missing or nonfinite numeric value at sample %1, column %2.").arg(row + 1).arg(col + 1));
            if ((col == 0 || col == 2 || col == 3) && (value < 0.0 || value > 9007199254740991.0 || value != std::floor(value)))
                return reject(tr("Step, tick and phase must be exactly representable nonnegative integers."));
            if ((col == 0 || col == 2 || col == 3) && !std::all_of(cells[col].cbegin(), cells[col].cend(), [](QChar c) {
                    return c >= QLatin1Char('0') && c <= QLatin1Char('9');
                })) return reject(tr("Step, tick and phase must use integer CSV fields."));
            if (displacementColumns.contains(col) && !std::isfinite(value * 1000.0))
                return reject(tr("Displacement cannot be represented in mm."));
            source->columns[col].append(value);
        }
        if (row > 0 && (source->columns[0][row] <= source->columns[0][row - 1]
            || source->columns[1][row] <= source->columns[1][row - 1]))
            return reject(tr("FE steps and physical times must increase strictly; no interpolation is performed."));
        if (source->hasStateHashes) source->stateHashes.append(cells[4]);
        else {
            if (row >= records.size()) return reject(tr("Accepted record metadata is missing for sample %1.").arg(row + 1));
            const auto record = records.at(row).toObject();
            if (record.value("completedFE").toDouble(-1) != source->columns[0][row]
                || !isHash(record.value("sha256").toString()))
                return reject(tr("Accepted record identity differs from sample %1.").arg(row + 1));
        }
        position = end + 1;
    }
    if (source->count() < 2 || metadata.value("recordCount").toDouble(-1) != double(source->count())
        || (!source->hasStateHashes && records.size() != source->count())
        || metadata.value("firstTime").toDouble(std::numeric_limits<double>::quiet_NaN()) != source->columns[1].first()
        || metadata.value("lastTime").toDouble(std::numeric_limits<double>::quiet_NaN()) != source->columns[1].last())
        return reject(tr("CSV needs at least two samples and matching recordCount/firstTime/lastTime metadata."));
    if (error) error->clear();
    return source;
}

QStringList PiezoComparisonWidget::commonDisplacements(const std::array<std::shared_ptr<const Source>, 3> &candidate) const
{
    QStringList common;
    bool first = true;
    for (const auto &source : candidate) {
        if (!source) continue;
        QStringList available;
        for (const auto &channel : source->channels)
            if (channel.displacement) available.append(channel.id);
        if (first) { common = available; first = false; }
        else common.removeIf([&available](const QString &id) { return !available.contains(id); });
    }
    return common;
}

bool PiezoComparisonWidget::compatible(const std::array<std::shared_ptr<const Source>, 3> &candidate, QString *error) const
{
    const Source *reference = nullptr;
    const Source *traceReference = nullptr;
    for (const auto &source : candidate) {
        if (!source) continue;
        if (source->hasStateHashes) {
            if (traceReference && (source->metadata.value("family") != traceReference->metadata.value("family")
                                  || source->metadata.value("dt") != traceReference->metadata.value("dt")))
                return fail(error, tr("Imported trace family or time step differs from the current sources."));
            traceReference = source.get();
        }
        if (!reference) { reference = source.get(); continue; }
        if (source->metadata.value("modelFamily") != reference->metadata.value("modelFamily"))
            return fail(error, tr("Imported modelFamily differs from the current sources. Previous comparison retained."));
        if (source->columns[0] != reference->columns[0] || source->columns[1] != reference->columns[1])
            return fail(error, tr("FE steps or physical times differ. Import files with identical sample grids; no interpolation is performed."));
    }
    if (commonDisplacements(candidate).isEmpty()) return fail(error, tr("Sources have no common displacement channel in m."));
    if (candidate[2] && supportedActuators(*candidate[2]).isEmpty())
        return fail(error, tr("MPC source needs a paired requested/applied voltageAction channel in V."));
    return true;
}

bool PiezoComparisonWidget::importCsv(Slot slot, const QString &path, QString *error)
{
    const int index = int(slot);
    QString message;
    if (index < 0 || index >= 3) return fail(error, tr("Unknown comparison source slot."));
    auto source = readCsv(path, &message);
    if (source) {
        auto candidate = sources;
        candidate[index] = source;
        if (compatible(candidate, &message)) {
            sources = std::move(candidate);
            const QString fileName = QFileInfo(source->path).fileName();
            sourceLabels[index]->setText(tr("%1 · %2 samples").arg(fileName.left(70)).arg(source->count()));
            QString provenance = tr("Imported path: %1\nPayload SHA-256: %2").arg(source->path, source->payloadHash);
            if (source->hasStateHashes)
                provenance += tr("\nReported artifact SHA-256: %1\nReported model SHA-256: %2")
                    .arg(source->metadata.value("artifactSha256").toString(), source->metadata.value("baseModelSha256").toString());
            else
                provenance += tr("\nReported experiment fingerprint: %1").arg(source->metadata.value("sourceFingerprint").toString());
            sourceLabels[index]->setToolTip(provenance);
            refreshChoices();
            diagnostic->setText(tr("%1 imported; CSV payload integrity checked.").arg(SlotNames[index]));
            if (error) error->clear();
            return true;
        }
    }
    diagnostic->setText(message);
    return fail(error, message);
}

void PiezoComparisonWidget::chooseSource(Slot slot)
{
    const QString path = QFileDialog::getOpenFileName(this, tr("Import %1 accepted-result CSV").arg(SlotNames[int(slot)]), QString(), tr("CSV files (*.csv)"));
    if (!path.isEmpty()) importCsv(slot, path);
}

int PiezoComparisonWidget::channelColumn(int slot, const QString &channelId) const
{
    if (slot < 0 || slot >= 3 || !sources[slot]) return -1;
    for (const auto &channel : sources[slot]->channels)
        if (channel.displacement && channel.id == channelId) return channel.column;
    return -1;
}

QPair<int,int> PiezoComparisonWidget::voltageColumns(const Source &source, const QString &port)
{
    int requested = -1, held = -1, applied = -1;
    for (const auto &channel : source.channels)
    {
        if (channel.displacement || channel.port != port) continue;
        if (channel.action == "requested") requested = channel.column;
        else if (channel.action == "heldRequested") held = channel.column;
        else if (channel.action == "applied") applied = channel.column;
    }
    return {held >= 0 ? held : requested, applied};
}

QStringList PiezoComparisonWidget::supportedActuators(const Source &source)
{
    QStringList ports;
    for (const auto &channel : source.channels)
    {
        const QString &port = channel.port;
        if (port.isEmpty() || ports.contains(port)) continue;
        const auto [request, applied] = voltageColumns(source,port);
        if (request >= 0 && applied >= 0) ports.append(port);
    }
    return ports;
}

QStringList PiezoComparisonWidget::actuatorPorts() const
{
    return sources[2] ? supportedActuators(*sources[2]) : QStringList();
}

void PiezoComparisonWidget::refreshChoices()
{
    const QSignalBlocker channelBlock(channelChoice), actuatorBlock(actuatorChoice);
    const QString previousChannel = channelChoice->currentText(), previousPort = actuatorChoice->currentText();
    channelChoice->clear();
    channelChoice->addItems(commonDisplacements(sources));
    int index = channelChoice->findText(previousChannel);
    // Native channel order ends at the outermost node: prefer its Z displacement.
    if (index < 0) for (int i = 0; i < channelChoice->count(); ++i)
        if (channelChoice->itemText(i).endsWith(":displacement:Z")) index = i;
    channelChoice->setCurrentIndex(index < 0 ? 0 : index);
    actuatorChoice->clear(); actuatorChoice->addItems(actuatorPorts());
    index = actuatorChoice->findText(previousPort);
    actuatorChoice->setCurrentIndex(index < 0 ? 0 : index);
    refreshView();
}

bool PiezoComparisonWidget::canExport() const
{
    return sources[0] && sources[1] && sources[2] && !channelChoice->currentText().isEmpty() && !actuatorChoice->currentText().isEmpty();
}

void PiezoComparisonWidget::clearSources()
{
    sources = {};
    for (auto *label : sourceLabels) { label->setText(tr("No source selected")); label->setToolTip(QString()); }
    displayOrdinals.clear();
    displacementPlot->setDisplayHeld(false);
    voltagePlot->setDisplayHeld(false);
    displacementPlot->setDataset({});
    voltagePlot->setDataset({});
    cursorSlider->setEnabled(false);
    cursorLabel->setText(tr("Import all three sources to compare."));
    coverage->setText(tr("Coverage is available after all three files are loaded."));
    coverage->setToolTip(QString());
    metrics->clearContents();
    diagnostic->clear();
    refreshChoices();
}

void PiezoComparisonWidget::refreshView()
{
    const bool available = canExport();
    exportButton->setEnabled(available);
    displacementPlot->setFullExportAvailable(available);
    voltagePlot->setFullExportAvailable(available);
    tableModel->refresh();
    if (available != exportAvailable) { exportAvailable = available; emit exportAvailabilityChanged(available); }
    if (!available) return;
    displacementPlot->setDisplayHeld(false);
    voltagePlot->setDisplayHeld(false);
    const qsizetype count = sources[0]->count();
    displayOrdinals.clear();
    const qsizetype displayed = std::min(count, qsizetype(MaximumDisplaySamples));
    for (qsizetype i = 0; i < displayed; ++i) displayOrdinals.append(quint64(i * (count - 1) / (displayed - 1)));
    const QString channel = channelChoice->currentText(), port = actuatorChoice->currentText();
    SeriesPlotWidget::Dataset displacement;
    displacement.title = tr("Displacement · imported baseline / LQR / MPC");
    displacement.xLabel = tr("Physical time"); displacement.xUnit = "s";
    displacement.yLabel = tr("Displacement"); displacement.yUnit = "mm"; displacement.parsedSnapshot = true;
    double baselineRms = 0.0;
    for (int slot = 0; slot < 3; ++slot) {
        const auto &source = sources[slot];
        const int column = channelColumn(slot, channel);
        SeriesPlotWidget::Trace trace;
        trace.id = SlotNames[slot]; trace.label = SlotNames[slot]; trace.unit = "mm";
        trace.sourceId = QStringLiteral("imported CSV %1").arg(source->payloadHash);
        trace.artifactSha256 = source->payloadHash; // Identity of imported payload, not proof of native artifact identity.
        trace.originalOrdinals = displayOrdinals;
        for (quint64 ordinal : displayOrdinals) trace.points.append({source->columns[1][ordinal], source->columns[column][ordinal] * 1000.0});
        displacement.traces.append(trace);
        const double value = rms(source->columns[column]);
        if (slot == 0) baselineRms = value;
        QString relative = tr("—");
        if (baselineRms != 0.0) {
            const double change = 100.0 * (value / baselineRms - 1.0);
            relative = std::isfinite(change) ? QString::number(change, 'f', 2) + '%' : tr("Out of range");
        }
        metrics->setItem(slot, 0, new QTableWidgetItem(SlotNames[slot]));
        metrics->setItem(slot, 1, new QTableWidgetItem(QString::number(value * 1000.0, 'g', 6)));
        metrics->setItem(slot, 2, new QTableWidgetItem(relative));
    }
    SeriesPlotWidget::Dataset voltage;
    voltage.title = tr("MPC voltage · %1 · requested / applied").arg(port);
    voltage.xLabel = tr("Physical time"); voltage.xUnit = "s";
    voltage.yLabel = tr("Voltage"); voltage.yUnit = "V"; voltage.parsedSnapshot = true;
    const auto [requestedColumn, appliedColumn] = voltageColumns(*sources[2],port);
    for (const auto &action : {QStringLiteral("requested"), QStringLiteral("applied")}) {
        SeriesPlotWidget::Trace trace;
        trace.id = action; trace.label = tr("MPC %1").arg(action); trace.unit = "V";
        trace.sourceId = QStringLiteral("imported CSV %1").arg(sources[2]->payloadHash);
        trace.artifactSha256 = sources[2]->payloadHash;
        trace.originalOrdinals = displayOrdinals;
        const int column = action == "requested" ? requestedColumn : appliedColumn;
        for (quint64 ordinal : displayOrdinals) trace.points.append({sources[2]->columns[1][ordinal], sources[2]->columns[column][ordinal]});
        voltage.traces.append(trace);
    }
    QString error;
    if (!displacementPlot->setDataset(displacement, &error) || !voltagePlot->setDataset(voltage, &error)) {
        diagnostic->setText(tr("Cannot display comparison: %1").arg(error));
        return;
    }
    const double first = sources[0]->columns[1].first(), last = sources[0]->columns[1].last();
    coverage->setText(tr("%1–%2 s · %3 paired samples\n%4 shown. RMS and export use all samples.")
        .arg(first, 0, 'g', 6).arg(last, 0, 'g', 6).arg(count).arg(displayed));
    QStringList claims;
    for (int slot = 0; slot < 3; ++slot) claims.append(SlotNames[slot] + ": " + sources[slot]->metadata.value("coverage").toString().left(512));
    coverage->setToolTip(tr("Imported coverage statements:\n%1").arg(claims.join('\n')));
    const QSignalBlocker sliderBlock(cursorSlider);
    cursorSlider->setRange(0, int(displayed) - 1); cursorSlider->setValue(0); cursorSlider->setEnabled(true);
    showCursor(displayOrdinals.first());
}

void PiezoComparisonWidget::showCursor(quint64 ordinal)
{
    if (linkingCursor || !canExport() || ordinal >= quint64(sources[0]->count())) return;
    linkingCursor = true;
    displacementPlot->setCursor({QStringLiteral("Baseline"), ordinal});
    voltagePlot->setCursor({QStringLiteral("requested"), ordinal});
    const QSignalBlocker sliderBlock(cursorSlider);
    const auto it = std::lower_bound(displayOrdinals.cbegin(), displayOrdinals.cend(), ordinal);
    if (it != displayOrdinals.cend() && *it == ordinal) cursorSlider->setValue(int(it - displayOrdinals.cbegin()));
    QStringList values;
    for (int slot = 0; slot < 3; ++slot) values.append(SlotNames[slot] + " " + QString::number(sources[slot]->columns[channelColumn(slot, channelChoice->currentText())][ordinal] * 1000.0, 'g', 6));
    const QString port = actuatorChoice->currentText();
    const auto [requestedColumn, appliedColumn] = voltageColumns(*sources[2],port);
    cursorLabel->setText(tr("t = %1 s · FE %2 · %3 mm\nMPC · request %4 V · applied %5 V")
        .arg(sources[0]->columns[1][ordinal], 0, 'g', 8).arg(sources[0]->columns[0][ordinal], 0, 'g', 16)
        .arg(values.join(" / ")).arg(sources[2]->columns[requestedColumn][ordinal],0,'g',6)
        .arg(sources[2]->columns[appliedColumn][ordinal],0,'g',6));
    sampleTable->selectRow(int(ordinal));
    linkingCursor = false;
}

bool PiezoComparisonWidget::exportCsv(const QString &path, QString *error) const
{
    if (!canExport()) return fail(error, tr("Import baseline, LQR and MPC sources before exporting."));
    if (QFileInfo(path).suffix().compare("csv", Qt::CaseInsensitive) != 0) return fail(error, tr("Comparison export requires a .csv destination."));
    const QString target = QFileInfo(path).absoluteFilePath();
    for (const auto &source : sources)
        if (target == QFileInfo(source->path).absoluteFilePath() || (!QFileInfo(path).canonicalFilePath().isEmpty() && QFileInfo(path).canonicalFilePath() == source->path))
            return fail(error, tr("Export cannot overwrite an imported source CSV."));
    QJsonArray provenance;
    for (int slot = 0; slot < 3; ++slot) provenance.append(QJsonObject{{"slot", SlotNames[slot]}, {"sourceFile", QFileInfo(sources[slot]->path).fileName()},
        {"verifiedCsvPayloadSha256", sources[slot]->payloadHash}, {"reportedMetadata", sources[slot]->metadata}});
    QJsonObject metadata{{"schema", "range.piezo-imported-comparison/v1"}, {"identityScope", "imported-csv-integrity-not-artifact-authentication"},
        {"recordCount", double(sources[0]->count())}, {"displacementChannel", channelChoice->currentText()}, {"mpcActuator", actuatorChoice->currentText()},
        {"coverage", "all paired imported rows, exact physical time and FE steps; no interpolation or decimation"}, {"sources", provenance}};
    QSaveFile output(path); output.setDirectWriteFallback(false);
    if (!output.open(QIODevice::WriteOnly)) return fail(error, tr("Cannot stage comparison export: %1").arg(output.errorString()));
    auto put = [&output](const QByteArray &bytes) { return output.write(bytes) == bytes.size(); };
    if (!put("# " + QJsonDocument(metadata).toJson(QJsonDocument::Compact) + '\n')) return fail(error, tr("Cannot write comparison metadata."));
    QByteArray header = "\"completedFE [1]\",\"time [s]\"";
    for (int slot = 0; slot < 3; ++slot)
        for (const auto &name : sources[slot]->headers) header += ',' + quoted(SlotNames[slot] + ':' + name);
    if (!put(header + '\n')) return fail(error, tr("Cannot write comparison header."));
    for (qsizetype row = 0; row < sources[0]->count(); ++row) {
        QByteArray line = real(sources[0]->columns[0][row]) + ',' + real(sources[0]->columns[1][row]);
        for (const auto &source : sources)
            for (int col = 0; col < source->headers.size(); ++col)
                line += ',' + (source->hasStateHashes && col == 4 ? quoted(source->stateHashes[row]) : real(source->columns[col][row]));
        if (!put(line + '\n')) return fail(error, tr("Cannot write comparison sample %1.").arg(row + 1));
    }
    if (!output.commit()) return fail(error, tr("Cannot publish comparison CSV: %1").arg(output.errorString()));
    if (error) error->clear();
    return true;
}

void PiezoComparisonWidget::requestExport()
{
    if (!canExport()) { diagnostic->setText(tr("Import all three sources before exporting.")); return; }
    const QString path = QFileDialog::getSaveFileName(this, tr("Export full imported comparison"), QStringLiteral("piezo-comparison.csv"), tr("CSV files (*.csv)"));
    if (path.isEmpty()) return;
    QString error;
    diagnostic->setText(exportCsv(path, &error) ? tr("Exported every paired raw sample and all original source columns.") : error);
}
