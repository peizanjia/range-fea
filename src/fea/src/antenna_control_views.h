#ifndef ANTENNA_CONTROL_VIEWS_H
#define ANTENNA_CONTROL_VIEWS_H

#include <QAbstractTableModel>
#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QPointF>
#include <QRectF>
#include <QSet>
#include <QString>
#include <QVariant>
#include <QVector3D>
#include <QWidget>
#include <array>
#include <functional>

class AntennaGeometryView final : public QWidget
{
public:
    enum class Pick { Actuator, Sensor, Hammer, Observation };

    explicit AntennaGeometryView(QWidget *parent = nullptr);
    bool load(const QJsonObject &geometry);
    const QSet<int> &selectable() const { return selectableBeams; }
    int nodeCount() const { return nodes.size(); }
    int fixedNodeId() const { return fixedNode; }
    int defaultHammerNodeId() const { return defaultHammerNode; }
    void setSelection(const QList<int> &actuators, const QList<int> &sensors, int hammer);
    void setObservationNode(int node);
    void setPick(Pick value) { pick = value; update(); }
    void resetView(bool top);
    void focusSmallArm();
    std::function<void(Pick, int)> onPick;

protected:
    void paintEvent(QPaintEvent *) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    struct Edge { int first; int last; };
    QList<QPointF> project() const;
    QList<QVector3D> nodes;
    QHash<int, Edge> beams;
    QList<Edge> cables;
    QList<Edge> fork;
    QList<Edge> smallArm;
    QSet<int> armNodes;
    QSet<int> attachments;
    int forkJunction = -1;
    QSet<int> selectableBeams;
    QList<int> actuators;
    QList<int> sensors;
    int fixedNode = 0;
    int defaultHammerNode = 0;
    int hammerNode = 0;
    int observationNode = 0;
    Pick pick = Pick::Actuator;
    double yaw = -20;
    double tilt = 50;
    double zoom = 1;
    QPointF dragPosition;
    bool armFocus = false;
    bool dragging = false;
};

class AntennaTraceModel final : public QAbstractTableModel
{
public:
    explicit AntennaTraceModel(QObject *parent = nullptr);
    void reset(const QList<int> &actuators, const QList<int> &sensors);
    bool append(const QList<QJsonObject> &samples);
    QByteArray csvHeader() const;
    QByteArray csvRow(int row) const;
    int column(const QString &key, int channel = -1) const;
    double number(int row, int column) const;
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;

private:
    struct Column { QString key; QString label; QString csvKey; int channel; };
    QList<Column> columns;
    QList<QList<double>> values;
};

class AntennaScopeView final : public QWidget
{
public:
    struct Series { QString key; QString label; int channel = -1; };

    explicit AntennaScopeView(const AntennaTraceModel &trace, QWidget *parent = nullptr);
    void setSeries(const QString &unit, double scale, const QList<Series> &value);
    void setDuration(double duration);
    // Binary rows follow the trace samples in order. Each one-based node has
    // open then closed XYZ IEEE-754 float32 components in little-endian metres.
    void setNodalHistory(const QString &path, int nodeCount);
    bool setObservation(int node, const QVector3D &direction);
    void clearObservation();
    bool observationMetres(int row, double *open, double *closed) const;
    void refresh();

protected:
    void paintEvent(QPaintEvent *) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void leaveEvent(QEvent *) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    QRectF plot() const;
    double lastTime() const;
    int sampleCount() const;
    void loadNodalHistory();
    const AntennaTraceModel &trace;
    QList<Series> series;
    QString unit;
    double scale = 1;
    double duration = 1;
    QString historyPath;
    int historyNodeCount = 0;
    int observedNode = 0;
    std::array<double, 3> observationDirection{};
    QList<std::array<double, 2>> projection;
    bool historyReadPending = false;
    bool historyUnavailable = false;
    int cursor = -1;
};

#endif // ANTENNA_CONTROL_VIEWS_H
