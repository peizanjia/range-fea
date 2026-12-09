#include "control_model_bridge.h"
#include "control_project_file.h"

#include <QCoreApplication>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QUuid>
#include <array>
#include <cmath>
#include <map>
#include <stdexcept>
#include <vector>

#include <rbl_error.h>
#include <rml_model.h>

namespace
{
QJsonObject readObject(const QString &path)
{
    QFile input(path);
    if (!input.open(QIODevice::ReadOnly))
        throw std::runtime_error(("Could not read " + path).toStdString());
    const auto document = QJsonDocument::fromJson(input.readAll());
    if (!document.isObject())
        throw std::runtime_error(("Expected a JSON object in " + path).toStdString());
    return document.object();
}

void addProperty(RMaterial &material, RMaterialProperty::Type type, double value)
{
    RMaterialProperty property(type);
    property.add(293.15, value);
    material.add(property);
}

RMaterial material(const QString &name, double density)
{
    static const QUuid materialNamespace(QStringLiteral("{c539f06d-fd0b-4784-854a-6d6e3caef70d}"));
    RMaterial result(RMaterial::Solid);
    result.setName(name);
    result.setID(QUuid::createUuidV5(materialNamespace, name));
    addProperty(result, RMaterialProperty::Density, density);
    return result;
}

void removeEnvironment(RElementGroup &group)
{
    // removeAllEnvironmentConditions() installs the defaults again.
    group.removeEnvironmentCondition(R_ENVIRONMENT_CONDITION_G_ACCELERATION);
    group.removeEnvironmentCondition(R_ENVIRONMENT_CONDITION_TEMPERATURE);
}

RModel makeModel(const QJsonObject &source)
{
    RModel model;
    model.setName("Clamped antenna");
    QJsonObject reference;
    for (const auto *key : {"beam_N0", "front_nodes", "front_weights", "front_normals", "gauge_beam_ids", "gauge_lengths"})
        reference.insert(key, source.value(key));
    const auto tag = QJsonDocument(reference).toJson(QJsonDocument::Compact).toBase64();
    model.setDescription("Clamped cable-net antenna with its fixed elbow, small arm and two fork members. "
                         "Use Antenna Vibration Control for the mixed prestressed dynamics."
                         + QString::fromLatin1(AntennaControlModel::annotationPrefix) + QString::fromLatin1(tag));
    model.setProblemTaskTree(RProblemTaskItem(R_PROBLEM_STRESS));

    const auto coordinates = source.value("coords").toArray();
    model.setNNodes(uint(coordinates.size()));
    for (uint node = 0; node < model.getNNodes(); ++node)
    {
        const auto xyz = coordinates.at(node).toArray();
        model.getNode(node).set(xyz.at(0).toDouble(), xyz.at(1).toDouble(), xyz.at(2).toDouble());
    }

    struct Member
    {
        RElementType type = R_ELEMENT_NONE;
        int group = -1;
        uint first = 0;
        uint second = 0;
        double initialTension = 0.0;
    };
    const auto beamIds = source.value("beam_ids").toArray();
    const auto cableIds = source.value("cable_ids").toArray();
    std::vector<Member> members(size_t(beamIds.size() + cableIds.size()));
    std::map<QString, std::pair<int, std::array<double, 7>>> groupProperties;
    const std::map<QString, std::array<int, 3>> colors{
        {"antenna_truss_beam", {55, 124, 189}}, {"antenna_yoke", {225, 130, 59}},
        {"boom_small", {198, 90, 45}}, {"front_net_cable", {92, 144, 156}},
        {"rear_net_cable", {132, 142, 163}}, {"tie_cable", {156, 165, 180}},
    };
    for (const auto *prefix : {"beam", "cable"})
    {
        const bool beam = QLatin1String(prefix) == QLatin1String("beam");
        const auto fields = [&](const char *name) { return source.value(QString(prefix) + "_" + name).toArray(); };
        const auto ids = fields("ids");
        const auto connections = fields("conn");
        const auto names = fields("groups");
        const auto elastic = fields("E");
        const auto shear = fields("G");
        const auto density = fields("rho");
        const auto area = fields("A");
        const auto inertiaY = fields("Iy");
        const auto inertiaZ = fields("Iz");
        const auto torsion = fields("J");
        const auto tension = fields("T0");
        for (qsizetype row = 0; row < ids.size(); ++row)
        {
            const auto name = names.at(row).toString();
            const double young = elastic.at(row).toDouble();
            const double poisson = beam ? young / (2.0 * shear.at(row).toDouble()) - 1.0 : 0.0;
            const std::array<double, 7> values{young, poisson, density.at(row).toDouble(), area.at(row).toDouble(),
                                               beam ? inertiaY.at(row).toDouble() : 0.0,
                                               beam ? inertiaZ.at(row).toDouble() : 0.0,
                                               beam ? torsion.at(row).toDouble() : 0.0};
            const auto [group, inserted] = groupProperties.try_emplace(name, int(model.getNLines()), values);
            if (inserted)
            {
                RLine line;
                line.setName(name);
                removeEnvironment(line);
                const auto [red, green, blue] = colors.at(name);
                line.getData().setColor(red, green, blue);
                line.getData().setVisible(true);
                line.getData().setDrawWire(true);
                auto solid = material(name, values[2]);
                addProperty(solid, RMaterialProperty::ModulusOfElasiticity, young);
                addProperty(solid, RMaterialProperty::PoissonRatio, poisson);
                addProperty(solid, RMaterialProperty::ThermalExpansionCoefficient, 0.0);
                line.setMaterial(solid);
                line.setCrossArea(values[3]);
                line.setSecondMomentY(values[4]);
                line.setSecondMomentZ(values[5]);
                line.setTorsionalConstant(values[6]);
                model.addLine(line);
            }
            else if (values != group->second.second)
                throw std::runtime_error("An antenna group has nonuniform material or section properties.");

            const auto endpoints = connections.at(row).toArray();
            auto &member = members.at(size_t(ids.at(row).toInt() - 1));
            if (member.type != R_ELEMENT_NONE)
                throw std::runtime_error("Duplicate physical member ID.");
            member = {beam ? R_ELEMENT_BEAM1 : R_ELEMENT_TRUSS1, group->second.first,
                      uint(endpoints.at(0).toInt()), uint(endpoints.at(1).toInt()),
                      beam ? 0.0 : tension.at(row).toDouble()};
        }
    }

    RStructuralCableSetup cables;
    for (const auto &member : members)
    {
        RElement element(member.type);
        element.setNodeId(0, member.first);
        element.setNodeId(1, member.second);
        model.addElement(element, true, uint(member.group));
        if (member.type == R_ELEMENT_TRUSS1)
        {
            const auto &first = model.getNode(member.first);
            const auto &second = model.getNode(member.second);
            const double length = std::hypot(first.getX() - second.getX(), first.getY() - second.getY(),
                                             first.getZ() - second.getZ());
            cables.members.push_back({model.getNElements() - 1, length, member.initialTension});
        }
    }
    const auto appendPoint = [&](uint node, uint group)
    {
        RElement element(R_ELEMENT_POINT);
        element.setNodeId(0, node);
        model.addElement(element, true, group);
    };
    const auto fixed = source.value("fixed_nodes").toArray();
    appendPoint(uint(fixed.at(0).toInt()), 0);
    auto &elbow = model.getPoint(0);
    elbow.setName("Fixed elbow");
    removeEnvironment(elbow);
    elbow.setMaterial(material("Unweighted clamp", 1.0));
    elbow.getData().setColor(215, 83, 62);
    elbow.getData().setVisible(true);
    for (const auto type : {R_BOUNDARY_CONDITION_DISPLACEMENT, R_BOUNDARY_CONDITION_ROTATION})
    {
        RBoundaryCondition condition(type);
        for (uint i = 0; i < condition.size(); ++i)
            condition.getComponent(i).add(0.0, 0.0);
        elbow.addBoundaryCondition(condition);
    }

    const auto masses = source.value("point_mass").toArray();
    const auto pointMaterial = material("Lumped mass (unit density)", 1.0);
    std::map<double, uint> massGroups;
    for (qsizetype node = 0; node < masses.size(); ++node)
    {
        const double mass = masses.at(node).toDouble();
        if (mass == 0.0)
            continue;
        const auto [group, inserted] = massGroups.try_emplace(mass, model.getNPoints());
        appendPoint(uint(node), group->second);
        if (inserted)
        {
            auto &point = model.getPoint(group->second);
            point.setName(QStringLiteral("Lumped mass %1 kg").arg(mass, 0, 'g', 10));
            removeEnvironment(point);
            point.setVolume(mass);
            point.setMaterial(pointMaterial);
            point.getData().setColor(135, 147, 168);
        }
    }
    // The setup fingerprints all elements, including the supporting POINT elements.
    cables.bindToModel(model);
    model.getProblemSetup().setStructuralCableSetup(cables);
    return model;
}
}

int main(int argc, char **argv)
{
    const QCoreApplication app(argc, argv);
    const auto args = app.arguments();
    if (args.size() != 6)
    {
        qCritical() << "Usage: generate-coursework-antenna-rbm inputs.json antenna.rbm roundtrip.json"
                       " n5-ringdown.json antenna-ringdown.rcontrol";
        return 2;
    }
    try
    {
        const auto original = makeModel(readObject(args.at(1)));
        const auto expected = AntennaControlModel::bind(original);
        if (!expected)
            throw std::runtime_error(expected.error.toStdString());
        const auto modelPath = original.write(args.at(2), false);
        RModel reread;
        reread.read(modelPath);
        const auto binding = AntennaControlModel::bind(reread);
        if (!binding || binding.fingerprint != expected.fingerprint)
            throw std::runtime_error(("The native model did not round-trip. " + binding.error).toStdString());
        const auto snapshot = QJsonDocument(binding.mechanics).toJson(QJsonDocument::Compact);
        QSaveFile receipt(args.at(3));
        if (!receipt.open(QIODevice::WriteOnly) || receipt.write(snapshot) != snapshot.size() || !receipt.commit())
            throw std::runtime_error("Could not write the native round-trip snapshot.");

        const auto settings = readObject(args.at(4));
        const QJsonObject scope{{"response", 0}, {"signal", 0}, {"node", "N5"},
                                {"direction", QJsonArray{0, 0, 1}}, {"channel", "E257"}};
        QString error;
        if (!ControlProjectFile::save(args.at(5), modelPath, settings, scope, error))
            throw std::runtime_error(error.toStdString());
        const QTemporaryDir extracted(QFileInfo(args.at(3)).dir().filePath("project-roundtrip-XXXXXX"));
        QJsonObject reopenedSettings, reopenedScope;
        if (!extracted.isValid()
            || !ControlProjectFile::unpack(args.at(5), QDir(extracted.path()), reopenedSettings, reopenedScope, error))
            throw std::runtime_error(("Could not reopen the shipped control project. " + error).toStdString());
        RModel reopenedProjectModel;
        reopenedProjectModel.read(extracted.filePath("model.rbm"));
        const auto reopenedBinding = AntennaControlModel::bind(reopenedProjectModel);
        if (reopenedBinding.fingerprint != binding.fingerprint || reopenedSettings != settings || reopenedScope != scope)
            throw std::runtime_error("The shipped control project did not round-trip.");
        qInfo().noquote() << modelPath << binding.fingerprint;
    }
    catch (const RError &error)
    {
        qCritical().noquote() << error.getMessage();
        return 1;
    }
    catch (const std::exception &error)
    {
        qCritical().noquote() << error.what();
        return 1;
    }
    return 0;
}
