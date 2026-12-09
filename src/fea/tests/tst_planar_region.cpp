#include <QtTest>
#include <QElapsedTimer>
#include <QTemporaryDir>
#include <rmesh_sensitivity.h>
#include <rml_model.h>
#include "agent_planar_model.h"
#include "planar_region.h"
#include "planar_gmsh.h"
#include <array>
#include <cmath>
#include <map>
#include <limits>
#include <set>

namespace
{
QJsonObject boundary(const QString &indexField, int index, const QString &kind, const QJsonArray &values)
{
    return {{indexField, index}, {"kind", kind}, {"values", values}};
}

double cross(const QPointF &a,const QPointF &b) { return a.x()*b.y()-a.y()*b.x(); }
QPointF point(const RModel &model,uint id) { return {model.getNode(id).getX(),model.getNode(id).getY()}; }
double surfaceArea(const RModel &model)
{
    double area=0;
    for (uint i=0;i<model.getNElements();++i)
    {
        const auto &element=model.getElement(i);
        const bool quad=element.getType()==R_ELEMENT_QUAD1;
        if (element.getType() != R_ELEMENT_TRI1 && element.getType() != R_ELEMENT_TRI2 && !quad) continue;
        const QPointF a=point(model,element.getNodeId(0));
        for (uint j=1;j<(quad ? 3u : 2u);++j)
            area+=cross(point(model,element.getNodeId(j))-a,point(model,element.getNodeId(j+1))-a)/2;
    }
    return area;
}
struct Quality { double minimumAngle=180,maximumAspect=0; uint triangles=0,good=0; };
Quality meshQuality(const RModel &model)
{
    Quality quality;
    for (uint i=0;i<model.getNElements();++i)
    {
        const auto &element=model.getElement(i);
        if (element.getType()!=R_ELEMENT_TRI1 && element.getType()!=R_ELEMENT_TRI2) continue;
        ++quality.triangles;
        std::array<QPointF,3> p;
        for (int n=0;n<3;++n) p[n]=point(model,element.getNodeId(n));
        double minimum=180,longestSquared=0;
        for (int n=0;n<3;++n)
        {
            const QPointF a=p[(n+1)%3]-p[n],b=p[(n+2)%3]-p[n];
            minimum=std::min(minimum,std::atan2(std::abs(cross(a,b)),QPointF::dotProduct(a,b))*180/std::acos(-1.0));
            longestSquared=std::max(longestSquared,QPointF::dotProduct(a,a));
        }
        quality.minimumAngle=std::min(quality.minimumAngle,minimum);
        quality.maximumAspect=std::max(quality.maximumAspect,longestSquared/std::abs(cross(p[1]-p[0],p[2]-p[0])));
        if (minimum>=20-1e-6) ++quality.good;
    }
    return quality;
}
void verifyMesh(const RModel &model,const QPainterPath &region)
{
    // Qt's raw contains() has an absolute-coordinate tolerance; classify in a
    // scaled local frame so SI-sized holes do not move the effective boundary.
    const auto bounds=region.boundingRect();
    const double scale=4096/std::max(bounds.width(),bounds.height());
    const QPainterPath classification=QTransform::fromScale(scale,scale).map(
        QTransform::fromTranslate(-bounds.left(),-bounds.top()).map(region));
    using Edge=std::pair<uint,uint>;
    std::map<Edge,uint> edges;
    std::set<uint> surfaceNodes;
    for (uint i=0;i<model.getNElements();++i)
    {
        const auto &element=model.getElement(i);
        const bool quad=element.getType()==R_ELEMENT_QUAD1;
        if (element.getType() != R_ELEMENT_TRI1 && element.getType() != R_ELEMENT_TRI2 && !quad) continue;
        const uint count=quad ? 4 : 3;
        std::array<QPointF,4> p;
        for (uint j=0;j<count;++j)
        {
            p[j]=point(model,element.getNodeId(j)); surfaceNodes.insert(element.getNodeId(j));
            if (element.getType()==R_ELEMENT_TRI2)
            {
                const uint middle=element.getNodeId(3+j); surfaceNodes.insert(middle);
                ++edges[std::minmax(element.getNodeId(j),middle)];
                ++edges[std::minmax(middle,element.getNodeId((j+1)%3))];
            }
            else ++edges[std::minmax(element.getNodeId(j),element.getNodeId((j+1)%count))];
        }
        if (quad)
        {
            for (uint j=0;j<4;++j) QVERIFY(cross(p[(j+1)%4]-p[j],p[(j+3)%4]-p[j])>0);
            for (int u=1;u<8;++u) for (int v=1;v<8;++v)
            {
                const double a=u/8.,b=v/8.;
                const QPointF sample=(1-a)*(1-b)*p[0]+a*(1-b)*p[1]+a*b*p[2]+(1-a)*b*p[3];
                QVERIFY2(classification.contains((sample-bounds.topLeft())*scale),"Quad enters excluded region");
            }
        }
        else
        {
            QVERIFY(cross(p[1]-p[0],p[2]-p[0]) > 0);
            // Interior quadrature samples detect triangles crossing a hole or notch.
            for (int a=1;a<7;++a) for (int b=1;a+b<8;++b)
            {
                const QPointF sample=(p[0]*a+p[1]*b+p[2]*(8-a-b))/8;
                QVERIFY2(classification.contains((sample-bounds.topLeft())*scale),qPrintable(QStringLiteral("Triangle %1 enters excluded region at (%2,%3); vertices (%4,%5),(%6,%7),(%8,%9)")
                    .arg(i).arg(sample.x(),0,'g',16).arg(sample.y(),0,'g',16)
                    .arg(p[0].x(),0,'g',16).arg(p[0].y(),0,'g',16).arg(p[1].x(),0,'g',16).arg(p[1].y(),0,'g',16).arg(p[2].x(),0,'g',16).arg(p[2].y(),0,'g',16)));
            }
        }
    }
    QVERIFY(!surfaceNodes.empty());
    std::set<Edge> lines;
    for (uint i=0;i<model.getNElements();++i)
    {
        const auto &element=model.getElement(i);
        if (element.getType() == R_ELEMENT_TRUSS1 || element.getType() == R_ELEMENT_TRUSS2)
        {
            const auto check=[&](uint a,uint b) {
                const Edge edge=std::minmax(a,b);
                QVERIFY(lines.insert(edge).second);
                QCOMPARE(edges[edge],1u);
            };
            if (element.getType()==R_ELEMENT_TRUSS2)
            { check(element.getNodeId(0),element.getNodeId(2)); check(element.getNodeId(2),element.getNodeId(1)); }
            else check(element.getNodeId(0),element.getNodeId(1));
        }
        if (element.getType() == R_ELEMENT_POINT) QVERIFY(surfaceNodes.count(element.getNodeId(0)));
    }
    for (const auto &edge : edges)
    {
        QVERIFY(edge.second == 1 || edge.second == 2);
        QCOMPARE(lines.count(edge.first),edge.second == 1 ? size_t(1) : size_t(0));
        // No surface node may sit inside an unsplit edge (a hanging node).
        const QPointF a=point(model,edge.first.first),b=point(model,edge.first.second),d=b-a;
        for (uint n : surfaceNodes)
        {
            if (n == edge.first.first || n == edge.first.second) continue;
            const QPointF v=point(model,n)-a;
            const double t=QPointF::dotProduct(v,d)/QPointF::dotProduct(d,d);
            QVERIFY2(!(t>1e-8 && t<1-1e-8 && std::abs(cross(d,v))<1e-10*QPointF::dotProduct(d,d)),"Hanging node on surface edge");
        }
    }
}
}

class PlanarRegionTest : public QObject
{
    Q_OBJECT
private slots:
    void agentCreatesCoarseLWithFreeLoadedVertex()
    {
        RModel model;
        QJsonObject summary;
        QString error;
        const QJsonObject input{{"name", "L plate"},
            {"verticesM", QJsonArray{QJsonArray{0, 0}, QJsonArray{0.12, 0}, QJsonArray{0.12, 0.04},
                                     QJsonArray{0.04, 0.04}, QJsonArray{0.04, 0.12}, QJsonArray{0, 0.12}}},
            {"thicknessM", 0.005}, {"targetEdgeLengthM", 0.015},
            {"material", QJsonObject{{"youngModulusPa", 2.1e11}, {"poissonRatio", 0.3}, {"densityKgM3", 7850}}},
            {"boundaries", QJsonArray{
                 boundary("edgeIndex", 0, "displacement", {0, 0, QJsonValue::Null}),
                 boundary("vertexIndex", 4, "force", {QJsonValue::Null, -1000, QJsonValue::Null})}}};
        QVERIFY2(AgentPlanarModel::create(input, model, summary, error), qPrintable(error));
        QCOMPARE(model.getProblemTaskTree().getProblemTypeMask(), RProblemTypeMask(R_PROBLEM_STRESS));
        QCOMPARE(model.getNSurfaces(), 1u);
        QCOMPARE(model.getNLines(), 6u);
        QCOMPARE(model.getNPoints(), 6u);
        QVERIFY(std::abs(surfaceArea(model) - 0.008) < 1e-12);
        const auto &surface = model.getSurface(0);
        QCOMPARE(surface.getStructuralFormulation(), RElementFormulation::PlaneStress);
        QCOMPARE(surface.getThickness(), 0.005);
        const auto &material = surface.getMaterial();
        const auto modulus = material.findPosition(RMaterialProperty::ModulusOfElasiticity);
        QVERIFY(modulus < material.size());
        QCOMPARE(material.get(modulus).getValue(0), 2.1e11);
        const auto &uz = surface.getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
        QVERIFY(uz.getComponent(uz.findComponentPosition(R_VARIABLE_DISPLACEMENT_Z)).getEnabled());
        QCOMPARE(summary.value("surfaceElements").toInt(), int(surface.size()));
        QCOMPARE(summary.value("nodes").toInt(), int(model.getNNodes()));
        const auto targets = summary.value("targets").toObject();
        const auto fixed = targets.value("edges").toArray().at(0).toObject();
        const auto loaded = targets.value("vertices").toArray().at(4).toObject();
        const uint load = model.findNodePositionByPhysicalId(loaded.value("nodePhysicalId").toInt());
        QVERIFY(load < model.getNNodes());
        QVERIFY(QLineF(point(model, load), {.04, .12}).length() < 1e-12);
        uint supports = 0, loads = 0;
        for (uint i = 0; i < model.getNLines(); ++i)
        {
            const auto &line = model.getLine(i);
            if (!line.hasBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT)) continue;
            ++supports;
            QCOMPARE(fixed.value("targetId").toString(), QString("g:%1").arg(line.getPhysicalId()));
            const auto &bc = line.getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
            for (auto component : {R_VARIABLE_DISPLACEMENT_X, R_VARIABLE_DISPLACEMENT_Y})
            {
                const auto &value = bc.getComponent(bc.findComponentPosition(component));
                QVERIFY(value.getEnabled());
                QCOMPARE(value.getValue(0), 0.0);
            }
            for (uint j = 0; j < line.size(); ++j)
            {
                const auto &edge = model.getElement(line.get(j));
                for (uint k = 0; k < edge.size(); ++k)
                {
                    QVERIFY(edge.getNodeId(k) != load);
                    QVERIFY(std::abs(model.getNode(edge.getNodeId(k)).getY()) < 1e-12);
                }
            }
        }
        for (uint i = 0; i < model.getNPoints(); ++i)
        {
            const auto &group = model.getPoint(i);
            if (!group.hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE)) continue;
            ++loads;
            QCOMPARE(loaded.value("targetId").toString(), QString("g:%1").arg(group.getPhysicalId()));
            QCOMPARE(model.getElement(group.get(0)).getNodeId(0), load);
            const auto &bc = group.getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
            const auto &fy = bc.getComponent(bc.findComponentPosition(R_VARIABLE_FORCE_Y));
            QVERIFY(fy.getEnabled());
            QCOMPARE(fy.getValue(0), -1000.0);
        }
        QCOMPARE(supports, 1u);
        QCOMPARE(loads, 1u);
        QVERIFY2(RMeshSensitivity::eligibility(model).isEmpty(), qPrintable(RMeshSensitivity::eligibility(model)));
    }

    void agentCreatesCustomPolygonAndRejectsInvalidRecipesAtomically()
    {
        const QJsonValue off = QJsonValue::Null;
        const auto fixX = boundary("edgeIndex", 1, "displacement", {0, off, off});
        const auto fixY = boundary("edgeIndex", 2, "displacement", {off, 0, off});
        const auto load = boundary("vertexIndex", 3, "force", {20, off, off});
        const QJsonObject material{{"youngModulusPa", 1e9}, {"poissonRatio", 0.28}, {"densityKgM3", 1800}};
        const QJsonObject input{{"name", "Sloping plate"},
            {"verticesM", QJsonArray{QJsonArray{2, 3}, QJsonArray{1, 4}, QJsonArray{3, 6}, QJsonArray{4, 5}}},
            {"thicknessM", 0.02}, {"targetEdgeLengthM", 0.4}, {"material", material},
            {"boundaries", QJsonArray{load, fixX, fixY}}};
        RModel model;
        QJsonObject summary;
        QString error;
        QVERIFY2(AgentPlanarModel::validateArguments(input, error), qPrintable(error));
        QVERIFY2(AgentPlanarModel::create(input, model, summary, error), qPrintable(error));
        QCOMPARE(summary.value("parameters").toObject(), input);
        QCOMPARE(model.getName(), QString("Sloping plate"));
        QVERIFY(std::abs(surfaceArea(model) - 4.0) < 1e-9);
        QCOMPARE(summary.value("material").toObject(), material);
        const auto targets = summary.value("targets").toObject();
        const auto edges = targets.value("edges").toArray();
        const auto vertices = targets.value("vertices").toArray();
        const auto conditions = summary.value("boundaries").toArray();
        QCOMPARE(conditions.size(), 3);
        const auto loaded = conditions[0].toObject();
        QCOMPARE(loaded.value("targetId"), vertices[3].toObject().value("targetId"));
        QCOMPARE(loaded.value("nodePhysicalId"), vertices[3].toObject().value("nodePhysicalId"));
        const uint loadNode = model.findNodePositionByPhysicalId(loaded.value("nodePhysicalId").toInt());
        QVERIFY(loadNode < model.getNNodes());
        QVERIFY(QLineF(point(model, loadNode), {4, 5}).length() < 1e-9);
        for (int i = 1; i <= 2; ++i)
        {
            const auto id = conditions[i].toObject().value("targetId");
            QCOMPARE(id, edges[i].toObject().value("targetId"));
            REntityGroupType type;
            uint line;
            QVERIFY(model.findElementGroupByPhysicalId(id.toString().mid(2).toUInt(), &type, &line));
            QCOMPARE(type, R_ENTITY_GROUP_LINE);
            const auto &bc = model.getLine(line).getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
            QCOMPARE(bc.getComponent(bc.findComponentPosition(R_VARIABLE_DISPLACEMENT_X)).getEnabled(), i == 1);
            QCOMPARE(bc.getComponent(bc.findComponentPosition(R_VARIABLE_DISPLACEMENT_Y)).getEnabled(), i == 2);
        }
        const auto expectedSummary = summary;
        const uint nodes = model.getNNodes();
        const auto reject = [&](const QJsonObject &bad) {
            QVERIFY(!AgentPlanarModel::validateArguments(bad, error));
            QVERIFY(!error.isEmpty());
            QVERIFY(!AgentPlanarModel::create(bad, model, summary, error));
            QVERIFY(!error.isEmpty());
            QCOMPARE(summary, expectedSummary);
            QCOMPARE(model.getNNodes(), nodes);
            QCOMPARE(model.getName(), QString("Sloping plate"));
        };
        for (const auto &override : QList<QJsonObject>{
                 {{"targetEdgeLengthM", 1e-12}}, {{"thicknessM", 0}}, {{"material", QJsonObject{}}},
                 {{"boundaries", true}}, {{"name", "../Sloping plate"}},
                 {{"verticesM", QJsonArray{QJsonArray{0, 0}, QJsonArray{2, 2}, QJsonArray{0, 2}, QJsonArray{3, 0}}}},
                 {{"verticesM", QJsonArray{QJsonArray{0, 0}, QJsonArray{0, 0}, QJsonArray{2, 0}, QJsonArray{0, 2}}}},
                 {{"extraField", true}}})
        {
            auto invalid = input;
            invalid.insert(override.begin().key(), override.begin().value());
            reject(invalid);
        }
        auto invalid = input;
        auto badMaterial = material;
        badMaterial.insert("poissonRatio", 0.5);
        invalid.insert("material", badMaterial);
        reject(invalid);
        badMaterial = material;
        badMaterial.insert("densityKgM3", -1);
        invalid.insert("material", badMaterial);
        reject(invalid);
        invalid = input;
        auto fractional = load;
        fractional.insert("vertexIndex", 1.5);
        auto twoTargets = fixX;
        twoTargets.insert("vertexIndex", 0);
        const auto forceX2 = boundary("vertexIndex", 2, "force", {1, off, off});
        for (const auto &bad : QList<QJsonArray>{
                 {fractional}, {twoTargets}, {fixX, fixX}, {load, load}, {forceX2, fixX}, {fixX, forceX2},
                 {fixX, boundary("vertexIndex", 1, "displacement", {0.001, off, off})},
                 {fixX, boundary("edgeIndex", 2, "displacement", {0.002, off, off})},
                 {boundary("edgeIndex", 0, "force", {1, 2, off})},
                 {boundary("vertexIndex", -1, "force", {1, 2, off})},
                 {boundary("vertexIndex", 1, "force", {off, off, 2})},
                 {boundary("vertexIndex", 1, "force", {off, off, off})},
                 {boundary("vertexIndex", 3, "displacement", {true, 0, off})}})
        {
            invalid.insert("boundaries", bad);
            reject(invalid);
        }
        invalid = input;
        invalid.remove("verticesM");
        reject(invalid);
    }

    void agentCreatesRectangleWithoutMaterialOrUserBoundaries()
    {
        const QJsonObject input{{"name", "Rectangle"}, {"thicknessM", 0.01}, {"targetEdgeLengthM", 0.2},
            {"verticesM", QJsonArray{QJsonArray{0, 0}, QJsonArray{0, 1}, QJsonArray{2, 1}, QJsonArray{2, 0}}}};
        RModel model;
        QJsonObject summary;
        QString error;
        QVERIFY2(AgentPlanarModel::create(input, model, summary, error), qPrintable(error));
        QVERIFY(summary.value("material").isNull());
        QCOMPARE(model.getSurface(0).getMaterial().size(), 0u);
        QCOMPARE(model.getSurface(0).getNBoundaryConditions(), 1u); // plane-stress UZ
        QVERIFY(summary.value("boundaries").toArray().isEmpty());
        for (uint i = 0; i < model.getNLines(); ++i) QCOMPARE(model.getLine(i).getNBoundaryConditions(), 0u);
        for (uint i = 0; i < model.getNPoints(); ++i) QCOMPARE(model.getPoint(i).getNBoundaryConditions(), 0u);
        const auto targets = summary.value("targets").toObject();
        QCOMPARE(targets.value("face").toObject().value("targetId").toString(),
                 QString("g:%1").arg(model.getSurface(0).getPhysicalId()));
        const auto vertices = targets.value("vertices").toArray();
        const auto edges = targets.value("edges").toArray();
        QCOMPARE(vertices.size(), 4);
        QCOMPARE(edges.size(), 4);
        for (int i = 0; i < 4; ++i)
        {
            const auto vertex = vertices[i].toObject();
            QCOMPARE(vertex.value("vertexIndex").toInt(-1), i);
            const auto xy = input.value("verticesM").toArray()[i].toArray();
            const uint node = model.findNodePositionByPhysicalId(vertex.value("nodePhysicalId").toInt());
            QVERIFY(node < model.getNNodes());
            QVERIFY(QLineF(point(model, node), {xy[0].toDouble(), xy[1].toDouble()}).length() < 1e-12);
            QCOMPARE(edges[i].toObject().value("edgeIndex").toInt(-1), i);
        }
        auto noConditions = input;
        noConditions.insert("boundaries", QJsonArray{});
        QVERIFY2(AgentPlanarModel::validateArguments(noConditions, error), qPrintable(error));
    }

    void quadraticMidpointRoundingRejectsAnInvertedMapping()
    {
        const double origin=std::ldexp(1.,52);
        QPainterPath path(QPointF(origin,0));
        path.lineTo(origin+1,1); path.lineTo(origin,2); path.closeSubpath();
        RModel linear,quadratic;
        QString error;
        QVERIFY2(PlanarRegion::append(linear,path,&error,5,false),qPrintable(error));
        QVERIFY(!PlanarRegion::append(quadratic,path,&error,5,true));
        QVERIFY2(error.contains("mid",Qt::CaseInsensitive),qPrintable(error));
        QCOMPARE(quadratic.getNNodes(),0u);
        QCOMPARE(quadratic.getNElements(),0u);
    }

    void rectangle()
    {
        RModel model;
        QPainterPath region; region.addRect(0,0,8,3);
        QString error;
        QVERIFY2(PlanarRegion::append(model,region,&error),qPrintable(error));
        QVERIFY(error.isEmpty());
        QCOMPARE(model.getNSurfaces(),1u); QCOMPARE(model.getNLines(),4u); QCOMPARE(model.getNPoints(),4u);
        QCOMPARE(model.getSurface(0).getStructuralFormulation(),RElementFormulation::PlaneStress);
        QCOMPARE(model.getSurface(0).getThickness(),0.001);
        const auto &planar=model.getSurface(0).getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
        QVERIFY(!planar.getComponent(planar.findComponentPosition(R_VARIABLE_DISPLACEMENT_X)).getEnabled());
        QVERIFY(!planar.getComponent(planar.findComponentPosition(R_VARIABLE_DISPLACEMENT_Y)).getEnabled());
        QVERIFY(planar.getComponent(planar.findComponentPosition(R_VARIABLE_DISPLACEMENT_Z)).getEnabled());
        for (uint i=0;i<model.getNLines();++i) QCOMPARE(model.getLine(i).getCrossArea(),0.0);
        for (uint i=0;i<model.getNPoints();++i) QCOMPARE(model.getPoint(i).getVolume(),0.0);
        QVERIFY(std::abs(surfaceArea(model)-24)<1e-10);
        for (uint i=0;i<model.getNLines();++i) QVERIFY(model.getLine(i).getName().contains("outer edge"));
        verifyMesh(model,region);
    }
    void newSketchGroupsAreVisible()
    {
        RModel model;
        QPainterPath plate;
        plate.addRect(QRectF(0,0,.1,.04));
        QString error;
        QVERIFY2(PlanarRegion::append(model,plate,&error),qPrintable(error));
        for (uint i=0;i<model.getNPoints();++i) QVERIFY(model.getPoint(i).getData().getVisible());
        for (uint i=0;i<model.getNLines();++i) QVERIFY(model.getLine(i).getData().getVisible());
        QVERIFY(model.getSurface(0).getData().getVisible());
    }

    void holesAndSeparateRegions()
    {
        QPainterPath outer; outer.addRect(0,0,12,10);
        QPainterPath holes; holes.addRect(2,2,3,5); holes.addRect(8,3,2,2);
        QPainterPath region=outer.subtracted(holes); region.addRect(20,1,4,3);
        RModel model; QString error;
        QVERIFY2(PlanarRegion::append(model,region,&error),qPrintable(error));
        QCOMPARE(model.getNSurfaces(),2u);
        QVERIFY(std::abs(surfaceArea(model)-(120-15-4+12))<1e-9);
        uint holeEdges=0;
        for (uint i=0;i<model.getNLines();++i) if (model.getLine(i).getName().contains("hole edge")) ++holeEdges;
        QCOMPARE(holeEdges,8u);
        verifyMesh(model,region);
    }
    void concaveAndTouchingCut()
    {
        QPainterPath outer; outer.addRect(-3,-2,11,9);
        QPainterPath cut; cut.addRect(1,2,7,3);
        QPainterPath region=outer.subtracted(cut);
        RModel model; QString error;
        QVERIFY2(PlanarRegion::append(model,region,&error),qPrintable(error));
        QVERIFY(std::abs(surfaceArea(model)-78)<1e-9);
        verifyMesh(model,region);
    }
    void circleAndCircularHole()
    {
        QPainterPath outer; outer.addEllipse(QPointF(10,20),5,5);
        QPainterPath hole; hole.addEllipse(QPointF(10,20),2,2);
        QPainterPath region=PlanarRegion::subtract(outer,hole);
        RModel model; QString error;
        QVERIFY2(PlanarRegion::append(model,region,&error),qPrintable(error));
        const double expected=21*std::acos(-1.0);
        QVERIFY2(std::abs(surfaceArea(model)-expected)/expected < 0.005,
                 qPrintable(QStringLiteral("meshed area %1, expected %2, input elements %3").arg(surfaceArea(model),0,'g',15).arg(expected,0,'g',15).arg(region.elementCount())));
        QCOMPARE(model.getNLines(),2u);
        uint holeGroups=0;
        for (uint i=0;i<model.getNLines();++i)
            if (model.getLine(i).getName().contains("hole edge"))
            {
                ++holeGroups; QVERIFY(model.getLine(i).size()>16);
                model.getLine(i).addBoundaryCondition(RBoundaryCondition(R_BOUNDARY_CONDITION_PRESSURE));
                QVERIFY(model.getLine(i).hasBoundaryCondition(R_BOUNDARY_CONDITION_PRESSURE));
            }
        QCOMPARE(holeGroups,1u);
        verifyMesh(model,region);
    }
    void windingAndNestedIsland()
    {
        QPainterPath region;
        region.addRect(0,0,10,10); region.addRect(2,2,6,6); region.addRect(4,4,2,2);
        RModel model; QString error;
        QVERIFY2(PlanarRegion::append(model,region,&error),qPrintable(error));
        QCOMPARE(model.getNSurfaces(),2u); QVERIFY(std::abs(surfaceArea(model)-68)<1e-9);
        verifyMesh(model,region);
        region.setFillRule(Qt::WindingFill);
        RModel solid;
        QVERIFY2(PlanarRegion::append(solid,region,&error),qPrintable(error));
        QVERIFY(std::abs(surfaceArea(solid)-100)<1e-9);
        verifyMesh(solid,region);
    }
    void booleanOperationsAndSmallHole()
    {
        QPainterPath rectangle; rectangle.addRect(0,0,1,0.2);
        QPainterPath hole; hole.addEllipse(QPointF(0.4,0.1),0.0025,0.0025);
        QVERIFY(PlanarRegion::unite({},hole)==hole);
        QVERIFY(PlanarRegion::unite(hole,{})==hole);
        QVERIFY(PlanarRegion::subtract(hole,{})==hole);
        QVERIFY(PlanarRegion::intersect(hole,{}).isEmpty());
        QVERIFY(PlanarRegion::subtract({},hole).isEmpty());
        const QPainterPath region=PlanarRegion::subtract(rectangle,hole);
        QVERIFY(!region.contains(QPointF(0.4,0.1)));
        RModel model; QString error;
        QVERIFY2(PlanarRegion::append(model,region,&error),qPrintable(error));
        const double holeArea=std::acos(-1.0)*0.0025*0.0025;
        QVERIFY2(std::abs((0.2-surfaceArea(model))-holeArea)/holeArea<0.005,
                 qPrintable(QStringLiteral("removed %1, expected %2").arg(0.2-surfaceArea(model),0,'g',15).arg(holeArea,0,'g',15)));
        uint holeGroups=0;
        for (uint i=0;i<model.getNLines();++i) if (model.getLine(i).getName().contains("hole edge")) ++holeGroups;
        QCOMPARE(holeGroups,1u);
        verifyMesh(model,region);
        const QPainterPath restored=PlanarRegion::unite(region,hole);
        RModel restoredModel;
        QVERIFY2(PlanarRegion::append(restoredModel,restored,&error),qPrintable(error));
        QVERIFY(std::abs(surfaceArea(restoredModel)-0.2)<1e-8);
        const QPainterPath intersected=PlanarRegion::intersect(rectangle,hole);
        RModel intersectionModel;
        QVERIFY2(PlanarRegion::append(intersectionModel,intersected,&error),qPrintable(error));
        QVERIFY(std::abs(surfaceArea(intersectionModel)-holeArea)/holeArea<0.005);
    }
    void preservesExistingModel()
    {
        RModel model;
        model.setName("Existing model"); model.addNode(RNode(-10,-10,7));
        model.setNodePhysicalId(0,124);
        RPoint old; old.setName("Existing point");
        RMaterial material=RMaterial::generateDefault(); material.setName("Existing material"); old.setMaterial(material);
        old.addBoundaryCondition(RBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT));
        model.addPoint(old);
        RSurface oldSurface; oldSurface.setThickness(0.075); oldSurface.setStructuralFormulation(RElementFormulation::PlaneStrain);
        model.addSurface(oldSurface);
        RElement element(R_ELEMENT_POINT); element.setNodeId(0,0); model.addElement(element,true,0); model.setElementPhysicalId(0,432);
        const uint physicalId=model.getPoint(0).getPhysicalId();
        QPainterPath region; region.addRect(0,0,3,4);
        QString error;
        QVERIFY2(PlanarRegion::append(model,region,&error),qPrintable(error));
        QCOMPARE(model.getName(),QString("Existing model"));
        QCOMPARE(model.getNodePhysicalId(0),124u); QCOMPARE(model.getElementPhysicalId(0),432u);
        QCOMPARE(model.getNode(0).getZ(),7.0);
        QCOMPARE(model.getPoint(0).getPhysicalId(),physicalId);
        QCOMPARE(model.getPoint(0).getName(),QString("Existing point"));
        QCOMPARE(model.getPoint(0).getMaterial().getName(),QString("Existing material"));
        QVERIFY(model.getPoint(0).hasBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT));
        QCOMPARE(model.getPoint(0).get(0),0u);
        QCOMPARE(model.getSurface(0).getThickness(),0.075);
        QCOMPARE(model.getSurface(0).getStructuralFormulation(),RElementFormulation::PlaneStrain);
        const uint nodes=model.getNNodes(),elements=model.getNElements();
        const uint lines=model.getNLines(),points=model.getNPoints(),surfaces=model.getNSurfaces();
        QPainterPath open; open.moveTo(0,0); open.lineTo(2,0); open.lineTo(1,1);
        QVERIFY(!PlanarRegion::append(model,open,&error)); QVERIFY(!error.isEmpty());
        QCOMPARE(model.getNNodes(),nodes); QCOMPARE(model.getNElements(),elements);
        QCOMPARE(model.getNLines(),lines); QCOMPARE(model.getNPoints(),points); QCOMPARE(model.getNSurfaces(),surfaces);
        QCOMPARE(model.getPoint(0).getPhysicalId(),physicalId);
        QVERIFY(!PlanarRegion::append(model,QPainterPath(),&error));
        QPainterPath thin; thin.addRect(0,0,1,1e-14);
        QVERIFY(!PlanarRegion::append(model,thin,&error));
        QPainterPath unrepresentable; unrepresentable.addRect(1e16,1e16,2,2);
        QVERIFY(!PlanarRegion::append(model,unrepresentable,&error));
        QCOMPARE(model.getNNodes(),nodes); QCOMPARE(model.getNElements(),elements);
    }
    void modelUnits_data()
    {
        QTest::addColumn<double>("scale"); QTest::addColumn<double>("offset");
        QTest::newRow("millimeters")<<0.001<<0.0;
        QTest::newRow("large-coordinates")<<10.0<<1e9;
    }
    void modelUnits()
    {
        QFETCH(double,scale); QFETCH(double,offset);
        QPainterPath outer; outer.addRect(offset,offset,10*scale,8*scale);
        QPainterPath hole; hole.addRect(offset+2*scale,offset+2*scale,3*scale,3*scale);
        QPainterPath region=outer.subtracted(hole);
        RModel model; QString error;
        QVERIFY2(PlanarRegion::append(model,region,&error),qPrintable(error));
        QVERIFY(std::abs(surfaceArea(model)/(scale*scale)-71)<1e-6);
        verifyMesh(model,region);
    }
    void quality_data()
    {
        QTest::addColumn<int>("kind");
        QTest::newRow("circle")<<0;
        QTest::newRow("plate-circular-hole")<<1;
        QTest::newRow("plate-two-circular-holes")<<2;
    }
    void frameWithCloselySpacedHoles()
    {
        const QVector<QPointF> outline{{0,0},{.4,0},{.4,3.3},{3.4,3.3},{6.4,3.3},{6.4,0},{6.8,0},{6.8,3.3},
            {12.8,3.3},{12.8,0},{13.2,0},{13.2,4.1},{10.55,4.1},{9.95,4.1},{8.95,4.1},{8.35,4.1},
            {4.15,4.1},{3.55,4.1},{2.55,4.1},{1.95,4.1},{0,4.1}};
        QPainterPath region(outline.front());
        for (int i=1;i<outline.size();++i) region.lineTo(outline[i]);
        region.closeSubpath();
        for (double x : {2.7,3.0})
        {
            QPainterPath hole; hole.addEllipse(QPointF(x,3.7),.1,.1);
            region=PlanarRegion::subtract(region,hole);
        }
        RModel model; QString error; QElapsedTimer elapsed; elapsed.start();
        QVERIFY2(PlanarRegion::append(model,region,&error,.24,true),qPrintable(error));
        const auto quality=meshQuality(model);
        qInfo()<<"Closely spaced frame holes:"<<elapsed.elapsed()<<"ms,"<<model.getNNodes()<<"nodes,"
               <<quality.triangles<<"TRI2; minimum angle"<<quality.minimumAngle;
        QCOMPARE(model.getNSurfaces(),1u);
        QVERIFY(quality.minimumAngle>=19.5);
        QVERIFY(quality.maximumAspect<8);
        QVERIFY(std::abs(surfaceArea(model)-(14.52-2*std::acos(-1.0)*.1*.1))<4e-4);
        uint holes=0;
        for (uint i=0;i<model.getNLines();++i) if (model.getLine(i).getName().contains("hole edge")) ++holes;
        QCOMPARE(holes,2u);
        verifyMesh(model,region);
    }
    void authoredCollinearBoundarySegments_data()
    {
        QTest::addColumn<int>("operation");
        QTest::newRow("raw-polyline") << -1;
        QTest::newRow("after-subtract") << 0;
        QTest::newRow("after-unite") << 1;
        QTest::newRow("after-intersect") << 2;
    }
    void authoredCollinearBoundarySegments()
    {
        QFETCH(int,operation);
        QPainterPath region;
        region.moveTo(0,0); region.lineTo(1,0); region.lineTo(2,0);
        region.lineTo(2,1); region.lineTo(0,1); region.closeSubpath();
        QPainterPath other;
        if (operation==0) { other.addEllipse(QPointF(1,0.5),0.1,0.1); region=PlanarRegion::subtract(region,other); }
        if (operation==1) { other.addRect(3,0,1,1); region=PlanarRegion::unite(region,other); }
        if (operation==2) { other.addRect(-1,-1,4,3); region=PlanarRegion::intersect(region,other); }
        RModel model; QString error;
        QVERIFY2(PlanarRegion::append(model,region,&error),qPrintable(error));
        QCOMPARE(model.getNLines(),operation==0 ? 6u : operation==1 ? 9u : 5u);
        std::vector<std::pair<double,double>> intervals;
        for (uint g=0;g<model.getNLines();++g)
        {
            bool bottom=true; double minimum=3,maximum=-1;
            for (uint e=0;e<model.getLine(g).size();++e)
            {
                const auto &edge=model.getElement(model.getLine(g).get(e));
                for (uint i=0;i<edge.size();++i)
                {
                    const QPointF p=point(model,edge.getNodeId(i));
                    bottom=bottom && std::abs(p.y())<1e-10 && p.x()<2+1e-10;
                    minimum=std::min(minimum,p.x()); maximum=std::max(maximum,p.x());
                }
            }
            if (bottom) intervals.push_back({minimum,maximum});
        }
        std::sort(intervals.begin(),intervals.end());
        QCOMPARE(intervals.size(),size_t(2));
        QVERIFY(std::abs(intervals[0].first)<1e-10); QVERIFY(std::abs(intervals[0].second-1)<1e-10);
        QVERIFY(std::abs(intervals[1].first-1)<1e-10); QVERIFY(std::abs(intervals[1].second-2)<1e-10);
        verifyMesh(model,region);
    }
    void targetEdgeLengthControlsDensityAndRejectsUnsafeRequests()
    {
        QPainterPath outer,hole;
        outer.addRect(0,0,0.1,0.04); hole.addEllipse(QPointF(0.05,0.02),0.005,0.005);
        const QPainterPath region=PlanarRegion::subtract(outer,hole);
        RModel coarse,fine,automatic;
        QString error;
        QVERIFY2(PlanarRegion::append(coarse,region,&error,0.01),qPrintable(error));
        QVERIFY2(PlanarRegion::append(fine,region,&error,0.004),qPrintable(error));
        QVERIFY2(PlanarRegion::append(automatic,region,&error),qPrintable(error));
        QVERIFY(fine.getSurface(0).size()>coarse.getSurface(0).size());
        QCOMPARE(fine.getSurface(0).size(),automatic.getSurface(0).size());
        QCOMPARE(fine.getNNodes(),automatic.getNNodes());
        verifyMesh(coarse,region); verifyMesh(fine,region);
        QVERIFY(std::abs(surfaceArea(coarse)-surfaceArea(fine))<1e-12);
        const uint nodes=coarse.getNNodes(),elements=coarse.getNElements();
        const uint faceId=coarse.getSurface(0).getPhysicalId();
        for (double size : {-1.0,std::numeric_limits<double>::quiet_NaN(),
                            std::numeric_limits<double>::infinity(),1e-300,1e-9})
        {
            QVERIFY(!PlanarRegion::append(coarse,region,&error,size));
            QVERIFY(!error.isEmpty());
            QCOMPARE(coarse.getNNodes(),nodes); QCOMPARE(coarse.getNElements(),elements);
            QCOMPARE(coarse.getNSurfaces(),1u); QCOMPARE(coarse.getSurface(0).getPhysicalId(),faceId);
        }
    }
    void explicitRegularPolygonKeepsEveryEdgeAndVertex_data()
    {
        QTest::addColumn<bool>("withHole");
        QTest::newRow("explicit-32-gon") << false;
        QTest::newRow("explicit-32-gon-minus-circle") << true;
    }
    void explicitRegularPolygonKeepsEveryEdgeAndVertex()
    {
        QFETCH(bool,withHole);
        constexpr int sides=32;
        const double pi=std::acos(-1.0);
        QPainterPath region;
        for (int i=0;i<sides;++i)
        {
            const QPointF vertex(std::cos(2*pi*i/sides),std::sin(2*pi*i/sides));
            if (!i) region.moveTo(vertex); else region.lineTo(vertex);
        }
        region.closeSubpath();
        if (withHole)
        {
            QPainterPath hole; hole.addEllipse(QPointF(0,0),0.2,0.2);
            region=PlanarRegion::subtract(region,hole);
        }
        RModel model; QString error;
        QVERIFY2(PlanarRegion::append(model,region,&error),qPrintable(error));
        QCOMPARE(model.getNLines(),uint(sides+(withHole ? 1 : 0)));
        QCOMPARE(model.getNPoints(),uint(sides));
        uint outerGroups=0,holeGroups=0;
        std::set<uint> vertices;
        for (uint g=0;g<model.getNPoints();++g)
        {
            QCOMPARE(model.getPoint(g).size(),1u);
            vertices.insert(model.getElement(model.getPoint(g).get(0)).getNodeId(0));
        }
        QCOMPARE(vertices.size(),size_t(sides));
        for (uint g=0;g<model.getNLines();++g)
        {
            auto &line=model.getLine(g);
            if (line.getName().contains("hole edge")) { ++holeGroups; QVERIFY(line.size()>16); continue; }
            ++outerGroups;
            std::set<uint> authoredEndpoints;
            for (uint e=0;e<line.size();++e)
            {
                const auto &element=model.getElement(line.get(e));
                for (uint node=0;node<element.size();++node)
                    if (vertices.count(element.getNodeId(node))) authoredEndpoints.insert(element.getNodeId(node));
            }
            QCOMPARE(authoredEndpoints.size(),size_t(2));
        }
        QCOMPARE(outerGroups,uint(sides)); QCOMPARE(holeGroups,withHole ? 1u : 0u);
        RBoundaryCondition load(R_BOUNDARY_CONDITION_FORCE);
        model.getLine(0).addBoundaryCondition(load);
        QVERIFY(model.getLine(0).hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE));
        for (uint g=1;g<model.getNLines();++g) QVERIFY(!model.getLine(g).hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE));
        verifyMesh(model,region);
    }
    void gmshSketchBackend_data()
    {
        QTest::addColumn<bool>("quadratic");
        QTest::newRow("TRI1-circle-cut")<<false;
        QTest::newRow("TRI2-circle-cut")<<true;
    }
    void gmshSketchBackend()
    {
        QFETCH(bool,quadratic);
        if (!PlanarGmsh::available()) QSKIP("Gmsh backend is unavailable in this build/environment");
        QPainterPath outer,hole; outer.addRect(0,0,.1,.04);
        const QRectF circularCut(.045,.015,.01,.01); hole.addEllipse(circularCut);
        const QPainterPath region=PlanarRegion::subtract(outer,hole);
        RModel model; QString error;
        const auto family=quadratic ? PlanarRegion::ElementFamily::Tri2 : PlanarRegion::ElementFamily::Tri1;
        QVERIFY2(PlanarRegion::append(model,region,&error,.008,family,PlanarRegion::Backend::Gmsh,{circularCut}),qPrintable(error));
        QCOMPARE(model.getNSurfaces(),1u); QCOMPARE(model.getNLines(),5u); QCOMPARE(model.getNPoints(),4u);
        QVERIFY(std::abs(surfaceArea(model)-(.004-std::acos(-1.)*.005*.005))<1e-6);
        uint holeGroups=0;
        for (uint g=0;g<model.getNLines();++g)
        {
            const bool opening=model.getLine(g).getName().contains("hole edge");
            if (opening) ++holeGroups;
            QCOMPARE(model.getLine(g).hasCadCircle(),opening && quadratic);
            if (model.getLine(g).hasCadCircle())
            {
                const auto &center=model.getLine(g).getCadCircleCenter();
                QVERIFY(std::abs(center[0]-circularCut.center().x())<1e-14);
                QVERIFY(std::abs(center[1]-circularCut.center().y())<1e-14);
                QCOMPARE(center[2],0.);
                QVERIFY(std::abs(model.getLine(g).getCadCircleRadius()-.005)<1e-14);
            }
            for (uint e=0;e<model.getLine(g).size();++e)
            {
                const auto &edge=model.getElement(model.getLine(g).get(e));
                QCOMPARE(edge.getType(),quadratic ? R_ELEMENT_TRUSS2 : R_ELEMENT_TRUSS1);
                if (quadratic && !opening)
                {
                    const auto &a=model.getNode(edge.getNodeId(0)),&b=model.getNode(edge.getNodeId(1)),&mid=model.getNode(edge.getNodeId(2));
                    QCOMPARE(mid.getX(),a.getX()/2+b.getX()/2);
                    QCOMPARE(mid.getY(),a.getY()/2+b.getY()/2);
                }
                if (opening)
                    for (uint n=0;n<edge.size();++n)
                    {
                        const QPointF p=point(model,edge.getNodeId(n))-circularCut.center();
                        QVERIFY(std::abs(std::hypot(p.x(),p.y())-.005)<1e-10);
                    }
            }
        }
        QCOMPARE(holeGroups,1u);
        verifyMesh(model,region);
    }
    void gmshCircularCadPersistenceAndMarkedRefinement_data()
    {
        QTest::addColumn<bool>("binary");
        QTest::newRow("binary")<<true;
        QTest::newRow("ascii")<<false;
    }
    void gmshCircularCadPersistenceAndMarkedRefinement()
    {
        QFETCH(bool,binary);
        if (!PlanarGmsh::available()) QSKIP("Gmsh backend is unavailable in this build/environment");
        QPainterPath outer,hole; outer.addRect(.01,.02,.1,.04);
        const QRectF circularCut(.055,.035,.01,.01); hole.addEllipse(circularCut);
        const QPainterPath region=PlanarRegion::subtract(outer,hole);
        RModel original; QString error;
        original.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
        QVERIFY2(PlanarRegion::append(original,region,&error,.008,PlanarRegion::ElementFamily::Tri2,
                                     PlanarRegion::Backend::Gmsh,{circularCut}),qPrintable(error));
        RMaterial material(RMaterial::Solid);
        RMaterialProperty elasticity(RMaterialProperty::ModulusOfElasiticity);
        elasticity.add(293.15,2.1e11); material.add(elasticity);
        RMaterialProperty poisson(RMaterialProperty::PoissonRatio);
        poisson.add(293.15,.3); material.add(poisson);
        RMaterialProperty density(RMaterialProperty::Density);
        density.add(293.15,7800); material.add(density);
        original.getSurface(0).setMaterial(material);
        uint opening=original.getNLines();
        for (uint g=0;g<original.getNLines();++g) if (original.getLine(g).hasCadCircle()) opening=g;
        QVERIFY(opening<original.getNLines());
        const uint identity=original.getLine(opening).getPhysicalId();
        QTemporaryDir directory; QVERIFY(directory.isValid());
        const QString path=original.write(directory.filePath("circular-cad."+RModel::getDefaultFileExtension(binary)),false);
        RModel restored; restored.read(path);
        QCOMPARE(restored.getLine(opening).getPhysicalId(),identity);
        QVERIFY(restored.getLine(opening).hasCadCircle());
        for (uint pass=0;pass<3;++pass)
        {
            const auto &line=restored.getLine(opening);
            QVERIFY(line.hasCadCircle());
            QCOMPARE(line.getPhysicalId(),identity);
            const auto &center=line.getCadCircleCenter();
            QVERIFY(std::abs(center[0]-circularCut.center().x())<1e-14);
            QVERIFY(std::abs(center[1]-circularCut.center().y())<1e-14);
            QVERIFY(std::abs(line.getCadCircleRadius()-.005)<1e-14);
            std::set<std::pair<uint,uint>> boundaryEdges;
            for (uint j=0;j<line.size();++j)
            {
                const auto &edge=restored.getElement(line.get(j));
                QCOMPARE(edge.getType(),R_ELEMENT_TRUSS2);
                boundaryEdges.insert(std::minmax(edge.getNodeId(0),edge.getNodeId(1)));
                for (uint n=0;n<edge.size();++n)
                {
                    const QPointF delta=point(restored,edge.getNodeId(n))-circularCut.center();
                    QVERIFY2(std::abs(std::hypot(delta.x(),delta.y())-.005)<1e-12,
                             qPrintable(QString("Circle radius drifted after %1 marked passes").arg(pass)));
                }
            }
            const QString reason=RMeshSensitivity::eligibility(restored);
            QVERIFY2(reason.isEmpty(),qPrintable(reason));
            if (pass==2) break;
            std::vector<uint> marks;
            for (uint j=0;j<restored.getSurface(0).size();++j)
            {
                const uint id=restored.getSurface(0).get(j); const auto &cell=restored.getElement(id);
                for (uint side=0;side<3;++side)
                    if (boundaryEdges.count(std::minmax(cell.getNodeId(side),cell.getNodeId((side+1)%3))))
                    { marks.push_back(id); break; }
            }
            QVERIFY(!marks.empty());
            const uint oldSize=line.size();
            restored=RMeshSensitivity::refineMarked(restored,marks,200000);
            QCOMPARE(restored.getLine(opening).size(),oldSize*2);
        }
        verifyMesh(restored,region);
    }
    void quadrilateralMesh_data()
    {
        QTest::addColumn<int>("geometry");
        QTest::newRow("rectangle")<<0;
        QTest::newRow("two-circular-holes")<<1;
        QTest::newRow("concave-notch-and-island")<<2;
        QTest::newRow("authored-collinear-boundary")<<3;
    }
    void quadrilateralMesh()
    {
        QFETCH(int,geometry);
        QPainterPath region; region.addRect(0,0,.1,.04);
        if (geometry==1)
        {
            QPainterPath holes;
            holes.addEllipse(QPointF(.03,.02),.005,.005);
            holes.addEllipse(QPointF(.07,.02),.005,.005);
            region=PlanarRegion::subtract(region,holes);
        }
        if (geometry==2)
        {
            QPainterPath notch; notch.addRect(.04,.02,.06,.02);
            region=PlanarRegion::subtract(region,notch); region.addRect(.12,0,.02,.02);
        }
        if (geometry==3)
        {
            region=QPainterPath(QPointF(0,0));
            region.lineTo(.05,0); region.lineTo(.1,0); region.lineTo(.1,.04);
            region.lineTo(0,.04); region.closeSubpath();
        }
        RModel triangle,model; QString error;
        QVERIFY2(PlanarRegion::append(triangle,region,&error,.01),qPrintable(error));
        QVERIFY2(PlanarRegion::append(model,region,&error,.01,PlanarRegion::ElementFamily::Quad1),qPrintable(error));
        QCOMPARE(model.getNSurfaces(),triangle.getNSurfaces());
        QCOMPARE(model.getNLines(),triangle.getNLines()); QCOMPARE(model.getNPoints(),triangle.getNPoints());
        QVERIFY(std::abs(surfaceArea(model)-surfaceArea(triangle))<1e-14);
        uint quads=0; double minimumScaledJacobian=1;
        for (uint e=0;e<model.getNElements();++e)
        {
            const auto &element=model.getElement(e);
            QVERIFY(element.getType()!=R_ELEMENT_TRI1 && element.getType()!=R_ELEMENT_TRI2);
            if (element.getType()!=R_ELEMENT_QUAD1) continue;
            ++quads;
            for (uint j=0;j<4;++j)
            {
                const QPointF a=point(model,element.getNodeId(j));
                const QPointF ab=point(model,element.getNodeId((j+1)%4))-a;
                const QPointF ad=point(model,element.getNodeId((j+3)%4))-a;
                minimumScaledJacobian=std::min(minimumScaledJacobian,cross(ab,ad)/(std::hypot(ab.x(),ab.y())*std::hypot(ad.x(),ad.y())));
            }
        }
        QCOMPARE(quads,triangle.getSurface(0).size()*3+(geometry==2 ? triangle.getSurface(1).size()*3 : 0));
        QVERIFY2(minimumScaledJacobian>.1,qPrintable(QString::number(minimumScaledJacobian)));
        for (uint g=0;g<model.getNLines();++g)
        {
            QCOMPARE(model.getLine(g).getName(),triangle.getLine(g).getName());
            QCOMPARE(model.getLine(g).size(),triangle.getLine(g).size()*2);
        }
        for (uint g=0;g<model.getNSurfaces();++g)
        {
            QCOMPARE(model.getSurface(g).getStructuralFormulation(),RElementFormulation::PlaneStress);
            QCOMPARE(model.getSurface(g).getThickness(),.001);
        }
        verifyMesh(model,region);
    }
    void quadrilateralSizingAndAtomicFailure()
    {
        QPainterPath region; region.addRect(0,0,.1,.04);
        RModel coarse,fine; QString error;
        QVERIFY2(PlanarRegion::append(coarse,region,&error,.02,PlanarRegion::ElementFamily::Quad1),qPrintable(error));
        QVERIFY2(PlanarRegion::append(fine,region,&error,.01,PlanarRegion::ElementFamily::Quad1),qPrintable(error));
        QVERIFY(fine.getNNodes()>coarse.getNNodes());
        QVERIFY(fine.getSurface(0).size()>coarse.getSurface(0).size());
        const uint nodes=coarse.getNNodes(),elements=coarse.getNElements();
        for (double size : {-1.,1e-300})
        {
            QVERIFY(!PlanarRegion::append(coarse,region,&error,size,PlanarRegion::ElementFamily::Quad1));
            QVERIFY(!error.isEmpty()); QCOMPARE(coarse.getNNodes(),nodes); QCOMPARE(coarse.getNElements(),elements);
        }
        const double origin=std::ldexp(1.,52);
        QPainterPath unrepresentable(QPointF(origin,0));
        unrepresentable.lineTo(origin+1,1); unrepresentable.lineTo(origin,2); unrepresentable.closeSubpath();
        QVERIFY(!PlanarRegion::append(coarse,unrepresentable,&error,5,PlanarRegion::ElementFamily::Quad1));
        QCOMPARE(coarse.getNNodes(),nodes); QCOMPARE(coarse.getNElements(),elements);
    }
    void quadraticMeshSharesMidsideNodesAndPreservesHole()
    {
        QPainterPath outer,hole;
        outer.addRect(0,0,0.1,0.04); hole.addEllipse(QPointF(0.05,0.02),0.005,0.005);
        const QPainterPath region=PlanarRegion::subtract(outer,hole);
        RModel model; QString error;
        QVERIFY2(PlanarRegion::append(model,region,&error,0.01,true),qPrintable(error));
        std::map<std::pair<uint,uint>,uint> midpoints;
        uint triangles=0;
        for (uint e=0;e<model.getNElements();++e)
        {
            const auto &element=model.getElement(e);
            if (element.getType()!=R_ELEMENT_TRI2) continue;
            ++triangles;
            for (uint i=0;i<3;++i)
            {
                const uint a=element.getNodeId(i),b=element.getNodeId((i+1)%3),m=element.getNodeId(3+i);
                const auto inserted=midpoints.emplace(std::minmax(a,b),m);
                if (!inserted.second) QCOMPARE(inserted.first->second,m);
                QVERIFY(std::hypot((point(model,a)+point(model,b)).x()/2-point(model,m).x(),
                                   (point(model,a)+point(model,b)).y()/2-point(model,m).y())<1e-12);
            }
        }
        QVERIFY(triangles>0); QCOMPARE(triangles,model.getSurface(0).size());
        uint holeGroups=0;
        for (uint g=0;g<model.getNLines();++g)
        {
            if (model.getLine(g).getName().contains("hole edge")) ++holeGroups;
            for (uint e=0;e<model.getLine(g).size();++e)
            {
                const auto &edge=model.getElement(model.getLine(g).get(e));
                QCOMPARE(edge.getType(),R_ELEMENT_TRUSS2);
                QCOMPARE(edge.getNodeId(2),midpoints.at(std::minmax(edge.getNodeId(0),edge.getNodeId(1))));
            }
        }
        QCOMPARE(holeGroups,1u);
        QVERIFY(std::abs(surfaceArea(model)-(0.004-std::acos(-1.0)*0.005*0.005))<1e-6);
        verifyMesh(model,region);
    }
    void quality()
    {
        QFETCH(int,kind);
        QPainterPath region;
        const double pi=std::acos(-1.0),radius=0.005;
        double expected;
        if (!kind) { region.addEllipse(QPointF(0.05,0.02),0.02,0.02); expected=pi*0.02*0.02; }
        else
        {
            region.addRect(0,0,0.1,0.04);
            QPainterPath holes;
            holes.addEllipse(QPointF(kind==1 ? 0.05 : 0.03,0.02),radius,radius);
            if (kind==2) holes.addEllipse(QPointF(0.07,0.02),radius,radius);
            region=PlanarRegion::subtract(region,holes);
            expected=0.004-kind*pi*radius*radius;
        }
        RModel model; QString error;
        QVERIFY2(PlanarRegion::append(model,region,&error),qPrintable(error));
        const auto quality=meshQuality(model);
        qInfo()<<"Quality:"<<quality.triangles<<"triangles; minimum angle"<<quality.minimumAngle
               <<"maximum longest-edge/altitude"<<quality.maximumAspect<<"fraction >=20 degrees"<<double(quality.good)/quality.triangles;
        QVERIFY(quality.triangles>0); QVERIFY(quality.triangles<10000);
        QVERIFY(quality.minimumAngle>=19.5);
        QVERIFY(quality.maximumAspect<8);
        QVERIFY(double(quality.good)/quality.triangles>=0.99);
        QVERIFY(std::abs(surfaceArea(model)-expected)<pi*radius*radius*0.005);
        if (kind)
        {
            const QPointF first(kind==1 ? 0.05 : 0.03,0.02);
            QVERIFY(!region.contains(first));
            uint holeGroups=0;
            for (uint i=0;i<model.getNLines();++i) if (model.getLine(i).getName().contains("hole edge")) ++holeGroups;
            QCOMPARE(holeGroups,uint(kind));
        }
        verifyMesh(model,region);
    }
};

QTEST_GUILESS_MAIN(PlanarRegionTest)
#include "tst_planar_region.moc"
