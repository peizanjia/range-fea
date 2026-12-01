"""Two-coordinate offline affine forecasts for the teaching cable benchmark.

State is physical [qx, qy, vx, vy], input is absolute applied voltage. Retaining
two modes spans this entire two-DOF example: this is a full-order comparison,
with no general model-reduction or speed claim. Event and locked use the same
independent nonlinear nominal path and known future applied inputs. They are
offline forecasts, not a causal controller. Scheduling resolves branches at FE
interval midpoints; exact ZOH applies to each frozen affine model, not to the
underlying nonlinear dynamics or its within-interval switching.
"""

import math

import numpy as np
from scipy.linalg import expm

from event_predictors import (AXIAL_STIFFNESS, DAMPING, MASS, PIEZO_FORCE_PER_VOLT,
                              PRETENSION, REFERENCE_LENGTH, force_and_tangent, trial_tension)


VARIANTS = ("fixed", "current", "event", "locked")
_LENGTH = float(REFERENCE_LENGTH)
_STIFFNESS = float(AXIAL_STIFFNESS)


def _inputs(plant, initial_state, applied):
    state, voltage = np.asarray(initial_state, dtype=float), np.asarray(applied, dtype=float)
    if state.shape != (4,) or not np.all(np.isfinite(state)):
        raise ValueError("Initial physical state must have finite shape (4,)")
    if voltage.ndim == 2 and voltage.shape[1] == 1:
        voltage = voltage[:, 0]
    if voltage.ndim != 1 or not np.all(np.isfinite(voltage)):
        raise ValueError("Applied voltage must have finite shape (N,) or (N,1)")
    dt = float(plant["dt"])
    if not np.isclose(dt, .01, atol=1e-15, rtol=0):
        raise ValueError("This manufactured benchmark requires 10 ms FE intervals")
    mass, damping, stiffness, drive = (np.asarray(plant[k], dtype=float) for k in ("M", "C", "K", "B"))
    _, expected_k, expected_drive = force_and_tangent(np.zeros(2), 0.)
    for actual, expected in ((mass, MASS*np.eye(2)), (damping, DAMPING*np.eye(2)),
                             (stiffness, expected_k), (drive, -expected_drive[:, None])):
        if actual.shape != expected.shape or not np.allclose(actual, expected, atol=1e-11, rtol=1e-12):
            raise ValueError("Plant does not match the two-coordinate manufactured mechanics")
    return state, voltage, dt


def rhs_and_jacobian(state, voltage, cable_taut=None):
    """Physical derivative, state Jacobian and absolute-voltage derivative.

    A forced cable branch gives the signed smooth continuation used by the
    locked ablation. Otherwise the physical tension-only branch is selected.
    """
    state = np.asarray(state, dtype=float)
    if state.shape != (4,) or not np.all(np.isfinite(state)):
        raise ValueError("Physical state must have finite shape (4,)")
    force, tangent, drive = force_and_tangent(state[:2], voltage, cable_taut)
    external = np.array([1., .5]) / REFERENCE_LENGTH
    value = np.r_[state[2:], (external-DAMPING*state[2:]-force)/MASS]
    jacobian = np.block([[np.zeros((2, 2)), np.eye(2)],
                         [-tangent/MASS, -DAMPING/MASS*np.eye(2)]])
    return value, jacobian, np.r_[np.zeros(2), -drive/MASS]


def _nominal_derivative(state, voltage):
    """Scalar chord assembly for the two coincident left members and driven right rod."""
    qx, qy, vx, vy = state
    x_left, x_right, y = qx+1., qx-1., qy+.5
    left, right = math.hypot(x_left, y), math.hypot(x_right, y)
    if min(left, right) <= 1e-12:
        raise ValueError("Collapsed member in the nominal trajectory")
    left_extension = _STIFFNESS*(left-_LENGTH)
    left_force = (left_extension+max(0., PRETENSION+left_extension))/left
    right_force = (_STIFFNESS*(right-_LENGTH)+PIEZO_FORCE_PER_VOLT*voltage)/right
    external_x = 1./_LENGTH
    external_y = .5/_LENGTH
    return (vx, vy, (external_x-DAMPING*vx-left_force*x_left-right_force*x_right)/MASS,
            (external_y-DAMPING*vy-(left_force+right_force)*y)/MASS)


def _advance_nominal(state, voltage, dt, subdivisions=4):
    """Physical RK4 with scalar intermediates and no tangent evaluations."""
    state = tuple(map(float, state))
    voltage = float(voltage)
    h = dt/subdivisions

    def shift(value, derivative, scale):
        return tuple(v + scale*d for v, d in zip(value, derivative))

    for _ in range(subdivisions):
        k1 = _nominal_derivative(state, voltage)
        k2 = _nominal_derivative(shift(state, k1, h/2), voltage)
        k3 = _nominal_derivative(shift(state, k2, h/2), voltage)
        k4 = _nominal_derivative(shift(state, k3, h), voltage)
        state = tuple(v+h*(a+2*b+2*c+d)/6 for v, a, b, c, d in zip(state, k1, k2, k3, k4))
    return np.asarray(state)


def _discretize(a, b, c, dt):
    augmented = np.zeros((6, 6))
    augmented[:4, :4], augmented[:4, 4], augmented[:4, 5] = a, b, c
    transition = expm(dt*augmented)
    return transition[:4, :4], transition[:4, 4:5], transition[:4, 5]


def _nominal_midpoints(state, voltage, dt):
    midpoints = np.empty((len(voltage), 4))
    for i, applied in enumerate(voltage):
        midpoints[i] = _advance_nominal(state, applied, dt/2)
        state = _advance_nominal(midpoints[i], applied, dt/2)
    return midpoints


def _schedules(plant, state, voltage, dt, variants, midpoints=None):
    schedules = {key: (np.empty((len(voltage), 4, 4)), np.empty((len(voltage), 4, 1)),
                       np.empty((len(voltage), 4))) for key in variants}
    if not len(voltage):
        return schedules
    constant = {}
    if "fixed" in variants:
        mass, damping, stiffness, drive = (np.asarray(plant[k], dtype=float) for k in ("M", "C", "K", "B"))
        a = np.block([[np.zeros((2, 2)), np.eye(2)],
                      [-np.linalg.solve(mass, stiffness), -np.linalg.solve(mass, damping)]])
        b = np.r_[np.zeros(2), np.linalg.solve(mass, drive[:, 0])]
        constant["fixed"] = _discretize(a, b, np.zeros(4), dt)
    if "current" in variants:
        value, a, b = rhs_and_jacobian(state, voltage[0])
        constant["current"] = _discretize(a, b, value-a@state-b*voltage[0], dt)
    for key, discrete in constant.items():
        for destination, source in zip(schedules[key], discrete):
            destination[:] = source
    dynamic = [key for key in variants if key in ("event", "locked")]
    if not dynamic:
        return schedules
    locked_taut = bool(trial_tension(state[:2]) > 0)
    if midpoints is None:
        midpoints = _nominal_midpoints(state, voltage, dt)
    for i, (applied, midpoint) in enumerate(zip(voltage, midpoints)):
        for key in dynamic:
            branch = bool(trial_tension(midpoint[:2]) > 0) if key == "event" else locked_taut
            value, a, b = rhs_and_jacobian(midpoint, applied, branch)
            discrete = _discretize(a, b, value-a@midpoint-b*applied, dt)
            for destination, source in zip(schedules[key], discrete):
                destination[i] = source
    return schedules


def affine_schedule(plant, initial_state, nominal_applied, variant):
    """Return (Ad, Bd, cd) of shapes (N,4,4), (N,4,1), (N,4).

    x[k+1] = Ad[k] x[k] + Bd[k,:,0] V[k] + cd[k]. The schedule is
    frozen from the supplied initial state and nominal absolute voltages. An
    optimizer can vary V while reusing it, then reschedule separately. Current
    freezes the first-state/first-voltage linearization; fixed uses the exported
    equilibrium tangent. Event/locked linearize at common nonlinear midpoints.
    """
    if variant not in VARIANTS:
        raise ValueError(f"Unknown variant: {variant}")
    state, voltage, dt = _inputs(plant, initial_state, nominal_applied)
    return _schedules(plant, state, voltage, dt, (variant,))[variant]


def branch_schedule(plant, initial_state, nominal_applied, *, operators=True):
    """Return the scheduled cable branch at each 10 ms interval midpoint.

    When operators are requested, return the paired event schedule and branch
    history from the same nominal states. Otherwise skip discretization.
    """
    state, voltage, dt = _inputs(plant, initial_state, nominal_applied)
    midpoints = _nominal_midpoints(state, voltage, dt)
    taut = trial_tension(midpoints[:, :2]) > 0
    if not operators:
        return taut
    schedule = _schedules(plant, state, voltage, dt, ("event",), midpoints)["event"]
    return schedule, taut


def predict(plant, initial_state, applied_voltage):
    """Return four common physical-coordinate histories with shape (N+1,4).

    Timing this call includes validation, independent nominal rollout, branch
    scheduling, exact discretization and propagation for all four variants.
    """
    state, voltage, dt = _inputs(plant, initial_state, applied_voltage)
    schedules = _schedules(plant, state, voltage, dt, VARIANTS)
    result = {}
    for key, (ad, bd, cd) in schedules.items():
        history = np.empty((len(voltage)+1, 4))
        history[0] = state
        for i, applied in enumerate(voltage):
            history[i+1] = ad[i]@history[i]+bd[i, :, 0]*applied+cd[i]
        result[key] = history
    return result
