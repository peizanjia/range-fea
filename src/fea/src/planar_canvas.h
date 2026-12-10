#ifndef PLANAR_CANVAS_H
#define PLANAR_CANVAS_H

#include <QPainterPath>
#include <QPixmap>
#include <vector>
#include <QTransform>
#include <QWidget>
#include <QLineF>
#include <QColor>
#include <QList>
#include <QVector>

#include <rml_entity_group.h>

class QAction;
class QLabel;
class QToolBar;
class Model;
class Session;

//! XY editor. Draft contours never mutate the Session; the host accepts Apply.
class PlanarCanvas : public QWidget
{
    Q_OBJECT

public:
    enum class Tool { Select, Polyline, Rectangle, Circle };
    enum class SelectionMode { Automatic, Point, Line, Surface };
    enum class BooleanOperation { Unite, Intersect, Subtract };

    explicit PlanarCanvas(uint modelID, QWidget *parent = nullptr);
    uint getModelID() const { return modelID; }
    bool includesHiddenGroups() const { return revealHidden; }
    QPointF worldToCanvas(const QPointF &point) const;
    QPointF canvasToWorld(const QPointF &point) const;
    QTransform worldTransform() const;
    QRectF canvasRect() const;
    QPainterPath sketchRegion() const;
    std::vector<QRectF> authoredCircleCuts() const;
    void setTool(Tool tool);
    void setSelectionMode(SelectionMode mode);
    void setBooleanOperation(BooleanOperation operation);

public slots:
    void fitModel();
    void setModelID(uint modelID);
    void setAnnotationsVisible(bool visible);
    void refreshModel();
    //! Call after a successful host commit, or to explicitly discard the draft.
    void clearSketch();

signals:
    void sketchCommitted(const QPainterPath &region);
    void entityPicked();
    //! Explicit Create region confirmation for a staged bare mesh target.
    //! Quadratic edges use [first endpoint, second endpoint, midside node].
    void meshTargetPicked(const QList<uint> &nodeIds);

protected:
    void paintEvent(QPaintEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void keyReleaseEvent(QKeyEvent *event) override;

private:
    struct Entity
    {
        REntityGroupType type;
        uint id;
        QPainterPath path;
        QPainterPath outline;
        QVector<QPointF> points;
        QColor color;
    };
    struct Edge
    {
        QList<uint> nodes;
        QPainterPath path;
    };
    struct Contour
    {
        QPainterPath path;
        BooleanOperation operation;
        Tool shape;
    };
    Session *session() const;
    void rebuildGeometry();
    void drawGrid(QPainter &painter);
    void drawModelLayer(QPainter &painter, const Model *model, const QTransform &transform);
    void pick(const QPointF &screenPosition, Qt::KeyboardModifiers modifiers);
    QPointF snap(const QPointF &screenPosition);
    double gridStep() const;
    void finishPolyline();
    void appendContour(const QPainterPath &path);
    void acceptSketchPoint(const QPointF &point, bool closePolyline);
    void enterCoordinates();
    QPainterPath previewPath() const;
    void updateDraftActions();
    void cancelGesture();
    void clearMeshTarget();
    void stageMeshTarget(const QList<uint> &nodes, const QPainterPath &path = QPainterPath());

    uint modelID;
    QToolBar *topBar;
    QToolBar *bottomBar;
    QLabel *coordinateLabel;
    QLabel *hintLabel;
    QAction *applyAction;
    QAction *undoAction;
    QAction *clearAction;
    QAction *createRegionAction = nullptr;
    QAction *coordinatesAction;
    QList<QAction *> toolActions;
    Tool tool = Tool::Select;
    SelectionMode selectionMode = SelectionMode::Automatic;
    BooleanOperation booleanOperation = BooleanOperation::Unite;
    QVector<Entity> entities;
    QVector<Edge> edges;
    QVector<QPair<uint, QPointF>> vertices;
    QVector<Contour> contours;
    QPainterPath combinedRegion;
    QPainterPath meshPath;
    QPixmap modelLayer;
    QTransform modelLayerTransform;
    QRectF modelLayerArea;
    QVector<bool> modelLayerSelection;
    QRectF geometryBounds;
    QVector<QPointF> gesture;
    QList<uint> pendingMeshNodes;
    QPainterPath pendingMeshEdge;
    QVector<QPointF> pendingMeshPoints;
    QPointF cursorWorld;
    QPointF panStart;
    QPointF viewCenter;
    double pixelsPerUnit = 80.0;
    bool meshVisible = true;
    bool snappingEnabled = true;
    bool snapped = false;
    bool panning = false;
    bool spaceHeld = false;
    bool fitted = false;
    bool revealHidden = false;
    bool annotationsVisible = true;
};

#endif // PLANAR_CANVAS_H
