#include "coursework_study_widget.h"
#include "series_plot_widget.h"

#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QPainter>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
constexpr qint64 maximumBytes = 8 * 1024 * 1024;
bool fail(QString *error, const QString &message)
{
    if (error) *error = message;
    return false;
}

QString title(const QString &label, const QString &unit)
{
    return QStringLiteral("%1 [%2]").arg(label,unit);
}

QByteArray csvText(const QString &value)
{
    auto encoded = value.toUtf8();
    if (!encoded.isEmpty() && QByteArray("=+-@\t").contains(encoded.front())) encoded.prepend('\'');
    encoded.replace("\"","\"\"");
    return '"' + encoded + '"';
}
}

class CourseworkMeshCanvas : public QWidget
{
public:
    using QWidget::QWidget;

    void setMesh(const QList<QPolygonF> &source, const QSet<int> &selected)
    {
        cells = source;
        marked = selected;
        bounds = QRectF();
        for (const auto &cell : cells) bounds = bounds.united(cell.boundingRect());
        setAccessibleName(tr("Base mesh, %1 marked triangles").arg(marked.size()));
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter painter(this);
        painter.fillRect(rect(),palette().base());
        if (bounds.isEmpty() || width() <= 48 || height() <= 88) return;
        painter.setPen(palette().text().color());
        painter.drawText(QRect(16,8,width()-32,28),Qt::AlignLeft | Qt::AlignVCenter,
                         tr("Base mesh · %1 of %2 triangles marked").arg(marked.size()).arg(cells.size()));
        const double scale = qMin((width()-48.)/bounds.width(),(height()-88.)/bounds.height());
        painter.translate(width()/2.,height()/2.+14.);
        painter.scale(scale,-scale);
        painter.translate(-bounds.center());
        painter.setRenderHint(QPainter::Antialiasing);
        QPen edge(palette().mid().color());
        edge.setCosmetic(true);
        painter.setPen(edge);
        for (int i = 0; i < cells.size(); ++i)
        {
            painter.setBrush(marked.contains(i) ? palette().highlight() : palette().base());
            painter.drawPolygon(cells[i]);
        }
    }

private:
    QList<QPolygonF> cells;
    QSet<int> marked;
    QRectF bounds;
};

CourseworkStudyWidget::CourseworkStudyWidget(QWidget *parent) : QWidget(parent)
{
    setObjectName("courseworkStudy");
    auto *layout = new QVBoxLayout(this);
    auto *controls = new QHBoxLayout;
    auto *open = new QPushButton(tr("Open study package…"),this);
    open->setObjectName("courseworkOpen");
    controls->addWidget(open);
    viewChoice = new QComboBox(this);
    viewChoice->setObjectName("courseworkView");
    viewChoice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    viewChoice->setMinimumContentsLength(20);
    viewChoice->setAccessibleName(tr("Study result"));
    viewChoice->setEnabled(false);
    controls->addWidget(viewChoice,1);
    exportButton = new QPushButton(tr("Export samples…"),this);
    exportButton->setEnabled(false);
    controls->addWidget(exportButton);
    layout->addLayout(controls);

    details = new QLabel(this);
    details->setTextFormat(Qt::PlainText);
    details->setWordWrap(true);
    layout->addWidget(details);
    auto *sampleTools = new QHBoxLayout;
    play = new QPushButton(tr("Play"),this);
    play->setCheckable(true);
    play->hide();
    playback = new QTimer(this);
    playback->setInterval(33);
    sampleTools->addWidget(play);
    cursor = new QSlider(Qt::Horizontal,this);
    cursor->setAccessibleName(tr("Selected sample"));
    cursor->setEnabled(false);
    cursorText = new QLabel(this);
    cursorText->setTextFormat(Qt::PlainText);
    sampleTools->addWidget(cursor,1);
    sampleTools->addWidget(cursorText);
    layout->addLayout(sampleTools);

    tabs = new QTabWidget(this);
    auto *scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    auto *charts = new QWidget;
    chartLayout = new QVBoxLayout(charts);
    chartLayout->setContentsMargins(0,0,0,0);
    chartLayout->setSizeConstraint(QLayout::SetMinimumSize);
    scroll->setWidget(charts);
    tabs->addTab(scroll,tr("Plots"));
    samples = new QTableWidget;
    samples->setObjectName("courseworkSamples");
    samples->setEditTriggers(QAbstractItemView::NoEditTriggers);
    samples->setSelectionBehavior(QAbstractItemView::SelectRows);
    samples->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    tabs->addTab(samples,tr("Samples"));
    meshCanvas = new CourseworkMeshCanvas;
    meshCanvas->setObjectName("courseworkMarkedMesh");
    tabs->addTab(meshCanvas,tr("Marked mesh"));
    tabs->setTabVisible(2,false);
    layout->addWidget(tabs,1);
    status = new QLabel(tr("Open a coursework result package."),this);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    layout->addWidget(status);

    connect(open,&QPushButton::clicked,this,[this] {
        const QString path = QFileDialog::getOpenFileName(this,tr("Open coursework study"),{},tr("Coursework results (*.json)"));
        QString error;
        if (!path.isEmpty() && !openStudy(path,&error)) status->setText(error);
    });
    connect(exportButton,&QPushButton::clicked,this,[this] {
        const QString path = QFileDialog::getSaveFileName(this,tr("Export coursework samples"),
            QStringLiteral("coursework-samples.csv"),tr("CSV (*.csv)"));
        if (path.isEmpty()) return;
        QString error;
        status->setText(exportSamples(path,&error) ? tr("Exported the selected study and its source hashes.") : error);
    });
    connect(viewChoice,&QComboBox::currentIndexChanged,this,&CourseworkStudyWidget::showView);
    connect(cursor,&QSlider::valueChanged,this,&CourseworkStudyWidget::selectSample);
    connect(samples,&QTableWidget::cellClicked,this,[this](int row,int) { cursor->setValue(row); });
    connect(play,&QPushButton::toggled,this,[this](bool playing) {
        play->setText(playing ? tr("Pause") : tr("Play"));
        if (!playing)
        {
            playback->stop();
            return;
        }
        const auto &rows = views[viewChoice->currentIndex()].rows;
        if (cursor->value() == cursor->maximum()) cursor->setValue(0);
        playbackStart = rows[cursor->value()].front();
        playbackClock.start();
        playback->start();
    });
    connect(cursor,&QSlider::sliderPressed,this,[this] { play->setChecked(false); });
    connect(playback,&QTimer::timeout,this,[this] {
        const auto &rows = views[viewChoice->currentIndex()].rows;
        const double time = playbackStart + double(playbackClock.elapsed()) / 1000.0;
        const auto after = std::upper_bound(rows.cbegin(),rows.cend(),time,
            [](double value,const QList<double> &row) { return value < row.front(); });
        cursor->setValue(int(std::distance(rows.cbegin(),after))-1);
        if (after == rows.cend()) play->setChecked(false);
    });
}

void CourseworkStudyWidget::hideEvent(QHideEvent *event)
{
    play->setChecked(false);
    QWidget::hideEvent(event);
}

bool CourseworkStudyWidget::openStudy(const QString &path, QString *error)
{
    QFile input(path);
    if (QFileInfo(input).isSymLink() || !input.open(QIODevice::ReadOnly) || input.size() > maximumBytes)
        return fail(error,tr("Cannot read the coursework result package."));
    const QByteArray bytes = input.read(maximumBytes + 1);
    const auto package = QJsonDocument::fromJson(bytes).object();
    const auto kind = package.value("kind").toString();
    const auto newSources = package.value("sources").toObject();
    const auto rawViews = package.value("views").toArray();
    if (bytes.size() > maximumBytes || package.value("schema") != "range.coursework-results/v1"
        || (kind != "nonlinear" && kind != "mesh") || !newSources.contains("verification.json") || newSources.size() > 24
        || rawViews.size() < 1 || rawViews.size() > 10)
        return fail(error,tr("Unsupported or incomplete coursework result package."));

    const QDir directory(QFileInfo(input).absolutePath());
    const QRegularExpression sourceName(QStringLiteral("^[A-Za-z0-9_-]+\\.(json|csv)$"));
    QJsonObject mesh;
    for (auto it = newSources.constBegin(); it != newSources.constEnd(); ++it)
    {
        const auto filename = it.key();
        const auto sourcePath = directory.filePath(filename);
        QFile source(sourcePath);
        if (!sourceName.match(filename).hasMatch() || QFileInfo(sourcePath).isSymLink()
            || !source.open(QIODevice::ReadOnly) || source.size() > maximumBytes)
            return fail(error,tr("Source is missing or its hash differs: %1").arg(filename));
        const auto sourceBytes = source.read(maximumBytes + 1);
        if (sourceBytes.size() > maximumBytes
            || QString::fromLatin1(QCryptographicHash::hash(sourceBytes,QCryptographicHash::Sha256).toHex()) != it.value().toString())
            return fail(error,tr("Source is missing or its hash differs: %1").arg(filename));
        if (filename == "mesh-marker-view.json") mesh = QJsonDocument::fromJson(sourceBytes).object();
    }

    QList<QPolygonF> candidateTriangles;
    QHash<QString,QSet<int>> candidateMarks;
    if (newSources.contains("mesh-marker-view.json"))
    {
        const auto rawNodes = mesh.value("nodes").toArray();
        const auto rawCells = mesh.value("cells").toArray();
        const auto malformed = [error,this] { return fail(error,tr("Invalid marked mesh.")); };
        if (rawNodes.size() < 3 || rawCells.isEmpty() || rawNodes.size() > 5000 || rawCells.size() > 10000)
            return malformed();
        QList<QPointF> nodes;
        for (const auto &point : rawNodes)
        {
            const auto coordinates = point.toArray();
            if (coordinates.size() != 2 || !coordinates[0].isDouble() || !coordinates[1].isDouble()
                || std::abs(coordinates[0].toDouble()) > 1e6 || std::abs(coordinates[1].toDouble()) > 1e6)
                return malformed();
            nodes.append(QPointF(coordinates[0].toDouble(),coordinates[1].toDouble()));
        }
        for (const auto &cell : rawCells)
        {
            const auto indices = cell.toArray();
            if (indices.size() != 3) return malformed();
            QPolygonF triangle;
            for (const auto &entry : indices)
            {
                const int node = entry.toInt(-1);
                if (node < 0 || node >= nodes.size()) return malformed();
                triangle.append(nodes[node]);
            }
            candidateTriangles.append(triangle);
        }
        for (const QString &name : {QStringLiteral("goal_left"),QStringLiteral("goal_right")})
        {
            const auto ids = mesh.value(name).toArray();
            if (ids.isEmpty() || ids.size() > candidateTriangles.size()) return malformed();
            for (const auto &entry : ids)
            {
                const int index = entry.toInt(-1);
                if (index < 0 || index >= candidateTriangles.size()) return malformed();
                candidateMarks[name].insert(index);
            }
        }
    }

    QList<View> candidate;
    const auto invalid = [error,this] { return fail(error,tr("A coursework view has invalid units, rows or chart groups.")); };
    for (const auto &entry : rawViews)
    {
        const auto raw = entry.toObject();
        View view;
        view.title = raw.value("title").toString();
        view.summary = raw.value("summary").toString();
        view.marker = raw.value("marker").toString();
        view.axisIndex = raw.value("axisIndex").toBool();
        for (const auto &label : raw.value("headers").toArray()) view.headers.append(label.toString());
        for (const auto &unit : raw.value("units").toArray()) view.units.append(unit.toString());
        const auto rawRows = raw.value("rows").toArray();
        const auto charts = raw.value("charts").toArray();
        if (view.title.isEmpty() || view.title.size() > 120 || view.summary.size() > 560
            || view.headers.size() < 2 || view.headers.size() > 20 || view.units.size() != view.headers.size()
            || rawRows.size() < 2 || rawRows.size() > 1000 || charts.size() < 1 || charts.size() > 4)
            return invalid();
        if (!view.marker.isEmpty() && !candidateMarks.contains(view.marker)) return invalid();
        for (int i = 0; i < view.headers.size(); ++i)
            if (view.headers[i].isEmpty() || view.headers[i].size() > 100
                || view.headers[i].contains(u'\n') || view.headers[i].contains(u'\r')
                || view.units[i].isEmpty() || view.units[i].size() > 10
                || view.units[i].contains(u'\n') || view.units[i].contains(u'\r'))
                return invalid();
        for (const auto &rawRow : rawRows)
        {
            const auto values = rawRow.toArray();
            if (values.size() != view.headers.size()) return invalid();
            QList<double> row;
            for (const auto &value : values)
            {
                const double number = value.toDouble(std::numeric_limits<double>::quiet_NaN());
                if (!std::isfinite(number)) return invalid();
                row.append(number);
            }
            if ((!view.rows.isEmpty() && row.front() <= view.rows.back().front())
                || (view.axisIndex && (row.front() < 0. || row.front() > std::numeric_limits<quint32>::max()
                                       || std::floor(row.front()) != row.front())))
                return invalid();
            view.rows.append(std::move(row));
        }
        for (const auto &group : charts)
        {
            QList<int> columns;
            const auto rawColumns = group.toArray();
            if (rawColumns.isEmpty() || rawColumns.size() > 4) return invalid();
            for (const auto &column : rawColumns)
            {
                const int index = column.toInt(-1);
                if (index < 1 || index >= view.headers.size() || columns.contains(index)
                    || (!columns.isEmpty() && view.units[index] != view.units[columns.front()]))
                    return invalid();
                columns.append(index);
            }
            view.charts.append(std::move(columns));
        }
        candidate.append(std::move(view));
    }
    inputPath = QFileInfo(input).canonicalFilePath();
    inputHash = QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
    sources = newSources;
    views = std::move(candidate);
    triangles = std::move(candidateTriangles);
    meshMarks = std::move(candidateMarks);
    {
        const QSignalBlocker blocker(viewChoice);
        viewChoice->clear();
        for (const auto &view : views) viewChoice->addItem(view.title);
        viewChoice->setEnabled(true);
    }
    showView(0);
    exportButton->setEnabled(true);
    status->setText(tr("%1 · %2 input files matched their recorded hashes").arg(QFileInfo(input).fileName()).arg(sources.size()));
    status->setToolTip(inputPath + '\n' + inputHash);
    if (error) error->clear();
    return true;
}

void CourseworkStudyWidget::showView(int index)
{
    if (index < 0 || index >= views.size()) return;
    const auto &view = views[index];
    play->setChecked(false);
    play->setVisible(!view.axisIndex && view.units.front() == "s");
    tabs->setTabVisible(2,!view.marker.isEmpty());
    meshCanvas->setMesh(triangles,meshMarks.value(view.marker));
    qDeleteAll(plots);
    plots.clear();
    details->setText(view.summary);
    for (const auto &columns : view.charts)
    {
        SeriesPlotWidget::Dataset dataset;
        dataset.indexAxis = view.axisIndex;
        dataset.parsedSnapshot = true;
        dataset.xLabel = view.headers.front();
        dataset.xUnit = view.units.front();
        dataset.yLabel = columns.size() == 1 ? view.headers[columns.front()] : tr("Value");
        dataset.yUnit = view.units[columns.front()];
        for (const int column : columns)
        {
            SeriesPlotWidget::Trace trace;
            trace.id = QString::number(column);
            trace.label = view.headers[column];
            trace.unit = dataset.yUnit;
            trace.sourceId = view.title;
            trace.artifactSha256 = inputHash;
            for (qsizetype i = 0; i < view.rows.size(); ++i)
            {
                trace.points.append(QPointF(view.rows[i].front(),view.rows[i][column]));
                trace.originalOrdinals.append(quint64(i));
            }
            dataset.traces.append(std::move(trace));
        }
        auto *plot = new SeriesPlotWidget;
        plot->setCompactLayout(true);
        plot->setMinimumPlotGutter(100);
        plot->setExportButtonVisible(false);
        plot->setHoldButtonVisible(false);
        plot->setMinimumHeight(plot->minimumSizeHint().height());
        chartLayout->addWidget(plot);
        plots.append(plot);
        plot->setDataset(dataset);
        connect(plot,&SeriesPlotWidget::cursorChanged,this,[this](const QString &,quint64 sample) {
            cursor->setValue(int(sample));
        });
    }
    samples->clear();
    samples->setColumnCount(int(view.headers.size()));
    samples->setRowCount(int(view.rows.size()));
    QStringList headers;
    for (int i = 0; i < view.headers.size(); ++i) headers.append(title(view.headers[i],view.units[i]));
    samples->setHorizontalHeaderLabels(headers);
    for (int row = 0; row < view.rows.size(); ++row)
        for (int col = 0; col < headers.size(); ++col)
        {
            auto *item = new QTableWidgetItem(QString::number(view.rows[row][col],'g',12));
            item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            samples->setItem(row,col,item);
        }
    const QSignalBlocker blocker(cursor);
    cursor->setRange(0,int(view.rows.size()) - 1);
    cursor->setValue(0);
    cursor->setEnabled(true);
    selectSample(0);
}

void CourseworkStudyWidget::selectSample(int index)
{
    const auto selected = viewChoice->currentIndex();
    if (selected < 0 || selected >= views.size()) return;
    const auto &view = views[selected];
    if (index < 0 || index >= view.rows.size()) return;
    const auto &row = view.rows[index];
    QString state;
    const int cable = int(view.headers.indexOf(QStringLiteral("Cable taut")));
    if (cable >= 0) state = row[cable] == 1.0 ? tr(" · Cable taut") : tr(" · Cable slack");
    const auto unit = view.units.front() == "1" ? QString() : " " + view.units.front();
    cursorText->setText(tr("%1 %2%3%4").arg(view.headers.front(),QString::number(row.front(),'g',8),unit,state));
    samples->selectRow(index);
    for (auto *plot : plots)
        if (plot->hasDataset())
        {
            const QSignalBlocker blocker(plot);
            const QString trace = plot->cursor().has_value() ? plot->cursor()->traceId : plot->dataset().traces.front().id;
            plot->setCursor({trace,quint64(index)});
        }
}

bool CourseworkStudyWidget::exportSamples(const QString &path, QString *error) const
{
    if (views.isEmpty() || !path.endsWith(QStringLiteral(".csv"),Qt::CaseInsensitive))
        return fail(error,tr("Open a study and choose a CSV output file."));
    const QFileInfo target(path);
    const QDir sourceDirectory(QFileInfo(inputPath).absolutePath());
    if (target.isSymLink() || target.canonicalFilePath() == inputPath
        || (target.absoluteDir().canonicalPath() == sourceDirectory.canonicalPath() && sources.contains(target.fileName())))
        return fail(error,tr("Choose a file outside the original study inputs."));
    const auto &view = views[viewChoice->currentIndex()];
    const QJsonObject metadata{{"schema","range.coursework-samples/v1"},{"studySha256",inputHash},
                               {"view",view.title},{"sourceFiles",sources}};
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly)) return fail(error,output.errorString());
    QByteArray data = "# " + QJsonDocument(metadata).toJson(QJsonDocument::Compact) + '\n';
    for (int i = 0; i < view.headers.size(); ++i)
    {
        if (i) data += ',';
        data += csvText(title(view.headers[i],view.units[i]));
    }
    data += '\n';
    for (const auto &row : view.rows)
    {
        for (int i = 0; i < row.size(); ++i)
        {
            if (i) data += ',';
            data += QByteArray::number(row[i],'g',17);
        }
        data += '\n';
    }
    if (output.write(data) != data.size() || !output.commit()) return fail(error,output.errorString());
    if (error) error->clear();
    return true;
}
