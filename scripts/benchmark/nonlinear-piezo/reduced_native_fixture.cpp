// Four-free-DOF synthetic fixture export only; no native run recorder.
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <rbl_error.h>
#include <rbl_logger.h>
#include <rml_model.h>
#include <piezo_axial_backend_bridge.h>
#include <rstructural_piezo_axial_native_run.h>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace
{
void require(bool condition, const char *message)
{
    if (!condition) throw std::runtime_error(message);
}
void component(RCondition &condition, RVariableType type, double value, bool enabled = true)
{
    auto &entry = condition.getComponent(condition.findComponentPosition(type));
    entry.setEnabled(enabled);
    entry.clear();
    if (enabled) entry.add(0.0, value);
}
RBoundaryCondition support(bool all)
{
    RBoundaryCondition result(R_BOUNDARY_CONDITION_DISPLACEMENT);
    component(result, R_VARIABLE_DISPLACEMENT_X, 0.0, all);
    component(result, R_VARIABLE_DISPLACEMENT_Y, 0.0, all);
    component(result, R_VARIABLE_DISPLACEMENT_Z, 0.0);
    return result;
}
RModel sourceModel(double amplitude)
{
    RModel model;
    model.setName("Synthetic four-DOF stiff_light_auxiliary native preflight");
    const std::array<RNode, 6> nodes = {RNode(-1., 0., 0.), RNode(1., 0., 0.),
        RNode(.15, 1.4, 0.), RNode(1.2, .55, 0.), RNode(0., .5, 0.), RNode(.45, .8, 0.)};
    for (uint i = 0; i < nodes.size(); ++i)
    {
        model.addNode(nodes[i]);
        model.setNodePhysicalId(i, 101 + i);
    }
    const std::array<std::array<uint, 2>, 6> ends = {{{0, 4}, {1, 4}, {0, 4}, {2, 5}, {3, 5}, {4, 5}}};
    const double primaryDensity = 4.0 / (3.0 * std::sqrt(1.25));
    const std::array<double, 6> rigidity = {40., 40., 40., 24., 36., 12.};
    const std::array<double, 6> density = {primaryDensity, primaryDensity, primaryDensity, 1., 1., .4};
    std::array<double, 6> length;
    for (uint i = 0; i < ends.size(); ++i)
    {
        const auto &first = nodes[ends[i][0]], &second = nodes[ends[i][1]];
        length[i] = std::hypot(second.getX() - first.getX(), second.getY() - first.getY());
        RElement element(R_ELEMENT_TRUSS1);
        element.setNodeId(0, ends[i][0]);
        element.setNodeId(1, ends[i][1]);
        model.addElement(element, true, i);
        model.setElementPhysicalId(i, 701 + i);
        RMaterial material(RMaterial::Solid);
        RMaterialProperty young(RMaterialProperty::ModulusOfElasiticity), rho(RMaterialProperty::Density);
        young.add(293.15, rigidity[i]);
        rho.add(293.15, density[i]);
        material.add(young);
        material.add(rho);
        model.getLine(i).setMaterial(material);
        model.getLine(i).setCrossArea(1.0);
        model.getLine(i).addBoundaryCondition(support(false));
    }
    for (uint i = 0; i < nodes.size(); ++i)
    {
        RElement point(R_ELEMENT_POINT);
        point.setNodeId(0, i);
        model.addElement(point, true, i);
        model.getPoint(i).setVolume(0.0);
        if (i < 4) model.getPoint(i).addBoundaryCondition(support(true));
    }
    RInitialCondition initial(R_INITIAL_CONDITION_DISPLACEMENT);
    component(initial, R_VARIABLE_DISPLACEMENT_X, 0.0);
    component(initial, R_VARIABLE_DISPLACEMENT_Y, amplitude);
    component(initial, R_VARIABLE_DISPLACEMENT_Z, 0.0);
    model.getPoint(4).addInitialCondition(initial);
    RBoundaryCondition force(R_BOUNDARY_CONDITION_FORCE);
    component(force, R_VARIABLE_FORCE_X, 1.0 / length[2]);
    component(force, R_VARIABLE_FORCE_Y, .5 / length[2]);
    component(force, R_VARIABLE_FORCE_Z, 0.0, false);
    model.getPoint(4).addBoundaryCondition(force);
    for (uint i = 0; i < model.getNElementGroups(); ++i)
    {
        auto *group = model.getElementGroupPtr(i);
        if (!group || !group->hasEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION)) continue;
        auto &gravity = group->getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
        for (auto axis : {R_VARIABLE_G_ACCELERATION_X, R_VARIABLE_G_ACCELERATION_Y, R_VARIABLE_G_ACCELERATION_Z})
            component(gravity, axis, 0.0);
    }
    auto &setup = model.getProblemSetup();
    setup.setMassMatrixType(RMassMatrixType::Lumped);
    model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
    auto &dynamics = setup.getStructuralDynamicsSetup();
    dynamics.setEnabled(true);
    dynamics.setTimeStep(.01);
    dynamics.setNSteps(20);
    dynamics.setOutputFrequency(1);
    auto &clock = model.getTimeSolver();
    clock.setEnabled(true);
    // Axial native-run semantics: initial time = inputStartTime - dt.
    clock.setInputStartTime(.01);
    clock.setInputTimeStepSize(.01);
    clock.setInputNTimeSteps(20);
    std::vector<double> times;
    for (uint i = 1; i <= 20; ++i) times.push_back(i * .01);
    clock.setTimes(times);
    auto &truss = setup.getStructuralTrussDynamicsSetup();
    truss.enabled = true;
    truss.absoluteForceTolerance = 1e-10;
    truss.relativeForceTolerance = 1e-10;
    truss.linearRelativeTolerance = 1e-12;
    truss.passiveMembers = {{701, length[0]}, {704, length[3]}, {705, length[4]}, {706, length[5]}};
    RStructuralTrussActiveMember active;
    active.physicalElementId = 702;
    active.portId = "drive";
    active.referenceLength = length[1];
    active.axialStiffness = rigidity[1] / length[1];
    active.coupling = 2.;
    active.capacitance = .5;
    active.kind = RStructuralTrussElectricalKind::Voltage;
    active.initialValue = 0.;
    truss.activeMembers = {active};
    truss.cableMembers = {{703, length[2], 1.}};
    auto &readout = setup.getStructuralPiezoReadoutSetup();
    readout.ports = {{"drive", RStructuralPiezoPortRole::ActuatorSensor, RStructuralPiezoReadoutMode::ActuatorCharge}};
    readout.workpoint.available = true;
    for (uint i = 0; i < nodes.size(); ++i)
    {
        RStructuralPiezoNodeWorkpoint node;
        node.physicalNodeId = 101 + i;
        if (i == 4) node.f0 = {{1. / length[2], .5 / length[2], 0.}};
        readout.workpoint.nodes.push_back(node);
    }
    readout.workpoint.ports = {{"drive", 0., 0.}};
    truss.bindToModel(model);

    // Imported damping is in the complete 3N XYZ solver ordering, including
    // fixed nodes and out-of-plane coordinates. Only [Ax,Ay,Bx,By] are nonzero.
    QJsonArray fullC;
    for (uint row = 0; row < 18; ++row)
    {
        QJsonArray values;
        for (uint col = 0; col < 18; ++col)
            values.append(row != col ? 0. : (row == 12 || row == 13 ? .2 : (row == 15 || row == 16 ? .02 : 0.)));
        fullC.append(values);
    }
    QJsonArray outputs;
    for (uint i : {4u, 5u})
        for (const auto &quantity : {QString("displacement"), QString("velocity"), QString("acceleration")})
            outputs.append(QJsonObject{{"id", QString(i == 4 ? "A_" : "B_") + quantity},
                {"physicalNodeId", int(101 + i)}, {"dof", "Y"}, {"quantity", quantity}});
    const QJsonObject recipe{{"family", "axialRod"}, {"dt", .01}, {"steps", 20},
        {"controller", QJsonObject{{"kind", "none"}, {"controlEveryFESteps", 5}}},
        {"design", QJsonObject{{"modeIndices", QJsonArray{0, 1}}, {"outputs", outputs}}},
        {"damping", QJsonObject{{"kind", "imported"}, {"imported_C", fullC}}},
        {"excitation", QJsonObject{{"channels", QJsonArray{}}}}};
    auto &axial = setup.getStructuralPiezoAxialSetup();
    axial.enabled = true;
    axial.recipeConfiguration = QJsonDocument(recipe).toJson(QJsonDocument::Compact);
    axial.bindToModel(model);
    return model;
}
}

int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    RLogger::getInstance().setLevel(R_LOG_LEVEL_QUIET);
    try
    {
        require(argc == 5, "Usage: reduced_native_fixture OUTPUT_DIRECTORY PYTHON MODULES AMPLITUDE_MM");
        bool amplitudeOk = false;
        const double amplitudeMm = QString::fromLocal8Bit(argv[4]).toDouble(&amplitudeOk);
        require(amplitudeOk && std::isfinite(amplitudeMm) && (amplitudeMm == 1. || amplitudeMm == 100.),
                "Preflight amplitude must be either 1 or 100 mm");
        const QDir directory(QString::fromLocal8Bit(argv[1]));
        require(!QFileInfo::exists(directory.filePath("initial.rbm"))
                && !QFileInfo::exists(directory.filePath("export.json")), "Fixture outputs already exist");
        require(QDir().mkpath(directory.absolutePath()), "Cannot create fixture output directory");
        auto model = sourceModel(amplitudeMm / 1000.);
        auto bridge = PiezoAxialBackendBridge::create(model, QString::fromLocal8Bit(argv[2]), QString::fromLocal8Bit(argv[3]));
        RStructuralPiezoAxialNativeRun run(model, bridge.callbacks);
        std::vector<std::size_t> freeDofs;
        for (std::size_t i = 0; i < run.system().prescribedMask.size(); ++i)
            if (!run.system().prescribedMask[i]) freeDofs.push_back(i);
        require(freeDofs == std::vector<std::size_t>({12, 13, 15, 16}), "Unexpected four-DOF native mapping");
        RStructuralTrussDynamics driver(run.system());
        const auto &initial = run.acceptedState();
        const std::vector<double> zero(initial.displacements.size(), 0.);
        const auto equilibrium = driver.initialize(0., zero, zero, initial.appliedInputs);
        for (uint index : {12u, 13u, 15u, 16u})
            require(std::abs(equilibrium.accelerations[index]) < 1e-12, "Working point is not balanced");
        require(bridge.exportPackage["M"].toArray().size() == 4
                && bridge.exportPackage["design"].toObject()["selectedModes"].toArray() == QJsonArray({0, 1}),
                "Expected four full coordinates and two selected modes");
        QSaveFile file(directory.filePath("export.json"));
        const auto bytes = QJsonDocument(bridge.exportPackage).toJson(QJsonDocument::Indented);
        require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit(), "Cannot commit native export");
        model.write(directory.filePath("initial.rbm"), false);
        std::cout << "Exported stiff_light_auxiliary: 4 free DOFs, modes [0,1], 20 passive steps; no integration performed\n";
    }
    catch (const RError &error)
    {
        std::cerr << error.getMessage().toStdString() << '\n';
        return 1;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
    return 0;
}
