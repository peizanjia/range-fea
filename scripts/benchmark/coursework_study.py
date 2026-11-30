"""Package verified benchmark outputs for the read-only coursework result view."""

import argparse
import csv
import hashlib
import io
import json
import math
from pathlib import Path


def view(title, summary, headers, units, rows, charts, axis_index=False):
    if len(rows) < 2 or len(rows) > 1000:
        raise ValueError(f"{title}: expected 2–1000 aligned samples")
    if any(len(row) != len(headers) or any(not math.isfinite(v) for v in row) for row in rows):
        raise ValueError(f"{title}: incomplete or nonfinite row")
    if any(a[0] >= b[0] for a, b in zip(rows, rows[1:])):
        raise ValueError(f"{title}: axis is not strictly increasing")
    return dict(title=title, summary=summary, headers=headers, units=units,
                rows=rows, charts=charts, axisIndex=axis_index)


def nonlinear(read, read_csv):
    report = json.loads(read("verification.json"))
    views = []
    accepted = {}
    for key, label in (("none", "Uncontrolled"), ("lqr", "LQR"), ("mpc", "MPC")):
        info = report[key]
        history = read_csv(f"{key}.csv")
        comparison = read_csv(f"{key}-comparison.csv")
        if len(history) != len(comparison) or len(history) != info["acceptedFESteps"] + 1:
            raise ValueError(f"{label}: accepted history is incomplete")
        rows = []
        for i, (native, other) in enumerate(zip(history, comparison)):
            time = float(native["timeS"])
            if int(native["step"]) != i or time != float(other["timeS"]):
                raise ValueError(f"{label}: native and replay clocks differ at sample {i}")
            y = float(native["qY"])
            if y != float(other["nativeQY"]):
                raise ValueError(f"{label}: native displacement differs from replay table")
            taut = int(native["cableTaut"])
            if taut not in (0, 1):
                raise ValueError(f"{label}: invalid cable state")
            rows.append([time, 1000*y, 1000*float(other["independentNonlinearQY"]),
                         1000*float(other["fixedFullTangentQY"]), 1000*float(other["fixedROMQY"]),
                         float(native["requestedV"]), float(native["appliedV"]), taut, float(native["cableN"])])
        rms = math.sqrt(sum(row[1]**2 for row in rows) / len(rows))
        slack = sum(row[7] == 0 for row in rows)
        if not math.isclose(rms, 1000*info["apexYRMSM"], rel_tol=1e-9, abs_tol=1e-10) or slack != info["slackAcceptedStates"]:
            raise ValueError(f"{label}: trace and verification summary disagree")
        accepted[key] = rows
        summary = (
            f"{len(rows) - 1} accepted steps · FE tip RMS {rms:.4g} mm · {slack} slack states\n"
            f"Same applied voltage · geometry and cable response RMS gap "
            f"{1000*info['nonlinearVsFixedFullTangentYRMSM']:.4g} mm"
            f" · modal truncation gap {1000*info['fixedROMVsFixedFullTangentYRMSM']:.4g} mm\n"
            f"Feedback: {info['feedbackSource']} · FE RMS reduction {info['apexYRMSReductionPercent']:.2f}%"
        )
        if "initialDisplacementM" in info:
            summary += f"\nInitial disturbance {1000*info['initialDisplacementM']:g} mm"
        flags = ("amplitudeLimited", "slewLimited")
        has_flags = all(flag in history[0] for flag in flags)
        if has_flags:
            for row, native in zip(rows, history):
                row.extend(int(native[flag]) for flag in flags)
                if any(value not in (0, 1) for value in row[-2:]):
                    raise ValueError(f"{label}: invalid voltage limit flag")
            summary += (f" · Amplitude-limited: {sum(row[-2] for row in rows)}"
                        f" · Slew-limited: {sum(row[-1] for row in rows)} intervals")
        views.append(view(label + " · same applied input", summary,
                          ["Time", "Native nonlinear FE", "Independent nonlinear", "Fixed-tangent FE",
                           "Fixed ROM", "Requested voltage", "Applied voltage", "Cable taut", "Cable tension"]
                          + (["Amplitude limited", "Slew limited"] if has_flags else []),
                          ["s", "mm", "mm", "mm", "mm", "V", "V", "1", "N"]
                          + (["1", "1"] if has_flags else []), rows,
                          [[1, 2, 3, 4], [5, 6], [8]]))
        if key == "none":
            continue
        ticks = read_csv(f"{key}-controller-comparison.csv")
        columns = ("leftTimeS", "nativeRequestedV", "independentROMRequestedV",
                   "nativePreviousAppliedV", "independentROMPreviousAppliedV")
        tick_rows = [[float(row[column]) for column in columns] for row in ticks]
        if any(int(row["controlTick"]) != i for i, row in enumerate(ticks)):
            raise ValueError(f"{label}: control ticks are missing or reordered")
        views.append(view(label + " · closed-loop control ticks",
                          "Native FE feedback and independent ROM feedback, at the left boundary of each control interval.",
                          ["Time", "FE feedback request", "ROM feedback request",
                           "FE previous applied", "ROM previous applied"], ["s", "V", "V", "V", "V"],
                          tick_rows, [[1, 2], [3, 4]]))
    baseline, lqr, mpc = (accepted[key] for key in ("none", "lqr", "mpc"))
    if len({len(baseline), len(lqr), len(mpc)}) != 1:
        raise ValueError("Controlled and uncontrolled histories have different coverage")
    rows = []
    for passive, optimal, predictive in zip(baseline, lqr, mpc):
        if passive[0] != optimal[0] or passive[0] != predictive[0]:
            raise ValueError("Controlled and uncontrolled histories have different accepted times")
        rows.append([passive[0], passive[1], optimal[1], predictive[1], optimal[6], predictive[6]])
    summary = f"{len(rows)-1} common FE steps. LQR RMS reduced {report['lqr']['apexYRMSReductionPercent']:.2f}% and MPC {report['mpc']['apexYRMSReductionPercent']:.2f}%."
    views.append(view("FE control comparison", summary,
                      ["Time", "Uncontrolled", "LQR", "MPC", "LQR applied voltage", "MPC applied voltage"],
                      ["s", "mm", "mm", "mm", "V", "V"], rows, [[1, 2, 3], [4, 5]]))
    return views


def mesh(read, _read_csv):
    report = json.loads(read("verification.json"))
    if report["overall_passed"] is not True:
        raise ValueError("The mesh verification did not pass")
    markers = json.loads(read("mesh-marker-view.json"))
    views = []
    for key, label in (("uniform", "Uniform refinement"), ("goal_left", "Left goal"), ("goal_right", "Right goal")):
        rows = [[item["free_dofs"], *item["native_absolute_goal_errors"], item["cost"]["cumulative_wall_seconds"]]
                for item in report["trajectories"][key]]
        selected = view(label, "Both errors use the independent manufactured reference. "
                        "Cumulative time includes estimation, enrichment and native solves.",
                          ["Free DOFs", "Left output error", "Right output error", "Cumulative time"],
                          ["1", "m", "m", "s"], rows, [[1, 2], [3]], True)
        if key in ("goal_left", "goal_right"):
            if not markers.get(key):
                raise ValueError(f"Missing marked base cells for {key}")
            selected["marker"] = key
        views.append(selected)
    return views


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("kind", choices=("nonlinear", "mesh"))
    parser.add_argument("directory", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    root = args.directory.resolve(strict=True)
    output = args.output.resolve()
    if output.parent != root or output.suffix != ".json" or output.exists():
        parser.error("Choose a new .json file in the benchmark result directory.")
    sources = {}

    def read(name):
        path = root / name
        if path.is_symlink() or not path.is_file() or path.stat().st_size > 8 * 1024 * 1024:
            raise ValueError(f"Missing or oversized source {name}")
        data = path.read_bytes()
        sources[name] = hashlib.sha256(data).hexdigest()
        return data.decode("utf-8")

    def read_csv(name):
        return list(csv.DictReader(io.StringIO(read(name))))

    views = (nonlinear if args.kind == "nonlinear" else mesh)(read, read_csv)
    package = dict(schema="range.coursework-results/v1", kind=args.kind, sources=sources, views=views)
    with output.open("x", encoding="utf-8") as stream:
        json.dump(package, stream, ensure_ascii=False, allow_nan=False, separators=(",", ":"))
        stream.write("\n")


if __name__ == "__main__":
    main()
