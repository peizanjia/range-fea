#include <QCoreApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QTextStream>
#include <rbl_error.h>
#include <rbl_logger.h>
#include <rml_model.h>
#include <rparallel_execution_context.h>
#include <piezo_axial_backend_bridge.h>
#include <rstructural_piezo_axial_native_run.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
using Run = RStructuralPiezoAxialNativeRun;
using State = RStructuralTrussDynamicsState;
using Inputs = RStructuralTrussDynamicsInputs;
constexpr double dt = .01;
constexpr uint steps = 600;
constexpr uint previewSteps = 20;
constexpr uint stride = 5;
constexpr double defaultAmplitude = .1;
constexpr double rigidity = 40.;
constexpr double coupling = 2.;
constexpr double cableTension = 1.;

void require(bool ok, const QString &message)
{
    if (!ok) throw std::runtime_error(message.toStdString());
}
void writeJson(const QString &path, const QJsonObject &object)
{
    QSaveFile file(path);
    const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Indented);
    require(file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size() && file.commit(),
            "Cannot commit JSON " + path);
}
QJsonArray numbers(const std::vector<double> &values)
{
    QJsonArray result;
    for (double value : values) result.append(value);
    return result;
}
void component(RBoundaryCondition &condition, RVariableType type, double value, bool enabled = true)
{
    auto &entry = condition.getComponent(condition.findComponentPosition(type));
    entry.setEnabled(enabled);
    entry.clear();
    if (enabled) entry.add(0, value);
}
RBoundaryCondition support(bool x, bool y, bool z)
{
    RBoundaryCondition condition(R_BOUNDARY_CONDITION_DISPLACEMENT);
    component(condition, R_VARIABLE_DISPLACEMENT_X, 0, x);
    component(condition, R_VARIABLE_DISPLACEMENT_Y, 0, y);
    component(condition, R_VARIABLE_DISPLACEMENT_Z, 0, z);
    return condition;
}

RModel sourceModel(const QString &kind, bool sensorOnly, double amplitude, uint caseSteps,
                   const QJsonObject &externalConnection)
{
    RModel model;
    model.setName("Synthetic oblique rod-piezo-cable nonlinear " + kind
                  + (sensorOnly && kind != "none" ? " charge feedback" : ""));
    model.addNode(RNode(-1, 0, 0));
    model.addNode(RNode(1, 0, 0));
    model.addNode(RNode(0, .5, 0));
    for (uint i = 0; i < 3; ++i) model.setNodePhysicalId(i, 101 + i);
    const double length = std::sqrt(1.25);
    // One passive rod, one voltage-driven piezo rod, and one taut cable.
    // Three equal frozen member masses yield 2 kg at the apex.
    for (uint i = 0; i < 3; ++i) {
        RElement element(R_ELEMENT_TRUSS1);
        element.setNodeId(0, i == 1 ? 1 : 0);
        element.setNodeId(1, 2);
        model.addElement(element, true, i);
        model.setElementPhysicalId(i, 701 + i);
        RMaterial material(RMaterial::Solid);
        RMaterialProperty young(RMaterialProperty::ModulusOfElasiticity);
        RMaterialProperty density(RMaterialProperty::Density);
        young.add(293.15, rigidity);
        density.add(293.15, 4. / (3. * length));
        material.add(young);
        material.add(density);
        model.getLine(i).setMaterial(material);
        model.getLine(i).setCrossArea(1.);
        model.getLine(i).addBoundaryCondition(support(false, false, true));
    }
    for (uint i = 0; i < 3; ++i) {
        RElement element(R_ELEMENT_POINT);
        element.setNodeId(0, i);
        model.addElement(element, true, i);
        if (i < 2) model.getPoint(i).addBoundaryCondition(support(true, true, true));
    }
    RInitialCondition initial(R_INITIAL_CONDITION_DISPLACEMENT);
    const RVariableType axes[] = {R_VARIABLE_DISPLACEMENT_X, R_VARIABLE_DISPLACEMENT_Y,
                                 R_VARIABLE_DISPLACEMENT_Z};
    for (uint i = 0; i < 3; ++i) {
        auto &entry = initial.getComponent(initial.findComponentPosition(axes[i]));
        entry.setEnabled(true);
        entry.clear();
        entry.add(0, i == 1 ? amplitude : 0.);
    }
    model.getPoint(2).addInitialCondition(initial);
    RBoundaryCondition force(R_BOUNDARY_CONDITION_FORCE);
    component(force, R_VARIABLE_FORCE_X, cableTension / length);
    component(force, R_VARIABLE_FORCE_Y, cableTension * .5 / length);
    component(force, R_VARIABLE_FORCE_Z, 0., false);
    model.getPoint(2).addBoundaryCondition(force);
    for (uint i = 0; i < model.getNElementGroups(); ++i) {
        auto *group = model.getElementGroupPtr(i);
        if (!group || !group->hasEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION)) continue;
        auto &gravity = group->getEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
        for (auto axis : {R_VARIABLE_G_ACCELERATION_X, R_VARIABLE_G_ACCELERATION_Y, R_VARIABLE_G_ACCELERATION_Z}) {
            auto &entry = gravity.getComponent(gravity.findComponentPosition(axis));
            entry.setEnabled(true);
            entry.clear();
            entry.add(0, 0.);
        }
    }
    auto &setup = model.getProblemSetup();
    setup.setMassMatrixType(RMassMatrixType::Lumped);
    model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
    auto &dynamics = setup.getStructuralDynamicsSetup();
    dynamics.setEnabled(true);
    dynamics.setTimeStep(dt);
    dynamics.setNSteps(caseSteps);
    dynamics.setOutputFrequency(1);
    auto &clock = model.getTimeSolver();
    clock.setEnabled(true);
    clock.setInputStartTime(dt);
    clock.setInputTimeStepSize(dt);
    clock.setInputNTimeSteps(caseSteps);
    std::vector<double> times;
    for (uint i = 1; i <= caseSteps; ++i) times.push_back(i * dt);
    clock.setTimes(times);

    auto &truss = setup.getStructuralTrussDynamicsSetup();
    truss.enabled = true;
    truss.absoluteForceTolerance = 1e-10;
    truss.relativeForceTolerance = 1e-10;
    truss.linearRelativeTolerance = 1e-12;
    truss.passiveMembers = {{701, length}};
    RStructuralTrussActiveMember active;
    active.physicalElementId = 702;
    active.portId = "drive";
    active.referenceLength = length;
    active.axialStiffness = rigidity / length;
    active.coupling = coupling;
    active.capacitance = .5;
    active.initialValue = 0.;
    active.kind = RStructuralTrussElectricalKind::Voltage;
    truss.activeMembers = {active};
    truss.cableMembers = {{703, length, cableTension}};
    setup.getStructuralPiezoReadoutSetup().ports = {
        {"drive", RStructuralPiezoPortRole::ActuatorSensor, RStructuralPiezoReadoutMode::ActuatorCharge}
    };
    auto &workpoint = setup.getStructuralPiezoReadoutSetup().workpoint;
    workpoint.available = true;
    for (uint i = 0; i < 3; ++i) {
        RStructuralPiezoNodeWorkpoint node;
        node.physicalNodeId = 101 + i;
        if (i == 2) node.f0 = {{cableTension / length, cableTension * .5 / length, 0.}};
        workpoint.nodes.push_back(node);
    }
    workpoint.ports = {{"drive", 0., 0.}};
    truss.bindToModel(model);

    QJsonArray outputs;
    for (const auto &quantity : {QString("displacement"), QString("velocity"), QString("acceleration")})
        outputs.append(QJsonObject{{"id", "apex_" + quantity}, {"physicalNodeId", 103},
                                   {"dof", "Y"}, {"quantity", quantity}});
    QJsonObject controller{{"kind", kind}, {"controlEveryFESteps", int(stride)}};
    if (kind == "external") {
        controller["stateSource"] = "sensor_only";
        controller["selectedOutputs"] = QJsonArray{"drive"};
        controller["voltageLower"] = QJsonArray{-3.};
        controller["voltageUpper"] = QJsonArray{3.};
        controller["deltaVoltageLimits"] = QJsonArray{.5};
        controller["external"] = QJsonObject{{"connection", externalConnection}, {"initialState", QJsonObject{}}};
    } else if (kind != "none") {
        controller["stateSource"] = sensorOnly ? "sensor_only" : "full_fe";
        controller["Q"] = QJsonArray{QJsonArray{20., 0.}, QJsonArray{0., 1.}};
        controller["R"] = QJsonArray{QJsonArray{sensorOnly && kind == "LQR" ? .025 : .01}};
        controller["voltageLower"] = QJsonArray{-3.};
        controller["voltageUpper"] = QJsonArray{3.};
        controller["deltaVoltageLimits"] = QJsonArray{.5};
        if (sensorOnly) {
            controller["selectedOutputs"] = QJsonArray{"drive"};
            controller["observer"] = QJsonObject{
                {"processCovariance", QJsonArray{QJsonArray{1e-6, 0.}, QJsonArray{0., 1e-6}}},
                {"measurementCovariance", QJsonArray{QJsonArray{1e-6}}},
                {"initialPrior", QJsonArray{0., 0.}}
            };
        }
        if (kind == "MPC") {
            controller["Qf"] = controller["Q"];
            controller["horizon"] = 10;
            controller["controlHorizon"] = 5;
        }
    }
    const QJsonObject recipe{
        {"family", "axialRod"}, {"dt", dt}, {"steps", int(caseSteps)},
        {"controller", controller},
        {"design", QJsonObject{{"modeIndices", QJsonArray{0}}, {"outputs", outputs}}},
        {"damping", QJsonObject{{"kind", "rayleigh"}, {"rayleighAlpha", .1}, {"rayleighBeta", 0.}}},
        {"excitation", QJsonObject{{"channels", QJsonArray{}}}}
    };
    auto &axial = setup.getStructuralPiezoAxialSetup();
    axial.enabled = true;
    axial.recipeConfiguration = QJsonDocument(recipe).toJson(QJsonDocument::Compact);
    axial.bindToModel(model);
    return model;
}

struct Output {
    QSaveFile file;
    QTextStream stream;
    explicit Output(const QString &path, const char *header =
                    "step,timeS,qX,qY,vX,vY,aX,aY,requestedV,appliedV,kineticJ,storedJ,electricalWorkJ,"
                    "dampingJ,externalWorkJ,energyBalanceJ,residualNorm,maxTangentChangeRel,cableTaut,"
                    "cableN,maxIterations,amplitudeLimited,slewLimited") : file(path), stream(&file)
    {
        require(file.open(QIODevice::WriteOnly), "Cannot open trace " + path);
        stream.setRealNumberPrecision(17);
        stream << header << '\n';
    }
    void finish()
    {
        stream.flush();
        require(stream.status() == QTextStream::Ok && file.commit(), "Cannot commit complete native trace");
    }
};

struct Diagnostics {
    double residual = 0.;
    double tangentChange = 0.;
    bool cableTaut = false;
    double cableForce = 0.;
};
Diagnostics diagnose(const RStructuralTrussDynamics &driver, const State &state,
                     const RStructuralTrussAssemblyResult &reference)
{
    const auto current = driver.certifyAcceptedState(state);
    Diagnostics result;
    result.residual = std::hypot(state.reactions[6], state.reactions[7]);
    double difference = 0., scale = 0.;
    for (uint i : {6u, 7u}) for (uint j : {6u, 7u}) {
        const double baseline = reference.tangent.findValue(i, j);
        difference = std::hypot(difference, current.tangent.findValue(i, j) - baseline);
        scale = std::hypot(scale, baseline);
    }
    result.tangentChange = difference / scale;
    result.cableTaut = *current.memberResponses[2].cableTaut;
    result.cableForce = current.memberResponses[2].axialForce;
    return result;
}
void record(Output &output, uint step, const State &state, double requested, double applied,
            const Diagnostics &diagnostics, std::size_t iterations, bool amplitudeLimited = false,
            bool slewLimited = false)
{
    const double balance = state.kineticEnergy + state.storedEnergy - state.initialTotalEnergy
        - state.cumulativeExternalWork - state.cumulativeSupportWork - state.cumulativeElectricalWork
        - state.cumulativeLengthWork + state.cumulativeDampingDissipation;
    output.stream << step << ',' << state.time << ',' << state.displacements[6] << ','
        << state.displacements[7] << ',' << state.velocities[6] << ',' << state.velocities[7] << ','
        << state.accelerations[6] << ',' << state.accelerations[7] << ',' << requested << ',' << applied << ','
        << state.kineticEnergy << ',' << state.storedEnergy << ',' << state.cumulativeElectricalWork << ','
        << state.cumulativeDampingDissipation << ',' << state.cumulativeExternalWork << ',' << balance << ','
        << diagnostics.residual << ',' << diagnostics.tangentChange << ',' << int(diagnostics.cableTaut) << ','
        << diagnostics.cableForce << ',' << iterations << ',' << int(amplitudeLimited) << ','
        << int(slewLimited) << '\n';
}

class ObserverTrace
{
    QSaveFile file;
    QTextStream stream;

public:
    explicit ObserverTrace(const QString &path) : file(path), stream(&file)
    {
        require(file.open(QIODevice::WriteOnly), "Cannot open observer trace " + path);
        stream.setRealNumberPrecision(17);
        stream << "controlTick,timeS,chargeC,innovationC,modalDisplacement,modalVelocity\n";
    }

    void append(uint tick, double time, double charge, const QByteArray &frame)
    {
        const auto packet = QJsonDocument::fromJson(frame).object();
        const auto innovation = packet.value("diagnostics").toObject().value("innovation").toArray();
        const auto estimate = packet.value("candidateOpaqueState").toObject().value("observerPrior").toArray();
        require(innovation.size() == 1 && innovation.at(0).isDouble()
                    && estimate.size() == 2 && estimate.at(0).isDouble() && estimate.at(1).isDouble(),
                "The native controller did not return a charge observer correction");
        stream << tick << ',' << time << ',' << charge << ',' << innovation.at(0).toDouble() << ','
               << estimate.at(0).toDouble() << ',' << estimate.at(1).toDouble() << '\n';
    }

    void finish()
    {
        stream.flush();
        require(stream.status() == QTextStream::Ok && file.commit(), "Cannot commit complete observer trace");
    }
};

double chargeReadout(const Run &run)
{
    const auto &readouts = run.acceptedRuntime().readouts;
    const auto readout = std::find_if(readouts.cbegin(), readouts.cend(), [](const auto &item) {
        return item.portId == "drive" && item.unit == "C" && !item.actionRecord;
    });
    require(readout != readouts.cend(), "Expected the native charge sensor at the left boundary");
    return readout->deltaValue;
}

void benchmark(const QDir &directory, const QString &kind, const QString &python, const QString &modules,
               bool exportOnly, bool sensorOnly, double amplitude, uint caseSteps, bool nativeOnly,
               const QJsonObject &externalConnection)
{
    auto model = sourceModel(kind, sensorOnly, amplitude, caseSteps, externalConnection);
    auto bridge = PiezoAxialBackendBridge::create(model, python, modules);
    Run run(model, bridge.callbacks);
    const auto &system = run.system();
    RStructuralTrussDynamics driver(system);
    const State initial = run.acceptedState();
    auto referenceInputs = initial.appliedInputs;
    std::vector<double> zero(initial.displacements.size(), 0.);
    const auto equilibrium = driver.initialize(0., zero, zero, referenceInputs);
    const auto reference = driver.certifyAcceptedState(equilibrium);
    require(std::hypot(equilibrium.accelerations[6], equilibrium.accelerations[7]) < 1e-12,
            "The declared working point is not balanced");
    require(bridge.exportPackage["M"].toArray().size() == 2
            && bridge.exportPackage["design"].toObject()["selectedModes"].toArray().size() == 1,
            "The benchmark must reduce two free FE DOFs to one selected mode");
    const QString prefix = kind.toLower();
    writeJson(directory.filePath(prefix + "-export.json"), bridge.exportPackage);
    model.write(directory.filePath(prefix + "-initial.rbm"), false);
    writeJson(directory.filePath(prefix + "-fixture.json"),
              QJsonObject{{"dt", dt}, {"steps", int(caseSteps)}, {"initialDisplacementM", amplitude},
                          {"source", "synthetic effective native scalar laws"},
                          {"fullMechanicalDOFs", 2}, {"retainedModes", kind == "external" ? 2 : 1},
                          {"initialQ", numbers(initial.displacements)}, {"initialV", numbers(initial.velocities)},
                          {"memberRigidityN", rigidity}, {"piezoCouplingNPerV", coupling},
                          {"cableInitialTensionN", cableTension},
                          {"recipe", QJsonDocument::fromJson(model.getProblemSetup()
                              .getStructuralPiezoAxialSetup().recipeConfiguration).object()}});
    if (exportOnly) return;
    Output output(directory.filePath(prefix + ".csv"));
    std::unique_ptr<ObserverTrace> observer;
    if (sensorOnly && (kind == "LQR" || kind == "MPC"))
        observer = std::make_unique<ObserverTrace>(directory.filePath(prefix + "-observer.csv"));
    std::unique_ptr<Output> samples;
    if (kind == "none" && nativeOnly)
        samples = std::make_unique<Output>(directory.filePath("none-sensors.csv"), "controlTick,timeS,chargeC");
    QSaveFile externalTrace(directory.filePath("external-accepted.jsonl"));
    if (kind == "external")
        require(externalTrace.open(QIODevice::WriteOnly), "Cannot open external accepted trace");
    record(output, 0, initial, 0., 0., diagnose(driver, initial, reference), 0);
    std::vector<double> applied;
    while (run.hasRemainingSteps()) {
        const uint leftStep = run.completedSteps();
        const bool onTick = leftStep % stride == 0;
        const double sampleTime = run.acceptedState().time;
        const double previousApplied = applied.empty() ? 0. : applied.back();
        const double charge = onTick && (observer || samples || kind == "external") ? chargeReadout(run) : 0.;
        QElapsedTimer acceptedLatency;
        acceptedLatency.start();
        auto step = run.prepare(model);
        run.validatePrepared(*step);
        run.commit(*step);
        const auto &runtime = run.acceptedRuntime();
        if (onTick && observer)
            observer->append(runtime.controlTick-1, sampleTime, charge, runtime.lastFrameBytes);
        if (onTick && samples)
            samples->stream << leftStep/stride << ',' << sampleTime << ',' << charge << '\n';
        if (onTick && kind == "external") {
            const auto packet = QJsonDocument::fromJson(runtime.lastFrameBytes).object();
            const auto state = packet.value("candidateOpaqueState").toObject().value("externalControllerState").toObject();
            require(!state.isEmpty() && runtime.controlTick == leftStep/stride+1,
                    "External state did not advance at the accepted control boundary");
            const QJsonObject trace{{"controlTick", int(leftStep/stride)}, {"leftStep", int(leftStep)},
                                    {"timeS", sampleTime}, {"chargeC", charge}, {"previousAppliedV", previousApplied},
                                    {"requestedV", runtime.heldRequested.at(0)}, {"firstAppliedV", runtime.lastApplied.at(0)},
                                    {"prepareAndCommitMs", double(acceptedLatency.nsecsElapsed())/1e6}, {"providerState", state}};
            const auto line = QJsonDocument(trace).toJson(QJsonDocument::Compact) + '\n';
            require(externalTrace.write(line) == line.size(), "Cannot write external accepted trace");
        }
        applied.push_back(runtime.lastApplied.at(0));
        record(output, run.completedSteps(), run.acceptedState(), runtime.heldRequested.at(0),
               runtime.lastApplied.at(0), diagnose(driver, run.acceptedState(), reference), 0,
               std::abs(runtime.heldRequested.at(0)) > 3. + 1e-12,
               std::abs(std::clamp(runtime.heldRequested.at(0), -3., 3.) - previousApplied) > .1 + 1e-12);
    }
    output.finish();
    if (observer) observer->finish();
    if (samples) samples->finish();
    if (kind == "external") require(externalTrace.commit(), "Cannot commit external accepted trace");
    if (nativeOnly) {
        std::cout << kind.toStdString() << " completed " << caseSteps << " native FE accepted steps\n";
        return;
    }
    // Replay the exact coarse accepted voltage over two/four nonlinear FE substeps.
    // Each refinement is independently initialized from the same source state.
    for (uint subdivisions : {2u, 4u}) {
        Output replay(directory.filePath(prefix + "-refine" + QString::number(subdivisions) + ".csv"));
        State state = initial;
        record(replay, 0, state, 0., 0., diagnose(driver, state, reference), 0);
        for (uint step = 0; step < steps; ++step) {
            auto inputs = referenceInputs;
            inputs.memberInputs[run.adapter().maps().memberByPortId.at("drive")] =
                RStructuralTrussVoltage{applied.at(step)};
            std::size_t iterations = 0;
            for (uint substep = 1; substep <= subdivisions; ++substep) {
                auto trial = driver.trialStepOnGrid(state, inputs, 0.,
                    std::uint64_t(step) * subdivisions + substep, dt / subdivisions, run.adapter().options());
                iterations = std::max(iterations, trial.iterations);
                state = std::move(trial.candidate);
            }
            record(replay, step + 1, state, applied.at(step), applied.at(step),
                   diagnose(driver, state, reference), iterations);
        }
        replay.finish();
    }
    std::cout << kind.toStdString() << " completed " << steps << " native FE accepted steps and both refinements\n";
}
}
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    RLogger::getInstance().setLevel(R_LOG_LEVEL_QUIET);
    RParallelExecutionConfig policy;
    policy.setMode(RParallelExecutionMode::SerialDeterministic);
    const RParallelExecutionContext execution(policy);
    try {
        const auto arguments = app.arguments();
        require(arguments.size() >= 5, "Usage: benchmark OUTPUT KIND PYTHON MODULES [OPTIONS]");
        const auto kind = arguments[2];
        require(kind == "none" || kind == "LQR" || kind == "MPC" || kind == "external", "Unknown benchmark controller");
        bool exportOnly = false, sensorOnly = false, smallDisturbance = false, preview = false;
        QString amplitudeOption;
        QJsonObject externalConnection;
        double amplitude = defaultAmplitude;
        for (int index = 5; index < arguments.size(); ++index) {
            const auto &option = arguments[index];
            if (option == "--export-only" && !exportOnly) exportOnly = true;
            else if (option == "--sensor-only" && !sensorOnly) sensorOnly = true;
            else if (option == "--small-disturbance" && !smallDisturbance) smallDisturbance = true;
            else if (option == "--classroom-preview" && !preview) preview = true;
            else if ((option == "--native-mpc-amplitude-mm" || option == "--native-passive-amplitude-mm"
                      || option == "--external-amplitude-mm") && amplitudeOption.isEmpty()) {
                require(++index < arguments.size(), "Missing native amplitude in mm");
                bool valid = false;
                const double millimetres = arguments[index].toDouble(&valid);
                require(valid && std::isfinite(millimetres) && millimetres > 0. && millimetres <= 100.,
                        "Native amplitude must be finite and in (0, 100] mm");
                amplitude = millimetres / 1000.;
                amplitudeOption = option;
            } else if (option == "--external-controller-config" && externalConnection.isEmpty()) {
                require(++index < arguments.size(), "Missing external connection JSON path");
                QFile file(arguments[index]);
                require(file.open(QIODevice::ReadOnly) && file.size() <= 64*1024, "Invalid external connection file");
                externalConnection = QJsonDocument::fromJson(file.readAll()).object();
                require(!externalConnection.isEmpty(), "External connection must be a nonempty JSON object");
            }
            else throw std::invalid_argument("Unknown or duplicate benchmark option");
        }
        require(!preview || exportOnly, "The classroom preview exports a model for an independent native job");
        require(amplitudeOption.isEmpty() || (!smallDisturbance && !preview), "Native single cases exclude small/preview modes");
        require(amplitudeOption.isEmpty() || (kind == "MPC" && amplitudeOption == "--native-mpc-amplitude-mm")
                    || (kind == "none" && amplitudeOption == "--native-passive-amplitude-mm")
                    || (kind == "external" && amplitudeOption == "--external-amplitude-mm"),
                "Native amplitude option must match the controller");
        require((kind == "external") == !externalConnection.isEmpty()
                    && (kind != "external" || amplitudeOption == "--external-amplitude-mm"),
                "External runs require a connection configuration and explicit amplitude");
        benchmark(QDir(arguments[1]), kind, arguments[3], arguments[4], exportOnly,
                  sensorOnly || kind == "external" || amplitudeOption == "--native-mpc-amplitude-mm",
                  smallDisturbance ? .001 : amplitude, preview ? previewSteps : steps,
                  !amplitudeOption.isEmpty(), externalConnection);
    } catch (const RError &error) {
        std::cerr << error.getMessage().toStdString() << '\n';
        return 1;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
