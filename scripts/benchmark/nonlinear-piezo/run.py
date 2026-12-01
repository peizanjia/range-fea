"""Build and run the bounded nonlinear native-FE/ROM benchmark inside this checkout."""
import argparse
import csv
import math
import hashlib
import json
import os
from pathlib import Path
import shlex
import statistics
import subprocess


ROOT = Path(__file__).resolve().parents[3]
BENCHMARK = Path(__file__).resolve().parent
MODULE_ROOT = ROOT / "src/range-workflow/python"


def under(value, base):
    path = value.resolve()
    if path == base or not path.is_relative_to(base):
        raise ValueError(f"Path must be below {base}: {path}")
    return path


def read_make_flags(path, name):
    prefix = name + " ="
    for line in path.read_text().splitlines():
        if line.startswith(prefix):
            return shlex.split(line[len(prefix):].strip())
    raise ValueError(f"Missing {name} in {path}")


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def inventory(paths):
    return {str(path.resolve()): sha256(path) for path in paths}



def clean_empty_runtime(temporary, profile):
    # Empty task-owned profiles and temporary paths are reproducible.
    for path in (temporary, *sorted(profile.glob("*")), profile):
        if path.is_dir() and not any(path.iterdir()):
            path.rmdir()


def verify_native_case(output, amplitude_mm, kind):
    def rows(name):
        with (output / name).open(newline="") as stream:
            result = [{key: float(value) for key, value in row.items()} for row in csv.DictReader(stream)]
        if not result or not all(math.isfinite(value) for row in result for value in row.values()):
            raise RuntimeError(f"Empty or nonfinite native trace: {name}")
        return result

    trace = rows(f"{kind.lower()}.csv")
    if kind == "external":
        with (output / "external-accepted.jsonl").open() as stream:
            observer = [json.loads(line) for line in stream]
    else:
        observer = rows("none-sensors.csv" if kind == "none" else "mpc-observer.csv")
    if len(trace) != 601 or len(observer) != 120:
        raise RuntimeError("Native case requires 601 FE frames and 120 charge samples")
    if any(row["step"] != index or abs(row["timeS"] - .01 * index) > 1e-14
           for index, row in enumerate(trace)):
        raise RuntimeError("Incomplete native accepted-step grid")
    if any(row["controlTick"] != index or abs(row["timeS"] - .05 * index) > 1e-14
           or not math.isfinite(row["chargeC"])
           for index, row in enumerate(observer)):
        raise RuntimeError("Incomplete native observer control grid")
    if trace[0]["qX"] != 0 or trace[0]["qY"] != amplitude_mm / 1000.:
        raise RuntimeError("Native amplitude differs from requested initial state")
    peak_voltage = max(abs(row["appliedV"]) for row in trace)
    peak_delta = max(abs(right["appliedV"] - left["appliedV"]) for left, right in zip(trace, trace[1:]))
    if peak_voltage > 3 + 1e-12 or peak_delta > .1 + 1e-12:
        raise RuntimeError("Native MPC exceeded voltage or FE-step slew limits")
    if kind == "none" and any(row["appliedV"] != 0 or row["requestedV"] != 0 for row in trace):
        raise RuntimeError("The passive study received a nonzero voltage")
    if any(row["cableTaut"] not in (0, 1) or row["cableN"] < -1e-12 for row in trace):
        raise RuntimeError("Invalid cable state or compressive cable force")
    slack = sum(left["cableTaut"] == 1 and right["cableTaut"] == 0 for left, right in zip(trace, trace[1:]))
    retaut = sum(left["cableTaut"] == 0 and right["cableTaut"] == 1 for left, right in zip(trace, trace[1:]))
    checked = {"acceptedSteps": 600, "observerCorrections": 0 if kind == "none" else 120,
            "chargeSamples": 120,
            "peakAppliedVoltageV": peak_voltage, "peakAppliedStepDeltaV": peak_delta,
            "slackTransitions": slack, "retautTransitions": retaut}
    if kind == "external":
        checked.update(verify_external(trace, observer))
    return checked


def verify_external(trace, observer):
    latencies, fallbacks = [], {}
    for index, row in enumerate(observer):
        left = index * 5
        state = row["providerState"]
        request = row["requestedV"]
        actual = trace[left]["appliedV"]
        estimate = state["observer"]["state"]
        branches = state["plannedCableTaut"]
        if (row["leftStep"] != left or row["previousAppliedV"] != actual
                or row["firstAppliedV"] != trace[left+1]["appliedV"]
                or state["tick"] != index or state["requested"] != request or state["previous"] != actual
                or not math.isfinite(request) or abs(request) > 3 or abs(request-actual) > .5 + 1e-12
                or len(estimate) != 4 or not all(math.isfinite(value) for value in estimate)
                or (branches is not None and (len(branches) != 50 or any(type(v) is not bool for v in branches)))):
            raise RuntimeError("External accepted state or timing does not match the FE trace")
        for applied in trace[left+1:left+6]:
            actual += max(-.1, min(.1, request-actual))
            if applied["requestedV"] != request or abs(applied["appliedV"]-actual) > 2e-12:
                raise RuntimeError("External provider slew reconstruction does not match the accepted FE zeros/holds")
        lag = row["prepareAndCommitMs"]
        if not math.isfinite(lag) or lag <= 0:
            raise RuntimeError("Invalid native control-step wall time")
        latencies.append(lag)
        if state["fallback"] is not None:
            reason = state["fallback"]
            fallbacks[reason] = fallbacks.get(reason, 0) + 1
    return {"nativeControlStepMsMedian": statistics.median(latencies),
            "nativeControlStepMsP95": sorted(latencies)[math.ceil(.95*len(latencies))-1],
            "nativeControlStepsOver50Ms": sum(value > 50. for value in latencies),
            "fallbacks": fallbacks}


def external_configuration(runtime, plant_path, variant, deadline_ms):
    provider = BENCHMARK / "event_controller.py"
    dependencies = [provider, plant_path, *(BENCHMARK / name for name in
                    ("event_observer.py", "event_two_mode.py", "event_predictors.py", "verify.py", "rom.py"))]
    arguments = ["-B", "-u", str(provider), str(plant_path), variant]
    if deadline_ms is not None:
        arguments.extend(("--deadline-ms", str(deadline_ms)))
    return {"transport": "stdio", "executable": str(runtime), "args": arguments,
            "cwd": str(BENCHMARK), "dependencies": list(map(str, dependencies)),
            "algorithm": {"id": "coursework-cable-mpc", "version": "1"},
            "handshakeTimeout": 10., "requestTimeout": 5.}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--libraries", type=Path, default=ROOT / "build/linux-review")
    parser.add_argument("--output", type=Path)
    parser.add_argument("--build", type=Path, default=ROOT / "build/nonlinear-piezo-20261119")
    parser.add_argument("--python", type=Path, default=ROOT / "artifacts/piezo-current-20261105/python/bin/python3")
    parser.add_argument("--reuse-build", action="store_true")
    parser.add_argument("--verify-only", action="store_true")
    parser.add_argument("--classroom-preview", choices=("LQR", "MPC"),
                        help="Export a 20-step model to run in the desktop solver")
    parser.add_argument("--small-disturbance", action="store_true", help="Freeze the 1 mm small-disturbance study")
    parser.add_argument("--sensor-only", action="store_true", help="Use the benchmark sensor-only feedback configuration")
    single_case = parser.add_mutually_exclusive_group()
    single_case.add_argument("--native-mpc-amplitude-mm", type=float, help="Run only native sensor-only MPC")
    single_case.add_argument("--native-passive-amplitude-mm", type=float, help="Run only the passive charge-sampled plant")
    single_case.add_argument("--external-amplitude-mm", type=float, help="Run only the external charge-only controller")
    parser.add_argument("--prepare-only", action="store_true", help="Export a single-case fixture without integration")
    parser.add_argument("--event-mpc", choices=("fixed", "current", "event", "locked"))
    parser.add_argument("--event-plant", type=Path, help="Qualified plant export under artifacts/")
    parser.add_argument("--event-deadline-ms", type=float, help="Apply a callback deadline with a hold fallback")
    arguments = parser.parse_args()
    flags = (("MPC", "--native-mpc-amplitude-mm", arguments.native_mpc_amplitude_mm),
             ("none", "--native-passive-amplitude-mm", arguments.native_passive_amplitude_mm),
             ("external", "--external-amplitude-mm", arguments.external_amplitude_mm))
    kind, amplitude_flag, amplitude_mm = next((item for item in flags if item[2] is not None), (None, None, None))
    if kind is not None:
        if not math.isfinite(amplitude_mm) or not 0 < amplitude_mm <= 100:
            parser.error("Native case amplitudes must be finite and in (0, 100] mm")
        if not arguments.output or arguments.verify_only or arguments.small_disturbance or arguments.classroom_preview:
            parser.error("A native single case requires fresh --output and excludes verification and preview modes")
    if arguments.prepare_only and kind is None:
        parser.error("--prepare-only requires a native single case")
    if kind == "external":
        if arguments.event_mpc is None or arguments.event_plant is None:
            parser.error("External case requires --event-mpc and --event-plant")
        if arguments.event_deadline_ms is not None and (not math.isfinite(arguments.event_deadline_ms)
                                                        or arguments.event_deadline_ms <= 0):
            parser.error("--event-deadline-ms must be finite and positive")
    elif any(value is not None for value in (arguments.event_mpc, arguments.event_plant, arguments.event_deadline_ms)):
        parser.error("Event MPC options require --external-amplitude-mm")
    if arguments.classroom_preview and (arguments.verify_only or not arguments.output):
        parser.error("--classroom-preview requires an explicit new --output and cannot use --verify-only")
    libraries = arguments.libraries.resolve()
    default_name = "nonlinear-sensor" if arguments.sensor_only else "nonlinear"
    output = under(arguments.output or ROOT / "artifacts/coursework-innovations-20261119" / default_name,
                   ROOT / "artifacts")
    build = under(arguments.build, ROOT / "build")
    if not arguments.verify_only and output.exists() and any(output.iterdir()):
        raise ValueError("Native runs require a fresh output directory. Choose --output or use --verify-only.")
    runtime = arguments.python.resolve()
    if not runtime.is_file():
        raise ValueError(f"Missing selected NumPy/SciPy Python runtime: {runtime}")
    temporary = under(output / "tmp", output)
    for path in (output, build, temporary):
        path.mkdir(parents=True, exist_ok=True)
    environment = os.environ.copy()
    environment.update(PYTHONDONTWRITEBYTECODE="1", OMP_NUM_THREADS="1", OPENBLAS_NUM_THREADS="1",
                       PYTHONPATH=str(MODULE_ROOT))
    for variable in ("TMPDIR", "TMP", "TEMP"):
        environment[variable] = str(temporary)
    profile = under(output / "profile", output)
    for name, suffix in (("XDG_CONFIG_HOME", "config"), ("XDG_DATA_HOME", "data"),
                         ("XDG_CACHE_HOME", "cache"), ("XDG_STATE_HOME", "state"),
                         ("XDG_RUNTIME_DIR", "run"), ("HOME", "home"), ("USERPROFILE", "home")):
        path = under(profile / suffix, profile)
        path.mkdir(parents=True, exist_ok=True)
        environment[name] = str(path)
    Path(environment["XDG_RUNTIME_DIR"]).chmod(0o700)
    environment["RANGE_APPLICATION_PROFILE_DIR"] = str(profile)
    executable = build / "nonlinear_benchmark"
    source = BENCHMARK / "benchmark.cpp"
    build_receipt = build / "linked-inputs.json"
    python_files = [runtime, BENCHMARK / "run.py", BENCHMARK / "rom.py", BENCHMARK / "verify.py",
                    *sorted((MODULE_ROOT / "range_workflow").rglob("*.py"))]
    native_arguments = ["--sensor-only"] if arguments.sensor_only else []
    if kind is not None:
        native_arguments.extend((amplitude_flag, str(amplitude_mm)))
    if kind == "external":
        plant_path = under(arguments.event_plant, ROOT / "artifacts")
        connection = external_configuration(runtime, plant_path, arguments.event_mpc, arguments.event_deadline_ms)
        config_path = output / "external-connection.json"
        config_path.write_text(json.dumps(connection, indent=2) + "\n", encoding="utf-8")
        python_files.extend(Path(path) for path in connection["dependencies"])
        native_arguments.extend(("--external-controller-config", str(config_path)))
    python_inputs = inventory(python_files)
    if arguments.small_disturbance:
        native_arguments.append("--small-disturbance")
    if not arguments.verify_only and not arguments.classroom_preview and kind is None:
        # Persist before model generation or any response comparison.
        contract = {
            "schemaVersion": 1, "initialDisplacementM": .001 if arguments.small_disturbance else .1,
            "dtS": .01, "controlPeriodS": .05, "steps": 600, "durationS": 6.,
            "feedbackSource": "sensor_only" if arguments.sensor_only else "full_fe",
            "validityCase": "none", "normalization": "independent nonlinear apex Y RMS over 601 accepted frames",
            "nearZeroReferenceRMSM": 1e-12, "nearZeroAbsoluteGapToleranceM": 1e-8,
            "smallMaximumNormalizedTangentGap": .05, "largeMinimumNormalizedTangentGap": .10,
            "requireSmallCableAlwaysTaut": True, "requireLargeCableSlackAndRetaut": True,
            "minimumControlledRMSReductionPercent": 30., "maximumHalvingErrorRatio": .4,
            "voltageLowerV": -3., "voltageUpperV": 3., "slewRateVPerS": 10.,
            "comparisonGrid": "initial frame and all 600 accepted right boundaries; voltage[i] held on (time[i-1],time[i]]",
        }
        (output / "study-contract.json").write_text(json.dumps(contract, indent=2) + "\n", encoding="utf-8")
    archives = [libraries / group / f"lib{group}.a" for group in
                ("range-application-lib", "range-solver-lib", "range-model-lib", "range-base-lib", "TetGen")]
    linked_inputs = None
    if not arguments.verify_only:
        flags = libraries / "range-application-lib/CMakeFiles/range-application-lib.dir/flags.make"
        compile_inputs = [source, flags, *archives]
        compile_identity = inventory(compile_inputs)
        if not arguments.reuse_build:
            defines = read_make_flags(flags, "CXX_DEFINES")
            qt_flags = shlex.split(subprocess.check_output(
                ["pkg-config", "--cflags", "--libs", "Qt6Core", "Qt6Gui", "Qt6Network"], text=True))
            includes = [f"-I{ROOT / 'src' / group / 'include'}" for group in
                        ("range-application-lib", "range-solver-lib", "range-model-lib", "range-base-lib")]
            command = ["c++", "-std=c++20", "-O2", "-fopenmp", *defines, *includes,
                       f"-I{ROOT / 'src/TetGen'}", str(source), "-o", str(executable),
                       *map(str, archives), *qt_flags, "-lcrypto"]
            with (output / "build.log").open("w") as log:
                subprocess.run(command, check=True, cwd=ROOT, env=environment, stdout=log, stderr=subprocess.STDOUT)
            if inventory(compile_inputs) != compile_identity:
                raise RuntimeError("Native benchmark sources or archives changed during compilation")
            linked_inputs = {"compile_inputs": compile_identity, "executable_sha256": sha256(executable)}
            build_receipt.write_text(json.dumps(linked_inputs, indent=2) + "\n", encoding="utf-8")
        else:
            linked_inputs = json.loads(build_receipt.read_text(encoding="utf-8"))
            if linked_inputs != {"compile_inputs": compile_identity, "executable_sha256": sha256(executable)}:
                raise RuntimeError("The reused native executable or its recorded build inputs have changed. Rebuild it.")
        controllers = (kind,) if kind else (arguments.classroom_preview,) if arguments.classroom_preview else ("none", "LQR", "MPC")
        for controller in controllers if kind is None or arguments.prepare_only else ():
            preview_arguments = ["--classroom-preview"] if arguments.classroom_preview else []
            with (output / f"{controller}-export.log").open("w") as log:
                subprocess.run([str(executable), str(output), controller, str(runtime),
                                str(MODULE_ROOT), "--export-only", *native_arguments, *preview_arguments],
                               check=True, cwd=ROOT, env=environment, stdout=log, stderr=subprocess.STDOUT)
        if arguments.classroom_preview:
            receipt = {"execution": "classroom-preview-export", "native_build": linked_inputs,
                       "python_inputs": python_inputs,
                       "model_files": inventory(sorted(output.glob("*-initial.rbm")))}
            (output / "identities.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
            print(output / f"{arguments.classroom_preview.lower()}-initial.rbm")
            return
        if kind is not None:
            execution = {"MPC": "native-sensor-only-mpc", "none": "native-passive-cable-repeated-cycles",
                         "external": "native-external-charge-only-mpc"}[kind]
            validation = {}
            if arguments.prepare_only:
                execution += "-export"
            else:
                with (output / f"{kind}.log").open("w") as log:
                    subprocess.run([str(executable), str(output), kind, str(runtime), str(MODULE_ROOT),
                                    *native_arguments], check=True, cwd=ROOT, env=environment,
                                   stdout=log, stderr=subprocess.STDOUT)
                validation = verify_native_case(output, amplitude_mm, kind)
            if inventory(python_files) != python_inputs:
                raise RuntimeError("Python benchmark inputs changed during the run")
            receipt = {
                "execution": execution, "native_build": linked_inputs,
                "sourceCommit": subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
                "amplitudeMm": amplitude_mm, "python_inputs": python_inputs,
                "validation": validation,
                "observerSampling": "Native drive-charge samples at left boundaries, every 5 FE steps",
                "verified_outputs": inventory(sorted(path for path in output.iterdir()
                    if path.suffix in (".csv", ".rbm", ".json", ".jsonl"))),
            }
            (output / "identities.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
            clean_empty_runtime(temporary, profile)
            print(output / "identities.json")
            return
        # The independently controlled ROM must pass before any native FE integration.
        with (output / "rom-first.log").open("w") as log:
            subprocess.run([str(runtime), "-B", str(ROOT / "scripts/benchmark/nonlinear-piezo/rom.py"), str(output)],
                           check=True, cwd=ROOT, env=environment, stdout=log, stderr=subprocess.STDOUT)
        processes = []
        try:
            for kind in ("none", "LQR", "MPC"):
                log = (output / f"{kind}.log").open("w")
                process = subprocess.Popen([str(executable), str(output), kind, str(runtime),
                                            str(MODULE_ROOT), *native_arguments],
                                           cwd=ROOT, env=environment, stdout=log, stderr=subprocess.STDOUT)
                processes.append((kind, process, log))
            failures = []
            for kind, process, log in processes:
                code = process.wait()
                log.close()
                if code:
                    failures.append(f"{kind} exited {code}")
            if failures:
                raise RuntimeError("; ".join(failures))
        finally:
            for _, process, log in processes:
                if process.poll() is None:
                    process.terminate()
                    process.wait()
                log.close()
    with (output / "rom.log").open("w") as log:
        subprocess.run([str(runtime), "-B", str(ROOT / "scripts/benchmark/nonlinear-piezo/rom.py"), str(output)],
                       check=True, cwd=ROOT, env=environment, stdout=log, stderr=subprocess.STDOUT)
    with (output / "verify.log").open("w") as log:
        subprocess.run([str(runtime), "-B", str(ROOT / "scripts/benchmark/nonlinear-piezo/verify.py"), str(output)],
                       check=True, cwd=ROOT, env=environment, stdout=log, stderr=subprocess.STDOUT)
    if inventory(python_files) != python_inputs:
        raise RuntimeError("Python benchmark inputs changed during the run")
    identities = {
        "sourceCommit": subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=ROOT, text=True).strip(),
        "python_inputs": python_inputs,
        "execution": "verify-only" if arguments.verify_only else "native-and-verification",
    }
    identities["verified_outputs"] = inventory(sorted(path for path in output.iterdir()
        if path.suffix in (".csv", ".rbm", ".json") and path.name not in
        ("identities.json", "verification-identities.json")))
    if linked_inputs is not None:
        identities["native_build"] = linked_inputs
    receipt_name = "verification-identities.json" if arguments.verify_only else "identities.json"
    (output / receipt_name).write_text(json.dumps(identities, indent=2) + "\n", encoding="utf-8")
    clean_empty_runtime(temporary, profile)
    print(output / "verification.json")


if __name__ == "__main__":
    main()
