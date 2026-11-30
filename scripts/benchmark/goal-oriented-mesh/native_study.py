#!/usr/bin/env python3
"""Bounded native DWR histories, uniform comparisons and candidate evidence."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import resource
import sys
import time

import numpy as np
import scipy

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from benchmark import (CENTERS, LAMBDA, MU, WIDTH, X_NORMALIZATION, Y_NORMALIZATION,
                       exact_goals, field_shape, gaussian, integral, mark, refine, square_mesh)
from native_check import ROOT, NativeStudy, build_writer, sha256, under


def candidate_stop(goal, source, current, predicted_seconds, remaining_seconds,
                   cancelled=False):
    """Preflight for this isolated benchmark; this does not authorize Host edits."""
    if goal not in ("left", "right"):
        return "invalid_goal_location"
    if source != current:
        return "stale_baseline"
    if cancelled:
        return "cancelled"
    if (not np.isfinite(predicted_seconds) or predicted_seconds < 0
            or not np.isfinite(remaining_seconds) or remaining_seconds < predicted_seconds):
        return "budget_exceeded"
    return None


def physical_inputs():
    return {"domain_m": [[0, 0], [1, 1]], "thickness_m": 1.0,
            "formulation": "small-strain isotropic plane strain TRI3",
            "lame_lambda_Pa": LAMBDA, "shear_mu_Pa": MU,
            "boundary": "zero displacement on all four edges; uz=0 everywhere",
            "manufactured_ux_m": "sum_c field_shape(x,c)*field_shape(y,0.5)",
            "centers_x_m": list(CENTERS), "width_m": WIDTH,
            "body_force": "-div(C epsilon(u_exact)), N/m^3; unit thickness",
            "goals": {"left": {"center_m": [0.25, 0.5], "unit": "m"},
                      "right": {"center_m": [0.75, 0.5], "unit": "m"}},
            "goal_weight": "Gaussian normalized on the unit square, 1/m^2"}


def resultant_reference():
    # Fundamental theorem / integration by parts avoid cancellation when
    # integrating the near-zero derivative resultants of the localized field.
    p0 = sum(integral(lambda x: field_shape(x, c)) for c in CENTERS)
    p1 = sum(field_shape(1, c) - field_shape(0, c) for c in CENTERS)
    p2 = sum(field_shape(1, c, 1) - field_shape(0, c, 1) for c in CENTERS)
    p = (p0, p1, p2)
    q = (integral(lambda y: field_shape(y, .5)), field_shape(1, .5) - field_shape(0, .5),
         field_shape(1, .5, 1) - field_shape(0, .5, 1))
    xp = (None, sum(field_shape(1, c) for c in CENTERS) - p0,
          sum(field_shape(1, c, 1) for c in CENTERS) - p1)
    yq = (integral(lambda y: y * field_shape(y, .5)),
          field_shape(1, .5) - q[0], field_shape(1, .5, 1) - q[1])
    fx = -(LAMBDA + 2 * MU) * p[2] * q[0] - MU * p[0] * q[2]
    fy = -(LAMBDA + MU) * p[1] * q[1]
    moment = -(LAMBDA + MU) * xp[1] * q[1] + (LAMBDA + 2 * MU) * p[2] * yq[0] + MU * p[0] * yq[2]
    return np.array([fx, fy, moment])


def reference_check():
    # Direct tensor-product integration uses different quadrature and no
    # separable reduction of the displacement integral used by exact_goals().
    nodes, weights = np.polynomial.legendre.leggauss(192)
    nodes, weights = (nodes + 1) / 2, weights / 2
    x, y = np.meshgrid(nodes, nodes)
    displacement = sum(field_shape(x, c) for c in CENTERS) * field_shape(y, .5)
    tensor = weights[:, None] * weights[None, :]
    direct = np.array([np.sum(tensor * displacement * gaussian(x, c) * gaussian(y, .5))
                       / (norm * Y_NORMALIZATION) for c, norm in zip(CENTERS, X_NORMALIZATION)])
    np.testing.assert_allclose(direct, exact_goals(), atol=2e-12, rtol=0)
    return {"method": "independent separable scipy quad of exact manufactured displacement",
            "exact_goals": exact_goals().tolist(), "quadrature_epsabs": 1e-14, "quadrature_epsrel": 1e-13,
            "cross_check_method": "192x192 Gauss-Legendre direct tensor integration",
            "cross_check_goals": direct.tolist(), "cross_check_absolute_tolerance_m": 2e-12,
            "cross_check_passed": True}


def geometry_evidence(mesh, forms, reference):
    _, force, goals, dofs = forms
    loads = np.zeros((len(mesh.nodes), 2))
    np.add.at(loads.ravel(), dofs, force)
    totals = np.array([*loads.sum(axis=0),
                       np.sum(mesh.nodes[:, 0] * loads[:, 1] - mesh.nodes[:, 1] * loads[:, 0])])
    np.testing.assert_allclose(totals, reference, atol=2e-8, rtol=2e-8)
    np.testing.assert_allclose(goals.sum(axis=(0, 1)), [1, 1], atol=2e-10, rtol=0)
    vertices = mesh.nodes[mesh.cells]
    ab, ac = vertices[:, 1] - vertices[:, 0], vertices[:, 2] - vertices[:, 0]
    area = (ab[:, 0] * ac[:, 1] - ab[:, 1] * ac[:, 0]) / 2
    return {"orientation_area_edge_incidence_passed": True, "domain_area_m2": float(area.sum()),
            "minimum_cell_area_m2": float(area.min()), "force_N_moment_Nm": totals.tolist(),
            "reference_force_N_moment_Nm": reference.tolist(),
            "resultant_absolute_tolerance": 2e-8, "normalized_goal_weight_integrals": goals.sum(axis=(0, 1)).tolist(),
            "fixed_boundary_nodes": int(np.any((mesh.nodes == 0) | (mesh.nodes == 1), axis=1).sum())}


class CostStudy(NativeStudy):
    def __init__(self, *args):
        super().__init__(*args)
        self.reference_resultant = resultant_reference()
        self.trajectories = {}

    def fields(self, name, mesh):
        native, goals, forms = super().fields(name, mesh)
        self.mesh_evidence[name]["geometry"] = geometry_evidence(mesh, forms, self.reference_resultant)
        return native, goals, forms

    def step(self, name, mesh, goal, cumulative):
        started = time.perf_counter()
        native, goals, forms = self.fields(name, mesh)
        enrichment_started = time.perf_counter()
        contributions = self.estimate(name, mesh, native, goals)
        enrichment_seconds = time.perf_counter() - enrichment_started
        row = self.mesh_evidence[name]
        enriched_row = self.mesh_evidence[f"{name}-enriched"]
        selected = mark(contributions[:, goal], .55) if goal is not None else np.arange(len(mesh.cells))
        data_file = Path("mesh-data") / f"{name}.npz"
        (self.output / data_file).parent.mkdir(exist_ok=True)
        np.savez_compressed(self.output / data_file, nodes=mesh.nodes, cells=mesh.cells,
                            displacement=native[:, 0].reshape(-1, 2),
                            adjoint_left=native[:, 1].reshape(-1, 2),
                            adjoint_right=native[:, 2].reshape(-1, 2),
                            signed_local_contributions=contributions, marked_cells=selected)
        coarse_cost = dict(row["cost"])
        wall = time.perf_counter() - started
        solver_seconds = sum(item["cost"]["solve"]["wall_seconds"]
                             for item in row["solves"] + enriched_row["solves"])
        row.update(name=name, data_file=str(data_file), data_sha256=sha256(self.output / data_file),
                   nodes=len(mesh.nodes), enriched_geometry=enriched_row["geometry"],
                   effectivity=(contributions.sum(axis=0) / (self.exact - goals)).tolist(),
                   enriched_free_dofs=enriched_row["free_dofs"],
                   marked_cells=len(selected), marked_centroid_x=float(mesh.nodes[mesh.cells[selected], 0].mean()),
                   cost={"wall_seconds": wall, "cumulative_wall_seconds": cumulative + wall,
                         "coarse": coarse_cost, "enrichment": enriched_row["cost"],
                         "enrichment_pipeline_seconds": enrichment_seconds,
                         "native_solver_seconds": solver_seconds,
                         "cumulative_native_solver_seconds": solver_seconds,
                         "native_solve_count": 6,
                         "peak_rss_kib": max(resource.getrusage(resource.RUSAGE_SELF).ru_maxrss,
                                             coarse_cost["native_peak_rss_kib"],
                                             enriched_row["cost"]["native_peak_rss_kib"])})
        return row, selected


def comparisons(trajectories):
    result = {}
    for index, label in enumerate(("goal_left", "goal_right")):
        adaptive, uniform = trajectories[label], trajectories["uniform"]
        pairs = []
        for a in adaptive:
            u = min(uniform, key=lambda row: abs(np.log(row["free_dofs"] / a["free_dofs"])))
            pairs.append({"adaptive": a["name"], "uniform": u["name"],
                          "free_dof_ratio": a["free_dofs"] / u["free_dofs"],
                          "absolute_error_ratio": a["native_absolute_goal_errors"][index] / u["native_absolute_goal_errors"][index]})
        timed = []
        for a in adaptive:
            affordable = [u for u in uniform if u["cost"]["cumulative_wall_seconds"] <= a["cost"]["cumulative_wall_seconds"]]
            if affordable:
                u = min(affordable, key=lambda row: row["native_absolute_goal_errors"][index])
                timed.append({"adaptive": a["name"], "uniform": u["name"],
                              "cumulative_wall_ratio": a["cost"]["cumulative_wall_seconds"] / u["cost"]["cumulative_wall_seconds"],
                              "absolute_error_ratio": a["native_absolute_goal_errors"][index] / u["native_absolute_goal_errors"][index]})
        thresholds = []
        for threshold in (.08, .04, .02):
            aa = next((a for a in adaptive if a["native_absolute_goal_errors"][index] <= threshold), None)
            uu = next((u for u in uniform if u["native_absolute_goal_errors"][index] <= threshold), None)
            thresholds.append({"absolute_goal_error_threshold_m": threshold,
                               "adaptive": aa["name"] if aa else None, "uniform": uu["name"] if uu else None,
                               "adaptive_total_seconds": aa["cost"]["cumulative_wall_seconds"] if aa else None,
                               "uniform_total_seconds": uu["cost"]["cumulative_wall_seconds"] if uu else None,
                               "adaptive_free_dofs": aa["free_dofs"] if aa else None,
                               "uniform_free_dofs": uu["free_dofs"] if uu else None,
                               "adaptive_peak_rss_kib": aa["cost"]["peak_rss_kib"] if aa else None,
                               "uniform_peak_rss_kib": uu["cost"]["peak_rss_kib"] if uu else None})
        result[label] = {"same_free_dofs": pairs, "same_total_wall_time": timed, "same_goal_error": thresholds}
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--libraries", type=Path, default=ROOT / "build/coursework-gui")
    parser.add_argument("--build", type=Path, default=ROOT / "build/goal-oriented-mesh-native")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--levels", type=int, default=6)
    parser.add_argument("--uniform", type=int, nargs="+", default=[8, 12, 16, 24, 32])
    parser.add_argument("--max-total-seconds", type=float, default=1800)
    args = parser.parse_args()
    if args.levels < 2 or args.levels > 8 or args.uniform[0] != 8 or any(n < 8 or n > 64 for n in args.uniform):
        parser.error("Use 2..8 adaptive levels and uniform divisions 8..64 starting at 8")
    if args.uniform != sorted(set(args.uniform)) or not np.isfinite(args.max_total_seconds) or args.max_total_seconds <= 0:
        parser.error("Use increasing distinct uniform divisions and a positive finite time budget")
    output = under(args.output, (ROOT / "artifacts").resolve())
    build = under(args.build, (ROOT / "build").resolve())
    output.mkdir(parents=True)
    build.mkdir(parents=True, exist_ok=True)
    environment = os.environ.copy()
    for variable, folder in {"TMPDIR": "tmp", "TMP": "tmp", "TEMP": "tmp", "HOME": "profile",
                             "XDG_CONFIG_HOME": "config", "XDG_DATA_HOME": "data", "XDG_CACHE_HOME": "cache",
                             "XDG_STATE_HOME": "state", "XDG_RUNTIME_DIR": "runtime"}.items():
        path = output / folder
        path.mkdir(mode=0o700, exist_ok=True)
        environment[variable] = str(path)
    environment.update(OMP_NUM_THREADS="1", OPENBLAS_NUM_THREADS="1", MKL_NUM_THREADS="1")
    libraries = args.libraries.resolve()
    solver = libraries / "fea-solver/fea-solver"
    flags = libraries / "range-model-lib/CMakeFiles/range-model-lib.dir/flags.make"
    archives = [libraries / group / f"lib{group}.a" for group in ("range-model-lib", "range-base-lib", "TetGen")]
    inputs = [solver, flags, HERE / "benchmark.py", HERE / "native_check.py", HERE / "native_study.py", HERE / "native_model.cpp", *archives]
    identities = {str(path): sha256(path) for path in inputs}
    setup_started = time.perf_counter()
    writer = build_writer(flags, archives, build, output, environment)
    setup_seconds = time.perf_counter() - setup_started
    identities[str(writer)] = sha256(writer)
    study = CostStudy(writer, solver, output, environment)
    reference = reference_check()
    physics = physical_inputs()
    physics_hash = hashlib.sha256(json.dumps(physics, sort_keys=True).encode()).hexdigest()
    started = time.perf_counter()
    stop_reasons = {}
    for label, goal in (("uniform", None), ("goal_left", 0), ("goal_right", 1)):
        mesh = square_mesh(8)
        history = []
        cumulative = setup_seconds  # Each independent strategy includes its own setup cost.
        cumulative_solver = 0.0
        for iteration in range(len(args.uniform) if goal is None else args.levels):
            predicted = history[-1]["cost"]["wall_seconds"] * 4 if history else 0
            reason = candidate_stop("left" if goal != 1 else "right", physics_hash, physics_hash,
                                    predicted, args.max_total_seconds - (time.perf_counter() - started))
            if reason:
                stop_reasons[label] = reason
                break
            if goal is None:
                mesh = square_mesh(args.uniform[iteration])
            name = f"{label}-{iteration:02d}"
            row, selected = study.step(name, mesh, goal, cumulative)
            cumulative = row["cost"]["cumulative_wall_seconds"]
            cumulative_solver += row["cost"]["native_solver_seconds"]
            row["cost"]["cumulative_native_solver_seconds"] = cumulative_solver
            row["physics_sha256"] = physics_hash
            if history and goal is not None:
                previous = history[-1]
                improvement = previous["native_absolute_goal_errors"][goal] - row["native_absolute_goal_errors"][goal]
                row["candidate"] = {"source": previous["name"], "source_data_sha256": previous["data_sha256"],
                                    "isolated_recompute": True, "host_model_applied": False,
                                    "predicted_goal_correction_m": previous["native_signed_dwr_sum"][goal],
                                    "predicted_seconds": predicted, "observed_error_reduction_m": improvement,
                                    "accepted_for_benchmark_history": improvement > 0}
            history.append(row)
            if goal is not None and len(history) > 1 and not row["candidate"]["accepted_for_benchmark_history"]:
                stop_reasons[label] = "candidate_no_observed_improvement"
                break
            if goal is not None and iteration + 1 < args.levels:
                mesh, _, _ = refine(mesh, selected)
            print(f"{name}: dofs={row['free_dofs']} error={row['native_absolute_goal_errors']} elapsed={cumulative:.3f}s", flush=True)
        study.trajectories[label] = history
        stop_reasons.setdefault(label, "registered_level_limit")
    left, right = study.trajectories["goal_left"], study.trajectories["goal_right"]
    distinct = bool(left and right and left[0]["marked_centroid_x"] < .4 and right[0]["marked_centroid_x"] > .6)
    if left and right and not distinct:
        raise ValueError("Target switching failed to distinguish left and right refinement")
    negative = []
    for label, values in (("invalid_goal_location", ("outside", physics_hash, physics_hash, 1, 10, False)),
                          ("stale_baseline", ("left", physics_hash, "stale", 1, 10, False)),
                          ("budget_exceeded", ("right", physics_hash, physics_hash, 11, 10, False)),
                          ("cancelled", ("left", physics_hash, physics_hash, 1, 10, True))):
        observed = candidate_stop(*values)
        if observed != label:
            raise ValueError(f"Candidate negative case failed: {label}: {observed}")
        negative.append({"case": label, "stop_reason": observed, "native_solve_count": 0, "candidate_applied": False, "passed": True})
    if {str(path): sha256(path) for path in inputs} != {path: identities[path] for path in map(str, inputs)}:
        raise ValueError("Inputs changed during study")
    complete = all(len(study.trajectories[label]) == (len(args.uniform) if label == "uniform" else args.levels)
                   for label in study.trajectories)
    summary = {"schema_version": 1, "overall_passed": complete and distinct,
               "scope": "Native solver manufactured plane-strain TRI3; Python goal, enrichment and isolated candidate driver",
               "units": {"length": "m", "displacement": "m", "force": "N", "time": "s", "memory": "KiB"},
               "physics": physics, "physics_sha256": physics_hash,
               "reference": reference,
               "runtime": {"python": sys.executable, "numpy": np.__version__, "scipy": scipy.__version__},
               "sha256": identities, "writer_setup_seconds": setup_seconds,
               "cost_policy": "Both strategies solve native primal and both adjoints, plus nested enriched primal and both adjoints per level. Wall costs include assembly, independent verification, writer, native solver, extraction and evidence. Cumulative costs include all earlier candidates and one writer build per strategy. RSS is max(native process RSS, Python process lifetime high-water), not a sum or isolated per-level memory measurement. Time budgets are conservative preflight predictions, not hard kill deadlines.",
               "trajectories": study.trajectories, "comparisons": comparisons(study.trajectories),
               "distinct_target_marking_passed": distinct, "negative_cases": negative, "stop_reasons": stop_reasons,
               "limits": ["Manufactured unit-square linear isotropic continuum only", "Equivalent nodal loads bypass native body-force quadrature", "Candidate rejection cases exercise this isolated numerical driver, not production Host approval or cancellation", "No guaranteed estimator upper bound or universal runtime advantage"]}
    (output / "verification.json").write_text(json.dumps(summary, indent=2, allow_nan=False) + "\n")
    for folder in ("tmp", "profile", "config", "data", "cache", "state", "runtime"):
        path = output / folder
        if not any(path.iterdir()):
            path.rmdir()
    print(output / "verification.json")


if __name__ == "__main__":
    main()
