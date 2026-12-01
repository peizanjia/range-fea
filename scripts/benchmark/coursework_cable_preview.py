"""Package frozen small/large cable forecasts for the desktop Coursework studies view."""

import argparse
import csv
import hashlib
import json
from pathlib import Path
from tempfile import TemporaryDirectory

from coursework_study import view


ROOT = Path(__file__).resolve().parents[2]
VARIANTS = ("fixed", "current", "event", "locked")


def digest(path):
    with path.open("rb") as source:
        return hashlib.file_digest(source, "sha256").hexdigest()


def source_json(path):
    if path.is_symlink():
        raise ValueError(f"Symlinked evidence source: {path}")
    return json.loads(path.read_bytes())


def read_anchor(root, report, amplitude):
    case = root / "calibration" / f"mm-{amplitude:03d}"
    path = case / "mpc.csv"
    native_hash = digest(path)
    if (path.is_symlink() or native_hash != report["cases"][str(amplitude)]["source_sha256"]["mpc.csv"]):
        raise ValueError(f"Accepted history differs from the archived scoring input: {path}")
    with path.open(newline="") as source:
        native = list(csv.DictReader(source))
    if len(native) != 601 or any(int(row["step"]) != index for index, row in enumerate(native)):
        raise ValueError(f"Incomplete accepted history: {path}")
    return native, native_hash


def window_rows(forecasts, native, left, horizon):
    rows = []
    for index, row in enumerate(forecasts):
        ordinal = int(row["sample_step"])
        record = native[ordinal]
        time = float(record["timeS"])
        y = float(record["qY"])
        voltage = float(record["appliedV"])
        if (ordinal != left+index or float(row["time_s"]) != time
                or float(row["native_y_m"]) != y or float(row["applied_v"]) != voltage):
            raise ValueError("Aligned forecast samples must match the selected native interval")
        rows.append([time, 1000*y, 1000*float(row["reference_y_m"]),
                     *(1000*float(row[f"{variant}_y_m"]) for variant in VARIANTS),
                     voltage, float(record["cableN"]), float(row["trial_tension_n"]),
                     float(row["event_trial_tension_n"]), ordinal, int(record["cableTaut"])])
    if len(rows) != horizon+1:
        raise ValueError("The common-input forecast window is incomplete")
    return rows


def closed_loop_view(root):
    study = root / "closed-loop"
    report_path = study / "qualification-verification.json"
    contract_path = study / "qualification-contract.json"
    report = source_json(report_path)
    if report["contractSha256"] != digest(contract_path):
        raise ValueError("Closed-loop report and contract differ")
    histories, input_hashes = {}, {}
    labels = {"fixed": "Fixed tangent", "current": "Current tangent",
              "event": "Event schedule", "locked": "Locked cable"}
    for variant in VARIANTS:
        case = study / "qualification/mm-100" / variant
        receipt_path = case / "identities.json"
        receipt = source_json(receipt_path)
        bound = report["cases"]["100"][variant]
        source = case / "external.csv"
        if (digest(receipt_path) != bound["receiptSha256"] or source.is_symlink()
                or receipt["verified_outputs"].get(str(source)) != digest(source)):
            raise ValueError(f"Closed-loop {variant} native inputs differ from the scored receipts")
        with source.open(newline="") as stream:
            values = list(csv.DictReader(stream))
        if len(values) != 601 or any(int(v["step"]) != i for i, v in enumerate(values)):
            raise ValueError(f"Closed-loop {variant} native time history is incomplete")
        histories[variant] = values
        input_hashes[variant] = receipt["verified_outputs"][str(source)]
    samples = []
    for index, accepted in enumerate(zip(*(histories[name] for name in VARIANTS))):
        time = float(accepted[0]["timeS"])
        if any(float(row["timeS"]) != time for row in accepted[1:]):
            raise ValueError("Closed-loop accepted clocks differ")
        samples.append([time, *(1000*float(row["qY"]) for row in accepted),
                        *(float(row["appliedV"]) for row in accepted),
                        *(float(row["cableN"]) for row in accepted), index])
    headers = ["Time", *(f"{labels[name]} Y" for name in VARIANTS),
               *(f"{labels[name]} voltage" for name in VARIANTS),
               *(f"{labels[name]} tension" for name in VARIANTS), "FE step"]
    units = ["s", *(["mm"]*4), *(["V"]*4), *(["N"]*4), "1"]
    qualified = "passed" if report["passed"] else "failed"
    gain = report["medianRmsReduction"]*100
    summary = ("Each controller receives its own charge feedback and applies its own voltage to nonlinear FE.\n"
               f"100 mm calibration anchor · 600 accepted steps. Held-out qualification {qualified}; "
               f"median Y RMS reduction {gain:+.2f}% versus fixed tangent.")
    result = view("100 mm · independent closed-loop FE", summary, headers, units, samples,
                  [[1, 2, 3, 4], [5, 6, 7, 8], [9, 10, 11, 12]])
    return result, {"reportSha256": digest(report_path), "acceptedHistories": input_hashes,
                    "gates": report["gates"], "qualificationPassed": report["passed"]}


def save_view_source(target, name, result, sources):
    source = target / name
    with source.open("x", newline="", encoding="utf-8") as out:
        writer = csv.writer(out)
        writer.writerow([f"{label} ({unit})" for label, unit in zip(result["headers"], result["units"])])
        writer.writerows(result["rows"])
    sources[source.name] = digest(source)


def package(root, output, include_closed_loop=False):
    evaluation = root / "evaluation-two-coordinate"
    report_path = evaluation / "event-study-verification.json"
    contract_path = root / "event-enrichment-contract.json"
    base_path = root / "event-study-contract.json"
    forecasts_path = evaluation / "event-forecasts.csv"
    report = source_json(report_path)
    base = source_json(base_path)
    contract = source_json(contract_path)
    if (forecasts_path.is_symlink() or report["contract_sha256"] != digest(contract_path)
            or contract["base_contract_sha256"] != digest(base_path)
            or report["forecast_csv_sha256"] != digest(forecasts_path)
            or report["predictor_gates_passed"] is not True):
        raise ValueError("The forecast files do not match the accepted enrichment evaluation")
    crossings = report["cases"]["100"]["reference_events"]
    if not crossings or crossings[0][1] != -1:
        raise ValueError("The large anchor must contain a reference slack event")
    plant_path = root / "calibration/mm-100/mpc-export.json"
    if digest(plant_path) != report["cases"]["100"]["source_sha256"]["mpc-export.json"]:
        raise ValueError("Control stride source differs from the archived scoring input")
    stride = source_json(plant_path)["controlEveryFESteps"]
    left = ((crossings[0][0]-1)//stride)*stride
    horizon = base["forecast_steps"]
    forecasts = {1: [], 100: []}
    with forecasts_path.open(newline="") as stream:
        for row in csv.DictReader(stream):
            amplitude = int(row["amplitude_mm"])
            if amplitude in forecasts and int(row["left_step"]) == left:
                forecasts[amplitude].append(row)

    manifests = {"forecastReportSha256": digest(report_path), "baseContractSha256": digest(base_path),
                 "enrichmentContractSha256": digest(contract_path),
                 "archivedForecastSha256": report["forecast_csv_sha256"],
                 "predictorGatesPassed": report["predictor_gates_passed"],
                 "testedCoverage": report["tested_coverage"], "windows": {}}
    views = []
    headers = ["Time", "Native FE", "Fine reference", "Fixed tangent", "Current tangent",
               "Event forecast", "Locked cable", "Applied voltage", "Native cable force",
               "Reference trial tension", "Event trial tension", "FE step", "Cable taut"]
    units = ["s", "mm", "mm", "mm", "mm", "mm", "mm", "V", "N", "N", "N", "1", "1"]
    with TemporaryDirectory(prefix=".cable-preview-", dir=output.parent) as work:
        target = Path(work) / "package"
        target.mkdir()
        sources = {}
        for amplitude in forecasts:
            native, native_hash = read_anchor(root, report, amplitude)
            rows = window_rows(forecasts[amplitude], native, left, horizon)
            summary = (f"Same accepted voltage · charge estimate at FE step {left}\n"
                       f"Model: {amplitude} mm initial displacement. This view shows one {horizon*10} ms "
                       "offline forecast from the estimate at the window start. A reference trial tension below zero means slack.")
            result = view(f"{amplitude} mm · forecast with common voltage", summary, headers, units, rows,
                          [[1, 3, 5, 6], [7], [8, 9, 10]])
            views.append(result)
            save_view_source(target, f"forecast-{amplitude:03d}mm.csv", result, sources)
            manifests["windows"][amplitude] = {"firstFeStep": left, "lastFeStep": left+horizon,
                                               "nativeHistorySha256": native_hash,
                                               "referenceEvents": report["cases"][str(amplitude)]["reference_events"]}
        if include_closed_loop:
            result, manifests["closedLoop"] = closed_loop_view(root)
            views.append(result)
            save_view_source(target, "closed-loop-100mm.csv", result, sources)

        verification = target / "verification.json"
        verification.write_text(json.dumps(manifests, allow_nan=False, indent=2)+"\n", encoding="utf-8")
        sources[verification.name] = digest(verification)
        bundle = {"schema": "range.coursework-results/v1", "kind": "nonlinear", "sources": sources, "views": views}
        (target / "cable-forecasts.json").write_text(json.dumps(bundle, ensure_ascii=False, allow_nan=False)+"\n",
                                                     encoding="utf-8")
        target.rename(output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("study", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--closed-loop", action="store_true", help="Include the separately scored native closed-loop run")
    args = parser.parse_args()
    study, output = args.study.resolve(), args.output.resolve()
    if (not study.is_relative_to(ROOT / "artifacts") or output.parent != study or output.exists()):
        parser.error("Use an artifacts study root and a new direct child directory for the package")
    package(study, output, args.closed_loop)


if __name__ == "__main__":
    main()
