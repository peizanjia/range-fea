"""Freeze and verify a matched, native nonlinear-FE controller comparison."""

import argparse
import csv
import json
import math
from pathlib import Path
import statistics

from run import ROOT, sha256, under


VARIANTS = ("fixed", "current", "event", "locked")
ANCHORS = (1, 100)
HELD_OUT = (53, 57, 68, 93)


def read_json(path):
    return json.loads(path.read_bytes())


def write_json(path, value):
    with path.open("x", encoding="utf-8") as out:
        json.dump(value, out, allow_nan=False, indent=2)
        out.write("\n")


def producer(receipt):
    result = {key: receipt[key] for key in ("native_build", "python_inputs")}
    for files in (result["native_build"]["compile_inputs"], result["python_inputs"]):
        for filename, digest in files.items():
            if sha256(Path(filename)) != digest:
                raise ValueError(f"Producer input changed: {filename}")
    return result


def verified_output(directory, receipt, name):
    file = directory / name
    digest = sha256(file)
    if file.is_symlink() or receipt["verified_outputs"].get(str(file.resolve())) != digest:
        raise ValueError(f"Missing or changed accepted evidence: {file}")
    return file


def freeze(root, seed, executable):
    if any((root / "qualification").glob("**/*")):
        raise ValueError("Freeze before generating any qualification cases")
    receipt = read_json(seed)
    identity = producer(receipt)
    if sha256(executable) != identity["native_build"]["executable_sha256"]:
        raise ValueError("The executable does not match the calibration producer")
    plant_config = read_json(verified_output(seed.parent, receipt, "external-connection.json"))
    expected = {"id": "coursework-cable-mpc", "version": "1"}
    if (receipt["execution"] not in ("native-external-charge-only-mpc", "native-external-charge-only-mpc-export")
            or receipt["amplitudeMm"] != 100
            or plant_config["algorithm"] != expected or plant_config["args"][4] != "fixed"):
        raise ValueError("Initial receipt must be the 100 mm fixed calibration or its export")
    export_path = Path(plant_config["args"][3])
    digest = sha256(export_path)
    if identity["python_inputs"].get(str(export_path)) != digest:
        raise ValueError("Control prediction plant was not bound by the run")
    contract = {
        "schemaVersion": 1,
        "purpose": "separate native nonlinear FE response to each charge-only MPC callback",
        "analysisSha256": sha256(Path(__file__)),
        "predictionPlant": {"path": str(export_path), "sha256": digest},
        "producer": identity,
        "executable": str(executable),
        "algorithm": expected,
        "variants": list(VARIANTS),
        "anchorMm": list(ANCHORS),
        "holdoutMm": list(HELD_OUT),
        "callbackBudgetMs": 50.,
        "minMedianRmsReduction": .05,
        "minWorstCaseRmsReduction": -.05,
        "maxMedianVoltageEffortIncrease": .10,
        "effortDefinition": "sum of squared actual right-boundary voltage times each accepted FE interval",
        "latencyDefinition": "native prepare, validate and commit at control boundaries; includes FE and transport",
    }
    write_json(root / "qualification-contract.json", contract)


def case_metrics(root, amplitude, variant, contract):
    directory = root / "qualification" / f"mm-{amplitude:03d}" / variant
    receipt = read_json(directory / "identities.json")
    if (receipt.get("execution") != "native-external-charge-only-mpc"
            or receipt["amplitudeMm"] != amplitude
            or {k: receipt[k] for k in contract["producer"]} != contract["producer"]):
        raise ValueError(f"Qualification producer differs from the contract: {directory}")
    configuration = read_json(verified_output(directory, receipt, "external-connection.json"))
    args = configuration["args"]
    if (configuration["algorithm"] != contract["algorithm"] or len(args) != 7
            or args[3:6] != [contract["predictionPlant"]["path"], variant, "--deadline-ms"]
            or float(args[6]) != contract["callbackBudgetMs"]):
        raise ValueError(f"Controller variant/compute budget changed: {directory}")
    checked = receipt["validation"]
    if (checked["acceptedSteps"] != 600 or checked["chargeSamples"] != 120
            or checked["peakAppliedVoltageV"] > 3+1e-12 or checked["peakAppliedStepDeltaV"] > .1+1e-12):
        raise ValueError(f"Native step, charge or voltage verification failed: {directory}")
    with verified_output(directory, receipt, "external.csv").open(newline="") as stream:
        rows = list(csv.DictReader(stream))
    if len(rows) != 601 or float(rows[0]["qY"]) != amplitude/1000.:
        raise ValueError(f"Accepted FE history is missing or has the wrong initial state: {directory}")
    verified_output(directory, receipt, "external-accepted.jsonl")
    rms = math.sqrt(math.fsum(float(row["qY"])**2 for row in rows)/len(rows))
    effort = math.fsum(float(row["appliedV"])**2*.01 for row in rows[1:])
    work = float(rows[-1]["electricalWorkJ"])-float(rows[0]["electricalWorkJ"])
    if not all(math.isfinite(v) for v in (rms, effort, work)):
        raise ValueError(f"Nonfinite closed-loop metric: {directory}")
    return {"apexRmsMm": 1000*rms, "appliedVoltageSquaredVs": effort,
            "signedElectricalWorkJ": work, "native": checked,
            "receiptSha256": sha256(directory / "identities.json")}


def gates(held_out, cases, contract):
    reduction, effort_change = {}, {}
    for amplitude in held_out:
        candidate = cases[amplitude]["event"]
        standard = cases[amplitude]["fixed"]
        if standard["apexRmsMm"] <= 0 or standard["appliedVoltageSquaredVs"] <= 1e-15:
            raise ValueError("Fixed comparator has no meaningful RMS or effort baseline")
        reduction[amplitude] = 1-candidate["apexRmsMm"]/standard["apexRmsMm"]
        effort_change[amplitude] = candidate["appliedVoltageSquaredVs"]/standard["appliedVoltageSquaredVs"]-1
    median, worst = statistics.median(reduction.values()), min(reduction.values())
    median_effort = statistics.median(effort_change.values())
    gate_results = {"medianRmsReduction": median >= contract["minMedianRmsReduction"],
                    "worstRmsReduction": worst >= contract["minWorstCaseRmsReduction"],
                    "medianVoltageEffortIncrease": median_effort <= contract["maxMedianVoltageEffortIncrease"]}
    return {"gates": gate_results, "passed": all(gate_results.values()),
            "medianRmsReduction": median, "worstRmsReduction": worst,
            "medianVoltageEffortIncrease": median_effort,
            "rmsReductionByAmplitude": reduction, "effortChangeByAmplitude": effort_change}


def score(root):
    contract_path = root / "qualification-contract.json"
    contract = read_json(contract_path)
    if (contract["analysisSha256"] != sha256(Path(__file__))
            or sha256(Path(contract["executable"])) != contract["producer"]["native_build"]["executable_sha256"]):
        raise ValueError("Analysis or native executable changed since freeze")
    producer(contract["producer"])
    cases = {amplitude: {variant: case_metrics(root, amplitude, variant, contract)
                         for variant in contract["variants"]}
             for amplitude in (*contract["anchorMm"], *contract["holdoutMm"])}
    outcome = gates(contract["holdoutMm"], cases, contract)
    write_json(root / "qualification-verification.json",
               {**outcome, "contractSha256": sha256(contract_path), "cases": cases})
    print(json.dumps(outcome, indent=2))
    return 0 if outcome["passed"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("freeze", "score"))
    parser.add_argument("directory", type=Path)
    parser.add_argument("--seed", type=Path)
    parser.add_argument("--executable", type=Path)
    args = parser.parse_args()
    root = under(args.directory, ROOT / "artifacts")
    if args.operation == "freeze":
        if args.seed is None or args.executable is None:
            parser.error("freeze requires --seed and --executable")
        freeze(root, under(args.seed, ROOT / "artifacts"), under(args.executable, ROOT / "build"))
        return 0
    return score(root)


if __name__ == "__main__":
    raise SystemExit(main())
