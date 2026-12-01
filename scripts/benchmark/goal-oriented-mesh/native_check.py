#!/usr/bin/env python3
"""Cross-check the goal-oriented TRI3 study against the native Range static solver."""

import argparse
import hashlib
import json
import os
from pathlib import Path
import shlex
import shutil
import signal
import subprocess
import sys
import time

import numpy as np
import scipy

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
sys.path.insert(0, str(HERE))
from benchmark import LAMBDA, MU, element_forms, exact_goals, mark, refine, solve, square_mesh, validate_mesh


def under(path, parent):
    result = path.resolve()
    if not result.is_relative_to(parent) or result == parent:
        raise ValueError(f"Expected a path below {parent}: {path}")
    return result


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def run(command, directory, environment, log, *, timeout=120):
    started = time.perf_counter()
    usage = log.with_suffix(log.suffix + ".usage")
    with log.open("w") as output:
        measured = ["/usr/bin/time", "-f", "%M", "-o", str(usage), *map(str, command)]
        with subprocess.Popen(measured, cwd=directory, env=environment, stdout=output,
                              stderr=subprocess.STDOUT, start_new_session=True) as process:
            try:
                status = process.wait(timeout=timeout)
            except subprocess.TimeoutExpired:
                # The measurement program and its native child share a private
                # process group, so a timeout cannot leave a solver writing.
                try:
                    os.killpg(process.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                process.wait()
                raise
            if status:
                raise subprocess.CalledProcessError(status, measured)
    return {"wall_seconds": time.perf_counter() - started,
            "peak_rss_kib": int(usage.read_text().strip())}


def build_writer(flags, archives, build, output, environment):
    for line in flags.read_text().splitlines():
        if line.startswith("CXX_DEFINES ="):
            defines = shlex.split(line.split("=", 1)[1])
            break
    else:
        raise ValueError(f"Missing compile definitions: {flags}")

    qt = shlex.split(subprocess.check_output(
        ["pkg-config", "--cflags", "--libs", "Qt6Core", "Qt6Gui"], text=True, env=environment))
    writer = under(build / "native_model", build)
    command = [
        os.environ.get("CXX", "c++"), "-O2", "-std=c++20", "-fopenmp", *defines,
        f"-I{ROOT / 'src/range-base-lib/include'}", f"-I{ROOT / 'src/range-model-lib/include'}",
        str(HERE / "native_model.cpp"), *map(str, archives), *qt, "-o", str(writer),
    ]
    run(command, ROOT, environment, output / "build.log")
    return writer


def write_mesh(path, mesh, nodal_force):
    # Convert the benchmark Lamé moduli to the native isotropic inputs.
    young = MU * (3 * LAMBDA + 2 * MU) / (LAMBDA + MU)
    poisson = LAMBDA / (2 * (LAMBDA + MU))
    with path.open("w") as stream:
        stream.write(f"{len(mesh.nodes)} {len(mesh.cells)} {young:.17g} {poisson:.17g}\n")
        np.savetxt(stream, np.column_stack((mesh.nodes, nodal_force)), fmt="%.17g")
        np.savetxt(stream, mesh.cells, fmt="%d")


class NativeStudy:
    def __init__(self, writer, solver, output, environment):
        self.writer = writer
        self.solver = solver
        self.output = output
        self.environment = environment
        self.exact = exact_goals()
        self.mesh_evidence = {}

    def fields(self, name, mesh):
        started = time.perf_counter()
        validate_mesh(mesh)
        assembly_started = time.perf_counter()
        forms = element_forms(mesh)
        assembly_seconds = time.perf_counter() - assembly_started
        stiffness, force, goals, dofs = forms
        independent_started = time.perf_counter()
        independent, independent_goals, count, _ = solve(mesh, forms)
        independent_seconds = time.perf_counter() - independent_started
        loads = np.zeros_like(independent)
        np.add.at(loads, dofs, np.concatenate((force[:, :, None], goals), axis=2))
        native = np.empty_like(independent)
        measurements = []
        boundary = np.any((mesh.nodes == 0) | (mesh.nodes == 1), axis=1)
        free = np.repeat(~boundary, 2)

        for index, quantity in enumerate(("primal", "adjoint-left", "adjoint-right")):
            case = self.output / name / quantity
            case.mkdir(parents=True)
            mesh_path, model, extracted = (case / filename for filename in
                                           ("mesh.dat", "problem.rbm", "displacements.csv"))
            write_mesh(mesh_path, mesh, loads[:, index].reshape(-1, 2))
            write_cost = run([self.writer, "create", mesh_path, model], case, self.environment, case / "write.log")
            frozen_input = case / "input.rbm"
            shutil.copyfile(model, frozen_input)
            solve_cost = run([self.solver, f"--file={model}", "--nthreads=1"],
                case, self.environment, case / "solve.log")
            extract_cost = run([self.writer, "extract", model, extracted],
                case, self.environment, case / "extract.log")
            payload = case / "problem-00000.rbm"  # Static step zero in the native solver.

            rows = np.loadtxt(extracted, delimiter=",", skiprows=1, ndmin=2)
            np.testing.assert_array_equal(rows[:, :2], mesh.nodes, err_msg=f"{name}/{quantity} node map")
            np.testing.assert_array_equal(rows[:, 4], 0, err_msg=f"{name}/{quantity} out-of-plane displacement")
            native[:, index] = rows[:, 2:4].ravel()
            np.testing.assert_array_equal(native[~free, index], 0, err_msg=f"{name}/{quantity} supports")
            diff = np.linalg.norm(native[:, index] - independent[:, index])
            relative_solution = float(diff / np.linalg.norm(independent[:, index]))
            internal = np.zeros(len(free))
            np.add.at(internal, dofs, np.einsum("eij,ej->ei", stiffness, native[dofs, index]))
            relative_residual = float(np.linalg.norm((internal - loads[:, index])[free])
                                      / np.linalg.norm(loads[free, index]))
            if max(relative_solution, relative_residual) > 1e-8:
                raise ValueError(f"{name}/{quantity} mismatched native solution or residual: "
                                 f"{relative_solution:.3g}, {relative_residual:.3g}")
            measurements.append({
                "quantity": quantity, "relative_solution_difference": relative_solution,
                "relative_free_equilibrium_residual": relative_residual,
                "input_sha256": sha256(frozen_input), "result_link_sha256": sha256(model),
                "result_payload_sha256": sha256(payload), "nodal_output_sha256": sha256(extracted),
                "cost": {"write": write_cost, "solve": solve_cost, "extract": extract_cost},
            })

        native_goals = loads[:, 1:].T @ native[:, 0]
        np.testing.assert_allclose(native_goals, independent_goals, atol=2e-10, rtol=1e-8,
                                   err_msg=f"{name} weighted outputs")
        self.mesh_evidence[name] = {
            "triangles": len(mesh.cells), "free_dofs": count, "native_goals": native_goals.tolist(),
            "independent_goals": independent_goals.tolist(),
            "native_absolute_goal_errors": abs(native_goals - self.exact).tolist(),
            "solves": measurements,
            "cost": {"wall_seconds": time.perf_counter() - started,
                     "assembly_seconds": assembly_seconds,
                     "independent_validation_solve_seconds": independent_seconds,
                     "native_primal_seconds": measurements[0]["cost"]["solve"]["wall_seconds"],
                     "native_adjoint_seconds": sum(item["cost"]["solve"]["wall_seconds"]
                                                    for item in measurements[1:]),
                     "native_peak_rss_kib": max(item["cost"][phase]["peak_rss_kib"]
                                                for item in measurements for phase in ("write", "solve", "extract"))},
        }
        return native, native_goals, forms

    def estimate(self, name, mesh, native, native_goals):
        enriched, owner, parents = refine(mesh, range(len(mesh.cells)))
        fine, fine_goals, forms = self.fields(f"{name}-enriched", enriched)
        stiffness, force, _, dofs = forms
        nodal = native.reshape(-1, 2, 3)
        prolongated = np.concatenate((nodal, nodal[parents].mean(axis=1))).reshape(-1, 3)
        residual = force - np.einsum("eij,ej->ei", stiffness, prolongated[dofs, 0])
        dual = fine[dofs, 1:] - prolongated[dofs, 1:]
        contribution = np.zeros((len(mesh.cells), 2))
        np.add.at(contribution, owner, np.einsum("ei,eig->eg", residual, dual))
        signed = contribution.sum(axis=0)
        correction = fine_goals - native_goals
        np.testing.assert_allclose(signed, correction, atol=2e-10, rtol=3e-7,
                                   err_msg=f"{name} native enriched DWR identity")
        self.mesh_evidence[name]["native_enriched_goal_difference"] = correction.tolist()
        self.mesh_evidence[name]["native_signed_dwr_sum"] = signed.tolist()
        return contribution


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--libraries", type=Path, default=ROOT / "build/linux-review")
    parser.add_argument("--build", type=Path, default=ROOT / "build/goal-oriented-mesh-native")
    parser.add_argument("--output", type=Path, required=True, help="Fresh directory under artifacts/")
    args = parser.parse_args()
    build = under(args.build, (ROOT / "build").resolve())
    output = under(args.output, (ROOT / "artifacts").resolve())
    output.mkdir(parents=True)
    build.mkdir(parents=True, exist_ok=True)
    environment = os.environ.copy()
    profiles = {"TMPDIR": "tmp", "TMP": "tmp", "TEMP": "tmp", "HOME": "profile",
                "XDG_CONFIG_HOME": "config", "XDG_DATA_HOME": "data", "XDG_CACHE_HOME": "cache",
                "XDG_STATE_HOME": "state", "XDG_RUNTIME_DIR": "runtime"}
    for variable, folder in profiles.items():
        path = output / folder
        path.mkdir(mode=0o700, exist_ok=True)
        environment[variable] = str(path)
    libraries = args.libraries.resolve()
    solver = libraries / "fea-solver/fea-solver"
    flags = libraries / "range-model-lib/CMakeFiles/range-model-lib.dir/flags.make"
    archives = [libraries / group / f"lib{group}.a" for group in
                ("range-model-lib", "range-base-lib", "TetGen")]
    inputs = [solver, flags, HERE / "benchmark.py", HERE / "native_check.py",
              HERE / "native_model.cpp", *archives]
    identities = {str(path): sha256(path) for path in inputs}
    writer = build_writer(flags, archives, build, output, environment)
    inputs.append(writer)
    identities[str(writer)] = sha256(writer)

    study = NativeStudy(writer, solver, output, environment)
    base = square_mesh(8)
    coarse_fields, coarse_goals, _ = study.fields("base", base)
    contribution = study.estimate("base", base, coarse_fields, coarse_goals)
    centroids = base.nodes[base.cells, 0].mean(axis=1)
    centers = []
    for index, name in enumerate(("left-adapted", "right-adapted")):
        marked = mark(contribution[:, index], 0.55)
        centers.append(float(centroids[marked].mean()))
        mesh, _, _ = refine(base, marked)
        native_fields, native_goals, _ = study.fields(name, mesh)
        study.estimate(name, mesh, native_fields, native_goals)
        target_error = abs(native_goals[index] - study.exact[index])
        if target_error >= abs(coarse_goals[index] - study.exact[index]):
            raise ValueError(f"{name} target error did not decrease")
        study.mesh_evidence[name]["marked_parent_count"] = len(marked)
        study.mesh_evidence[name]["marked_parent_centroid_x"] = centers[-1]
    if not (centers[0] < 0.4 and centers[1] > 0.6):
        raise ValueError(f"Left and right target marking did not distinguish the neighborhoods: {centers}")
    if {str(path): sha256(path) for path in inputs} != identities:
        raise ValueError("Benchmark inputs changed during validation")

    summary = {
        "scope": "Manufactured small-strain isotropic plane strain TRI3 with equivalent integrated nodal loads",
        "runtime": {"python": sys.executable, "numpy": np.__version__, "scipy": scipy.__version__},
        "sha256": identities, "exact_goals": study.exact.tolist(), "meshes": study.mesh_evidence,
    }
    (output / "verification.json").write_text(json.dumps(summary, indent=2, allow_nan=False) + "\n")
    for folder in set(profiles.values()):
        path = output / folder
        if not any(path.iterdir()):
            path.rmdir()
    print(output / "verification.json")


if __name__ == "__main__":
    main()
