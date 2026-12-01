"""Stress-test a causal charge-based local forecast on archived nonlinear passive runs."""

import argparse
import csv
import json
from pathlib import Path

import numpy as np

from cable_charge_observability_study import (
    CHARGE_NOISE_STD, FORECAST_STEPS, MONTE_CARLO_SEED, PERCENTILE_95, PERIOD, PLANT,
    history_operator, local_dynamics, posterior,
)
from reduced_cable_inertia_study import enriched_basis
from reduced_cable_replay import DT, TIMES, cable_trial
from reduced_fixture_screen import charge, evaluate
from run import ROOT, sha256, under


PASSIVE_CASES = ("large_90mm", "large_106mm")
HISTORY_STEPS = (10, 20)
NEAR_SWITCH_N = .15
INNOVATION_LIMIT = 3.
GATES = {"minimum_near_switch_points": 12, "coverage": .90,
         "minimum_near_switch_availability": .30, "maximum_false_confident_fraction": .01}


def forecast(model, observed, history_steps):
    """Use each window's charge samples through the issue time; future input is zero."""
    design, offset = history_operator(model, np.zeros(history_steps + 1))
    covariance, _, _ = posterior(design)
    gain = (covariance @ design.T) / CHARGE_NOISE_STD**2
    lead = history_steps + FORECAST_STEPS
    target = model.cable_force_row @ np.linalg.matrix_power(model.transition, lead)
    half_width = PERCENTILE_95 * np.sqrt(target @ covariance @ target)
    issue_index = np.arange(history_steps, len(observed) - FORECAST_STEPS)
    histories = np.stack([observed[end - history_steps:end + 1].ravel() for end in issue_index])
    innovations = histories - offset
    mean = innovations @ gain.T
    residual = (innovations - mean @ design.T) / CHARGE_NOISE_STD
    normalized_rms = np.sqrt(np.mean(residual**2, axis=1))
    return issue_index, 1. + mean @ target, float(half_width), normalized_rms


def summarize(truth, means, widths, residuals):
    near = np.abs(truth) <= NEAR_SWITCH_N
    coverage = np.abs(truth - means) <= widths
    band_decides = np.abs(means) > widths
    accepted = band_decides & (residuals <= INNOVATION_LIMIT)
    incorrect = (truth > 0.) != (means > 0.)
    bands = {}
    for name, mask in (("all", np.ones(len(truth), dtype=bool)), ("near_switch", near)):
        samples = int(np.sum(mask))
        confident = int(np.sum(mask & band_decides))
        kept = int(np.sum(mask & accepted))
        false_confident = int(np.sum(mask & band_decides & incorrect))
        false_kept = int(np.sum(mask & accepted & incorrect))
        bands[name] = {"samples": samples, "coverage": float(np.mean(coverage[mask])) if samples else None,
                       "confident_before_residual_gate": confident, "false_confident_before_residual_gate": false_confident,
                       "confident_after_residual_gate": kept, "false_confident_after_residual_gate": false_kept,
                       "availability_after_residual_gate": kept / samples if samples else None,
                       "false_confident_fraction_after_residual_gate": false_kept / kept if kept else None}
    return bands


def read_passive_reference(source, name, case):
    path = source / "evaluation" / f"{name}.csv"
    if not case["reference_qualified"] or sha256(path) != case["csv_sha256"]:
        raise ValueError(f"{name}: archived reference does not match its qualifying receipt")
    with path.open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != len(TIMES) or any(float(row["actual_voltage_v"]) != 0. for row in rows):
        raise ValueError(f"{name}: expected a complete passive reference")
    np.testing.assert_allclose([float(row["time_s"]) for row in rows], TIMES, atol=1e-14, rtol=0.)
    return np.array([[float(row[f"reference_{k}_m"]) for k in ("ax", "ay", "bx", "by")] for row in rows])


def experiment(source, physical):
    receipt = source / "evaluation" / "verification.json"
    archived = json.loads(receipt.read_text())
    if archived["contract_sha256"] != sha256(source / "contract.json"):
        raise ValueError("Archived replay contract and receipt disagree")
    cb, _ = enriched_basis(physical)
    rng = np.random.default_rng(MONTE_CARLO_SEED + 1)
    stride = round(PERIOD / DT)
    logs = {}
    for name in PASSIVE_CASES:
        reference = read_passive_reference(source, name, archived["cases"][name])[::stride]
        noiseless = np.stack([charge(q, 0., second_sensor=True)[0] for q in reference])
        measured = noiseless + rng.normal(0., CHARGE_NOISE_STD, noiseless.shape)
        logs[name] = measured, cable_trial(reference)

    summaries, ledger = [], []
    for channels in (1, 2):
        model = local_dynamics(physical, cb, 1., channels)
        for steps in HISTORY_STEPS:
            outputs = []
            for name, (measured, reference) in logs.items():
                issue, mean, width, residual = forecast(model, measured[:, :channels], steps)
                truth = reference[issue + FORECAST_STEPS]
                outputs.append((truth, mean, np.full(len(truth), width), residual))
                ledger.extend((name, channels, steps * PERIOD, i * PERIOD, (i + FORECAST_STEPS) * PERIOD,
                               y, m, width, r) for i, y, m, r in zip(issue, truth, mean, residual))
            measures = summarize(*(np.concatenate(fields) for fields in zip(*outputs)))
            near = measures["near_switch"]
            fraction = near["false_confident_fraction_after_residual_gate"]
            checks = {"event_neighborhood_coverage": near["samples"] >= GATES["minimum_near_switch_points"] and
                      near["coverage"] >= GATES["coverage"],
                      "available_near_switch": near["samples"] > 0 and
                      near["availability_after_residual_gate"] >= GATES["minimum_near_switch_availability"],
                      "false_confident_fraction": fraction is not None and fraction <= GATES["maximum_false_confident_fraction"]}
            summaries.append({"charge_channels": channels, "history_s": steps * PERIOD,
                              "metrics": measures, "gates": checks, "passed": all(checks.values())})
    return {"scope": "causal local-model forecast stress test with synthetic charge from archived nonlinear passive references",
            "reference_receipt_sha256": sha256(receipt), "cases": list(PASSIVE_CASES),
            "holdout_csv_sha256": {name: archived["cases"][name]["csv_sha256"] for name in PASSIVE_CASES},
            "sources_sha256": {name: sha256(Path(__file__).with_name(name)) for name in
                               (Path(__file__).name, "cable_charge_observability_study.py", "reduced_fixture_screen.py",
                                "reduced_cable_inertia_study.py", "reduced_cable_replay.py")},
            "lead_time_s": PERIOD * FORECAST_STEPS, "near_switch_n": NEAR_SWITCH_N,
            "innovation_rms_threshold_in_noise_std": INNOVATION_LIMIT,
            "synthetic_noise_seed": MONTE_CARLO_SEED + 1, "thresholds": GATES,
            "configurations": summaries, "passed": any(row["passed"] for row in summaries)}, ledger


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("replay", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    source = under(args.replay, ROOT / "artifacts")
    destination = under(args.output, ROOT / "artifacts")
    report, ledger = experiment(source, evaluate(PLANT))
    destination.mkdir(parents=True)
    csv_path = destination / "forecasts.csv"
    with csv_path.open("x", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(("case", "charge_channels", "history_s", "issue_time_s", "target_time_s",
                         "reference_trial_n", "mean_trial_n", "half_width_95_n", "charge_residual_rms_in_noise_std"))
        writer.writerows(ledger)
    report["forecast_csv_sha256"] = sha256(csv_path)
    (destination / "verification.json").write_text(json.dumps(report, indent=2, allow_nan=False) + "\n")
    for item in report["configurations"]:
        print(item["charge_channels"], item["history_s"], item["metrics"]["near_switch"])
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
