"""Independent four-DOF feasibility screen; not a reduced online controller.

The named candidates, disturbances and gates below are fixed before evaluation.
Only independent mechanics/modes are evaluated; no native or holdout data read.
DOF order is [A.x,A.y,B.x,B.y]; xyz support coordinates are fixed in-plane.
"""
import argparse
from dataclasses import asdict, dataclass
import json
from pathlib import Path

import numpy as np
from scipy.linalg import eigh, expm

A = np.array([0., .5])
B = np.array([.45, .8])
ANCHORS = (np.array([-1., 0.]), np.array([1., 0.]),
           np.array([.15, 1.4]), np.array([1.2, .55]))
DOFS = ['A.x', 'A.y', 'B.x', 'B.y']
TIMES = np.arange(21)*.05
CHARGE_NOISE_STD = 1e-5  # C; predeclared scaling, not measured hardware noise
GATES = {'observability_singular_ratio': 1e-3, 'retained_actuator_fraction': .1,
         'each_retained_actuator_relative_magnitude': .02,
         'A_to_B_displacement_rms_ratio': .05, 'large_discarded_energy_fraction': .1,
         'auxiliary_mode_B_mass_fraction': .2, 'auxiliary_mode_damping_ratio_max': .01,
         'minimum_samples_per_fastest_period': 8.}
DISTURBANCES = {'small_A_1mm': [0., .001, 0., 0.],
                'large_A_100mm': [0., .1, 0., 0.],
                'large_A_unknown_B_20mm': [0., .1, 0., .02]}


@dataclass(frozen=True)
class Candidate:
    name: str
    B_rigidity_N: tuple
    coupling_rigidity_N: float
    B_density_kg_per_m3: float
    coupling_density_kg_per_m3: float = .4


CANDIDATES = (Candidate('soft_auxiliary', (8., 12.), 4., 2.),
              Candidate('medium_auxiliary', (16., 24.), 8., 2.),
              Candidate('stiff_light_auxiliary', (24., 36.), 12., 1.))


def members(candidate):
    if (not isinstance(candidate, Candidate) or len(candidate.B_rigidity_N) != 2 or
            not all(np.isfinite(x) and x > 0 for x in (*candidate.B_rigidity_N,
                candidate.coupling_rigidity_N, candidate.B_density_kg_per_m3,
                candidate.coupling_density_kg_per_m3))):
        raise ValueError('Positive finite candidate member properties required')
    length = np.sqrt(1.25)
    # (name, first free node or fixed anchor, second free node, EA, density, pretension, piezo coupling)
    return [('A_passive', ANCHORS[0], 0, 40., 4/(3*length), 0., 0.),
            ('A_drive', ANCHORS[1], 0, 40., 4/(3*length), 0., 2.),
            ('A_cable', ANCHORS[0], 0, 40., 4/(3*length), 1., 0.),
            ('B_support_1', ANCHORS[2], 1, candidate.B_rigidity_N[0], candidate.B_density_kg_per_m3, 0., 0.),
            ('B_support_2', ANCHORS[3], 1, candidate.B_rigidity_N[1], candidate.B_density_kg_per_m3, 0., 0.),
            ('A_B_coupling', 0, 1, candidate.coupling_rigidity_N, candidate.coupling_density_kg_per_m3, 0., 0.)]


def mechanics(candidate, displacement, voltage=0.):
    q = np.asarray(displacement, dtype=float)
    if q.shape != (4,) or not np.all(np.isfinite(q)) or np.ndim(voltage) != 0 or not np.isfinite(voltage):
        raise ValueError('Finite four-DOF displacement and scalar voltage required')
    positions = np.array([A, B])
    force, tangent, drive, nodal_mass = np.zeros(4), np.zeros((4, 4)), np.zeros(4), np.zeros(2)
    for name, left, right, rigidity, density, pretension, coupling in members(candidate):
        free_left = isinstance(left, int)
        chord0 = positions[right]-(positions[left] if free_left else left)
        length0 = np.linalg.norm(chord0)
        chord = chord0+q[2*right:2*right+2]-(q[2*left:2*left+2] if free_left else 0.)
        length = np.linalg.norm(chord)
        if length <= 1e-12:
            raise ValueError('Collapsed member')
        direction, slope = chord/length, rigidity/length0
        tension = pretension+slope*(length-length0)+coupling*voltage
        if name == 'A_cable' and tension <= 0:
            tension, slope = 0., 0.
        local = slope*np.outer(direction, direction)+tension/length*(np.eye(2)-np.outer(direction, direction))
        mapping = np.zeros((2, 4))
        mapping[:, 2*right:2*right+2] = np.eye(2)
        if free_left:
            mapping[:, 2*left:2*left+2] = -np.eye(2)
            nodal_mass[left] += density*length0/2
        nodal_mass[right] += density*length0/2
        force += mapping.T@(tension*direction)
        tangent += mapping.T@local@mapping
        drive += mapping.T@(coupling*direction)
    return force, tangent, drive, np.diag(np.repeat(nodal_mass, 2))


def charge(displacement, voltage, second_sensor=False):
    q = np.asarray(displacement, dtype=float)
    if q.shape != (4,) or not np.all(np.isfinite(q)) or np.ndim(voltage) != 0 or not np.isfinite(voltage):
        raise ValueError('Finite four-DOF displacement and scalar voltage required')
    channels = [(A, ANCHORS[1], q[:2], voltage, slice(0, 2))]
    if second_sensor:
        channels.append((B, ANCHORS[2], q[2:], 0., slice(2, 4)))
    values, jacobians = [], []
    for node, anchor, displacement_q, applied, indices in channels:
        chord = node-anchor+displacement_q
        length = np.linalg.norm(chord)
        if length <= 1e-12:
            raise ValueError('Collapsed electrical member')
        values.append(.5*applied-2*(length-np.linalg.norm(node-anchor)))
        row = np.zeros(4)
        row[indices] = -2*chord/length
        jacobians.append(row)
    return np.array(values), np.array(jacobians)


def observability(stiffness_modal, damping_modal, charge_modal):
    """Sampled charge observability in e=[omega*z,zdot], E=.5*e.T*e [J]."""
    omega = np.sqrt(stiffness_modal)
    if (omega.shape != (2,) or np.any(omega <= 0) or damping_modal.shape != (2, 2) or
            charge_modal.ndim != 2 or charge_modal.shape[1] != 2 or
            not all(np.all(np.isfinite(x)) for x in (omega, damping_modal, charge_modal))):
        raise ValueError('Expected finite positive two-mode mechanical/output matrices')
    dynamic = np.block([[np.zeros((2, 2)), np.diag(omega)],
                        [-np.diag(omega), -damping_modal]])
    readout = np.c_[charge_modal/omega, np.zeros_like(charge_modal)]/CHARGE_NOISE_STD
    matrix = np.concatenate([readout@expm(t*dynamic) for t in TIMES], axis=0)
    singular = np.linalg.svd(matrix, compute_uv=False)
    rank = int(np.sum(singular > singular[0]*1e-10)) if singular[0] else 0
    ratio = float(singular[-1]/singular[0]) if singular[0] else 0.
    return {'sample_times_s': TIMES.tolist(), 'noise_std_C': CHARGE_NOISE_STD,
            'state_scaling': 'e=[omega*z,zdot], E_linear=0.5*sum(e^2), unit sqrt(J)',
            'singular_values_per_sqrt_J': singular.tolist(), 'rank': rank,
            'minimum_maximum_singular_ratio': ratio,
            'passed': rank == 4 and ratio >= GATES['observability_singular_ratio']}


def evaluate(candidate):
    force, stiffness, voltage_derivative, mass = mechanics(candidate, np.zeros(4))
    external = np.r_[np.array([1., .5])/np.sqrt(1.25), 0., 0.]
    damping = np.diag([.2, .2, .02, .02])
    eigenvalues, basis = eigh(stiffness, mass)
    omega = np.sqrt(eigenvalues)
    modal_damping = basis.T@damping@basis
    zeta = np.diag(modal_damping)/(2*omega)
    B_fraction = np.sum(basis[2:]*(mass@basis)[2:], axis=0)
    modal_drive = basis.T@(-voltage_derivative)
    retained_fraction = float(np.sum(modal_drive[:2]**2)/np.sum(modal_drive**2))
    retained_relative = np.abs(modal_drive[:2])/np.max(np.abs(modal_drive))
    primary = observability(eigenvalues[:2], modal_damping[:2, :2], charge(np.zeros(4), 0.)[1]@basis[:, :2])
    # A second fixed charge sensor is a separately labelled alternative only on primary failure.
    secondary = None if primary['passed'] else observability(eigenvalues[:2], modal_damping[:2, :2], charge(np.zeros(4), 0., True)[1]@basis[:, :2])
    energies = {}
    for name, initial in DISTURBANCES.items():
        modal = basis.T@mass@np.array(initial)
        energy = .5*eigenvalues*modal**2
        energies[name] = {'initial_displacement_m': initial, 'initial_velocity_m_per_s': [0.]*4,
                          'linear_modal_energy_J': energy.tolist(),
                          'discarded_fraction': float(energy[2:].sum()/energy.sum())}
    full_dynamic = np.block([[np.zeros((4, 4)), np.eye(4)],
                              [-np.linalg.solve(mass, stiffness), -np.linalg.solve(mass, damping)]])
    initial = np.r_[DISTURBANCES['small_A_1mm'], np.zeros(4)]
    history = np.array([(expm(t*full_dynamic)@initial)[:4] for t in TIMES])
    ratio = float(np.sqrt(np.mean(history[:, 2:]**2))/np.sqrt(np.mean(history[:, :2]**2)))
    discarded_auxiliary = (B_fraction[2:] >= GATES['auxiliary_mode_B_mass_fraction']) & (zeta[2:] > 0) & (zeta[2:] <= GATES['auxiliary_mode_damping_ratio_max'])
    checks = {'balanced_equilibrium': np.linalg.norm(force-external) <= 1e-12,
        'positive_mass': np.linalg.eigvalsh(mass).min() > 0,
        'positive_tangent': eigenvalues.min() > 0,
        'PSD_damping': np.linalg.eigvalsh(damping).min() >= 0,
        'primary_charge_observability': primary['passed'],
        'retained_actuator_fraction': retained_fraction >= GATES['retained_actuator_fraction'],
        'each_retained_actuator_coupling': bool(np.all(retained_relative >= GATES['each_retained_actuator_relative_magnitude'])),
        'measurable_A_to_B_coupling': ratio >= GATES['A_to_B_displacement_rms_ratio'],
        'large_discarded_energy': max(v['discarded_fraction'] for k, v in energies.items() if k.startswith('large')) >= GATES['large_discarded_energy_fraction'],
        'weakly_damped_discarded_auxiliary_mode': bool(np.any(discarded_auxiliary)),
        'sampling_bandwidth': 2*np.pi/(omega.max()*.05) >= GATES['minimum_samples_per_fastest_period']}
    return {'candidate': asdict(candidate), 'dof_order': DOFS, 'retained_mode_indices': [0, 1],
        'M_kg': mass.tolist(), 'K_N_per_m': stiffness.tolist(), 'C_N_s_per_m': damping.tolist(),
        'voltage_force_derivative_N_per_V': (-voltage_derivative).tolist(),
        'equilibrium_internal_force_N': force.tolist(), 'equilibrium_external_force_N': external.tolist(),
        'mass_normalized_basis': basis.tolist(), 'frequency_Hz': (omega/(2*np.pi)).tolist(),
        'modal_damping_matrix_per_s': modal_damping.tolist(), 'diagonal_modal_damping_ratio': zeta.tolist(),
        'mode_B_mass_fraction': B_fraction.tolist(), 'modal_actuator_coupling': modal_drive.tolist(),
        'retained_actuator_fraction': retained_fraction, 'retained_actuator_relative_magnitude': retained_relative.tolist(),
        'primary_single_charge_observability': primary, 'alternative_two_charge_observability': secondary,
        'disturbance_linear_energy': energies, 'A_to_B_displacement_rms_ratio': ratio,
        'checks': {k: bool(v) for k, v in checks.items()}, 'passed': all(checks.values()),
        'failed_gates': [k for k, v in checks.items() if not v]}


def screen():
    return {'schema': 1, 'scope': 'independent modal feasibility only; no native run or online reduced observer/controller',
        'predeclared_candidates': [asdict(c) for c in CANDIDATES], 'predeclared_gates': GATES,
        'predeclared_disturbances_m': DISTURBANCES, 'dof_order': DOFS,
        'geometry_m': {'A': A.tolist(), 'B': B.tolist(), 'anchors': [a.tolist() for a in ANCHORS]},
        'original_A_properties': {'rigidity_N': 40., 'each_member_mass_kg': 4/3,
            'pretension_N': 1., 'coupling_N_per_V': 2., 'capacitance_F': .5},
        'charge_convention': 'Q_drive=0.5*V-2*(length-length0); subtract actual 0.5*V feedthrough; optional B sensor shorted V=0',
        'secondary_sensor': 'only assessed if primary fails; B_support_1 replaced by equal axial stiffness, coupling2N/V, capacitance0.5F, zero-voltage short-circuit sensor',
        'mass_convention': 'unit areas; frozen original member density*reference length split equally to endpoints; coupling adds mass at A as well as B',
        'initialization_scope': 'disturbances used only for offline energy/coupling diagnostics; unknown B perturbation must never initialize a future online estimator',
        'results': [evaluate(candidate) for candidate in CANDIDATES]}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    output = args.output.resolve()
    if not output.is_relative_to(root/'artifacts/coursework-cable-events-20261201/reduced-fixture-screen') or output.exists():
        raise ValueError('Use a fresh scoped reduced-fixture-screen output path')
    report = screen()
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, indent=2, allow_nan=False)+'\n')
    print(json.dumps({'results': [{k: row[k] for k in ('candidate', 'passed', 'failed_gates')} for row in report['results']]}, indent=2))


if __name__ == '__main__':
    main()
