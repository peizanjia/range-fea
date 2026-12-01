"""Replay spatial, temporal and joint refinement with all paid probes charged."""

import argparse
import json
from pathlib import Path

from native_check import ROOT, sha256, under


MESHES = (8, 12, 16)
TIMESTEPS_US = (2500, 1250, 625)
LIMIT_FACTORS = (3., 6., 12.)


def rows(directory):
    receipt = json.loads((directory / "verification.json").read_bytes())
    contract = directory / "contract.json"
    if receipt["passed"] is not True or sha256(contract) != receipt["contractSha256"]:
        raise ValueError("Space-time budgeting requires a qualified kernel grid")
    candidates, assembly = {}, {}
    for h in MESHES:
        group = receipt["cases"][str(h)]
        assembly[h] = group["assemblyWallSeconds"] + group["modalReferenceWallSeconds"]
        for case in group["cases"]:
            k = round(case["dtS"]*1e6)
            folder = directory / f"h{h}-dt{k}us"
            for name, key in (("operators.dat", "inputSha256"), ("states.csv", "stateSha256"),
                              ("solve.log", "solveLogSha256")):
                if sha256(folder / name) != case[key]:
                    raise ValueError(f"Qualified case source differs: {folder / name}")
            candidates[h, k] = case
    setup = receipt["compileCost"]["wall_seconds"]
    return candidates, assembly, setup


def neighbors(point):
    h, k = point
    i, j = MESHES.index(h), TIMESTEPS_US.index(k)
    space = (MESHES[i+1], k) if i+1 < len(MESHES) else None
    temporal = (h, TIMESTEPS_US[j+1]) if j+1 < len(TIMESTEPS_US) else None
    return space, temporal


def quantity(candidates, point):
    return candidates[point]["metrics"]["goalM"][0]


def single_axis_error(candidates, point, neighbor, axis):
    # Estimated correction to J(h,dt) using second-order Richardson scaling.
    ratio = point[0]/neighbor[0] if axis == 0 else neighbor[1]/point[1]
    return (quantity(candidates, neighbor)-quantity(candidates, point))/(1-ratio**2)


def calibrate(candidates):
    checks = []
    for point in ((8, 2500), (12, 2500)):
        near = neighbors(point)
        h_delta, t_delta = [single_axis_error(candidates, point, trial, axis) for axis, trial in enumerate(near)]
        source = candidates[point]
        spatial_truth = -source["signedSpatialErrorM"][0]
        time_truth = -source["signedTimeErrorM"][0]
        dominant = abs(spatial_truth) >= abs(time_truth)
        ratio = abs((h_delta+t_delta)/(spatial_truth+time_truth))
        direction_match = (abs(h_delta) >= abs(t_delta)) == dominant
        ratios = [abs(h_delta/spatial_truth), abs(t_delta/time_truth)]
        mixed = quantity(candidates, (near[0][0], near[1][1]))-quantity(candidates, near[0])
        mixed -= quantity(candidates, near[1])-quantity(candidates, point)
        checks.append({"base": list(point), "spatialEstimateM": h_delta, "temporalEstimateM": t_delta,
                       "spatialCorrectionOracleM": spatial_truth, "temporalCorrectionOracleM": time_truth,
                       "mixedDifferenceM": mixed, "totalEffectivity": ratio, "axisEffectivities": ratios,
                       "dominantAxisMatched": direction_match,
                       "passed": direction_match and all(.5 <= value <= 2 for value in (*ratios, ratio))})
    return checks


def trajectory(candidates, assembly, setup, ceiling, strategy):
    current = (MESHES[0], TIMESTEPS_US[0])
    paid, used_meshes, choices = set(), set(), []
    spent = setup

    def probe_cost(point, meshes):
        return candidates[point]["cost"]["caseWallSeconds"] + (0 if point[0] in meshes else assembly[point[0]])

    def visit(point):
        nonlocal spent
        if point not in paid:
            spent += probe_cost(point, used_meshes)
            paid.add(point)
            used_meshes.add(point[0])

    visit(current)
    choices.append(current)
    while True:
        possible = [(axis, point) for axis, point in enumerate(neighbors(current)) if point is not None
                    and (strategy == "joint" or strategy == ("space", "time")[axis])]
        if not possible:
            break
        unit_work = {point: probe_cost(point, used_meshes) for _, point in possible}
        cost = 0.
        meshes = set(used_meshes)
        for _, point in possible:
            if point not in paid:
                cost += probe_cost(point, meshes)
                meshes.add(point[0])
        if spent+cost > ceiling:
            break
        for _, point in possible:
            visit(point)
        correction = sum(single_axis_error(candidates, current, point, axis) for axis, point in possible)
        estimate = quantity(candidates, current) + correction
        # Rank the positive reduction in estimated absolute error per incremental
        # solve cost, using the same measured input ledger for all strategies.
        ranking = [((abs(correction)-abs(quantity(candidates, point)-estimate)) /
                    max(unit_work[point], 1e-12), point) for _, point in possible]
        improvement, selected = max(ranking)
        if strategy == "joint" and improvement <= 0:
            break
        current = selected
        choices.append(current)
    result = candidates[current]
    return {"selected": list(current), "path": list(map(list, choices)), "paidProbes": sorted(map(list, paid)),
            "actualWorkSeconds": spent, "compiledSetupSeconds": setup,
            "loggedIterationsAcrossPaidProbes": sum(candidates[p]["linearIterationsLogged"] for p in paid),
            "errorM": abs(result["signedTotalErrorM"][0])}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kernel_study", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    directory = under(args.kernel_study, ROOT / "artifacts")
    target = under(args.output, ROOT / "artifacts")
    candidates, assembly, setup = rows(directory)
    baseline = candidates[8, 2500]["cost"]["caseWallSeconds"] + assembly[8]
    groups = []
    for factor in LIMIT_FACTORS:
        ceiling = setup + factor*baseline
        result = {name: trajectory(candidates, assembly, setup, ceiling, name) for name in ("space", "time", "joint")}
        work = [case["actualWorkSeconds"]-setup for case in result.values()]
        equal_work = max(work)/min(work)-1 <= .05
        gain = min(1-result["joint"]["errorM"]/result[name]["errorM"] for name in ("space", "time"))
        groups.append({"factorOfInitialWork": factor, "ceilingSeconds": ceiling, "strategies": result,
                       "matchedRealizedWork": bool(equal_work), "jointGainAgainstBoth": gain,
                       "advantageQualified": bool(equal_work and gain >= .20)})
    estimator = calibrate(candidates)
    report = {"scope": "Measured-cost replay on one qualified manufactured TRI3 kernel grid",
              "kernelReceiptSha256": sha256(directory / "verification.json"),
              "goal": "left weighted mean X displacement over 0.1–0.6 s",
              "setup": "Shared compile charged once, per-mesh assembly/reference charged at first use and every trial measured",
              "estimatorCalibration": estimator, "estimatorPassed": all(case["passed"] for case in estimator),
              "budgets": groups, "equalWorkAdvantagePassed": sum(case["advantageQualified"] for case in groups) >= 2}
    with target.open("x", encoding="utf-8") as output:
        json.dump(report, output, allow_nan=False, indent=2)
        output.write("\n")
    print(target)
    return 0 if report["estimatorPassed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
