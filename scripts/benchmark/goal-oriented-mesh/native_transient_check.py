"""Qualify native linear TRI3 transient states against independent discrete dynamics."""

import argparse
import json
import os
from pathlib import Path
import re
import shutil
import time

import numpy as np
from scipy.sparse.linalg import splu

from benchmark import LAMBDA, MU, square_mesh
from native_check import HERE, ROOT, build_writer, run, sha256, under
from transient_reference import OMEGA, assemble, window_average


def inputs(path, mesh, system, dt, steps, carrier_spacing):
    young = MU*(3*LAMBDA+2*MU)/(LAMBDA+MU)
    poisson = LAMBDA/(2*(LAMBDA+MU))
    free = np.repeat(~np.any((mesh.nodes == 0) | (mesh.nodes == 1), axis=1), 2)
    applied = np.zeros((len(mesh.nodes)*2, 2))
    applied[free, 0] = system.force
    applied[free, 1] = system.initial_velocity
    clock = np.arange(steps+1)*dt
    # The same global history grid is used at either FE step size.
    carrier_times = np.arange(round(clock[-1]/carrier_spacing)+1)*carrier_spacing
    carrier = np.sin(OMEGA*carrier_times)
    with path.open("x") as out:
        out.write(f"{len(mesh.nodes)} {len(mesh.cells)} {young:.17g} {poisson:.17g} "
                  f"{dt:.17g} {steps} {len(carrier)}\n")
        fields = np.column_stack((mesh.nodes, applied[:, 0].reshape(-1, 2), applied[:, 1].reshape(-1, 2)))
        np.savetxt(out, fields, fmt="%.17g")
        np.savetxt(out, mesh.cells, fmt="%d")
        np.savetxt(out, np.column_stack((carrier_times, carrier)), fmt="%.17g")
    endpoints = np.interp(clock, carrier_times, carrier)
    return free, clock, endpoints


def discrete_reference(system, clock, carrier):
    """Use the displacement form of average-acceleration Newmark."""
    h = clock[1]-clock[0]
    q, v, a = np.zeros_like(system.force), system.initial_velocity.copy(), np.zeros_like(system.force)
    factor = splu(system.stiffness+4/h**2*system.mass)
    response = [np.stack((q, v, a))]
    for amplitude in carrier[1:]:
        rhs = amplitude*system.force+system.mass@(4/h**2*q+4/h*v+a)
        displacement = factor.solve(rhs)
        acceleration = 4/h**2*(displacement-q-h*v)-a
        v = v+h/2*(a+acceleration)
        q, a = displacement, acceleration
        response.append(np.stack((q, v, a)))
    return np.stack(response)


def iterations(path):
    """Extract counts only when the observed CG stdout sequence is complete."""
    sections, last = [], 0
    for line in path.read_text(errors="replace").splitlines():
        reported = re.search(r">\s+(\d+)\s+of\s+\d+\s*\|", line)
        if reported:
            current = int(reported[1])
            if current == 1 and last:
                sections.append(last)
                last = 0
            if current != last+1:
                raise ValueError("Incomplete native linear-solver iteration sequence")
            last = current
    if last:
        sections.append(last)
    return sections


def accepted_state(path, mesh, expected_step, expected_time, free):
    names = "node,x,y,ux,uy,uz,vx,vy,vz,ax,ay,az,time,step"
    with path.open() as source:
        if source.readline().strip() != names:
            raise ValueError("Unexpected native state column mapping")
        rows = np.loadtxt(source, delimiter=",", ndmin=2)
    if rows.shape != (len(mesh.nodes), 14) or not np.all(np.isfinite(rows)):
        raise ValueError("Malformed native accepted state")
    np.testing.assert_array_equal(rows[:, 0], np.arange(len(mesh.nodes)))
    np.testing.assert_array_equal(rows[:, 1:3], mesh.nodes)
    np.testing.assert_allclose(rows[:, 12], expected_time, rtol=0, atol=1e-13)
    np.testing.assert_array_equal(rows[:, 13], expected_step)
    np.testing.assert_array_equal(rows[:, [5, 8, 11]], 0.)
    state = np.stack([rows[:, start:start+2].ravel() for start in (3, 6, 9)])
    np.testing.assert_array_equal(state[:, ~free], 0.)
    return state[:, free]


def compare(system, native, reference, clock, carrier, *, carrier_goal_limit=None):
    norm = np.linalg.norm(reference, axis=(0, 2))
    errors = np.linalg.norm(native-reference, axis=(0, 2))/np.maximum(norm, 1e-30)
    residuals, recurrence = [], []
    for i, (q, v, a) in enumerate(native[1:], 1):
        force, inertial, elastic = carrier[i]*system.force, system.mass@a, system.stiffness@q
        scale = np.linalg.norm(force)+np.linalg.norm(inertial)+np.linalg.norm(elastic)
        residuals.append(float(np.linalg.norm(inertial+elastic-force)/max(scale, 1e-30)))
        q0, v0, a0 = native[i-1]
        h = clock[i]-clock[i-1]
        recurrence.append([np.linalg.norm(q-q0-h*v0-h*h*(a0+a)/4), np.linalg.norm(v-v0-h*(a0+a)/2)])
    exact_carrier = np.sin(OMEGA*clock)
    qualification = {"trajectoryRelativeL2ByField": dict(zip(("displacement", "velocity", "acceleration"), errors)),
                     "maximumPhysicalResidual": max(residuals),
                     "maximumRecurrenceResidual": dict(zip(("displacementM", "velocityMPerS"), np.max(recurrence, axis=0))),
                     "maximumCarrierEndpointError": float(np.max(np.abs(carrier-exact_carrier))),
                     "continuousForcingNote": "Assembled endpoint forces are interpolated inside FE intervals."}
    goal_passed = True
    carrier_passed = qualification["maximumCarrierEndpointError"] <= 1e-13
    if clock[-1] >= .6:
        actual = window_average(clock, native[:, 0]@system.goals, native[:, 1]@system.goals)
        expected = window_average(clock, reference[:, 0]@system.goals, reference[:, 1]@system.goals)
        relative_goal_error = float(np.linalg.norm(actual-expected)/max(np.linalg.norm(expected), 1e-30))
        qualification.update(goalM=actual.tolist(), referenceGoalM=expected.tolist(),
                             goalRelativeL2=relative_goal_error,
                             maximumGoalDifferenceM=float(np.max(np.abs(actual-expected))))
        goal_passed = relative_goal_error <= 1e-7
        if carrier_goal_limit is not None:
            analytic = discrete_reference(system, clock, exact_carrier)
            analytic_goal = window_average(clock, analytic[:, 0]@system.goals, analytic[:, 1]@system.goals)
            carrier_error = float(np.max(np.abs(expected-analytic_goal)))
            qualification.update(analyticCarrierDiscreteGoalM=analytic_goal.tolist(),
                                 carrierGoalAbsoluteErrorM=carrier_error, carrierGoalErrorLimitM=carrier_goal_limit)
            carrier_passed = carrier_error <= carrier_goal_limit
    qualification["passed"] = bool(max(errors) <= 1e-7 and max(residuals) <= 1e-8
                                   and carrier_passed and goal_passed)
    return qualification


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--libraries", type=Path, default=ROOT / "build/coursework-gui")
    parser.add_argument("--build", type=Path, default=ROOT / "build/coursework-space-time-native")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--full", action="store_true", help="Integrate through the full registered one-second observation")
    parser.add_argument("--divisions", type=int, choices=(8, 12, 16), default=8)
    parser.add_argument("--step-ms", type=float, choices=(2.5, 1.25), default=2.5)
    parser.add_argument("--carrier-knot-ms", type=float, choices=(1.25, 12.5), default=1.25,
                        help="Use the registered global force history grid for all nodes")
    args = parser.parse_args()
    approximate_carrier = args.carrier_knot_ms == 12.5
    if approximate_carrier and not args.full:
        parser.error("The sampled 12.5 ms carrier requires a complete goal window to verify its interpolation error")
    output = under(args.output, ROOT / "artifacts")
    build = under(args.build, ROOT / "build")
    libraries = under(args.libraries, ROOT / "build")
    output.mkdir(parents=True)
    build.mkdir(parents=True, exist_ok=True)
    environment = os.environ.copy()
    folders = {"HOME": "homedir", "TMPDIR": "tmp", "TMP": "tmp", "TEMP": "tmp", "XDG_CONFIG_HOME": "config",
               "XDG_DATA_HOME": "data", "XDG_CACHE_HOME": "cache", "XDG_STATE_HOME": "state",
               "XDG_RUNTIME_DIR": "runtime", "RANGE_APPLICATION_PROFILE_DIR": "profile"}
    for variable, folder in folders.items():
        path = output / folder
        path.mkdir(mode=0o700, exist_ok=True)
        environment[variable] = str(path)
    environment.update(OMP_NUM_THREADS="1", OPENBLAS_NUM_THREADS="1", PYTHONDONTWRITEBYTECODE="1")
    solver = libraries / "fea-solver/fea-solver"
    flags = libraries / "range-model-lib/CMakeFiles/range-model-lib.dir/flags.make"
    archives = [libraries / group / f"lib{group}.a" for group in ("range-model-lib", "range-base-lib", "TetGen")]
    bound = [solver, flags, *archives, Path(__file__), *(HERE / name for name in
            ("benchmark.py", "transient_reference.py", "native_check.py", "native_model.cpp"))]
    digests = {str(path.resolve()): sha256(path) for path in bound}
    started = time.perf_counter()
    writer = build_writer(flags, archives, build, output, environment)
    writer_hash = sha256(writer)
    dt = args.step_ms/1000
    steps = round(1/dt) if args.full else 20
    mesh, system = square_mesh(args.divisions), assemble(args.divisions)
    model, fixture = output / "problem.rbm", output / "transient.dat"
    carrier_spacing = args.carrier_knot_ms/1000
    free, clock, carrier = inputs(fixture, mesh, system, dt, steps, carrier_spacing)
    measured = {"write": run([writer, "create-transient", fixture, model], output, environment, output / "write.log")}
    shutil.copyfile(model, output / "input.rbm")
    measured["solve"] = run([solver, f"--file={model}", "--nthreads=1"], output, environment, output / "solve.log",
                            timeout=600 if args.full else 120)
    expected_payloads = [output / f"problem-{ordinal:05d}.rbm" for ordinal in range(1, steps+1)]
    if sorted(output.glob("problem-*.rbm")) != expected_payloads:
        raise ValueError("Native result payloads do not match the accepted time grid")
    reference = discrete_reference(system, clock, carrier)
    native = [reference[0]]  # Time zero is prescribed and has no persisted result payload.
    states = output / "extracted"
    states.mkdir()
    measured["extract"] = []
    for step, payload in enumerate(expected_payloads, 1):
        extracted = states / f"step-{step:05d}.csv"
        measured["extract"].append(run([writer, "extract-state", payload, extracted], output,
                                           environment, states / f"step-{step:05d}.log"))
        native.append(accepted_state(extracted, mesh, step, clock[step], free))
    metrics = compare(system, np.stack(native), reference, clock, carrier,
                      carrier_goal_limit=1e-7 if approximate_carrier else None)
    totals = iterations(output / "solve.log")
    if len(totals) < steps:
        raise ValueError("Native iteration log did not cover every accepted step")
    if sha256(writer) != writer_hash or any(sha256(Path(path)) != digest for path, digest in digests.items()):
        raise ValueError("Native fixture or qualification inputs changed during the run")
    result = {"scope": "full observation window" if args.full else "native 20-step preflight",
              "stepS": dt, "carrierKnotS": carrier_spacing, "divisions": args.divisions, "acceptedSteps": steps,
              "triangles": len(mesh.cells), "freeDOFs": int(np.sum(free)),
              "metrics": metrics, "allObservedLinearSolveIterationCounts": totals,
              "nativeLinearSolveIterationTotal": sum(totals),
              "cost": measured, "totalWallSeconds": time.perf_counter()-started,
              "inputsSha256": {**digests, str(writer): writer_hash, "transient.dat": sha256(fixture),
                               "input.rbm": sha256(output / "input.rbm")},
              "payloadSha256": {path.name: sha256(path) for path in expected_payloads}}
    (output / "verification.json").write_text(json.dumps(result, indent=2, allow_nan=False)+"\n")
    for folder in set(folders.values()):
        path = output / folder
        if not any(path.iterdir()):
            path.rmdir()
    print(output / "verification.json")
    return 0 if metrics["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
