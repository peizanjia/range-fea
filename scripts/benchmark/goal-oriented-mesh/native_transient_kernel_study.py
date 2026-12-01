"""Verify the production time integrator on independent TRI3 matrices over the full goal window."""

import argparse
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys
import time

import numpy as np
import scipy

from benchmark import exact_goals
from native_check import HERE, ROOT, run, sha256, under
from native_transient_check import compare, discrete_reference, iterations
from transient_reference import AMPLITUDE, ModalReference, OMEGA, WINDOW, assemble, window_average


DIVISIONS = (8, 12, 16)
STEPS_S = (.0025, .00125, .000625)


def compile_probe(libraries, build, output, environment):
    owner = libraries / "range-solver-lib"
    flags = owner / "CMakeFiles/range-solver-lib.dir/flags.make"
    defines = next(shlex.split(line.split("=", 1)[1]) for line in flags.read_text().splitlines()
                   if line.startswith("CXX_DEFINES ="))
    support = ("range-solver-lib", "range-model-lib", "range-base-lib")
    includes = [f"-I{ROOT / 'src' / group / 'include'}" for group in support]
    archives = [libraries / group / f"lib{group}.a" for group in (*support, "TetGen")]
    source = HERE / "transient_kernel_probe.cpp"
    binary = build / "transient_kernel_probe"
    qt = shlex.split(subprocess.check_output(
        ["pkg-config", "--cflags", "--libs", "Qt6Core", "Qt6Gui", "Qt6Network"], text=True, env=environment))
    bound = [source, Path(__file__), flags, *archives, Path(sys.executable), *(HERE / path for path in
                    ("benchmark.py", "transient_reference.py", "native_check.py", "native_transient_check.py"))]
    identities = {str(path.resolve()): sha256(path) for path in bound}
    command = [os.environ.get("CXX", "c++"), "-O2", "-std=c++20", "-fopenmp", *defines,
               *includes, str(source), *map(str, archives), *qt, "-lcrypto", "-o", str(binary)]
    cost = run(command, ROOT, environment, output / "build.log")
    identities[str(binary)] = sha256(binary)
    return binary, identities, cost


def write_case(path, system, dt, count):
    operators = [system.mass.tocoo(), system.stiffness.tocoo()]
    for matrix in operators:
        matrix.eliminate_zeros()
    with path.open("x") as out:
        out.write(f"{len(system.force)} {dt:.17g} {count} {operators[0].nnz} {operators[1].nnz}\n")
        np.savetxt(out, np.column_stack((system.force, system.initial_velocity)), fmt="%.17g")
        for matrix in operators:
            np.savetxt(out, np.column_stack((matrix.row, matrix.col, matrix.data)), fmt=("%d", "%d", "%.17g"))
    return [matrix.nnz for matrix in operators]


def read_response(path, clock, dofs):
    with path.open() as source:
        if source.readline().strip() != "step,time,dof,q,v,a":
            raise ValueError("Production kernel result columns differ from the contract")
        rows = np.loadtxt(source, delimiter=",", ndmin=2)
    if rows.shape != (len(clock)*dofs, 6) or not np.all(np.isfinite(rows)):
        raise ValueError("Production kernel did not return all accepted samples")
    blocks = rows.reshape(len(clock), dofs, 6)
    np.testing.assert_array_equal(blocks[:, :, 0], np.broadcast_to(np.arange(len(clock))[:, None], blocks.shape[:2]))
    np.testing.assert_allclose(blocks[:, :, 1], np.broadcast_to(clock[:, None], blocks.shape[:2]), atol=1e-13, rtol=0.)
    np.testing.assert_array_equal(blocks[:, :, 2], np.broadcast_to(np.arange(dofs)[None, :], blocks.shape[:2]))
    return blocks[:, :, 3:].transpose(0, 2, 1)


def case(binary, system, modal, semidiscrete_goal, continuum_goal, dt, directory, environment):
    started = time.perf_counter()
    directory.mkdir()
    count = round(1/dt)
    path, result = directory / "operators.dat", directory / "states.csv"
    nnz = write_case(path, system, dt, count)
    assembly_elapsed = time.perf_counter()-started
    solve_elapsed = run([binary, path, result], directory, environment, directory / "solve.log")
    reference_started = time.perf_counter()
    clock = np.arange(count+1)*dt
    response = read_response(result, clock, len(system.force))
    carrier = np.sin(OMEGA*clock)
    reference = discrete_reference(system, clock, carrier)
    metrics = compare(system, response, reference, clock, carrier)
    approx = np.asarray(metrics["goalM"])
    quadrature = window_average(clock, modal.goal_history(clock), modal.goal_velocity_history(clock))-semidiscrete_goal
    counts = iterations(directory / "solve.log")
    if len(counts) < count:
        raise ValueError("Native iteration log does not cover the accepted time grid")
    return {"dtS": dt, "acceptedSteps": count, "freeDOFs": len(system.force), "operatorNonzeros": dict(zip(("M", "K"), nnz)),
            "metrics": metrics, "signedTotalErrorM": (approx-continuum_goal).tolist(),
            "signedTimeErrorM": (approx-semidiscrete_goal).tolist(),
            "signedSpatialErrorM": (semidiscrete_goal-continuum_goal).tolist(),
            "exactResponseHermiteQuadratureErrorM": quadrature.tolist(),
            "linearSolveCallsLogged": len(counts), "linearIterationsLogged": sum(counts),
            "cost": {"writeOperatorsSeconds": assembly_elapsed, "solve": solve_elapsed,
                     "comparisonSeconds": time.perf_counter()-reference_started,
                     "caseWallSeconds": time.perf_counter()-started},
            "inputSha256": sha256(path), "stateSha256": sha256(result), "solveLogSha256": sha256(directory / "solve.log")}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--libraries", type=Path, default=ROOT / "build/coursework-gui")
    parser.add_argument("--build", type=Path, default=ROOT / "build/coursework-space-time-kernel")
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    output = under(args.output, ROOT / "artifacts")
    build = under(args.build, ROOT / "build")
    libraries = under(args.libraries, ROOT / "build")
    output.mkdir(parents=True)
    build.mkdir(parents=True, exist_ok=True)
    environment = os.environ.copy()
    folders = {"HOME": "homedir", "TMPDIR": "tmp", "TMP": "tmp", "TEMP": "tmp", "XDG_CONFIG_HOME": "config",
               "XDG_DATA_HOME": "data", "XDG_CACHE_HOME": "cache", "XDG_STATE_HOME": "state",
               "XDG_RUNTIME_DIR": "runtime", "RANGE_APPLICATION_PROFILE_DIR": "profile"}
    for variable, name in folders.items():
        path = output / name
        path.mkdir(mode=0o700, exist_ok=True)
        environment[variable] = str(path)
    environment.update(OMP_NUM_THREADS="1", OPENBLAS_NUM_THREADS="1", PYTHONDONTWRITEBYTECODE="1")
    binary, identities, compile_cost = compile_probe(libraries, build, output, environment)
    sine_mean = (np.cos(OMEGA*WINDOW[0])-np.cos(OMEGA*WINDOW[1]))/(OMEGA*(WINDOW[1]-WINDOW[0]))
    continuum_goal = AMPLITUDE*exact_goals()*sine_mean
    settings = {"divisions": list(DIVISIONS), "dtS": list(STEPS_S), "windowS": list(WINDOW),
                "requiredOrders": [1.7, 2.3], "maximumQuadratureErrorM": 1e-7,
                "inputsSha256": identities, "runtime": {"numpy": np.__version__, "scipy": scipy.__version__}}
    (output / "contract.json").write_text(json.dumps(settings, indent=2, allow_nan=False)+"\n")
    results = {}
    for divisions in DIVISIONS:
        started = time.perf_counter()
        system = assemble(divisions)
        assembly_time = time.perf_counter()-started
        modal = ModalReference(system)
        semidiscrete_goal = modal.goal()
        reference_time = time.perf_counter()-started-assembly_time
        cases = [case(binary, system, modal, semidiscrete_goal, continuum_goal, dt,
                      output / f"h{divisions}-dt{round(dt*1e6)}us", environment) for dt in STEPS_S]
        errors = np.abs([item["signedTimeErrorM"] for item in cases])
        orders = np.log2(errors[:-1]/errors[1:])
        gates = {"productionKernelAgreement": all(item["metrics"]["passed"] for item in cases),
                 "bothObservedOrders": bool(np.all((orders >= 1.7) & (orders <= 2.3))),
                 "goalQuadratureError": all(max(map(abs, item["exactResponseHermiteQuadratureErrorM"])) <= 1e-7 for item in cases)}
        results[divisions] = {"cases": cases, "orders": orders.tolist(), "gates": gates,
                              "assemblyWallSeconds": assembly_time, "modalReferenceWallSeconds": reference_time}
        print(f"Completed production kernel comparisons on {divisions}×{divisions}", flush=True)
    if any(sha256(Path(path)) != digest for path, digest in identities.items()):
        raise ValueError("Kernel inputs changed during verification")
    passed = all(all(item["gates"].values()) for item in results.values())
    summary = {"scope": "Production time integration kernel on independently assembled TRI3 operators",
               "normalModelPath": "Separately qualified in the 20-step native preflight",
               "contractSha256": sha256(output / "contract.json"), "continuumGoalM": continuum_goal.tolist(),
               "compileCost": compile_cost, "cases": results, "passed": passed}
    (output / "verification.json").write_text(json.dumps(summary, indent=2, allow_nan=False)+"\n")
    for name in set(folders.values()):
        path = output / name
        if not any(path.iterdir()):
            path.rmdir()
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
