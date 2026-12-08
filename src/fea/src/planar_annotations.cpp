#include "planar_annotations.h"

#include <algorithm>
#include <cmath>
#include <QPainter>
#include <QSet>
#include <QMap>
#include <QRegion>
#include <QStringList>
#include <rml_model.h>

namespace
{
const QColor materialColor(38,117,82);
const QColor supportColor(28,92,170);
const QColor loadColor(193,55,44);
const QColor initialColor(125,65,164);
const QColor environmentColor(155,104,14);

QPointF screenVector(const QTransform &transform, double x, double y)
{
    return transform.map(QPointF(x,y)) - transform.map(QPointF());
}

QPointF unit(QPointF v)
{
    const double length = std::hypot(v.x(),v.y());
    return length > 1.e-12 ? v / length : QPointF();
}

void arrow(QPainter &painter, QPointF tip, QPointF direction)
{
    const QPointF d = unit(direction);
    if (d.isNull()) return;
    const QPointF n(-d.y(),d.x());
    painter.drawLine(tip - d * 28,tip);
    painter.drawPolyline(QPolygonF{tip - d * 8 + n * 4,tip,tip - d * 8 - n * 4});
}

void outOfPlane(QPainter &painter, QPointF p, double value)
{
    painter.drawEllipse(p,5,5);
    if (value > 0) painter.drawEllipse(p,1,1); // +Z, towards the viewer
    else if (value < 0)
    {
        painter.drawLine(p + QPointF(-3,-3),p + QPointF(3,3));
        painter.drawLine(p + QPointF(-3,3),p + QPointF(3,-3));
    }
}

void support(QPainter &painter, QPointF p, QPointF direction, bool roller)
{
    QPointF d = unit(direction);
    if (d.isNull()) { painter.drawRect(QRectF(p - QPointF(5,5),QSizeF(10,10))); return; }
    const QPointF n(-d.y(),d.x());
    const QPointF base = p + d * 12;
    painter.drawPolygon(QPolygonF{p,base + n * 7,base - n * 7});
    if (roller)
    {
        painter.drawEllipse(base + d * 3 + n * 4,2,2);
        painter.drawEllipse(base + d * 3 - n * 4,2,2);
    }
    else
    {
        painter.drawLine(base + n * 9,base - n * 9);
        for (int i = -6; i <= 6; i += 4)
            painter.drawLine(base + n * i,base + n * (i - 3) + d * 4);
    }
}

int axis(RVariableType type)
{
    switch (type)
    {
        case R_VARIABLE_DISPLACEMENT_X: case R_VARIABLE_FORCE_X: case R_VARIABLE_FORCE_UNIT_AREA_X:
        case R_VARIABLE_VELOCITY_X: case R_VARIABLE_G_ACCELERATION_X: return 0;
        case R_VARIABLE_DISPLACEMENT_Y: case R_VARIABLE_FORCE_Y: case R_VARIABLE_FORCE_UNIT_AREA_Y:
        case R_VARIABLE_VELOCITY_Y: case R_VARIABLE_G_ACCELERATION_Y: return 1;
        case R_VARIABLE_DISPLACEMENT_Z: case R_VARIABLE_FORCE_Z: case R_VARIABLE_FORCE_UNIT_AREA_Z:
        case R_VARIABLE_VELOCITY_Z: case R_VARIABLE_G_ACCELERATION_Z: return 2;
        default: return -1;
    }
}

bool hasEnabled(const RCondition &condition)
{
    for (uint i = 0; i < condition.size(); ++i)
        if (condition.getComponent(i).getEnabled() && !condition.getComponent(i).empty()) return true;
    return false;
}

QString values(const RCondition &condition)
{
    QStringList list;
    for (uint i = 0; i < condition.size(); ++i)
    {
        const auto &c = condition.getComponent(i);
        if (!c.getEnabled() || c.empty()) continue;
        const int a = axis(c.getType());
        const QString name = a >= 0 ? QString("XYZ").mid(a,1) : c.getName();
        list << name + "=" + QString::number(c.getValue(0),'g',4) + " " + c.getUnits();
    }
    return list.join(", ");
}

bool fixesAllTranslations(const RBoundaryCondition &bc)
{
    if (bc.getType() != R_BOUNDARY_CONDITION_DISPLACEMENT) return false;
    for (auto variable : {R_VARIABLE_DISPLACEMENT_X,R_VARIABLE_DISPLACEMENT_Y,R_VARIABLE_DISPLACEMENT_Z})
    {
        const uint index = bc.findComponentPosition(variable);
        if (index == RConstants::eod) return false;
        const auto &component = bc.getComponent(index);
        if (!component.getEnabled() || component.empty()) return false;
        for (uint i = 0; i < component.size(); ++i)
            if (component.getValue(i) != 0) return false;
    }
    return true;
}

QString gravityLabel(const REnvironmentCondition &gravity, REntityGroupType groupType)
{
    QStringList components;
    for (auto variable : {R_VARIABLE_G_ACCELERATION_X,R_VARIABLE_G_ACCELERATION_Y,R_VARIABLE_G_ACCELERATION_Z})
    {
        const uint index = gravity.findComponentPosition(variable);
        QString value = QStringLiteral("—");
        if (index != RConstants::eod)
        {
            const auto &component = gravity.getComponent(index);
            if (component.getEnabled() && !component.empty()) value = QString::number(component.getValue(0),'g',8);
        }
        components << value;
    }
    return QObject::tr("%1 g (X,Y,Z) = (%2) m/s²").arg(REntityGroup::getTypeName(groupType),components.join(", "));
}

struct Sample
{
    QPointF position;
    uint element;
    uint localNode;
};

// Node sampling retains local topology so curved-boundary normals vary along the boundary.
QVector<Sample> samples(const RModel &model, const RElementGroup &group, const QTransform &transform, const QRectF &viewport)
{
    QVector<Sample> result;
    QSet<uint> visited;
    for (uint i = 0; i < group.size() && result.size() < 7; ++i)
    {
        const uint eid = group.get(i);
        if (eid >= model.getNElements()) continue;
        const auto &element = model.getElement(eid);
        for (uint j = 0; j < element.size() && result.size() < 7; ++j)
        {
            const uint nid = element.getNodeId(j);
            if (nid >= model.getNNodes() || visited.contains(nid)) continue;
            visited.insert(nid);
            const auto &node = model.getNode(nid);
            const QPointF p = transform.map(QPointF(node.getX(),node.getY()));
            if (!std::isfinite(p.x()) || !std::isfinite(p.y()) || !viewport.adjusted(24,24,-24,-24).contains(p)) continue;
            bool distant = true;
            for (const auto &other : result)
                if (QLineF(p,other.position).length() < 64) { distant = false; break; }
            if (distant) result.append({p,eid,j});
        }
    }
    return result;
}

RR3Vector normal(const RModel &model, const Sample &sample, const RBoundaryCondition &bc)
{
    const auto &element = model.getElement(sample.element);
    if (R_ELEMENT_TYPE_IS_POINT(element.getType())) return bc.getLocalDirection();
    if (bc.getExplicitLocalDirection())
    {
        const auto &entered = bc.getLocalDirection();
        // A line roller's entered vector is its free sliding tangent. Show
        // the constrained in-plane normal instead of that free direction.
        if (bc.getType() == R_BOUNDARY_CONDITION_DISPLACEMENT_ROLLER && R_ELEMENT_TYPE_IS_LINE(element.getType()))
            return RR3Vector(-entered[1],entered[0],0);
        return entered;
    }
    if (R_ELEMENT_TYPE_IS_LINE(element.getType()) && element.size() >= 2)
    {
        const auto &a = model.getNode(element.getNodeId(0));
        const auto &b = model.getNode(element.getNodeId(1));
        double dx = b.getX()-a.getX(), dy = b.getY()-a.getY();
        if (element.size() >= 3)
        {
            const auto &mid = model.getNode(element.getNodeId(2));
            const double xi = sample.localNode == 0 ? -1 : sample.localNode == 1 ? 1 : 0;
            // TRUSS2 uses endpoints 0/1 and midside node 2.
            dx = (xi-0.5)*a.getX() + (xi+0.5)*b.getX() - 2*xi*mid.getX();
            dy = (xi-0.5)*a.getY() + (xi+0.5)*b.getY() - 2*xi*mid.getY();
        }
        return RR3Vector(-dy,dx,0);
    }
    double x = 0, y = 0, z = 0;
    if (element.findNormal(model.getNodes(),x,y,z)) return RR3Vector(x,y,z);
    // No geometric normal exists; do not invent an in-plane direction.
    return RR3Vector(0,0,0);
}

void glyph(QPainter &painter, QPointF p, const RCondition &condition, const QTransform &transform,
           bool constraint, bool roller, const RR3Vector *direction = nullptr)
{
    double vector[3] = {0,0,0};
    bool vectorPresent = false;
    for (uint i = 0; i < condition.size(); ++i)
    {
        const auto &c = condition.getComponent(i);
        if (!c.getEnabled() || c.empty()) continue;
        const double value = c.getValue(0);
        const int a = axis(c.getType());
        if (a >= 0)
        {
            vectorPresent = true;
            vector[a] = value;
            if (constraint && value == 0)
                support(painter,p,screenVector(transform,a == 0,a == 1),roller);
        }
    }
    if (vectorPresent)
    {
        const QPointF d = screenVector(transform,vector[0],vector[1]);
        if (!unit(d).isNull()) arrow(painter,p,d);
        if (vector[2] != 0) outOfPlane(painter,p + QPointF(10,-10),vector[2]);
        if (!constraint && vector[0] == 0 && vector[1] == 0 && vector[2] == 0)
            painter.drawEllipse(p,4,4);
        return;
    }
    if (direction && hasEnabled(condition))
    {
        double value = 0;
        for (uint i = 0; i < condition.size(); ++i)
            if (condition.getComponent(i).getEnabled() && !condition.getComponent(i).empty())
            { value = condition.getComponent(i).getValue(0); break; }
        const QPointF d = screenVector(transform,(*direction)[0],(*direction)[1]);
        if (constraint && value == 0) support(painter,p,d,roller);
        else if (!unit(d).isNull() && value != 0) arrow(painter,p,d * value);
        else outOfPlane(painter,p,value * (*direction)[2]);
        return;
    }
    for (uint i = 0; i < condition.size(); ++i)
    {
        const auto &c = condition.getComponent(i);
        if (!c.getEnabled() || c.empty()) continue;
        if (c.getType() == R_VARIABLE_ROTATION_Z || c.getType() == R_VARIABLE_MOMENT_Z || c.getType() == R_VARIABLE_ANGULAR_VELOCITY_Z)
        {
            const double value = c.getValue(0);
            painter.drawEllipse(p,9,9);
            if (value == 0)
                painter.drawLine(p+QPointF(-6,6),p+QPointF(6,-6));
            else
            {
                const QPointF tip = p+QPointF(9,0);
                // Positive Z rotation is counterclockwise in model XY.
                const QPointF tangent = unit(screenVector(transform,0,value));
                const QPointF n(-tangent.y(),tangent.x());
                painter.drawPolyline(QPolygonF{tip-tangent*6+n*3,tip,tip-tangent*6-n*3});
            }
            return;
        }
    }
    // Scalar fields have no in-plane translational direction.
    painter.drawRoundedRect(QRectF(p-QPointF(4,4),QSizeF(8,8)),2,2);
}

bool label(QPainter &painter, QPointF anchor, const QString &text, const QColor &color,
           const QRectF &viewport, QVector<QRectF> &occupied, const QRegion &supportMarks)
{
    if (occupied.size() >= 48) return false;
    const QString shortText = painter.fontMetrics().elidedText(text,Qt::ElideRight,290);
    const QSizeF size(painter.fontMetrics().horizontalAdvance(shortText)+12,painter.fontMetrics().height()+6);
    for (const auto offset : {QPointF(12,-25),QPointF(12,12),QPointF(-size.width()-12,-25),QPointF(-size.width()-12,12),QPointF(12,36),QPointF(-size.width()-12,36)})
    {
        const QRectF rect(anchor+offset,size);
        if (!viewport.adjusted(5,5,-5,-5).contains(rect) || supportMarks.intersects(rect.toAlignedRect())) continue;
        bool intersects = false;
        for (const auto &previous : occupied) if (previous.adjusted(-3,-3,3,3).intersects(rect)) { intersects = true; break; }
        if (intersects) continue;
        painter.setPen(QPen(color,1));
        painter.setBrush(QColor(255,255,255,235));
        painter.drawRoundedRect(rect,3,3);
        painter.drawText(rect.adjusted(6,0,-6,0),Qt::AlignVCenter,shortText);
        painter.setBrush(Qt::NoBrush);
        occupied.append(rect);
        return true;
    }
    return false;
}
}

void PlanarAnnotations::paint(QPainter &painter, const RModel &model, const QTransform &worldToScreen, bool includeHidden)
{
    painter.save();
    painter.resetTransform();
    painter.setRenderHint(QPainter::Antialiasing);
    QFont font = painter.font();
    font.setPointSizeF(9);
    painter.setFont(font);
    const QRectF viewport = painter.hasClipping() ? painter.clipBoundingRect()
        : QRectF(0,0,painter.device()->width()/painter.device()->devicePixelRatioF(),painter.device()->height()/painter.device()->devicePixelRatioF());
    QVector<QRectF> occupied;
    const QStringList categoryNames{QObject::tr("Material"),QObject::tr("Support / prescribed displacement"),QObject::tr("Load / other BC"),QObject::tr("Initial condition"),QObject::tr("Environment condition")};
    const QColor colors[]{materialColor,supportColor,loadColor,initialColor,environmentColor};
    QSet<int> categories;
    QVector<QPointF> fixedSymbols;
    QRegion supportMarks;
    for (uint gid = 0; gid < model.getNElementGroups(); ++gid)
    {
        const auto *group = model.getElementGroupPtr(gid);
        if (!group || (!includeHidden && !group->getData().getVisible()) || group->empty()) continue;
        if (!group->getMaterial().getName().isEmpty()) categories.insert(0);
        for (uint i = 0; i < group->getNBoundaryConditions(); ++i)
        {
            const auto &bc = group->getBoundaryCondition(i);
            if (!hasEnabled(bc)) continue;
            const auto type = bc.getType();
            if (fixesAllTranslations(bc))
            {
                for (const auto &sample : samples(model,*group,worldToScreen,viewport))
                {
                    if (fixedSymbols.size() >= 160) break;
                    if (std::any_of(fixedSymbols.cbegin(),fixedSymbols.cend(),[&](const QPointF &p) {
                            return QLineF(p,sample.position).length() < 28;
                        })) continue;
                    fixedSymbols.append(sample.position);
                    supportMarks += QRectF(sample.position-QPointF(10,1),QSizeF(20,19)).toAlignedRect();
                }
            }
            categories.insert(type == R_BOUNDARY_CONDITION_DISPLACEMENT || type == R_BOUNDARY_CONDITION_DISPLACEMENT_NORMAL
                || type == R_BOUNDARY_CONDITION_DISPLACEMENT_ROLLER || type == R_BOUNDARY_CONDITION_ROTATION ? 1 : 2);
        }
        for (uint i = 0; i < group->getNInitialConditions(); ++i)
            if (hasEnabled(group->getInitialCondition(i))) categories.insert(3);
        for (uint i = 0; i < group->getNEnvironmentConditions(); ++i)
            if (hasEnabled(group->getEnvironmentCondition(i))) categories.insert(4);
    }
    const qreal row = painter.fontMetrics().height()+5;
    if (!categories.isEmpty() && viewport.width() > 340 && viewport.height() > 220)
    {
        const QRectF box(viewport.left()+12,viewport.bottom()-row*(categories.size()+2)-20,300,row*(categories.size()+2)+8);
        painter.setPen(QPen(QColor(180,188,198),1));
        painter.setBrush(QColor(255,255,255,235));
        painter.drawRoundedRect(box,5,5);
        painter.setBrush(Qt::NoBrush);
        int line = 0;
        for (int i = 0; i < categoryNames.size(); ++i)
        {
            if (!categories.contains(i)) continue;
            painter.setPen(QPen(colors[i],2));
            const QPointF p(box.left()+18,box.top()+row*(line+0.75));
            if (i == 1) support(painter,p,QPointF(0,1),false);
            else if (i == 2) arrow(painter,p+QPointF(10,0),QPointF(1,0));
            else painter.drawEllipse(p,4,4);
            painter.drawText(QRectF(box.left()+38,box.top()+row*line,256,row),Qt::AlignVCenter,categoryNames[i]);
            ++line;
        }
        painter.setPen(QColor(75,85,99));
        painter.drawText(QRectF(box.left()+9,box.top()+row*line,282,row*2),Qt::AlignVCenter|Qt::TextWordWrap,
                         QObject::tr("Schematic size; first time sample. ○ zero vector; ⊙ +Z / ⊗ −Z."));
        occupied.append(box);
    }
    QSet<QString> labelKeys;
    QMap<int,QVector<QPointF>> conditionPoints;
    // Label separate feet even if a single point set carries their condition.
    QVector<QPointF> fixedLabels;
    for (const auto &p : fixedSymbols)
    {
        if (std::any_of(fixedLabels.cbegin(),fixedLabels.cend(),[&](const QPointF &previous) {
                return QLineF(previous,p).length() < 150;
            })) continue;
        if (label(painter,p,QObject::tr("Fixed: Ux=Uy=Uz=0 m"),supportColor,viewport,occupied,supportMarks))
            fixedLabels.append(p);
    }
    const auto spaced = [](const QPointF &p, QVector<QPointF> &positions, qreal spacing = 28) {
        if (positions.size() >= 160) return false;
        for (const auto &previous : positions) if (QLineF(p,previous).length() < spacing) return false;
        positions.append(p);
        return true;
    };
    for (uint gid = 0; gid < model.getNElementGroups(); ++gid)
    {
        const auto *group = model.getElementGroupPtr(gid);
        if (!group || (!includeHidden && !group->getData().getVisible())) continue;
        const auto points = samples(model,*group,worldToScreen,viewport);
        if (points.isEmpty()) continue;
        QPointF center;
        for (const auto &p : points) center += p.position;
        center /= points.size();
        const auto groupType = model.getEntityGroupType(gid,true);
        const QString materialKey = "M: "+group->getMaterial().getName();
        if (!group->getMaterial().getName().isEmpty() && !labelKeys.contains(materialKey)
            && label(painter,center,materialKey,materialColor,viewport,occupied,supportMarks)) labelKeys.insert(materialKey);
        for (uint i = 0; i < group->getNBoundaryConditions(); ++i)
        {
            const auto &bc = group->getBoundaryCondition(i);
            if (!hasEnabled(bc)) continue;
            const auto type = bc.getType();
            if (fixesAllTranslations(bc)) continue;
            const bool constraint = type == R_BOUNDARY_CONDITION_DISPLACEMENT || type == R_BOUNDARY_CONDITION_DISPLACEMENT_NORMAL
                || type == R_BOUNDARY_CONDITION_DISPLACEMENT_ROLLER || type == R_BOUNDARY_CONDITION_ROTATION;
            const QColor color = constraint ? supportColor : loadColor;
            painter.setPen(QPen(color,1.8)); painter.setBrush(Qt::NoBrush);
            const bool directional = bc.getHasLocalDirection() || type == R_BOUNDARY_CONDITION_PRESSURE;
            bool missingDirection = false;
            const bool lineGroup = R_ELEMENT_TYPE_IS_LINE(model.getElement(points.first().element).getType());
            RBoundaryCondition displayed(bc);
            if (lineGroup && type == R_BOUNDARY_CONDITION_DISPLACEMENT_ROLLER)
                for (uint c = 0; c < displayed.size(); ++c)
                    if (displayed.getComponent(c).getType() == R_VARIABLE_DISPLACEMENT) displayed.getComponent(c).add(0,0);
            for (const auto &sample : points)
            {
                RR3Vector direction = normal(model,sample,bc);
                if (type == R_BOUNDARY_CONDITION_PRESSURE) direction *= -1.0;
                missingDirection |= directional && direction[0] == 0 && direction[1] == 0 && direction[2] == 0;
                if (spaced(sample.position,conditionPoints[int(type)]))
                    glyph(painter,sample.position,displayed,worldToScreen,constraint,type == R_BOUNDARY_CONDITION_DISPLACEMENT_ROLLER,directional ? &direction : nullptr);
            }
            const QString key = RBoundaryCondition::getName(bc.getType())
                + (lineGroup && type == R_BOUNDARY_CONDITION_FORCE ? QObject::tr(" (N per line element)") : QString())
                + (lineGroup && type == R_BOUNDARY_CONDITION_DISPLACEMENT_ROLLER ? QObject::tr(" (transverse hold; tangent free)") : QString())
                + ": " + values(displayed)
                + (missingDirection ? QObject::tr(" (direction unavailable)") : QString());
            if (!labelKeys.contains(key) && label(painter,points.first().position,key,color,viewport,occupied,supportMarks)) labelKeys.insert(key);
        }
        for (uint i = 0; i < group->getNInitialConditions(); ++i)
        {
            const auto &ic = group->getInitialCondition(i);
            if (!hasEnabled(ic)) continue;
            painter.setPen(QPen(initialColor,1.8)); painter.setBrush(Qt::NoBrush);
            if (spaced(center,conditionPoints[1000+int(ic.getType())],64))
                glyph(painter,center,ic,worldToScreen,false,false);
            const QString key = "IC "+RInitialCondition::getName(ic.getType())+": "+values(ic);
            if (!labelKeys.contains(key) && label(painter,center,key,initialColor,viewport,occupied,supportMarks)) labelKeys.insert(key);
        }
        for (uint i = 0; i < group->getNEnvironmentConditions(); ++i)
        {
            const auto &ec = group->getEnvironmentCondition(i);
            if (!hasEnabled(ec)) continue;
            const bool isGravity = ec.getType() == R_ENVIRONMENT_CONDITION_G_ACCELERATION;
            QPointF anchor = center+QPointF(0,18);
            if (isGravity)
            {
                // An average of support nodes can lie in an empty bay. Anchor
                // the field to an actual element of the applicable group.
                const auto nearest = std::min_element(points.cbegin(),points.cend(),[&](const Sample &a, const Sample &b) {
                    return QLineF(a.position,center).length() < QLineF(b.position,center).length();
                });
                anchor = nearest->position;
            }
            painter.setPen(QPen(environmentColor,1.8)); painter.setBrush(Qt::NoBrush);
            if (spaced(anchor,conditionPoints[2000+int(ec.getType())],64))
                glyph(painter,anchor,ec,worldToScreen,false,false);
            const QString key = isGravity ? gravityLabel(ec,groupType) : "EC "+REnvironmentCondition::getName(ec.getType())+": "+values(ec);
            if (!labelKeys.contains(key) && label(painter,anchor,key,environmentColor,viewport,occupied,supportMarks)) labelKeys.insert(key);
        }
    }
    painter.setPen(QPen(supportColor,2));
    painter.setBrush(Qt::NoBrush);
    for (const auto &p : fixedSymbols) support(painter,p,QPointF(0,1),false);
    painter.restore();
}
