"""Offline, common-basis predictors for the manufactured mixed-truss benchmark.

Inputs are *applied* voltages, one constant voltage per plant FE interval. The
event and locked ablation use the same nonlinear modal nominal path, including
its known future voltages. This is an offline prediction comparison, not a
causal controller or a substitute for the independent full-order reference.
The locked taut branch is its smooth signed-tension continuation into slack.
"""

import numpy as np
from scipy.linalg import expm

from rom import design
from verify import independent_acceleration


REFERENCE_LENGTH = np.sqrt(1.25)
AXIAL_STIFFNESS = 40. / REFERENCE_LENGTH
PRETENSION = 1.
DAMPING = .2
MASS = 2.
PIEZO_FORCE_PER_VOLT = 2.


def trial_tension(displacement):
    """Signed left-cable trial tension [N] for displacements with shape (..., 2)."""
    q = np.asarray(displacement, dtype=float)
    if q.ndim == 0 or q.shape[-1] != 2 or not np.all(np.isfinite(q)):
        raise ValueError("Displacement must have finite trailing shape (..., 2)")
    length = np.hypot(q[..., 0] + 1., q[..., 1] + .5)
    return PRETENSION + AXIAL_STIFFNESS * (length - REFERENCE_LENGTH)


def force_and_tangent(displacement, voltage, cable_taut=None):
    """Return internal force, displacement tangent, and voltage derivative.

    With cable_taut=None use the physical tension-only law; a boolean selects
    a smooth branch for one-sided tangent verification and the locked ablation.
    The zero-tension boundary selects the slack tangent, while force is continuous.
    """
    q = np.asarray(displacement, dtype=float)
    if q.shape != (2,) or not np.all(np.isfinite(q)) or not np.isfinite(voltage):
        raise ValueError("Expected a finite two-DOF displacement and scalar voltage")
    force, tangent, voltage_derivative = np.zeros(2), np.zeros((2, 2)), np.zeros(2)
    for kind, anchor in (("passive", -1.), ("piezo", 1.), ("cable", -1.)):
        chord = np.array([q[0] - anchor, q[1] + .5])
        length = np.linalg.norm(chord)
        if length <= 1e-12:
            raise ValueError("Collapsed benchmark member")
        direction = chord / length
        tension = AXIAL_STIFFNESS * (length - REFERENCE_LENGTH)
        slope = AXIAL_STIFFNESS
        if kind == "piezo":
            tension += PIEZO_FORCE_PER_VOLT * voltage
            voltage_derivative = PIEZO_FORCE_PER_VOLT * direction
        elif kind == "cable":
            tension += PRETENSION
            taut = tension > 0 if cable_taut is None else cable_taut
            if not taut:
                tension, slope = 0., 0.
        dyad = np.outer(direction, direction)
        force += tension * direction
        tangent += slope * dyad + tension / length * (np.eye(2) - dyad)
    return force, tangent, voltage_derivative


def project_and_basis(plant):
    """Return (mass-normalised physical basis (2,), physical mass matrix (2,2))."""
    mass, stiffness = (np.asarray(plant[key], dtype=float) for key in ("M", "K"))
    if mass.shape != (2, 2) or stiffness.shape != (2, 2):
        raise ValueError("This benchmark requires two free DOFs")
    source = design.SourceIdentity(plant["sourceFingerprint"],
        tuple(map(tuple, plant["dofs"])), tuple(map(tuple, plant["inputs"])),
        tuple(map(tuple, plant["outputs"])))
    modes = design.select_modes(design.compute_modes(mass, stiffness, source=source),
                                plant["design"]["selectedModes"])
    if modes.Phi.shape != (2, 1):
        raise ValueError("This benchmark requires one retained mode")
    basis = modes.Phi[:, 0]
    np.testing.assert_allclose(mass, MASS * np.eye(2), atol=1e-12, rtol=0)
    np.testing.assert_allclose(plant["C"], DAMPING * np.eye(2), atol=1e-12, rtol=0)
    _, equilibrium_k, equilibrium_drive = force_and_tangent(np.zeros(2), 0.)
    np.testing.assert_allclose(stiffness, equilibrium_k, atol=1e-11, rtol=1e-12)
    np.testing.assert_allclose(plant["B"], -equilibrium_drive[:, None], atol=1e-12, rtol=0)
    np.testing.assert_allclose(basis @ mass @ basis, 1., atol=1e-12, rtol=0)
    if "Phi" in plant["design"]:
        np.testing.assert_allclose(modes.Phi, plant["design"]["Phi"], atol=1e-12, rtol=1e-12)
    return basis, mass


def modal_rhs_and_jacobian(state, voltage, basis, cable_taut=None):
    """Projected nonlinear derivative and analytic, branch-local derivatives."""
    force, tangent, drive = force_and_tangent(basis * state[0], voltage, cable_taut)
    external = np.array([1., .5]) / REFERENCE_LENGTH
    acceleration = basis @ (external - DAMPING * basis * state[1] - force)
    jacobian = np.array([[0., 1.], [-basis @ tangent @ basis, -DAMPING * (basis @ basis)]])
    return np.array([state[1], acceleration]), jacobian, np.array([0., -basis @ drive])


def _advance_nominal(state, voltage, basis, dt, subdivisions=4):
    """RK4 reference path, with no frozen branch at the intermediate stages."""
    state = state.copy()
    h = dt / subdivisions
    for _ in range(subdivisions):
        # Reuse the independent benchmark law without constructing tangents at
        # every RK stage. Phi.T M a is the mass-normalised modal acceleration.
        rhs = lambda x: np.array([x[1], MASS * basis @ independent_acceleration(
            basis * x[0], basis * x[1], voltage)])
        k1 = rhs(state)
        k2 = rhs(state + h * k1 / 2)
        k3 = rhs(state + h * k2 / 2)
        k4 = rhs(state + h * k3)
        state += h * (k1 + 2 * k2 + 2 * k3 + k4) / 6
    return state


def _affine_step(state, jacobian, offset, dt):
    augmented = np.zeros((3, 3))
    augmented[:2, :2] = jacobian
    augmented[:2, 2] = offset
    transition = expm(dt * augmented)
    return transition[:2, :2] @ state + transition[:2, 2]


def predict(plant, initial_modal_state, applied_voltage):
    """Predict fixed/current/event/locked modal (z, zdot) at all FE boundaries.

    Current freezes the initial affine state/input linearization for the window.
    Event and locked update geometry at a common nominal interval midpoint and
    integrate each local affine model exactly. Branch changes have FE-interval
    resolution; guards use reconstructed displacement and signed trial tension.
    """
    state = np.asarray(initial_modal_state, dtype=float)
    voltages = np.asarray(applied_voltage, dtype=float)
    if state.shape != (2,) or not np.all(np.isfinite(state)):
        raise ValueError("Initial modal state must be a finite (z, zdot) pair")
    if voltages.ndim == 2 and voltages.shape[1] == 1:
        voltages = voltages[:, 0]
    if voltages.ndim != 1 or not np.all(np.isfinite(voltages)):
        raise ValueError("Applied voltages must have finite shape (N,) or (N,1)")
    dt = float(plant["dt"])
    if not np.isclose(dt, .01, atol=1e-15, rtol=0):
        raise ValueError("This manufactured benchmark requires 10 ms FE intervals")
    basis, mass = project_and_basis(plant)
    result = {key: np.empty((len(voltages) + 1, 2))
              for key in ("fixed", "current", "event", "locked")}
    for history in result.values():
        history[0] = state
    if not len(voltages):
        return result
    stiffness, damping, drive = (np.asarray(plant[key], dtype=float) for key in ("K", "C", "B"))
    fixed_a = np.array([[0., 1.], [-basis @ stiffness @ basis, -basis @ damping @ basis]])
    fixed_b = np.array([0., float(basis @ drive[:, 0])])
    # This assert also makes the mass-normalised projection convention explicit.
    np.testing.assert_allclose(basis @ mass @ basis, 1., atol=1e-12, rtol=0)
    locked_taut = bool(trial_tension(basis * state[0]) > 0)
    value, current_a, current_b = modal_rhs_and_jacobian(state, voltages[0], basis)
    current_offset = value - current_a @ state - current_b * voltages[0]
    nominal = state.copy()
    for index, voltage in enumerate(voltages):
        result["fixed"][index + 1] = _affine_step(result["fixed"][index], fixed_a, fixed_b * voltage, dt)
        result["current"][index + 1] = _affine_step(result["current"][index], current_a,
                                                   current_offset + current_b * voltage, dt)
        midpoint = _advance_nominal(nominal, voltage, basis, dt / 2)
        nominal = _advance_nominal(midpoint, voltage, basis, dt / 2)
        for key, branch in (("event", bool(trial_tension(basis * midpoint[0]) > 0)),
                            ("locked", locked_taut)):
            value, jacobian, _ = modal_rhs_and_jacobian(midpoint, voltage, basis, branch)
            offset = value - jacobian @ midpoint
            result[key][index + 1] = _affine_step(result[key][index], jacobian, offset, dt)
    return result
