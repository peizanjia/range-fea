#ifndef PIEZO_AXIAL_TRACE_VERIFIER_H
#define PIEZO_AXIAL_TRACE_VERIFIER_H

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <vector>

// Independently reassembles endpoint physics from frozen effective member
// laws. Does not certify material reduction, trajectory convergence or provenance.
namespace PiezoAxialTraceVerifier
{
using Vector = std::vector<double>;
using Real = long double;
enum class Status { NotComputed, Failed, Passed };
struct Sample
{
    Vector displacement, velocity, acceleration, totalForce; // Full node XYZ order.
    Vector held, voltage, charge; // Member order. Passive entries are zero.
    std::optional<double> storedEnergy, kineticEnergy;
    double time = 0;
};
struct EnergyBalance
{
    static constexpr const char *method = "endpoint-trapezoid-force-midpoint-velocity-damping-electrical-switch-work";
    double initialEnergyJ = 0, finalEnergyJ = 0;
    double mechanicalWorkJ = 0, electricalJumpWorkJ = 0, electricalHeldWorkJ = 0;
    double dampingDissipationJ = 0, finalResidualJ = 0, peakAbsoluteResidualJ = 0;
};
struct ReferenceComparison
{
    static constexpr const char *method = "nonlinear-rk4-held-member-input-linear-accepted-endpoint-force";
    static constexpr int coarseSubsteps = 8, fineSubsteps = 16;
    double peakDisplacementErrorM = 0, peakVelocityErrorMPerS = 0;
    double peakDisplacementRefinementM = 0, peakVelocityRefinementMPerS = 0;
};
struct Result
{
    Status status = Status::NotComputed;
    QString reason;
    static constexpr const char *method = "independent-member-reassembly";
    double forceResidualN = 0, voltageResidualV = 0, chargeResidualC = 0;
    double storedEnergyResidualJ = 0, kineticEnergyResidualJ = 0;
    QByteArray operatorSha256{}; // Raw digest of the package used for the computation.
    size_t samplesChecked = 0;
    std::optional<EnergyBalance> energyBalance;
    std::optional<ReferenceComparison> referenceComparison;
    QString energyBalanceReason = "Missing verified initial state and interval data";
    QString referenceComparisonReason = "Missing verified initial state and interval data";
};

inline QByteArray digest(const QJsonObject &package)
{
    return QCryptographicHash::hash(QJsonDocument(package).toJson(QJsonDocument::Compact),
                                    QCryptographicHash::Sha256);
}

namespace Detail
{
struct Member
{
    size_t a, b;
    double length, k, g, ce;
    QString boundary;
};
inline bool numbers(const QJsonArray &json, Vector &out)
{
    for (const auto &value : json)
    {
        if (!value.isDouble() || !std::isfinite(value.toDouble())) return false;
        out.push_back(value.toDouble());
    }
    return true;
}
inline bool index(const QJsonValue &value, size_t count)
{
    const auto i = value.toDouble(-1);
    return i >= 0 && i < double(count) && std::floor(i) == i;
}
inline bool finite(const Vector &v, size_t n)
{
    return v.size() == n && std::all_of(v.begin(), v.end(), [](double x){return std::isfinite(x);});
}
inline bool close(Real actual, Real expected, Real scale, Real absolute)
{
    return std::isfinite(actual) && std::isfinite(expected) && std::isfinite(scale) &&
           std::abs(actual - expected) <= absolute + 1e-8L * scale;
}
struct Assembly
{
    std::vector<Real> internal, voltage, charge, coupledExtension;
    Real stored = 0;
};
template<typename Position>
inline bool assemble(const Vector &xyz, const std::vector<Member> &members,
                     const Position &q, const Vector &held, Assembly &out)
{
    out = {std::vector<Real>(xyz.size()), std::vector<Real>(members.size()),
           std::vector<Real>(members.size()), std::vector<Real>(members.size())};
    for (size_t i = 0; i < members.size(); ++i)
    {
        const auto &m = members[i];
        std::array<double, 3> reference{};
        std::array<Real, 3> chord{};
        Real length = 0, difference = 0;
        for (size_t j = 0; j < 3; ++j)
        {
            const size_t a = 3*m.a+j, b = 3*m.b+j;
            const Real c = reference[j] = xyz[b] - xyz[a];
            const Real u = Real(q[b]) - q[a];
            chord[j] = c + u;
            length = std::hypot(length, chord[j]);
            difference += u * (2*c + u);
        }
        const Real referenceLength = std::hypot(reference[0], reference[1], reference[2]);
        if (!(length > 0) || !(referenceLength > 0) || !std::isfinite(length) || !std::isfinite(referenceLength))
            return false;
        // Recover small extension changes without subtracting two deformed lengths.
        const Real change = difference / (length + referenceLength);
        const Real extension = std::abs(change) <= 0.25L * referenceLength
            ? (referenceLength - m.length) + change : length - m.length;
        Real voltage = 0, charge = 0;
        if (m.boundary == "voltage")
        {
            voltage = held[i];
            charge = m.ce * voltage - m.g * extension;
        }
        else if (m.boundary == "charge")
        {
            charge = held[i];
            voltage = (charge + m.g * extension) / m.ce;
        }
        out.voltage[i] = voltage;
        out.charge[i] = charge;
        out.coupledExtension[i] = m.g * extension;
        const Real axial = m.k * extension + m.g * voltage;
        out.stored += 0.5L * (m.k * extension * extension + m.ce * voltage * voltage);
        for (size_t j = 0; j < 3; ++j)
        {
            const Real component = axial * (chord[j] / length);
            out.internal[3*m.a+j] -= component;
            out.internal[3*m.b+j] += component;
        }
    }
    return true;
}

template<typename Velocity>
inline Real viscousForce(const Vector &damping, const Velocity &v, size_t d)
{
    Real force = 0;
    if (!damping.empty())
        for (size_t j = 0; j < v.size(); ++j) force += Real(damping[d*v.size()+j]) * v[j];
    return force;
}
struct Motion
{
    std::vector<Real> q, v;
};
inline Motion offset(const Motion &x, const Motion &dx, Real h)
{
    Motion out = x;
    for (size_t d = 0; d < x.q.size(); ++d)
    {
        out.q[d] += h * dx.q[d];
        out.v[d] += h * dx.v[d];
    }
    return out;
}

inline void diagnose(Result &result, const Vector &xyz, const Vector &mass, const Vector &damping,
                     const std::vector<bool> &isFree, const std::vector<Member> &members,
                     const Sample &initial, const std::vector<Sample> &samples)
{
    const size_t n = xyz.size();
    const auto supported = [&](const Sample &s) {
        if (!std::isfinite(s.time) || !finite(s.displacement, n) || !finite(s.velocity, n) ||
            !finite(s.totalForce, n) || !finite(s.held, members.size()))
            return false;
        for (size_t d = 0; d < n; ++d)
            if (!isFree[d] && (s.displacement[d] != initial.displacement[d] || s.velocity[d] != 0))
                return false;
        for (size_t i = 0; i < members.size(); ++i)
            if (members[i].boundary == "charge" && s.held[i] != initial.held[i])
                return false;
        return true;
    };
    result.energyBalanceReason = result.referenceComparisonReason =
        "Requires complete finite interval data, fixed supports and constant prescribed charge";
    if (!supported(initial)) return;
    const auto energy = [&](const Sample &s, const Assembly &assembly) {
        Real total = assembly.stored;
        for (size_t d = 0; d < n; ++d)
            total += 0.5L * mass[d/3] * s.velocity[d] * s.velocity[d];
        return total;
    };

    Assembly previous;
    if (!assemble(xyz, members, initial.displacement, initial.held, previous)) return;
    const Real initialEnergy = energy(initial, previous);
    Real finalEnergy = initialEnergy, mechanical = 0, jump = 0, held = 0, dissipation = 0;
    Real residual = 0, peakResidual = 0;
    const Sample *left = &initial;
    for (const auto &right : samples)
    {
        if (!supported(right) || !(right.time > left->time)) return;
        Assembly current;
        if (!assemble(xyz, members, right.displacement, right.held, current)) return;
        finalEnergy = energy(right, current);
        const Real h = Real(right.time) - left->time;
        std::vector<Real> meanVelocity(n);
        for (size_t d = 0; d < n; ++d)
        {
            meanVelocity[d] = 0.5L * (Real(left->velocity[d]) + right.velocity[d]);
            if (isFree[d])
                mechanical += 0.5L * (Real(left->totalForce[d]) + right.totalForce[d]) *
                              (Real(right.displacement[d]) - left->displacement[d]);
        }
        for (size_t d = 0; d < n; ++d)
            dissipation += h * meanVelocity[d] * viscousForce(damping, meanVelocity, d);
        for (size_t i = 0; i < members.size(); ++i)
        {
            if (members[i].boundary != "voltage") continue;
            const Real v0 = left->held[i], v1 = right.held[i];
            // At fixed displacement dQ = Ce dV. During the hold dQ = -g d(extension).
            jump += 0.5L * members[i].ce * (v1 - v0) * (v1 + v0);
            held += v1 * (previous.coupledExtension[i] - current.coupledExtension[i]);
        }
        residual = (finalEnergy - initialEnergy) - mechanical - jump - held + dissipation;
        peakResidual = std::max(peakResidual, std::abs(residual));
        previous = std::move(current);
        left = &right;
    }
    const Vector balance{double(initialEnergy), double(finalEnergy), double(mechanical), double(jump),
                         double(held), double(dissipation), double(residual), double(peakResidual)};
    if (finite(balance, 8))
    {
        result.energyBalance = EnergyBalance{balance[0], balance[1], balance[2], balance[3],
                                             balance[4], balance[5], balance[6], balance[7]};
        result.energyBalanceReason.clear();
    }
    else result.energyBalanceReason = "Energy balance overflow";

    const auto advance = [&](Motion &x, const Sample &a, const Sample &b, int divisions) {
        const auto derivative = [&](const Motion &stage, Real fraction, Motion &slope) {
            Assembly assembly;
            if (!assemble(xyz, members, stage.q, b.held, assembly)) return false;
            slope = {std::vector<Real>(n), std::vector<Real>(n)};
            for (size_t d = 0; d < n; ++d)
            {
                if (!isFree[d]) continue;
                const Real force = (1 - fraction)*a.totalForce[d] + fraction*b.totalForce[d];
                slope.q[d] = stage.v[d];
                slope.v[d] = (force - assembly.internal[d] - viscousForce(damping, stage.v, d)) / mass[d/3];
                if (!std::isfinite(slope.q[d]) || !std::isfinite(slope.v[d])) return false;
            }
            return true;
        };
        const Real h = (Real(b.time) - a.time) / divisions;
        for (int step = 0; step < divisions; ++step)
        {
            Motion k1, k2, k3, k4;
            if (!derivative(x, Real(step)/divisions, k1) ||
                !derivative(offset(x, k1, h/2), (step + 0.5L)/divisions, k2) ||
                !derivative(offset(x, k2, h/2), (step + 0.5L)/divisions, k3) ||
                !derivative(offset(x, k3, h), Real(step + 1)/divisions, k4))
                return false;
            for (size_t d = 0; d < n; ++d)
            {
                x.q[d] += h * (k1.q[d] + 2*k2.q[d] + 2*k3.q[d] + k4.q[d])/6;
                x.v[d] += h * (k1.v[d] + 2*k2.v[d] + 2*k3.v[d] + k4.v[d])/6;
                if (!std::isfinite(x.q[d]) || !std::isfinite(x.v[d])) return false;
            }
        }
        return true;
    };
    Motion fine{{initial.displacement.begin(), initial.displacement.end()},
                {initial.velocity.begin(), initial.velocity.end()}};
    Motion coarse = fine;
    ReferenceComparison comparison;
    left = &initial;
    result.referenceComparisonReason = "RK4 overflow or degenerate stage chord";
    for (const auto &right : samples)
    {
        if (!advance(coarse, *left, right, comparison.coarseSubsteps) ||
            !advance(fine, *left, right, comparison.fineSubsteps))
            return;
        for (size_t d = 0; d < n; ++d)
        {
            comparison.peakDisplacementErrorM = std::max(comparison.peakDisplacementErrorM,
                double(std::abs(fine.q[d] - right.displacement[d])));
            comparison.peakVelocityErrorMPerS = std::max(comparison.peakVelocityErrorMPerS,
                double(std::abs(fine.v[d] - right.velocity[d])));
            comparison.peakDisplacementRefinementM = std::max(comparison.peakDisplacementRefinementM,
                double(std::abs(fine.q[d] - coarse.q[d])));
            comparison.peakVelocityRefinementMPerS = std::max(comparison.peakVelocityRefinementMPerS,
                double(std::abs(fine.v[d] - coarse.v[d])));
        }
        left = &right;
    }
    if (!finite({comparison.peakDisplacementErrorM, comparison.peakVelocityErrorMPerS,
                 comparison.peakDisplacementRefinementM, comparison.peakVelocityRefinementMPerS}, 4))
        return;
    result.referenceComparison = comparison;
    result.referenceComparisonReason.clear();
}

}

// Package schema "range.piezo-axial-member-operators/v1":
// referenceXYZ flat 3N; nodalMass N; freeDofs array of unique XYZ indices;
// damping flat (3N)^2 row-major or [] for zero; members array with zero-based
// node1/node2, length0, k, g, ce and boundary ("passive", "voltage", "charge").
// Passive members have g=ce=0. All quantities are SI.
// expectedSha256 is raw 32 bytes obtained from the caller's verified context.
// The caller supplies only identity-verified accepted samples from that same context.
// A verified prefix is allowed. An empty prefix or missing data is NotComputed.
inline Result verify(const QJsonObject &package, const QByteArray &expectedSha256,
                     const std::vector<Sample> &samples, const Sample *initial = nullptr)
{
    using namespace Detail;
    if (package.isEmpty() || expectedSha256.isEmpty() || samples.empty())
        return {Status::NotComputed, "Missing operator package, digest or accepted samples"};
    if (expectedSha256.size() != 32 || digest(package) != expectedSha256)
        return {Status::Failed, "Operator package digest mismatch"};
    if (package.value("schema").toString() != "range.piezo-axial-member-operators/v1")
        return {Status::NotComputed, "Unsupported member operator schema"};

    Vector xyz, mass, damping;
    const auto free = package.value("freeDofs");
    const auto membersJson = package.value("members");
    for (const char *key : {"referenceXYZ", "nodalMass", "freeDofs", "damping", "members"})
        if (!package.value(key).isArray())
            return {Status::NotComputed, "Missing operator array"};
    if (!numbers(package.value("referenceXYZ").toArray(), xyz) ||
        !numbers(package.value("nodalMass").toArray(), mass) ||
        !numbers(package.value("damping").toArray(), damping) ||
        mass.empty() || xyz.size() != 3 * mass.size() ||
        (!damping.empty() && (damping.size() / xyz.size() != xyz.size() ||
                             damping.size() % xyz.size() != 0)) ||
        std::any_of(mass.begin(), mass.end(), [](double x){return x < 0;}))
        return {Status::Failed, "Invalid geometry, mass or damping"};
    const size_t n = xyz.size();
    std::vector<bool> isFree(n);
    for (const auto &value : free.toArray())
    {
        if (!index(value, n)) return {Status::Failed, "Invalid free DOF"};
        const auto d = size_t(value.toDouble());
        if (isFree[d] || mass[d/3] <= 0) return {Status::Failed, "Invalid free DOF mass or duplicate"};
        isFree[d] = true;
    }
    std::vector<Member> members;
    for (const auto &value : membersJson.toArray())
    {
        const auto m = value.toObject();
        const auto a = m.value("node1"), b = m.value("node2");
        if (!index(a, mass.size()) || !index(b, mass.size()) || a == b)
            return {Status::Failed, "Invalid member endpoints"};
        for (const char *key : {"length0", "k", "g", "ce"})
            if (!m.value(key).isDouble() || !std::isfinite(m.value(key).toDouble()))
                return {Status::NotComputed, "Missing finite member coefficient"};
        Member member{size_t(a.toDouble()), size_t(b.toDouble()), m.value("length0").toDouble(),
                      m.value("k").toDouble(), m.value("g").toDouble(), m.value("ce").toDouble(),
                      m.value("boundary").toString()};
        const bool passive = member.boundary == "passive";
        if (!passive && member.boundary != "voltage" && member.boundary != "charge")
            return {Status::NotComputed, "Unsupported member boundary"};
        if (member.length <= 0 || member.k <= 0 ||
            (passive ? (member.g != 0 || member.ce != 0) : member.ce <= 0))
            return {Status::Failed, "Invalid member coefficients"};
        members.push_back(member);
    }
    if (free.toArray().isEmpty() || std::none_of(members.begin(), members.end(),
        [](const Member &m){return m.boundary != "passive";}))
        return {Status::NotComputed, "Requires free DOFs and piezo members"};

    Result result{Status::Passed, {}};
    result.operatorSha256 = expectedSha256;
    bool pass = true;
    for (const auto &s : samples)
    {
        for (const auto *v : {&s.displacement, &s.velocity, &s.acceleration, &s.totalForce})
            if (!finite(*v, n)) return {Status::NotComputed, "Missing complete finite endpoint state"};
        for (const auto *v : {&s.held, &s.voltage, &s.charge})
            if (!finite(*v, members.size())) return {Status::NotComputed, "Missing complete finite member observations"};
        if (!s.storedEnergy || !s.kineticEnergy ||
            !std::isfinite(*s.storedEnergy) || !std::isfinite(*s.kineticEnergy))
            return {Status::NotComputed, "Missing finite endpoint energy"};

        Assembly assembly;
        if (!assemble(xyz, members, s.displacement, s.held, assembly))
            return {Status::Failed, "Degenerate member chord"};
        const auto &internal = assembly.internal;
        const Real stored = assembly.stored;
        Real kinetic = 0;
        for (size_t i = 0; i < members.size(); ++i)
        {
            const Real voltage = assembly.voltage[i], charge = assembly.charge[i];
            const Real voltageScale = std::max(std::abs(voltage), std::abs(Real(s.voltage[i])));
            const Real chargeScale = std::max({std::abs(charge), std::abs(Real(s.charge[i])),
                                               std::abs(members[i].ce * voltage),
                                               std::abs(assembly.coupledExtension[i])});
            pass &= close(s.voltage[i], voltage, voltageScale, 1e-10L);
            pass &= close(s.charge[i], charge, chargeScale, 1e-18L);
            result.voltageResidualV = std::max(result.voltageResidualV, double(std::abs(s.voltage[i]-voltage)));
            result.chargeResidualC = std::max(result.chargeResidualC, double(std::abs(s.charge[i]-charge)));
        }

        Real residual = 0, inertialNorm = 0, dampingNorm = 0, internalNorm = 0, externalNorm = 0;
        for (size_t d = 0; d < n; ++d)
        {
            kinetic += 0.5L * mass[d/3] * s.velocity[d] * s.velocity[d];
            if (!isFree[d]) continue;
            const Real inertia = Real(mass[d/3]) * s.acceleration[d];
            const Real viscous = viscousForce(damping, s.velocity, d);
            residual = std::hypot(residual, inertia + viscous + internal[d] - s.totalForce[d]);
            inertialNorm = std::hypot(inertialNorm, inertia);
            dampingNorm = std::hypot(dampingNorm, viscous);
            internalNorm = std::hypot(internalNorm, internal[d]);
            externalNorm = std::hypot(externalNorm, Real(s.totalForce[d]));
        }
        pass &= close(residual, 0, std::max({inertialNorm, dampingNorm, internalNorm, externalNorm}), 1e-8L);
        pass &= close(*s.storedEnergy, stored, stored, 1e-14L);
        pass &= close(*s.kineticEnergy, kinetic, kinetic, 1e-14L);
        result.forceResidualN = std::max(result.forceResidualN, double(residual));
        result.storedEnergyResidualJ = std::max(result.storedEnergyResidualJ, double(std::abs(*s.storedEnergy-stored)));
        result.kineticEnergyResidualJ = std::max(result.kineticEnergyResidualJ, double(std::abs(*s.kineticEnergy-kinetic)));
        ++result.samplesChecked;
    }
    if (!pass)
    {
        result.status = Status::Failed;
        result.reason = "Accepted endpoint residual exceeds verification tolerance";
    }
    if (pass && initial) diagnose(result, xyz, mass, damping, isFree, members, *initial, samples);
    return result;
}
}

#endif
