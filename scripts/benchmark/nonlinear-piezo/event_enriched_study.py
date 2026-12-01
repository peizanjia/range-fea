"""Pre-register and evaluate two-coordinate charge/state reconstruction."""

import argparse
import csv
import json
from pathlib import Path
from tempfile import TemporaryDirectory

import numpy as np

from event_observer import replay
from event_predictors import trial_tension
from event_study import VARIANTS, events, fine_reference, matches, score_inputs
from event_two_mode import predict
from run import ROOT, sha256, under


def identity(root):
    return {
        "base_contract_sha256": sha256(root / "event-study-contract.json"),
        "sources": {name: sha256(Path(__file__).with_name(name)) for name in
                    ("event_enriched_study.py", "event_two_mode.py", "event_observer.py")},
        "observer": "causal two-coordinate charge EKF with known X=0 and velocities=0 at launch",
        "coordinates": "complete two-coordinate model on this synthetic two-DOF plant",
    }


def write_json(path, value, mode="w"):
    with path.open(mode) as stream:
        json.dump(value, stream, indent=2, allow_nan=False)
        stream.write("\n")


def evaluate_case(writer, plant, trace, observer, amplitude, contract):
    fine, refinement, native_gap = fine_reference(trace, amplitude, plant, contract)
    stride = plant["controlEveryFESteps"]
    ends = stride * (len(observer["chargeC"])-1)
    accepted = trace["appliedV"]
    states = replay(observer["chargeC"], accepted[:ends+1:stride], accepted[1:ends+1])
    horizon = contract["forecast_steps"]
    tension = trial_tension(fine[:, :2])
    squared_errors = {name: [] for name in VARIANTS}
    counts = {name: np.zeros(3, dtype=int) for name in VARIANTS}
    for tick, left in enumerate(range(0, len(fine)-horizon, stride)):
        right = left + horizon + 1
        forecast = predict(plant, states[tick], accepted[left+1:right])
        expected = events(tension[left:right] > 0)
        predicted_tension = {name: trial_tension(forecast[name][:, :2]) for name in VARIANTS}
        target = fine[left:right, 1]
        for name in VARIANTS:
            counts[name] += matches(expected, events(predicted_tension[name] > 0),
                                    contract["event_tolerance_steps"])
            if expected:
                squared_errors[name].append(float(np.mean((forecast[name][1:, 1]-target[1:])**2)))
        for ordinal, step in enumerate(range(left, right)):
            writer.writerow((amplitude, left, step, trace["timeS"][step], bool(expected),
                             accepted[step], trace["qY"][step], target[ordinal], tension[step],
                             *(forecast[name][ordinal, 1] for name in VARIANTS),
                             *(predicted_tension[name][ordinal] for name in VARIANTS)))
    native = np.column_stack([trace[name][:ends+1:stride] for name in ("qX", "qY", "vX", "vY")])
    error = states - native
    return {
        "reference_events": events(tension > 0),
        "estimator_events_fe_step": [(stride * tick, direction)
                                    for tick, direction in events(trial_tension(states[:, :2]) > 0)],
        "state_estimator_rms_components": np.sqrt(np.mean(error**2, axis=0)).tolist(),
        "native_reference_peak_components": native_gap,
        "reference_halving_peak_components": refinement,
        "event_window_count": len(squared_errors["event"]),
        "event_window_mse_m2": {name: float(np.mean(values)) if values else None
                                for name, values in squared_errors.items()},
        "event_matching": {name: matches.tolist() for name, matches in counts.items()},
    }


def evaluate(root, frozen, cases, base):
    target = root / "evaluation-two-coordinate"
    if target.exists():
        raise ValueError(f"Evaluation already exists: {target}")
    with TemporaryDirectory(prefix=".enriched-study-", dir=root) as work:
        staged = Path(work) / "evaluation"
        staged.mkdir()
        csv_path = staged / "event-forecasts.csv"
        summary = {}
        with csv_path.open("x", newline="") as stream:
            writer = csv.writer(stream)
            writer.writerow(("amplitude_mm", "left_step", "sample_step", "time_s", "window_has_event",
                             "applied_v", "native_y_m", "reference_y_m", "trial_tension_n",
                             *(f"{name}_y_m" for name in VARIANTS),
                             *(f"{name}_trial_tension_n" for name in VARIANTS)))
            for amplitude, (group, plant, trace, observer, digests) in cases.items():
                summary[amplitude] = evaluate_case(writer, plant, trace, observer, amplitude, base)
                summary[amplitude].update(group=group, source_sha256=digests)
                print(f"Scored {amplitude} mm ({group})", flush=True)
        holdout = base["holdout_amplitude_mm"]
        events_cases = [summary[amplitude] for amplitude in holdout
                        if summary[amplitude]["event_window_count"]]
        if not events_cases:
            raise ValueError("No held-out forecast window contains a reference event")
        rms = {name: float(np.sqrt(np.mean([case["event_window_mse_m2"][name]
                                           for case in events_cases]))) for name in VARIANTS}
        reductions = {name: float(1-rms["event"]/rms[name]) if rms[name] else None
                      for name in ("fixed", "current", "locked")}
        f1 = []
        for amplitude in holdout:
            tp, fp, fn = summary[amplitude]["event_matching"]["event"]
            if 2 * tp + fp + fn:
                f1.append(2 * tp / (2 * tp + fp + fn))
        macro_f1 = float(np.mean(f1))
        gates = {
            "rms_improvement_vs_fixed": reductions["fixed"] is not None
                and reductions["fixed"] >= base["min_rms_reduction_vs_fixed"],
            "rms_improvement_vs_current": reductions["current"] is not None
                and reductions["current"] >= base["min_rms_reduction_vs_current"],
            "event_macro_f1": macro_f1 >= base["min_event_f1"],
            "small_anchor_no_false_event": summary[1]["event_matching"]["event"] == [0, 0, 0],
        }
        coverage = {
            "includes_no_event": len(events_cases) < len(holdout),
            "includes_a_slack_retaut_pair": any(len(case["reference_events"]) >= 2 for case in events_cases),
            "includes_repeated_slack_cycles": any(len(case["reference_events"]) >= 3 for case in events_cases),
        }
        result = {
            "contract_sha256": sha256(frozen), "forecast_csv_sha256": sha256(csv_path),
            "gates": gates, "tested_coverage": coverage, "predictor_gates_passed": all(gates.values()),
            "full_plan_passed": all(gates.values()) and all(coverage.values()),
            "equal_case_event_window_rms_m": rms, "event_rms_reduction": reductions,
            "event_macro_f1": macro_f1, "cases": summary,
        }
        write_json(staged / "event-study-verification.json", result)
        staged.rename(target)
    print(json.dumps({key: value for key, value in result.items() if key != "cases"}, indent=2))
    return result["full_plan_passed"]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("freeze", "score"))
    parser.add_argument("directory", type=Path)
    options = parser.parse_args()
    root = under(options.directory, ROOT / "artifacts")
    frozen = root / "event-enrichment-contract.json"
    if options.operation == "freeze":
        write_json(frozen, identity(root), "x")
        return 0
    if identity(root) != json.loads(frozen.read_text()):
        raise ValueError("Two-coordinate observer or predictor changed after freezing")
    base = json.loads((root / "event-study-contract.json").read_text())
    return 0 if evaluate(root, frozen, score_inputs(root, base), base) else 1


if __name__ == "__main__":
    raise SystemExit(main())
