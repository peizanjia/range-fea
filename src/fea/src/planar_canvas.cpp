#include "planar_canvas.h"

#include <QActionGroup>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHash>
#include <QKeyEvent>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPathStroker>
#include <QResizeEvent>
#include <QSet>
#include <QStandardItemModel>
#include <QToolBar>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <limits>

#include "application.h"
#include "planar_annotations.h"
#include "planar_region.h"
#include "session.h"

namespace
{
double distanceSquared(const QPointF &a, const QPointF &b)
{
    const QPointF d = a - b;
    return QPointF::dotProduct(d, d);
}

QPointF nearestOnSegment(const QPointF &p, const QLineF &line)
{
    const QPointF d = line.p2() - line.p1();
    const double lengthSquared = QPointF::dotProduct(d, d);
    if (lengthSquared == 0.0) return line.p1();
    const double t = std::clamp(QPointF::dotProduct(p-line.p1(), d)/lengthSquared, 0.0, 1.0);
    return line.p1() + t*d;
}

QPointF nodePoint(const RModel &model, uint node)
{
    return QPointF(model.getNode(node).getX(), model.getNode(node).getY());
}

struct EdgeKey
{
    uint first, second, middle;
    bool operator==(const EdgeKey &) const = default;
};

size_t qHash(const EdgeKey &key, size_t seed = 0) noexcept
{
    return qHashMulti(seed, key.first, key.second, key.middle);
}

EdgeKey edgeKey(const QList<uint> &nodes)
{
    return {std::min(nodes[0],nodes[1]), std::max(nodes[0],nodes[1]),
            nodes.size()==3 ? nodes[2] : RConstants::eod};
}

QPainterPath edgePath(const RModel &model, const QList<uint> &nodes)
{
    QPainterPath path(nodePoint(model, nodes[0]));
    const QPointF end = nodePoint(model, nodes[1]);
    if (nodes.size() == 3)
    {
        // Lagrange midside nodes are curve points, not Bezier control points.
        const QPointF control = 2.0*nodePoint(model, nodes[2]) - 0.5*(path.currentPosition()+end);
        path.quadTo(control, end);
    }
    else path.lineTo(end);
    return path;
}

QVector<QList<uint>> elementEdges(const RElement &element)
{
    const auto n = [&element](int i) { return element.getNodeId(uint(i)); };
    switch (element.getType())
    {
        case R_ELEMENT_TRI1: return {{n(0),n(1)}, {n(1),n(2)}, {n(2),n(0)}};
        case R_ELEMENT_TRI2: return {{n(0),n(1),n(3)}, {n(1),n(2),n(4)}, {n(2),n(0),n(5)}};
        case R_ELEMENT_QUAD1: return {{n(0),n(1)}, {n(1),n(2)}, {n(2),n(3)}, {n(3),n(0)}};
        case R_ELEMENT_QUAD2: return {{n(0),n(1),n(4)}, {n(1),n(2),n(5)}, {n(2),n(3),n(6)}, {n(3),n(0),n(7)}};
        case R_ELEMENT_TRUSS1: case R_ELEMENT_BEAM1: return {{n(0),n(1)}};
        case R_ELEMENT_TRUSS2: case R_ELEMENT_BEAM2: return {{n(0),n(1),n(2)}};
        default: return {};
    }
}

QPainterPath elementPath(const RModel &model, const RElement &element)
{
    QPainterPath result;
    const auto edges = elementEdges(element);
    for (const auto &nodes : edges) result.connectPath(edgePath(model, nodes));
    if (R_ELEMENT_TYPE_IS_SURFACE(element.getType())) result.closeSubpath();
    return result;
}

QString coordinate(double value)
{
    if (std::abs(value) < 1.0e-12) value = 0.0;
    return QString::number(value, 'g', 6);
}
}

PlanarCanvas::PlanarCanvas(uint modelID, QWidget *parent)
    : QWidget(parent), modelID(modelID), topBar(new QToolBar(this)), bottomBar(new QToolBar(this)),
      coordinateLabel(new QLabel(this)), hintLabel(new QLabel(this))
{
    setObjectName(QStringLiteral("planarCanvas"));
    setMinimumSize(420, 300);
    setFocusPolicy(Qt::StrongFocus);
    setMouseTracking(true);
    setAutoFillBackground(false);
    topBar->setObjectName(QStringLiteral("planarTools"));
    bottomBar->setObjectName(QStringLiteral("planarStatus"));
    for (QToolBar *bar : {topBar, bottomBar})
    {
        bar->setMovable(false);
        bar->setFloatable(false);
        bar->setIconSize(QSize(16,16));
    }
    auto *tools = new QActionGroup(this);
    const QStringList labels = {tr("Select"), tr("Polyline"), tr("Rectangle"), tr("Circle")};
    const QStringList names = {QStringLiteral("planarSelect"), QStringLiteral("planarPolyline"),
                               QStringLiteral("planarRectangle"), QStringLiteral("planarCircle")};
    for (int i=0; i<labels.size(); ++i)
    {
        QAction *action = topBar->addAction(labels[i]);
        action->setObjectName(names[i]);
        action->setCheckable(true);
        tools->addAction(action);
        toolActions.append(action);
        connect(action, &QAction::triggered, this, [this,i] { setTool(Tool(i)); });
    }
    toolActions[0]->setChecked(true);
    topBar->addSeparator();
    auto *selection = new QComboBox(topBar);
    selection->setObjectName(QStringLiteral("planarSelectionMode"));
    selection->addItems({tr("Auto pick"),tr("Points"),tr("Lines"),tr("Surfaces")});
    selection->setToolTip(tr("Select whole entity groups; Ctrl-click toggles selection. Bare mesh nodes / edges are highlighted first; Create region confirms a new assignable region."));
    topBar->addWidget(selection);
    connect(selection, &QComboBox::currentIndexChanged, this, [this](int i) { selectionMode=SelectionMode(i); clearMeshTarget(); update(); });
    createRegionAction=topBar->addAction(tr("Create point region"));
    createRegionAction->setObjectName(QStringLiteral("planarCreateRegion"));
    createRegionAction->setEnabled(false);
    createRegionAction->setToolTip(tr("Create an assignable point or edge region from the highlighted mesh target. This changes the model and can be undone."));
    connect(createRegionAction,&QAction::triggered,this,[this]
    {
        const QList<uint> nodes=pendingMeshNodes;
        if (!nodes.isEmpty()) emit meshTargetPicked(nodes);
    });
    auto *operation = new QComboBox(topBar);
    operation->setObjectName(QStringLiteral("planarBooleanOperation"));
    operation->addItems({tr("Union"),tr("Intersect"),tr("Subtract")});
    operation->setToolTip(tr("Operation for the next contour (the new contour is the cutting tool)"));
    topBar->addWidget(operation);
    connect(operation, &QComboBox::currentIndexChanged, this, [this](int i) { booleanOperation=BooleanOperation(i); });

    coordinatesAction = topBar->addAction(tr("Coordinates…"));
    coordinatesAction->setObjectName(QStringLiteral("planarCoordinates"));
    coordinatesAction->setToolTip(tr("Enter exact sketch coordinates or a circle radius, in meters."));
    connect(coordinatesAction,&QAction::triggered,this,&PlanarCanvas::enterCoordinates);

    QAction *fit = bottomBar->addAction(tr("Fit"));
    fit->setObjectName(QStringLiteral("planarFit"));
    connect(fit, &QAction::triggered, this, &PlanarCanvas::fitModel);
    QAction *mesh = bottomBar->addAction(tr("Mesh"));
    mesh->setObjectName(QStringLiteral("planarMesh"));
    mesh->setCheckable(true); mesh->setChecked(true);
    connect(mesh, &QAction::toggled, this, [this](bool value) { meshVisible=value; modelLayer=QPixmap(); update(); });
    QAction *hidden = bottomBar->addAction(tr("Show hidden"));
    hidden->setObjectName(QStringLiteral("planarShowHidden"));
    hidden->setToolTip(tr("Display and pick hidden entities in this canvas only. This overrides the tree visibility here without changing the model or saved file."));
    hidden->setCheckable(true);
    if (auto *s=session(); s && modelID<s->getNModels())
    {
        const auto &model=s->getModel(modelID);
        revealHidden=model.getNPoints()+model.getNLines()+model.getNSurfaces()>0 &&
            model.getVisibleEntityIDs(modelID).isEmpty();
    }
    hidden->setChecked(revealHidden);
    connect(hidden, &QAction::toggled, this, [this](bool value) { revealHidden=value; refreshModel(); });
    QAction *snapAction = bottomBar->addAction(tr("Snap"));
    snapAction->setObjectName(QStringLiteral("planarSnap"));
    snapAction->setCheckable(true); snapAction->setChecked(true);
    connect(snapAction, &QAction::toggled, this, [this](bool value) { snappingEnabled=value; update(); });
    undoAction = bottomBar->addAction(tr("Undo contour"));
    undoAction->setObjectName(QStringLiteral("planarUndoContour"));
    connect(undoAction, &QAction::triggered, this, [this]
    {
        if (!contours.isEmpty()) contours.removeLast();
        combinedRegion = sketchRegion();
        updateDraftActions(); update();
    });
    clearAction = bottomBar->addAction(tr("Discard"));
    clearAction->setObjectName(QStringLiteral("planarDiscard"));
    connect(clearAction, &QAction::triggered, this, &PlanarCanvas::clearSketch);
    applyAction = bottomBar->addAction(tr("Apply"));
    applyAction->setObjectName(QStringLiteral("planarApply"));
    applyAction->setToolTip(tr("Generate the final filled region with the default three-node triangle mesh (TRI1). For element size and family, use Mesh → Generate 2D mesh…"));
    connect(applyAction, &QAction::triggered, this, [this]
    {
        // A synchronous host may clear the draft; later signal observers must
        // still receive the region that was actually submitted.
        const QPainterPath submitted=combinedRegion;
        if (!submitted.isEmpty()) emit sketchCommitted(submitted);
    });
    bottomBar->addSeparator();
    bottomBar->addWidget(coordinateLabel);
    bottomBar->addWidget(hintLabel);
    hintLabel->setMargin(5);
    setTool(Tool::Select);
    updateDraftActions();

    if (auto *s = session())
    {
        connect(s, &Session::modelChanged, this, [this](uint id) { if (id==this->modelID) refreshModel(); });
        connect(s, &Session::documentRevisionChanged, this, [this](const QString &documentId, quint64)
        {
            auto *s=session();
            if (s && this->modelID<s->getNModels() && s->modelCommandStamp(this->modelID).first==documentId)
            { clearMeshTarget(); update(); }
        });
        connect(s, &Session::modelSelectionChanged, this, [this](uint id) { if (id==this->modelID) update(); });
        connect(s, &Session::entitySelectionChanged, this, [this](uint id, REntityGroupType, uint, bool) { if (id==this->modelID) update(); });
        connect(s, &Session::modelVisibilityChanged, this, [this](uint id) { if (id==this->modelID) refreshModel(); });
        connect(s, &Session::displayPropertiesChanged, this, [this, s](uint id, REntityGroupType type, uint entityId) {
            if (id != this->modelID || id >= s->getNModels()) return;
            // Colours can change without changing the paths or snap geometry.
            // Result scale/legend edits notify each affected entity in one event.
            const auto &model = s->getModel(id);
            bool changed = false;
            for (auto &entity : entities)
            {
                if (type != R_ENTITY_GROUP_NONE && (entity.type != type || entity.id != entityId)) continue;
                const uint groupId = model.getElementGroupID(entity.type, entity.id);
                if (groupId == RConstants::eod) continue;
                int r, g, b, a;
                model.getElementGroupPtr(groupId)->getData().getColor(r, g, b, a);
                const QColor color(r, g, b, a);
                if (entity.color == color) continue;
                entity.color = color;
                changed = true;
            }
            if (changed) { modelLayer=QPixmap(); update(); }
        });
        const auto updateAnnotations = [this](uint id, REntityGroupType, uint) {
            if (id==this->modelID && annotationsVisible) { modelLayer=QPixmap(); update(); }
        };
        connect(s, &Session::boundaryConditionChanged, this, updateAnnotations);
        connect(s, &Session::initialConditionChanged, this, updateAnnotations);
        connect(s, &Session::environmentConditionChanged, this, updateAnnotations);
        connect(s, &Session::materialChanged, this, updateAnnotations);
        const QString documentIdentity=s->modelCommandStamp(this->modelID).first;
        connect(s, &Session::modelRemoved, this, [this,documentIdentity](uint)
        {
            // The window manager can reindex this canvas before our slot runs.
            // Resolve the original document rather than comparing mutable IDs.
            auto *s=session(); if (!s) return;
            const uint current=s->findModelByCommandIdentity(documentIdentity);
            this->modelID=current<s->getNModels() ? current : std::numeric_limits<uint>::max();
            refreshModel();
        });
    }
    refreshModel();
}

Session *PlanarCanvas::session() const
{
    return Application::instance() ? Application::instance()->getSession() : nullptr;
}

QRectF PlanarCanvas::canvasRect() const
{
    return QRectF(0, topBar->height(), width(), std::max(1,height()-topBar->height()-bottomBar->height()));
}

QTransform PlanarCanvas::worldTransform() const
{
    const QPointF center = canvasRect().center();
    return QTransform(pixelsPerUnit, 0, 0, -pixelsPerUnit,
                      center.x()-pixelsPerUnit*viewCenter.x(), center.y()+pixelsPerUnit*viewCenter.y());
}

QPointF PlanarCanvas::worldToCanvas(const QPointF &point) const { return worldTransform().map(point); }
QPointF PlanarCanvas::canvasToWorld(const QPointF &point) const { return worldTransform().inverted().map(point); }

void PlanarCanvas::setTool(Tool value)
{
    tool=value;
    toolActions[int(tool)]->setChecked(true);
    coordinatesAction->setVisible(tool!=Tool::Select);
    cancelGesture();
    hintLabel->setText(tool==Tool::Select ? tr("XY · m | Wheel: zoom · middle drag: pan") :
                       tool==Tool::Polyline ? tr("Click vertices; click first / Enter to close · Esc: cancel") :
                       tool==Tool::Circle ? tr("Click center, then radius · Esc: cancel") :
                                          tr("Click opposite corners · Esc: cancel"));
    setCursor(tool==Tool::Select ? Qt::ArrowCursor : Qt::CrossCursor);
}

void PlanarCanvas::setSelectionMode(SelectionMode value)
{
    selectionMode=value;
    findChild<QComboBox *>(QStringLiteral("planarSelectionMode"))->setCurrentIndex(int(value));
}

void PlanarCanvas::setBooleanOperation(BooleanOperation value)
{
    if (contours.isEmpty()) value=BooleanOperation::Unite;
    booleanOperation=value;
    findChild<QComboBox *>(QStringLiteral("planarBooleanOperation"))->setCurrentIndex(int(value));
}

void PlanarCanvas::refreshModel()
{
    clearMeshTarget();
    rebuildGeometry();
    if (!fitted) fitModel();
    update();
}

void PlanarCanvas::setModelID(uint value)
{
    if (modelID==value) return;
    modelID=value;
    refreshModel();
}

void PlanarCanvas::setAnnotationsVisible(bool visible)
{
    if (annotationsVisible==visible) return;
    annotationsVisible=visible; modelLayer=QPixmap(); update();
}

void PlanarCanvas::rebuildGeometry()
{
    entities.clear(); edges.clear(); vertices.clear(); meshPath=QPainterPath(); modelLayer=QPixmap();
    geometryBounds=QRectF();
    auto *s=session();
    if (!s || modelID>=s->getNModels()) return;
    const Model &model=s->getModel(modelID);
    QSet<uint> visibleNodes;
    QSet<uint> visibleElements;
    const auto displayedEntities=revealHidden ? s->getAllEntityIDs(modelID) : model.getVisibleEntityIDs(modelID);
    for (const auto &id : displayedEntities)
    {
        if (id.getMid()!=modelID || !(id.getType() & (R_ENTITY_GROUP_POINT|R_ENTITY_GROUP_LINE|R_ENTITY_GROUP_SURFACE))) continue;
        const auto *group=model.getElementGroupPtr(model.getElementGroupID(id.getType(),id.getEid()));
        if (!group) continue;
        Entity entity; entity.type=id.getType(); entity.id=id.getEid();
        QHash<EdgeKey,QPair<int,QList<uint>>> boundaryEdges;
        int r,g,b,a; group->getData().getColor(r,g,b,a); entity.color=QColor(r,g,b,a);
        entity.path.setFillRule(Qt::WindingFill);
        for (uint i=0; i<group->size(); ++i)
        {
            const uint elementId=group->get(i);
            if (elementId>=model.getNElements()) continue;
            const auto &element=model.getElement(elementId);
            bool valid=true;
            for (uint n=0;n<element.size();++n) if (element.getNodeId(n)>=model.getNNodes()) valid=false;
            if (!valid) continue;
            visibleElements.insert(elementId);
            for (uint n=0;n<element.size();++n)
            {
                visibleNodes.insert(element.getNodeId(n));
                if (id.getType()==R_ENTITY_GROUP_POINT) entity.points.append(nodePoint(model,element.getNodeId(n)));
            }
            entity.path.addPath(elementPath(model,element));
            if (entity.type==R_ENTITY_GROUP_SURFACE)
                for (const auto &nodes : elementEdges(element))
                {
                    auto &edge=boundaryEdges[edgeKey(nodes)];
                    ++edge.first;
                    if (edge.first==1) edge.second=nodes;
                }
        }
        // Draw only exterior group edges when Mesh is off, retaining exact curves.
        for (auto edge=boundaryEdges.cbegin();edge!=boundaryEdges.cend();++edge)
            if (edge.value().first==1) entity.outline.addPath(edgePath(model,edge.value().second));
        entities.append(entity);
    }
    // Models with no entity groups can still display their genuine mesh.
    if (model.getNPoints()+model.getNLines()+model.getNSurfaces()==0)
    {
        for (uint i=0;i<model.getNElements();++i) visibleElements.insert(i);
        for (uint i=0;i<model.getNNodes();++i) visibleNodes.insert(i);
    }
    QSet<EdgeKey> seenEdges;
    for (uint elementId : visibleElements)
    {
        const auto &element=model.getElement(elementId);
        bool valid=true;
        for (uint i=0;i<element.size();++i) if (element.getNodeId(i)>=model.getNNodes()) valid=false;
        if (!valid) continue;
        for (const auto &nodes : elementEdges(element))
        {
            const EdgeKey key=edgeKey(nodes);
            if (seenEdges.contains(key)) continue;
            seenEdges.insert(key);
            const QPainterPath path=edgePath(model,nodes);
            edges.append({nodes,path}); meshPath.addPath(path);
        }
    }
    bool first=true;
    for (uint node : visibleNodes)
    {
        if (node>=model.getNNodes()) continue;
        const QPointF p=nodePoint(model,node);
        if (!std::isfinite(p.x()) || !std::isfinite(p.y())) continue;
        vertices.append(qMakePair(node,p));
        if (first) { geometryBounds=QRectF(p,p); first=false; }
        else geometryBounds=QRectF(QPointF(std::min(geometryBounds.left(),p.x()),std::min(geometryBounds.top(),p.y())),
                                  QPointF(std::max(geometryBounds.right(),p.x()),std::max(geometryBounds.bottom(),p.y())));
    }
    if (!meshPath.isEmpty()) geometryBounds=geometryBounds.united(meshPath.boundingRect());
}

void PlanarCanvas::fitModel()
{
    QRectF bounds=geometryBounds;
    if (!combinedRegion.isEmpty()) bounds=vertices.isEmpty() ? combinedRegion.boundingRect() : bounds.united(combinedRegion.boundingRect());
    if (vertices.isEmpty() && combinedRegion.isEmpty()) bounds=QRectF(-1,-1,2,2);
    const double span=std::max({bounds.width(),bounds.height(),1.0e-9});
    const double w=std::max(bounds.width(),span*0.1), h=std::max(bounds.height(),span*0.1);
    pixelsPerUnit=std::clamp(std::min(std::max(40.0,canvasRect().width()-100)/w,
                                    std::max(40.0,canvasRect().height()-90)/h),1.0e-9,1.0e12);
    viewCenter=bounds.center(); fitted=true; update();
}

double PlanarCanvas::gridStep() const
{
    const double raw=75.0/pixelsPerUnit;
    const double magnitude=std::pow(10.0,std::floor(std::log10(raw)));
    const double fraction=raw/magnitude;
    return (fraction<2 ? 1 : fraction<5 ? 2 : 5)*magnitude;
}

void PlanarCanvas::drawGrid(QPainter &painter)
{
    const QRectF area=canvasRect();
    const QPointF topLeft=canvasToWorld(area.topLeft()), bottomRight=canvasToWorld(area.bottomRight());
    const double step=gridStep();
    painter.save(); painter.setClipRect(area); painter.setFont(QFont(font().family(),9));
    painter.setPen(QColor(225,232,240));
    const double firstX=std::ceil(topLeft.x()/step)*step;
    for (int i=0;i<200;++i)
    {
        const double x=firstX+i*step; if (x>bottomRight.x()) break;
        const double sx=worldToCanvas(QPointF(x,0)).x();
        painter.setPen(QColor(225,232,240)); painter.drawLine(QPointF(sx,area.top()),QPointF(sx,area.bottom()));
        painter.setPen(QColor(100,116,135)); painter.drawText(QPointF(sx+3,area.bottom()-6),coordinate(x));
    }
    const double firstY=std::ceil(bottomRight.y()/step)*step;
    for (int i=0;i<200;++i)
    {
        const double y=firstY+i*step; if (y>topLeft.y()) break;
        const double sy=worldToCanvas(QPointF(0,y)).y();
        painter.setPen(QColor(225,232,240)); painter.drawLine(QPointF(area.left(),sy),QPointF(area.right(),sy));
        painter.setPen(QColor(100,116,135)); painter.drawText(QPointF(area.left()+5,sy-3),coordinate(y));
    }
    const QPointF origin=worldToCanvas(QPointF());
    painter.setPen(QPen(QColor(130,149,170),1.3));
    painter.drawLine(QPointF(area.left(),origin.y()),QPointF(area.right(),origin.y()));
    painter.drawLine(QPointF(origin.x(),area.top()),QPointF(origin.x(),area.bottom()));
    painter.setPen(QColor(65,84,105));
    painter.drawText(QPointF(area.right()-42,std::clamp(origin.y()-7,area.top()+15,area.bottom()-25)),tr("X / m"));
    painter.drawText(QPointF(std::clamp(origin.x()+7,area.left()+4,area.right()-48),area.top()+17),tr("Y / m"));
    painter.restore();
}

void PlanarCanvas::drawModelLayer(QPainter &painter, const Model *model, const QTransform &transform)
{
    for (const Entity &entity : entities)
    {
        const bool selected=model && model->getSelected(entity.type,entity.id);
        const QColor outline=selected ? QColor(234,140,24) : QColor(47,92,132);
        if (entity.type==R_ENTITY_GROUP_SURFACE)
        {
            QColor fill=selected ? QColor(255,212,131,155) : entity.color;
            fill.setAlpha(selected ? 155 : 85);
            painter.setBrush(fill); painter.setPen(Qt::NoPen);
            painter.drawPath(transform.map(entity.path));
            painter.setBrush(Qt::NoBrush); painter.setPen(QPen(outline,selected ? 2.5 : 1.1));
            painter.drawPath(transform.map(entity.outline));
        }
    }
    if (meshVisible)
    {
        painter.setBrush(Qt::NoBrush); painter.setPen(QPen(QColor(72,111,143,155),0.8));
        painter.drawPath(transform.map(meshPath));
    }
    for (const Entity &entity : entities)
    {
        const bool selected=model && model->getSelected(entity.type,entity.id);
        painter.setPen(QPen(selected ? QColor(234,140,24) : QColor(42,87,125),selected ? 3.5 : 2.0));
        painter.setBrush(selected ? QColor(255,179,56) : QColor(57,117,162));
        if (entity.type==R_ENTITY_GROUP_LINE) { painter.setBrush(Qt::NoBrush); painter.drawPath(transform.map(entity.path)); }
        if (entity.type==R_ENTITY_GROUP_POINT)
            for (const auto &point : entity.points) painter.drawEllipse(transform.map(point),selected ? 5.5 : 4.0,selected ? 5.5 : 4.0);
    }
    // Show real nodes, including the midside nodes of quadratic triangles.
    if (meshVisible && vertices.size()<5000)
    {
        painter.setPen(Qt::NoPen); painter.setBrush(QColor(45,92,131));
        for (const auto &vertex : vertices) painter.drawEllipse(transform.map(vertex.second),2,2);
    }
    if (model && annotationsVisible) PlanarAnnotations::paint(painter,*model,transform,revealHidden);
}

void PlanarCanvas::paintEvent(QPaintEvent *)
{
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    const QTransform transform=worldTransform();
    const auto *s=session();
    const Model *model=s && modelID<s->getNModels() ? &s->getModel(modelID) : nullptr;
    const QColor background(249,251,254);
    painter.fillRect(rect(),background);
    drawGrid(painter);
    const QRectF area=canvasRect();
    painter.setClipRect(area);
    if (vertices.size() >= 5000)
    {
        // Cursor and sketch previews can repaint without rerasterizing the
        // fixed mesh, including high-order edges and boundary annotations.
        QVector<bool> selected;
        selected.reserve(entities.size());
        for (const Entity &entity : entities)
            selected.append(model && model->getSelected(entity.type,entity.id));
        const qreal dpr=devicePixelRatioF();
        const QSize rasterSize=size()*dpr;
        if (modelLayer.size()!=rasterSize || modelLayer.devicePixelRatio()!=dpr
            || modelLayerArea!=area || modelLayerTransform!=transform || modelLayerSelection!=selected)
        {
            modelLayer=QPixmap(rasterSize);
            modelLayer.setDevicePixelRatio(dpr);
            modelLayer.fill(Qt::transparent);
            QPainter raster(&modelLayer);
            raster.setFont(font());
            raster.setRenderHint(QPainter::Antialiasing);
            raster.setClipRect(area);
            drawModelLayer(raster,model,transform);
            modelLayerArea=area;
            modelLayerTransform=transform;
            modelLayerSelection=std::move(selected);
        }
        painter.drawPixmap(QPointF(0,0),modelLayer);
    }
    else
    {
        drawModelLayer(painter,model,transform);
    }
    for (const Contour &contour : contours)
    {
        painter.setBrush(Qt::NoBrush); painter.setPen(QPen(QColor(117,128,145,150),1,Qt::DashLine));
        painter.drawPath(transform.map(contour.path));
    }
    painter.setPen(QPen(QColor(24,138,116),2)); painter.setBrush(QColor(41,184,155,70));
    painter.drawPath(transform.map(combinedRegion));
    painter.setPen(QPen(QColor(17,133,126),1.5,Qt::DashLine)); painter.setBrush(QColor(41,184,155,35));
    painter.drawPath(transform.map(previewPath()));
    if (!pendingMeshNodes.isEmpty())
    {
        painter.setPen(QPen(QColor(226,126,20),4)); painter.setBrush(QColor(255,198,101,150));
        painter.drawPath(transform.map(pendingMeshEdge));
        for (const QPointF &point : pendingMeshPoints) painter.drawEllipse(transform.map(point),6,6);
    }
    if (tool!=Tool::Select || !contours.isEmpty() || !pendingMeshNodes.isEmpty())
    {
        const QRectF note=canvasRect().adjusted(10,0,-10,-22);
        const QRectF textArea(note.left(),note.bottom()-37,note.width(),37);
        painter.fillRect(textArea,QColor(249,251,254,230));
        painter.setPen(QColor(41,94,100));
        painter.drawText(textArea,Qt::AlignLeft|Qt::AlignVCenter|Qt::TextWordWrap,
                         !pendingMeshNodes.isEmpty() ? tr("Mesh target highlighted. Click Create point / edge region to create an assignable region (Undo available). Esc cancels.") :
                         contours.isEmpty() ? tr("Draft only: draw a base, then cutting contours, then Apply. Existing model faces are not a draft base.") :
                         tr("Draft: %1 contours. Add Union / Intersect / Subtract tools before Apply commits the filled region.").arg(contours.size()));
    }
    if (tool!=Tool::Select && underMouse())
    {
        const QPointF p=transform.map(cursorWorld);
        painter.setBrush(Qt::NoBrush); painter.setPen(QPen(snapped ? QColor(221,126,23) : QColor(17,133,126),1.5));
        painter.drawLine(p+QPointF(-6,0),p+QPointF(6,0)); painter.drawLine(p+QPointF(0,-6),p+QPointF(0,6));
        if (snapped) painter.drawRect(QRectF(p-QPointF(4,4),QSizeF(8,8)));
    }
}

void PlanarCanvas::resizeEvent(QResizeEvent *event)
{
    const int top=topBar->sizeHint().height(), bottom=bottomBar->sizeHint().height();
    topBar->setGeometry(0,0,width(),top);
    bottomBar->setGeometry(0,height()-bottom,width(),bottom);
    QWidget::resizeEvent(event);
    if (!isVisible() || event->oldSize().isEmpty()) fitModel();
}

void PlanarCanvas::pick(const QPointF &position, Qt::KeyboardModifiers modifiers)
{
    auto *s=session(); if (!s || modelID>=s->getNModels()) return;
    clearMeshTarget();
    const bool toggle=modifiers.testFlag(Qt::ControlModifier);
    const QPointF world=canvasToWorld(position);
    const double tolerance=8.0/pixelsPerUnit;
    const Entity *hit=nullptr;
    const REntityGroupType types[]={R_ENTITY_GROUP_POINT,R_ENTITY_GROUP_LINE,R_ENTITY_GROUP_SURFACE};
    for (auto type : types)
    {
        if ((selectionMode==SelectionMode::Point && type!=R_ENTITY_GROUP_POINT) ||
            (selectionMode==SelectionMode::Line && type!=R_ENTITY_GROUP_LINE) ||
            (selectionMode==SelectionMode::Surface && type!=R_ENTITY_GROUP_SURFACE)) continue;
        double best=std::numeric_limits<double>::max();
        for (const auto &entity : entities)
        {
            if (entity.type!=type) continue;
            if (type==R_ENTITY_GROUP_POINT)
            {
                for (const auto &point : entity.points)
                {
                    const double distance=distanceSquared(world,point);
                    if (distance<=tolerance*tolerance && distance<best) { best=distance; hit=&entity; }
                }
            }
            else if (type==R_ENTITY_GROUP_LINE)
            {
                if (!entity.path.boundingRect().adjusted(-tolerance,-tolerance,tolerance,tolerance).contains(world)) continue;
                QPainterPathStroker stroker; stroker.setWidth(2*tolerance);
                if (stroker.createStroke(entity.path).contains(world)) { hit=&entity; break; }
            }
            else if (entity.path.contains(world)) { hit=&entity; break; }
        }
        if (hit) break;
    }
    if (!hit && selectionMode==SelectionMode::Point)
    {
        double best=tolerance*tolerance; QList<uint> nodes;
        for (const auto &vertex : vertices)
            if (distanceSquared(vertex.second,world)<=best) { best=distanceSquared(vertex.second,world); nodes={vertex.first}; }
        if (!nodes.isEmpty()) { stageMeshTarget(nodes); return; }
    }
    if (!hit && selectionMode==SelectionMode::Line)
    {
        QPainterPathStroker stroker; stroker.setWidth(2*tolerance);
        for (const auto &edge : edges)
            if (edge.path.boundingRect().adjusted(-tolerance,-tolerance,tolerance,tolerance).contains(world) && stroker.createStroke(edge.path).contains(world))
            {
                stageMeshTarget(edge.nodes,edge.path); return;
            }
    }
    const bool found=hit!=nullptr;
    const REntityGroupType hitType=found ? hit->type : R_ENTITY_GROUP_NONE;
    const uint hitId=found ? hit->id : 0;
    const bool selected=found && s->getModel(modelID).getSelected(hitType,hitId);
    // Assignment widgets act on Session selection. Ordinary entity picking
    // must never leave another document as an accidental assignment target.
    for (uint other : s->getSelectedModelIDs())
        if (other!=modelID) s->setModelSelected(other,false);
    if (!toggle)
        for (const auto &id : s->getSelectedEntityIDs())
            if (id.getMid()==modelID && (!found || id.getType()!=hitType || id.getEid()!=hitId))
                s->setEntitySelected(modelID,id.getType(),id.getEid(),false,false);
    if (found) s->setEntitySelected(modelID,hitType,hitId,toggle ? !selected : true,false);
    s->setModelSelectionChanged(modelID);
    emit entityPicked(); update();
}

QPointF PlanarCanvas::snap(const QPointF &position)
{
    const QPointF world=canvasToWorld(position);
    snapped=false;
    if (!snappingEnabled) return world;
    const double tolerance=9.0/pixelsPerUnit;
    double best=tolerance*tolerance;
    QPointF result=world;
    auto candidate=[&](const QPointF &point)
    {
        const double distance=distanceSquared(world,point);
        if (distance<=best) { best=distance; result=point; snapped=true; }
    };
    // Prefer exact vertices/intersections over a projection or the coordinate grid.
    const double step=gridStep();
    candidate(QPointF(std::round(world.x()/step)*step,std::round(world.y()/step)*step));
    candidate(QPointF(0,world.y())); candidate(QPointF(world.x(),0));
    QVector<QLineF> nearby;
    QVector<QPointF> draftVertices;
    auto segmentCandidate=[&](const QLineF &segment)
    {
        if (!QRectF(segment.p1(),segment.p2()).normalized().adjusted(-tolerance,-tolerance,tolerance,tolerance).contains(world)) return;
        nearby.append(segment); candidate(nearestOnSegment(world,segment));
    };
    if (const auto *s=session(); s && modelID<s->getNModels())
    {
        const auto &model=s->getModel(modelID);
        for (const Edge &edge : edges)
        {
            if (!edge.path.boundingRect().adjusted(-tolerance,-tolerance,tolerance,tolerance).contains(world)) continue;
            const QPointF start=nodePoint(model,edge.nodes[0]), end=nodePoint(model,edge.nodes[1]);
            if (edge.nodes.size()==2)
            {
                segmentCandidate(QLineF(start,end));
                continue;
            }
            const QPointF control=2.0*nodePoint(model,edge.nodes[2])-0.5*(start+end);
            QPointF previous=start;
            // Keep the previous tessellation and exact midside sample.
            for (int i=1; i<=16; ++i)
            {
                const double t=double(i)/16;
                const QPointF next=(1-t)*(1-t)*start+2*t*(1-t)*control+t*t*end;
                segmentCandidate(QLineF(previous,next));
                previous=next;
            }
        }
    }
    for (const auto &contour : contours)
        for (const auto &polygon : contour.path.toSubpathPolygons(worldTransform()))
        {
            for (int i=1;i<polygon.size();++i)
                segmentCandidate(QLineF(canvasToWorld(polygon[i-1]),canvasToWorld(polygon[i])));
            // Only original path vertices have vertex priority; flattened circle
            // samples are projections on its outline, rather than sketch vertices.
        }
    for (const auto &contour : contours)
    {
        if (contour.shape==Tool::Circle || contour.shape==Tool::Rectangle)
            draftVertices.append(contour.path.boundingRect().center());
        for (int i=0;i<contour.path.elementCount();++i)
        {
            const auto element=contour.path.elementAt(i);
            if (element.isMoveTo() || element.isLineTo()) draftVertices.append(QPointF(element.x,element.y));
        }
    }
    const QRectF visibleWorld=worldTransform().inverted().mapRect(canvasRect());
    segmentCandidate(QLineF(QPointF(0,visibleWorld.top()),QPointF(0,visibleWorld.bottom())));
    segmentCandidate(QLineF(QPointF(visibleWorld.left(),0),QPointF(visibleWorld.right(),0)));
    // Limit dense-mesh intersection work; individual edges and vertices still snap.
    double intersectionBest=tolerance*tolerance;
    if (nearby.size()<160)
        for (int i=0;i<nearby.size();++i)
            for (int j=i+1;j<nearby.size();++j)
            {
                // Tessellation joints along one curved edge are projections,
                // not geometric crossings. Genuine vertices snap separately.
                if (nearby[i].p1()==nearby[j].p1() || nearby[i].p1()==nearby[j].p2() ||
                    nearby[i].p2()==nearby[j].p1() || nearby[i].p2()==nearby[j].p2()) continue;
                QPointF intersection;
                if (nearby[i].intersects(nearby[j],&intersection)==QLineF::BoundedIntersection &&
                    distanceSquared(world,intersection)<=intersectionBest)
                {
                    intersectionBest=distanceSquared(world,intersection);
                    result=intersection; snapped=true;
                }
            }
    // Vertex priority within the same small screen tolerance.
    double vertexBest=tolerance*tolerance;
    auto vertexCandidate=[&](const QPointF &point)
    {
        const double distance=distanceSquared(world,point);
        if (distance<=vertexBest) { vertexBest=distance; result=point; snapped=true; }
    };
    for (const auto &vertex : vertices) vertexCandidate(vertex.second);
    for (const auto &point : draftVertices) vertexCandidate(point);
    for (const auto &point : gesture) vertexCandidate(point);
    return result;
}

void PlanarCanvas::mousePressEvent(QMouseEvent *event)
{
    if (!canvasRect().contains(event->position())) return;
    setFocus(Qt::MouseFocusReason);
    if (event->button()==Qt::MiddleButton || (event->button()==Qt::LeftButton && spaceHeld))
    { panning=true; panStart=event->position(); setCursor(Qt::ClosedHandCursor); return; }
    if (event->button()==Qt::RightButton)
    { if (tool==Tool::Polyline && gesture.size()>=3) finishPolyline(); else cancelGesture(); return; }
    if (event->button()!=Qt::LeftButton) return;
    if (tool==Tool::Select) { pick(event->position(),event->modifiers()); return; }
    const bool close = tool==Tool::Polyline && gesture.size()>=3 &&
        distanceSquared(worldToCanvas(gesture.first()),event->position())<100;
    acceptSketchPoint(snap(event->position()),close);
}

void PlanarCanvas::acceptSketchPoint(const QPointF &point, bool closePolyline)
{
    cursorWorld=point;
    if (tool==Tool::Polyline)
    {
        if (closePolyline) finishPolyline();
        else if (gesture.isEmpty() || distanceSquared(gesture.last(),cursorWorld)>1.0e-24) gesture.append(cursorWorld);
    }
    else if (gesture.isEmpty()) gesture.append(cursorWorld);
    else { appendContour(previewPath()); gesture.clear(); }
    update();
}

void PlanarCanvas::enterCoordinates()
{
    // A non-blocking child dialog disappears with the document if its tab closes.
    auto *dialog=new QDialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowModality(Qt::WindowModal);
    const bool radius=tool==Tool::Circle && !gesture.isEmpty();
    dialog->setWindowTitle(radius ? tr("Circle radius") : tr("Sketch coordinates"));
    auto *form=new QFormLayout(dialog);
    const auto field=[form,dialog](const QString &label, double initial, double minimum) {
        auto *value=new QDoubleSpinBox(dialog);
        value->setDecimals(12);
        value->setRange(minimum,1.e12);
        value->setValue(initial);
        form->addRow(label,value);
        return value;
    };
    auto *x=field(radius ? tr("Radius (m)") : tr("X (m)"),
                  radius ? QLineF(gesture.first(),cursorWorld).length() : cursorWorld.x(),
                  radius ? 1.e-12 : -1.e12);
    auto *y=radius ? nullptr : field(tr("Y (m)"),cursorWorld.y(),-1.e12);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,dialog);
    form->addRow(buttons);
    connect(buttons,&QDialogButtonBox::accepted,dialog,&QDialog::accept);
    connect(buttons,&QDialogButtonBox::rejected,dialog,&QDialog::reject);
    connect(dialog,&QDialog::accepted,this,[this,x,y,radius] {
        if (tool==Tool::Select || (radius && gesture.isEmpty())) return;
        const QPointF point=radius ? gesture.first()+QPointF(x->value(),0) : QPointF(x->value(),y->value());
        acceptSketchPoint(point,tool==Tool::Polyline && gesture.size()>=3 && point==gesture.first());
        setFocus(Qt::OtherFocusReason);
    });
    dialog->open();
    x->setFocus();
    x->selectAll();
}

void PlanarCanvas::mouseMoveEvent(QMouseEvent *event)
{
    if (panning)
    {
        const QPointF delta=event->position()-panStart;
        viewCenter+=QPointF(-delta.x()/pixelsPerUnit,delta.y()/pixelsPerUnit);
        panStart=event->position(); update(); return;
    }
    cursorWorld=tool==Tool::Select ? canvasToWorld(event->position()) : snap(event->position());
    coordinateLabel->setText(tr("x %1  y %2 m").arg(coordinate(cursorWorld.x()),coordinate(cursorWorld.y())));
    if (tool!=Tool::Select) update();
}

void PlanarCanvas::mouseReleaseEvent(QMouseEvent *event)
{
    if (panning && (event->button()==Qt::MiddleButton || event->button()==Qt::LeftButton))
    { panning=false; setCursor(tool==Tool::Select ? Qt::ArrowCursor : Qt::CrossCursor); }
}

void PlanarCanvas::mouseDoubleClickEvent(QMouseEvent *event)
{
    if (event->button()==Qt::LeftButton && tool==Tool::Polyline && gesture.size()>=3) finishPolyline();
}

void PlanarCanvas::wheelEvent(QWheelEvent *event)
{
    if (!canvasRect().contains(event->position())) return;
    const QPointF anchor=canvasToWorld(event->position());
    pixelsPerUnit=std::clamp(pixelsPerUnit*std::pow(1.0015,event->angleDelta().y()),1.0e-9,1.0e12);
    viewCenter+=anchor-canvasToWorld(event->position());
    event->accept(); update();
}

void PlanarCanvas::keyPressEvent(QKeyEvent *event)
{
    if (event->key()==Qt::Key_Escape) { cancelGesture(); return; }
    if (event->key()==Qt::Key_Return || event->key()==Qt::Key_Enter) { finishPolyline(); return; }
    if (event->key()==Qt::Key_Backspace && !gesture.isEmpty()) { gesture.removeLast(); update(); return; }
    if (event->key()==Qt::Key_Space) { spaceHeld=true; event->accept(); return; }
    QWidget::keyPressEvent(event);
}

void PlanarCanvas::keyReleaseEvent(QKeyEvent *event)
{
    if (event->key()==Qt::Key_Space && !event->isAutoRepeat()) { spaceHeld=false; event->accept(); return; }
    QWidget::keyReleaseEvent(event);
}

void PlanarCanvas::cancelGesture() { gesture.clear(); snapped=false; clearMeshTarget(); update(); }

void PlanarCanvas::clearMeshTarget()
{
    pendingMeshNodes.clear(); pendingMeshEdge=QPainterPath(); pendingMeshPoints.clear();
    if (createRegionAction) createRegionAction->setEnabled(false);
}

void PlanarCanvas::stageMeshTarget(const QList<uint> &nodes, const QPainterPath &path)
{
    pendingMeshNodes=nodes; pendingMeshEdge=path; pendingMeshPoints.clear();
    if (auto *s=session(); s && modelID<s->getNModels())
        for (uint node : nodes)
            if (node<s->getModel(modelID).getNNodes()) pendingMeshPoints.append(nodePoint(s->getModel(modelID),node));
    createRegionAction->setText(nodes.size()==1 ? tr("Create point region") : tr("Create edge region"));
    createRegionAction->setEnabled(!nodes.isEmpty()); update();
}

QPainterPath PlanarCanvas::previewPath() const
{
    QPainterPath path;
    if (gesture.isEmpty()) return path;
    if (tool==Tool::Rectangle) path.addRect(QRectF(gesture.first(),cursorWorld).normalized());
    else if (tool==Tool::Circle)
    {
        const double radius=QLineF(gesture.first(),cursorWorld).length();
        path.addEllipse(gesture.first(),radius,radius);
    }
    else if (tool==Tool::Polyline)
    {
        path.moveTo(gesture.first());
        for (int i=1;i<gesture.size();++i) path.lineTo(gesture[i]);
        path.lineTo(cursorWorld);
    }
    return path;
}

void PlanarCanvas::finishPolyline()
{
    if (tool!=Tool::Polyline || gesture.size()<3) return;
    QPainterPath path(gesture.first());
    for (int i=1;i<gesture.size();++i) path.lineTo(gesture[i]);
    path.closeSubpath(); appendContour(path); gesture.clear(); update();
}

void PlanarCanvas::appendContour(const QPainterPath &path)
{
    if (path.isEmpty() || path.boundingRect().width()<=1.0e-12 || path.boundingRect().height()<=1.0e-12) return;
    contours.append({path,booleanOperation,tool}); combinedRegion=sketchRegion(); updateDraftActions();
}

std::vector<QRectF> PlanarCanvas::authoredCircleCuts() const
{
    std::vector<QRectF> circles;
    for (const auto &contour : contours)
        if (contour.shape==Tool::Circle && contour.operation==BooleanOperation::Subtract)
            circles.push_back(contour.path.boundingRect());
    return circles;
}

QPainterPath PlanarCanvas::sketchRegion() const
{
    QPainterPath region;
    bool first=true;
    for (const auto &contour : contours)
    {
        if (first) { region=contour.path; first=false; }
        else if (contour.operation==BooleanOperation::Unite) region=PlanarRegion::unite(region,contour.path);
        else if (contour.operation==BooleanOperation::Intersect) region=PlanarRegion::intersect(region,contour.path);
        else region=PlanarRegion::subtract(region,contour.path);
    }
    return region;
}

void PlanarCanvas::clearSketch()
{
    contours.clear(); combinedRegion=QPainterPath(); cancelGesture();
    setBooleanOperation(BooleanOperation::Unite); updateDraftActions(); update();
}

void PlanarCanvas::updateDraftActions()
{
    undoAction->setEnabled(!contours.isEmpty()); clearAction->setEnabled(!contours.isEmpty());
    applyAction->setEnabled(!combinedRegion.isEmpty());
    auto *operation=findChild<QComboBox *>(QStringLiteral("planarBooleanOperation"));
    auto *items=qobject_cast<QStandardItemModel *>(operation->model());
    if (items)
    {
        items->item(1)->setEnabled(!contours.isEmpty());
        items->item(2)->setEnabled(!contours.isEmpty());
    }
    if (contours.isEmpty()) setBooleanOperation(BooleanOperation::Unite);
}
