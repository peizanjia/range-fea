"""Measure local, causal cable-force information in past charge samples."""

import argparse
from dataclasses import dataclass
import json
from pathlib import Path
import sys

import numpy as np
import scipy
from scipy.linalg import eigh, expm

from reduced_cable_inertia_study import PLANT, enriched_basis
from reduced_fixture_screen import A, ANCHORS, CHARGE_NOISE_STD, charge, evaluate, mechanics
from run import ROOT, sha256, under


PERIOD = .05
WINDOW_STEPS = (4, 10, 20, 40)
FORECAST_STEPS = 4
PRIOR_STD = .025
GUARD_N = .03
PERCENTILE_95 = 1.959963984540054
RELATIVE_SINGULAR_FLOOR = 1e-3
MONTE_CARLO_SAMPLES = 2048
MONTE_CARLO_SEED = 7015
TRIAL_POSES_N = (1., GUARD_N, -GUARD_N)


@dataclass(frozen=True)
class LocalDynamics:
    transition: np.ndarray
    voltage_step: np.ndarray
    charge_jacobian: np.ndarray
    charge_feedthrough: np.ndarray
    cable_force_row: np.ndarray


def trial_gradient(displacement):
    reference = A - ANCHORS[0]
    current = reference + displacement[:2]
    axial_stiffness = 40. / np.linalg.norm(reference)
    return np.r_[axial_stiffness * current / np.linalg.norm(current), 0., 0.]


def local_dynamics(physical, basis, trial_force, sensor_count):
    if sensor_count not in (1, 2):
        raise ValueError("Expected the active charge channel and optionally one additional channel")
    reference = A - ANCHORS[0]
    # Place A along its reference cable axis at the declared signed trial force.
    q = np.r_[reference * (trial_force - 1.) / 40., 0., 0.]
    _, stiffness, voltage_force, mass = mechanics(PLANT, q)
    damping = np.asarray(physical["C_N_s_per_m"])
    eigenvalues, rotation = eigh(basis.T @ stiffness @ basis, basis.T @ mass @ basis)
    if not np.all(eigenvalues > 0.):
        raise ValueError("Local energy scaling requires a positive mechanical tangent")
    modes = basis @ rotation
    omega = np.sqrt(eigenvalues)
    size = len(omega)
    omega_matrix = np.diag(omega)
    generator = np.block([[np.zeros((size, size)), omega_matrix],
                          [-omega_matrix, -(modes.T @ damping @ modes)]])
    force = np.r_[np.zeros(size), -(modes.T @ voltage_force)]
    augmented = np.zeros((2 * size + 1, 2 * size + 1))
    augmented[:-1, :-1], augmented[:-1, -1] = generator, force
    evolution = expm(augmented * PERIOD)
    charge_rows = charge(q, 0., second_sensor=sensor_count == 2)[1] @ modes / omega
    sensors = np.column_stack((charge_rows, np.zeros_like(charge_rows)))
    cable = np.r_[trial_gradient(q) @ modes / omega, np.zeros(size)]
    return LocalDynamics(evolution[:-1, :-1], evolution[:-1, -1], sensors,
                         np.r_[.5, np.zeros(sensor_count - 1)], cable)


def history_operator(model, actual_voltage):
    """Map the unknown initial perturbation into a record ending at the last sample."""
    actual_voltage = np.asarray(actual_voltage, dtype=float)
    if actual_voltage.ndim != 1 or len(actual_voltage) == 0 or not np.all(np.isfinite(actual_voltage)):
        raise ValueError("Expected a nonempty finite history of applied voltages")
    clock = np.eye(len(model.voltage_step))
    input_response = np.zeros(len(model.voltage_step))
    rows, offsets = [], []
    for voltage in actual_voltage:
        rows.append(model.charge_jacobian @ clock)
        offsets.append(model.charge_jacobian @ input_response + model.charge_feedthrough * voltage)
        clock = model.transition @ clock
        input_response = model.transition @ input_response + model.voltage_step * voltage
    return np.vstack(rows), np.concatenate(offsets)


def posterior(design, prior_std=PRIOR_STD, noise_std=CHARGE_NOISE_STD):
    """Gaussian posterior covariance for the unknown initial energy-scaled state."""
    if prior_std <= 0 or noise_std <= 0:
        raise ValueError("Prior and measurement scales must be positive")
    _, singular, right = np.linalg.svd(design * (prior_std / noise_std), full_matrices=True)
    spectral_weights = np.ones(right.shape[0])
    spectral_weights[:len(singular)] = 1. / (1. + singular**2)
    covariance = (right.T * (prior_std**2 * spectral_weights)) @ right
    return covariance, singular, right


def assess(model, window_steps, rng):
    sample_times = np.arange(window_steps + 1) * PERIOD
    past_actual = .12 * np.sin(2 * np.pi * .41 * sample_times)
    design, offset = history_operator(model, past_actual)
    covariance, singular, right = posterior(design)
    numerical_rank = int(np.sum(singular > singular[0] * 1e-10))
    effective_rank = int(np.sum(singular > singular[0] * RELATIVE_SINGULAR_FLOOR))
    truth = rng.normal(0., PRIOR_STD, (MONTE_CARLO_SAMPLES, covariance.shape[0]))
    observed = truth @ design.T + offset + rng.normal(0., CHARGE_NOISE_STD, (len(truth), design.shape[0]))
    gain = (covariance @ design.T) / CHARGE_NOISE_STD**2
    estimates = (observed - offset) @ gain.T
    results = {}
    for ahead in (0, FORECAST_STEPS):
        target = model.cable_force_row @ np.linalg.matrix_power(model.transition, window_steps + ahead)
        width = PERCENTILE_95 * float(np.sqrt(target @ covariance @ target))
        projected = (truth-estimates) @ target
        results[str(ahead)] = {
            "lead_time_s": ahead * PERIOD,
            "half_width_95_n": width,
            "guard_band_n": GUARD_N,
            "near_switch_width_pass": width <= GUARD_N,
            "prior_half_width_95_n": PERCENTILE_95 * PRIOR_STD * float(np.linalg.norm(target)),
            "target_fraction_in_effective_nullspace": float(np.linalg.norm(right[effective_rank:] @ target) /
                                                            np.linalg.norm(target)),
            "synthetic_coverage_95": float(np.mean(np.abs(projected) <= width)),
        }
    return {"samples": len(sample_times), "history_s": window_steps * PERIOD,
            "numerical_rank": numerical_rank, "effective_rank": effective_rank,
            "state_dimension": int(covariance.shape[0]), "whitened_singular_values": singular.tolist(),
            "results_by_lead_steps": results}


def experiment(physical):
    rng = np.random.default_rng(MONTE_CARLO_SEED)
    cb, _ = enriched_basis(physical)
    scenarios = []
    for dimension, basis in ((6, cb), (8, np.eye(4))):
        for sensor_count in (1, 2):
            for trial_force in TRIAL_POSES_N:
                model = local_dynamics(physical, basis, trial_force, sensor_count)
                for steps in WINDOW_STEPS:
                    result = assess(model, steps, rng)
                    scenarios.append({"state_dimension": dimension, "charge_channels": sensor_count,
                                      "nominal_trial_force_n": trial_force, **result})
    two_leads = (row for scenario in scenarios for row in scenario["results_by_lead_steps"].values())
    coverage_pass = all(.925 <= row["synthetic_coverage_95"] <= .975 for row in two_leads)
    guard = [{"state_dimension": dim, "charge_channels": channels,
              "qualified_windows_s": [steps * PERIOD for steps in WINDOW_STEPS if all(
                  row["results_by_lead_steps"][str(FORECAST_STEPS)]["near_switch_width_pass"]
                  for row in scenarios if row["charge_channels"] == channels and row["state_dimension"] == dim and
                  abs(row["nominal_trial_force_n"]) == GUARD_N and row["samples"] == steps + 1)]}
             for dim in (6, 8) for channels in (1, 2)]
    return {"scope": "frozen local linear mechanics around prescribed poses with synthetic Gaussian noise and prior",
            "sample_period_s": PERIOD, "energy_prior_std_sqrt_j": PRIOR_STD, "charge_noise_std_c": CHARGE_NOISE_STD,
            "prior_channels": "one active charge readout; second channel is a synthetic shorted sensor at B",
            "local_pose_assumption": "constant load balancing each nominal pose; no process noise or nonlinear estimator",
            "coverage_seed": MONTE_CARLO_SEED, "synthetic_draws_per_scenario": MONTE_CARLO_SAMPLES,
            "runtime": {"python": sys.version.split()[0], "numpy": np.__version__, "scipy": scipy.__version__},
            "source_hashes": {name: sha256(Path(__file__).with_name(name)) for name in
                              (Path(__file__).name, "reduced_fixture_screen.py", "reduced_cable_inertia_study.py")},
            "synthetic_coverage_check_passed": coverage_pass,
            "near_switch_200ms_guard_results": guard, "scenarios": scenarios}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    output = under(args.output, ROOT / "artifacts")
    output.parent.mkdir(parents=True, exist_ok=True)
    result = experiment(evaluate(PLANT))
    with output.open("x") as stream:
        stream.write(json.dumps(result, indent=2, allow_nan=False) + "\n")
    print(json.dumps(result["near_switch_200ms_guard_results"], indent=2))
    return 0 if result["synthetic_coverage_check_passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
