#include <rbl_error.h>
#include <rml_model.h>
#include <QCoreApplication>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace
{
void addComponent(RCondition &condition, RVariableType type, double value)
{
    condition.getComponent(condition.findComponentPosition(type)).add(0.0, value);
}

void fixTranslations(RElementGroup &group, bool inPlane)
{
    RBoundaryCondition fixed(R_BOUNDARY_CONDITION_DISPLACEMENT);
    for (auto axis : {R_VARIABLE_DISPLACEMENT_X, R_VARIABLE_DISPLACEMENT_Y, R_VARIABLE_DISPLACEMENT_Z})
    {
        fixed.getComponent(fixed.findComponentPosition(axis))
            .setEnabled(inPlane || axis == R_VARIABLE_DISPLACEMENT_Z);
        addComponent(fixed, axis, 0.0);
    }
    group.addBoundaryCondition(fixed);
}

void create(const std::string &inputPath, const QString &modelPath, bool transient = false)
{
    std::ifstream input(inputPath);
    input.exceptions(std::ios::failbit | std::ios::badbit);
    uint nodes, cells;
    double young, poisson;
    input >> nodes >> cells >> young >> poisson;
    if (nodes == 0 || cells == 0 || !std::isfinite(young) || !(young > 0)
        || !(poisson > -1 && poisson < 0.5))
        throw std::runtime_error("Invalid TRI3 mesh dimensions or elastic constants");

    double dt = 0.0;
    uint steps = 0, historySamples = 0;
    if (transient)
    {
        long long inputSteps, inputSamples;
        input >> dt >> inputSteps >> inputSamples;
        if (!std::isfinite(dt) || dt <= 0 || inputSteps <= 0 || inputSamples < 2
            || inputSteps >= std::numeric_limits<uint>::max()
            || inputSamples > std::numeric_limits<uint>::max()
            || !std::isfinite(dt * inputSteps))
            throw std::runtime_error("Invalid transient time step, step count or history sample count");
        steps = static_cast<uint>(inputSteps);
        historySamples = static_cast<uint>(inputSamples);
    }
    std::vector<std::pair<double, double>> amplitudes;
    if (transient) amplitudes.reserve(nodes);

    RModel model;
    model.setName("Goal-oriented plane strain native cross-check");
    model.setNNodes(nodes);
    for (uint i = 0; i < nodes; ++i)
    {
        double x, y, forceX, forceY;
        input >> x >> y >> forceX >> forceY;
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(forceX) || !std::isfinite(forceY))
            throw std::runtime_error("Nonfinite node position or force");
        double velocityX = 0.0, velocityY = 0.0;
        if (transient)
        {
            input >> velocityX >> velocityY;
            if (!std::isfinite(velocityX) || !std::isfinite(velocityY))
                throw std::runtime_error("Nonfinite initial velocity");
            if ((x == 0 || x == 1 || y == 0 || y == 1)
                && (velocityX != 0 || velocityY != 0))
                throw std::runtime_error("Initial velocity violates a fixed boundary");
            amplitudes.emplace_back(forceX, forceY);
        }
        model.getNode(i).set(x, y, 0.0);
        RElement element(R_ELEMENT_POINT);
        element.setNodeId(0, i);
        model.addElement(element, true, i);
        RPoint &point = model.getPoint(i);
        point.setVolume(0.0);
        if (x == 0 || x == 1 || y == 0 || y == 1)
            fixTranslations(point, true);
        RBoundaryCondition force(R_BOUNDARY_CONDITION_FORCE);
        addComponent(force, R_VARIABLE_FORCE_X, forceX);
        addComponent(force, R_VARIABLE_FORCE_Y, forceY);
        addComponent(force, R_VARIABLE_FORCE_Z, 0.0);
        point.addBoundaryCondition(force);
        if (transient)
        {
            RInitialCondition velocity(R_INITIAL_CONDITION_VELOCITY);
            for (auto [axis, value] : {
                     std::pair{R_VARIABLE_VELOCITY_X, velocityX},
                     std::pair{R_VARIABLE_VELOCITY_Y, velocityY},
                     std::pair{R_VARIABLE_VELOCITY_Z, 0.0}})
            {
                auto &component = velocity.getComponent(velocity.findComponentPosition(axis));
                component.setEnabled(true);
                component.clear();
                component.add(0.0, value);
            }
            point.addInitialCondition(velocity);
        }
    }
    for (uint i = 0; i < cells; ++i)
    {
        RElement element(R_ELEMENT_TRI1);
        for (uint j = 0; j < 3; ++j)
        {
            uint node;
            input >> node;
            if (node >= nodes)
                throw std::runtime_error("Cell references a missing node");
            element.setNodeId(j, node);
        }
        model.addElement(element, true, 0);
    }

    if (transient)
    {
        std::vector<std::pair<double, double>> history;
        history.reserve(historySamples);
        for (uint i = 0; i < historySamples; ++i)
        {
            double time, sine;
            input >> time >> sine;
            if (!std::isfinite(time) || !std::isfinite(sine) || time < 0
                || (i > 0 && time <= history.back().first))
                throw std::runtime_error("Transient history must have finite strictly increasing nonnegative times and finite values");
            history.emplace_back(time, sine);
        }
        const double finalTime = dt * steps;
        if (history.front().first != 0.0
            || std::abs(history.back().first - finalTime) > 1e-12 * std::max(1.0, finalTime))
            throw std::runtime_error("Transient history must start at zero and end at the final solve time");
        // Reject trailing fields rather than silently accepting a malformed recipe.
        input.exceptions(std::ios::badbit);
        input >> std::ws;
        if (input.peek() != std::char_traits<char>::eof())
            throw std::runtime_error("Unexpected trailing transient recipe data");
        for (uint i = 0; i < nodes; ++i)
        {
            auto &force = model.getPoint(i).getBoundaryCondition(R_BOUNDARY_CONDITION_FORCE);
            for (auto [axis, amplitude] : {
                     std::pair{R_VARIABLE_FORCE_X, amplitudes[i].first},
                     std::pair{R_VARIABLE_FORCE_Y, amplitudes[i].second},
                     std::pair{R_VARIABLE_FORCE_Z, 0.0}})
            {
                auto &component = force.getComponent(force.findComponentPosition(axis));
                component.setEnabled(true);
                component.clear();
                for (auto [time, sine] : history)
                {
                    const double value = amplitude * sine;
                    if (!std::isfinite(value))
                        throw std::runtime_error("Transient force history overflows");
                    component.add(time, value);
                }
            }
        }
    }

    RMaterial material(RMaterial::Solid);
    material.setName("Manufactured isotropic elastic material");
    for (auto [type, value] : {
             std::pair{RMaterialProperty::ModulusOfElasiticity, young},
             std::pair{RMaterialProperty::PoissonRatio, poisson},
             std::pair{RMaterialProperty::Density, 1.0}})
    {
        RMaterialProperty property(type);
        property.add(293.15, value);
        material.add(property);
    }
    RSurface &surface = model.getSurface(0);
    surface.setMaterial(material);
    surface.setThickness(1.0);
    surface.setStructuralFormulation(RElementFormulation::PlaneStrain);
    fixTranslations(surface, false);
    REnvironmentCondition gravity(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
    for (auto axis : {R_VARIABLE_G_ACCELERATION_X, R_VARIABLE_G_ACCELERATION_Y, R_VARIABLE_G_ACCELERATION_Z})
        addComponent(gravity, axis, 0.0);
    surface.addEnvironmentCondition(gravity);

    model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));
    model.getTimeSolver().setEnabled(false);
    auto &solver = model.getMatrixSolverConf(RMatrixSolverConf::CG);
    solver.setNInnerIterations(2000);
    solver.setNOuterIterations(2000);
    solver.setSolverCvgValue(1e-12);
    solver.setOutputFrequency(0);
    if (transient)
    {
        auto &setup = model.getProblemSetup();
        setup.setMassMatrixType(RMassMatrixType::Consistent);
        auto &dynamics = setup.getStructuralDynamicsSetup();
        dynamics.setEnabled(true);
        dynamics.setMethod(RStructuralTimeIntegrationMethod::Newmark);
        dynamics.setNewmarkGamma(0.5);
        dynamics.setNewmarkBeta(0.25);
        dynamics.setRayleighAlpha(0.0);
        dynamics.setRayleighBeta(0.0);
        dynamics.setTimeStep(dt);
        dynamics.setNSteps(steps);
        dynamics.setOutputFrequency(1);
        auto &clock = model.getTimeSolver();
        clock.setEnabled(true);
        // The production solver rebuilds times as start + (i+1)*dt;
        // inputStartTime is the initial boundary, not the first output time.
        clock.setInputStartTime(0.0);
        clock.setInputTimeStepSize(dt);
        clock.setInputNTimeSteps(steps);
        clock.setOutputFrequency(1);
        std::vector<double> times;
        for (uint i = 1; i <= steps; ++i) times.push_back(i * dt);
        clock.setTimes(times);
        solver.setOutputFrequency(1);
    }
    model.write(modelPath, false);
}

void extract(const QString &modelPath, const std::string &outputPath)
{
    RModel model;
    model.read(modelPath);
    const auto position = model.findVariable(R_VARIABLE_DISPLACEMENT);
    if (position >= model.getNVariables())
        throw std::runtime_error("Native result omitted displacement");
    const auto &displacement = model.getVariable(position);
    std::ofstream output(outputPath);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output << "x,y,ux,uy,uz\n" << std::setprecision(17);
    for (uint i = 0; i < model.getNNodes(); ++i)
    {
        const RNode &node = model.getNode(i);
        const double x = displacement.getValue(0, i);
        const double y = displacement.getValue(1, i);
        const double z = displacement.getValue(2, i);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z))
            throw std::runtime_error("Native result contains a nonfinite displacement");
        output << node.getX() << ',' << node.getY() << ',' << x << ',' << y << ',' << z << '\n';
    }
    output.close();
}

void extractState(const QString &modelPath, const std::string &outputPath)
{
    RModel model;
    model.read(modelPath);
    const auto &checkpoint = model.getProblemSetup().getStructuralDynamicsRestartData();
    const auto &clock = model.getTimeSolver();
    if (!model.getProblemSetup().getStructuralDynamicsSetup().getEnabled()
        || !clock.getEnabled() || !checkpoint.available || checkpoint.completedSteps == 0
        || checkpoint.completedSteps != clock.getCurrentTimeStep() + 1
        || checkpoint.completedSteps > clock.getNTimeSteps()
        || !std::isfinite(checkpoint.time) || checkpoint.time <= 0
        || !std::isfinite(clock.getComputedTime())
        || std::abs(checkpoint.time - clock.getComputedTime()) > 1e-12 * std::max(1.0, checkpoint.time))
        throw std::runtime_error("Native result has no matching accepted transient checkpoint");
    std::vector<uint> positions;
    for (auto type : {R_VARIABLE_DISPLACEMENT, R_VARIABLE_VELOCITY, R_VARIABLE_ACCELERATION})
    {
        const uint position = model.findVariable(type);
        if (position >= model.getNVariables())
            throw std::runtime_error("Native transient result omitted displacement, velocity or acceleration");
        const auto &variable = model.getVariable(position);
        if (variable.getNVectors() != 3 || variable.getNValues() != model.getNNodes())
            throw std::runtime_error("Native transient field has unexpected dimensions");
        positions.push_back(position);
    }
    std::ofstream output(outputPath);
    output.exceptions(std::ios::failbit | std::ios::badbit);
    output << "node,x,y,ux,uy,uz,vx,vy,vz,ax,ay,az,time,step\n" << std::setprecision(17);
    for (uint i = 0; i < model.getNNodes(); ++i)
    {
        const auto &node = model.getNode(i);
        if (!std::isfinite(node.getX()) || !std::isfinite(node.getY()))
            throw std::runtime_error("Native transient result has nonfinite node coordinates");
        output << i << ',' << node.getX() << ',' << node.getY();
        for (uint position : positions)
            for (uint axis = 0; axis < 3; ++axis)
            {
                const double value = model.getVariable(position).getValue(axis, i);
                if (!std::isfinite(value))
                    throw std::runtime_error("Native transient result contains a nonfinite state");
                output << ',' << value;
            }
        output << ',' << checkpoint.time << ',' << checkpoint.completedSteps << '\n';
    }
    output.close();
}
}

int main(int argc, char **argv)
{
    QCoreApplication application(argc, argv);
    try
    {
        if (argc == 4 && std::string(argv[1]) == "create")
            create(argv[2], QString::fromLocal8Bit(argv[3]));
        else if (argc == 4 && std::string(argv[1]) == "extract")
            extract(QString::fromLocal8Bit(argv[2]), argv[3]);
        else if (argc == 4 && std::string(argv[1]) == "create-transient")
            create(argv[2], QString::fromLocal8Bit(argv[3]), true);
        else if (argc == 4 && std::string(argv[1]) == "extract-state")
            extractState(QString::fromLocal8Bit(argv[2]), argv[3]);
        else
            throw std::runtime_error("Usage: native_model create MESH MODEL | extract MODEL CSV | create-transient RECIPE MODEL | extract-state MODEL CSV");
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
}
