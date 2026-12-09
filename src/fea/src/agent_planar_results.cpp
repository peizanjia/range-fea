#include "agent_planar_results.h"

#include <rbl_error.h>
#include <rmesh_sensitivity.h>

#include <QJsonArray>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace
{
constexpr uint maxElements = 100000;
constexpr size_t maxReportedCorners = 64;
constexpr size_t maxCandidates = 16;
constexpr double minimumLocalJumpFraction = 0.20;
constexpr double minimumReferenceJumpFraction = 0.05;
constexpr double smallAngleDeg = 20;
const double pi = std::acos(-1.0);
using XY = std::array<double, 2>;
using XYZ = std::array<double, 3>;
using Edge = std::pair<uint, uint>;

struct StressRange
{
    double low = std::numeric_limits<double>::max(), high = -1;
    uint lowId = 0, highId = 0;

    void add(double value, uint id)
    {
        if (!lowId || value < low || (value == low && id < lowId)) { low = value; lowId = id; }
        if (value > high || (value == high && id < highId)) { high = value; highId = id; }
    }

    void include(const StressRange &other)
    {
        if (!other.lowId) return;
        add(other.low, other.lowId);
        add(other.high, other.highId);
    }

    double jump() const { return highId ? high - low : 0; }
    double relativeJump() const { return high > 0 ? jump() / high : 0; }
    bool qualifies(double reference) const
    {
        return reference > 0 && relativeJump() >= minimumLocalJumpFraction
               && jump() / reference >= minimumReferenceJumpFraction;
    }
    bool highPriority(double reference) const
    {
        return reference > 0 && relativeJump() >= 0.5 && jump() / reference >= 0.20;
    }
};

struct Stencil
{
    StressRange all, structural;
    bool nearPointLoad = false;

    const StressRange &range(bool includePointLoadCells) const { return includePointLoadCells ? all : structural; }

    void add(double value, uint id, bool hasPointLoad)
    {
        all.add(value,id);
        if (hasPointLoad) nearPointLoad = true;
        else structural.add(value,id);
    }

    void include(const Stencil &other)
    {
        all.include(other.all);
        structural.include(other.structural);
        nearPointLoad |= other.nearPointLoad;
    }
};

struct NodePatch
{
    double angle = 0;
    double sizeM = 0;
    double minCellAngle = std::numeric_limits<double>::max();
    Stencil incident, stencil;
    uint cells = 0;
    uint boundaryEdges = 0;
    bool boundaryMidpoint = false, onClampedEdge = false;
    bool constrainedX = false, constrainedY = false;

    bool reentrant() const { return boundaryEdges && angle > pi + 1e-8; }
    bool convex() const { return boundaryEdges && angle < pi - 1e-8; }
    QString feature() const
    {
        if (reentrant()) return QStringLiteral("reentrant");
        if (convex()) return QStringLiteral("convex");
        if (boundaryEdges || boundaryMidpoint) return QStringLiteral("smoothBoundary");
        return QStringLiteral("interior");
    }
};

[[noreturn]] void fail(const char *message) { throw std::runtime_error(message); }

QJsonArray position(const RNode &node)
{
    return {node.getX(), node.getY(), node.getZ()};
}

const RVariable &field(const RModel &model, RVariableType type, RVariableApplyType applies,
                       uint components, uint count, const QString &unit)
{
    const uint index = model.findVariable(type);
    if (index == RConstants::eod) fail("The frame needs stored displacement and von Mises stress fields.");
    const auto &v = model.getVariable(index);
    if (v.getApplyType() != applies || v.getNVectors() != components || v.getUnits() != unit)
        fail("The stored result field has unexpected components, association or units.");
    for (uint axis = 0; axis < components; ++axis)
        if (v[axis].size() != count) fail("The stored result field has incomplete mesh coverage.");
    return v;
}

QJsonObject nodeMeasurement(const RModel &model, const RVariable &u, uint n)
{
    const XYZ v{u.getValue(0,n), u.getValue(1,n), u.getValue(2,n)};
    return {{"nodePhysicalId", double(model.getNodePhysicalId(n))}, {"positionM", position(model.getNode(n))},
            {"displacementM", QJsonArray{v[0],v[1],v[2]}}, {"magnitudeM", std::hypot(v[0],v[1],v[2])}};
}

// Outgoing XY tangent of a straight or quadratic isoparametric edge at its corner.
XY edgeDirection(const RModel &model, const RElement &element, uint from, uint to, uint side)
{
    const auto &a = model.getNode(element.getNodeId(from));
    const auto &b = model.getNode(element.getNodeId(to));
    XY d{b.getX() - a.getX(), b.getY() - a.getY()};
    if (element.getType() == R_ELEMENT_TRI2)
    {
        const auto &mid = model.getNode(element.getNodeId(3 + side));
        d = {4 * (mid.getX() - a.getX()) - d[0], 4 * (mid.getY() - a.getY()) - d[1]};
    }
    const double length = std::hypot(d[0], d[1]);
    if (!std::isfinite(length) || length <= 0) fail("A surface edge has an invalid tangent.");
    return {d[0] / length, d[1] / length};
}

double cornerDiameter(const RModel &model, const RElement &element, uint count)
{
    double diameter = 0;
    for (uint i = 0; i < count; ++i)
    {
        const auto &a = model.getNode(element.getNodeId(i));
        for (uint j = i + 1; j < count; ++j)
        {
            const auto &b = model.getNode(element.getNodeId(j));
            diameter = std::max(diameter, std::hypot(a.getX() - b.getX(), a.getY() - b.getY()));
        }
    }
    return diameter;
}

std::map<uint, XYZ> pointLoads(const RModel &model)
{
    std::map<uint, XYZ> loads;
    for (uint i = 0; i < model.getNPoints(); ++i)
    {
        const auto &group = model.getPoint(i);
        if (!group.hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE)) continue;
        const auto &bc = group.getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
        XYZ force{};
        for (uint j = 0; j < bc.size(); ++j)
        {
            const auto &c = bc.getComponent(j);
            if (!c.getEnabled()) continue;
            const uint axis = c.getType() == R_VARIABLE_FORCE_X ? 0 : c.getType() == R_VARIABLE_FORCE_Y ? 1 : 2;
            force[axis] = c.getValue(0);
        }
        if (force == XYZ{}) continue;
        for (uint j = 0; j < group.size(); ++j)
        {
            auto &load = loads[model.getElement(group.get(j)).getNodeId(0)];
            for (uint axis = 0; axis < 3; ++axis) load[axis] += force[axis];
        }
    }
    for (auto it = loads.begin(); it != loads.end(); )
    {
        const auto &f = it->second;
        if (!std::isfinite(std::hypot(f[0],f[1],f[2]))) fail("The nodal point force is not finite.");
        if (f == XYZ{}) it = loads.erase(it);
        else ++it;
    }
    return loads;
}

void markInPlaneConstraints(const RModel &model, std::vector<NodePatch> &patches)
{
    for (uint i = 0; i < model.getNElementGroups(); ++i)
    {
        const auto &group = *model.getElementGroupPtr(i);
        if (!group.hasBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT)) continue;
        const auto &bc = group.getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
        bool x = false, y = false, fixedX = false, fixedY = false;
        for (uint k = 0; k < bc.size(); ++k)
        {
            const auto &c = bc.getComponent(k);
            if (!c.getEnabled()) continue;
            if (c.getType() == R_VARIABLE_DISPLACEMENT_X) { x = true; fixedX = c.getValue(0) == 0; }
            if (c.getType() == R_VARIABLE_DISPLACEMENT_Y) { y = true; fixedY = c.getValue(0) == 0; }
        }
        if (!x && !y) continue;
        for (uint j = 0; j < group.size(); ++j)
        {
            const auto &element = model.getElement(group.get(j));
            for (uint k = 0; k < element.size(); ++k)
            {
                auto &patch = patches[element.getNodeId(k)];
                patch.constrainedX |= x;
                patch.constrainedY |= y;
                patch.onClampedEdge |= model.getEntityGroupType(i) == R_ENTITY_GROUP_LINE && fixedX && fixedY;
            }
        }
    }
}

QJsonObject patchMeasurement(const RModel &model, uint n, const NodePatch &fan,
                             const std::map<uint, XYZ> &loads, double maxRadius)
{
    const auto &node = model.getNode(n);
    const bool atLoad = loads.count(n) != 0;
    const auto &direct = fan.incident.range(atLoad);
    const auto directValue = [&](double value) { return direct.highId ? QJsonValue(value) : QJsonValue(QJsonValue::Null); };
    QJsonObject item{{"nodePhysicalId", double(model.getNodePhysicalId(n))}, {"positionM", position(node)},
        {"geometryFeature", fan.feature()}, {"incidentSurfaceElements", double(fan.cells)}, {"localSizeM", fan.sizeM},
        {"minCellAngleDeg", fan.minCellAngle * 180 / pi}, {"minVonMisesPa", directValue(direct.low)},
        {"peakVonMisesPa", directValue(direct.high)}, {"peakElementPhysicalId", directValue(direct.highId)},
        {"rawIncidentPeakVonMisesPa", fan.incident.all.high}, {"rawIncidentPeakElementPhysicalId", double(fan.incident.all.highId)},
        {"peakIncludesPointLoadCells", atLoad}, {"atPointLoad", atLoad}, {"nearPointLoad", fan.stencil.nearPointLoad},
        {"onClampedEdge", fan.onClampedEdge}, {"constrainedXY", QJsonArray{fan.constrainedX,fan.constrainedY}}};
    if (fan.boundaryEdges || fan.boundaryMidpoint)
        item.insert("interiorAngleDeg", fan.boundaryMidpoint ? 180.0 : fan.angle * 180 / pi);
    double radius = std::min(2 * fan.sizeM, maxRadius);
    if (!loads.empty())
    {
        double distance = std::numeric_limits<double>::max();
        for (const auto &entry : loads)
        {
            const auto &load = model.getNode(entry.first);
            distance = std::min(distance, std::hypot(load.getX()-node.getX(), load.getY()-node.getY()));
        }
        item.insert("distanceToPointLoadM", distance);
        if (distance > 0) radius = std::min(radius, distance/2);
    }
    item.insert("suggestedRadiusM", radius);
    return item;
}

void addIndicator(QJsonObject &item, const StressRange &range, double reference, bool includePointLoads)
{
    item.insert("stencilIncludesPointLoadCells", includePointLoads);
    const bool qualifies = item.value("peakVonMisesPa").isDouble() && range.qualifies(reference);
    item.insert("recommendationLevel", !qualifies ? "none" : range.highPriority(reference) ? "high" : "moderate");
    if (!range.highId) return;
    item.insert("stressJumpPa", range.jump());
    item.insert("relativeStressJump", range.relativeJump());
    item.insert("stencilMinVonMisesPa", range.low);
    item.insert("stencilPeakVonMisesPa", range.high);
    item.insert("minElementPhysicalId", double(range.lowId));
    item.insert("stencilPeakElementPhysicalId", double(range.highId));
}

QJsonArray rankedCandidates(const RModel &model, std::vector<uint> &indices,
                            const std::vector<NodePatch> &patches, const std::map<uint, XYZ> &loads,
                            double maxRadius, double reference, bool loadHotspots)
{
    const auto range = [&](uint n) -> const StressRange & {
        return patches[n].stencil.range(loadHotspots);
    };
    std::sort(indices.begin(), indices.end(), [&](uint a, uint b) {
        const auto &ra = range(a), &rb = range(b);
        if (ra.highPriority(reference) != rb.highPriority(reference)) return ra.highPriority(reference);
        if (ra.jump() != rb.jump()) return ra.jump() > rb.jump();
        const bool cornerA = patches[a].convex() || patches[a].reentrant();
        const bool cornerB = patches[b].convex() || patches[b].reentrant();
        if (cornerA != cornerB) return cornerA;
        const double jumpA = patches[a].incident.range(loadHotspots).jump(), jumpB = patches[b].incident.range(loadHotspots).jump();
        if (jumpA != jumpB) return jumpA > jumpB;
        return model.getNodePhysicalId(a) < model.getNodePhysicalId(b);
    });
    QJsonArray result;
    std::vector<uint> selected;
    for (uint n : indices)
    {
        // Show distinct local evidence, especially when several nodes see the same two cells.
        const auto &r = range(n);
        const auto &fan = patches[n];
        const auto &pos = model.getNode(n);
        const bool duplicate = !loadHotspots && std::any_of(selected.begin(),selected.end(),[&](uint other) {
            const auto &sample = model.getNode(other);
            return r.lowId == range(other).lowId && r.highId == range(other).highId
                && fan.feature() == patches[other].feature() && fan.onClampedEdge == patches[other].onClampedEdge
                && std::hypot(pos.getX()-sample.getX(), pos.getY()-sample.getY()) <= std::min(fan.sizeM, patches[other].sizeM);
        });
        if (duplicate) continue;
        auto item = patchMeasurement(model,n,fan,loads,maxRadius);
        addIndicator(item,r,reference,loadHotspots);
        result.append(item);
        selected.push_back(n);
        if (selected.size() == maxCandidates) break;
    }
    return result;
}

QJsonObject inspect(const RModel &model, uint requestedNodeId)
{
    if (model.getNElements() > maxElements || model.getNNodes() > maxElements * 3)
        fail("The mesh exceeds the planar study limit of 100000 elements.");
    const QString issue = RMeshSensitivity::eligibility(model);
    if (!issue.isEmpty()) throw std::runtime_error(issue.toStdString());
    const auto &stress = field(model, R_VARIABLE_STRESS_VON_MISES, R_VARIABLE_APPLY_ELEMENT, 1,
                               model.getNElements(), "Pa");
    const auto &u = field(model, R_VARIABLE_DISPLACEMENT, R_VARIABLE_APPLY_NODE, 3, model.getNNodes(), "m");
    const auto loads = pointLoads(model);
    std::vector<NodePatch> patches(model.getNNodes());
    std::vector<Stencil> cellStencils(model.getNElements());
    std::vector<bool> cellHasLoad(model.getNElements(),false);
    // After seeing the second adjacent face, replace its first-owner index with eod.
    std::map<Edge, uint> edgeOwners;
    RElementType family = R_ELEMENT_NONE;
    uint cells = 0, smallAngleCells = 0, smallestAngleElement = 0;
    double smallestAngle = std::numeric_limits<double>::max();
    StressRange allCells, structuralCells;
    std::set<uint> physicalElements;
    for (uint g = 0; g < model.getNSurfaces(); ++g)
    {
        const auto &surface = model.getSurface(g);
        for (uint j = 0; j < surface.size(); ++j)
        {
            const uint e = surface.get(j);
            const auto &el = model.getElement(e);
            if (family != R_ELEMENT_NONE && family != el.getType())
                fail("Local refinement requires one planar surface element family.");
            family = el.getType();
            const uint sides = family == R_ELEMENT_QUAD1 ? 4 : 3;
            const uint id = model.getElementPhysicalId(e);
            if (!id || id == RConstants::eod || !physicalElements.insert(id).second)
                fail("The surface element physical IDs must be present and unique.");
            const double value = stress.getValue(0,e);
            if (!std::isfinite(value) || value < 0) fail("A surface element has invalid von Mises stress.");
            for (uint k = 0; k < el.size(); ++k)
                if (loads.count(el.getNodeId(k))) { cellHasLoad[e] = true; break; }
            cellStencils[e].add(value,id,cellHasLoad[e]);
            allCells.add(value,id);
            if (!cellHasLoad[e]) structuralCells.add(value,id);
            const double size = cornerDiameter(model, el, sides);
            double minAngle = pi;
            for (uint k = 0; k < sides; ++k)
            {
                const uint n = el.getNodeId(k), prev = (k + sides - 1) % sides, next = (k + 1) % sides;
                const auto [edge, inserted] = edgeOwners.emplace(std::minmax(n, el.getNodeId(next)),e);
                if (!inserted)
                {
                    const uint other = edge->second;
                    if (other == RConstants::eod) fail("More than two surface elements share an edge.");
                    cellStencils[e].add(stress.getValue(0,other),model.getElementPhysicalId(other),cellHasLoad[other]);
                    cellStencils[other].add(value,id,cellHasLoad[e]);
                    edge->second = RConstants::eod;
                }
                const XY a = edgeDirection(model, el, k, prev, prev), b = edgeDirection(model, el, k, next, k);
                const double angle = std::atan2(std::abs(a[0]*b[1] - a[1]*b[0]), a[0]*b[0] + a[1]*b[1]);
                patches[n].angle += angle;
                minAngle = std::min(minAngle,angle);
            }
            if (minAngle < smallestAngle || (minAngle == smallestAngle && id < smallestAngleElement))
            {
                smallestAngle = minAngle;
                smallestAngleElement = id;
            }
            if (minAngle * 180 / pi < smallAngleDeg) ++smallAngleCells;
            for (uint k = 0; k < el.size(); ++k)
            {
                auto &patch = patches[el.getNodeId(k)];
                patch.sizeM = std::max(patch.sizeM, size);
                patch.minCellAngle = std::min(patch.minCellAngle,minAngle);
                patch.incident.add(value,id,cellHasLoad[e]);
                ++patch.cells;
            }
            ++cells;
        }
    }
    for (const auto &[edge, owner] : edgeOwners)
    {
        if (owner == RConstants::eod) continue;
        ++patches[edge.first].boundaryEdges;
        ++patches[edge.second].boundaryEdges;
        if (family == R_ELEMENT_TRI2)
        {
            const auto &el = model.getElement(owner);
            for (uint k = 0; k < 3; ++k)
            {
                const Edge side = std::minmax(el.getNodeId(k), el.getNodeId((k+1)%3));
                if (side == edge) patches[el.getNodeId(3+k)].boundaryMidpoint = true;
            }
        }
    }
    for (uint g = 0; g < model.getNSurfaces(); ++g)
    {
        const auto &surface = model.getSurface(g);
        for (uint j = 0; j < surface.size(); ++j)
        {
            const uint e = surface.get(j);
            const auto &el = model.getElement(e);
            for (uint k = 0; k < el.size(); ++k) patches[el.getNodeId(k)].stencil.include(cellStencils[e]);
        }
    }
    markInPlaneConstraints(model, patches);
    double xmin, xmax, ymin, ymax, zmin, zmax;
    model.findNodeLimits(xmin, xmax, ymin, ymax, zmin, zmax);
    const double maxRadius = std::max(xmax-xmin, ymax-ymin) / 2;
    std::set<uint> physicalNodes;
    std::vector<uint> corners, refinementCandidates, loadHotspots;
    const double structuralPeak = std::max(0.0,structuralCells.high);
    double maxU = -1;
    uint maxUId = 0, requestedNode = RConstants::eod, freeNode = RConstants::eod;
    for (uint n = 0; n < model.getNNodes(); ++n)
    {
        const uint id = model.getNodePhysicalId(n);
        if (!id || id == RConstants::eod || !physicalNodes.insert(id).second)
            fail("The physical node IDs must be present and unique.");
        if (id == requestedNodeId) requestedNode = n;
        const double magnitude = std::hypot(u.getValue(0,n), u.getValue(1,n), u.getValue(2,n));
        if (!std::isfinite(magnitude)) fail("A nodal displacement is not finite.");
        if (magnitude > maxU || (magnitude == maxU && id < maxUId)) { maxU = magnitude; maxUId = id; }
        const auto &fan = patches[n];
        if (fan.boundaryEdges && fan.boundaryEdges != 2) fail("The planar boundary branches at a vertex.");
        if (fan.reentrant()) corners.push_back(n);
        if (loads.count(n))
        {
            if (fan.stencil.all.qualifies(allCells.high)) loadHotspots.push_back(n);
            continue;
        }
        if (fan.incident.structural.highId && fan.stencil.structural.qualifies(structuralPeak)) refinementCandidates.push_back(n);
        if (!fan.constrainedX && !fan.constrainedY && !fan.reentrant()
            && (freeNode == RConstants::eod || id < model.getNodePhysicalId(freeNode))) freeNode = n;
    }
    std::sort(corners.begin(), corners.end(), [&](uint a, uint b) {
        const double peakA = patches[a].incident.range(loads.count(a) != 0).high;
        const double peakB = patches[b].incident.range(loads.count(b) != 0).high;
        if (peakA != peakB) return peakA > peakB;
        return model.getNodePhysicalId(a) < model.getNodePhysicalId(b);
    });
    QJsonArray entries;
    for (size_t i = 0; i < std::min(corners.size(), maxReportedCorners); ++i)
    {
        const uint n = corners[i];
        entries.append(patchMeasurement(model,n,patches[n],loads,maxRadius));
    }
    QJsonObject result{{"surfaceElements", double(cells)}, {"nodeCount", double(model.getNNodes())},
        {"surfaceFamily", family == R_ELEMENT_TRI1 ? "TRI1" : family == R_ELEMENT_TRI2 ? "TRI2" : "QUAD1"},
        {"globalPeakVonMisesPa", allCells.high}, {"globalPeakElementPhysicalId", double(allCells.highId)},
        {"maxDisplacementM", maxU}, {"maxDisplacementNodePhysicalId", double(maxUId)},
        {"loadedPointNodeCount", double(loads.size())}, {"cornerCount", double(corners.size())},
        {"cornersTruncated", corners.size() > maxReportedCorners}, {"corners", entries}, {"maxRadiusM", maxRadius},
        {"meshQuality", QJsonObject{{"minCellAngleDeg", smallestAngle * 180 / pi},
            {"minAngleElementPhysicalId", double(smallestAngleElement)}, {"smallAngleThresholdDeg", smallAngleDeg},
            {"smallAngleSurfaceElements",double(smallAngleCells)}}},
        {"indicator", QJsonObject{{"quantity", "range of stored elemental von Mises stress (Pa) over incident faces and their edge neighbors"},
            {"minimumRelativeStressJump", minimumLocalJumpFraction}, {"minimumReferenceJumpFraction", minimumReferenceJumpFraction},
            {"structuralReferencePeakPa", structuralPeak}, {"pointLoadReferencePeakPa",allCells.high},
            {"highRelativeStressJump",0.5}, {"highReferenceJumpFraction",0.20}}},
        {"qualifyingStructuralNodeCount", double(refinementCandidates.size())},
        {"refinementCandidates", rankedCandidates(model,refinementCandidates,patches,loads,maxRadius,structuralPeak,false)},
        {"qualifyingPointLoadNodeCount", double(loadHotspots.size())},
        {"pointLoadHotspots", rankedCandidates(model,loadHotspots,patches,loads,maxRadius,allCells.high,true)},
        {"interpretation", "Stress variation is a heuristic for selecting a local verification solve. A certified error requires a separate estimator. "
         "At structural nodes, peakVonMisesPa uses directly adjacent surface cells after excluding every cell touching a point load. "
         "An empty structural patch has a null peak. At a point load the peak uses all directly adjacent cells. rawIncidentPeakVonMisesPa always includes all adjacent cells. "
         "The extended stencil applies the same load filter to the adjacent cells and their edge neighbors. The relative jump "
         "is the stress range divided by the stencil peak. localSizeM is the largest incident corner-to-corner cell diameter. "
         "A small cell angle flags element shape. Material interfaces can have physical stress jumps. Sharp corners, clamps and point forces can produce mesh-dependent peaks. "
         "Compare local stress and size at the same physical node separately from reference displacement. Two meshes show sensitivity only."}};
    if (requestedNodeId)
    {
        if (requestedNode == RConstants::eod) fail("The requested physical node is absent from the solved mesh.");
        const uint n = requestedNode;
        auto measured = patchMeasurement(model,n,patches[n],loads,maxRadius);
        const bool atLoad = loads.count(n) != 0;
        addIndicator(measured,patches[n].stencil.range(atLoad),
                     atLoad ? allCells.high : structuralPeak,atLoad);
        const auto displacement = nodeMeasurement(model,u,n);
        measured.insert("displacementM", displacement.value("displacementM"));
        measured.insert("magnitudeM", displacement.value("magnitudeM"));
        result.insert("assessedNode", measured);
    }
    if (loads.size() == 1)
    {
        const auto &[n, f] = *loads.begin();
        auto load = nodeMeasurement(model, u, n);
        load.insert("forceN", QJsonArray{f[0],f[1],f[2]});
        load.insert("constrainedXY", QJsonArray{patches[n].constrainedX,patches[n].constrainedY});
        if (patches[n].cells) load.insert("adjacentPeakVonMisesPa", patches[n].incident.all.high);
        result.insert("loadedNode", load);
    }
    // A geometric point with stable identity allows a displacement comparison away from the point force.
    uint reference = RConstants::eod;
    for (uint g = 0; g < model.getNPoints(); ++g)
    {
        const auto &point = model.getPoint(g);
        if (point.size() != 1) continue;
        const uint n = model.getElement(point.get(0)).getNodeId(0);
        const auto &fan = patches[n];
        if (loads.count(n) || fan.constrainedX || fan.constrainedY || fan.reentrant()) continue;
        if (reference == RConstants::eod || model.getNodePhysicalId(n) < model.getNodePhysicalId(reference))
            reference = n;
    }
    if (reference == RConstants::eod) reference = freeNode;
    if (reference != RConstants::eod) result.insert("comparisonNode", nodeMeasurement(model,u,reference));
    return result;
}
}

bool AgentPlanarResults::assess(const RModel &solved, QJsonObject &assessment, QString &error, uint nodePhysicalId)
{
    try
    {
        assessment = inspect(solved,nodePhysicalId);
        error.clear();
        return true;
    }
    catch (const std::exception &e) { error = QString::fromUtf8(e.what()); }
    catch (const RError &) { error = QStringLiteral("The planar result model contains invalid data."); }
    return false;
}

bool AgentPlanarResults::refine(const RModel &solved, const QJsonObject &arguments, RModel &candidate,
                                QJsonObject &summary, QString &error)
{
    try
    {
        const double requestedId = arguments.value("nodePhysicalId").toDouble(0);
        const double radius = arguments.value("radiusM").toDouble(0);
        if (arguments.size() != 2 || !std::isfinite(requestedId) || requestedId < 1 || requestedId >= RConstants::eod
            || requestedId != std::floor(requestedId) || !std::isfinite(radius) || radius <= 0)
            fail("Specify exactly a positive nodePhysicalId integer and a positive finite radiusM.");
        const auto assessment = inspect(solved,static_cast<uint>(requestedId));
        if (radius > assessment.value("maxRadiusM").toDouble())
            fail("radiusM exceeds the maximum local radius reported for this mesh.");
        const auto measured = assessment.value("assessedNode").toObject();
        const auto xyz = measured.value("positionM").toArray();
        const RR3Vector center(xyz[0].toDouble(), xyz[1].toDouble(), xyz[2].toDouble());
        RModel refined = RMeshSensitivity::refineLocal(solved, center, radius, maxElements);

        uint changedParents = 0;
        double furthestChangedVertex = 0;
        for (uint g = 0; g < solved.getNSurfaces(); ++g)
        {
            const auto &group = solved.getSurface(g);
            for (uint j = 0; j < group.size(); ++j)
            {
                const uint e = group.get(j);
                const auto &old = solved.getElement(e);
                if (old == refined.getElement(e)) continue;
                ++changedParents;
                for (uint k = 0; k < old.size(); ++k)
                {
                    const auto &v = solved.getNode(old.getNodeId(k));
                    furthestChangedVertex = std::max(furthestChangedVertex, std::hypot(v.getX()-center[0], v.getY()-center[1]));
                }
            }
        }
        const uint before = solved.getNElements(R_ENTITY_GROUP_SURFACE), after = refined.getNElements(R_ENTITY_GROUP_SURFACE);
        if (!changedParents || after <= before || refined.getNNodes() <= solved.getNNodes() || refined.getNVariables())
            fail("Local subdivision did not produce a new unsolved surface mesh.");
        QJsonObject receipt{{"nodePhysicalId", requestedId}, {"positionM", xyz}, {"radiusM", radius},
            {"beforeLocalSizeM", measured.value("localSizeM")}, {"beforePeakVonMisesPa", measured.value("peakVonMisesPa")},
            {"beforePeakElementPhysicalId", measured.value("peakElementPhysicalId")},
            {"beforeRawIncidentPeakVonMisesPa", measured.value("rawIncidentPeakVonMisesPa")},
            {"beforeRawIncidentPeakElementPhysicalId", measured.value("rawIncidentPeakElementPhysicalId")},
            {"beforeStencilPeakVonMisesPa", measured.value("stencilPeakVonMisesPa")},
            {"beforeStencilPeakElementPhysicalId", measured.value("stencilPeakElementPhysicalId")},
            {"peakIncludesPointLoadCells", measured.value("peakIncludesPointLoadCells")},
            {"nearPointLoad", measured.value("nearPointLoad")},
            {"beforeSurfaceElements", double(before)}, {"afterSurfaceElements", double(after)},
            {"changedParentSurfaceElements", double(changedParents)}, {"unchangedParentSurfaceElements", double(before-changedParents)},
            {"furthestChangedParentNodeDistanceM", furthestChangedVertex}, {"addedNodes", double(refined.getNNodes()-solved.getNNodes())}};
        refined.setName(solved.getName() + QStringLiteral(" (local refinement)"));
        candidate = refined;
        summary = receipt;
        error.clear();
        return true;
    }
    catch (const std::exception &e) { error = QString::fromUtf8(e.what()); }
    catch (const RError &) { error = QStringLiteral("The planar result model could not be refined."); }
    return false;
}
