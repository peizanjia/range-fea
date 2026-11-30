"""Freeze and score the cable-event forecast benchmark from accepted native traces."""

import argparse
import csv
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

import numpy as np
import scipy

from event_predictors import predict, project_and_basis, trial_tension
from robust import Case, advance
from run import ROOT, sha256, under
from verify import fixed_tangent, read_trace, verify_charge_observer


VARIANTS = ("fixed", "current", "event", "locked")
PHYSICS_FIELDS = ("M", "C", "K", "B", "V0", "dofs", "inputs", "outputs",
                  "members", "nodes", "backgroundForce", "configuration")


def events(taut):
    change = np.diff(np.asarray(taut, dtype=np.int8))
    return [(int(i) + 1, int(change[i])) for i in np.flatnonzero(change)]


def matches(reference, forecast, tolerance):
    """Maximum one-to-one matching of same-direction events on a uniform grid."""
    hits = 0
    for direction in (-1, 1):
        positions = iter(i for i, sign in forecast if sign == direction)
        candidate = next(positions, None)
        for actual, sign in reference:
            if sign != direction:
                continue
            while candidate is not None and candidate < actual - tolerance:
                candidate = next(positions, None)
            if candidate is not None and candidate <= actual + tolerance:
                hits += 1
                candidate = next(positions, None)
    return np.array([hits, len(forecast) - hits, len(reference) - hits], dtype=int)


def load_case(directory, amplitude):
    identity = directory / "identities.json"
    receipt = json.loads(identity.read_text())
    files = ("mpc.csv", "mpc-observer.csv", "mpc-export.json", "mpc-fixture.json")
    digests = {"identities.json": sha256(identity)}
    for name in files:
        path = directory / name
        digest = sha256(path)
        if path.is_symlink() or receipt["verified_outputs"].get(str(path.resolve())) != digest:
            raise ValueError(f"{path}: source differs from native run receipt")
        digests[name] = digest
    plant = json.loads((directory / "mpc-export.json").read_text())
    fixture = json.loads((directory / "mpc-fixture.json").read_text())
    trace = read_trace(directory / "mpc.csv")
    observer = read_trace(directory / "mpc-observer.csv")
    dt, stride = plant["dt"], plant["controlEveryFESteps"]
    if (fixture["initialDisplacementM"] != amplitude / 1000 or plant["steps"] != 600
            or dt != .01 or stride != 5 or plant["design"]["selectedModes"] != [0]
            or fixture["fullMechanicalDOFs"] != 2
            or plant["configuration"]["controller"]["stateSource"] != "sensor_only"):
        raise ValueError(f"{directory}: unexpected case or controller")
    np.testing.assert_array_equal(trace["step"], np.arange(601))
    np.testing.assert_allclose(trace["timeS"], np.arange(601)*dt, rtol=0, atol=1e-15)
    np.testing.assert_allclose(trace["qY"][0], amplitude / 1000, rtol=0, atol=1e-15)
    voltage = trace["appliedV"]
    if max(abs(voltage)) > 3 + 1e-12 or max(abs(np.diff(voltage))) > .1 + 1e-12:
        raise ValueError(f"{directory}: accepted voltage outside the declared envelope")
    q = np.column_stack((trace["qX"], trace["qY"]))
    tension = trial_tension(q)
    if np.any((abs(tension) > 1e-10) & ((tension > 0) != trace["cableTaut"])):
        raise ValueError(f"{directory}: native branch disagrees with signed trial force")
    verify_charge_observer(directory, "mpc", trace, plant, np.arange(1, 601, stride))
    return plant, trace, observer, digests


def physical_signature(plant):
    return {name: plant[name] for name in PHYSICS_FIELDS}


def analysis_identity():
    sources = [Path(__file__).with_name(name) for name in
               ("event_study.py", "event_predictors.py", "verify.py", "robust.py", "rom.py", "run.py")]
    sources.extend(ROOT / "src/range-workflow/python/range_workflow" / name
                   for name in ("piezo_design.py", "piezo_control_design.py"))
    return {
        "sources": {str(path.relative_to(ROOT)): sha256(path) for path in sources},
        "python": {"version": sys.version.split()[0], "sha256": sha256(Path(sys.executable))},
        "numpy": np.__version__, "scipy": scipy.__version__,
    }


def native_identity(directory, amplitude):
    receipt = json.loads((directory / "identities.json").read_text())
    if receipt["execution"] != "native-sensor-only-mpc" or receipt["amplitudeMm"] != amplitude:
        raise ValueError(f"{directory}: wrong native benchmark producer")
    return {"native_build": receipt["native_build"], "python_inputs": receipt["python_inputs"]}


def case_directory(root, group, amplitude):
    return root / group / f"mm-{amplitude:03d}"


def freeze(root, calibration, holdouts):
    if (len(set(holdouts)) != len(holdouts) or len(holdouts) < 8
            or set(holdouts).intersection(calibration) or not {1, 100}.issubset(calibration)
            or not all(1 <= amplitude <= 100 for amplitude in calibration + holdouts)):
        raise ValueError("Declare disjoint 1–100 mm cases, with both anchors and at least eight holdouts")
    results = {}
    for amplitude in sorted(set(calibration)):
        directory = case_directory(root, "calibration", amplitude)
        plant, trace, _, digests = load_case(directory, amplitude)
        signature = physical_signature(plant)
        version = native_identity(directory, amplitude)
        if results and (signature != reference or version != producer):
            raise ValueError("Calibration changed the plant, MPC recipe or native executable")
        reference = signature
        producer = version
        results[str(amplitude)] = {"events": events(trace["cableTaut"]), "source_sha256": digests}
    contract = {
        "schema": 1, "calibration": results, "holdout_amplitude_mm": sorted(holdouts),
        "plant_and_controller": reference, "forecast_steps": 50, "event_tolerance_steps": 2,
        "analysis_identity": analysis_identity(), "native_identity": producer,
        "min_rms_reduction_vs_fixed": .20, "min_rms_reduction_vs_current": .10, "min_event_f1": .80,
        "reference_substeps": [32, 64], "reference_position_peak_tolerance_m": 1e-7,
        "reference_velocity_peak_tolerance_m_per_s": 1e-6,
    }
    with (root / "event-study-contract.json").open("x") as stream:
        json.dump(contract, stream, indent=2, allow_nan=False)
        stream.write("\n")


def fine_reference(trace, amplitude, plant, contract):
    histories = []
    dt = plant["dt"]
    case = Case("constant parameter reference", displacement=amplitude / 1000)
    for subdivisions in contract["reference_substeps"]:
        state = np.array([trace[key][0] for key in ("qX", "qY", "vX", "vY")])
        rows = [state]
        for i, voltage in enumerate(trace["appliedV"][1:]):
            state = advance(state, voltage, i * dt, dt, case, subdivisions)
            rows.append(state)
        histories.append(np.array(rows))
    coarse, fine = histories
    gaps = np.max(abs(fine-coarse), axis=0)
    if (max(gaps[:2]) > contract["reference_position_peak_tolerance_m"]
            or max(gaps[2:]) > contract["reference_velocity_peak_tolerance_m_per_s"]):
        raise ValueError(f"{amplitude} mm: reference step refinement did not pass: {gaps}")
    native = np.column_stack([trace[key] for key in ("qX", "qY", "vX", "vY")])
    return fine, gaps.tolist(), np.max(abs(fine-native), axis=0).tolist()


def score_case(writer, plant, trace, observer, amplitude, contract):
    fine, refinement, native_gap = fine_reference(trace, amplitude, plant, contract)
    basis, mass = project_and_basis(plant)
    horizon = contract["forecast_steps"]
    reference_tension = trial_tension(fine[:, :2])
    reference_events = events(reference_tension > 0)
    q_native = np.column_stack((trace["qX"], trace["qY"]))
    q_projected = np.outer(q_native @ (mass @ basis), basis)
    q_estimated = np.outer(observer["modalDisplacement"], basis)
    control_indices = np.arange(len(q_estimated)) * plant["controlEveryFESteps"]
    scores = {name: np.zeros(3, dtype=int) for name in VARIANTS}
    squared_errors = {name: [] for name in VARIANTS}
    for tick, left in enumerate(range(0, len(fine)-horizon, plant["controlEveryFESteps"])):
        right = left + horizon + 1
        initial = np.array([observer["modalDisplacement"][tick], observer["modalVelocity"][tick]])
        voltage = trace["appliedV"][left+1:right]
        forecast = predict(plant, initial, voltage)
        reference = reference_tension[left:right]
        expected = events(reference > 0)
        targets = fine[left:right, 1]
        predictions = {name: forecast[name][:, 0, None]*basis for name in VARIANTS}
        tensions = {name: trial_tension(q) for name, q in predictions.items()}
        full_tangent = fixed_tangent(plant, np.outer(initial, basis).ravel(), voltage, plant["dt"])
        for name in VARIANTS:
            scores[name] += matches(expected, events(tensions[name] > 0), contract["event_tolerance_steps"])
            if expected:
                squared_errors[name].append(float(np.mean((predictions[name][1:, 1]-targets[1:])**2)))
        time_to_next = next((step - left for step, _ in reference_events if step > left), None)
        for index, step in enumerate(range(left, right)):
            writer.writerow((amplitude, left, step, trace["timeS"][step], time_to_next, bool(expected),
                             trace["appliedV"][step], trace["qY"][step], targets[index], reference[index],
                             full_tangent[index, 1], *(predictions[name][index, 1] for name in VARIANTS),
                             *(tensions[name][index] for name in VARIANTS)))
    return {"fine_reference_component_refinement_peaks": refinement,
            "native_vs_fine_reference_component_peaks": native_gap,
            "fine_reference_events": reference_events,
            "native_events": events(trace["cableTaut"]),
            "projected_native_events": events(trial_tension(q_projected) > 0),
            "estimated_events_fe_step": [(int(control_indices[i]), direction)
                                          for i, direction in events(trial_tension(q_estimated) > 0)],
            "control_tick_projection_y_rms_m": float(
                np.sqrt(np.mean((q_projected[control_indices, 1] - q_native[control_indices, 1])**2))),
            "control_tick_estimation_y_rms_m": float(
                np.sqrt(np.mean((q_estimated[:, 1] - q_projected[control_indices, 1])**2))),
            "event_windows": len(squared_errors["event"]),
            "event_window_mse_m2": {name: float(np.mean(rows)) if rows else None
                                    for name, rows in squared_errors.items()},
            "event_matching": {name: counts.tolist() for name, counts in scores.items()}}


def score_inputs(root, contract):
    held_out = contract["holdout_amplitude_mm"]
    inputs = {}
    if analysis_identity() != contract["analysis_identity"]:
        raise ValueError("The analysis implementation or runtime changed after freezing")
    for amplitude in [1, 100, *held_out]:
        group = "holdout" if amplitude in held_out else "calibration"
        directory = case_directory(root, group, amplitude)
        if native_identity(directory, amplitude) != contract["native_identity"]:
            raise ValueError(f"{amplitude} mm: native build or runtime changed after freezing")
        plant, trace, observer, digests = load_case(directory, amplitude)
        if physical_signature(plant) != contract["plant_and_controller"]:
            raise ValueError(f"{amplitude} mm: plant or controller changed after freezing")
        if group == "calibration" and digests != contract["calibration"][str(amplitude)]["source_sha256"]:
            raise ValueError(f"{amplitude} mm: sentinel source changed after freezing")
        inputs[amplitude] = (group, plant, trace, observer, digests)
    return inputs


def evaluate(csv_path, contract_path, contract, inputs):
    held_out = contract["holdout_amplitude_mm"]
    cases = {}
    with csv_path.open("x", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(("amplitude_mm", "left_step", "sample_step", "time_s", "steps_to_next_event",
                         "window_has_event", "applied_v", "native_y_m", "reference_y_m", "trial_tension_n",
                         "fixed_full_y_m", *(f"{key}_y_m" for key in VARIANTS),
                         *(f"{key}_trial_tension_n" for key in VARIANTS)))
        for amplitude, (group, plant, trace, observer, digests) in inputs.items():
            case = score_case(writer, plant, trace, observer, amplitude, contract)
            case.update(group=group, sources=digests)
            cases[amplitude] = case
    has_event = [cases[a] for a in held_out if cases[a]["event_windows"]]
    if not has_event:
        raise ValueError("No held-out forecast window contains a reference event")
    rms = {name: float(np.sqrt(np.mean([case["event_window_mse_m2"][name] for case in has_event])))
           for name in VARIANTS}
    hits, false, missed = np.sum([cases[a]["event_matching"]["event"] for a in held_out], axis=0)
    f1 = float(2 * hits / (2 * hits + false + missed))
    by_case_f1 = {}
    for amplitude in held_out:
        tp, fp, fn = cases[amplitude]["event_matching"]["event"]
        if 2 * tp + fp + fn:
            by_case_f1[amplitude] = 2 * tp / (2 * tp + fp + fn)
    macro_f1 = float(np.mean(list(by_case_f1.values())))
    reductions = {name: float(1-rms["event"]/rms[name]) if rms[name] else None
                  for name in ("fixed", "current", "locked")}
    outcomes = {
        "covers_no_event_and_repeated_events": len(has_event) < len(held_out)
            and any(len(case["fine_reference_events"]) >= 3 for case in has_event),
        "rms_improvement_vs_fixed": reductions["fixed"] is not None
            and reductions["fixed"] >= contract["min_rms_reduction_vs_fixed"],
        "rms_improvement_vs_current": reductions["current"] is not None
            and reductions["current"] >= contract["min_rms_reduction_vs_current"],
        "event_macro_f1": macro_f1 >= contract["min_event_f1"],
        "small_anchor_no_false_event": cases[1]["event_matching"]["event"] == [0, 0, 0],
    }
    result = {
        "scope": "offline same-applied-voltage forecast from accepted charge-observer corrections",
        "event_metric": "same-direction crossings inferred from predicted displacement, not branch-schedule telemetry",
        "contract_sha256": sha256(contract_path), "forecast_csv_sha256": sha256(csv_path),
        "analysis_identity": contract["analysis_identity"],
        "cases": cases, "equal_case_event_window_rms_m": rms,
        "event_rms_reduction": reductions, "event_micro_f1": f1, "event_macro_f1": macro_f1,
        "event_f1_by_case": by_case_f1, "gates": outcomes, "passed": all(outcomes.values()),
    }
    return result


def score(root):
    contract_path = root / "event-study-contract.json"
    contract = json.loads(contract_path.read_text())
    target = root / "evaluation"
    if target.exists():
        raise ValueError(f"Evaluation already exists: {target}")
    inputs = score_inputs(root, contract)
    with TemporaryDirectory(prefix=".event-study-", dir=root) as work:
        staged = Path(work) / "evaluation"
        staged.mkdir()
        result = evaluate(staged / "event-forecasts.csv", contract_path, contract, inputs)
        (staged / "event-study-verification.json").write_text(
            json.dumps(result, indent=2, allow_nan=False) + "\n")
        staged.rename(target)
    print(json.dumps({key: result[key] for key in ("equal_case_event_window_rms_m", "event_rms_reduction",
                                                   "event_macro_f1", "gates", "passed")}, indent=2))
    return result["passed"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="operation", required=True)
    freeze_args = sub.add_parser("freeze")
    freeze_args.add_argument("directory", type=Path)
    freeze_args.add_argument("--calibration-mm", type=int, nargs="+", required=True)
    freeze_args.add_argument("--holdout-mm", type=int, nargs="+", required=True)
    sub.add_parser("score").add_argument("directory", type=Path)
    options = parser.parse_args()
    root = under(options.directory, ROOT / "artifacts")
    if options.operation == "freeze":
        freeze(root, options.calibration_mm, options.holdout_mm)
        return 0
    return 0 if score(root) else 1


if __name__ == "__main__":
    raise SystemExit(main())
