#include "control_model_bridge.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDataStream>
#include <QIODevice>
#include <QJsonArray>
#include <QJsonDocument>
#include <QStringList>
#include <array>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

#include <rbl_error.h>
#include <rml_model.h>

namespace AntennaControlModel
{
namespace
{
constexpr int nodeCount = 6648;
constexpr int beamCount = 904;
constexpr int memberCount = 7320;
constexpr int hammerNode = 5;
constexpr int clampNode = 6648;
constexpr char meshTag[] = "range-clamped-antenna-mesh-v1";
constexpr auto referenceMeshSha256 = "59e219e8c97886bc24708512c92cfe4a67feb9922b151a7ffaa5254e8c17f0ad";
const QStringList groupNames{"antenna_truss_beam", "front_net_cable", "rear_net_cable", "tie_cable",
                             "antenna_yoke", "boom_small"};

QString tr(const char *message)
{
    return QCoreApplication::translate("AntennaControlModel", message);
}

void require(bool condition, const QString &message)
{
    if (!condition)
        throw std::runtime_error(message.toUtf8().constData());
}

QString sha256(const QByteArray &bytes)
{
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

double property(const RMaterial &material, RMaterialProperty::Type type, const QString &group)
{
    const auto index = material.findPosition(type);
    require(index < material.size(),
            tr("%1 requires a constant %2.").arg(group, RMaterialProperty::getName(type)));
    const auto &value = material.get(index);
    require(value.size() == 1 && std::isfinite(value.getValue(0)),
            tr("%1 requires a constant %2.").arg(group, RMaterialProperty::getName(type)));
    return value.getValue(0);
}

bool positive(double value)
{
    return std::isfinite(value) && value > 0.0;
}

bool fixed(const RPoint &group, RBoundaryConditionType type,
           const std::array<RVariableType, 3> &components)
{
    if (!group.hasBoundaryCondition(type))
        return false;
    const auto &condition = group.getBoundaryCondition(type);
    if (condition.size() != components.size())
        return false;
    for (const auto component : components)
    {
        const auto position = condition.findComponentPosition(component);
        if (position >= condition.size())
            return false;
        const auto &value = condition.getComponent(position);
        if (!value.getEnabled() || value.empty())
            return false;
        for (uint row = 0; row < value.size(); ++row)
            if (value.getValue(row) != 0.0)
                return false;
    }
    return true;
}

struct Member
{
    int group = -1;
    int first = 0;
    int second = 0;
};

struct MaterialSection
{
    double young = 0.0;
    double shear = 0.0;
    double area = 0.0;
    double inertia = 0.0;
    double torsion = 0.0;
    double density = 0.0;
};

bool isBeam(int group)
{
    return group == 0 || group >= 4;
}

void validateProblem(const RModel &model)
{
    const auto &setup = model.getProblemSetup();
    const auto &interaction = setup.getStructuralInteractionSetup();
    require(interaction.getLinearConstraints().empty() && interaction.getCouplings().empty()
            && interaction.getPrescribedMotions().empty() && interaction.getSensors().empty()
            && interaction.getActuators().empty() && !setup.getStructuralDynamicsSetup().getEnabled()
            && !setup.getStructuralControlSetup().enabled && !setup.getStructuralTrussDynamicsSetup().enabled
            && !setup.getStructuralThermalControlSetup().enabled && !setup.getStructuralPiezoSetup().enabled
            && !setup.getStructuralPiezoAxialSetup().enabled && !setup.getStructuralPiezoLayeredSetup().enabled
            && !setup.getStructuralStaticContinuationSetup().enabled
            && !setup.getStructuralCableSetup().enabled,
            tr("This antenna control model contains a separate native structural setup. "
               "Configure the control experiment in the Control workbench."));
}

void checkConditions(const RElementGroup &group)
{
    require(!group.getNEnvironmentConditions() && !group.getNInitialConditions(),
            tr("%1 has environment or initial conditions this antenna experiment does not use.").arg(group.getName()));
}

QJsonObject readReference(const RModel &model)
{
    const auto description = model.getDescription();
    const auto start = description.indexOf(QString::fromLatin1(annotationPrefix));
    require(start >= 0, tr("This document does not carry the clamped antenna control reference."));
    const auto encoded = description.mid(start + qsizetype(sizeof(annotationPrefix) - 1)).trimmed();
    require(encoded.size() <= 150000, tr("The antenna control reference is too large."));
    const auto decoded = QByteArray::fromBase64Encoding(encoded.toLatin1(), QByteArray::AbortOnBase64DecodingErrors);
    const auto reference = decoded ? QJsonDocument::fromJson(decoded.decoded).object() : QJsonObject{};
    const auto frontNodes = reference.value("front_nodes").toArray();
    const auto frontWeights = reference.value("front_weights").toArray();
    const auto frontNormals = reference.value("front_normals").toArray();
    require(reference.value("beam_N0").toArray().size() == beamCount && frontNodes.size() == 121
            && frontWeights.size() == frontNodes.size() && frontNormals.size() == frontNodes.size()
            && reference.value("gauge_beam_ids").toArray().size() == 72
            && reference.value("gauge_lengths").toArray().size() == 72,
            tr("The antenna control reference data is incomplete or invalid."));
    std::vector<bool> seen(nodeCount, false);
    double totalWeight = 0.0;
    for (qsizetype row = 0; row < frontNodes.size(); ++row)
    {
        const int node = frontNodes.at(row).toInt(-1);
        const double weight = frontWeights.at(row).toDouble();
        const auto normal = frontNormals.at(row).toArray();
        require(node >= 0 && node < nodeCount && !seen[node] && positive(weight) && normal.size() == 3,
                tr("The antenna front-net quadrature data is invalid."));
        double squaredNorm = 0.0;
        for (const auto &component : normal)
        {
            const double value = component.toDouble(std::numeric_limits<double>::quiet_NaN());
            squaredNorm += value * value;
        }
        require(std::abs(squaredNorm - 1.0) <= 1e-12, tr("The antenna front-net normal data is invalid."));
        seen[node] = true;
        totalWeight += weight;
    }
    require(std::abs(totalWeight - 1.0) <= 1e-12, tr("The antenna front-net weights do not sum to one."));
    return reference;
}

Binding compile(const RModel &model)
{
    const auto reference = readReference(model);
    require(model.getNNodes() == nodeCount && model.getNLines() == uint(groupNames.size())
            && model.getNElements() >= memberCount && !model.getNSurfaces() && !model.getNVolumes(),
            tr("The native model does not contain the archived clamped antenna mesh."));
    validateProblem(model);

    std::vector<const RNode *> nodes(nodeCount, nullptr);
    for (uint position = 0; position < model.getNNodes(); ++position)
    {
        const uint id = model.getNodePhysicalId(position);
        require(id >= 1 && id <= nodeCount && !nodes[id - 1],
                tr("The antenna physical node IDs have changed."));
        nodes[id - 1] = &model.getNode(position);
    }

    std::array<MaterialSection, 6> sections{};
    std::array<bool, 6> groupSeen{};
    std::vector<Member> members(memberCount);
    std::vector<bool> assigned(model.getNElements(), false);
    for (uint line = 0; line < model.getNLines(); ++line)
    {
        const auto &group = model.getLine(line);
        const int index = int(groupNames.indexOf(group.getName()));
        require(index >= 0 && !groupSeen[index] && !group.empty(),
                tr("The antenna beam and cable groups have changed."));
        groupSeen[index] = true;
        checkConditions(group);
        require(!group.getNBoundaryConditions() && !group.hasCadCircle(),
                tr("%1 has an unsupported line condition.").arg(group.getName()));

        const bool beam = isBeam(index);
        auto &section = sections[index];
        const auto &material = group.getMaterial();
        section.young = property(material, RMaterialProperty::ModulusOfElasiticity, group.getName());
        section.density = property(material, RMaterialProperty::Density, group.getName());
        section.area = group.getCrossArea();
        require(positive(section.young) && positive(section.density) && positive(section.area),
                tr("%1 requires positive elastic modulus, density and section area.").arg(group.getName()));
        if (beam)
        {
            const double poisson = property(material, RMaterialProperty::PoissonRatio, group.getName());
            section.shear = section.young / (2.0 * (1.0 + poisson));
            section.inertia = group.getSecondMomentY();
            section.torsion = group.getTorsionalConstant();
            // A circular-section stiffness is independent of the local transverse axes.
            require(poisson > -1.0 && poisson < 0.5 && positive(section.shear)
                    && positive(section.inertia) && positive(section.torsion)
                    && section.inertia == group.getSecondMomentZ(),
                    tr("%1 requires isotropic material and equal positive beam bending moments.").arg(group.getName()));
        }
        for (uint i = 0; i < group.size(); ++i)
        {
            const uint position = group.get(i);
            require(position < assigned.size() && !assigned[position],
                    tr("Each antenna member must belong to exactly one line group."));
            const uint id = model.getElementPhysicalId(position);
            const auto &element = model.getElement(position);
            require(id >= 1 && id <= memberCount && members[id - 1].group < 0
                    && element.getType() == (beam ? R_ELEMENT_BEAM1 : R_ELEMENT_TRUSS1) && element.size() == 2
                    && element.getNodeId(0) < model.getNNodes() && element.getNodeId(1) < model.getNNodes(),
                    tr("The antenna physical member IDs, element types or connectivity have changed."));
            members[id - 1] = {index, int(model.getNodePhysicalId(element.getNodeId(0))),
                               int(model.getNodePhysicalId(element.getNodeId(1)))};
            assigned[position] = true;
        }
    }

    QByteArray meshBytes(meshTag, sizeof(meshTag));
    QDataStream mesh(&meshBytes, QIODevice::Append);
    mesh.setByteOrder(QDataStream::LittleEndian);
    QJsonArray coordinates;
    for (const auto *node : nodes)
    {
        const std::array<double, 3> xyz{node->getX(), node->getY(), node->getZ()};
        QJsonArray point;
        for (const double value : xyz)
        {
            require(std::isfinite(value), tr("The antenna contains a non-finite node coordinate."));
            mesh << (value == 0.0 ? 0.0 : value);
            point.append(value);
        }
        coordinates.append(point);
    }
    for (int i = 0; i < memberCount; ++i)
    {
        const auto &member = members[i];
        require(member.group >= 0, tr("The native model is missing antenna members."));
        mesh << quint32(i + 1) << quint32(member.first) << quint32(member.second) << quint32(member.group);
    }
    require(sha256(meshBytes) == QLatin1String(referenceMeshSha256),
            tr("The antenna coordinates, group membership or connectivity differ from the archived working point."));

    std::vector<double> nodalMass(nodeCount, 0.0);
    bool elbowFound = false;
    for (uint point = 0; point < model.getNPoints(); ++point)
    {
        const auto &group = model.getPoint(point);
        checkConditions(group);
        const double volume = group.getVolume();
        require(std::isfinite(volume) && volume >= 0.0 && !group.empty(),
                tr("%1 has invalid point mass data.").arg(group.getName()));
        const double mass = volume > 0.0
            ? volume * property(group.getMaterial(), RMaterialProperty::Density, group.getName()) : 0.0;
        require(std::isfinite(mass) && (mass > 0.0 || volume == 0.0),
                tr("%1 requires positive point mass density.").arg(group.getName()));
        for (uint i = 0; i < group.size(); ++i)
        {
            const uint position = group.get(i);
            require(position < assigned.size() && !assigned[position],
                    tr("Each antenna point must belong to exactly one point group."));
            const auto &element = model.getElement(position);
            require(element.getType() == R_ELEMENT_POINT && element.size() == 1
                    && element.getNodeId(0) < model.getNNodes(), tr("The antenna has an invalid point element."));
            const uint node = model.getNodePhysicalId(element.getNodeId(0));
            if (group.getNBoundaryConditions())
            {
                require(!elbowFound && node == clampNode && group.size() == 1 && group.getNBoundaryConditions() == 2
                        && fixed(group, R_BOUNDARY_CONDITION_DISPLACEMENT,
                                 {R_VARIABLE_DISPLACEMENT_X, R_VARIABLE_DISPLACEMENT_Y, R_VARIABLE_DISPLACEMENT_Z})
                        && fixed(group, R_BOUNDARY_CONDITION_ROTATION,
                                 {R_VARIABLE_ROTATION_X, R_VARIABLE_ROTATION_Y, R_VARIABLE_ROTATION_Z}),
                        tr("The antenna requires exactly six fixed components at the N6648 elbow."));
                elbowFound = true;
            }
            nodalMass[node - 1] += mass;
            require(std::isfinite(nodalMass[node - 1]), tr("The antenna has a non-finite total point mass at a node."));
            assigned[position] = true;
        }
    }
    require(elbowFound, tr("The antenna is missing the fixed N6648 elbow."));
    for (const bool isAssigned : assigned)
        require(isAssigned, tr("The native model contains unassigned elements."));

    const auto &cableSetup = model.getProblemSetup().getStructuralCableSetup();
    cableSetup.validate(model);
    std::vector<double> cableForce(memberCount, std::numeric_limits<double>::quiet_NaN());
    for (const auto &cable : cableSetup.members)
    {
        const uint id = model.getElementPhysicalId(cable.elementId);
        require(id >= 1 && id <= memberCount && !isBeam(members[id - 1].group),
                tr("A cable preload references an unsupported antenna member."));
        // An explicit initial tension is authoritative for this working point.
        // Reject a conflicting free-length edit instead of ignoring it.
        const auto &member = members[id - 1];
        const auto &first = *nodes[member.first - 1];
        const auto &second = *nodes[member.second - 1];
        const double length = std::hypot(first.getX() - second.getX(), first.getY() - second.getY(),
                                         first.getZ() - second.getZ());
        require(std::abs(cable.referenceLength - length) <= 1e-12 * length,
                tr("A cable has an independent rest length. Antenna control expects the archived chord with explicit initial tension."));
        cableForce[id - 1] = cable.initialTension;
    }

    QJsonArray beamIds, cableIds, beamConn, cableConn, beamGroups, cableGroups, beams, cables;
    QJsonArray beamE, beamG, beamA, beamI, beamJ, beamRho, cableE, cableA, cableRho, cablePreload;
    const auto beamPreload = reference.value("beam_N0").toArray();
    for (int i = 0; i < memberCount; ++i)
    {
        const auto &member = members[i];
        const auto &section = sections[member.group];
        const auto &group = groupNames[member.group];
        const QJsonArray indices{member.first - 1, member.second - 1};
        const QJsonArray display{i + 1, member.first, member.second, group};
        if (isBeam(member.group))
        {
            const double axialForce = beamPreload.at(beamIds.size()).toDouble(std::numeric_limits<double>::quiet_NaN());
            require(std::isfinite(axialForce), tr("The antenna beam preload data is invalid."));
            beams.append(display);
            beamConn.append(indices);
            beamIds.append(i + 1);
            beamGroups.append(group);
            beamE.append(section.young);
            beamG.append(section.shear);
            beamA.append(section.area);
            beamI.append(section.inertia);
            beamJ.append(section.torsion);
            beamRho.append(section.density);
        }
        else
        {
            require(std::isfinite(cableForce[i]), tr("An antenna cable is missing its explicit initial tension."));
            cables.append(display);
            cableConn.append(indices);
            cableIds.append(i + 1);
            cableGroups.append(group);
            cableE.append(section.young);
            cableA.append(section.area);
            cableRho.append(section.density);
            cablePreload.append(cableForce[i]);
        }
    }

    QJsonArray mass;
    for (const double value : nodalMass)
        mass.append(value);

    Binding binding;
    binding.name = model.getName();
    const auto candidates = reference.value("gauge_beam_ids").toArray();
    const auto gaugeLengths = reference.value("gauge_lengths").toArray();
    QJsonObject displayLengths;
    for (qsizetype row = 0; row < candidates.size(); ++row)
    {
        const int id = candidates.at(row).toInt();
        require(id >= 1 && id <= memberCount && members[id - 1].group == 0
                && positive(gaugeLengths.at(row).toDouble()), tr("The antenna strain gauge reference is invalid."));
        displayLengths.insert(QString::number(id), gaugeLengths.at(row));
    }
    require(displayLengths.size() == candidates.size(), tr("The antenna strain gauge reference has duplicate physical IDs."));
    binding.geometry = {{"schema", "range.coursework-antenna-geometry/v1"}, {"units", "m"},
                        {"nodes", coordinates}, {"beams", beams}, {"cables", cables},
                        {"selectable_beam_ids", candidates}, {"gauge_lengths_m", displayLengths},
                        {"hammer_node_id", hammerNode}, {"fixed_node_id", clampNode},
                        {"external_node_ids", QJsonArray{6646, 6647, 6648}}};
    binding.mechanics = {{"schema", QLatin1String(mechanicsSchema)}, {"coords", coordinates},
                         {"beam_conn", beamConn}, {"beam_ids", beamIds}, {"beam_groups", beamGroups},
                         {"beam_E", beamE}, {"beam_G", beamG}, {"beam_A", beamA}, {"beam_Iy", beamI},
                         {"beam_Iz", beamI}, {"beam_J", beamJ}, {"beam_rho", beamRho}, {"beam_N0", beamPreload},
                         {"cable_conn", cableConn}, {"cable_ids", cableIds}, {"cable_groups", cableGroups},
                         {"cable_E", cableE}, {"cable_A", cableA}, {"cable_rho", cableRho}, {"cable_T0", cablePreload},
                         {"point_mass", mass}, {"fixed_nodes", QJsonArray{clampNode - 1}},
                         {"hammer_node", hammerNode - 1}, {"hammer_direction", QJsonArray{0, 0, 1}},
                         {"front_nodes", reference.value("front_nodes")}, {"front_weights", reference.value("front_weights")},
                         {"front_normals", reference.value("front_normals")}, {"selectable_beam_ids", candidates},
                         {"gauge_beam_ids", candidates}, {"gauge_lengths", gaugeLengths}};
    binding.fingerprint = sha256(QJsonDocument(binding.mechanics).toJson(QJsonDocument::Compact));
    return binding;
}
}

Binding bind(const RModel &model)
{
    Binding failed;
    failed.name = model.getName();
    try
    {
        return compile(model);
    }
    catch (const RError &failure)
    {
        failed.error = failure.getMessage();
    }
    catch (const std::exception &failure)
    {
        failed.error = QString::fromUtf8(failure.what());
    }
    return failed;
}
}
