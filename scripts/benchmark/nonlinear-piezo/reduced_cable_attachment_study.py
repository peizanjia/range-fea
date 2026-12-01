"""Freeze two statically condensed attachment coordinates and test passive cable events."""

import argparse
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

import numpy as np
import scipy

from reduced_cable_basis_study import PLANT, THRESHOLDS, cable_length_gradient, compare_case, select_pair
from reduced_cable_replay import DT, TIMES
from reduced_fixture_screen import GATES, charge, evaluate, observability
from run import ROOT, sha256, under


DISPLACEMENTS = {
    "small_03mm": (0., .003, .001, -.0012),
    "medium_69mm": (.003, .069, -.009, .006),
    "large_87mm": (-.004, .087, .017, .012),
    "large_98mm": (.006, .098, -.017, -.012),
}
SOURCES = (
    "reduced_cable_attachment_study.py", "reduced_cable_basis_study.py",
    "reduced_cable_replay.py", "reduced_fixture_screen.py", "event_study.py",
)
STATIC_TOLERANCE = 1e-12


def attachment_basis(physical):
    """Recover B from static equilibrium at prescribed A, then diagonalize the projected tangent."""
    mass, stiffness, damping, force = (np.asarray(physical[key]) for key in (
        "M_kg", "K_N_per_m", "C_N_s_per_m", "voltage_force_derivative_N_per_V",
    ))
    recovery = -np.linalg.solve(stiffness[2:, 2:], stiffness[2:, :2])
    attachment = np.vstack((np.eye(2), recovery))
    radial = cable_length_gradient()[:2]
    radial_transverse = np.column_stack((radial, [-radial[1], radial[0]]))
    directions = attachment @ radial_transverse
    factor = np.linalg.cholesky(directions.T @ mass @ directions)
    normalized = np.linalg.solve(factor, directions.T).T
    eigenvalues, rotation = np.linalg.eigh(normalized.T @ stiffness @ normalized)
    basis = normalized @ rotation

    reduced_mass = basis.T @ mass @ basis
    reduced_stiffness = basis.T @ stiffness @ basis
    reduced_damping = basis.T @ damping @ basis
    mass_orthogonality_error = float(np.max(np.abs(reduced_mass - np.eye(2))))
    full_static_response = np.linalg.solve(stiffness, np.eye(4)[:, :2])
    reduced_static_response = basis @ np.linalg.solve(reduced_stiffness, basis[:2].T)
    static_error = float(np.max(np.abs(full_static_response - reduced_static_response)))
    fixed_b_equilibrium_error = float(np.max(np.abs(stiffness[2:] @ attachment)))

    reduced_force = basis.T @ force
    full_force = np.asarray(physical["modal_actuator_coupling"])
    actuator_fraction = float(np.sum(reduced_force**2) / np.sum(full_force**2))
    relative_actuator = np.abs(reduced_force) / np.max(np.abs(full_force))
    sensor = observability(eigenvalues, reduced_damping, charge(np.zeros(4), 0.)[1] @ basis)
    checks = {
        "A_directions_retained": np.linalg.matrix_rank(basis[:2]) == 2,
        "mass_normalized": mass_orthogonality_error <= STATIC_TOLERANCE,
        "positive_tangent": bool(np.all(eigenvalues > 0)),
        "passive_damping": bool(np.linalg.eigvalsh(reduced_damping).min() >= 0),
        "static_A_load_response": static_error <= STATIC_TOLERANCE,
        "static_B_equilibrium": fixed_b_equilibrium_error <= STATIC_TOLERANCE,
        "single_charge_observable": sensor["passed"],
        "actuator_authority": (actuator_fraction >= GATES["retained_actuator_fraction"] and
                               bool(min(relative_actuator) >= GATES["each_retained_actuator_relative_magnitude"])),
    }
    return basis, {
        "checks": {key: bool(value) for key, value in checks.items()},
        "cartesian_B_recovery": recovery.tolist(),
        "mass_normalization_error": mass_orthogonality_error,
        "static_A_response_error_m_per_N": static_error,
        "static_B_equilibrium_error_N_per_m": fixed_b_equilibrium_error,
        "frequency_Hz": (np.sqrt(eigenvalues) / (2*np.pi)).tolist(),
        "reduced_damping_per_s": reduced_damping.tolist(),
        "actuator_fraction": actuator_fraction,
        "each_relative_actuator": relative_actuator.tolist(),
        "single_charge_observability": sensor,
    }


def contract(physical):
    basis, diagnostics = attachment_basis(physical)
    _, pair = select_pair(physical)
    return {
        "schema": 1, "plant": PLANT.name, "sample_period_s": DT, "last_step": len(TIMES)-1,
        "actual_input_v": 0., "initial_velocity_m_per_s": [0.]*4,
        "initial_q_m": {key: list(value) for key, value in DISPLACEMENTS.items()},
        "initial_condition": "each ROM starts from the mass projection of the same declared full initial state",
        "thresholds": THRESHOLDS, "static_absolute_tolerance": STATIC_TOLERANCE,
        "baseline_modes": [0, 1], "cable_selected_modes": pair, "attachment_basis": basis.tolist(),
        "attachment_diagnostics": diagnostics,
        "runtime": {"python": sys.version.split()[0], "numpy": np.__version__, "scipy": scipy.__version__},
        "sources_sha256": {name: sha256(Path(__file__).with_name(name)) for name in SOURCES},
    }


def qualify(cases, checks):
    event_cases = [case for case in cases.values() if case["reference_events"]]
    no_event_cases = [case for case in cases.values() if not case["reference_events"]]
    complete = sum(any(left[1] == -1 and right[1] == 1 for left, right in zip(history, history[1:]))
                   for history in (case["reference_events"] for case in event_cases))
    return {
        "basis_physics": all(checks.values()),
        "reference_refinement": all(case["reference_qualified"] for case in cases.values()),
        "coverage_two_event_cases": complete >= THRESHOLDS["min_event_cases"],
        "no_small_false_events": (not cases["small_03mm"]["reference_events"] and
                                  not any(case["results"]["attachment"]["events"] for case in no_event_cases)),
        "event_f1": bool(event_cases) and all(case["results"]["attachment"]["f1"] >= THRESHOLDS["event_f1"]
                                              for case in event_cases),
    }


def run(directory, frozen, physical):
    target = directory / "evaluation"
    if target.exists():
        raise ValueError("This frozen study already has an evaluation")
    modal = np.asarray(physical["mass_normalized_basis"])
    bases = {"baseline": modal[:, frozen["baseline_modes"]],
             "cable_selected": modal[:, frozen["cable_selected_modes"]],
             "attachment": np.asarray(frozen["attachment_basis"])}
    with TemporaryDirectory(dir=directory, prefix=".study-") as scratch:
        staged = Path(scratch) / "evaluation"
        staged.mkdir()
        cases = {}
        for name, fields in frozen["initial_q_m"].items():
            cases[name] = compare_case(np.asarray(fields), physical, bases, staged / f"{name}.csv")
            print(f"Evaluated {name}", flush=True)
        grades = qualify(cases, frozen["attachment_diagnostics"]["checks"])
        report = {
            "contract_sha256": sha256(directory / "contract.json"),
            "scope": "Independent zero-voltage passive mechanics with mass-projected ROM initial conditions",
            "gates": grades, "passed": all(grades.values()), "cases": cases,
        }
        (staged / "verification.json").write_text(json.dumps(report, indent=2, allow_nan=False) + "\n")
        staged.rename(target)
    print(json.dumps({"gates": grades}, indent=2))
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
        raise ValueError("Frozen attachment basis, source or runtime changed before scoring")
    return run(directory, frozen, physical)


if __name__ == "__main__":
    raise SystemExit(main())
