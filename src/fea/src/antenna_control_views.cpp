#include "antenna_control_views.h"

#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QLineF>
#include <QMouseEvent>
#include <QMatrix4x4>
#include <QPainter>
#include <QPainterPath>
#include <QTimer>
#include <QToolTip>
#include <QtEndian>
#include <QtMath>
#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <utility>

namespace
{
struct CanvasColors
{
    QColor surface, ink, muted, grid;
    QList<QColor> series;
};

CanvasColors canvasColors(const QWidget &widget)
{
    if (widget.palette().color(QPalette::Base).lightnessF() < 0.5)
        return {QColor("#182130"), QColor("#f5f7fa"), QColor("#b5bdcd"), QColor("#344055"),
                {QColor("#6680d8"), QColor("#b45687"), QColor("#9c8e39")}};
    return {QColor("#fcfcfb"), QColor("#253048"), QColor("#5f6b7e"), QColor("#d9dfe9"),
            {QColor("#325fd9"), QColor("#aa3f77"), QColor("#727219")}};
}

double segmentDistance(const QPointF &p, const QPointF &a, const QPointF &b)
{
    const auto line = b - a;
    const auto lengthSquared = QPointF::dotProduct(line, line);
    const auto along = lengthSquared == 0 ? 0.0
        : std::clamp(QPointF::dotProduct(p - a, line) / lengthSquared, 0.0, 1.0);
    return QLineF(p, a + along * line).length();
}

QString formatNumber(double value)
{
    return std::isfinite(value) ? QString::number(value, 'g', 5) : QStringLiteral("—");
}

double gridStep(double span)
{
    if (!(span > 0) || !std::isfinite(span))
        return 0;
    const double power = std::pow(10., std::floor(std::log10(span)));
    if (!(power > 0) || !std::isfinite(power))
        return 0;
    for (const double multiplier : {1.0, 2.0, 2.5, 5.0, 10.0})
    {
        const double step = power * multiplier;
        if (step >= span && std::isfinite(step))
            return step;
    }
    return 0;
}

QList<double> tickValues(double low, double high, double step, int desired)
{
    constexpr int maximumTicks = 8;
    QList<double> ticks;
    if (step > 0)
    {
        const double first = std::ceil(low / step);
        for (int index = 0; index < maximumTicks; ++index)
        {
            const double value = (first + index) * step;
            if (!std::isfinite(value) || value > high || (!ticks.isEmpty() && value <= ticks.back()))
                break;
            ticks.append(value);
        }
    }
    if (ticks.size() >= 2)
        return ticks;

    ticks.clear();
    const int intervals = std::clamp(desired, 1, maximumTicks - 1);
    for (int index = 0; index <= intervals; ++index)
    {
        const double value = std::lerp(low, high, double(index) / intervals);
        if (ticks.isEmpty() || value > ticks.back())
            ticks.append(value);
    }
    return ticks;
}
}

AntennaGeometryView::AntennaGeometryView(QWidget *parent) : QWidget(parent)
{
    setObjectName("antennaGeometry");
    setAccessibleName(tr("Model geometry"));
    setMinimumHeight(230);
    setMouseTracking(true);
}

bool AntennaGeometryView::load(const QJsonObject &geometry)
{
    if (geometry.value("schema") != QJsonValue("range.coursework-antenna-geometry/v1"))
        return false;

    const auto sourceNodes = geometry.value("nodes").toArray();
    if (sourceNodes.isEmpty() || sourceNodes.size() > std::numeric_limits<int>::max())
        return false;

    QList<QVector3D> loadedNodes;
    loadedNodes.reserve(sourceNodes.size());
    const auto coordinate = [](const QJsonValue &value)
    {
        const double scalar = value.toDouble(std::numeric_limits<double>::quiet_NaN());
        return std::abs(scalar) <= std::numeric_limits<float>::max();
    };
    for (const QJsonValue &node : sourceNodes)
    {
        const auto point = node.toArray();
        if (point.size() != 3 || !coordinate(point[0]) || !coordinate(point[1]) || !coordinate(point[2]))
            return false;
        loadedNodes.emplace_back(point[0].toDouble(), point[1].toDouble(), point[2].toDouble());
    }

    QHash<int, Edge> loadedBeams;
    QList<Edge> loadedCables, loadedFork, loadedArm;
    const auto validNode = [&loadedNodes](int node) { return node > 0 && node <= loadedNodes.size(); };
    const auto loadEdges = [&](const QString &key)
    {
        const auto members = geometry.value(key);
        if (!members.isUndefined() && !members.isArray())
            return false;

        for (const auto &source : members.toArray())
        {
            const auto row = source.toArray();
            const int id = row.at(0).toInt();
            const int first = row.at(1).toInt();
            const int last = row.at(2).toInt();
            if (id <= 0 || !validNode(first) || !validNode(last) || first == last)
                return false;

            const Edge edge{first - 1, last - 1};
            if (key == "beams")
            {
                if (loadedBeams.contains(id))
                    return false;
                loadedBeams.insert(id, edge);
                if (row.at(3) == QJsonValue("antenna_yoke"))
                    loadedFork.append(edge);
                else if (row.at(3) == QJsonValue("boom_small"))
                    loadedArm.append(edge);
            }
            else
                loadedCables.append(edge);
        }
        return true;
    };
    if (!loadEdges("beams") || !loadEdges("cables") || loadedBeams.isEmpty())
        return false;

    QSet<int> loadedSelectableBeams;
    for (const auto &candidate : geometry.value("selectable_beam_ids").toArray())
    {
        const int id = candidate.toInt();
        if (!loadedBeams.contains(id))
            return false;
        loadedSelectableBeams.insert(id);
    }
    const int loadedFixedNode = geometry.value("fixed_node_id").toInt();
    const int loadedHammerNode = geometry.value("hammer_node_id").toInt();
    if (loadedSelectableBeams.isEmpty() || !validNode(loadedFixedNode) || !validNode(loadedHammerNode))
        return false;

    QSet<int> loadedArmNodes, loadedAttachments;
    int loadedForkJunction = -1;
    for (const Edge &edge : loadedArm)
    {
        loadedArmNodes.insert(edge.first);
        loadedArmNodes.insert(edge.last);
    }
    for (const Edge &edge : loadedFork)
    {
        for (const int end : {edge.first, edge.last})
        {
            if (loadedArmNodes.contains(end))
                loadedForkJunction = end;
            else
                loadedAttachments.insert(end);
        }
    }
    loadedArmNodes.unite(loadedAttachments);

    nodes = std::move(loadedNodes);
    beams = std::move(loadedBeams);
    cables = std::move(loadedCables);
    fork = std::move(loadedFork);
    smallArm = std::move(loadedArm);
    armNodes = std::move(loadedArmNodes);
    attachments = std::move(loadedAttachments);
    selectableBeams = std::move(loadedSelectableBeams);
    forkJunction = loadedForkJunction;
    fixedNode = loadedFixedNode;
    defaultHammerNode = loadedHammerNode;
    observationNode = 0;
    if (dragging)
    {
        dragging = false;
        unsetCursor();
    }
    if (armFocus && armNodes.isEmpty())
        resetView(false);
    else
        zoom = 1;
    setSelection({}, {}, 0);
    return true;
}

void AntennaGeometryView::setSelection(const QList<int> &newActuators, const QList<int> &newSensors, int hammer)
{
    actuators = newActuators;
    sensors = newSensors;
    hammerNode = hammer;
    update();
}

void AntennaGeometryView::setObservationNode(int node)
{
    observationNode = node > 0 && node <= nodes.size() ? node : 0;
    update();
}

void AntennaGeometryView::resetView(bool top)
{
    yaw = top ? 0 : -20;
    tilt = top ? 0 : 50;
    zoom = 1;
    armFocus = false;
    update();
}

void AntennaGeometryView::focusSmallArm()
{
    if (armNodes.isEmpty())
        return;
    yaw = 0;
    tilt = 75;
    zoom = 1;
    armFocus = true;
    update();
}

QList<QPointF> AntennaGeometryView::project() const
{
    QMatrix4x4 rotation;
    rotation.rotate(tilt, 1, 0, 0);
    rotation.rotate(yaw, 0, 0, 1);
    QList<QPointF> points;
    points.reserve(nodes.size());
    QPointF lower(std::numeric_limits<double>::max(), std::numeric_limits<double>::max());
    QPointF upper(-lower.x(), -lower.y());
    for (int i = 0; i < nodes.size(); ++i)
    {
        const auto mapped = rotation.mapVector(nodes.at(i));
        const QPointF point(mapped.x(), -mapped.y());
        points.append(point);
        if (!armFocus || armNodes.contains(i))
        {
            lower = {std::min(lower.x(), point.x()), std::min(lower.y(), point.y())};
            upper = {std::max(upper.x(), point.x()), std::max(upper.y(), point.y())};
        }
    }
    const auto centre = (lower + upper) / 2;
    const auto span = upper - lower;
    const double minimumHeight = armFocus && forkJunction >= 0 && fixedNode > 0
        ? (nodes.at(fixedNode - 1) - nodes.at(forkJunction)).length() : 0.001;
    const double scale = zoom * std::min(std::max(1, width() - 70) / std::max(span.x(), 0.001),
                                         std::max(1, height() - 52) / std::max({span.y(), minimumHeight, 0.001}));
    const QPointF origin(rect().center());
    for (auto &point : points)
        point = origin + (point - centre) * scale;
    return points;
}

void AntennaGeometryView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const auto colors = canvasColors(*this);
    painter.fillRect(rect(), colors.surface);
    painter.setRenderHint(QPainter::Antialiasing);
    if (nodes.isEmpty() || beams.isEmpty())
    {
        painter.setPen(colors.muted);
        painter.drawText(rect(), Qt::AlignCenter, tr("No model loaded"));
        return;
    }

    const auto points = project();
    auto drawEdge = [&painter, &points](const Edge &edge)
    {
        painter.drawLine(points.at(edge.first), points.at(edge.last));
    };

    auto cableInk = colors.grid;
    if (armFocus)
        cableInk.setAlphaF(0.48);
    painter.setPen(QPen(cableInk, 0.7));
    for (const Edge &edge : cables)
        drawEdge(edge);
    auto beamInk = colors.muted;
    beamInk.setAlphaF(armFocus ? 0.25 : 0.55);
    painter.setPen(QPen(beamInk, 0.8));
    for (const Edge &edge : beams)
        drawEdge(edge);
    if (pick == Pick::Actuator || pick == Pick::Sensor)
    {
        painter.setPen(QPen(armFocus ? beamInk : colors.muted, 1.2));
        for (const int id : selectableBeams)
            drawEdge(beams.value(id));
    }

    const bool dark = colors.surface.lightnessF() < 0.5;
    const QColor armInk(dark ? "#66d7ce" : "#087c78");
    const QColor forkInk(dark ? "#ffa66d" : "#aa461a");
    painter.setPen(QPen(colors.surface, 7, Qt::SolidLine, Qt::RoundCap));
    for (const Edge &edge : fork)
        drawEdge(edge);
    for (const Edge &edge : smallArm)
        drawEdge(edge);
    painter.setPen(QPen(forkInk, 3, Qt::SolidLine, Qt::RoundCap));
    for (const Edge &edge : fork)
        drawEdge(edge);
    painter.setPen(QPen(armInk, 3.8, Qt::SolidLine, Qt::RoundCap));
    for (const Edge &edge : smallArm)
        drawEdge(edge);

    QList<QRectF> labels;
    const auto label = [&painter, &colors, &labels, this]
        (const QPointF &anchor, const QString &name, int vertical, const QColor &ink, bool right = true)
    {
        if (!QRectF(rect()).contains(anchor) || width() < 24)
            return;
        const auto metrics = painter.fontMetrics();
        const QString text = metrics.elidedText(name, Qt::ElideRight, width() - 18);
        const qreal textWidth = metrics.horizontalAdvance(text) + 10;
        const qreal textHeight = metrics.height() + 5;
        const QRectF bounds = QRectF(rect()).adjusted(3, 3, -3, -3);
        if (textWidth > bounds.width() || textHeight > bounds.height())
            return;
        for (const int step : {0, -1, 1, -2, 2, -3, 3})
        {
            for (const bool toRight : {right, !right})
            {
                const qreal x = toRight ? anchor.x() + 11 : anchor.x() - textWidth - 11;
                const qreal y = anchor.y() + vertical + step * (textHeight + 3);
                const QRectF box(std::clamp(x, bounds.left(), bounds.right() - textWidth),
                                 std::clamp(y, bounds.top(), bounds.bottom() - textHeight),
                                 textWidth, textHeight);
                if (box.contains(anchor) || std::any_of(labels.cbegin(), labels.cend(), [&box](const QRectF &other)
                    { return box.adjusted(-2, -2, 2, 2).intersects(other); }))
                    continue;
                const QPointF edge(std::clamp(anchor.x(), box.left(), box.right()),
                                   std::clamp(anchor.y(), box.top(), box.bottom()));
                painter.setPen(QPen(ink, 1));
                painter.drawLine(anchor, edge);
                painter.setBrush(colors.surface);
                painter.drawRoundedRect(box, 3, 3);
                painter.setPen(colors.ink);
                painter.drawText(box, Qt::AlignCenter, text);
                labels.append(box);
                return;
            }
        }
    };

    for (const int node : armNodes)
    {
        if (node + 1 == fixedNode)
            continue;
        const auto point = points.at(node);
        painter.setPen(QPen(colors.surface, 1.4));
        painter.setBrush(attachments.contains(node) ? forkInk : armInk);
        painter.drawEllipse(point, 4.3, 4.3);
    }
    painter.setPen(QPen(colors.series[0], 4, Qt::SolidLine, Qt::RoundCap));
    for (const int id : actuators)
        if (beams.contains(id))
            drawEdge(beams.value(id));
    painter.setPen(QPen(colors.series[1], 2.5, Qt::DashLine, Qt::RoundCap));
    for (const int id : sensors)
        if (beams.contains(id))
            drawEdge(beams.value(id));

    if (fixedNode > 0 && fixedNode <= points.size())
    {
        const auto point = points.at(fixedNode - 1);
        painter.setPen(QPen(colors.surface, 2));
        painter.setBrush(armInk);
        painter.drawRect(QRectF(point - QPointF(5.5, 5.5), QSizeF(11, 11)));
        label(point, tr("Fixed N%1").arg(fixedNode), 4, armInk);
    }
    if (observationNode > 0 && observationNode <= points.size())
    {
        const auto point = points.at(observationNode - 1);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(colors.surface, 4));
        painter.drawEllipse(point, 8, 8);
        painter.setPen(QPen(colors.series[0], 2));
        painter.drawEllipse(point, 8, 8);
        label(point, tr("Observe N%1").arg(observationNode), 8, colors.series[0], false);
    }
    if (forkJunction >= 0)
        label(points.at(forkJunction), tr("Fork junction N%1").arg(forkJunction + 1), -24, forkInk);
    for (const int node : armNodes)
        if (node != forkJunction && node + 1 != fixedNode && !attachments.contains(node))
            label(points.at(node), tr("Small arm N%1").arg(node + 1), -9, armInk);
    auto attachmentIds = attachments.values();
    std::sort(attachmentIds.begin(), attachmentIds.end());
    for (const int node : attachmentIds)
        label(points.at(node), tr("Attachment N%1").arg(node + 1), -9, forkInk, false);
    if (hammerNode > 0 && hammerNode <= points.size())
    {
        const auto point = points.at(hammerNode - 1);
        painter.setPen(QPen(colors.surface, 2));
        painter.setBrush(colors.series[2]);
        painter.drawEllipse(point, 6, 6);
        label(point, tr("Load N%1").arg(hammerNode), -25, colors.series[2]);
    }
    for (const int id : actuators.sliced(0, std::min<qsizetype>(actuators.size(), 4)))
    {
        if (!beams.contains(id))
            continue;
        const auto line = beams.value(id);
        const auto middle = (points.at(line.first) + points.at(line.last)) / 2;
        label(middle, sensors.contains(id) ? tr("Pushrod + sensor E%1").arg(id) : tr("Pushrod E%1").arg(id),
              7, colors.series[0]);
    }
    for (const int id : sensors.sliced(0, std::min<qsizetype>(sensors.size(), 4)))
    {
        if (!beams.contains(id) || actuators.contains(id))
            continue;
        const auto line = beams.value(id);
        label((points.at(line.first) + points.at(line.last)) / 2, tr("Sensor E%1").arg(id),
              -28, colors.series[1]);
    }
}

void AntennaGeometryView::mousePressEvent(QMouseEvent *event)
{
    if (event->button() == Qt::RightButton || event->button() == Qt::MiddleButton)
    {
        dragging = true;
        dragPosition = event->position();
        setCursor(Qt::ClosedHandCursor);
    }
    else if (event->button() == Qt::LeftButton && onPick && !nodes.isEmpty())
    {
        const auto points = project();
        auto nearest = 0;
        auto best = 15.;
        const bool nodePick = pick == Pick::Hammer || pick == Pick::Observation;
        if (nodePick)
        {
            for (int i = 0; i < points.size(); ++i)
            {
                const double distance = QLineF(event->position(), points.at(i)).length();
                if ((pick == Pick::Observation || i + 1 != fixedNode) && distance < best)
                {
                    best = distance;
                    nearest = i + 1;
                }
            }
        }
        else
        {
            for (const int id : selectableBeams)
            {
                const auto edge = beams.value(id);
                const auto distance = segmentDistance(event->position(), points.at(edge.first), points.at(edge.last));
                if (distance < best)
                {
                    best = distance;
                    nearest = id;
                }
            }
        }
        if (nearest != 0)
            onPick(pick, nearest);
        else
            QToolTip::showText(event->globalPosition().toPoint(),
                nodePick ? tr("Click near a model node or enter a node ID.")
                         : tr("Click a highlighted beam or enter an element ID."), this);
    }
}

void AntennaGeometryView::mouseMoveEvent(QMouseEvent *event)
{
    if (!dragging)
        return;
    const auto delta = event->position() - dragPosition;
    yaw += 0.4 * delta.x();
    tilt = std::clamp(tilt - 0.4 * delta.y(), -89.0, 89.0);
    dragPosition = event->position();
    update();
}

void AntennaGeometryView::mouseReleaseEvent(QMouseEvent *event)
{
    if (event->button() == Qt::RightButton || event->button() == Qt::MiddleButton)
    {
        dragging = false;
        unsetCursor();
    }
}

void AntennaGeometryView::wheelEvent(QWheelEvent *event)
{
    zoom = std::clamp(zoom * std::pow(1.13, event->angleDelta().y() / 120.0), 0.55, 10.0);
    update();
    event->accept();
}

AntennaTraceModel::AntennaTraceModel(QObject *parent) : QAbstractTableModel(parent)
{
    reset({}, {});
}

void AntennaTraceModel::reset(const QList<int> &actuators, const QList<int> &sensors)
{
    beginResetModel();
    values.clear();
    columns = {
        {"time_s", tr("Time (s)"), "time_s", -1},
        {"open_displacement_m", tr("Open displacement (m)"), "open_displacement_m", -1},
        {"closed_displacement_m", tr("Closed displacement (m)"), "closed_displacement_m", -1},
        {"open_surface_rms_m", tr("Open surface RMS (m)"), "open_surface_rms_m", -1},
        {"closed_surface_rms_m", tr("Closed surface RMS (m)"), "closed_surface_rms_m", -1},
        {"open_min_tension_n", tr("Open minimum cable tension (N)"), "open_min_tension_n", -1},
        {"closed_min_tension_n", tr("Closed minimum cable tension (N)"), "closed_min_tension_n", -1},
        {"force_n", tr("Force X (N)"), "force_x_n", 0},
        {"force_n", tr("Force Y (N)"), "force_y_n", 1},
        {"force_n", tr("Force Z (N)"), "force_z_n", 2}
    };
    const auto add = [this](const QString &key, const QString &label, int id, int channel)
    {
        columns.append({key, label.arg(id), key + "_E" + QString::number(id), channel});
    };
    for (int i = 0; i < actuators.size(); ++i)
    {
        add("open_voltage_v", tr("Open voltage E%1 (V)"), actuators.at(i), i);
        add("voltage_v", tr("Closed voltage E%1 (V)"), actuators.at(i), i);
        add("open_current_a", tr("Open current E%1 (A)"), actuators.at(i), i);
        add("current_a", tr("Closed current E%1 (A)"), actuators.at(i), i);
        add("open_interval_peak_current_a", tr("Open interval peak current E%1 (A)"), actuators.at(i), i);
        add("interval_peak_current_a", tr("Closed interval peak current E%1 (A)"), actuators.at(i), i);
    }
    for (int i = 0; i < sensors.size(); ++i)
    {
        add("open_sensor_strain", tr("Open ideal strain E%1"), sensors.at(i), i);
        add("closed_sensor_strain", tr("Closed ideal strain E%1"), sensors.at(i), i);
        add("sensor_strain", tr("Closed measured strain E%1"), sensors.at(i), i);
        add("sensor_noise_strain", tr("Noise strain E%1"), sensors.at(i), i);
    }
    columns.append({"interval_mean_force_n", tr("Interval mean force X (N)"), "interval_mean_force_x_n", 0});
    columns.append({"interval_mean_force_n", tr("Interval mean force Y (N)"), "interval_mean_force_y_n", 1});
    columns.append({"interval_mean_force_n", tr("Interval mean force Z (N)"), "interval_mean_force_z_n", 2});
    endResetModel();
}

bool AntennaTraceModel::append(const QList<QJsonObject> &samples)
{
    if (samples.isEmpty())
        return true;

    const double missing = std::numeric_limits<double>::quiet_NaN();
    QList<QList<double>> rows;
    rows.reserve(samples.size());
    double previous = values.isEmpty() ? -1.0 : values.constLast().front();
    for (const auto &sample : samples)
    {
        QList<double> row;
        row.reserve(columns.size());
        for (const auto &field : columns)
        {
            auto value = sample.value(field.key);
            if (field.channel >= 0)
                value = value.toArray().at(field.channel);
            row.append(value.toDouble(missing));
        }
        if (!std::isfinite(row[0]) || row[0] < 0 || row[0] <= previous
            || !std::isfinite(row[1]) || !std::isfinite(row[2]))
            return false;
        previous = row.front();
        rows.append(std::move(row));
    }

    beginInsertRows({}, values.size(), values.size() + rows.size() - 1);
    values.append(std::move(rows));
    endInsertRows();
    return true;
}

QByteArray AntennaTraceModel::csvHeader() const
{
    QStringList keys;
    for (const auto &field : columns)
        keys.append(field.csvKey);
    return keys.join(',').toUtf8() + '\n';
}

QByteArray AntennaTraceModel::csvRow(int row) const
{
    QByteArray result;
    bool first = true;
    for (const auto value : values.at(row))
    {
        if (!first)
            result.append(',');
        if (std::isfinite(value))
            result.append(QByteArray::number(value, 'g', 17));
        first = false;
    }
    return result + '\n';
}

int AntennaTraceModel::column(const QString &key, int channel) const
{
    for (int i = 0; i < columns.size(); ++i)
        if (columns.at(i).key == key && columns.at(i).channel == channel)
            return i;
    return -1;
}

double AntennaTraceModel::number(int row, int col) const
{
    return col < 0 ? std::numeric_limits<double>::quiet_NaN() : values.at(row).at(col);
}

int AntennaTraceModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : values.size();
}

int AntennaTraceModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : columns.size();
}

QVariant AntennaTraceModel::data(const QModelIndex &index, int role) const
{
    if (!index.isValid())
        return {};
    if (role == Qt::DisplayRole)
        return formatNumber(number(index.row(), index.column()));
    if (role == Qt::TextAlignmentRole)
        return int(Qt::AlignRight | Qt::AlignVCenter);
    return {};
}

QVariant AntennaTraceModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (role == Qt::DisplayRole && orientation == Qt::Horizontal && section >= 0 && section < columns.size())
        return columns.at(section).label;
    return QAbstractTableModel::headerData(section, orientation, role);
}

AntennaScopeView::AntennaScopeView(const AntennaTraceModel &trace, QWidget *parent)
    : QWidget(parent), trace(trace)
{
    setMinimumHeight(153);
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    connect(&trace, &QAbstractItemModel::rowsInserted, this, &AntennaScopeView::refresh);
    connect(&trace, &QAbstractItemModel::modelReset, this, [this] {
        projection.clear();
        historyUnavailable = false;
        cursor = -1;
        refresh();
    });
}

void AntennaScopeView::setSeries(const QString &newUnit, double newScale, const QList<Series> &value)
{
    unit = newUnit;
    scale = newScale;
    series = value;
    cursor = -1;
    update();
}

void AntennaScopeView::setDuration(double value)
{
    duration = std::isfinite(value) && value > 0 ? value : 1.0;
    update();
}

void AntennaScopeView::setNodalHistory(const QString &path, int nodeCount)
{
    historyPath = path;
    historyNodeCount = std::max(0, nodeCount);
    if (observedNode > historyNodeCount)
        observedNode = 0;
    projection.clear();
    historyUnavailable = false;
    cursor = -1;
    refresh();
}

bool AntennaScopeView::setObservation(int node, const QVector3D &direction)
{
    const double length = std::hypot(double(direction.x()), double(direction.y()), double(direction.z()));
    if (node <= 0 || node > historyNodeCount || !std::isfinite(length) || length == 0)
        return false;

    const std::array<double, 3> normalized{direction.x() / length, direction.y() / length, direction.z() / length};
    if (observedNode == node && observationDirection == normalized)
        return true;
    observationDirection = normalized;
    observedNode = node;
    projection.clear();
    historyUnavailable = false;
    cursor = -1;
    refresh();
    return true;
}

void AntennaScopeView::clearObservation()
{
    observedNode = 0;
    projection.clear();
    historyUnavailable = false;
    cursor = -1;
    update();
}

bool AntennaScopeView::observationMetres(int row, double *open, double *closed) const
{
    if (row < 0 || row >= projection.size())
        return false;
    const auto &value = projection.at(row);
    if (!std::isfinite(value[0]) || !std::isfinite(value[1]))
        return false;
    if (open)
        *open = value[0];
    if (closed)
        *closed = value[1];
    return true;
}

void AntennaScopeView::refresh()
{
    update();
    if (observedNode == 0 || projection.size() >= trace.rowCount() || historyReadPending)
        return;
    if (historyPath.isEmpty())
    {
        historyUnavailable = true;
        return;
    }
    historyReadPending = true;
    QTimer::singleShot(0, this, [this] {
        historyReadPending = false;
        loadNodalHistory();
    });
}

void AntennaScopeView::loadNodalHistory()
{
    if (observedNode == 0 || projection.size() >= trace.rowCount() || historyPath.isEmpty())
        return;

    QFile history(historyPath);
    if (!history.open(QIODevice::ReadOnly))
    {
        historyUnavailable = true;
        update();
        return;
    }

    constexpr qint64 bytesPerNode = 6 * sizeof(quint32);
    constexpr qint64 windowBytes = 8 * 1024 * 1024;
    const qint64 rowBytes = historyNodeCount * bytesPerNode;
    const qint64 nodeOffset = (observedNode - 1) * bytesPerNode;
    const qint64 available = std::min<qint64>(trace.rowCount(), history.size() / rowBytes);
    const qint64 rowsPerWindow = std::max<qint64>(1, windowBytes / rowBytes);
    QElapsedTimer timer;
    timer.start();

    // Map contiguous windows and touch only the two XYZ vectors needed per row.
    // Yield between batches so a large re-projection can share the event loop.
    while (projection.size() < available)
    {
        const qint64 rows = std::min(rowsPerWindow, available - projection.size());
        const qint64 offset = projection.size() * rowBytes + nodeOffset;
        const qint64 bytes = (rows - 1) * rowBytes + bytesPerNode;
        uchar *mapped = history.map(offset, bytes, QFileDevice::MapPrivateOption);
        QByteArray buffer;
        if (!mapped && history.seek(offset))
            buffer = history.read(bytes);
        if (!mapped && buffer.size() != bytes)
        {
            historyUnavailable = true;
            update();
            return;
        }
        const uchar *data = mapped ? mapped : reinterpret_cast<const uchar *>(buffer.constData());
        for (qint64 row = 0; row < rows; ++row)
        {
            std::array<double, 2> values{};
            for (int which = 0; which < 2; ++which)
                for (int axis = 0; axis < 3; ++axis)
                {
                    const auto bits = qFromLittleEndian<quint32>(
                        data + row * rowBytes + (which * 3 + axis) * sizeof(quint32));
                    values[which] += observationDirection[axis] * std::bit_cast<float>(bits);
                }
            projection.append(values);
        }
        if (mapped)
            history.unmap(mapped);
        if (timer.elapsed() >= 12)
            break;
    }
    historyUnavailable = projection.size() >= available && available < trace.rowCount();
    if (projection.size() < available)
        refresh();
    else
        update();
}

QRectF AntennaScopeView::plot() const
{
    return QRectF(rect()).adjusted(66, 23, -17, -46);
}

double AntennaScopeView::lastTime() const
{
    if (trace.rowCount() < 2) return duration;
    const double last = trace.number(trace.rowCount() - 1, 0);
    const double step = gridStep(last / 5);
    return step > 0 ? std::max(last, std::min(duration, step * std::ceil(last / step))) : duration;
}

int AntennaScopeView::sampleCount() const
{
    return observedNode > 0 ? projection.size() : trace.rowCount();
}

void AntennaScopeView::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    const auto colors = canvasColors(*this);
    const auto area = plot();
    const double end = lastTime();
    painter.fillRect(rect(), colors.surface);
    if (area.isEmpty())
        return;
    painter.setRenderHint(QPainter::Antialiasing);

    const bool nodal = observedNode > 0;
    const QList<Series> nodalSeries{{{}, tr("Open loop")}, {{}, tr("Closed loop")}};
    const auto &activeSeries = nodal ? nodalSeries : series;
    QList<int> fields;
    for (const auto &signal : activeSeries)
        fields.append(trace.column(signal.key, signal.channel));
    const auto displayValue = [this, nodal, &fields](int row, int which)
    {
        return nodal ? 1000 * projection.at(row)[which] : trace.number(row, fields.at(which)) * scale;
    };

    const int count = sampleCount();
    double low = 0.0;
    double high = 0.0;
    bool hasValue = false;
    for (int which = 0; which < activeSeries.size(); ++which)
    {
        for (int i = 0; i < count; ++i)
        {
            const double value = displayValue(i, which);
            if (!std::isfinite(value))
                continue;
            low = std::min(low, value);
            high = std::max(high, value);
            hasValue = true;
        }
    }
    if (low == high)
    {
        low -= 1;
        high += 1;
    }
    const double yStep = gridStep(high / 3 - low / 3);
    if (yStep > 0)
    {
        const double roundedLow = std::floor(low / yStep) * yStep;
        const double roundedHigh = std::ceil(high / yStep) * yStep;
        if (std::isfinite(roundedLow) && roundedLow <= low)
            low = roundedLow;
        if (std::isfinite(roundedHigh) && roundedHigh >= high)
            high = roundedHigh;
    }
    const double yMagnitude = std::max(std::abs(low), std::abs(high));
    const double normalizedLow = low / yMagnitude;
    const double normalizedSpan = high / yMagnitude - normalizedLow;
    const auto xAt = [area, end](double time) { return area.left() + area.width() * (time / end); };
    const auto yAt = [area, yMagnitude, normalizedLow, normalizedSpan](double value)
    {
        return area.bottom() - area.height() * ((value / yMagnitude - normalizedLow) / normalizedSpan);
    };
    painter.setPen(colors.ink);
    const QString title = nodal
        ? tr("N%1 displacement along (%2, %3, %4) (mm)").arg(observedNode)
            .arg(formatNumber(observationDirection[0]), formatNumber(observationDirection[1]),
                 formatNumber(observationDirection[2]))
        : unit;
    const int titleWidth = std::max(1, width() - (cursor >= 0 ? 144 : 24));
    painter.drawText(QPointF(12, 15), painter.fontMetrics().elidedText(title, Qt::ElideRight, titleWidth));
    painter.setPen(colors.grid);
    painter.drawRect(area);
    for (const double value : tickValues(low, high, yStep, 3))
    {
        const double y = yAt(value);
        painter.setPen(colors.grid);
        painter.drawLine(QPointF(area.left(), y), QPointF(area.right(), y));
        painter.setPen(colors.muted);
        painter.drawText(QRectF(1, y - 10, area.left() - 9, 20),
                         Qt::AlignRight | Qt::AlignVCenter,
                         formatNumber(value));
    }
    const double xStep = gridStep(end / 5);
    for (const double time : tickValues(0, end, xStep, 5))
    {
        const double x = xAt(time);
        painter.setPen(colors.grid);
        painter.drawLine(QPointF(x, area.top()), QPointF(x, area.bottom()));
        painter.setPen(colors.muted);
        painter.drawText(QRectF(x - 23, area.bottom() + 2, 46, 16), Qt::AlignCenter, formatNumber(time));
    }
    painter.drawText(QRectF(area.right() - 74, height() - 23, 74, 18),
                     Qt::AlignRight | Qt::AlignVCenter, tr("Time (s)"));

    QString status;
    if (nodal && (historyUnavailable || (!hasValue && count > 0)))
        status = tr("Nodal history unavailable");
    else if (nodal && count < trace.rowCount())
        status = tr("Reading nodal history");
    else if (!hasValue)
        status = tr("Waiting for samples");
    if (!status.isEmpty())
        painter.drawText(area.adjusted(4, 4, -4, -4), hasValue ? Qt::AlignTop | Qt::AlignRight : Qt::AlignCenter, status);
    int readout = cursor >= 0 ? cursor : count - 1;
    qreal legendX = 11;
    const qreal legendY = height() - 14;
    for (int j = 0; j < activeSeries.size(); ++j)
    {
        const auto color = colors.series.at(j % colors.series.size());
        const auto style = j == 1 ? Qt::DashLine : j == 2 ? Qt::DotLine : Qt::SolidLine;
        const QPen pen(color, 2, style, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(pen);
        painter.drawLine(QPointF(legendX, legendY), QPointF(legendX + 14, legendY));
        painter.setPen(colors.ink);
        QString label = activeSeries.at(j).label;
        if (readout >= 0)
            label += "  " + formatNumber(displayValue(readout, j));
        painter.drawText(QPointF(legendX + 20, legendY + 4), label);
        legendX += 30 + painter.fontMetrics().horizontalAdvance(label);

        if ((!nodal && fields.at(j) < 0) || count == 0)
            continue;
        painter.save();
        painter.setClipRect(area.adjusted(-1, -1, 1, 1));
        painter.setPen(pen);
        QPainterPath path;
        bool started = false;
        for (int i = 0; i < count; ++i)
        {
            const double value = displayValue(i, j);
            if (!std::isfinite(value))
            {
                started = false;
                continue;
            }
            const QPointF point(xAt(trace.number(i, 0)), yAt(value));
            if (started)
                path.lineTo(point);
            else
            {
                path.moveTo(point);
                started = true;
            }
        }
        painter.drawPath(path);
        if (readout >= 0 && std::isfinite(displayValue(readout, j)))
        {
            const QPointF marker(xAt(trace.number(readout, 0)), yAt(displayValue(readout, j)));
            painter.setPen(QPen(colors.surface, 2));
            painter.setBrush(color);
            painter.drawEllipse(marker, 4, 4);
        }
        painter.restore();
    }
    if (cursor >= 0 && cursor < count)
    {
        const double x = xAt(trace.number(cursor, 0));
        painter.setPen(QPen(colors.muted, 1));
        painter.drawLine(QPointF(x, area.top()), QPointF(x, area.bottom()));
        painter.setPen(colors.ink);
        painter.drawText(QRectF(area.right() - 120, 2, 120, 18), Qt::AlignRight,
                         tr("%1 s").arg(formatNumber(trace.number(cursor, 0))));
    }
}

void AntennaScopeView::mouseMoveEvent(QMouseEvent *event)
{
    const auto area = plot();
    const int count = sampleCount();
    if (count == 0 || !area.contains(event->position()))
    {
        cursor = -1;
        update();
        return;
    }

    const double target = lastTime() * ((event->position().x() - area.left()) / area.width());
    int low = 0;
    int high = count - 1;
    while (low < high)
    {
        const int middle = low + (high - low) / 2;
        if (trace.number(middle, 0) < target)
            low = middle + 1;
        else
            high = middle;
    }
    cursor = low;
    if (low > 0 && std::abs(trace.number(low - 1, 0) - target) < std::abs(trace.number(low, 0) - target))
        --cursor;
    update();
}

void AntennaScopeView::leaveEvent(QEvent *)
{
    cursor = -1;
    update();
}

void AntennaScopeView::keyPressEvent(QKeyEvent *event)
{
    const int count = sampleCount();
    if (count == 0 || (event->key() != Qt::Key_Left && event->key() != Qt::Key_Right))
    {
        QWidget::keyPressEvent(event);
        return;
    }
    cursor = std::clamp(cursor < 0 ? count - 1 : cursor + (event->key() == Qt::Key_Left ? -1 : 1),
                        0, count - 1);
    update();
}
