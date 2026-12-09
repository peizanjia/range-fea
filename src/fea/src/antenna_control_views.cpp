#include "antenna_control_views.h"

#include <QJsonArray>
#include <QLineF>
#include <QMouseEvent>
#include <QMatrix4x4>
#include <QPainter>
#include <QPainterPath>
#include <QToolTip>
#include <QtMath>
#include <algorithm>
#include <cmath>
#include <limits>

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
    setAccessibleName(tr("Antenna geometry"));
    setMinimumHeight(230);
    setMouseTracking(true);
}

bool AntennaGeometryView::load(const QJsonObject &geometry)
{
    if (geometry.value("schema") != QJsonValue("range.coursework-antenna-geometry/v1"))
        return false;

    const auto sourceNodes = geometry.value("nodes").toArray();
    for (const QJsonValue &node : sourceNodes)
    {
        const auto point = node.toArray();
        if (point.size() != 3 || !point[0].isDouble() || !point[1].isDouble() || !point[2].isDouble())
            return false;
        nodes.emplace_back(point[0].toDouble(), point[1].toDouble(), point[2].toDouble());
    }
    if (nodes.isEmpty())
        return false;

    const auto validNode = [this](int node) { return node > 0 && node <= nodes.size(); };
    const auto edges = [this, &geometry, &validNode](const QString &key)
    {
        for (const auto &source : geometry.value(key).toArray())
        {
            const auto row = source.toArray();
            if (row.size() < 3 || !validNode(row[1].toInt()) || !validNode(row[2].toInt()))
                return false;

            const Edge edge{row[1].toInt() - 1, row[2].toInt() - 1};
            if (key == "beams")
                beams.insert(row[0].toInt(), edge);
            else
                cables.append(edge);
        }
        return true;
    };
    if (!edges("beams") || !edges("cables") || beams.isEmpty())
        return false;

    for (const auto &candidate : geometry.value("selectable_beam_ids").toArray())
        if (beams.contains(candidate.toInt()))
            selectableBeams.insert(candidate.toInt());

    fixedNode = geometry.value("fixed_node_id").toInt();
    defaultHammerNode = geometry.value("hammer_node_id").toInt();
    return !selectableBeams.isEmpty() && validNode(fixedNode) && validNode(defaultHammerNode);
}

void AntennaGeometryView::setSelection(const QList<int> &newActuators, const QList<int> &newSensors, int hammer)
{
    actuators = newActuators;
    sensors = newSensors;
    hammerNode = hammer;
    update();
}

void AntennaGeometryView::resetView(bool top)
{
    yaw = top ? 0 : -20;
    tilt = top ? 0 : 31;
    zoom = 1;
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
    for (const auto &node : nodes)
    {
        const auto mapped = rotation.mapVector(node);
        const QPointF point(mapped.x(), -mapped.y());
        lower = {std::min(lower.x(), point.x()), std::min(lower.y(), point.y())};
        upper = {std::max(upper.x(), point.x()), std::max(upper.y(), point.y())};
        points.append(point);
    }
    const auto centre = (lower + upper) / 2;
    const auto span = upper - lower;
    const double scale = zoom * std::min(std::max(1, width() - 70) / std::max(span.x(), 0.001),
                                         std::max(1, height() - 52) / std::max(span.y(), 0.001));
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
        painter.drawText(rect(), Qt::AlignCenter, tr("Antenna geometry unavailable"));
        return;
    }

    const auto points = project();
    auto drawEdge = [&painter, &points](const Edge &edge)
    {
        painter.drawLine(points.at(edge.first), points.at(edge.last));
    };

    painter.setPen(QPen(colors.grid, 0.7));
    for (const Edge &edge : cables)
        drawEdge(edge);
    auto beamInk = colors.muted;
    beamInk.setAlphaF(0.55);
    painter.setPen(QPen(beamInk, 0.8));
    for (const Edge &edge : beams)
        drawEdge(edge);
    if (pick != Pick::Hammer)
    {
        painter.setPen(QPen(colors.muted, 1.2));
        for (const int id : selectableBeams)
            drawEdge(beams.value(id));
    }

    const auto label = [&painter, &colors, this](const QPointF &anchor, const QString &name, int vertical)
    {
        const auto widthText = painter.fontMetrics().horizontalAdvance(name) + 10;
        const qreal x = anchor.x() + 9 + widthText <= width() ? anchor.x() + 9 : anchor.x() - widthText - 9;
        const QRectF box(x, anchor.y() + vertical, widthText, painter.fontMetrics().height() + 5);
        painter.setPen(QPen(colors.grid, 1));
        painter.setBrush(colors.surface);
        painter.drawRoundedRect(box, 3, 3);
        painter.setPen(colors.ink);
        painter.drawText(box, Qt::AlignCenter, name);
    };

    painter.setPen(QPen(colors.series[0], 4, Qt::SolidLine, Qt::RoundCap));
    for (const int id : actuators)
        if (beams.contains(id))
            drawEdge(beams.value(id));
    painter.setPen(QPen(colors.series[1], 2.5, Qt::DashLine, Qt::RoundCap));
    for (const int id : sensors)
        if (beams.contains(id))
            drawEdge(beams.value(id));

    for (const int id : actuators.sliced(0, std::min<qsizetype>(actuators.size(), 4)))
    {
        if (!beams.contains(id))
            continue;
        const auto line = beams.value(id);
        const auto middle = (points.at(line.first) + points.at(line.last)) / 2;
        label(middle, sensors.contains(id) ? tr("Pushrod + sensor E%1").arg(id) : tr("Pushrod E%1").arg(id), 7);
    }
    for (const int id : sensors.sliced(0, std::min<qsizetype>(sensors.size(), 4)))
    {
        if (!beams.contains(id) || actuators.contains(id))
            continue;
        const auto line = beams.value(id);
        label((points.at(line.first) + points.at(line.last)) / 2, tr("Sensor E%1").arg(id), -28);
    }
    if (fixedNode > 0 && fixedNode <= points.size())
    {
        const auto point = points.at(fixedNode - 1);
        painter.setPen(QPen(colors.surface, 2));
        painter.setBrush(colors.muted);
        painter.drawRect(QRectF(point - QPointF(5, 5), QSizeF(10, 10)));
        label(point, tr("Fixed N%1").arg(fixedNode), -25);
    }
    if (hammerNode > 0 && hammerNode <= points.size())
    {
        const auto point = points.at(hammerNode - 1);
        painter.setPen(QPen(colors.surface, 2));
        painter.setBrush(colors.series[2]);
        painter.drawEllipse(point, 6, 6);
        label(point, tr("Load N%1").arg(hammerNode), -25);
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
        if (pick == Pick::Hammer)
        {
            for (int i = 0; i < points.size(); ++i)
            {
                const double distance = QLineF(event->position(), points.at(i)).length();
                if (i + 1 != fixedNode && distance < best)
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
                pick == Pick::Hammer ? tr("Click near an antenna node.")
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
    connect(&trace, &QAbstractItemModel::rowsInserted, this, [this] { update(); });
    connect(&trace, &QAbstractItemModel::modelReset, this, [this] { cursor = -1; update(); });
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

QRectF AntennaScopeView::plot() const
{
    return QRectF(rect()).adjusted(66, 23, -17, -46);
}

double AntennaScopeView::lastTime() const
{
    return trace.rowCount() ? std::max(duration, trace.number(trace.rowCount() - 1, 0)) : duration;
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

    QList<int> fields;
    for (const auto &signal : series)
        fields.append(trace.column(signal.key, signal.channel));

    int count = trace.rowCount();
    double low = 0.0;
    double high = 0.0;
    bool hasValue = false;
    for (const int column : fields)
    {
        if (column < 0)
            continue;
        for (int i = 0; i < count; ++i)
        {
            const double value = trace.number(i, column) * scale;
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
    painter.drawText(QPointF(12, 15), unit);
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

    if (!hasValue)
        painter.drawText(area, Qt::AlignCenter, tr("Waiting for samples"));
    int readout = cursor >= 0 ? cursor : count - 1;
    qreal legendX = 11;
    const qreal legendY = height() - 14;
    for (int j = 0; j < series.size(); ++j)
    {
        const auto color = colors.series.at(j);
        const auto style = j == 1 ? Qt::DashLine : j == 2 ? Qt::DotLine : Qt::SolidLine;
        const QPen pen(color, 2, style, Qt::RoundCap, Qt::RoundJoin);
        painter.setPen(pen);
        painter.drawLine(QPointF(legendX, legendY), QPointF(legendX + 14, legendY));
        painter.setPen(colors.ink);
        const int field = fields.at(j);
        QString label = series.at(j).label;
        if (readout >= 0)
            label += "  " + formatNumber(trace.number(readout, field) * scale);
        painter.drawText(QPointF(legendX + 20, legendY + 4), label);
        legendX += 30 + painter.fontMetrics().horizontalAdvance(label);

        if (field < 0 || count == 0)
            continue;
        painter.save();
        painter.setClipRect(area.adjusted(-1, -1, 1, 1));
        painter.setPen(pen);
        QPainterPath path;
        bool started = false;
        for (int i = 0; i < count; ++i)
        {
            const double value = trace.number(i, field) * scale;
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
        if (readout >= 0 && std::isfinite(trace.number(readout, field) * scale))
        {
            const QPointF marker(xAt(trace.number(readout, 0)), yAt(trace.number(readout, field) * scale));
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
    if (trace.rowCount() == 0 || !area.contains(event->position()))
    {
        cursor = -1;
        update();
        return;
    }

    const double target = lastTime() * ((event->position().x() - area.left()) / area.width());
    int low = 0;
    int high = trace.rowCount() - 1;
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
    const int count = trace.rowCount();
    if (count == 0 || (event->key() != Qt::Key_Left && event->key() != Qt::Key_Right))
    {
        QWidget::keyPressEvent(event);
        return;
    }
    cursor = std::clamp(cursor < 0 ? count - 1 : cursor + (event->key() == Qt::Key_Left ? -1 : 1),
                        0, count - 1);
    update();
}
