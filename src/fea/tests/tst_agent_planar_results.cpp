#include "agent_planar_results.h"

#include <QtTest>
#include <QJsonArray>
#include <rml_model.h>
#include <cmath>
#include <limits>
#include <map>

namespace
{
RElement element(RElementType type, std::initializer_list<uint> nodes)
{
    RElement result(type);
    uint i = 0;
    for (uint n : nodes) result.setNodeId(i++, n);
    return result;
}

// Emulate stored solver fields with known extrema and a reproducible displacement probe.
void addFields(RModel &model, uint focus, double focusStress = 100)
{
    RVariable u(R_VARIABLE_DISPLACEMENT, R_VARIABLE_APPLY_NODE);
    u.resize(3, model.getNNodes());
    for (uint n = 0; n < model.getNNodes(); ++n)
        u.setValue(1,n, -(model.getNode(n).getY()+5)*1e-5);
    model.addVariable(u);
    RVariable stress(R_VARIABLE_STRESS_VON_MISES, R_VARIABLE_APPLY_ELEMENT);
    stress.resize(1, model.getNElements());
    const auto &surface = model.getSurface(0);
    const uint load = model.getElement(model.getPoint(0).get(0)).getNodeId(0);
    for (uint j = 0; j < surface.size(); ++j)
    {
        const uint e = surface.get(j);
        const auto &el = model.getElement(e);
        stress.setValue(0,e, el.hasNodeId(load) ? 1000 : el.hasNodeId(focus) ? focusStress : 10);
    }
    model.addVariable(stress);
}

QJsonObject byId(const QJsonArray &array, uint id)
{
    for (const auto &v : array)
        if (v.toObject().value("nodePhysicalId").toDouble() == id) return v.toObject();
    return {};
}

uint nodeAt(const RModel &model, double x, double y)
{
    for (uint i = 0; i < model.getNNodes(); ++i)
        if (model.getNode(i).getX() == x && model.getNode(i).getY() == y) return i;
    return RConstants::eod;
}

// Synthetic stored fields distinguish the load-point peak from the notch peak.
RModel fixture(bool notch = true)
{
    RModel model;
    model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
    model.getTimeSolver().setEnabled(false);
    std::map<std::pair<int,int>,uint> indices;
    const auto node = [&](int x, int y) {
        const auto key = std::make_pair(x,y);
        auto at = indices.find(key);
        if (at != indices.end()) return at->second;
        const uint id = model.getNNodes();
        model.addNode(RNode(10+x, -5+y, 0));
        indices.emplace(key, id);
        return id;
    };
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
        {
            if (notch && x >= 2 && y >= 2) continue;
            const uint a = node(x,y), b = node(x+1,y), c = node(x+1,y+1), d = node(x,y+1);
            model.addElement(element(R_ELEMENT_TRI1, {a,b,c}), true, 0);
            model.addElement(element(R_ELEMENT_TRI1, {d,c,a}), true, 0);
        }
    const uint focus = notch ? node(2,2) : node(4,4), loadNode = node(0,4);
    model.addElement(element(R_ELEMENT_POINT, {loadNode}), true, 0);
    model.addElement(element(R_ELEMENT_POINT, {node(4,2)}), true, 1);
    for (int x = 0; x < 4; ++x)
        model.addElement(element(R_ELEMENT_TRUSS1, {node(x,0),node(x+1,0)}), true, 0);
    model.getLine(0).setCrossArea(0);
    for (uint g = 0; g < model.getNPoints(); ++g) model.getPoint(g).setVolume(0);
    for (uint g = 0; g < model.getNElementGroups(); ++g)
    {
        auto &group = *model.getElementGroupPtr(g);
        while (group.getNEnvironmentConditions()) group.removeEnvironmentCondition(0u);
    }
    auto &surface = model.getSurface(0);
    surface.setThickness(0.01);
    surface.setStructuralFormulation(RElementFormulation::PlaneStress);
    RMaterial material(RMaterial::Solid);
    RMaterialProperty elastic(RMaterialProperty::ModulusOfElasiticity), poisson(RMaterialProperty::PoissonRatio);
    elastic.add(293.15, 210e9); poisson.add(293.15, 0.3);
    material.add(elastic); material.add(poisson); surface.setMaterial(material);
    RBoundaryCondition force(R_BOUNDARY_CONDITION_FORCE);
    force.getComponent(force.findComponentPosition(R_VARIABLE_FORCE_Y)).add(0,-42);
    force.getComponent(force.findComponentPosition(R_VARIABLE_FORCE_Y)).setEnabled(true);
    model.getPoint(0).addBoundaryCondition(force);
    RBoundaryCondition fixed(R_BOUNDARY_CONDITION_DISPLACEMENT);
    for (auto type : {R_VARIABLE_DISPLACEMENT_X,R_VARIABLE_DISPLACEMENT_Y})
    {
        auto &c = fixed.getComponent(fixed.findComponentPosition(type));
        c.add(0,0); c.setEnabled(true);
    }
    model.getLine(0).addBoundaryCondition(fixed);
    addFields(model,focus);
    return model;
}
}

class TestAgentPlanarResults : public QObject
{
    Q_OBJECT
private slots:
    void identifiesInteriorAngleAndReadsStoredFields()
    {
        const auto model = fixture();
        QJsonObject result;
        QString error;
        QVERIFY2(AgentPlanarResults::assess(model,result,error), qPrintable(error));
        QCOMPARE(result["globalPeakVonMisesPa"].toDouble(), 1000.);
        QCOMPARE(result["cornerCount"].toInt(), 1);
        const auto corner = result["corners"].toArray().first().toObject();
        QCOMPARE(corner["positionM"].toArray(), (QJsonArray{12,-3,0}));
        QVERIFY(std::abs(corner["interiorAngleDeg"].toDouble()-270) < 1e-9);
        QCOMPARE(corner["peakVonMisesPa"].toDouble(), 100.);
        const uint peak = model.findElementPositionByPhysicalId(corner["peakElementPhysicalId"].toInt());
        QVERIFY(peak < model.getNElements());
        const uint node = model.findNodePositionByPhysicalId(corner["nodePhysicalId"].toInt());
        QVERIFY(model.getElement(peak).hasNodeId(node));
        const auto candidate = byId(result["refinementCandidates"].toArray(), model.getNodePhysicalId(node));
        QCOMPARE(candidate["geometryFeature"].toString(), QString("reentrant"));
        QCOMPARE(candidate["stressJumpPa"].toDouble(), 90.);
        QCOMPARE(candidate["relativeStressJump"].toDouble(), 0.9);
        QCOMPARE(candidate["recommendationLevel"].toString(), QString("high"));
        QCOMPARE(result["indicator"].toObject()["structuralReferencePeakPa"].toDouble(), 100.);
        const auto load = result["loadedNode"].toObject();
        QCOMPARE(load["positionM"].toArray(), (QJsonArray{10,-1,0}));
        QCOMPARE(load["forceN"].toArray(), (QJsonArray{0,-42,0}));
        QCOMPARE(load["adjacentPeakVonMisesPa"].toDouble(), 1000.);
        QCOMPARE(load["magnitudeM"].toDouble(), 4e-5);
        const auto hotspot = byId(result["pointLoadHotspots"].toArray(), load["nodePhysicalId"].toInt());
        QVERIFY(hotspot["atPointLoad"].toBool());
        QVERIFY(hotspot["stencilIncludesPointLoadCells"].toBool());
        QCOMPARE(hotspot["stencilPeakVonMisesPa"].toDouble(), 1000.);
        QVERIFY(byId(result["refinementCandidates"].toArray(),load["nodePhysicalId"].toInt()).isEmpty());
        QCOMPARE(result["comparisonNode"].toObject()["positionM"].toArray(), (QJsonArray{14,-3,0}));
    }

    void includesConvexCandidatesAndCanRefineThem()
    {
        const auto model = fixture(false);
        QJsonObject result, summary;
        QString error;
        QVERIFY2(AgentPlanarResults::assess(model,result,error), qPrintable(error));
        QCOMPARE(result["cornerCount"].toInt(), 0);
        QJsonObject marked;
        for (const auto &entry : result["refinementCandidates"].toArray())
            if (entry.toObject()["positionM"].toArray() == QJsonArray{14,-1,0}) marked = entry.toObject();
        QCOMPARE(marked["geometryFeature"].toString(), QString("convex"));
        QCOMPARE(marked["stressJumpPa"].toDouble(), 90.);
        const auto &stress = model.getVariable(model.findVariable(R_VARIABLE_STRESS_VON_MISES));
        const uint low = model.findElementPositionByPhysicalId(marked["minElementPhysicalId"].toInt());
        const uint high = model.findElementPositionByPhysicalId(marked["stencilPeakElementPhysicalId"].toInt());
        QVERIFY(low < model.getNElements() && high < model.getNElements());
        QCOMPARE(stress.getValue(0,high) - stress.getValue(0,low), marked["stressJumpPa"].toDouble());
        QCOMPARE(result["meshQuality"].toObject()["smallAngleSurfaceElements"].toInt(), 0);
        QVERIFY(std::abs(result["meshQuality"].toObject()["minCellAngleDeg"].toDouble()-45) < 1e-9);
        RModel refined;
        QVERIFY2(AgentPlanarResults::refine(model,{{"nodePhysicalId",marked["nodePhysicalId"]},{"radiusM",0.2}},
                                             refined,summary,error), qPrintable(error));
        QCOMPARE(summary["nodePhysicalId"], marked["nodePhysicalId"]);
        const uint fixed = model.getElement(model.getLine(0).get(0)).getNodeId(0);
        QVERIFY(AgentPlanarResults::assess(model,result,error,model.getNodePhysicalId(fixed)));
        QVERIFY(result["assessedNode"].toObject()["onClampedEdge"].toBool());
    }

    void uniformFieldsLeaveGeometryButGiveNoRefinementRecommendation()
    {
        auto model = fixture();
        auto &stress = model.getVariable(model.findVariable(R_VARIABLE_STRESS_VON_MISES));
        QJsonObject result;
        QString error;
        for (double value : {0.,47.})
        {
            for (uint e = 0; e < model.getNElements(); ++e) stress.setValue(0,e,value);
            QVERIFY2(AgentPlanarResults::assess(model,result,error), qPrintable(error));
            QCOMPARE(result["cornerCount"].toInt(), 1);
            QVERIFY(result["refinementCandidates"].toArray().isEmpty());
            QVERIFY(result["pointLoadHotspots"].toArray().isEmpty());
        }
    }

    void comparesTheSameStructuralPeakNextToAPointLoad()
    {
        auto model = fixture();
        const uint focus = nodeAt(model,12,-3), load = nodeAt(model,11,-3);
        QVERIFY(focus < model.getNNodes() && load < model.getNNodes());
        const uint pointElement = model.getPoint(0).get(0);
        model.getElement(pointElement).setNodeId(0,load);
        model.removeAllVariables();
        addFields(model,focus);
        const uint id = model.getNodePhysicalId(focus);
        QJsonObject result, receipt;
        QString error;
        QVERIFY2(AgentPlanarResults::assess(model,result,error,id), qPrintable(error));
        const auto coarse = result["assessedNode"].toObject();
        const auto candidate = byId(result["refinementCandidates"].toArray(), id);
        QVERIFY(!candidate.isEmpty());
        for (const auto &patch : {coarse,candidate})
        {
            QVERIFY(patch["nearPointLoad"].toBool());
            QVERIFY(!patch["peakIncludesPointLoadCells"].toBool());
            QCOMPARE(patch["peakVonMisesPa"].toDouble(), 100.);
            QCOMPARE(patch["rawIncidentPeakVonMisesPa"].toDouble(), 1000.);
            QCOMPARE(patch["stencilPeakVonMisesPa"].toDouble(), 100.);
            QCOMPARE(patch["stencilMinVonMisesPa"].toDouble(), 10.);
            const uint filtered = model.findElementPositionByPhysicalId(patch["peakElementPhysicalId"].toInt());
            const uint raw = model.findElementPositionByPhysicalId(patch["rawIncidentPeakElementPhysicalId"].toInt());
            QVERIFY(filtered < model.getNElements() && raw < model.getNElements());
            QVERIFY(model.getElement(filtered).hasNodeId(focus) && !model.getElement(filtered).hasNodeId(load));
            QVERIFY(model.getElement(raw).hasNodeId(focus) && model.getElement(raw).hasNodeId(load));
        }
        RModel refined;
        QVERIFY2(AgentPlanarResults::refine(model,{{"nodePhysicalId",double(id)}, {"radiusM",0.2}},
                                            refined,receipt,error), qPrintable(error));
        QCOMPARE(receipt["beforePeakVonMisesPa"], coarse["peakVonMisesPa"]);
        QCOMPARE(receipt["beforePeakElementPhysicalId"], coarse["peakElementPhysicalId"]);
        QCOMPARE(receipt["beforeRawIncidentPeakVonMisesPa"], coarse["rawIncidentPeakVonMisesPa"]);
        QCOMPARE(receipt["beforeRawIncidentPeakElementPhysicalId"], coarse["rawIncidentPeakElementPhysicalId"]);
        QCOMPARE(receipt["beforeStencilPeakVonMisesPa"], coarse["stencilPeakVonMisesPa"]);
        QVERIFY(receipt["nearPointLoad"].toBool());
        const uint fineFocus = refined.findNodePositionByPhysicalId(id);
        QVERIFY(fineFocus < refined.getNNodes());
        addFields(refined,fineFocus,150);
        QVERIFY2(AgentPlanarResults::assess(refined,result,error,id), qPrintable(error));
        const auto fine = result["assessedNode"].toObject();
        QCOMPARE(fine["positionM"], coarse["positionM"]);
        QCOMPARE(fine["peakVonMisesPa"].toDouble() - receipt["beforePeakVonMisesPa"].toDouble(), 50.);
        const uint finePeak = refined.findElementPositionByPhysicalId(fine["peakElementPhysicalId"].toInt());
        const uint fineLoad = refined.getElement(refined.getPoint(0).get(0)).getNodeId(0);
        QVERIFY(finePeak < refined.getNElements());
        QVERIFY(refined.getElement(finePeak).hasNodeId(fineFocus) && !refined.getElement(finePeak).hasNodeId(fineLoad));
    }

    void marksStructuralIncidentStressUnavailableWhenAllIncidentCellsTouchTheLoad()
    {
        auto model = fixture();
        const uint focus = nodeAt(model,10,-1), load = nodeAt(model,11,-1);
        QVERIFY(focus < model.getNNodes() && load < model.getNNodes());
        model.getElement(model.getPoint(0).get(0)).setNodeId(0,load);
        model.removeAllVariables();
        addFields(model,focus);
        const uint id = model.getNodePhysicalId(focus);
        QJsonObject result;
        QString error;
        QVERIFY2(AgentPlanarResults::assess(model,result,error,id), qPrintable(error));
        const auto patch = result["assessedNode"].toObject();
        QVERIFY(patch["nearPointLoad"].toBool());
        QVERIFY(patch["peakVonMisesPa"].isNull() && patch["peakElementPhysicalId"].isNull());
        QCOMPARE(patch["recommendationLevel"].toString(), QString("none"));
        QCOMPARE(patch["rawIncidentPeakVonMisesPa"].toDouble(), 1000.);
        QVERIFY(byId(result["refinementCandidates"].toArray(),id).isEmpty());
    }

    void refinementIsLocalAndRetainsPhysics()
    {
        const auto model = fixture();
        QJsonObject result, summary;
        QString error;
        QVERIFY2(AgentPlanarResults::assess(model,result,error), qPrintable(error));
        const auto corner = result["corners"].toArray().first().toObject();
        RModel refined;
        const uint physicalId = corner["nodePhysicalId"].toInt();
        QJsonObject args{{"nodePhysicalId",corner["nodePhysicalId"]}, {"radiusM",0.2}};
        QVERIFY2(AgentPlanarResults::refine(model,args,refined,summary,error), qPrintable(error));
        QCOMPARE(refined.getNVariables(), 0u);
        QCOMPARE(model.getNVariables(), 2u);
        QVERIFY(summary["afterSurfaceElements"].toInt() > summary["beforeSurfaceElements"].toInt());
        QVERIFY(summary["changedParentSurfaceElements"].toInt() > 0);
        QVERIFY(summary["unchangedParentSurfaceElements"].toInt() > 0);
        QCOMPARE(refined.getSurface(0).getMaterial().toJson(), model.getSurface(0).getMaterial().toJson());
        QCOMPARE(refined.getSurface(0).getThickness(), model.getSurface(0).getThickness());
        const uint n = refined.getElement(refined.getPoint(0).get(0)).getNodeId(0);
        QCOMPARE(double(refined.getNodePhysicalId(n)), result["loadedNode"].toObject()["nodePhysicalId"].toDouble());
        const auto &force = refined.getPoint(0).getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
        QCOMPARE(force.getComponent(force.findComponentPosition(R_VARIABLE_FORCE_Y)).getValue(0), -42.);
        QVERIFY(refined.getLine(0).hasBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT));
        const uint focus = refined.findNodePositionByPhysicalId(physicalId);
        QVERIFY(focus < refined.getNNodes());
        addFields(refined,focus,150);
        QJsonObject coarseResult, fineResult;
        QVERIFY2(AgentPlanarResults::assess(model,coarseResult,error,physicalId),qPrintable(error));
        QVERIFY2(AgentPlanarResults::assess(refined,fineResult,error,physicalId),qPrintable(error));
        const auto coarse = coarseResult["assessedNode"].toObject(), fine = fineResult["assessedNode"].toObject();
        QCOMPARE(coarse["nodePhysicalId"], fine["nodePhysicalId"]);
        QCOMPARE(coarse["positionM"], fine["positionM"]);
        QCOMPARE(coarse["displacementM"], fine["displacementM"]);
        QCOMPARE(coarse["peakVonMisesPa"].toDouble(), 100.);
        QCOMPARE(fine["peakVonMisesPa"].toDouble(), 150.);
        QVERIFY(fine["localSizeM"].toDouble() < coarse["localSizeM"].toDouble());
        QCOMPARE(coarseResult["comparisonNode"],fineResult["comparisonNode"]);
        const uint size = refined.getNNodes();
        args["nodePhysicalId"] = 987654321;
        QVERIFY(!AgentPlanarResults::refine(model,args,refined,summary,error));
        QVERIFY(!AgentPlanarResults::assess(model,result,error,987654321));
        args["nodePhysicalId"] = corner["nodePhysicalId"]; args["radiusM"] = 1e6;
        QVERIFY(!AgentPlanarResults::refine(model,args,refined,summary,error));
        args["radiusM"] = 0.2; args["unknown"] = 0;
        QVERIFY(!AgentPlanarResults::refine(model,args,refined,summary,error));
        QCOMPARE(refined.getNNodes(), size);
    }

    void rejectsIncompleteAndNonfiniteFields()
    {
        auto model = fixture();
        auto &stress = model.getVariable(model.findVariable(R_VARIABLE_STRESS_VON_MISES));
        stress.setValue(0,model.getSurface(0).get(0),std::numeric_limits<double>::quiet_NaN());
        QJsonObject result;
        QString error;
        QVERIFY(!AgentPlanarResults::assess(model,result,error));
        QVERIFY(!error.isEmpty());
        model.removeAllVariables();
        QVERIFY(!AgentPlanarResults::assess(model,result,error));
    }
};

QTEST_APPLESS_MAIN(TestAgentPlanarResults)
#include "tst_agent_planar_results.moc"
