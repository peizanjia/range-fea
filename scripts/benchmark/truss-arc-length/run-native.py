#!/usr/bin/env python3
"""Build, run and independently check the two-DOF native TRUSS1 continuation."""
import argparse
import csv
import hashlib
import json
import math
import os
from pathlib import Path
import shlex
import subprocess


ROOT = Path(__file__).resolve().parents[3]
SOURCE = Path(__file__).with_name("native.cpp").resolve()
RISE = .15
LEFT_EA = 100000.
FORCE_SCALE = LEFT_EA * RISE**3
REFERENCE_LENGTH = math.hypot(1., RISE)


def scoped_path(path, category):
    resolved = path.resolve()
    if not resolved.is_relative_to(ROOT / category) or resolved == ROOT / category:
        raise ValueError(f"Choose a directory inside {ROOT / category}")
    return resolved


def chord_result(horizontal, downward, right_ea):
    height = RISE - downward
    horizontal_force, downward_force = 0., 0.
    for anchor, rigidity in ((-1., LEFT_EA), (1., right_ea)):
        dx = horizontal - anchor
        length = math.hypot(dx, height)
        force_along_bar = rigidity * (length / REFERENCE_LENGTH - 1.)
        horizontal_force += force_along_bar * dx / length
        downward_force -= force_along_bar * height / length
    return horizontal_force, downward_force


def equilibrium_at(downward, right_ea):
    # Solve only the exact scalar horizontal force equation at specified y.
    # This reference never uses the native tangent or the arc-length corrector.
    lower, upper = -.02, .02
    if not (chord_result(lower, downward, right_ea)[0] < 0
            < chord_result(upper, downward, right_ea)[0]):
        raise ValueError("Horizontal equilibrium is not bracketed")
    for _ in range(54):
        middle = .5 * (lower + upper)
        if chord_result(middle, downward, right_ea)[0] < 0:
            lower = middle
        else:
            upper = middle
    horizontal = .5 * (lower + upper)
    return horizontal, chord_result(horizontal, downward, right_ea)[1]


def reference_peak(right_ea):
    if right_ea == LEFT_EA:
        critical_length = math.cbrt(REFERENCE_LENGTH)
        downward = RISE - math.sqrt(critical_length**2 - 1)
    else:
        lower, upper = 0., RISE
        for _ in range(70):
            left = (2*lower + upper)/3
            right = (lower + 2*upper)/3
            if equilibrium_at(left, right_ea)[1] < equilibrium_at(right, right_ea)[1]:
                lower = left
            else:
                upper = right
        downward = .5 * (lower + upper)
    return downward, equilibrium_at(downward, right_ea)[1]


def verify(path, right_ea, peak_force):
    with path.open(newline="", encoding="utf-8") as stream:
        rows = [{key: float(value) for key, value in row.items()} for row in csv.DictReader(stream)]
    if not rows or not all(math.isfinite(value) for row in rows for value in row.values()):
        raise ValueError(f"Incomplete or nonfinite trace {path}")
    max_force_error = 0.
    max_horizontal_error = 0.
    max_tangent_defect = 0.
    previous_tangent = None
    previous_downward = -1.
    turns = 0
    for index, row in enumerate(rows):
        downward, horizontal = row["apex_down_m"], row["apex_x_m"]
        load = row["load_n"]
        tx, ty, tl = tangent = (row["tangent_x"], row["tangent_down"], row["tangent_load"])
        if (row["step"] != index or downward <= previous_downward or ty <= 0.
                or abs(math.hypot(*tangent) - 1.) > 1e-12):
            raise ValueError("The continuation trace lost sample order or its forward direction")
        if previous_tangent is not None:
            if sum(a*b for a, b in zip(tangent, previous_tangent, strict=True)) <= 0.:
                raise ValueError("The continuation tangent reversed its orientation")
            turns += (tl < 0.) != (previous_tangent[2] < 0.)
        previous_tangent, previous_downward = tangent, downward
        reference_horizontal, reference_force = equilibrium_at(downward, right_ea)
        max_horizontal_error = max(max_horizontal_error, abs(horizontal - reference_horizontal))
        max_force_error = max(max_force_error, abs(load - reference_force))
        # Differentiate the independent chord formula in the native tangent direction.
        epsilon = 1e-5
        fx_plus, fy_plus = chord_result(horizontal + epsilon*RISE*tx, downward + epsilon*RISE*ty, right_ea)
        fx_minus, fy_minus = chord_result(horizontal - epsilon*RISE*tx, downward - epsilon*RISE*ty, right_ea)
        max_tangent_defect = max(max_tangent_defect, math.hypot(
            (fx_plus - fx_minus)/(2*epsilon),
            (fy_plus - fy_minus)/(2*epsilon) - FORCE_SCALE*tl,
        ))
    max_native_residual = max(row["force_residual_n"] for row in rows)
    horizontal_travel = max(abs(row["apex_x_m"]) for row in rows)
    if (turns != 2 or rows[0]["tangent_load"] <= 0. or rows[-1]["tangent_load"] <= 0.
            or rows[-1]["apex_down_m"] < 2*RISE or max_force_error > 1e-8
            or max_native_residual > 1e-8 or max_horizontal_error > 1e-11 or max_tangent_defect > 1e-4
            or (right_ea < LEFT_EA and horizontal_travel < .002)):
        raise ValueError(f"Equilibrium, folds, tangent or reference disagreement in {path}")
    peak = max(row["load_n"] for row in rows)
    return {
        "accepted_points": len(rows),
        "load_turning_points": turns,
        "peak_sampled_load_n": peak,
        "relative_peak_error": abs(peak - peak_force) / peak_force,
        "max_horizontal_travel_m": horizontal_travel,
        "max_native_residual_n": max_native_residual,
        "max_independent_vertical_load_difference_n": max_force_error,
        "max_independent_horizontal_displacement_difference_m": max_horizontal_error,
        "max_independent_tangent_defect_n": max_tangent_defect,
    }


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--libraries", type=Path, default=ROOT / "build/linux-review")
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    library_root = scoped_path(args.libraries, "build")
    build = scoped_path(args.build, "build")
    output = scoped_path(args.output, "artifacts")
    build.mkdir(parents=True, exist_ok=True)
    output.mkdir(parents=True, exist_ok=True)
    if any(output.iterdir()):
        raise ValueError(f"Choose an empty output directory: {output}")
    executable = build / "truss_arc_length"
    if executable.exists() or executable.is_symlink():
        raise ValueError(f"Choose a build directory without {executable.name}")
    temp = output / "tmp"
    temp.mkdir()
    env = os.environ.copy()
    for name in ("TMPDIR", "TMP", "TEMP"):
        env[name] = str(temp)
    qt = shlex.split(subprocess.check_output(
        ["pkg-config", "--cflags", "--libs", "Qt6Core", "Qt6Gui"], cwd=ROOT, env=env, text=True))
    groups = ("range-solver-lib", "range-model-lib", "range-base-lib")
    includes = [f"-I{ROOT / 'src' / group / 'include'}" for group in groups]
    libraries = [library_root / group / f"lib{group}.a" for group in groups]
    paths = [SOURCE, Path(__file__).resolve(), *libraries]
    hashes = {str(path.relative_to(ROOT)): sha256(path) for path in paths}
    with (output / "build.log").open("w", encoding="utf-8") as log:
        subprocess.run([
            "c++", "-std=c++20", "-O2", "-fopenmp", "-Wall", "-Wextra", "-Wpedantic",
            *includes, str(SOURCE), "-o", str(executable), *map(str, libraries), *qt,
        ], cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
    cases = {}
    for name, right_ea in (("symmetric", LEFT_EA), ("unequal", .65*LEFT_EA)):
        peak_displacement, peak_force = reference_peak(right_ea)
        levels = {}
        for level in ("coarse", "fine"):
            path = output / f"{name}-{level}.csv"
            with path.open("w", encoding="utf-8") as stream, (output / f"{name}-{level}.log").open(
                    "w", encoding="utf-8") as log:
                subprocess.run([str(executable), name, level], cwd=ROOT, env=env,
                               stdout=stream, stderr=log, check=True)
            levels[level] = verify(path, right_ea, peak_force)
        if (levels["fine"]["relative_peak_error"] > .002
                or levels["fine"]["relative_peak_error"] >= levels["coarse"]["relative_peak_error"]):
            raise ValueError(f"Refining the arc step did not recover the load maximum for {name}")
        cases[name] = {"reference_peak_load_n": peak_force, "reference_peak_displacement_m": peak_displacement,
                       **levels}
    if hashes != {str(path.relative_to(ROOT)): sha256(path) for path in paths}:
        raise RuntimeError("Source or a linked archive changed during the run")
    result = {
        "scope": "Two small-strain elastic TRUSS1 members, geometry updated with both planar apex DOFs free",
        "normalization": {"displacement_m": RISE, "load_n": FORCE_SCALE},
        "arc_steps": {"coarse": .04, "fine": .02},
        "source_commit": subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
        "sha256": {**hashes, str(executable.relative_to(ROOT)): sha256(executable)},
        "cases": cases,
    }
    report = json.dumps(result, indent=2, allow_nan=False)
    (output / "verification.json").write_text(report + "\n", encoding="utf-8")
    if not any(temp.iterdir()):
        temp.rmdir()
    print(report)


if __name__ == "__main__":
    main()
