"""Test a three-coordinate basis whose mass projection preserves the cable endpoint."""

import argparse
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

import numpy as np
import scipy

from reduced_cable_attachment_study import attachment_basis
from reduced_cable_inertia_study import (
    PLANT, SOURCES, THRESHOLDS, REFERENCE_TOLERANCES, REFINEMENT_TOLERANCES,
    compare_case, enriched_basis, qualify,
)
from reduced_cable_replay import DT, TIMES
from reduced_fixture_screen import evaluate
from run import ROOT, sha256, under


CASES = {
    "small_06mm_voltage": ((.001, .006, -.004, .003), .09, .67, .27),
    "large_91mm": ((-.004, .091, .014, -.006), 0., .72, 0.),
    "large_101mm_voltage": ((.008, .101, -.012, .019), .13, .76, .85),
    "large_113mm": ((-.007, .113, .021, -.016), 0., .72, 0.),
}


def interface_basis(physical):
    mass = np.asarray(physical["M_kg"])
    stiffness = np.asarray(physical["K_N_per_m"])
    damping = np.asarray(physical["C_N_s_per_m"])
    recovery = -np.linalg.solve(stiffness[2:, 2:], stiffness[2:, :2])
    directions, values, _ = np.linalg.svd(recovery)
    if values[0] == 0. or values[1] > 1e-12 * values[0]:
        raise ValueError("A three-coordinate interface basis requires rank-one B recovery")
    raw = np.column_stack((np.eye(4)[:, :2], np.r_[0., 0., directions[:, 0]]))
    factor = np.linalg.cholesky(raw.T @ mass @ raw)
    basis = np.linalg.solve(factor, raw.T).T
    reduced_mass = basis.T @ mass @ basis
    projector = basis @ np.linalg.solve(reduced_mass, basis.T @ mass)
    endpoint_error = float(np.max(np.abs(projector[:2] - np.eye(4)[:2])))
    stiffness_reduced = basis.T @ stiffness @ basis
    static_expected = np.linalg.solve(stiffness, np.eye(4)[:, :2])
    static_actual = basis @ np.linalg.solve(stiffness_reduced, basis[:2].T)
    static_error = float(np.max(np.abs(static_expected - static_actual)))
    diagnostics = {
        "B_recovery_singular_values": values.tolist(), "endpoint_projection_error": endpoint_error,
        "static_A_error_m_per_n": static_error, "cartesian_B_recovery": recovery.tolist(),
        "checks": {
            "mass_normalized": bool(np.allclose(reduced_mass, np.eye(3), rtol=0., atol=1e-12)),
            "A_exact_under_mass_projection": endpoint_error < 1e-12,
            "static_A_loads_exact": static_error < 1e-12,
            "positive_projected_tangent": bool(np.linalg.eigvalsh(stiffness_reduced)[0] > 0),
            "passive_projected_damping": bool(np.linalg.eigvalsh(basis.T @ damping @ basis)[0] >= 0),
        },
    }
    return basis, diagnostics


def contract(physical):
    candidate, diagnostics = interface_basis(physical)
    attachment, _ = attachment_basis(physical)
    cb, cb_diagnostics = enriched_basis(physical)
    return {
        "schema": 1, "plant": PLANT.name, "sample_period_s": DT, "last_step": len(TIMES) - 1,
        "initial_velocity_m_per_s": [0.] * 4, "thresholds": THRESHOLDS,
        "integration_tolerances": [list(REFERENCE_TOLERANCES), list(REFINEMENT_TOLERANCES)],
        "voltage_waveform": "amplitude*sin(2*pi*frequency*t+phase)*sin(pi*t/duration)**2",
        "initialization": "mass projection for both scored candidates",
        "cases": {name: {"initial_displacement_m": list(q), "voltage": {"amplitude_v": amplitude,
                   "frequency_hz": frequency, "phase_rad": phase}} for name, (q, amplitude, frequency, phase) in CASES.items()},
        "basis_diagnostics": {"interface_mass": diagnostics, "cb_mass": cb_diagnostics},
        "bases": {"attachment_mass": attachment.tolist(), "cb_mass": cb.tolist(),
                  "interface_mass": candidate.tolist()},
        "runtime": {"python": sys.version.split()[0], "numpy": np.__version__, "scipy": scipy.__version__},
        "sources_sha256": {name: sha256(Path(__file__).with_name(name)) for name in (*SOURCES, Path(__file__).name)},
    }


def gates_for(cases, checks, name):
    # The frozen inertia grader's candidate slot is named cb_mass.
    selected = {case: {**result, "results": {"cb_mass": result["results"][name]}}
                for case, result in cases.items()}
    return qualify(selected, checks)


def score(directory, frozen, physical):
    destination = directory / "evaluation"
    if destination.exists():
        raise ValueError("This frozen study already has an evaluation")
    bases = {name: np.asarray(values) for name, values in frozen["bases"].items()}
    diagnostics = frozen["basis_diagnostics"]
    recovery = np.asarray(diagnostics["interface_mass"]["cartesian_B_recovery"])
    with TemporaryDirectory(dir=directory, prefix=".interface-") as scratch:
        staged = Path(scratch) / "evaluation"
        staged.mkdir()
        cases = {}
        for name, specification in frozen["cases"].items():
            cases[name] = compare_case(physical, specification, bases, recovery, staged / f"{name}.csv")
            print(f"Evaluated {name}", flush=True)
        gates = {name: gates_for(cases, diagnosis["checks"], name) for name, diagnosis in diagnostics.items()}
        report = {"scope": "independent prescribed-voltage replay of two three-coordinate bases",
                  "contract_sha256": sha256(directory / "contract.json"), "cases": cases, "gates": gates,
                  "passed": all(gates["interface_mass"].values())}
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
        raise ValueError("Frozen interface study, source or runtime changed before scoring")
    return score(directory, frozen, physical)


if __name__ == "__main__":
    raise SystemExit(main())
