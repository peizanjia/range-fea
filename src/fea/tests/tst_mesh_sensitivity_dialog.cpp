#include <QtTest>
#include <QApplication>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDir>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QScopeGuard>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QToolButton>

#include <cmath>
#include <array>
#include <map>
#include <limits>
#include <set>
#include <rbl_error.h>
#include <rsolver.h>
#include <rmesh_adaptivity.h>
#include <rmesh_sensitivity.h>
#include "mesh_sensitivity_dialog.h"

namespace {
constexpr double force = 1000.0;
constexpr double modulus = 2.0e11;
constexpr double length = 2.0;
constexpr double width = 0.1;
constexpr double thickness = 0.01;
constexpr double tipMm = 1000.0 * force * length / (modulus * width * thickness);

RElement element(RElementType type, std::initializer_list<uint> nodes)
{
    RElement value(type);
    uint i = 0;
    for (uint node : nodes) value.setNodeId(i++, node);
    return value;
}

RModel strip(bool triangular = false)
{
    RModel model;
    model.setName("Mesh sensitivity axial strip");
    for (uint x = 0; x < 3; ++x)
        for (uint y = 0; y < 2; ++y)
            model.addNode(RNode(double(x), double(y) * width, 0));
    for (uint cell = 0; cell < 2; ++cell)
    {
        const uint a = 2 * cell, b = a + 2, c = a + 3, d = a + 1;
        if (triangular)
        {
            model.addElement(element(R_ELEMENT_TRI1, {a, b, c}), true, 0);
            model.addElement(element(R_ELEMENT_TRI1, {a, c, d}), true, 0);
        }
        else model.addElement(element(R_ELEMENT_QUAD1, {a, b, c, d}), true, 0);
    }
    RMaterial material(RMaterial::Solid);
    RMaterialProperty elastic(RMaterialProperty::ModulusOfElasiticity);
    elastic.add(293.15, modulus); material.add(elastic);
    RMaterialProperty poisson(RMaterialProperty::PoissonRatio);
    poisson.add(293.15, 0.0); material.add(poisson);
    RMaterialProperty density(RMaterialProperty::Density);
    density.add(293.15, 7800.0); material.add(density);
    RMaterialProperty expansion(RMaterialProperty::ThermalExpansionCoefficient);
    expansion.add(293.15, 0.0); material.add(expansion);
    auto &surface = model.getSurface(0);
    surface.setMaterial(material);
    surface.setThickness(thickness);
    surface.setStructuralFormulation(RElementFormulation::PlaneStress);
    // The patch-test oracle has no body load; do not rely on gravity defaults.
    REnvironmentCondition gravity(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
    gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_X)).add(0, 0);
    gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_Y)).add(0, 0);
    gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_Z)).add(0, 0);
    surface.addEnvironmentCondition(gravity);
    // Component constraints leave axial extension free over the entire strip.
    RBoundaryCondition lateral(R_BOUNDARY_CONDITION_DISPLACEMENT);
    lateral.getComponent(lateral.findComponentPosition(R_VARIABLE_DISPLACEMENT_X)).setEnabled(false);
    lateral.getComponent(lateral.findComponentPosition(R_VARIABLE_DISPLACEMENT_Y)).add(0, 0);
    lateral.getComponent(lateral.findComponentPosition(R_VARIABLE_DISPLACEMENT_Z)).add(0, 0);
    surface.addBoundaryCondition(lateral);
    model.addElement(element(R_ELEMENT_TRUSS1, {0, 1}), true, 0);
    model.getLine(0).setCrossArea(0);
    RBoundaryCondition root(R_BOUNDARY_CONDITION_DISPLACEMENT);
    root.getComponent(root.findComponentPosition(R_VARIABLE_DISPLACEMENT_X)).add(0, 0);
    root.getComponent(root.findComponentPosition(R_VARIABLE_DISPLACEMENT_Y)).setEnabled(false);
    root.getComponent(root.findComponentPosition(R_VARIABLE_DISPLACEMENT_Z)).setEnabled(false);
    model.getLine(0).addBoundaryCondition(root);
    model.addElement(element(R_ELEMENT_TRUSS1, {4, 5}), true, 1);
    model.getLine(1).setCrossArea(0);
    RBoundaryCondition load(R_BOUNDARY_CONDITION_FORCE);
    load.getComponent(load.findComponentPosition(R_VARIABLE_FORCE_X)).add(0, force);
    load.getComponent(load.findComponentPosition(R_VARIABLE_FORCE_Y)).add(0, 0);
    load.getComponent(load.findComponentPosition(R_VARIABLE_FORCE_Z)).add(0, 0);
    model.getLine(1).addBoundaryCondition(load);
    model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
    model.getTimeSolver().setEnabled(false);
    auto &cg = model.getMatrixSolverConf(RMatrixSolverConf::CG);
    cg.setNInnerIterations(1000); cg.setNOuterIterations(1000);
    cg.setSolverCvgValue(1e-12); cg.setOutputFrequency(0);
    return model;
}

// Independent XY quadrature oracle: integrate the actual quadratic geometry,
// rather than approximating a TRI2 by its three corner nodes.
struct CourseMetrics
{
    double area = 0, cabinetY = 0, gravityY = 0, reactionY = 0;
    double maximumSupportDisplacement = 0, topDownMm = 0, mDownMm = 0;
    std::set<uint> supports, fullyClamped;
};

CourseMetrics courseMetrics(const RModel &model)
{
    CourseMetrics result;
    std::vector<double> externalY(model.getNNodes(), 0.0);
    const auto collectSupports = [&](const auto &group) {
        if (!group.hasBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT)) return;
        const auto &bc = group.getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
        const auto &y = bc.getComponent(bc.findComponentPosition(R_VARIABLE_DISPLACEMENT_Y));
        if (!y.getEnabled()) return;
        bool full = true;
        for (auto type : {R_VARIABLE_DISPLACEMENT_X, R_VARIABLE_DISPLACEMENT_Y, R_VARIABLE_DISPLACEMENT_Z})
        {
            const auto &component = bc.getComponent(bc.findComponentPosition(type));
            full = full && component.getEnabled() && component.getValue(0) == 0;
        }
        for (uint i = 0; i < group.size(); ++i)
            for (uint j = 0; j < model.getElement(group.get(i)).size(); ++j)
            {
                const uint node = model.getElement(group.get(i)).getNodeId(j);
                result.supports.insert(node);
                if (full) result.fullyClamped.insert(node);
            }
    };
    for (uint g = 0; g < model.getNPoints(); ++g) collectSupports(model.getPoint(g));
    for (uint g = 0; g < model.getNLines(); ++g)
    {
        const auto &line = model.getLine(g);
        collectSupports(line);
        if (!line.hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE)) continue;
        const auto &bc = line.getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
        const auto &y = bc.getComponent(bc.findComponentPosition(R_VARIABLE_FORCE_Y));
        if (!y.getEnabled()) continue;
        for (uint i = 0; i < line.size(); ++i)
        {
            const auto &cell = model.getElement(line.get(i));
            const double value = y.getValue(0);
            result.cabinetY += value;
            // These course carrier edges are straight quadratic lines.
            for (uint q = 0; q < RElement::getNIntegrationPoints(cell.getType()); ++q)
            {
                const auto &shape = RElement::getShapeFunction(cell.getType(), q);
                double dx = 0, dy = 0, edgeLength = 0;
                cell.findLength(model.getNodes(), edgeLength);
                for (uint n = 0; n < cell.size(); ++n)
                {
                    dx += shape.getDN()[n][0] * model.getNode(cell.getNodeId(n)).getX();
                    dy += shape.getDN()[n][0] * model.getNode(cell.getNodeId(n)).getY();
                }
                const double scale = std::hypot(dx, dy) * shape.getW() * value / edgeLength;
                for (uint n = 0; n < cell.size(); ++n)
                    externalY[cell.getNodeId(n)] += scale * shape.getN()[n];
            }
        }
    }
    for (uint g = 0; g < model.getNSurfaces(); ++g)
    {
        const auto &surface = model.getSurface(g);
        const auto &material = surface.getMaterial();
        const double rho = material.get(material.findPosition(RMaterialProperty::Density)).getValue(0);
        const auto &gravity = surface.getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
        const double gy = gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_Y)).getValue(0);
        for (uint i = 0; i < surface.size(); ++i)
        {
            const auto &cell = model.getElement(surface.get(i));
            for (uint q = 0; q < RElement::getNIntegrationPoints(cell.getType()); ++q)
            {
                const auto &shape = RElement::getShapeFunction(cell.getType(), q);
                double xr = 0, xs = 0, yr = 0, ys = 0;
                for (uint n = 0; n < cell.size(); ++n)
                {
                    const auto &node = model.getNode(cell.getNodeId(n));
                    xr += shape.getDN()[n][0] * node.getX();
                    xs += shape.getDN()[n][1] * node.getX();
                    yr += shape.getDN()[n][0] * node.getY();
                    ys += shape.getDN()[n][1] * node.getY();
                }
                const double area = std::abs(xr * ys - xs * yr) * shape.getW();
                result.area += area;
                const double force = area * surface.getThickness() * rho * gy;
                result.gravityY += force;
                for (uint n = 0; n < cell.size(); ++n)
                    externalY[cell.getNodeId(n)] += shape.getN()[n] * force;
            }
        }
    }
    const uint displacement = model.findVariable(R_VARIABLE_DISPLACEMENT);
    const uint forceId = model.findVariable(R_VARIABLE_FORCE);
    if (displacement == RConstants::eod || forceId == RConstants::eod)
        throw std::runtime_error("Course verification requires a fresh native solve");
    const auto &u = model.getVariable(displacement);
    for (uint n : result.supports)
    {
        result.reactionY += model.getVariable(forceId).getValue(1, n) - externalY[n];
        for (uint c = 0; c < 3; ++c)
            result.maximumSupportDisplacement = std::max(result.maximumSupportDisplacement, std::abs(u.getValue(c, n)));
    }
    // The course objective is the exact maximum of the quadratic interpolation
    // on the left-span top edge, including stationary points between nodes.
    for (uint e = 0; e < model.getNElements(); ++e)
    {
        const auto &cell = model.getElement(e);
        if (cell.getType() != R_ELEMENT_TRI2) continue;
        for (uint side = 0; side < 3; ++side)
        {
            const uint a = cell.getNodeId(side), b = cell.getNodeId((side + 1) % 3), m = cell.getNodeId(3 + side);
            const auto onTop = [&](uint n) { const auto &v = model.getNode(n);
                return std::abs(v.getY() - 4.1) < 1e-9 && v.getX() >= 0.4 - 1e-9 && v.getX() <= 6.4 + 1e-9; };
            if (!onTop(a) || !onTop(b) || !onTop(m)) continue;
            const double first = -1000 * u.getValue(1, a), last = -1000 * u.getValue(1, b), mid = -1000 * u.getValue(1, m);
            result.topDownMm = std::max({result.topDownMm, first, last, mid});
            const double qa = 0.5 * (first + last) - mid, qb = 0.5 * (last - first);
            if (qa < 0 && std::abs(qb / (2 * qa)) < 1)
                result.topDownMm = std::max(result.topDownMm, mid - qb * qb / (4 * qa));
        }
    }
    const auto m = RMeshSensitivity::measurements(model, {RR3Vector(3.4, 3.3, 0)});
    result.mDownMm = -m.first().toObject().value("uyMm").toDouble();
    return result;
}

// Integrated XY force and out-of-plane moment of the actual line geometry.
std::array<double, 3> boundaryResultant(const RModel &model)
{
    std::array<double, 3> result{};
    for (uint g = 0; g < model.getNLines(); ++g)
    {
        const auto &line = model.getLine(g);
        if (!line.hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE)) continue;
        const auto &bc = line.getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
        const auto &x = bc.getComponent(bc.findComponentPosition(R_VARIABLE_FORCE_X));
        const auto &y = bc.getComponent(bc.findComponentPosition(R_VARIABLE_FORCE_Y));
        const double fx = x.getEnabled() ? x.getValue(0) : 0, fy = y.getEnabled() ? y.getValue(0) : 0;
        for (uint j = 0; j < line.size(); ++j)
        {
            const auto &cell = model.getElement(line.get(j));
            double length = 0; cell.findLength(model.getNodes(), length);
            for (uint q = 0; q < RElement::getNIntegrationPoints(cell.getType()); ++q)
            {
                const auto &shape = RElement::getShapeFunction(cell.getType(), q);
                double px = 0, py = 0, dx = 0, dy = 0;
                for (uint n = 0; n < cell.size(); ++n)
                {
                    const auto &node = model.getNode(cell.getNodeId(n));
                    px += shape.getN()[n] * node.getX(); py += shape.getN()[n] * node.getY();
                    dx += shape.getDN()[n][0] * node.getX(); dy += shape.getDN()[n][0] * node.getY();
                }
                const double scale = std::hypot(dx, dy) * shape.getW() / length;
                result[0] += scale * fx; result[1] += scale * fy;
                result[2] += scale * (px * fy - py * fx);
            }
        }
    }
    return result;
}

QJsonArray namedCourseGroups(const RModel &model)
{
    QJsonArray rows;
    const auto bounds = [&](const RElementGroup &group) {
        double xmin = std::numeric_limits<double>::max(), ymin = xmin, xmax = -xmin, ymax = -xmin;
        for (uint i = 0; i < group.size(); ++i)
        {
            const auto &cell = model.getElement(group.get(i));
            for (uint n = 0; n < cell.size(); ++n)
            {
                const auto &p = model.getNode(cell.getNodeId(n));
                xmin = std::min(xmin, p.getX()); xmax = std::max(xmax, p.getX());
                ymin = std::min(ymin, p.getY()); ymax = std::max(ymax, p.getY());
            }
        }
        return QJsonArray{xmin, ymin, xmax, ymax};
    };
    for (uint g = 0; g < model.getNLines(); ++g)
    {
        const auto &line = model.getLine(g);
        const bool foot = line.getName().startsWith("Foot ");
        const bool cabinet = line.getName().startsWith("Cabinet ");
        if (!foot && !cabinet && !line.hasCadCircle()) continue;
        QJsonObject row{{"kind", foot ? "foot" : cabinet ? "cabinet" : "circle"},
            {"name", line.getName()}, {"physicalId", int(line.getPhysicalId())},
            {"elements", int(line.size())}, {"boundsM", bounds(line)}};
        if (foot)
        {
            bool clamped = line.hasBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
            if (clamped)
            {
                const auto &bc = line.getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
                for (auto type : {R_VARIABLE_DISPLACEMENT_X, R_VARIABLE_DISPLACEMENT_Y, R_VARIABLE_DISPLACEMENT_Z})
                {
                    const auto &c = bc.getComponent(bc.findComponentPosition(type));
                    clamped = clamped && c.getEnabled() && c.getValue(0) == 0;
                }
            }
            row.insert("xyzClamped", clamped);
        }
        if (cabinet)
        {
            double fy = 0;
            if (line.hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE))
            {
                const auto &bc = line.getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
                const auto &c = bc.getComponent(bc.findComponentPosition(R_VARIABLE_FORCE_Y));
                if (c.getEnabled()) fy = line.size() * c.getValue(0);
            }
            row.insert("forceY_N", fy);
        }
        if (line.hasCadCircle())
        {
            const auto &c = line.getCadCircleCenter();
            row.insert("cadCircle", QJsonArray{c[0], c[1], c[2], line.getCadCircleRadius()});
        }
        rows.append(row);
    }
    for (uint g = 0; g < model.getNSurfaces(); ++g)
    {
        const auto &surface = model.getSurface(g);
        const auto &material = surface.getMaterial();
        const auto property = [&](RMaterialProperty::Type type) { return material.get(material.findPosition(type)).getValue(0); };
        const auto &gravity = surface.getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
        rows.append(QJsonObject{{"kind", "surface"}, {"name", surface.getName()},
            {"physicalId", int(surface.getPhysicalId())}, {"elements", int(surface.size())}, {"boundsM", bounds(surface)},
            {"material", material.getName()}, {"modulusPa", property(RMaterialProperty::ModulusOfElasiticity)},
            {"poissonRatio", property(RMaterialProperty::PoissonRatio)}, {"densityKgM3", property(RMaterialProperty::Density)},
            {"thicknessM", surface.getThickness()},
            {"gravityY_Ms2", gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_Y)).getValue(0)}});
    }
    return rows;
}

QJsonObject readJson(const QString &path)
{
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QJsonDocument::fromJson(file.readAll()).object();
}

QString studyPath(const QString &root)
{
    const auto entries = QDir(root).entryList({"mesh-study-*"}, QDir::Dirs | QDir::NoDotAndDotDot);
    return entries.size() == 1 ? QDir(root).filePath(entries.first()) : QString();
}

QJsonObject reviewEvidence(MeshSensitivityDialog &dialog)
{
    QSignalSpy spy(&dialog, &MeshSensitivityDialog::reviewRequested);
    QTest::mouseClick(dialog.findChild<QPushButton *>("meshSensitivityReview"), Qt::LeftButton);
    if (spy.size() != 1) return {};
    const QByteArray question = spy.first().first().toString().toUtf8();
    return QJsonDocument::fromJson(question.mid(question.indexOf('\n') + 1)).object();
}
}

class TestMeshSensitivityDialog : public QObject
{
    Q_OBJECT
private:
    RModel baseline;
    QString artifactRoot;
    QString solver;
private slots:
    void disabledComponentsAndContinuationQualification()
    {
        auto source = strip(true);
        auto &lateral = source.getSurface(0).getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
        lateral.getComponent(lateral.findComponentPosition(R_VARIABLE_DISPLACEMENT_X)).clear();
        auto &load = source.getLine(1).getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
        auto &disabled = load.getComponent(load.findComponentPosition(R_VARIABLE_FORCE_Y));
        disabled.setEnabled(false); disabled.clear();
        QVERIFY2(RMeshSensitivity::eligibility(source).isEmpty(), qPrintable(RMeshSensitivity::eligibility(source)));
        load.getComponent(load.findComponentPosition(R_VARIABLE_FORCE_X)).clear();
        QVERIFY(!RMeshSensitivity::eligibility(source).isEmpty());
        source = strip(true);
        source.getProblemSetup().getStructuralStaticContinuationSetup().enabled = true;
        QVERIFY(!RMeshSensitivity::eligibility(source).isEmpty());
        QVERIFY(!RMeshAdaptivity::eligibility(source).isEmpty());
    }
    void adaptiveControlsExplainUnavailableScope()
    {
        QTemporaryDir artifacts(artifactRoot + "/adaptive-controls-XXXXXX");
        QVERIFY(artifacts.isValid());
        RModel unsupportedModel(baseline);
        unsupportedModel.getProblemSetup().getStructuralStaticContinuationSetup().enabled = true;
        MeshSensitivityDialog unsupported(unsupportedModel, solver, artifacts.path(), "unsupported", 1,
                                          [] { return true; }, false);
        auto *start = unsupported.findChild<QPushButton *>("meshSensitivityAdaptiveStart");
        auto *reason = unsupported.findChild<QLabel *>("meshSensitivityAdaptiveAvailability");
        QVERIFY(start); QVERIFY(reason); QVERIFY(!start->isEnabled());
        QVERIFY(reason->text().contains("unavailable"));
        QVERIFY(reason->text().size() > QStringLiteral("Adaptive refinement unavailable: ").size());
        MeshSensitivityDialog stale(baseline, solver, artifacts.path(), "stale", 1,
                                    [] { return false; }, false);
        QVERIFY(!stale.findChild<QPushButton *>("meshSensitivityAdaptiveStart")->isEnabled());
        QVERIFY(stale.findChild<QLabel *>("meshSensitivityAdaptiveAvailability")->text().contains("source model"));
        QVERIFY(QDir(artifacts.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
    }
    void initTestCase()
    {
        artifactRoot = qEnvironmentVariable("RANGE_MESH_TEST_ARTIFACTS");
        QVERIFY(QDir(artifactRoot).isAbsolute());
        solver = qEnvironmentVariable("RANGE_MESH_TEST_SOLVER");
        QVERIFY2(QFileInfo(solver).isExecutable(), "RANGE_MESH_TEST_SOLVER must name the real native solver");
        baseline = strip();
        try { RSolver native(baseline, QString(), QString()); native.run(); }
        catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
        const uint displacement = baseline.findVariable(R_VARIABLE_DISPLACEMENT);
        QVERIFY(displacement != RConstants::eod);
        QVERIFY(std::abs(baseline.getVariable(displacement).getValue(0, 4) * 1000 - tipMm) < 1e-7);
        // Include a point inside an element: nearest-node lookup cannot pass.
        baseline.getMonitoringPointManager().push_back(RMonitoringPoint(R_VARIABLE_DISPLACEMENT, RR3Vector(0.37, 0.035, 0)));
        baseline.getMonitoringPointManager().push_back(RMonitoringPoint(R_VARIABLE_DISPLACEMENT, RR3Vector(2, 0.05, 0)));
    }

    void refinementIsExplicitAndAcceptanceHasReceipt()
    {
        QTemporaryDir artifacts(artifactRoot + "/explicit-XXXXXX");
        QVERIFY(artifacts.isValid());
        MeshSensitivityDialog dialog(baseline, solver, artifacts.path(), "document-a", 7, [] { return true; }, true);
        dialog.show();
        auto *scope = dialog.findChild<QComboBox *>("meshSensitivityScope");
        QVERIFY(scope);
        scope->setCurrentIndex(scope->findData("global"));
        QVERIFY(dialog.belongsTo({"document-a", 7}));
        QVERIFY(!dialog.belongsTo({"document-a", 8}));
        auto *table = dialog.findChild<QTableWidget *>("meshSensitivityPoints");
        auto *refine = dialog.findChild<QPushButton *>("meshSensitivityRefine");
        auto *accept = dialog.findChild<QPushButton *>("meshSensitivityAccept");
        auto *status = dialog.findChild<QLabel *>("meshSensitivityStatus");
        QVERIFY2(table->rowCount() == 2, qPrintable(status->text()));
        QVERIFY(refine->isEnabled());
        QTest::qWait(50);
        QVERIFY(!dialog.isRunning());
        QVERIFY(QDir(artifacts.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
        const auto initial = reviewEvidence(dialog);
        QCOMPARE(initial.value("status").toString(), "no_comparison");
        QCOMPARE(initial.value("attempts").toArray().size(), 0);
        QCOMPARE(initial.value("levels").toArray().size(), 1);
        QVERIFY(!dialog.isRunning());
        QTest::mouseClick(refine, Qt::LeftButton);
        QVERIFY(!accept->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 120000);
        const QString directory = studyPath(artifacts.path());
        QVERIFY(!directory.isEmpty());
        auto receipt = readJson(directory + "/study.json");
        const auto attempts = receipt.value("attempts").toArray();
        QCOMPARE(attempts.size(), 1);
        QCOMPARE(attempts.first().toObject().value("status").toString(), "complete");
        QCOMPARE(receipt.value("maximumAttempts").toInt(), 3);
        QCOMPARE(receipt.value("maximumElements").toInt(), 200000);
        QCOMPARE(receipt.value("maximumSecondsPerSolve").toInt(), 120);
        const auto levels = receipt.value("levels").toArray();
        QCOMPARE(levels.size(), 2);
        QCOMPARE(levels[0].toObject().value("elements").toInt(), 4);
        QCOMPARE(levels[1].toObject().value("elements").toInt(), 12);
        const auto oldPoints = levels[0].toObject().value("points").toArray();
        const auto points = levels[1].toObject().value("points").toArray();
        QCOMPARE(points.size(), oldPoints.size());
        double maxDelta = 0;
        for (qsizetype i = 0; i < points.size(); ++i)
        {
            const auto point = points[i].toObject(), old = oldPoints[i].toObject();
            QCOMPARE(point.value("xM"), old.value("xM"));
            QCOMPARE(point.value("yM"), old.value("yM"));
            const double expected = tipMm * point.value("xM").toDouble() / length;
            QVERIFY(std::abs(point.value("uxMm").toDouble() - expected) < 1e-7);
            QVERIFY(std::abs(point.value("uyMm").toDouble()) < 1e-8);
            maxDelta = std::max(maxDelta, std::abs(point.value("uxMm").toDouble() - old.value("uxMm").toDouble()));
            maxDelta = std::max(maxDelta, std::abs(point.value("uyMm").toDouble() - old.value("uyMm").toDouble()));
        }
        QVERIFY(std::abs(receipt.value("maximumAdjacentChangeMm").toDouble() - maxDelta) < 1e-12);
        QCOMPARE(receipt.value("status").toString(), "within_tolerance");
        QVERIFY(status->text().contains("within tolerance"));
        QVERIFY(accept->isEnabled());
        if (qEnvironmentVariableIsSet("RANGE_MESH_CAPTURE_DIALOG"))
            QVERIFY(dialog.grab().save(artifactRoot + "/review-dialog.png"));
        QTest::mouseClick(accept, Qt::LeftButton);
        receipt = readJson(directory + "/study.json");
        QCOMPARE(receipt.value("status").toString(), "accepted_with_comparison");
        QCOMPARE(receipt.value("sourceRevision").toString(), "7");
        const auto decision = receipt.value("decision").toObject();
        QVERIFY(!decision.value("acceptedUtc").toString().isEmpty());
        QFile result(directory + "/" + decision.value("result").toString());
        QVERIFY(result.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromLatin1(QCryptographicHash::hash(result.readAll(), QCryptographicHash::Sha256).toHex()),
                 decision.value("resultSha256").toString());
        QVERIFY(!refine->isEnabled());
        QSignalSpy opened(&dialog, &MeshSensitivityDialog::openResultRequested);
        QTest::mouseClick(dialog.findChild<QPushButton *>("meshSensitivityOpen"), Qt::LeftButton);
        QCOMPARE(opened.size(), 1);
        QCOMPARE(opened.first().first().toString(), result.fileName());
        QCOMPARE(opened.first().at(1).toString(), directory);
        QCOMPARE(opened.first().at(2).toString(), decision.value("resultSha256").toString());
        // The dialog owns a detached copy; source mesh/results remain unchanged.
        QCOMPARE(baseline.getNNodes(), 6u);
        QCOMPARE(baseline.getNElements(), 4u);
    }

    void acceptBaselineSkipsAllSolves()
    {
        QTemporaryDir artifacts(artifactRoot + "/accept-baseline-XXXXXX");
        QVERIFY(artifacts.isValid());
        MeshSensitivityDialog dialog(baseline, solver, artifacts.path(), "document-reviewed", 1,
                                     [] { return true; }, true);
        dialog.show();
        auto *accept = dialog.findChild<QPushButton *>("meshSensitivityAccept");
        QVERIFY(accept->isEnabled());
        QTest::mouseClick(accept, Qt::LeftButton);
        QVERIFY(!dialog.isRunning());
        const auto receipt = readJson(studyPath(artifacts.path()) + "/study.json");
        QCOMPARE(receipt.value("status").toString(), "accepted_by_review");
        QVERIFY(receipt.value("attempts").toArray().isEmpty());
        QCOMPARE(receipt.value("levels").toArray().size(), 1);
    }

    void sourceRevisionDisablesMutationButAllowsEvidenceReview()
    {
        QTemporaryDir artifacts(artifactRoot + "/stale-XXXXXX");
        bool current = true;
        MeshSensitivityDialog dialog(baseline, solver, artifacts.path(), "document-b", 9, [&] { return current; }, true);
        dialog.show();
        current = false;
        dialog.refresh();
        QVERIFY(!dialog.findChild<QPushButton *>("meshSensitivityRefine")->isEnabled());
        QVERIFY(!dialog.findChild<QPushButton *>("meshSensitivityAccept")->isEnabled());
        const auto evidence = reviewEvidence(dialog);
        QCOMPARE(evidence.value("status").toString(), "stale_source");
        QCOMPARE(evidence.value("attempts").toArray().size(), 0);
        QVERIFY(!dialog.isRunning());
        QVERIFY(QDir(artifacts.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
    }

    void localTriangularRefinementPreservesLoadsAndConformity()
    {
        QTemporaryDir artifacts(artifactRoot + "/local-tri-XXXXXX");
        QVERIFY(artifacts.isValid());
        RModel source = strip(true);
        constexpr double gravityX = 9.81;
        constexpr double densityValue = 7800.0;
        REnvironmentCondition gravity(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
        gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_X)).add(0, gravityX);
        gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_Y)).add(0, 0);
        gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_Z)).add(0, 0);
        source.getSurface(0).addEnvironmentCondition(gravity);
        try { RSolver native(source, QString(), QString()); native.run(); }
        catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
        source.getMonitoringPointManager().push_back(
            RMonitoringPoint(R_VARIABLE_DISPLACEMENT, RR3Vector(length, width / 2, 0)));
        MeshSensitivityDialog dialog(source, solver, artifacts.path(), "document-local-tri", 3,
                                     [] { return true; }, true);
        dialog.show();
        auto *scope = dialog.findChild<QComboBox *>("meshSensitivityScope");
        QVERIFY(scope);
        const int localIndex = scope->findData("local");
        QVERIFY(localIndex >= 0);
        scope->setCurrentIndex(localIndex);
        // Expose the radius control through the same options toggle as a user.
        auto *options = dialog.findChild<QToolButton *>();
        QVERIFY(options);
        QTest::mouseClick(options, Qt::LeftButton);
        auto *radius = dialog.findChild<QDoubleSpinBox *>("meshSensitivityRadius");
        QVERIFY(radius->isVisible());
        radius->setValue(0.001);
        auto *refine = dialog.findChild<QPushButton *>("meshSensitivityRefine");
        QVERIFY(refine->isEnabled());
        QTest::mouseClick(refine, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 120000);
        const QString directory = studyPath(artifacts.path());
        const auto receipt = readJson(directory + "/study.json");
        const auto attempts = receipt.value("attempts").toArray();
        QCOMPARE(attempts.size(), 1);
        const auto attempt = attempts.first().toObject();
        QCOMPARE(attempt.value("status").toString(), "complete");
        QCOMPARE(attempt.value("scope").toString(), "local");
        QCOMPARE(attempt.value("radiusM").toDouble(), 0.001);
        QCOMPARE(attempt.value("pointM").toArray(), (QJsonArray{length, width / 2, 0.0}));
        const auto levels = receipt.value("levels").toArray();
        QCOMPARE(levels.size(), 2);
        const QString attemptDirectory = directory + "/" + attempt.value("directory").toString();
        RModel candidate, result;
        candidate.read(attemptDirectory + "/candidate.rbm");
        result.read(attemptDirectory + "/run-00000.rbm");
        QVERIFY(candidate.getNElements() > source.getNElements());
        // Four original TRI3 cells and two line carriers would become 20 elements
        // under full subdivision; this point must select a strictly smaller pass.
        QVERIFY(candidate.getNElements() < 4u * 4u + 2u * 2u);
        QVERIFY(candidate.getNElements() <= MeshSensitivityDialog::maximumElements);
        QCOMPARE(result.getNElements(), candidate.getNElements());
        QCOMPARE(result.getNNodes(), candidate.getNNodes());
        for (uint n = 0; n < source.getNNodes(); ++n)
        {
            QCOMPARE(candidate.getNode(n).getX(), source.getNode(n).getX());
            QCOMPARE(candidate.getNode(n).getY(), source.getNode(n).getY());
        }
        // No retained child edge may jump over any mesh node. This checks the
        // transition triangles as well as both sides of each original split edge.
        for (uint e = 0; e < candidate.getNElements(); ++e)
        {
            const auto &cell = candidate.getElement(e);
            const uint edgeCount = cell.getType() == R_ELEMENT_TRI1 ? 3u : 1u;
            for (uint edgeIndex = 0; edgeIndex < edgeCount; ++edgeIndex)
            {
                const uint aId = cell.getNodeId(edgeIndex), bId = cell.getNodeId((edgeIndex + 1) % cell.size());
                const auto &a = candidate.getNode(aId), &b = candidate.getNode(bId);
                const double dx = b.getX() - a.getX(), dy = b.getY() - a.getY();
                const double squaredLength = dx * dx + dy * dy;
                for (uint n = 0; n < candidate.getNNodes(); ++n)
                {
                    if (n == aId || n == bId) continue;
                    const auto &p = candidate.getNode(n);
                    const double px = p.getX() - a.getX(), py = p.getY() - a.getY();
                    const double fraction = (px * dx + py * dy) / squaredLength;
                    const bool hanging = fraction > 1e-9 && fraction < 1 - 1e-9
                        && std::abs(dx * py - dy * px) < 1e-10 * squaredLength;
                    QVERIFY2(!hanging, qPrintable(QString("Node %1 hangs on element %2 edge %3-%4")
                                                .arg(n).arg(e).arg(aId).arg(bId)));
                }
            }
        }
        const auto &surface = candidate.getSurface(0);
        const auto &material = surface.getMaterial();
        QCOMPARE(material.get(material.findPosition(RMaterialProperty::Density)).getValue(0), densityValue);
        const auto &retainedGravity = surface.getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
        QCOMPARE(retainedGravity.getComponent(retainedGravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_X)).getValue(0), gravityX);
        double totalForce = 0;
        uint loadedSegments = 0;
        for (uint g = 0; g < candidate.getNLines(); ++g)
        {
            const auto &line = candidate.getLine(g);
            if (!line.hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE)) continue;
            const auto &load = line.getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
            totalForce += line.size() * load.getComponent(load.findComponentPosition(R_VARIABLE_FORCE_X)).getValue(0);
            loadedSegments += line.size();
        }
        QCOMPARE(loadedSegments, 2u);
        QCOMPARE(totalForce, force);
        // Reciprocal work with the exact affine unit-traction solution gives
        // this mean tip displacement, including the nonzero distributed gravity.
        const double expectedMm = tipMm + 1000 * densityValue * gravityX * length * length / (2 * modulus);
        const uint displacement = result.findVariable(R_VARIABLE_DISPLACEMENT);
        QVERIFY(displacement != RConstants::eod);
        uint midpoint = RConstants::eod;
        for (uint n = 0; n < result.getNNodes(); ++n)
            if (result.getNode(n).getX() == length && result.getNode(n).getY() == width / 2)
                midpoint = n;
        QVERIFY(midpoint != RConstants::eod);
        const auto &values = result.getVariable(displacement);
        const double meanTipMm = 1000 * (0.25 * values.getValue(0, 4)
            + 0.5 * values.getValue(0, midpoint) + 0.25 * values.getValue(0, 5));
        QVERIFY2(std::abs(meanTipMm - expectedMm) < 1e-7,
                 qPrintable(QString("Mean tip %1 mm; force+gravity oracle %2 mm").arg(meanTipMm, 0, 'g', 15).arg(expectedMm, 0, 'g', 15)));
        const auto points = levels.last().toObject().value("points").toArray();
        QCOMPARE(points.size(), 1);
        const auto point = points.first().toObject();
        QCOMPARE(point.value("xM").toDouble(), length);
        QCOMPARE(point.value("yM").toDouble(), width / 2);
        QVERIFY(std::abs(point.value("uxMm").toDouble() - 1000 * values.getValue(0, midpoint)) < 1e-10);
        QVERIFY(std::abs(point.value("uyMm").toDouble()) < 1e-8);
        QCOMPARE(source.getNNodes(), 6u);
        QCOMPARE(source.getNElements(), 6u);
    }

    void quadraticAffinePatchAndAdaptiveSubdivision()
    {
        RModel source = strip(true);
        std::map<std::pair<uint, uint>, uint> mids;
        for (uint e = 0; e < 4; ++e)
        {
            const auto original = source.getElement(e);
            RElement quadratic(R_ELEMENT_TRI2);
            for (uint n = 0; n < 3; ++n) quadratic.setNodeId(n, original.getNodeId(n));
            for (uint side = 0; side < 3; ++side)
            {
                const uint a = original.getNodeId(side), b = original.getNodeId((side + 1) % 3);
                const auto key = std::minmax(a, b);
                if (!mids.count(key))
                {
                    const auto &pa = source.getNode(a), &pb = source.getNode(b);
                    mids[key] = source.getNNodes();
                    source.addNode(RNode((pa.getX() + pb.getX()) / 2, (pa.getY() + pb.getY()) / 2, 0));
                }
                quadratic.setNodeId(3 + side, mids.at(key));
            }
            source.setElement(e, quadratic, false);
        }
        for (uint e = 4; e < 6; ++e)
        {
            const auto old = source.getElement(e);
            source.setElement(e, element(R_ELEMENT_TRUSS2, {old.getNodeId(0), old.getNodeId(1),
                mids.at(std::minmax(old.getNodeId(0), old.getNodeId(1)))}), false);
        }
        // Legacy Gmsh straight edges can have picometre tangential rounding.
        // Accept the documented 1e-10*h action-point budget, and independently
        // bound the resulting moment change under refinement.
        RModel rounded(source);
        const uint loadMid = mids.at(std::minmax(4u, 5u));
        rounded.setNode(loadMid, RNode(length, width / 2 + 0.5e-10 * width, 0));
        QVERIFY2(RMeshSensitivity::eligibility(rounded).isEmpty(), qPrintable(RMeshSensitivity::eligibility(rounded)));
        const auto oldLoad = boundaryResultant(rounded);
        const auto roundedChild = RMeshSensitivity::refineMarked(rounded, {2}, 1000);
        const auto newLoad = boundaryResultant(roundedChild);
        QVERIFY(std::abs(oldLoad[0] - force) < 1e-8);
        QVERIFY(std::abs(newLoad[0] - oldLoad[0]) < 1e-8);
        QVERIFY(std::abs(newLoad[1] - oldLoad[1]) < 1e-8);
        QVERIFY(std::abs(newLoad[2] - oldLoad[2]) < 1e-10 * force * width);
        RModel nonuniform(source);
        nonuniform.setNode(loadMid, RNode(length, width / 2 + 2e-10 * width, 0));
        QVERIFY(!RMeshSensitivity::eligibility(nonuniform).isEmpty());
        RModel curvedLoad(source);
        curvedLoad.setNode(loadMid, RNode(length + 1e-6 * width, width / 2, 0));
        QVERIFY(!RMeshSensitivity::eligibility(curvedLoad).isEmpty());
        RModel hanging(source);
        hanging.getElement(1).setNodeId(0, mids.at(std::minmax(0u, 2u)));
        QVERIFY(!RMeshSensitivity::eligibility(hanging).isEmpty());
        QVERIFY(!RMeshAdaptivity::eligibility(hanging).isEmpty());
        // A curved P2 boundary must stay on the parent polynomial after h/2;
        // chord quarter points would incorrectly have y=-0.01 here.
        RModel curved(source);
        const uint curvedMid = mids.at(std::minmax(0u, 2u));
        curved.setNode(curvedMid, RNode(0.5, -0.02, 0));
        const auto curvedChildren = RMeshSensitivity::refineMarked(curved, {0}, 1000);
        for (double x : {0.25, 0.75})
        {
            bool found = false;
            for (uint n = 0; n < curvedChildren.getNNodes(); ++n)
                found = found || (std::abs(curvedChildren.getNode(n).getX() - x) < 1e-12
                    && std::abs(curvedChildren.getNode(n).getY() + 0.015) < 1e-12);
            QVERIFY2(found, "Curved TRI2 quarter-edge node left its parent isoparametric geometry");
        }
        // Imported course 01 represents the full quadratic foot trace as one
        // point group. Give that group a deliberately unrelated name.
        const auto rootCondition = source.getLine(0).getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
        source.getLine(0).removeBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
        for (uint n : {0u, 1u, mids.at(std::minmax(0u, 1u))})
            source.addElement(element(R_ELEMENT_POINT, {n}), true, 0);
        source.getPoint(0).setName("Arbitrary quadratic support trace");
        source.getPoint(0).addBoundaryCondition(rootCondition);
        constexpr double patchX = 0.25, patchY = 0.4;
        for (uint n = 0; n < source.getNNodes(); ++n)
        {
            const auto node = source.getNode(n);
            source.setNode(n, RNode(node.getX() + patchX, node.getY() + patchY, 0));
        }
        QVERIFY2(RMeshAdaptivity::eligibility(source).isEmpty(), qPrintable(RMeshAdaptivity::eligibility(source)));
        for (uint level = 0; level < 3; ++level)
        {
            try { RSolver native(source, QString(), QString()); native.run(); }
            catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
            const uint displacement = source.findVariable(R_VARIABLE_DISPLACEMENT);
            QVERIFY(displacement != RConstants::eod);
            for (uint n = 0; n < source.getNNodes(); ++n)
                QVERIFY(std::abs(1000 * source.getVariable(displacement).getValue(0, n)
                    - tipMm * (source.getNode(n).getX() - patchX) / length) < 1e-7);
            const auto estimate = RMeshAdaptivity::estimate(source, 0.5);
            QVERIFY2(estimate.relativeError < 1e-7, qPrintable(QString::number(estimate.relativeError, 'g', 15)));
            if (level == 0)
            {
                // Three independent point supports describe nodal restraints,
                // not one known quadratic boundary trace for residual masking.
                RModel independent(source);
                const RPoint original = independent.getPoint(0);
                independent.getPoint(0).resize(1);
                for (uint i = 1; i < original.size(); ++i)
                {
                    RPoint single(original); single.resize(1); single.set(0, original.get(i));
                    independent.addPoint(single);
                }
                QVERIFY(RMeshAdaptivity::estimate(independent).relativeError > 1e-6);
            }
            std::set<uint> rootNodes;
            for (uint i = 0; i < source.getPoint(0).size(); ++i)
            {
                const auto &cell = source.getElement(source.getPoint(0).get(i));
                for (uint n = 0; n < cell.size(); ++n) rootNodes.insert(cell.getNodeId(n));
            }
            for (uint n = 0; n < source.getNNodes(); ++n)
                if (std::abs(source.getNode(n).getX() - patchX) < 1e-12) QVERIFY(rootNodes.count(n));
            if (level < 2)
            {
                uint rootCell = RConstants::eod;
                for (uint e = 0; e < source.getNElements(); ++e)
                {
                    const auto &cell = source.getElement(e);
                    if (cell.getType() != R_ELEMENT_TRI2) continue;
                    uint roots = 0;
                    for (uint n = 0; n < 3; ++n)
                        roots += std::abs(source.getNode(cell.getNodeId(n)).getX() - patchX) < 1e-12;
                    if (roots == 2) { rootCell = e; break; }
                }
                QVERIFY(rootCell != RConstants::eod);
                source = RMeshSensitivity::refineMarked(source, {rootCell}, 1000);
            }
        }
    }

    void quadrilateralMarkedRefinementAndAffinePatch()
    {
        RModel source = strip();
        source.setNode(3, RNode(1.2, width, 0)); // two warped isoparametric Q1 cells
        QVERIFY2(RMeshAdaptivity::eligibility(source).isEmpty(), qPrintable(RMeshAdaptivity::eligibility(source)));
        try { RSolver native(source, QString(), QString()); native.run(); }
        catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
        const auto affine = RMeshAdaptivity::estimate(source);
        QVERIFY(affine.relativeError < 1e-7);
        const auto &u = source.getVariable(source.findVariable(R_VARIABLE_DISPLACEMENT));
        for (uint n = 0; n < source.getNNodes(); ++n)
            QVERIFY(std::abs(1000 * u.getValue(0, n) - tipMm * source.getNode(n).getX() / length) < 1e-7);
        RModel clockwise(source);
        for (uint e = 0; e < 2; ++e)
        {
            const auto old = clockwise.getElement(e);
            clockwise.setElement(e, element(R_ELEMENT_QUAD1, {old.getNodeId(0), old.getNodeId(3), old.getNodeId(2), old.getNodeId(1)}), false);
        }
        const auto reversed = RMeshAdaptivity::estimate(clockwise);
        QVERIFY(reversed.relativeError < 1e-7);
        QVERIFY(std::abs(reversed.strainEnergy - affine.strainEnergy) < 1e-10);
        // Two isolated endpoint point restraints must not hide a free edge's
        // distributed traction residual. Preserve the solved field as an oracle.
        RModel independent(source);
        independent.getLine(0).removeBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
        const auto rootBC = source.getLine(0).getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
        for (uint n : {0u, 1u})
        {
            const uint group = independent.getNPoints();
            independent.addElement(element(R_ELEMENT_POINT, {n}), true, group);
            independent.getPoint(group).addBoundaryCondition(rootBC);
        }
        QVERIFY(RMeshAdaptivity::estimate(independent).relativeError > 1e-6);
        RModel mixed(source);
        mixed.setElement(0, element(R_ELEMENT_TRI1, {0, 2, 3}), false);
        QVERIFY(!RMeshAdaptivity::eligibility(mixed).isEmpty());
        QVERIFY(!RMeshSensitivity::supportsLocal(mixed));
        // A grid wider than the selected row/column makes global strip closure
        // observable: distant cells must survive untouched.
        source.setNNodes(35);
        source.setNElements(0);
        source.getSurface(0).resize(0);
        source.getLine(0).resize(0); source.getLine(1).resize(0);
        constexpr uint nx = 6, ny = 4;
        for (uint i = 0; i <= nx; ++i)
            for (uint j = 0; j <= ny; ++j)
                source.setNode(i * (ny + 1) + j, RNode(length * i / nx, width * j / ny, 0));
        for (uint i = 0; i < nx; ++i)
            for (uint j = 0; j < ny; ++j)
            {
                const uint a = i * (ny + 1) + j, b = a + ny + 1;
                source.addElement(element(R_ELEMENT_QUAD1, {a, b, b + 1, a + 1}), true, 0);
            }
        for (uint j = 0; j < ny; ++j)
        {
            source.addElement(element(R_ELEMENT_TRUSS1, {j, j + 1}), true, 0);
            source.addElement(element(R_ELEMENT_TRUSS1, {nx * (ny + 1) + j, nx * (ny + 1) + j + 1}), true, 1 + j);
            source.getLine(1 + j).setCrossArea(0);
        }
        auto &load = source.getLine(1).getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
        load.getComponent(load.findComponentPosition(R_VARIABLE_FORCE_X)).add(0, force / ny);
        const RBoundaryCondition segmentLoad(load);
        for (uint j = 1; j < ny; ++j) source.getLine(1 + j).addBoundaryCondition(segmentLoad);
        auto &gravity = source.getSurface(0).getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
        gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_X)).add(0, 981000.0);
        try { RSolver native(source, QString(), QString()); native.run(); }
        catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
        const auto estimate = RMeshAdaptivity::estimate(source);
        QVERIFY(std::isfinite(estimate.relativeError));
        QVERIFY(estimate.relativeError > 1e-6);
        QVERIFY(!estimate.markedElements.empty());
        const auto global = RMeshSensitivity::refine(source, 1000);
        auto local = RMeshSensitivity::refineMarked(source, {0}, 1000);
        QVERIFY(local.getNElements() > source.getNElements());
        QVERIFY(local.getNElements() < global.getNElements());
        uint unchanged = 0;
        for (uint e = 0; e < source.getNElements(); ++e)
        {
            const auto &old = source.getElement(e);
            if (old.getType() != R_ELEMENT_QUAD1) continue;
            for (uint child = 0; child < local.getNElements(); ++child)
            {
                const auto &cell = local.getElement(child);
                if (cell.getType() != R_ELEMENT_QUAD1) continue;
                bool same = true;
                for (uint n = 0; n < 4; ++n) same = same && old.getNodeId(n) == cell.getNodeId(n);
                if (same) { ++unchanged; break; }
            }
        }
        QVERIFY(unchanged > 0);
        double cabinet = 0, area = 0;
        for (uint g = 0; g < local.getNLines(); ++g)
        {
            const auto &line = local.getLine(g);
            if (!line.hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE)) continue;
            const auto &bc = line.getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
            cabinet += line.size() * bc.getComponent(bc.findComponentPosition(R_VARIABLE_FORCE_X)).getValue(0);
        }
        for (uint i = 0; i < local.getSurface(0).size(); ++i)
        {
            const auto &cell = local.getElement(local.getSurface(0).get(i));
            QCOMPARE(cell.getType(), R_ELEMENT_QUAD1);
            for (uint side = 0; side < 4; ++side)
            {
                const auto &a = local.getNode(cell.getNodeId(side));
                const auto &b = local.getNode(cell.getNodeId((side + 1) % 4));
                const double dx = b.getX() - a.getX(), dy = b.getY() - a.getY();
                const double square = dx * dx + dy * dy;
                for (uint n = 0; n < local.getNNodes(); ++n)
                {
                    const double px = local.getNode(n).getX() - a.getX(), py = local.getNode(n).getY() - a.getY();
                    const double fraction = (px * dx + py * dy) / square;
                    QVERIFY2(!(fraction > 1e-9 && fraction < 1 - 1e-9
                        && std::abs(dx * py - dy * px) < 1e-10 * square), "Hanging node on refined QUAD1 edge");
                }
            }
            double value = 0; QVERIFY(cell.findArea(local.getNodes(), value)); area += value;
        }
        QVERIFY(std::abs(cabinet - force) < 1e-8);
        QVERIFY(std::abs(area - length * width) < 1e-12);
        try { RSolver native(local, QString(), QString()); native.run(); }
        catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
        const auto refined = RMeshAdaptivity::estimate(local);
        QVERIFY(std::isfinite(refined.relativeError));
        const auto values = RMeshSensitivity::measurements(local, {RR3Vector(length, width / 2, 0)});
        const double expected = tipMm + 1000.0 * 7800 * 981000 * length * length / (2 * modulus);
        QVERIFY(std::abs(values.first().toObject().value("uxMm").toDouble() - expected) < 1e-7);
    }

    void quadraticCourseworkFreshAcceptance()
    {
        const QString path = qEnvironmentVariable("RANGE_MESH_TRI2_COURSEWORK_INPUT");
        if (path.isEmpty()) QSKIP("Set RANGE_MESH_TRI2_COURSEWORK_INPUT to fresh 00/01/04 input for acceptance.");
        QTemporaryDir artifacts(artifactRoot + "/tri2-course-XXXXXX");
        QVERIFY(artifacts.isValid());
        artifacts.setAutoRemove(!qEnvironmentVariableIsSet("RANGE_MESH_KEEP_COURSEWORK"));
        RModel source;
        source.read(path);
        QVERIFY2(RMeshAdaptivity::eligibility(source).isEmpty(), qPrintable(RMeshAdaptivity::eligibility(source)));
        auto &cg = source.getMatrixSolverConf(RMatrixSolverConf::CG);
        cg.setNInnerIterations(1000); cg.setNOuterIterations(50000);
        cg.setSolverCvgValue(1e-11); cg.setOutputFrequency(0);
        source.getMonitoringPointManager().clear();
        const uint originalNodes = source.getNNodes(), originalElements = source.getNElements();
        CourseMetrics baselineMetrics;
        QJsonArray levels;
        for (uint level = 0; level < 3; ++level)
        {
            QElapsedTimer timer; timer.start();
            try { RSolver native(source, QString(), QString()); native.run(); }
            catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
            const auto metrics = courseMetrics(source);
            if (level == 0) baselineMetrics = metrics;
            QVERIFY(std::abs(metrics.cabinetY + 840) < 1e-8);
            QVERIFY(metrics.maximumSupportDisplacement < 1e-12);
            bool circleBound = false;
            for (uint g = 0; g < source.getNLines(); ++g)
            {
                const auto &line = source.getLine(g);
                if (!line.hasCadCircle()) continue;
                circleBound = true;
                const auto &center = line.getCadCircleCenter();
                for (uint i = 0; i < line.size(); ++i)
                {
                    const auto &cell = source.getElement(line.get(i));
                    for (uint n = 0; n < cell.size(); ++n)
                    {
                        const auto &node = source.getNode(cell.getNodeId(n));
                        QVERIFY(std::abs(std::hypot(node.getX() - center[0], node.getY() - center[1])
                            - line.getCadCircleRadius()) < 1e-9);
                    }
                }
            }
            if (circleBound)
            {
                // A circle-projected P2 mesh changes its integrated polynomial
                // area slightly toward the CAD circle; density remains fixed.
                QVERIFY(std::abs(metrics.area - baselineMetrics.area) < 1e-4 * baselineMetrics.area);
                QVERIFY(std::abs(metrics.gravityY / metrics.area
                    - baselineMetrics.gravityY / baselineMetrics.area) < 1e-8);
            }
            else
            {
                QVERIFY(std::abs(metrics.area - baselineMetrics.area) < 1e-9);
                QVERIFY(std::abs(metrics.gravityY - baselineMetrics.gravityY) < 1e-7);
            }
            QVERIFY2(std::abs(metrics.reactionY + metrics.cabinetY + metrics.gravityY) < 0.02,
                qPrintable(QString("Reaction %1; applied %2").arg(metrics.reactionY, 0, 'g', 15)
                    .arg(metrics.cabinetY + metrics.gravityY, 0, 'g', 15)));
            QVERIFY(metrics.topDownMm > 0);
            QVERIFY(metrics.mDownMm > 0);
            for (uint n : baselineMetrics.supports) QVERIFY(metrics.supports.count(n));
            for (uint n = 0; n < source.getNNodes(); ++n)
                if (std::abs(source.getNode(n).getY()) < 1e-10) QVERIFY(metrics.fullyClamped.count(n));
            const auto estimate = RMeshAdaptivity::estimate(source, 0.5);
            QVERIFY(std::isfinite(estimate.relativeError));
            QVERIFY(estimate.relativeError >= 0);
            source.write(artifacts.path() + QString("/level-%1.rbm").arg(level), false);
            uint surfaceElements = 0;
            for (uint g = 0; g < source.getNSurfaces(); ++g) surfaceElements += source.getSurface(g).size();
            QJsonObject row{{"level", int(level)}, {"nodes", int(source.getNNodes())}, {"elements", int(source.getNElements())},
                {"surfaceElements", int(surfaceElements)},
                {"areaM2", metrics.area}, {"circleBound", circleBound}, {"cabinetY_N", metrics.cabinetY}, {"gravityY_N", metrics.gravityY},
                {"reactionY_N", metrics.reactionY}, {"topDownMm", metrics.topDownMm}, {"mDownMm", metrics.mDownMm},
                {"relativeIndicator", estimate.relativeError}, {"marked", int(estimate.markedElements.size())},
                {"solveAndEstimateMs", timer.elapsed()}};
            if (level < 2)
            {
                QVERIFY(!estimate.markedElements.empty());
                const auto global = RMeshSensitivity::refine(source, 200000);
                auto candidate = RMeshSensitivity::refineMarked(source, estimate.markedElements, 200000);
                row.insert("localFractionOfGlobalElements", double(candidate.getNElements()) / global.getNElements());
                row.insert("addedElementsFractionOfGlobal", double(candidate.getNElements() - source.getNElements())
                    / (global.getNElements() - source.getNElements()));
                QVERIFY(candidate.getNElements() < global.getNElements());
                source = candidate;
            }
            levels.append(row);
            QFile report(artifacts.path() + "/acceptance.json");
            QVERIFY(report.open(QIODevice::WriteOnly));
            report.write(QJsonDocument(QJsonObject{{"input", path}, {"interpretation", "Mesh sensitivity and heuristic residual guidance; no exact-error certification"},
                {"originalNodes", int(originalNodes)}, {"originalElements", int(originalElements)}, {"levels", levels}}).toJson());
            qInfo().noquote() << "TRI2 course acceptance" << QJsonDocument(row).toJson(QJsonDocument::Compact) << artifacts.path();
        }
    }

    void quadraticCourseworkGuiFreshAcceptance()
    {
        const QString path = qEnvironmentVariable("RANGE_MESH_TRI2_GUI_INPUT");
        if (path.isEmpty()) QSKIP("Set RANGE_MESH_TRI2_GUI_INPUT to the saved CAD-bound course input for GUI acceptance.");
        QTemporaryDir artifacts(artifactRoot + "/tri2-gui-XXXXXX");
        QVERIFY(artifacts.isValid());
        artifacts.setAutoRemove(!qEnvironmentVariableIsSet("RANGE_MESH_KEEP_COURSEWORK"));
        RModel source;
        source.read(path);
        source.removeAllVariables();
        const QJsonArray originalGroups = namedCourseGroups(source);
        QCOMPARE(originalGroups.size(), 10); // three feet, four cabinets, two circles, one material surface
        const auto &cg = source.getMatrixSolverConf(RMatrixSolverConf::CG);
        qInfo() << "Saved GUI source CG outer iterations" << cg.getNOuterIterations()
                << "tolerance" << cg.getSolverCvgValue();
        MeshSensitivityDialog dialog(source, solver, artifacts.path(), "cad-course-gui", 1,
                                     [] { return true; }, false, nullptr, false);
        dialog.resize(1100, 800);
        dialog.show();
        auto *baselineButton = dialog.findChild<QPushButton *>("meshSensitivityRefine");
        QVERIFY(baselineButton);
        QVERIFY2(baselineButton->isEnabled(), qPrintable(dialog.findChild<QLabel *>("meshSensitivityStatus")->text()));
        QVERIFY(!dialog.findChild<QPushButton *>("meshSensitivityAccept")->isEnabled());
        QTest::mouseClick(baselineButton, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 150000);
        const QString directory = studyPath(artifacts.path());
        QVERIFY(!directory.isEmpty());
        const auto baselineReceipt = readJson(directory + "/study.json");
        QCOMPARE(baselineReceipt.value("baselineProof").toString(), "recomputed");
        const auto baselineAttempts = baselineReceipt.value("attempts").toArray();
        QCOMPARE(baselineAttempts.size(), 1);
        QCOMPARE(baselineAttempts.first().toObject().value("status").toString(), "complete");
        RModel baselineResult;
        baselineResult.read(directory + "/" + baselineAttempts.first().toObject().value("directory").toString() + "/run-00000.rbm");
        const auto initial = RMeshAdaptivity::estimate(baselineResult);
        QVERIFY(initial.relativeError > 0);
        const double targetPercent = std::min(20.0, initial.relativeError * 50.0);
        auto *target = dialog.findChild<QDoubleSpinBox *>("meshSensitivityAdaptiveTolerance");
        auto *start = dialog.findChild<QPushButton *>("meshSensitivityAdaptiveStart");
        QVERIFY(target); QVERIFY(start); QVERIFY(start->isEnabled());
        target->setValue(targetPercent);
        QTest::mouseClick(start, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 450000);
        const auto receipt = readJson(directory + "/study.json");
        const auto adaptive = receipt.value("adaptive").toObject();
        const QString outcome = adaptive.value("status").toString();
        QVERIFY2(outcome == "converged" || outcome == "budget" || outcome == "stagnated",
                 qPrintable(QString::fromUtf8(QJsonDocument(receipt).toJson())));
        const auto attempts = receipt.value("attempts").toArray();
        QVERIFY(attempts.size() >= 2);
        QVERIFY(attempts.size() <= MeshSensitivityDialog::maximumAttempts);
        QCOMPARE(receipt.value("levels").toArray().size(), attempts.size());
        QVERIFY(adaptive.value("estimates").toArray().size() >= 2);
        QJsonArray groupLevels;
        for (qsizetype i = 0; i < attempts.size(); ++i)
        {
            const auto attempt = attempts[i].toObject();
            QCOMPARE(attempt.value("status").toString(), "complete");
            QCOMPARE(attempt.value("scope").toString(), i == 0 ? QString("baseline") : QString("adaptive"));
            RModel solved;
            solved.read(directory + "/" + attempt.value("directory").toString() + "/run-00000.rbm");
            const auto metrics = courseMetrics(solved);
            const auto groups = namedCourseGroups(solved);
            QCOMPARE(groups.size(), originalGroups.size());
            for (qsizetype g = 0; g < groups.size(); ++g)
            {
                const auto now = groups[g].toObject(), before = originalGroups[g].toObject();
                QCOMPARE(now.value("name"), before.value("name"));
                QCOMPARE(now.value("physicalId"), before.value("physicalId"));
                QCOMPARE(now.value("kind"), before.value("kind"));
                QVERIFY(now.value("elements").toInt() > 0);
                if (now.value("kind") != "circle")
                {
                    const auto a = now.value("boundsM").toArray(), b = before.value("boundsM").toArray();
                    QCOMPARE(a.size(), b.size());
                    for (qsizetype axis = 0; axis < a.size(); ++axis)
                        QVERIFY(std::abs(a[axis].toDouble() - b[axis].toDouble()) < 1e-12);
                }
                if (now.value("kind") == "foot") QVERIFY(now.value("xyzClamped").toBool());
                if (now.value("kind") == "cabinet") QVERIFY(std::abs(now.value("forceY_N").toDouble() + 210) < 1e-8);
                if (now.value("kind") == "circle") QCOMPARE(now.value("cadCircle"), before.value("cadCircle"));
                if (now.value("kind") == "surface")
                    for (const char *key : {"material", "modulusPa", "poissonRatio", "densityKgM3", "thicknessM", "gravityY_Ms2"})
                        QCOMPARE(now.value(key), before.value(key));
            }
            groupLevels.append(QJsonObject{{"level", int(i)}, {"groups", groups}});
            QVERIFY(std::abs(metrics.cabinetY + 840) < 1e-8);
            QVERIFY(std::abs(metrics.reactionY + metrics.cabinetY + metrics.gravityY) < 0.02);
            QVERIFY(metrics.maximumSupportDisplacement < 1e-12);
            for (uint n = 0; n < solved.getNNodes(); ++n)
                if (std::abs(solved.getNode(n).getY()) < 1e-10) QVERIFY(metrics.fullyClamped.count(n));
            qInfo() << "GUI native level" << i << "elements" << solved.getNElements()
                    << "topDownMm" << metrics.topDownMm << "mDownMm" << metrics.mDownMm
                    << "gravityY_N" << metrics.gravityY << "reactionY_N" << metrics.reactionY;
        }
        QFile groupReport(artifacts.path() + "/group-identity.json");
        QVERIFY(groupReport.open(QIODevice::WriteOnly));
        groupReport.write(QJsonDocument(QJsonObject{{"source", path}, {"sourceGroups", originalGroups}, {"levels", groupLevels}}).toJson());
        groupReport.close();
        auto *preview = dialog.findChild<QWidget *>("meshSensitivityMarkingPreview");
        auto *caption = dialog.findChild<QLabel *>("meshSensitivityMarkingCaption");
        QVERIFY(preview); QVERIFY(preview->isVisible());
        QVERIFY(!preview->accessibleDescription().isEmpty());
        QVERIFY(caption); QVERIFY(caption->isVisible()); QVERIFY(!caption->text().isEmpty());
        const QString capture = qEnvironmentVariable("RANGE_MESH_TRI2_GUI_CAPTURE");
        if (!capture.isEmpty())
        {
            QVERIFY(QFileInfo(capture).isAbsolute());
            QVERIFY(QFileInfo(capture).absoluteFilePath().startsWith(QDir(artifactRoot).absolutePath() + "/"));
            QVERIFY(QDir().mkpath(QFileInfo(capture).absolutePath()));
            QTest::qWait(100);
            QVERIFY(dialog.grab().save(capture));
        }
        qInfo().noquote() << "Fresh CAD-course GUI evidence" << directory << "status" << outcome;
    }

    void constantStrainAdaptiveEstimateNeedsNoSolve()
    {
        RModel source = strip(true);
        try { RSolver native(source, QString(), QString()); native.run(); }
        catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
        const auto estimate = RMeshAdaptivity::estimate(source, 0.5);
        QVERIFY(std::isfinite(estimate.relativeError));
        QVERIFY2(estimate.relativeError < 1e-8,
                 qPrintable(QString("Constant-strain relative error: %1").arg(estimate.relativeError, 0, 'g', 15)));
        QTemporaryDir artifacts(artifactRoot + "/adaptive-affine-XXXXXX");
        QVERIFY(artifacts.isValid());
        MeshSensitivityDialog dialog(source, solver, artifacts.path(), "adaptive-affine", 1,
                                     [] { return true; }, true);
        dialog.show();
        QTest::qWait(50);
        QVERIFY(!dialog.isRunning());
        QVERIFY(QDir(artifacts.path()).entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty());
        auto *adaptiveTolerance = dialog.findChild<QDoubleSpinBox *>("meshSensitivityAdaptiveTolerance");
        auto *adaptiveStart = dialog.findChild<QPushButton *>("meshSensitivityAdaptiveStart");
        QVERIFY(adaptiveTolerance); QVERIFY(adaptiveStart); QVERIFY(adaptiveStart->isEnabled());
        adaptiveTolerance->setValue(0.1);
        QTest::mouseClick(adaptiveStart, Qt::LeftButton);
        QTest::qWait(50);
        QVERIFY(!dialog.isRunning());
        const auto receipt = readJson(studyPath(artifacts.path()) + "/study.json");
        QVERIFY(receipt.value("attempts").toArray().isEmpty());
        QCOMPARE(receipt.value("levels").toArray().size(), 1);
        const auto adaptive = receipt.value("adaptive").toObject();
        QCOMPARE(adaptive.value("status").toString(), "converged");
        QCOMPARE(adaptive.value("tolerancePercent").toDouble(), 0.1);
        QCOMPARE(adaptive.value("estimates").toArray().size(), 1);

        QVERIFY(dialog.startAdaptive(0.05));
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 10000);
        const auto reassessed = readJson(studyPath(artifacts.path()) + "/study.json");
        const auto newReview = reassessed.value("adaptive").toObject();
        QCOMPARE(newReview.value("status").toString(), "converged");
        QCOMPARE(newReview.value("tolerancePercent").toDouble(), 0.05);
        const auto history = newReview.value("previousReviews").toArray();
        QCOMPARE(history.size(), 1);
        QCOMPARE(history.first().toObject().value("tolerancePercent").toDouble(), 0.1);
        QVERIFY(reassessed.value("attempts").toArray().isEmpty());
        if (qEnvironmentVariableIsSet("RANGE_MESH_CAPTURE_DIALOG"))
            QVERIFY(dialog.grab().save(artifactRoot + "/adaptive-dialog.png"));
        auto *accept = dialog.findChild<QPushButton *>("meshSensitivityAccept");
        QVERIFY(accept->isEnabled());
        QTest::mouseClick(accept, Qt::LeftButton);
        const auto accepted = readJson(studyPath(artifacts.path()) + "/study.json");
        QCOMPARE(accepted.value("status").toString(), "accepted_with_adaptive_estimate");
        QVERIFY(accepted.value("attempts").toArray().isEmpty());
    }

    void fullyPrescribedGravityHasZeroFreeResidualAndNoAdaptiveSolve()
    {
        RModel source = strip(true);
        auto &surface = source.getSurface(0);
        auto &fixed = surface.getBoundaryCondition(R_BOUNDARY_CONDITION_DISPLACEMENT);
        auto &x = fixed.getComponent(fixed.findComponentPosition(R_VARIABLE_DISPLACEMENT_X));
        x.setEnabled(true);
        x.add(0, 0);
        auto &gravity = surface.getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
        gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_X)).add(0, 9.81);
        gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_Y)).add(0, -9.81);
        source.getLine(1).removeBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
        try { RSolver native(source, QString(), QString()); native.run(); }
        catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
        const auto estimate = RMeshAdaptivity::estimate(source, 0.5);
        QCOMPARE(estimate.strainEnergy, 0.0);
        QCOMPARE(estimate.relativeError, 0.0);
        QCOMPARE(estimate.indicatorEnergy, 0.0);
        QVERIFY(estimate.markedElements.empty());
        QTemporaryDir artifacts(artifactRoot + "/adaptive-prescribed-XXXXXX");
        QVERIFY(artifacts.isValid());
        MeshSensitivityDialog dialog(source, solver, artifacts.path(), "adaptive-prescribed", 1,
                                     [] { return true; }, true);
        dialog.show();
        QVERIFY(dialog.startAdaptive(0.1));
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 10000);
        const auto receipt = readJson(studyPath(artifacts.path()) + "/study.json");
        QCOMPARE(receipt.value("adaptive").toObject().value("status").toString(), "converged");
        QVERIFY(receipt.value("attempts").toArray().isEmpty());
        QCOMPARE(receipt.value("levels").toArray().size(), 1);
    }

    void materialInterfaceWithBalancedTractionHasNoResidual()
    {
        RModel source = strip(true);
        // Two axial segments have different strains but continuous normal traction.
        // A displacement-gradient jump at this interface is therefore not an error.
        RSurface second = source.getSurface(0);
        second.resize(0);
        second.add(2);
        second.add(3);
        RMaterial softer = second.getMaterial();
        RMaterialProperty elastic(RMaterialProperty::ModulusOfElasiticity);
        elastic.add(293.15, modulus / 2);
        softer.add(elastic);
        second.setMaterial(softer);
        source.getSurface(0).resize(2);
        source.addSurface(second);
        try { RSolver native(source, QString(), QString()); native.run(); }
        catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
        const uint displacement = source.findVariable(R_VARIABLE_DISPLACEMENT);
        QVERIFY(displacement != RConstants::eod);
        const auto &values = source.getVariable(displacement);
        const double unitStrain = force / (modulus * width * thickness);
        QVERIFY(std::abs(values.getValue(0, 2) - unitStrain) < 1e-12);
        QVERIFY(std::abs(values.getValue(0, 4) - 3 * unitStrain) < 1e-12);
        const auto estimate = RMeshAdaptivity::estimate(source, 0.5);
        QVERIFY(std::isfinite(estimate.relativeError));
        QVERIFY2(estimate.relativeError < 1e-8,
                 qPrintable(QString("Balanced interface relative error: %1").arg(estimate.relativeError, 0, 'g', 15)));
    }

    void tangentialStressJumpAcrossMaterialInterfaceHasNoResidual()
    {
        RModel source = strip(true);
        for (uint layer = 0; layer < 3; ++layer)
            for (uint side = 0; side < 2; ++side)
                source.setNode(2 * layer + side, RNode(side * length, layer * width / 2, 0));
        source.setElement(0, element(R_ELEMENT_TRI1, {0, 1, 3}), false);
        source.setElement(1, element(R_ELEMENT_TRI1, {0, 3, 2}), false);
        source.setElement(2, element(R_ELEMENT_TRI1, {2, 3, 5}), false);
        source.setElement(3, element(R_ELEMENT_TRI1, {2, 5, 4}), false);
        RSurface upper = source.getSurface(0);
        upper.resize(0);
        upper.add(2);
        upper.add(3);
        RMaterial softer = upper.getMaterial();
        RMaterialProperty elastic(RMaterialProperty::ModulusOfElasiticity);
        elastic.add(293.15, modulus / 2);
        softer.add(elastic);
        upper.setMaterial(softer);
        source.getSurface(0).resize(2);
        source.addSurface(upper);
        source.setElement(4, element(R_ELEMENT_TRUSS1, {0, 2}), false);
        source.addElement(element(R_ELEMENT_TRUSS1, {2, 4}), true, 0);
        source.setElement(5, element(R_ELEMENT_TRUSS1, {1, 3}), false);
        source.addElement(element(R_ELEMENT_TRUSS1, {3, 5}), true, 2);
        source.getLine(2).setCrossArea(0);
        RBoundaryCondition upperLoad = source.getLine(1).getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
        upperLoad.getComponent(upperLoad.findComponentPosition(R_VARIABLE_FORCE_X)).add(0, force / 2);
        source.getLine(2).addBoundaryCondition(upperLoad);
        try { RSolver native(source, QString(), QString()); native.run(); }
        catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
        const uint displacement = source.findVariable(R_VARIABLE_DISPLACEMENT);
        QVERIFY(displacement != RConstants::eod);
        const double strain = force / (modulus * (width / 2) * thickness);
        for (uint n = 0; n < source.getNNodes(); ++n)
            QVERIFY(std::abs(source.getVariable(displacement).getValue(0, n) - strain * source.getNode(n).getX()) < 1e-12);
        // sigma_x differs by two across the horizontal interface, while the
        // normal traction (sigma_xy, sigma_y) is zero on both sides.
        const auto estimate = RMeshAdaptivity::estimate(source, 0.5);
        QVERIFY(std::isfinite(estimate.relativeError));
        QVERIFY2(estimate.relativeError < 1e-8,
                 qPrintable(QString("Tangential stress-jump relative error: %1").arg(estimate.relativeError, 0, 'g', 15)));
    }

    void cancelQueuedAdaptivePassLaunchesNoSolver()
    {
        RModel source = strip(true);
        auto &gravity = source.getSurface(0).getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
        gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_X)).add(0, 981000.0);
        try { RSolver native(source, QString(), QString()); native.run(); }
        catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
        QTemporaryDir artifacts(artifactRoot + "/adaptive-cancel-XXXXXX");
        QVERIFY(artifacts.isValid());
        MeshSensitivityDialog dialog(source, solver, artifacts.path(), "adaptive-cancel", 1,
                                     [] { return true; }, true);
        dialog.show();
        QVERIFY(dialog.startAdaptive(1e-5));
        QVERIFY(dialog.isRunning());
        auto *cancel = dialog.findChild<QPushButton *>("meshSensitivityCancel");
        QVERIFY(cancel->isVisible());
        // Invoke cancellation before the queued estimator/refinement callback.
        cancel->click();
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 10000);
        QTest::qWait(50);
        const auto receipt = readJson(studyPath(artifacts.path()) + "/study.json");
        QCOMPARE(receipt.value("adaptive").toObject().value("status").toString(), "cancelled");
        QVERIFY(receipt.value("attempts").toArray().isEmpty());
        QCOMPARE(receipt.value("levels").toArray().size(), 1);
        QCOMPARE(source.getNElements(), 6u);
    }

    void gravityAdaptiveLoopPreservesPhysicalLoad()
    {
        RModel source = strip(true);
        constexpr double gravityX = 981000.0;
        constexpr double densityValue = 7800.0;
        auto &gravity = source.getSurface(0).getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
        gravity.getComponent(gravity.findComponentPosition(R_VARIABLE_G_ACCELERATION_X)).add(0, gravityX);
        try { RSolver native(source, QString(), QString()); native.run(); }
        catch (const RError &error) { QFAIL(qPrintable(error.getMessage())); }
        const auto initial = RMeshAdaptivity::estimate(source, 0.5);
        QVERIFY(std::isfinite(initial.relativeError));
        QVERIFY(initial.relativeError > 1e-6);
        QVERIFY(!initial.markedElements.empty());
        QCOMPARE(RMeshAdaptivity::estimate(source, 0.5).markedElements, initial.markedElements);
        QVERIFY_EXCEPTION_THROWN(RMeshSensitivity::refineMarked(source, initial.markedElements,
                                                                source.getNElements()),
                                 RMeshSensitivity::RefinementLimit);
        QVERIFY_EXCEPTION_THROWN(RMeshSensitivity::refineMarked(source, initial.markedElements, 1000u, length),
                                 RMeshSensitivity::RefinementLimit);
        QTemporaryDir artifacts(artifactRoot + "/adaptive-gravity-XXXXXX");
        QVERIFY(artifacts.isValid());
        MeshSensitivityDialog dialog(source, solver, artifacts.path(), "adaptive-gravity", 1,
                                     [] { return true; }, true);
        dialog.show();
        const double tolerancePercent = 1e-5;
        QVERIFY(dialog.startAdaptive(tolerancePercent));
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 120000);
        // A finished solve may queue the next pass through the event loop.
        QTRY_VERIFY_WITH_TIMEOUT(
            readJson(studyPath(artifacts.path()) + "/study.json").value("adaptive").toObject()
                .value("status").toString() != "running", 120000);
        const QString directory = studyPath(artifacts.path());
        const auto receipt = readJson(directory + "/study.json");
        const auto attempts = receipt.value("attempts").toArray();
        QVERIFY(!attempts.isEmpty());
        QVERIFY(attempts.size() <= MeshSensitivityDialog::maximumAttempts);
        const auto adaptive = receipt.value("adaptive").toObject();
        const QString status = adaptive.value("status").toString();
        QVERIFY2(status == "converged" || status == "budget" || status == "stagnated",
                 qPrintable(QString::fromUtf8(QJsonDocument(receipt).toJson())));
        QCOMPARE(adaptive.value("tolerancePercent").toDouble(), tolerancePercent);
        const auto estimates = adaptive.value("estimates").toArray();
        QCOMPARE(estimates.size(), attempts.size() + 1);
        for (const auto &entry : estimates)
        {
            const auto estimate = entry.toObject();
            QVERIFY(estimate.value("relativeError").isDouble());
            QVERIFY(std::isfinite(estimate.value("relativeError").toDouble()));
            QVERIFY(estimate.value("relativeError").toDouble() >= 0);
        }
        QVERIFY(estimates.first().toObject().value("markedCount").toInt() > 0);
        QVERIFY2(estimates.last().toObject().value("relativeError").toDouble() < initial.relativeError
                     || status == "budget", qPrintable("Estimator neither decreased nor exhausted the documented budget"));
        if (status == "converged")
            QVERIFY(100 * estimates.last().toObject().value("relativeError").toDouble() <= tolerancePercent);
        if (status == "budget") QCOMPARE(attempts.size(), MeshSensitivityDialog::maximumAttempts);
        for (const auto &entry : attempts)
        {
            const auto attempt = entry.toObject();
            QCOMPARE(attempt.value("scope").toString(), "adaptive");
            QCOMPARE(attempt.value("status").toString(), "complete");
            const QString attemptDirectory = directory + "/" + attempt.value("directory").toString();
            RModel candidate, result;
            candidate.read(attemptDirectory + "/candidate.rbm");
            result.read(attemptDirectory + "/run-00000.rbm");
            QVERIFY(candidate.getNElements() > source.getNElements());
            QVERIFY(candidate.getNElements() <= MeshSensitivityDialog::maximumElements);
            QCOMPARE(result.getNElements(), candidate.getNElements());
            const auto finalEstimate = RMeshAdaptivity::estimate(result, 0.5);
            QVERIFY(std::isfinite(finalEstimate.relativeError));
            double boundaryForce = 0;
            for (uint g = 0; g < candidate.getNLines(); ++g)
            {
                const auto &line = candidate.getLine(g);
                if (!line.hasBoundaryCondition(R_BOUNDARY_CONDITION_FORCE)) continue;
                const auto &load = line.getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
                boundaryForce += line.size() * load.getComponent(load.findComponentPosition(R_VARIABLE_FORCE_X)).getValue(0);
            }
            QVERIFY(std::abs(boundaryForce - force) < 1e-9);
            double bodyForce = 0;
            for (uint g = 0; g < candidate.getNSurfaces(); ++g)
            {
                const auto &surface = candidate.getSurface(g);
                const auto &material = surface.getMaterial();
                const double rho = material.get(material.findPosition(RMaterialProperty::Density)).getValue(0);
                const auto &condition = surface.getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
                const double acceleration = condition.getComponent(condition.findComponentPosition(R_VARIABLE_G_ACCELERATION_X)).getValue(0);
                for (uint i = 0; i < surface.size(); ++i)
                {
                    const auto &cell = candidate.getElement(surface.get(i));
                    QCOMPARE(cell.getType(), R_ELEMENT_TRI1);
                    const auto &a = candidate.getNode(cell.getNodeId(0));
                    const auto &b = candidate.getNode(cell.getNodeId(1));
                    const auto &c = candidate.getNode(cell.getNodeId(2));
                    const double area = 0.5 * std::abs((b.getX() - a.getX()) * (c.getY() - a.getY())
                        - (b.getY() - a.getY()) * (c.getX() - a.getX()));
                    bodyForce += area * surface.getThickness() * rho * acceleration;
                }
            }
            const double expectedBodyForce = length * width * thickness * densityValue * gravityX;
            QVERIFY(std::abs(bodyForce - expectedBodyForce) < 1e-8 * expectedBodyForce);
            QVERIFY(std::abs(boundaryForce + bodyForce - (force + expectedBodyForce)) < 1e-8 * expectedBodyForce);
        }
        QCOMPARE(source.getNNodes(), 6u);
        QCOMPARE(source.getNElements(), 6u);
    }

    void changedLoadsRequireABaselineSolve()
    {
        QTemporaryDir artifacts(artifactRoot + "/baseline-XXXXXX");
        QVERIFY(artifacts.isValid());
        const QString solvedFile = artifacts.path() + "/saved.rbm";
        baseline.write(solvedFile, false);
        QFile saved(solvedFile);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        const QString digest = QString::fromLatin1(
            QCryptographicHash::hash(saved.readAll(), QCryptographicHash::Sha256).toHex());
        QVERIFY(MeshSensitivityDialog::matchesSolvedSnapshot(baseline, solvedFile, digest));
        RModel edited(baseline);
        auto &load = edited.getLine(1).getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
        load.getComponent(load.findComponentPosition(R_VARIABLE_FORCE_X)).add(0, 2 * force);
        QVERIFY(!MeshSensitivityDialog::matchesSolvedSnapshot(edited, solvedFile, digest));
        MeshSensitivityDialog dialog(edited, solver, artifacts.path(), "document-edited", 9,
                                     [] { return true; }, true, nullptr, false);
        dialog.show();
        auto *refine = dialog.findChild<QPushButton *>("meshSensitivityRefine");
        auto *accept = dialog.findChild<QPushButton *>("meshSensitivityAccept");
        QVERIFY(!accept->isEnabled());
        QCOMPARE(reviewEvidence(dialog).value("status").toString(), "unverified_baseline");
        QCOMPARE(refine->text(), "Solve baseline");
        QTest::mouseClick(refine, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 10000);
        const auto receipt = readJson(studyPath(artifacts.path()) + "/study.json");
        QCOMPARE(receipt.value("baselineProof").toString(), "recomputed");
        QCOMPARE(receipt.value("status").toString(), "no_comparison");
        const auto levels = receipt.value("levels").toArray();
        QCOMPARE(levels.size(), 1);
        const auto points = levels.first().toObject().value("points").toArray();
        QVERIFY(std::abs(points.last().toObject().value("uxMm").toDouble() - 2 * tipMm) < 1e-7);
        QVERIFY(accept->isEnabled());
    }

    void cancelPreservesPreviousLevel()
    {
        QTemporaryDir artifacts(artifactRoot + "/cancel-XXXXXX");
        QVERIFY(artifacts.isValid());
        MeshSensitivityDialog dialog(baseline, QCoreApplication::applicationFilePath(), artifacts.path(),
                                     "document-cancel", 1, [] { return true; }, true);
        dialog.show();
        QTest::mouseClick(dialog.findChild<QPushButton *>("meshSensitivityRefine"), Qt::LeftButton);
        QVERIFY(dialog.isRunning());
        QTest::mouseClick(dialog.findChild<QPushButton *>("meshSensitivityCancel"), Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 10000);
        const auto receipt = readJson(studyPath(artifacts.path()) + "/study.json");
        QCOMPARE(receipt.value("levels").toArray().size(), 1);
        QCOMPARE(receipt.value("attempts").toArray().first().toObject().value("status").toString(), "cancelled");
    }

    void courseworkAdaptiveVersusGlobalWhenProvided()
    {
        const QString path = qEnvironmentVariable("RANGE_MESH_COURSEWORK_RESULT");
        if (path.isEmpty()) QSKIP("Set RANGE_MESH_COURSEWORK_RESULT for the real adaptive/global benchmark.");
        RModel source;
        source.read(path);
        const QString unsupported = RMeshAdaptivity::eligibility(source);
        if (!unsupported.isEmpty()) QSKIP(qPrintable(unsupported));
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QString digest = QString::fromLatin1(QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex());
        QVERIFY(MeshSensitivityDialog::hasNativeCompletion(path, digest));
        QVERIFY(MeshSensitivityDialog::matchesSolvedSnapshot(source, path, digest));
        const auto initial = RMeshAdaptivity::estimate(source, 0.5);
        QVERIFY(std::isfinite(initial.relativeError));
        if (initial.relativeError <= 0) QSKIP("The supplied coursework baseline has no residual to refine.");
        QTemporaryDir artifacts(artifactRoot + "/coursework-adaptive-global-XXXXXX");
        QVERIFY(artifacts.isValid());
        if (qEnvironmentVariableIsSet("RANGE_MESH_KEEP_COURSEWORK")) artifacts.setAutoRemove(false);
        QVERIFY(QDir().mkpath(artifacts.path() + "/adaptive"));
        QVERIFY(QDir().mkpath(artifacts.path() + "/global"));
        MeshSensitivityDialog automatic(source, solver, artifacts.path() + "/adaptive", "coursework-adaptive", 1,
                                        [] { return true; }, true);
        automatic.show();
        // Usually 20%; a baseline already below that target still gets one pass.
        const double targetPercent = std::min(20.0, initial.relativeError * 50.0);
        QElapsedTimer automaticTimer;
        automaticTimer.start();
        QVERIFY(automatic.startAdaptive(targetPercent));
        QTRY_VERIFY_WITH_TIMEOUT(!automatic.isRunning(), 450000);
        const qint64 automaticMs = automaticTimer.elapsed();
        const QString automaticDirectory = studyPath(artifacts.path() + "/adaptive");
        const auto automaticReceipt = readJson(automaticDirectory + "/study.json");
        const auto attempts = automaticReceipt.value("attempts").toArray();
        QVERIFY(!attempts.isEmpty());
        const auto estimates = automaticReceipt.value("adaptive").toObject().value("estimates").toArray();
        QCOMPARE(estimates.size(), attempts.size() + 1);
        QCOMPARE(automaticReceipt.value("levels").toArray().size(), attempts.size() + 1);
        for (qsizetype i = 0; i < attempts.size(); ++i)
        {
            const auto attempt = attempts.at(i).toObject();
            QCOMPARE(attempt.value("scope").toString(), "adaptive");
            QCOMPARE(attempt.value("status").toString(), "complete");
            const QString attemptDirectory = automaticDirectory + "/" + attempt.value("directory").toString();
            QVERIFY(QFileInfo::exists(attemptDirectory + "/candidate.rbm"));
            RModel result;
            result.read(attemptDirectory + "/run-00000.rbm");
            const auto estimate = RMeshAdaptivity::estimate(result, 0.5);
            QVERIFY(std::isfinite(estimate.relativeError));
            const double recorded = estimates.at(i + 1).toObject().value("relativeError").toDouble();
            QVERIFY(std::abs(recorded - estimate.relativeError) < 1e-10 * std::max(1.0, recorded));
            qInfo().noquote() << "Coursework adaptive level" << i + 1 << "eta" << estimate.relativeError
                              << "elements" << result.getNElements() << "nodes" << result.getNNodes();
        }
        const QString terminal = automaticReceipt.value("adaptive").toObject().value("status").toString();
        QVERIFY2(terminal == "converged" || terminal == "budget" || terminal == "stagnated", qPrintable(terminal));
        qInfo().noquote() << "Coursework adaptive baseline eta" << initial.relativeError << "elements" << source.getNElements()
                          << "nodes" << source.getNNodes() << "targetPercent" << targetPercent
                          << "status" << terminal << "totalMs" << automaticMs << "evidence" << automaticDirectory;

        MeshSensitivityDialog global(source, solver, artifacts.path() + "/global", "coursework-global", 1,
                                     [] { return true; }, true);
        global.show();
        auto *scope = global.findChild<QComboBox *>("meshSensitivityScope");
        QVERIFY(scope);
        const int globalIndex = scope->findData("global");
        QVERIFY(globalIndex >= 0);
        scope->setCurrentIndex(globalIndex);
        auto *refine = global.findChild<QPushButton *>("meshSensitivityRefine");
        QVERIFY(refine->isEnabled());
        QElapsedTimer globalTimer;
        globalTimer.start();
        QTest::mouseClick(refine, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!global.isRunning(), 150000);
        const qint64 globalMs = globalTimer.elapsed();
        const QString globalDirectory = studyPath(artifacts.path() + "/global");
        const auto globalReceipt = readJson(globalDirectory + "/study.json");
        const auto globalAttempts = globalReceipt.value("attempts").toArray();
        QCOMPARE(globalAttempts.size(), 1);
        const auto globalAttempt = globalAttempts.first().toObject();
        QCOMPARE(globalAttempt.value("scope").toString(), "global");
        QCOMPARE(globalAttempt.value("status").toString(), "complete");
        QCOMPARE(globalReceipt.value("levels").toArray().size(), 2);
        RModel globalResult;
        globalResult.read(globalDirectory + "/" + globalAttempt.value("directory").toString() + "/run-00000.rbm");
        QVERIFY(globalResult.getNElements() > source.getNElements());
        const auto globalEstimate = RMeshAdaptivity::estimate(globalResult, 0.5);
        QVERIFY(std::isfinite(globalEstimate.relativeError));
        qInfo().noquote() << "Coursework global h/2 eta" << globalEstimate.relativeError
                          << "elements" << globalResult.getNElements() << "nodes" << globalResult.getNNodes()
                          << "totalMs" << globalMs << "evidence" << globalDirectory;
        // The independent global comparison must leave all adaptive evidence intact.
        QCOMPARE(readJson(automaticDirectory + "/study.json"), automaticReceipt);
    }

    void courseworkWhenProvided()
    {
        const QString path = qEnvironmentVariable("RANGE_MESH_COURSEWORK_RESULT");
        if (path.isEmpty()) QSKIP("Set RANGE_MESH_COURSEWORK_RESULT for the local five-material test.");
        RModel source;
        source.read(path);
        QFile file(path);
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QString digest = QString::fromLatin1(QCryptographicHash::hash(file.readAll(), QCryptographicHash::Sha256).toHex());
        QVERIFY(MeshSensitivityDialog::hasNativeCompletion(path, digest));
        QVERIFY(MeshSensitivityDialog::matchesSolvedSnapshot(source, path, digest));
        QTemporaryDir artifacts(artifactRoot + "/coursework-XXXXXX");
        QVERIFY(artifacts.isValid());
        if (qEnvironmentVariableIsSet("RANGE_MESH_KEEP_COURSEWORK"))
            artifacts.setAutoRemove(false);
        MeshSensitivityDialog dialog(source, solver, artifacts.path(), "coursework", 1, [] { return true; }, true);
        dialog.show();
        auto *refine = dialog.findChild<QPushButton *>("meshSensitivityRefine");
        auto *status = dialog.findChild<QLabel *>("meshSensitivityStatus");
        auto *tolerance = dialog.findChild<QDoubleSpinBox *>("meshSensitivityTolerance");
        QVERIFY2(refine->isEnabled(), qPrintable(status->text()));
        tolerance->setValue(0.01);
        QTest::mouseClick(refine, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 90000);
        const QString directory = studyPath(artifacts.path());
        const auto study = readJson(directory + "/study.json");
        qInfo().noquote() << "Coursework evidence:" << directory
                          << study.value("maximumAdjacentChangeMm").toDouble() << "mm";
        const auto attempts = study.value("attempts").toArray();
        QVERIFY2(!attempts.isEmpty() && attempts.first().toObject().value("status") == "complete",
                 qPrintable(status->text()));
        QCOMPARE(study.value("status").toString(), "above_tolerance");
        QVERIFY(!dialog.findChild<QPushButton *>("meshSensitivityAccept")->isEnabled());
        const auto levels = study.value("levels").toArray();
        QCOMPARE(levels.last().toObject().value("points").toArray().size(), 3);
        auto *scope = dialog.findChild<QComboBox *>("meshSensitivityScope");
        if (scope->currentData() == QStringLiteral("local"))
        {
            auto *radius = dialog.findChild<QDoubleSpinBox *>("meshSensitivityRadius");
            radius->setValue(radius->value()/2);
        }
        QTest::mouseClick(refine, Qt::LeftButton);
        QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 90000);
        const auto second = readJson(directory + "/study.json");
        const auto secondAttempts = second.value("attempts").toArray();
        QCOMPARE(secondAttempts.size(), 2);
        QCOMPARE(secondAttempts.last().toObject().value("status").toString(), "complete");
        QCOMPARE(second.value("levels").toArray().size(), 3);
        QVERIFY(second.value("maximumAdjacentChangeMm").toDouble() <= 0.01);
        qInfo() << "Second coursework pass, maximum probe displacement change (mm):"
                << second.value("maximumAdjacentChangeMm").toDouble();
        auto *accept = dialog.findChild<QPushButton *>("meshSensitivityAccept");
        QVERIFY2(accept->isEnabled(), qPrintable(status->text()));
        QTest::mouseClick(accept, Qt::LeftButton);
        QCOMPARE(readJson(directory + "/study.json").value("status").toString(), "accepted_with_comparison");
    }

    void failedAttemptsPreserveBaselineAndExhaustBudget()
    {
        QTemporaryDir artifacts(artifactRoot + "/failure-XXXXXX");
        qputenv("RANGE_MESH_TEST_UNRELATED", "synthetic-test-marker");
        const auto restoreEnvironment = qScopeGuard([] { qunsetenv("RANGE_MESH_TEST_UNRELATED"); });
        // An executable that deterministically exits unsuccessfully exercises QProcess
        // failure without fabricating a result or depending on network services.
        MeshSensitivityDialog dialog(baseline, QCoreApplication::applicationFilePath(), artifacts.path(), "document-c", 1, [] { return true; }, true);
        dialog.show();
        auto *refine = dialog.findChild<QPushButton *>("meshSensitivityRefine");
        for (int i = 0; i < 3; ++i)
        {
            QVERIFY(refine->isEnabled());
            QTest::mouseClick(refine, Qt::LeftButton);
            QTRY_VERIFY_WITH_TIMEOUT(!dialog.isRunning(), 10000);
            const auto receipt = readJson(studyPath(artifacts.path()) + "/study.json");
            QCOMPARE(receipt.value("levels").toArray().size(), 1);
            const auto attempts = receipt.value("attempts").toArray();
            QCOMPARE(attempts.size(), i + 1);
            QCOMPARE(attempts.last().toObject().value("status").toString(), "failed");
            const QString attemptDirectory = QDir(studyPath(artifacts.path())).filePath(
                attempts.last().toObject().value("directory").toString());
            const auto childEnvironment = readJson(attemptDirectory + "/child-environment.json");
            QVERIFY(!childEnvironment.isEmpty());
            QVERIFY(!childEnvironment.value("unrelatedInherited").toBool());
            QVERIFY(!childEnvironment.value("apiKeyInherited").toBool());
            QVERIFY(childEnvironment.value("pathInherited").toBool());
            QVERIFY(childEnvironment.value("home").toString().startsWith(attemptDirectory + "/profile/"));
        }
        QVERIFY(!refine->isEnabled());
        QVERIFY(dialog.findChild<QLabel *>("meshSensitivityStatus")->text().contains("budget"));
        QTest::mouseClick(dialog.findChild<QPushButton *>("meshSensitivityAccept"), Qt::LeftButton);
        const auto receipt = readJson(studyPath(artifacts.path()) + "/study.json");
        QCOMPARE(receipt.value("status").toString(), "accepted_by_review");
        QCOMPARE(receipt.value("decision").toObject().value("result").toString(), "baseline.rbm");
    }
};

int main(int argc, char **argv)
{
    if (argc > 1 && QByteArray(argv[1]).startsWith("--file="))
    {
        QFile environment(QDir::current().filePath("child-environment.json"));
        if (!environment.open(QIODevice::WriteOnly)) return 2;
        environment.write(QJsonDocument(QJsonObject{
            {"unrelatedInherited",qEnvironmentVariableIsSet("RANGE_MESH_TEST_UNRELATED")},
            {"apiKeyInherited",qEnvironmentVariableIsSet("OPENAI_API_KEY")},
            {"pathInherited",qEnvironmentVariableIsSet("PATH")},
            {"home",qEnvironmentVariable("HOME")}}).toJson());
        environment.close();
        if (QDir::currentPath().contains(QStringLiteral("/cancel-")))
            QThread::msleep(15000);
        return 1;
    }
    QString root = qEnvironmentVariable("RANGE_MESH_TEST_ARTIFACTS");
    if (root.isEmpty()) root = QDir::current().absoluteFilePath("artifacts/mesh-sensitivity-dialog-tests");
    root = QDir(root).absolutePath();
    for (const QString &child : {QString("home"), QString("tmp"), QString("config"), QString("cache"),
                                 QString("data"), QString("state"), QString("runtime")})
        if (!QDir().mkpath(root + "/" + child)) return 2;
    qputenv("RANGE_MESH_TEST_ARTIFACTS", root.toUtf8());
    qputenv("HOME", (root + "/home").toUtf8());
    qputenv("USERPROFILE", (root + "/home").toUtf8());
    qputenv("TMPDIR", (root + "/tmp").toUtf8());
    qputenv("TMP", (root + "/tmp").toUtf8());
    qputenv("TEMP", (root + "/tmp").toUtf8());
    qputenv("XDG_CONFIG_HOME", (root + "/config").toUtf8());
    qputenv("XDG_CACHE_HOME", (root + "/cache").toUtf8());
    qputenv("XDG_DATA_HOME", (root + "/data").toUtf8());
    qputenv("XDG_STATE_HOME", (root + "/state").toUtf8());
    qputenv("XDG_RUNTIME_DIR", (root + "/runtime").toUtf8());
    QApplication application(argc, argv);
    TestMeshSensitivityDialog test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_mesh_sensitivity_dialog.moc"
