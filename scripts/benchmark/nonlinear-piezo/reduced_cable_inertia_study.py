"""Qualify a Craig–Bampton enrichment and isolate initialization in a four-DOF truss."""

import argparse
import csv
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

import numpy as np
import scipy
from scipy.integrate import solve_ivp
from scipy.linalg import eigh

from event_study import events
from reduced_cable_attachment_study import attachment_basis
from reduced_cable_basis_study import PLANT, THRESHOLDS, classify, projection, select_pair
from reduced_cable_replay import DT, TIMES, cable_trial
from reduced_fixture_screen import DOFS, evaluate, mechanics
from run import ROOT, sha256, under


CASES = {
    "small_04mm": ((.001, .004, -.002, .001), 0., .72, 0.),
    "small_08mm_voltage": ((-.003, .008, .005, -.004), .12, .72, .4),
    "large_88mm": ((.003, .088, -.008, .011), 0., .72, 0.),
    "large_103mm_voltage": ((-.004, .103, .011, -.014), .16, .64, .5),
    "large_109mm": ((.008, .109, -.018, .009), 0., .72, 0.),
}
SOURCES = (
    "reduced_cable_inertia_study.py", "reduced_cable_attachment_study.py", "reduced_cable_basis_study.py",
    "reduced_cable_replay.py", "reduced_fixture_screen.py", "event_study.py",
)
REFERENCE_TOLERANCES = (1e-11, 1e-13, .005)
REFINEMENT_TOLERANCES = (1e-9, 1e-11, .02)


def enriched_basis(physical):
    """Retain both A constraints and the lowest B vibration mode with A fixed."""
    mass = np.asarray(physical["M_kg"])
    stiffness = np.asarray(physical["K_N_per_m"])
    damping = np.asarray(physical["C_N_s_per_m"])
    recovery = -np.linalg.solve(stiffness[2:, 2:], stiffness[2:, :2])
    constraints = np.vstack((np.eye(2), recovery))
    eigenvalues, fixed_modes = eigh(stiffness[2:, 2:], mass[2:, 2:])
    retained_mode = np.r_[0., 0., fixed_modes[:, 0]]
    assembled = np.column_stack((constraints, retained_mode))
    factor = np.linalg.cholesky(assembled.T @ mass @ assembled)
    basis = np.linalg.solve(factor, assembled.T).T
    reduced_stiffness = basis.T @ stiffness @ basis
    static_full = np.linalg.solve(stiffness, np.eye(4)[:, :2])
    static_reduced = basis @ np.linalg.solve(reduced_stiffness, basis[:2].T)
    mass_error = float(np.max(np.abs(basis.T @ mass @ basis - np.eye(3))))
    static_error = float(np.max(np.abs(static_full - static_reduced)))
    mode_residual = np.max(np.abs(stiffness[2:, 2:] @ fixed_modes[:, 0]
                                  - eigenvalues[0] * (mass[2:, 2:] @ fixed_modes[:, 0])))
    checks = {
        "both_A_directions": bool(np.linalg.matrix_rank(basis[:2]) == 2),
        "mass_normalized": mass_error < 1e-12,
        "positive_projected_tangent": bool(np.linalg.eigvalsh(reduced_stiffness)[0] > 0),
        "passive_projected_damping": bool(np.linalg.eigvalsh(basis.T @ damping @ basis)[0] >= 0),
        "exact_static_A_loads": static_error < 1e-12,
        "lowest_fixed_interface_mode": bool(mode_residual < 1e-12),
    }
    return basis, {
        "checks": checks, "static_A_error_m_per_n": static_error, "mass_normalization_error": mass_error,
        "fixed_interface_frequency_hz": (np.sqrt(eigenvalues) / (2 * np.pi)).tolist(),
        "reduced_frequency_hz": (np.sqrt(np.linalg.eigvalsh(reduced_stiffness)) / (2 * np.pi)).tolist(),
        "cartesian_B_recovery": recovery.tolist(), "retained_B_mode": retained_mode.tolist(),
    }


def initial_coordinates(basis, mass, displacement, reconstruction=None):
    if reconstruction is None:
        return np.linalg.solve(basis.T @ mass @ basis, basis.T @ mass @ displacement)
    coordinates = np.linalg.lstsq(basis, reconstruction, rcond=None)[0]
    if not np.allclose(basis @ coordinates, reconstruction, rtol=0., atol=1e-13):
        raise ValueError("Common initial reconstruction is outside the selected basis")
    return coordinates


def applied_voltage(time, input_spec):
    time = np.asarray(time)
    phase = 2 * np.pi * input_spec["frequency_hz"] * time + input_spec["phase_rad"]
    window = np.sin(np.pi * time / TIMES[-1]) ** 2
    return input_spec["amplitude_v"] * np.sin(phase) * window


def integrate(physical, basis, initial, input_spec, tolerances):
    mass = np.asarray(physical["M_kg"])
    damping = np.asarray(physical["C_N_s_per_m"])
    equilibrium = np.asarray(physical["equilibrium_external_force_N"])
    size = basis.shape[1]
    acceleration_map = np.linalg.solve(basis.T @ mass @ basis, basis.T)

    def derivative(time, state):
        q, v = state[:size], state[size:]
        voltage = applied_voltage(time, input_spec)
        internal = mechanics(PLANT, basis @ q, voltage)[0]
        return np.r_[v, acceleration_map @ (equilibrium - internal - damping @ basis @ v)]

    rtol, atol, max_step = tolerances
    result = solve_ivp(derivative, (0., TIMES[-1]), np.r_[initial, np.zeros(size)], t_eval=TIMES,
                       method="DOP853", rtol=rtol, atol=atol, max_step=max_step)
    if not result.success or not np.all(np.isfinite(result.y)):
        raise ValueError(f"Truss integration failed: {result.message}")
    return result.y[:size].T @ basis.T, result.y[size:].T @ basis.T


def crossing_metrics(reference, predicted):
    expected_tension, forecast_tension = cable_trial(reference), cable_trial(predicted)
    true_branch, forecast_branch = expected_tension > 0., forecast_tension > 0.
    result = classify(reference, predicted)
    expected_slack = next((i for i, sign in events(true_branch) if sign == -1), None)
    predicted_slack = next((i for i, sign in result["events"] if sign == -1), None)
    initial_error = predicted[0] - reference[0]
    result.update({
        "initial_branch_agrees": bool(true_branch[0] == forecast_branch[0]),
        "first_slack_error_s": ((predicted_slack - expected_slack) * DT
                                if expected_slack is not None and predicted_slack is not None else None),
        "branch_mismatch_fraction": float(np.mean(true_branch != forecast_branch)),
        "minimum_trial_force_n": float(np.min(forecast_tension)),
        "initial_A_error_m": float(np.linalg.norm(initial_error[:2])),
        "initial_B_error_m": float(np.linalg.norm(initial_error[2:])),
        "B_displacement_rms_error_m": float(np.sqrt(np.mean(np.sum((reference[:, 2:] - predicted[:, 2:])**2, axis=1)))),
    })
    return result


def compare_case(physical, specification, bases, recovery, output):
    initial = np.asarray(specification["initial_displacement_m"])
    input_spec = specification["voltage"]
    mass = np.asarray(physical["M_kg"])
    full, velocity = integrate(physical, np.eye(4), initial, input_spec, REFERENCE_TOLERANCES)
    coarser, coarser_velocity = integrate(physical, np.eye(4), initial, input_spec, REFINEMENT_TOLERANCES)
    reference_events = events(cable_trial(full) > 0.)
    q_difference = float(np.max(np.abs(full - coarser)))
    v_difference = float(np.max(np.abs(velocity - coarser_velocity)))
    reference_qualified = (q_difference <= THRESHOLDS["reference_position_m"] and
                           v_difference <= THRESHOLDS["reference_velocity_m_per_s"] and
                           reference_events == events(cable_trial(coarser) > 0.))
    history = {"reference": full}
    for name, basis in bases.items():
        generalized = initial_coordinates(basis, mass, initial)
        history[name], _ = integrate(physical, basis, generalized, input_spec, REFERENCE_TOLERANCES)

    common_initial = np.r_[initial[:2], recovery @ initial[:2]]
    for model, exact_name in (("attachment_mass", "attachment_exact_a"), ("cb_mass", "cb_shared_initial")):
        basis = bases[model]
        generalized = initial_coordinates(basis, mass, initial, common_initial)
        history[exact_name], _ = integrate(physical, basis, generalized, input_spec, REFERENCE_TOLERANCES)
    for model in ("attachment_mass", "cb_mass"):
        history[model + "_oracle_projection"] = projection(full, mass, bases[model])

    columns = {"time_s": TIMES, "actual_input_v": applied_voltage(TIMES, input_spec)}
    for name, response in history.items():
        for index, dof in enumerate(DOFS):
            columns[f"{name}_{dof.replace('.', '').lower()}_m"] = response[:, index]
        columns[f"{name}_trial_force_n"] = cable_trial(response)
    with output.open("x", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(columns)
        writer.writerows(zip(*columns.values()))
    return {
        "reference_qualified": reference_qualified, "reference_events": reference_events,
        "reference_minimum_trial_force_n": float(np.min(cable_trial(full))),
        "reference_refinement_m": q_difference, "reference_refinement_m_per_s": v_difference,
        "results": {name: crossing_metrics(full, q) for name, q in history.items() if name != "reference"},
        "csv_sha256": sha256(output),
    }


def qualify(cases, checks):
    event_cases = [case for case in cases.values() if case["reference_events"]]
    no_event_cases = [case for case in cases.values() if not case["reference_events"]]
    complete_cycles = sum(any(left[1] == -1 and right[1] == 1 for left, right in zip(trace, trace[1:]))
                          for trace in (case["reference_events"] for case in event_cases))
    candidate_f1 = [case["results"]["cb_mass"]["f1"] for case in event_cases]
    return {
        "basis_physics": bool(checks) and all(checks.values()),
        "reference_refinement": bool(cases) and all(case["reference_qualified"] for case in cases.values()),
        "coverage_two_event_cases": complete_cycles >= THRESHOLDS["min_event_cases"],
        "no_small_false_events": (not any(name.startswith("small_") and case["reference_events"]
                                          for name, case in cases.items()) and
                                  not any(case["results"]["cb_mass"]["events"] for case in no_event_cases)),
        "initial_branch_agreement": all(case["results"]["cb_mass"]["initial_branch_agrees"] for case in cases.values()),
        "event_f1": bool(candidate_f1) and all(value is not None and value >= THRESHOLDS["event_f1"]
                                              for value in candidate_f1),
    }


def contract(physical):
    basis, diagnostics = enriched_basis(physical)
    attachment, _ = attachment_basis(physical)
    _, pair = select_pair(physical)
    modal = np.asarray(physical["mass_normalized_basis"])
    return {
        "schema": 1, "plant": PLANT.name, "sample_period_s": DT, "last_step": len(TIMES) - 1,
        "initial_velocity_m_per_s": [0.] * 4, "thresholds": THRESHOLDS,
        "reference_solver": list(REFERENCE_TOLERANCES), "coarser_solver": list(REFINEMENT_TOLERANCES),
        "voltage_waveform": "amplitude*sin(2*pi*frequency*t+phase)*sin(pi*t/duration)**2",
        "cases": {name: {"initial_displacement_m": list(q), "voltage": {"amplitude_v": amplitude,
                   "frequency_hz": frequency, "phase_rad": phase}} for name, (q, amplitude, frequency, phase) in CASES.items()},
        "basis_diagnostics": diagnostics, "cable_selected_modes": pair,
        "bases": {"lowest_two_mass": modal[:, :2].tolist(), "cable_two_mass": modal[:, pair].tolist(),
                  "attachment_mass": attachment.tolist(), "cb_mass": basis.tolist()},
        "initialization": "mass projection for qualification; exact A and common static B for diagnostic runs only",
        "runtime": {"python": sys.version.split()[0], "numpy": np.__version__, "scipy": scipy.__version__},
        "sources_sha256": {name: sha256(Path(__file__).with_name(name)) for name in SOURCES},
    }


def run(directory, frozen, physical):
    destination = directory / "evaluation"
    if destination.exists():
        raise ValueError("This frozen study already has an evaluation")
    bases = {name: np.asarray(values) for name, values in frozen["bases"].items()}
    recovery = np.asarray(frozen["basis_diagnostics"]["cartesian_B_recovery"])
    with TemporaryDirectory(dir=directory, prefix=".inertia-") as scratch:
        staged = Path(scratch) / "evaluation"
        staged.mkdir()
        cases = {}
        for name, specification in frozen["cases"].items():
            cases[name] = compare_case(physical, specification, bases, recovery, staged / f"{name}.csv")
            print(f"Evaluated {name}", flush=True)
        gates = qualify(cases, frozen["basis_diagnostics"]["checks"])
        report = {"scope": "independent prescribed-voltage replay; six-state candidate and offline diagnostics",
                  "contract_sha256": sha256(directory / "contract.json"),
                  "gates": gates, "passed": all(gates.values()), "cases": cases}
        (staged / "verification.json").write_text(json.dumps(report, indent=2, allow_nan=False) + "\n")
        staged.rename(destination)
    print(json.dumps(gates, indent=2))
    return 0 if report["passed"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("freeze", "score"))
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    directory = under(args.output, ROOT / "artifacts")
    physical = evaluate(PLANT)
    expected = contract(physical)
    receipt = directory / "contract.json"
    if args.operation == "freeze":
        directory.mkdir(parents=True)
        with receipt.open("x") as stream:
            stream.write(json.dumps(expected, indent=2, allow_nan=False) + "\n")
        return 0
    frozen = json.loads(receipt.read_text())
    if frozen != expected:
        raise ValueError("Frozen inertia study, source or runtime changed before scoring")
    return run(directory, frozen, physical)


if __name__ == "__main__":
    raise SystemExit(main())
