#!/usr/bin/env python3
"""Identify effective first-mode stiffness and damping from synthetic displacement data."""
import argparse
import json
from pathlib import Path

import numpy as np
from scipy.linalg import expm
from scipy.optimize import least_squares


def held_response(dynamics, input_matrix, initial, voltages, dt):
    states, inputs = input_matrix.shape
    augmented = np.zeros((states + inputs, states + inputs))
    augmented[:states, :states] = dynamics
    augmented[:states, states:] = input_matrix
    transition = expm(dt * augmented)
    trajectory = [initial]
    for voltage in voltages:
        trajectory.append(
            transition[:states, :states] @ trajectory[-1]
            + transition[:states, states:] @ voltage
        )
    return np.array(trajectory)


def singular_values(jacobian):
    values = np.linalg.svd(jacobian, compute_uv=False)
    return np.pad(values, (0, jacobian.shape[1] - len(values)))


def newmark_decay(initial, stiffness, damping, dt, samples, subdivisions):
    """Return the same free decay at observation times after integration substeps."""
    h = dt / subdivisions
    q, v = initial
    a = -stiffness*q - damping*v
    history = [q]
    for _ in range(samples):
        for _ in range(subdivisions):
            q_predict = q + h*v + .25*h*h*a
            v_predict = v + .5*h*a
            a = (-stiffness*q_predict-damping*v_predict) / (1 + .5*h*damping + .25*h*h*stiffness)
            q = q_predict + .25*h*h*a
            v = v_predict + .5*h*a
        history.append(q)
    return np.array(history)


def study(export, fixture):
    mass, stiffness, damping, drive, phi = (
        np.array(matrix, dtype=float)
        for matrix in (export["M"], export["K"], export["C"], export["B"], export["design"]["Phi"])
    )
    count, actuators = drive.shape
    tip = np.array(export["Lq"][export["outputs"].index(["tip_displacement", "m"])])
    mode = phi[:, 0]
    modal_stiffness = mode @ stiffness @ mode
    modal_damping = mode @ damping @ mode
    if modal_stiffness <= 0 or modal_damping <= 0:
        raise ValueError("The benchmark requires a damped first mode with positive stiffness")
    dt = .002
    training_initial = np.r_[fixture["initialQ"], fixture["initialV"]]
    zero_input = np.zeros((220, actuators))
    truth = np.array([1.18, 1.75])
    rng = np.random.default_rng(1911)
    noise_m = 5e-7

    def truth_response(initial, voltages):
        # Generate observations from all free FE coordinates. Adjust the first
        # modal energy terms while keeping the other operators as exported.
        direction = mass @ mode
        projector = np.outer(direction, direction)
        k = stiffness + (truth[0]-1) * modal_stiffness * projector
        c = damping + (truth[1]-1) * modal_damping * projector
        system = np.block([[np.zeros_like(mass), np.eye(count)],
                           [-np.linalg.solve(mass, k), -np.linalg.solve(mass, c)]])
        input_matrix = np.vstack((np.zeros_like(drive), np.linalg.solve(mass, drive)))
        return held_response(system, input_matrix, initial, voltages, dt)[:, :count] @ tip

    def prediction(parameters, initial, voltages):
        system = np.array([[0., 1.], [-modal_stiffness * parameters[0],
                                        -modal_damping * parameters[1]]])
        input_matrix = np.vstack((np.zeros(actuators), mode @ drive))
        state = np.array([mode @ mass @ initial[:count], mode @ mass @ initial[count:]])
        return held_response(system, input_matrix, state, voltages, dt)[:, 0] * (tip @ mode)

    measured = truth_response(training_initial, zero_input)
    measured += rng.normal(0, noise_m, measured.shape)
    nominal = np.ones(2)
    exact_nominal = prediction(nominal, training_initial, zero_input)
    nominal_state = np.array([mode @ mass @ training_initial[:count],
                              mode @ mass @ training_initial[count:]])
    integration_errors = []
    for subdivisions in (1, 8):
        numerical = newmark_decay(nominal_state, modal_stiffness, modal_damping, dt,
                                   len(zero_input), subdivisions) * (tip @ mode)
        integration_errors.append(float(np.linalg.norm(numerical-exact_nominal)/np.sqrt(len(numerical))))
    if integration_errors[-1] > noise_m / 2:
        raise RuntimeError("Refine the integration before updating the model parameters")
    # The damped frequency alone has one scalar sensitivity row for two unknowns.
    damped_omega_squared = modal_stiffness - modal_damping**2 / 4
    if damped_omega_squared <= 0:
        raise ValueError("The frequency benchmark requires an underdamped first mode")
    damped_omega = np.sqrt(damped_omega_squared)
    frequency_jac = np.array([[modal_stiffness / 2, -modal_damping**2 / 4]]) / damped_omega
    frequency_singular = singular_values(frequency_jac)

    def residual(log_factors):
        return (prediction(np.exp(log_factors), training_initial, zero_input) - measured) / noise_m

    fit = least_squares(residual, np.log(nominal), bounds=(np.log(.25), np.log(4.)))
    trace_singular = singular_values(fit.jac)
    if not fit.success or trace_singular[-1] <= 1e-3 * trace_singular[0]:
        raise RuntimeError("The response fit did not identify both effective parameters")

    # Keep the validation segment separate from the fitting trajectory.
    alternate_initial = -.46 * training_initial
    time = np.arange(240) * dt
    voltages = np.zeros((len(time), actuators))
    voltages[:, 0] = 15 * np.sin(2*np.pi*7*time)
    holdout = truth_response(alternate_initial, voltages)

    def rms_error(parameters):
        difference = prediction(parameters, alternate_initial, voltages) - holdout
        return float(np.linalg.norm(difference) / np.sqrt(len(difference)))

    estimated = np.exp(fit.x)
    return {
        "scope": "synthetic-displacement/full-linear-FE-generator/single-mode-estimator",
        "source_fingerprint": export["sourceFingerprint"],
        "free_fe_dofs": count,
        "first_mode_hz": float(np.sqrt(modal_stiffness)/(2*np.pi)),
        "sample_period_s": dt,
        "training_count": len(measured),
        "holdout_count": len(holdout),
        "training_noise_standard_deviation_m": noise_m,
        "nominal_newmark_check": {"subdivisions_per_sample": [1, 8],
                                  "tip_rms_error_vs_exact_m": integration_errors,
                                  "refined_budget_m": noise_m / 2},
        "frequency_only": {"rank": int(np.linalg.matrix_rank(frequency_jac)),
                           "singular_values": frequency_singular.tolist(),
                           "decision": "request-decay-history"},
        "free_decay": {"rank": int(np.linalg.matrix_rank(fit.jac)),
                       "scaled_log_sensitivity_singular_values": trace_singular.tolist()},
        "effective_parameters": ["first-mode stiffness multiplier", "first-mode damping multiplier"],
        "true_factors": truth.tolist(),
        "estimated_factors": estimated.tolist(),
        "relative_factor_errors": (abs(estimated-truth)/truth).tolist(),
        "heldout_tip_rms_error_m": {"nominal": rms_error(nominal), "updated": rms_error(estimated)},
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("export", type=Path, help="Native FE matrix export from the cantilever baseline")
    parser.add_argument("fixture", type=Path, help="Initial free FE displacement and velocity fixture")
    args = parser.parse_args()
    result = study(json.loads(args.export.read_text()), json.loads(args.fixture.read_text()))
    print(json.dumps(result, indent=2, allow_nan=False))
    # Verification thresholds for the published synthetic cantilever fixture.
    errors = result["heldout_tip_rms_error_m"]
    if (result["frequency_only"]["rank"] != 1 or result["free_decay"]["rank"] != 2
            or max(result["relative_factor_errors"]) >= .03
            or errors["updated"] >= .1 * errors["nominal"]):
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
