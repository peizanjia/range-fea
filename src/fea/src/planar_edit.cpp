#include "planar_edit.h"

#include <QScopeGuard>
#include <QPainterPathStroker>
#include <QSet>
#include <QThread>
#include <algorithm>
#include <cmath>
#include <stdexcept>

#include "model_command_host.h"
#include "planar_region.h"
#include "session.h"

namespace
{
bool fail(QString *error, const QString &message)
{
    if (error) *error = message;
    return false;
}

bool capture(Session &session, uint modelId, RModel &candidate,
             QPair<QString, quint64> &stamp, QString *error)
{
    if (error) error->clear();
    if (QThread::currentThread() != session.thread() || ModelCommandHost::isMutationBlocked()
        || !session.trylock())
        return fail(error, QObject::tr("Wait for active model tasks before editing the sketch."));
    const auto unlock = qScopeGuard([&session] { session.unlock(); });
    if (modelId >= session.getNModels())
        return fail(error, QObject::tr("The sketch model is no longer open."));
    stamp = session.modelCommandStamp(modelId);
    candidate = session.getModel(modelId);
    return true;
}

bool sameNodes(const RElement &element, const QSet<uint> &nodes)
{
    if (element.size() != uint(nodes.size())) return false;
    for (uint i = 0; i < element.size(); ++i)
        if (!nodes.contains(element.getNodeId(i))) return false;
    return !element.hasDuplicateNodes();
}

bool separatedFromMesh(const RModel &model, const QPainterPath &region, QString *error)
{
    if (region.isEmpty()) return true; // append() supplies the input diagnostic.
    const QRectF regionBounds = region.boundingRect();
    for (uint i = 0; i < model.getNElements(); ++i)
    {
        const RElement &element = model.getElement(i);
        if (!R_ELEMENT_TYPE_IS_SURFACE(element.getType())) continue;
        const auto point = [&](uint id) {
            if (id >= model.getNNodes()) throw std::runtime_error("Invalid existing surface connectivity");
            const auto &node = model.getNode(id);
            if (!std::isfinite(node.getX()) || !std::isfinite(node.getY()))
                throw std::runtime_error("Invalid existing surface coordinate");
            return QPointF(node.getX(), node.getY());
        };
        QPainterPath face;
        const auto edges = element.generateEdgeElements();
        if (edges.empty()) continue;
        face.moveTo(point(edges.front().getNodeId(0)));
        for (const auto &edge : edges)
        {
            const QPointF end = point(edge.getNodeId(1));
            if (edge.getType() == R_ELEMENT_TRUSS2)
            {
                // Native quadratic nodes store the point at t=1/2, not a
                // Bezier control point. Preserve the actual curved FE edge.
                const QPointF start = point(edge.getNodeId(0));
                const QPointF middle = point(edge.getNodeId(2));
                face.quadTo(2 * middle - (start + end) / 2, end);
            }
            else face.lineTo(end);
        }
        face.closeSubpath();
        const QRectF faceBounds = face.boundingRect();
        const QRectF bounds = regionBounds.united(faceBounds);
        const double extent = std::max(bounds.width(), bounds.height());
        if (!std::isfinite(extent) || extent <= 0)
            return fail(error, QObject::tr("The existing surface coordinates cannot be checked."));
        const double padding = extent * 1e-9;
        if (!faceBounds.adjusted(-padding, -padding, padding, padding).intersects(regionBounds)) continue;
        const auto normalize = [&](const QPainterPath &source) {
            QPainterPath result; result.setFillRule(source.fillRule());
            const auto at = [&](int position) {
                const auto p = source.elementAt(position);
                return QPointF((p.x - bounds.left()) / extent * 1e6,
                               (p.y - bounds.top()) / extent * 1e6);
            };
            for (int position = 0; position < source.elementCount(); ++position)
            {
                const auto p = source.elementAt(position);
                if (p.isMoveTo()) result.moveTo(at(position));
                else if (p.isLineTo()) result.lineTo(at(position));
                else if (p.type == QPainterPath::CurveToElement && position + 2 < source.elementCount())
                { result.cubicTo(at(position), at(position + 1), at(position + 2)); position += 2; }
            }
            return result;
        };
        const QPainterPath localFace = normalize(face);
        const QPainterPath localRegion = normalize(region);
        // A one-billionth extent halo detects shared edges and isolated point
        // contact, including tangency, instead of accepting an unwelded mesh.
        QPainterPathStroker stroker;
        stroker.setWidth(0.002);
        stroker.setCurveThreshold(1e-7);
        if (localFace.intersects(localRegion)
            || stroker.createStroke(localFace).intersects(localRegion))
            return fail(error, QObject::tr("The sketch overlaps or touches an existing meshed surface. "
                "Complete unions, intersections or holes in the same sketch before Apply; "
                "only separated regions can be appended to an existing mesh."));
    }
    return true;
}

bool selectGroups(Session &session, const QString &identity, REntityGroupType type,
                  const QList<uint> &physicalIds)
{
    struct Selected { QPair<QString, quint64> stamp; uint physicalId; REntityGroupType type; uint index; };
    QList<Selected> previous;
    for (const SessionEntityID &id : session.getSelectedEntityIDs())
    {
        const auto &model = session.getModel(id.getMid());
        const auto *group = (id.getType() & R_ENTITY_GROUP_ELEMENT)
            ? model.getElementGroupPtr(model.getElementGroupID(id.getType(), id.getEid())) : nullptr;
        previous.append({session.modelCommandStamp(id.getMid()), group ? group->getPhysicalId() : 0,
                         id.getType(), id.getEid()});
    }
    QSet<QString> affected;
    // Resolve identities after every signal: callbacks may close or reorder models.
    for (const auto &entry : previous)
    {
        const uint id = session.findModelByCommandIdentity(entry.stamp.first);
        if (id == RConstants::eod) continue;
        REntityGroupType oldType = entry.type;
        uint index = entry.index;
        if (entry.physicalId) {
            if (!session.getModel(id).findElementGroupByPhysicalId(entry.physicalId, &oldType, &index)) continue;
        } else if (session.modelCommandStamp(id) != entry.stamp
                   || !session.getAllEntityIDs(id).contains(SessionEntityID(id, oldType, index))) continue;
        if (entry.stamp.first == identity && oldType == type && physicalIds.contains(entry.physicalId)) continue;
        session.setEntitySelected(id, oldType, index, false, false);
        affected.insert(entry.stamp.first);
    }
    for (uint physicalId : physicalIds)
    {
        const uint id = session.findModelByCommandIdentity(identity);
        if (id == RConstants::eod) break;
        REntityGroupType foundType;
        uint index;
        if (!session.getModel(id).findElementGroupByPhysicalId(physicalId, &foundType, &index) || foundType != type) continue;
        session.setEntitySelected(id, type, index, true, false);
        affected.insert(identity);
    }
    for (const QString &document : affected)
    {
        const uint id = session.findModelByCommandIdentity(document);
        if (id != RConstants::eod) session.setModelSelectionChanged(id);
    }
    return true;
}
}

bool PlanarEdit::appendSketch(Session &session, uint modelId, const QPainterPath &region, QString *error,
                              double targetEdgeLengthM, bool quadratic)
{
    return appendSketch(session, modelId, region, error, targetEdgeLengthM,
                        quadratic ? PlanarRegion::ElementFamily::Tri2 : PlanarRegion::ElementFamily::Tri1);
}

bool PlanarEdit::appendSketch(Session &session, uint modelId, const QPainterPath &region, QString *error,
                              double targetEdgeLengthM, PlanarRegion::ElementFamily family, PlanarRegion::Backend backend,
                              const std::vector<QRectF> &authoredCircleCuts)
{
    try
    {
        RModel candidate;
        QPair<QString, quint64> stamp;
        if (!capture(session, modelId, candidate, stamp, error)) return false;
        if (!separatedFromMesh(candidate, region, error)) return false;
        const uint firstSurface = candidate.getNSurfaces();
        if (!PlanarRegion::append(candidate, region, error, targetEdgeLengthM, family, backend, authoredCircleCuts)) return false;
        QList<uint> faces;
        for (uint i = firstSurface; i < candidate.getNSurfaces(); ++i)
            faces.append(candidate.getSurface(i).getPhysicalId());
        if (!session.publishPlanarCandidate(stamp, candidate, QObject::tr("Draw planar region"), error)) return false;
        return selectGroups(session, stamp.first, R_ENTITY_GROUP_SURFACE, faces);
    }
    catch (const RError &failure) { return fail(error, failure.getMessage()); }
    catch (...) { return fail(error, QObject::tr("The planar region could not be prepared.")); }
}

bool PlanarEdit::selectMeshTarget(Session &session, uint modelId, const QList<uint> &nodeIds, QString *error)
{
    try
    {
        RModel candidate;
        QPair<QString, quint64> stamp;
        if (!capture(session, modelId, candidate, stamp, error)) return false;
        const QSet<uint> nodes(nodeIds.cbegin(), nodeIds.cend());
        if (nodeIds.size() < 1 || nodeIds.size() > 3 || nodes.size() != nodeIds.size())
            return fail(error, QObject::tr("Select one mesh node or the nodes of one complete mesh edge."));
        for (uint node : nodes)
            if (node >= candidate.getNNodes())
                return fail(error, QObject::tr("The selected mesh node no longer exists."));

        RElement target(nodeIds.size() == 1 ? R_ELEMENT_POINT :
                        nodeIds.size() == 2 ? R_ELEMENT_TRUSS1 : R_ELEMENT_TRUSS2);
        bool found = false;
        for (uint i = 0; i < candidate.getNElements() && !found; ++i)
        {
            const RElement &element = candidate.getElement(i);
            if (nodeIds.size() == 1 && element.hasNodeId(nodeIds.first()))
            {
                target.setNodeId(0, nodeIds.first());
                found = true;
            }
            else if (nodeIds.size() > 1)
            {
                if ((element.getType() == R_ELEMENT_TRUSS1 || element.getType() == R_ELEMENT_TRUSS2
                     || element.getType() == R_ELEMENT_BEAM1 || element.getType() == R_ELEMENT_BEAM2)
                    && sameNodes(element, nodes))
                {
                    for (uint j = 0; j < target.size(); ++j) target.setNodeId(j, element.getNodeId(j));
                    found = true;
                }
                for (const RElement &edge : element.generateEdgeElements())
                    if (edge.getType() == target.getType() && sameNodes(edge, nodes))
                    {
                        target = edge;
                        found = true;
                        break;
                    }
            }
        }
        if (!found) return fail(error, QObject::tr("The selection is not a complete native mesh node or edge."));
        if (target.size() > 1 && target.getNodeId(0) > target.getNodeId(1)) target.swapNodeIds(0, 1);
        const bool point = target.getType() == R_ELEMENT_POINT;
        const REntityGroupType type = point ? R_ENTITY_GROUP_POINT : R_ENTITY_GROUP_LINE;
        const uint count = point ? candidate.getNPoints() : candidate.getNLines();
        for (uint i = 0; i < count; ++i)
        {
            const RElementGroup &group = point ? static_cast<const RElementGroup &>(candidate.getPoint(i))
                                              : static_cast<const RElementGroup &>(candidate.getLine(i));
            if (group.size() == 1 && (point ? candidate.getPoint(i).getVolume() == 0.0
                                           : candidate.getLine(i).getCrossArea() == 0.0)
                && group.get(0) < candidate.getNElements()
                && candidate.getElement(group.get(0)).getType() == target.getType()
                && sameNodes(candidate.getElement(group.get(0)), nodes))
                return selectGroups(session, stamp.first, type, {group.getPhysicalId()});
        }
        uint physicalId;
        if (point)
        {
            RPoint group;
            group.getData().setVisible(true);
            group.setName(QObject::tr("Mesh point %1").arg(nodeIds.first() + 1));
            group.setVolume(0.0);
            candidate.addPoint(group);
            physicalId = candidate.getPoint(count).getPhysicalId();
        }
        else
        {
            RLine group;
            group.getData().setVisible(true);
            group.setName(QObject::tr("Mesh edge %1–%2").arg(target.getNodeId(0) + 1).arg(target.getNodeId(1) + 1));
            group.setCrossArea(0.0);
            candidate.addLine(group);
            physicalId = candidate.getLine(count).getPhysicalId();
        }
        candidate.addElement(target,true,count);
        if (!session.publishPlanarCandidate(stamp, candidate, QObject::tr("Create mesh selection target"), error)) return false;
        return selectGroups(session, stamp.first, type, {physicalId});
    }
    catch (const RError &failure) { return fail(error, failure.getMessage()); }
    catch (...) { return fail(error, QObject::tr("The mesh selection target could not be prepared.")); }
}
