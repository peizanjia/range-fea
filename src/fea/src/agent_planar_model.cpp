#include "agent_planar_model.h"
#include "planar_region.h"

#include <rmodel_command_service.h>

#include <QJsonArray>
#include <QLineF>
#include <QPolygonF>
#include <QSet>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <set>
#include <vector>

namespace
{
constexpr int maxVertices = 32;
constexpr double geometryTolerance = 1e-9; // relative to the polygon's largest span

struct Specification
{
    QPolygonF vertices;
    double span = 0;
};

bool finiteNumber(const QJsonValue &value)
{
    return value.isDouble() && std::isfinite(value.toDouble());
}

bool finitePair(const QJsonValue &value)
{
    const auto pair = value.toArray();
    return pair.size() == 2 && finiteNumber(pair[0]) && finiteNumber(pair[1]);
}

double cross(const QPointF &a, const QPointF &b)
{
    return a.x() * b.y() - a.y() * b.x();
}

double distanceToSegment(const QPointF &point, const QPointF &start, const QPointF &end)
{
    const QPointF edge = end - start;
    const double fraction = std::clamp(QPointF::dotProduct(point - start, edge)
                                       / QPointF::dotProduct(edge, edge), 0.0, 1.0);
    return QLineF(point, start + fraction * edge).length();
}

bool simplePolygon(const QPolygonF &vertices, double span)
{
    QPolygonF polygon;
    for (const auto &vertex : vertices) polygon.append((vertex - vertices.first()) / span);
    const int n = polygon.size();
    double twiceArea = 0.0;
    for (int i = 0; i < n; ++i)
    {
        const QPointF a = polygon[i], b = polygon[(i + 1) % n], c = polygon[(i + 2) % n];
        const double ab = QLineF(a, b).length(), bc = QLineF(b, c).length();
        if (ab <= geometryTolerance || bc <= geometryTolerance
            || std::abs(cross(b - a, c - b)) <= geometryTolerance * ab * bc) return false;
        twiceArea += cross(a, b);
    }
    if (std::abs(twiceArea) <= geometryTolerance) return false;
    for (int i = 0; i < n; ++i)
    {
        const QPointF a = polygon[i], b = polygon[(i + 1) % n];
        for (int j = i + 2; j < n; ++j)
        {
            if (i == 0 && j == n - 1) continue;
            const QPointF c = polygon[j], d = polygon[(j + 1) % n];
            if (QLineF(a, b).intersects(QLineF(c, d), nullptr) == QLineF::BoundedIntersection
                || distanceToSegment(a, c, d) <= geometryTolerance
                || distanceToSegment(b, c, d) <= geometryTolerance
                || distanceToSegment(c, a, b) <= geometryTolerance
                || distanceToSegment(d, a, b) <= geometryTolerance) return false;
        }
    }
    return true;
}

QString validateMaterial(const QJsonValue &value)
{
    if (value.isUndefined()) return {};
    const auto material = value.toObject();
    if (material.size() != 3 || !finiteNumber(material.value("youngModulusPa"))
        || material.value("youngModulusPa").toDouble() <= 0 || !finiteNumber(material.value("densityKgM3"))
        || material.value("densityKgM3").toDouble() <= 0 || !finiteNumber(material.value("poissonRatio"))
        || material.value("poissonRatio").toDouble() <= -1 || material.value("poissonRatio").toDouble() >= 0.5)
        return QStringLiteral("material requires finite youngModulusPa > 0, densityKgM3 > 0 and -1 < poissonRatio < 0.5.");
    return {};
}

QString validateBoundaries(const QJsonValue &value, int vertexCount)
{
    if (value.isUndefined()) return {};
    if (!value.isArray() || value.toArray().size() > 3 * vertexCount)
        return QStringLiteral("boundaries must be an array with at most one condition of each kind per target.");
    struct VertexState
    {
        std::array<std::optional<double>, 3> displacement{};
        std::array<bool, 3> loaded{};
    };
    std::vector<VertexState> states(vertexCount);
    std::set<std::pair<int, bool>> seen;
    for (const auto &entry : value.toArray())
    {
        const auto boundary = entry.toObject();
        const bool edge = boundary.contains("edgeIndex");
        const int index = boundary.value(edge ? "edgeIndex" : "vertexIndex").toInt(-1);
        const auto kind = boundary.value("kind").toString();
        const bool force = kind == "force";
        if (boundary.size() != 3 || edge == boundary.contains("vertexIndex") || index < 0 || index >= vertexCount
            || (kind != "displacement" && !force) || (force && edge))
            return QStringLiteral("Use a valid zero-based edgeIndex or vertexIndex, kind and values. Forces require a vertex.");
        if (!seen.emplace(edge ? index + vertexCount : index, force).second)
            return QStringLiteral("Each target accepts a single boundary condition of each kind.");
        const auto values = boundary.value("values").toArray();
        if (values.size() != 3 || std::all_of(values.begin(), values.end(), [](const QJsonValue &v) { return v.isNull(); }))
            return QStringLiteral("values requires three XYZ components in SI units with at least one enabled axis.");
        for (int axis = 0; axis < 3; ++axis)
        {
            if (values[axis].isNull()) continue;
            if (!finiteNumber(values[axis])) return QStringLiteral("Each boundary component must be finite or null.");
            const double magnitude = values[axis].toDouble();
            if (axis == 2 && magnitude != 0)
                return QStringLiteral("The planar face constrains Z. Use in-plane boundary values.");
            for (int endpoint = 0; endpoint < (edge ? 2 : 1); ++endpoint)
            {
                auto &state = states[(index + endpoint) % vertexCount];
                if (force)
                {
                    if (magnitude == 0) continue;
                    if (state.displacement[axis].has_value())
                        return QStringLiteral("A nonzero force acts on a prescribed displacement component.");
                    state.loaded[axis] = true;
                }
                else
                {
                    if (state.loaded[axis])
                        return QStringLiteral("A prescribed displacement conflicts with a nonzero force on the same component.");
                    if (state.displacement[axis].has_value() && *state.displacement[axis] != magnitude)
                        return QStringLiteral("Incompatible displacements meet at a polygon vertex.");
                    state.displacement[axis] = magnitude;
                }
            }
        }
    }
    return {};
}

QString parse(const QJsonObject &p, Specification &spec)
{
    static const QSet<QString> fields{"name", "verticesM", "thicknessM", "targetEdgeLengthM", "material", "boundaries"};
    for (auto i = p.begin(); i != p.end(); ++i)
        if (!fields.contains(i.key())) return QStringLiteral("Unknown planar model field %1.").arg(i.key());
    const QString name = p.value("name").toString();
    if (name.trimmed().isEmpty() || name.size() > 80 || name != name.trimmed()
        || name == "." || name == ".." || name.endsWith('.') ||
        std::any_of(name.begin(), name.end(), [](QChar ch) {
            return !ch.isPrint() || QStringLiteral("/\\:*?\"<>|").contains(ch);
        }))
        return QStringLiteral("Use a model name of 1 to 80 printable characters without path characters.");
    const auto vertices = p.value("verticesM").toArray();
    if (vertices.size() < 3 || vertices.size() > maxVertices)
        return QStringLiteral("verticesM requires 3 to 32 ordered XY vertices in metres.");
    for (const auto &value : vertices)
    {
        if (!finitePair(value)) return QStringLiteral("Each polygon vertex must contain two finite coordinates in metres.");
        const auto xy = value.toArray();
        spec.vertices.append(QPointF(xy[0].toDouble(), xy[1].toDouble()));
    }
    const auto bounds = spec.vertices.boundingRect();
    spec.span = std::max(bounds.width(), bounds.height());
    if (!std::isfinite(spec.span) || spec.span <= 0 || !simplePolygon(spec.vertices, spec.span))
        return QStringLiteral("Use a simple polygon with distinct corners, nonzero area and no intersecting or overlapping edges.");

    for (const auto key : {"thicknessM", "targetEdgeLengthM"})
        if (!finiteNumber(p.value(key)) || p.value(key).toDouble() <= 0)
            return QStringLiteral("%1 must be positive and finite.").arg(QString::fromLatin1(key));
    if (spec.span / p.value("targetEdgeLengthM").toDouble() > 32.0)
        return QStringLiteral("The initial mesh supports at most 32 target edges across the polygon span.");
    const auto materialError = validateMaterial(p.value("material"));
    if (!materialError.isEmpty()) return materialError;
    return validateBoundaries(p.value("boundaries"), spec.vertices.size());
}

QPointF position(const RModel &mesh, uint node)
{
    const auto &xyz = mesh.getNode(node);
    return {xyz.getX(), xyz.getY()};
}

bool matchesEdge(const RModel &mesh, const RLine &group, const QPointF &a, const QPointF &b, double span)
{
    const QPointF edge = (b - a) / span;
    bool hasStart = false, hasEnd = false;
    for (uint i = 0; i < group.size(); ++i)
    {
        const auto &element = mesh.getElement(group.get(i));
        for (uint j = 0; j < element.size(); ++j)
        {
            const QPointF p = (position(mesh, element.getNodeId(j)) - a) / span;
            if (distanceToSegment(p, {}, edge) > geometryTolerance) return false;
            hasStart |= QLineF({}, p).length() <= geometryTolerance;
            hasEnd |= QLineF(edge, p).length() <= geometryTolerance;
        }
    }
    return hasStart && hasEnd;
}

QString targetId(uint physicalId)
{
    return QStringLiteral("g:%1").arg(physicalId);
}

bool mapTargets(const RModel &mesh, const Specification &spec, QJsonArray &edges, QJsonArray &vertices, QString &error)
{
    QSet<uint> usedLines, usedPoints;
    for (int i = 0; i < spec.vertices.size(); ++i)
    {
        const QPointF a = spec.vertices[i], b = spec.vertices[(i + 1) % spec.vertices.size()];
        QJsonObject edge, vertex;
        for (uint line = 0; line < mesh.getNLines(); ++line)
        {
            if (!matchesEdge(mesh, mesh.getLine(line), a, b, spec.span)) continue;
            if (!edge.isEmpty() || usedLines.contains(line))
            {
                error = QStringLiteral("Polygon edge %1 has an ambiguous mesh target.").arg(i);
                return false;
            }
            usedLines.insert(line);
            edge = {{"edgeIndex", i}, {"targetId", targetId(mesh.getLine(line).getPhysicalId())}};
        }
        for (uint point = 0; point < mesh.getNPoints(); ++point)
        {
            const auto &group = mesh.getPoint(point);
            if (group.size() != 1) continue;
            const auto &element = mesh.getElement(group.get(0));
            if (element.getType() != R_ELEMENT_POINT || element.size() != 1) continue;
            const uint node = element.getNodeId(0);
            if (QLineF({}, (position(mesh, node) - a) / spec.span).length() > geometryTolerance) continue;
            if (!vertex.isEmpty() || usedPoints.contains(point))
            {
                error = QStringLiteral("Polygon vertex %1 has an ambiguous mesh target.").arg(i);
                return false;
            }
            usedPoints.insert(point);
            vertex = {{"vertexIndex", i}, {"targetId", targetId(group.getPhysicalId())},
                      {"nodePhysicalId", double(mesh.getNodePhysicalId(node))}};
        }
        if (edge.isEmpty() || vertex.isEmpty())
        {
            error = QStringLiteral("Could not locate polygon vertex %1 and its outgoing edge on the generated mesh.").arg(i);
            return false;
        }
        edges.append(edge);
        vertices.append(vertex);
    }
    return true;
}

bool apply(RModel &model, const QString &command, const QJsonObject &parameters, QString &error)
{
    const auto preview = RModelCommandService::preview(model, command, parameters);
    if (!preview.valid) { error = preview.message; return false; }
    model = preview.candidate;
    return true;
}
}

bool AgentPlanarModel::validateArguments(const QJsonObject &arguments, QString &error)
{
    Specification spec;
    error = parse(arguments, spec);
    return error.isEmpty();
}

bool AgentPlanarModel::create(const QJsonObject &arguments, RModel &candidate, QJsonObject &summary, QString &error)
{
    Specification spec;
    error = parse(arguments, spec);
    if (!error.isEmpty()) return false;
    RModel mesh;
    mesh.setName(arguments.value("name").toString());
    mesh.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
    QPainterPath outline;
    outline.addPolygon(spec.vertices);
    outline.closeSubpath();
    if (!PlanarRegion::append(mesh, outline, &error, arguments.value("targetEdgeLengthM").toDouble(),
                              PlanarRegion::ElementFamily::Tri1, PlanarRegion::Backend::Native)) return false;
    if (mesh.getNSurfaces() != 1 || mesh.getNLines() != uint(spec.vertices.size())
        || mesh.getNPoints() != uint(spec.vertices.size()))
    {
        error = QStringLiteral("The native mesher could not preserve each polygon edge and vertex as a distinct target.");
        return false;
    }
    mesh.getSurface(0).setThickness(arguments.value("thicknessM").toDouble());
    const QString face = targetId(mesh.getSurface(0).getPhysicalId());
    QJsonArray edges, vertices;
    if (!mapTargets(mesh, spec, edges, vertices, error)) return false;
    const QJsonObject targets{{"face", QJsonObject{{"targetId", face}}}, {"edges", edges}, {"vertices", vertices}};
    const auto material = arguments.value("material");
    if (material.isObject())
    {
        auto parameters = material.toObject();
        parameters.insert("targetId", face);
        parameters.insert("name", "Linear elastic solid");
        parameters.insert("thermalExpansionPerK", 0);
        if (!apply(mesh, "entity.material.set", parameters, error)) return false;
    }
    QJsonArray boundaries;
    for (const auto &entry : arguments.value("boundaries").toArray())
    {
        const auto boundary = entry.toObject();
        auto target = boundary.contains("edgeIndex") ? edges.at(boundary.value("edgeIndex").toInt()).toObject()
                                                     : vertices.at(boundary.value("vertexIndex").toInt()).toObject();
        const auto kind = boundary.value("kind");
        const auto values = boundary.value("values");
        const QString unit = kind.toString() == "displacement" ? QStringLiteral("m") : QStringLiteral("N");
        if (!apply(mesh, "entity.boundary.set", {{"targetId", target.value("targetId")}, {"kind", kind},
                                                 {"values", values}, {"unit", unit}}, error)) return false;
        target.insert("kind", kind);
        target.insert("values", values);
        target.insert("unit", unit);
        boundaries.append(target);
    }
    candidate = mesh;
    summary = {{"parameters", arguments}, {"meshBackend", "native"}, {"elementFamily", "TRI1"},
               {"formulation", "plane-stress"}, {"nodes", double(mesh.getNNodes())},
               {"surfaceElements", double(mesh.getSurface(0).size())}, {"targets", targets},
               {"material", material.isObject() ? material : QJsonValue(QJsonValue::Null)}, {"boundaries", boundaries}};
    return true;
}
