#include <rbl_error.h>
#include <rml_model.h>
#include <QCoreApplication>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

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

void create(const std::string &inputPath, const QString &modelPath)
{
    std::ifstream input(inputPath);
    input.exceptions(std::ios::failbit | std::ios::badbit);
    uint nodes, cells;
    double young, poisson;
    input >> nodes >> cells >> young >> poisson;
    if (nodes == 0 || cells == 0 || !std::isfinite(young) || !(young > 0)
        || !(poisson > -1 && poisson < 0.5))
        throw std::runtime_error("Invalid TRI3 mesh dimensions or elastic constants");

    RModel model;
    model.setName("Goal-oriented plane strain native cross-check");
    model.setNNodes(nodes);
    for (uint i = 0; i < nodes; ++i)
    {
        double x, y, forceX, forceY;
        input >> x >> y >> forceX >> forceY;
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(forceX) || !std::isfinite(forceY))
            throw std::runtime_error("Nonfinite node position or force");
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
        else
            throw std::runtime_error("Usage: native_model create MESH MODEL | extract MODEL CSV");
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
