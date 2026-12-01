"""Independent stage-1 plane-strain TRI3 space/time reference (SI units).

The force is analytic in time, not interpolated. Native history interpolation
qualification belongs to stage 2. This module never reads native or holdout data.
"""
import argparse
from dataclasses import dataclass
import json
from pathlib import Path
import time

import numpy as np
from scipy.integrate import quad, solve_ivp
from scipy.linalg import eigh
from scipy.sparse import coo_matrix
from scipy.sparse.linalg import splu, spsolve

from benchmark import (element_forms, exact_goals, field_shape, square_mesh,
                       validate_mesh)

AMPLITUDE = 1e-3  # m
OMEGA = 2*np.pi  # s^-1
WINDOW = (.1, .6)  # s
DENSITY = 1.  # kg/m^3; unit thickness
TIME_STEPS = {'original': (.02, .01, .005), 'asymptotic': (.005, .0025, .00125)}


@dataclass
class System:
    mass: object
    stiffness: object
    force: np.ndarray
    goals: np.ndarray
    initial_velocity: np.ndarray
    projection_rhs: np.ndarray
    divisions: int


def assemble(divisions):
    """Exact consistent element mass and constrained L2 initial-velocity projection."""
    if type(divisions) is not int or not 2 <= divisions <= 16:
        raise ValueError('Stage-1 divisions must be an integer in [2,16]')
    mesh = square_mesh(divisions)
    validate_mesh(mesh)
    stiffness, static_force, goal, dofs = element_forms(mesh)
    vertices = mesh.nodes[mesh.cells]
    edge1, edge2 = vertices[:, 1]-vertices[:, 0], vertices[:, 2]-vertices[:, 0]
    area = (edge1[:, 0]*edge2[:, 1]-edge1[:, 1]*edge2[:, 0])/2
    scalar_mass = DENSITY*area[:, None, None]/12 * (np.ones((3, 3))+np.eye(3))
    mass = np.einsum('eij,ab->eiajb', scalar_mass, np.eye(2)).reshape(-1, 6, 6)
    # Independently integrate rho*N*U, rather than multiplying mass by nodal U.
    field_load = np.zeros((len(mesh.cells), 3, 2))
    points, weights = np.polynomial.legendre.leggauss(12)
    for r, wr in zip((points+1)/2, weights/2):
        for s, ws in zip((points+1)/2, weights/2):
            shape = np.array([(1-r)*(1-s), r, (1-r)*s])
            x, y = np.einsum('n,eni->ei', shape, vertices).T
            ux = sum(field_shape(x, c) for c in (.25, .75))*field_shape(y, .5)
            field_load[:, :, 0] += (2*area*wr*ws*(1-r)*DENSITY*ux)[:, None]*shape
    field_load = field_load.reshape(-1, 6)
    size = 2*len(mesh.nodes)
    rows, cols = np.repeat(dofs, 6, axis=1).ravel(), np.tile(dofs, (1, 6)).ravel()
    matrices = [coo_matrix((local.ravel(), (rows, cols)), shape=(size, size)).tocsc()
                for local in (mass, stiffness)]
    loads = np.zeros((size, 4))
    np.add.at(loads, dofs, np.concatenate((static_force[:, :, None], field_load[:, :, None], goal), axis=2))
    free = np.flatnonzero(np.repeat(~np.any((mesh.nodes == 0)|(mesh.nodes == 1), axis=1), 2))
    m, k = [matrix[free][:, free] for matrix in matrices]
    rhs = AMPLITUDE*OMEGA*loads[free, 1]
    velocity = spsolve(m, rhs)
    return System(m, k, AMPLITUDE*(loads[free, 0]-OMEGA**2*loads[free, 1]),
                  loads[free, 2:], velocity, rhs, divisions)


def oscillator(time_s, frequencies, force, initial_velocity):
    """Exact zero-displacement harmonic response; sinc form is safe at resonance."""
    t = np.asarray(time_s, dtype=float)[..., None]
    nu, force, velocity = [np.asarray(x, dtype=float) for x in (frequencies, force, initial_velocity)]
    if (nu.ndim != 1 or force.shape != nu.shape or velocity.shape != nu.shape or
            np.any(nu <= 0) or not all(np.all(np.isfinite(x)) for x in (t, nu, force, velocity))):
        raise ValueError('Finite positive frequencies and matching modal data required')
    half_sum = (nu+OMEGA)*t/2
    divided_sine = t*np.sinc((nu-OMEGA)*t/(2*np.pi))
    q = velocity*np.sin(nu*t)/nu + force/(nu+OMEGA)*(np.sin(nu*t)/nu-np.cos(half_sum)*divided_sine)
    v = velocity*np.cos(nu*t) + force*OMEGA/(nu+OMEGA)*np.sin(half_sum)*divided_sine
    return q, v


class ModalReference:
    def __init__(self, system):
        eigenvalues, self.basis = eigh(system.stiffness.toarray(), system.mass.toarray())
        if eigenvalues.min() <= 0:
            raise ValueError('Nonpositive elastic eigenvalue')
        self.frequencies = np.sqrt(eigenvalues)
        self.force = self.basis.T@system.force
        self.velocity = self.basis.T@(system.mass@system.initial_velocity)
        self.goals = self.basis.T@system.goals

    def goal_history(self, times):
        return oscillator(times, self.frequencies, self.force, self.velocity)[0]@self.goals

    def goal_velocity_history(self, times):
        return oscillator(times, self.frequencies, self.force, self.velocity)[1]@self.goals

    def goal(self):
        # Adaptive integration of exact modal response, independent of step-grid quadrature.
        return np.array([quad(lambda t: float(self.goal_history(t)[i]), *WINDOW,
                              epsabs=1e-13, epsrel=1e-11, limit=1000)[0]/(WINDOW[1]-WINDOW[0])
                         for i in range(2)])

    def first_order_crosscheck(self):
        """DOP853 independently integrates modal first-order ODE plus goal integrals."""
        n = len(self.frequencies)
        def rhs(t, state):
            return np.r_[state[n:2*n], self.force*np.sin(OMEGA*t)-self.frequencies**2*state[:n],
                         state[:n]@self.goals]
        state = np.r_[np.zeros(n), self.velocity, np.zeros(2)]
        for left, right in ((0., WINDOW[0]), WINDOW):
            if left == WINDOW[0]:
                state[-2:] = 0.
            result = solve_ivp(rhs, (left, right), state, method='DOP853', rtol=2e-11, atol=1e-13)
            if not result.success:
                raise ValueError(result.message)
            state = result.y[:, -1]
        return state[-2:]/(WINDOW[1]-WINDOW[0])


def window_average(times, goals, derivatives=None):
    """Window mean using trapezoid or exact integral of endpoint cubic Hermite.

    The Hermite correction is h^2*(goal_velocity_left-goal_velocity_right)/12.
    Both projected physical q and v must belong to the same accepted endpoints.
    """
    times, goals = np.asarray(times, dtype=float), np.asarray(goals, dtype=float)
    if (times.ndim != 1 or goals.ndim < 1 or len(goals) != len(times) or
            not np.all(np.isfinite(times)) or not np.all(np.isfinite(goals)) or
            np.any(np.diff(times) <= 0)):
        raise ValueError('Finite increasing times and matching goal samples required')
    indices = [np.flatnonzero(np.isclose(times, t, atol=1e-14, rtol=0)) for t in WINDOW]
    if any(len(i) != 1 for i in indices):
        raise ValueError('Observation window endpoints must be on the time grid')
    left, right = (int(i[0]) for i in indices)
    integral = np.trapezoid(goals[left:right+1], times[left:right+1], axis=0)
    if derivatives is not None:
        derivatives = np.asarray(derivatives, dtype=float)
        if derivatives.shape != goals.shape or not np.all(np.isfinite(derivatives)):
            raise ValueError('Finite goal derivatives must match goal sample shape')
        h = np.diff(times[left:right+1]).reshape((-1,)+(1,)*(goals.ndim-1))
        integral += np.sum(h**2/12*(derivatives[left:right]-derivatives[left+1:right+1]), axis=0)
    return integral/(WINDOW[1]-WINDOW[0])


def newmark(system, dt, *, mode='original', return_velocity=False):
    if mode not in TIME_STEPS or dt not in TIME_STEPS[mode]:
        raise ValueError('Time step must belong to the explicitly selected registered mode')
    nsteps = round(1/dt)
    times = np.arange(nsteps+1)*dt
    q, v = np.zeros_like(system.force), system.initial_velocity.copy()
    a = spsolve(system.mass, -system.stiffness@q)
    factor = splu(system.mass+dt**2/4*system.stiffness)
    goals, velocities, residual = [q@system.goals], [v@system.goals], 0.
    for t in times[1:]:
        qp, vp = q+dt*v+dt**2/4*a, v+dt/2*a
        force = system.force*np.sin(OMEGA*t)
        a = factor.solve(force-system.stiffness@qp)
        q, v = qp+dt**2/4*a, vp+dt/2*a
        inertia, elastic = system.mass@a, system.stiffness@q
        scale = np.linalg.norm(force)+np.linalg.norm(inertia)+np.linalg.norm(elastic)
        residual = max(residual, np.linalg.norm(inertia+elastic-force)/max(scale, 1e-30))
        goals.append(q@system.goals)
        velocities.append(v@system.goals)
    if return_velocity:
        return times, np.array(goals), np.array(velocities), residual
    return times, np.array(goals), residual


def study(divisions=(8, 12, 16), *, mode='original'):
    if mode not in TIME_STEPS:
        raise ValueError('Unknown registered mode')
    started = time.perf_counter()
    sine_average = (np.cos(OMEGA*WINDOW[0])-np.cos(OMEGA*WINDOW[1]))/(OMEGA*(WINDOW[1]-WINDOW[0]))
    continuum = AMPLITUDE*exact_goals()*sine_average
    # Independent temporal quadrature checks the analytic sine integral.
    continuum_check = AMPLITUDE*exact_goals()*quad(lambda t: np.sin(OMEGA*t), *WINDOW,
                                                  epsabs=1e-14)[0]/(WINDOW[1]-WINDOW[0])
    rows = []
    for divisions_h in divisions:
        assembled = assemble(divisions_h)
        reference = ModalReference(assembled)
        exact = reference.goal()
        crosscheck = reference.first_order_crosscheck()
        history = []
        for dt in TIME_STEPS[mode]:
            times, goals, velocities, residual = newmark(assembled, dt, mode=mode, return_velocity=True)
            discrete_goal = window_average(times, goals, velocities if mode == 'asymptotic' else None)
            exact_sampled = window_average(times, reference.goal_history(times),
                reference.goal_velocity_history(times) if mode == 'asymptotic' else None)
            history.append({'dt_s': dt, 'steps': len(times)-1,
                'goal_m': discrete_goal.tolist(),
                'signed_total_error_vs_continuum_m': (discrete_goal-continuum).tolist(),
                'signed_time_error_vs_semidiscrete_m': (discrete_goal-exact).tolist(),
                'signed_newmark_error_at_common_goal_quadrature_m': (discrete_goal-exact_sampled).tolist(),
                'signed_exact_response_goal_quadrature_error_m': (exact_sampled-exact).tolist(),
                'normalized_dynamic_residual': float(residual),
                'direct_factorizations': 2, 'direct_back_substitutions': len(times),
                'effective_operator_nnz': int((assembled.mass+dt**2/4*assembled.stiffness).nnz)})
        errors = np.abs(np.array([r['signed_time_error_vs_semidiscrete_m'] for r in history]))
        orders = np.log2(errors[:-1]/errors[1:])
        stepping_errors = np.abs(np.array([r['signed_newmark_error_at_common_goal_quadrature_m'] for r in history]))
        stepping_orders = np.log2(stepping_errors[:-1]/stepping_errors[1:])
        quadrature_passed = max(np.max(np.abs(r['signed_exact_response_goal_quadrature_error_m'])) for r in history) <= 1e-7
        failed = (["independent_integral_crosscheck"] if np.max(np.abs(crosscheck-exact)) > 1e-7 else []) + \
            (["time_order_outside_1.7_to_2.3"] if not np.all((orders >= 1.7)&(orders <= 2.3)) else [])
        if mode == 'asymptotic' and not quadrature_passed:
            failed.append('exact_response_Hermite_goal_quadrature_above_0.1_um')
        rows.append({'divisions': divisions_h, 'h_m': 1/divisions_h,
            'free_dofs': len(assembled.force), 'consistent_mass': 'rho*area/12 * [[2,1,1],[1,2,1],[1,1,2]] tensor I2',
            'initial_velocity': 'constrained L2 projection of A*omega*U using consistent mass',
            'initial_projection_relative_residual': float(np.linalg.norm(assembled.mass@assembled.initial_velocity-assembled.projection_rhs)/np.linalg.norm(assembled.projection_rhs)),
            'semidiscrete_goal_m': exact.tolist(), 'signed_spatial_error_m': (exact-continuum).tolist(),
            'first_order_goal_m': crosscheck.tolist(),
            'first_order_crosscheck_absolute_error_m': np.abs(crosscheck-exact).tolist(),
            'observed_time_orders': orders.tolist(),
            'observed_common_quadrature_time_stepping_orders': stepping_orders.tolist(),
            'exact_response_goal_quadrature_passed': bool(quadrature_passed),
            'time_order_definition': 'log2(abs(J_Newmark(dt)-J_exact_semidiscrete)/abs(J_Newmark(dt/2)-J_exact_semidiscrete)); goal integration selected by registered mode',
            'failed_stage1_gates': failed,
            'stage1_passed': not failed,
            'newmark': history})
    return {'schema': 1, 'scope': 'independent stage 1 only; no native qualification or budget advantage',
        'registered_mode': mode, 'time_steps_s': list(TIME_STEPS[mode]),
        'goal_integration': 'piecewise cubic Hermite from projected q,v endpoints' if mode == 'asymptotic' else 'trapezoid from projected q endpoints',
        'units': {'length': 'm', 'time': 's', 'mass': 'kg', 'force': 'N'},
        'amplitude_m': AMPLITUDE, 'omega_per_s': OMEGA, 'window_s': list(WINDOW),
        'force_temporal_representation': 'analytic sine evaluated directly; no temporal interpolation',
        'force_temporal_interpolation_error_m': 0.,
        'spatial_load_quadrature': 'existing 12x12 Duffy-mapped Gauss rule; continuum spatial integral reuses independently checked static exact_goals',
        'reference_work': 'per mesh: one mass factorization/back substitution for L2 initial velocity, one dense generalized eigendecomposition, adaptive modal goal quadrature and independent DOP853 integration; Newmark work counts are per dt and exclude this setup',
        'continuum_goal_m': continuum.tolist(),
        'continuum_temporal_quadrature_crosscheck_error_m': np.abs(continuum_check-continuum).tolist(),
        'reference_absolute_tolerance_m': 1e-7, 'required_time_order': [1.7, 2.3],
        'stage1_passed': bool(all(row['stage1_passed'] for row in rows)),
        'rows': rows, 'total_wall_seconds': time.perf_counter()-started}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--mode', choices=tuple(TIME_STEPS), default='original')
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    output = args.output.resolve()
    if not output.is_relative_to(root/'artifacts/coursework-space-time-20261201'):
        raise ValueError('Output must remain inside scoped space-time artifacts')
    if args.mode == 'asymptotic' and args.output.exists():
        raise ValueError('Asymptotic follow-up requires a fresh result path')
    report = study(mode=args.mode)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(report, indent=2, allow_nan=False)+'\n')
    print(json.dumps({'stage1_passed': report['stage1_passed'], 'output': str(output),
                      'wall_seconds': report['total_wall_seconds']}, indent=2))
    if not report['stage1_passed']:
        raise SystemExit(1)


if __name__ == '__main__':
    main()
