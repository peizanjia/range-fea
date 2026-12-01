"""Freeze a cable-compliance modal pair, then qualify it on new passive cases."""

import argparse
import csv
from itertools import combinations
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

import numpy as np
import scipy

from event_study import events, matches
from reduced_cable_replay import DT, TIMES, cable_trial, trajectory
from reduced_fixture_screen import A, ANCHORS, CANDIDATES, GATES, charge, evaluate, observability
from run import ROOT, sha256, under


PLANT = next(candidate for candidate in CANDIDATES if candidate.name == "stiff_light_auxiliary")
DISPLACEMENTS = {
    "small_02mm": (0., .002, .0005, -.001),
    "lower_58mm": (.005, .058, -.008, .005),
    "large_82mm": (0., .082, .012, -.006),
    "large_95mm": (-.006, .095, -.014, .017),
}
THRESHOLDS = {"min_event_cases": 2, "event_f1": .8, "event_tolerance_steps": 2,
              "reference_position_m": 1e-7, "reference_velocity_m_per_s": 1e-6}


def cable_length_gradient():
    direction = A-ANCHORS[0]
    return np.r_[direction/np.linalg.norm(direction), 0., 0.]


def select_pair(physical):
    basis = np.array(physical["mass_normalized_basis"])
    damping = np.array(physical["modal_damping_matrix_per_s"])
    eigenvalues = np.square(2*np.pi*np.array(physical["frequency_Hz"]))
    actuator = np.array(physical["modal_actuator_coupling"])
    output = charge(np.zeros(4), 0.)[1] @ basis
    compliance = np.square(cable_length_gradient() @ basis)/eigenvalues
    scores = []
    for pair in combinations(range(4), 2):
        indices = list(pair)
        sensor = observability(eigenvalues[indices], damping[np.ix_(indices, indices)], output[:, indices])
        drive = actuator[indices]
        fraction = float(np.sum(drive**2)/np.sum(actuator**2))
        per_mode = (np.abs(drive)/np.max(np.abs(actuator))).tolist()
        eligible = (sensor["passed"] and fraction >= GATES["retained_actuator_fraction"]
                    and min(per_mode) >= GATES["each_retained_actuator_relative_magnitude"])
        scores.append({"modes": indices, "cable_compliance_fraction": float(np.sum(compliance[indices])/np.sum(compliance)),
                       "actuator_fraction": fraction, "each_relative_actuator": per_mode,
                       "observability_rank": sensor["rank"],
                       "observability_ratio": sensor["minimum_maximum_singular_ratio"], "eligible": eligible})
    eligible = [row for row in scores if row["eligible"]]
    if not eligible:
        raise ValueError("No two-mode pair satisfies the single-charge and actuator gates")
    selected = max(eligible, key=lambda row: (row["cable_compliance_fraction"], row["actuator_fraction"],
                                              tuple(-i for i in row["modes"])))
    return scores, selected["modes"]


def contract(physical):
    scores, pair = select_pair(physical)
    return {"schema": 1, "plant": PLANT.name, "sample_period_s": DT, "last_step": len(TIMES)-1,
            "actual_input_v": 0., "initial_velocity_m_per_s": [0.]*4,
            "initial_q_m": {key: list(value) for key, value in DISPLACEMENTS.items()},
            "selection": "linearized cable compliance, then actuator fraction, then lowest modal indices",
            "screen": scores, "thresholds": THRESHOLDS, "baseline_modes": [0, 1], "selected_modes": pair,
            "initial_condition": "each ROM starts from the mass projection of the same declared full initial state",
            "runtime": {"python": sys.version.split()[0], "numpy": np.__version__, "scipy": scipy.__version__},
            "sources_sha256": {name: sha256(Path(__file__).with_name(name)) for name in
                ("reduced_cable_basis_study.py", "reduced_cable_replay.py", "reduced_fixture_screen.py", "event_study.py")}}


def projection(history, mass, basis):
    return np.linalg.solve(basis.T@mass@basis, (history@mass@basis).T).T@basis.T


def classify(reference, trial):
    expected = events(cable_trial(reference) > 0)
    predicted = events(cable_trial(trial) > 0)
    tp, fp, fn = map(int, matches(expected, predicted, THRESHOLDS["event_tolerance_steps"]))
    f1 = 2*tp/(2*tp+fp+fn) if tp+fp+fn else None
    return {"events": predicted, "f1": f1, "true_positive": tp, "false_positive": fp, "false_negative": fn,
            "a_y_rms_error_m": float(np.sqrt(np.mean((reference[:, 1]-trial[:, 1])**2)))}


def compare_case(q0, physical, bases, destination):
    mass, damping, external = (np.array(physical[key]) for key in ("M_kg", "C_N_s_per_m", "equilibrium_external_force_N"))
    full, velocity, _ = trajectory(PLANT, q0, np.eye(4), mass, damping, external, refinest=True)
    coarse, coarse_velocity, _ = trajectory(PLANT, q0, np.eye(4), mass, damping, external)
    refinements = [float(np.max(np.abs(full-coarse))), float(np.max(np.abs(velocity-coarse_velocity)))]
    data = {"reference": full}
    for key, basis in bases.items():
        np.testing.assert_allclose(basis.T@mass@basis, np.eye(2), atol=1e-13, rtol=0.)
        data[key] = trajectory(PLANT, q0, basis, mass, damping, external, refinest=True)[0]
        data[key+"_oracle_projection"] = projection(full, mass, basis)
    with destination.open("x", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["time_s", "applied_v", *[f"{key}_a_y_m" for key in data],
                         *[f"{key}_trial_cable_tension_n" for key in data]])
        columns = [*(values[:, 1] for values in data.values()), *(cable_trial(q) for q in data.values())]
        writer.writerows(zip(TIMES, np.zeros(len(TIMES)), *columns))
    expected = events(cable_trial(full) > 0)
    events_agree = expected == events(cable_trial(coarse) > 0)
    return {"reference_events": expected, "reference_position_refinement_m": refinements[0],
            "reference_velocity_refinement_m_per_s": refinements[1],
            "reference_events_agree": events_agree,
            "reference_qualified": (events_agree and refinements[0] <= THRESHOLDS["reference_position_m"]
                                    and refinements[1] <= THRESHOLDS["reference_velocity_m_per_s"]),
            "results": {key: classify(full, values) for key, values in data.items() if key != "reference"},
            "csv_sha256": sha256(destination)}


def grade(cases):
    event_cases = [case for case in cases.values() if case["reference_events"]]
    no_event_cases = [case for case in cases.values() if not case["reference_events"]]
    complete = sum(any(left[1] == -1 and right[1] == 1 for left, right in zip(history, history[1:]))
                   for history in (case["reference_events"] for case in event_cases))
    return {"reference_refinement": all(case["reference_qualified"] for case in cases.values()),
            "coverage_two_event_cases": complete >= THRESHOLDS["min_event_cases"],
            "no_small_false_events": not (cases["small_02mm"]["reference_events"] or
                                         any(case["results"]["selected"]["events"] for case in no_event_cases)),
            "event_f1": bool(event_cases) and all(case["results"]["selected"]["f1"] >= THRESHOLDS["event_f1"]
                                                  for case in event_cases)}


def run(directory, frozen, physical):
    target = directory / "evaluation"
    if target.exists():
        raise ValueError("This frozen study already has an evaluation")
    with TemporaryDirectory(dir=directory, prefix=".study-") as scratch:
        staged = Path(scratch) / "evaluation"
        staged.mkdir()
        modal_basis = np.array(physical["mass_normalized_basis"])
        bases = {"baseline": modal_basis[:, frozen["baseline_modes"]], "selected": modal_basis[:, frozen["selected_modes"]]}
        cases = {}
        for name, fields in frozen["initial_q_m"].items():
            cases[name] = compare_case(np.array(fields), physical, bases, staged / f"{name}.csv")
            print(f"Evaluated {name}", flush=True)
        gates = grade(cases)
        report = {"contract_sha256": sha256(directory / "contract.json"),
                  "scope": "Independent passive mechanics and projection; online observer and native FE are separate gates",
                  "gates": gates, "passed": all(gates.values()), "pair": frozen["selected_modes"], "cases": cases}
        (staged / "verification.json").write_text(json.dumps(report, indent=2, allow_nan=False)+"\n")
        staged.rename(target)
    print(json.dumps({"pair": report["pair"], "gates": gates}, indent=2))
    return 0 if report["passed"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("freeze", "score"))
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    target = under(args.output, ROOT / "artifacts")
    physical = evaluate(PLANT)
    expected = contract(physical)
    receipt = target / "contract.json"
    if args.operation == "freeze":
        target.mkdir(parents=True)
        with receipt.open("x") as stream:
            stream.write(json.dumps(expected, indent=2, allow_nan=False)+"\n")
        return 0
    frozen = json.loads(receipt.read_text())
    if frozen != expected:
        raise ValueError("Frozen modal screen, source or runtime changed before scoring")
    return run(target, frozen, physical)


if __name__ == "__main__":
    raise SystemExit(main())
