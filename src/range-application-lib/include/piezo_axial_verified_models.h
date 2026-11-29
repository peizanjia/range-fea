#ifndef PIEZO_AXIAL_VERIFIED_MODELS_H
#define PIEZO_AXIAL_VERIFIED_MODELS_H

#include "piezo_axial_trace_verifier.h"
#include "rnative_result_broker.h"
#include <rml_model.h>
#include <rstructural_piezo_axial_restart_codec.h>
#include <exception>

namespace PiezoAxialTraceVerifier
{
// This entry point consumes the unmodified DTO returned by readVerifiedModels.
// Explicit damping is the bridge callbacks' authoritativeFullC, in full XYZ
// row-major order. Without it, only identity-matched adapter or zero damping
// is usable. No backend process is started here.
inline Result verifyVerifiedModels(const RNativeResultBroker::VerifiedModelsResult &records,
                                   const std::optional<Vector> &authoritativeFullDamping = std::nullopt)
{
    constexpr int maxRecords = 512;
    constexpr size_t maxDofs = 128, maxMembers = 512;
    if (!records.valid || records.manifestSha256.size() != 64 || records.records.isEmpty())
        return {Status::NotComputed, "Missing verified native result frames"};
    if (records.records.size() > maxRecords)
        return {Status::NotComputed, "Axial verification exceeds the frame limit"};
    for (qsizetype i = 0; i < records.records.size(); ++i)
    {
        const auto &r = records.records.at(i);
        if (r.recordNo != i+1 || r.originKind != "produced" || !r.model)
            return {Status::NotComputed, "Requires contiguous produced frames starting at step one"};
        if (!r.model->getProblemSetup().getStructuralPiezoAxialSetup().enabled ||
            r.model->getNNodes() > maxDofs/3 || r.model->getNElements() > maxMembers)
            return {Status::NotComputed, "Unsupported axial frame or model size"};
    }

    try
    {
        const auto &first = *records.records.front().model;
        const auto &firstProblem = first.getProblemSetup();
        const auto &firstRestart = firstProblem.getStructuralPiezoAxialRestart();
        if (!firstRestart.available || firstRestart.runtimeState.isEmpty())
            return {Status::NotComputed, "Missing accepted axial restart state"};
        const auto firstState = RStructuralPiezoAxialRestartCodec::decode(firstRestart.runtimeState);
        if (firstState.targetSteps != uint(records.records.size()))
            return {Status::NotComputed, "Requires every produced frame through the target step"};
        const auto source = firstProblem.getStructuralPiezoAxialSetup().computeSourceFingerprint(first);
        if (source.isEmpty() || source != firstState.sourceFingerprint ||
            firstState.configurationIdentity.size() != 32 || firstState.physical.systemIdentity.size() != 32)
            return {Status::Failed, "Axial source or runtime identity mismatch"};

        // Compile the frozen definition with the legacy restart gate disabled.
        // The accepted axial restart remains the sole state authority.
        firstRestart.validate();
        RModel definition(first);
        definition.getProblemSetup().setRestart(false);
        const RStructuralTrussDynamicsModelAdapter adapter(definition);
        auto system = adapter.system();
        const size_t n = system.prescribedMask.size();
        if (n > maxDofs || system.members.size() > maxMembers)
            return {Status::NotComputed, "Axial verification exceeds the operator limits"};
        if (authoritativeFullDamping)
        {
            if (!authoritativeFullDamping->empty() && authoritativeFullDamping->size() != n*n)
                return {Status::Failed, "Invalid supplied full damping dimensions"};
            system.physicalDamping = *authoritativeFullDamping;
        }
        const auto matchesSystem = [&]{
            return RStructuralTrussDynamics(system).systemIdentity() == firstState.physical.systemIdentity;
        };
        if (!matchesSystem())
        {
            if (authoritativeFullDamping)
                return {Status::Failed, "Supplied damping does not match accepted system identity"};
            system.physicalDamping.assign(n*n, 0);
            if (!matchesSystem())
            {
                system.physicalDamping.clear();
                if (!matchesSystem())
                    return {Status::NotComputed, "Requires identity-matched authoritative full damping"};
            }
        }

        const auto array = [](const Vector &values){
            QJsonArray out;
            for (double x : values) out.append(x);
            return out;
        };
        QJsonArray xyz, free, members;
        for (const auto &node : system.referenceNodes)
            for (double x : node) xyz.append(x);
        for (size_t d = 0; d < n; ++d)
            if (!system.prescribedMask[d]) free.append(int(d));
        const auto &initial = adapter.initialCompleteInputs().memberInputs;
        for (size_t i = 0; i < system.members.size(); ++i)
        {
            const auto &m = system.members[i];
            QJsonObject entry{{"node1", int(m.node1)}, {"node2", int(m.node2)}};
            if (const auto *p = std::get_if<RStructuralTrussPiezoLaw>(&m.law))
            {
                QString boundary;
                if (std::holds_alternative<RStructuralTrussVoltage>(initial.at(i))) boundary = "voltage";
                if (std::holds_alternative<RStructuralTrussCharge>(initial.at(i))) boundary = "charge";
                entry.insert("boundary", boundary);
                entry.insert("length0", p->referenceLength);
                entry.insert("k", p->axialStiffness);
                entry.insert("g", p->coupling);
                entry.insert("ce", p->capacitance);
            }
            else if (const auto *p = std::get_if<RStructuralTrussPassiveLaw>(&m.law))
            {
                entry.insert("boundary", "passive");
                entry.insert("length0", p->referenceLength);
                entry.insert("k", p->axialRigidity/p->referenceLength);
                entry.insert("g", 0);
                entry.insert("ce", 0);
            }
            else return {Status::NotComputed, "Unsupported axial member law"};
            members.append(entry);
        }
        const QJsonObject package{
            {"schema", "range.piezo-axial-member-operators/v1"}, {"referenceXYZ", xyz},
            {"nodalMass", array(system.nodalLumpedMass)}, {"freeDofs", free},
            {"damping", array(system.physicalDamping)}, {"members", members},
            {"manifestSha256", records.manifestSha256}, {"sourceFingerprint", source},
            {"systemIdentity", QString::fromLatin1(firstState.physical.systemIdentity.toHex())},
            {"configurationIdentity", QString::fromLatin1(firstState.configurationIdentity.toHex())}
        };

        const auto &maps = adapter.maps();
        std::vector<size_t> actuatorMembers;
        const auto &ports = adapter.piezoReadoutSetup().ports;
        for (const auto &id : maps.orderedPortIds)
        {
            const auto port = std::find_if(ports.begin(), ports.end(), [&](const auto &p){return p.portId == id;});
            if (port == ports.end()) return {Status::Failed, "Missing source port"};
            if (port->role != RStructuralPiezoPortRole::Sensor)
                actuatorMembers.push_back(maps.memberByPortId.at(id));
        }
        std::vector<Sample> samples;
        samples.reserve(size_t(records.records.size()));
        double previousTime = firstState.initialTime;
        for (const auto &r : records.records)
        {
            const auto &setup = r.model->getProblemSetup();
            const auto &restart = setup.getStructuralPiezoAxialRestart();
            if (!restart.available)
                return {Status::NotComputed, "Missing accepted axial restart state"};
            const auto state = r.recordNo == 1 ? firstState : RStructuralPiezoAxialRestartCodec::decode(restart.runtimeState);
            const auto &physical = state.physical;
            if (restart.sourceFingerprint != source || state.sourceFingerprint != source ||
                state.configurationIdentity != firstState.configurationIdentity ||
                physical.systemIdentity != firstState.physical.systemIdentity ||
                state.completedFE != uint(r.recordNo) || state.targetSteps != firstState.targetSteps ||
                state.initialTime != firstState.initialTime || state.dt != firstState.dt ||
                !(state.dt > 0) || !std::isfinite(physical.time) || !(physical.time > previousTime) ||
                physical.time != state.initialTime + double(r.recordNo)*state.dt ||
                physical.time != r.timeS)
                return {Status::Failed, "Accepted frame identity or clock mismatch"};
            previousTime = physical.time;
            const auto &inputs = physical.appliedInputs.memberInputs;
            if (inputs.size() != initial.size() || state.lastApplied.size() != actuatorMembers.size())
                return {Status::NotComputed, "Missing complete held inputs"};
            Sample sample{physical.displacements, physical.velocities, physical.accelerations,
                          physical.appliedInputs.externalForces, Vector(inputs.size()),
                          Vector(inputs.size()), Vector(inputs.size()), physical.storedEnergy,
                          physical.kineticEnergy, physical.time};
            for (size_t i = 0; i < inputs.size(); ++i)
            {
                if (inputs[i].index() != initial[i].index())
                    return {Status::Failed, "Accepted member input changed boundary type"};
                if (const auto *v = std::get_if<RStructuralTrussVoltage>(&inputs[i])) sample.held[i] = v->value;
                if (const auto *q = std::get_if<RStructuralTrussCharge>(&inputs[i])) sample.held[i] = q->value;
            }
            for (size_t i = 0; i < actuatorMembers.size(); ++i)
                if (sample.held[actuatorMembers[i]] != state.lastApplied[i])
                    return {Status::Failed, "Accepted actuator voltage differs from physical held input"};
            std::vector<bool> observed(inputs.size());
            for (const auto &reading : state.readouts)
            {
                const auto member = maps.memberByPortId.find(reading.portId);
                if (member == maps.memberByPortId.end() || observed.at(member->second))
                    return {Status::Failed, "Unknown or duplicate electrical observation"};
                observed[member->second] = true;
                sample.voltage[member->second] = reading.voltage;
                sample.charge[member->second] = reading.charge;
            }
            for (size_t i = 0; i < inputs.size(); ++i)
                if (std::holds_alternative<RStructuralTrussPiezoLaw>(system.members[i].law) && !observed[i])
                    return {Status::NotComputed, "Missing accepted member voltage and charge"};
            samples.push_back(std::move(sample));
        }
        const auto &reference = firstState.initialPhysicalReference;
        const auto &inputs = reference.appliedInputs.memberInputs;
        std::optional<Sample> initialSample;
        if (reference.time == firstState.initialTime && reference.systemIdentity == firstState.physical.systemIdentity
            && inputs.size() == initial.size())
        {
            Sample endpoint{reference.displacements, reference.velocities, reference.accelerations,
                reference.appliedInputs.externalForces, Vector(inputs.size()), {}, {},
                reference.storedEnergy, reference.kineticEnergy, reference.time};
            bool matching = true;
            for (size_t i = 0; i < inputs.size(); ++i)
            {
                matching &= inputs[i].index() == initial[i].index();
                if (const auto *voltage = std::get_if<RStructuralTrussVoltage>(&inputs[i]))
                    endpoint.held[i] = voltage->value;
                if (const auto *charge = std::get_if<RStructuralTrussCharge>(&inputs[i]))
                    endpoint.held[i] = charge->value;
            }
            if (matching) initialSample = std::move(endpoint);
        }
        return verify(package, digest(package), samples, initialSample ? &*initialSample : nullptr);
    }
    catch (const std::exception &)
    {
        return {Status::Failed, "Could not decode or reconstruct verified axial frames"};
    }
}

inline QJsonObject reportJson(const Result &report, int acceptedRecords)
{
    const auto verdict = report.status == Status::Passed ? "passed"
                       : report.status == Status::Failed ? "failed" : "not_computed";
    QJsonObject verification{{"schema", "range.native-piezo-verification/v1"},
        {"method", Result::method}, {"verdict", verdict}, {"reason", report.reason},
        {"persistedFrameCount", acceptedRecords}, {"samplesChecked", double(report.samplesChecked)},
        {"operatorSha256", QString::fromLatin1(report.operatorSha256.toHex())},
        {"referenceIntegrationComputed", report.referenceComparison.has_value()},
        {"cumulativeEnergyBalanceComputed", report.energyBalance.has_value()}};
    if (const auto &energy = report.energyBalance)
        verification.insert("energyBalance", QJsonObject{{"method", EnergyBalance::method},
            {"initialEnergyJ", energy->initialEnergyJ}, {"finalEnergyJ", energy->finalEnergyJ},
            {"mechanicalWorkJ", energy->mechanicalWorkJ}, {"electricalJumpWorkJ", energy->electricalJumpWorkJ},
            {"electricalHeldWorkJ", energy->electricalHeldWorkJ}, {"dampingDissipationJ", energy->dampingDissipationJ},
            {"finalResidualJ", energy->finalResidualJ}, {"peakAbsoluteResidualJ", energy->peakAbsoluteResidualJ}});
    else verification.insert("energyBalanceUnavailableReason", report.energyBalanceReason);
    if (const auto &reference = report.referenceComparison)
        verification.insert("referenceComparison", QJsonObject{{"method", ReferenceComparison::method},
            {"coarseSubsteps", ReferenceComparison::coarseSubsteps}, {"fineSubsteps", ReferenceComparison::fineSubsteps},
            {"peakDisplacementErrorM", reference->peakDisplacementErrorM},
            {"peakVelocityErrorMPerS", reference->peakVelocityErrorMPerS},
            {"peakDisplacementRefinementM", reference->peakDisplacementRefinementM},
            {"peakVelocityRefinementMPerS", reference->peakVelocityRefinementMPerS}});
    else verification.insert("referenceUnavailableReason", report.referenceComparisonReason);
    if (report.samplesChecked > 0)
    {
        verification.insert("endpointResiduals", QJsonObject{
            {"forceN", report.forceResidualN}, {"voltageV", report.voltageResidualV},
            {"chargeC", report.chargeResidualC}, {"storedEnergyJ", report.storedEnergyResidualJ},
            {"kineticEnergyJ", report.kineticEnergyResidualJ}});
    }
    return verification;
}

}

#endif
