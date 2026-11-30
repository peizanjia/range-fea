"""Independent ROM-only feedback using the production design and controller functions."""
import argparse
import csv
import json
from pathlib import Path
import sys

import numpy as np

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "src/range-workflow/python"))
from range_workflow import piezo_control_design as control
from range_workflow import piezo_design as design


def rollout(plant, feedback_trace=None):
    matrix = lambda key: np.array(plant[key], dtype=float)
    mass, stiffness, damping, inputs = map(matrix, ("M", "K", "C", "B"))
    source = design.SourceIdentity(plant["sourceFingerprint"],
        tuple(map(tuple, plant["dofs"])), tuple(map(tuple, plant["inputs"])),
        tuple(map(tuple, plant["outputs"])))
    modes = design.select_modes(design.compute_modes(mass, stiffness, source=source),
                                plant["design"]["selectedModes"])
    reduced = design.reduce_model(mass, stiffness, damping, inputs, modes, source=source,
        Lq=matrix("Lq"), Lv=matrix("Lv"), La=matrix("La"), Dinput=matrix("D"))
    declared = plant["design"]["continuous"]
    assert np.allclose(reduced.state_space.A, declared["A"], atol=1e-12, rtol=1e-12)
    assert np.allclose(reduced.state_space.B, declared["B"], atol=1e-12, rtol=1e-12)
    step, stride, count = plant["dt"], plant["controlEveryFESteps"], plant["steps"]
    sample = design.exact_zoh(reduced.state_space, step * stride)
    substep = design.exact_zoh(reduced.state_space, step)
    transform = matrix("T")
    initial_q = transform.T @ matrix("initialDeltaQ")
    initial_v = transform.T @ matrix("initialVelocity")
    state = np.r_[modes.Phi.T @ mass @ initial_q, modes.Phi.T @ mass @ initial_v]
    configuration = plant["configuration"]["controller"]
    kind = configuration["kind"]
    observer = None
    prior = None
    voltage0 = np.zeros(inputs.shape[1])
    applied = voltage0.copy()
    requested = voltage0.copy()
    warm = None
    if kind != "none":
        lower, upper, delta = (np.asarray(configuration[key]) for key in
                              ("voltageLower", "voltageUpper", "deltaVoltageLimits"))
        if kind == "LQR":
            controller = control.discrete_lqr(sample, configuration["Q"], configuration["R"])
        else:
            controller = control.constrained_mpc(sample, configuration["Q"], configuration["R"],
                configuration["Qf"], configuration["horizon"], lower=lower, upper=upper,
                delta=delta, control_horizon=configuration.get("controlHorizon"))
            warm = np.zeros((configuration["horizon"], inputs.shape[1]))
        if configuration.get("stateSource") == "sensor_only":
            settings = configuration["observer"]
            outputs = tuple(tuple(port) for port in plant["outputs"])
            indices = [next(index for index, port in enumerate(outputs) if port[0] == name)
                       for name in configuration["selectedOutputs"]]
            observer = control.steady_state_kalman(
                sample, settings["processCovariance"], settings["measurementCovariance"],
                selected_outputs=indices)
            certified_gain = plant["design"]["controller"]["observer"]["correctionGain"]
            np.testing.assert_allclose(observer.correction_gain, certified_gain, atol=1e-12, rtol=1e-12)
            prior = np.array(settings["initialPrior"])
    rows = []

    def record(index):
        size = modes.Phi.shape[1]
        q, v = modes.Phi @ state[:size], modes.Phi @ state[size:]
        rows.append([index, index * step, *q, *v, requested[0], applied[0]])

    record(0)
    for index in range(count):
        if index % stride == 0:
            feedback = state
            if feedback_trace is not None:
                full_q = np.array([feedback_trace[key][index] for key in ("qX", "qY")])
                full_v = np.array([feedback_trace[key][index] for key in ("vX", "vY")])
                feedback = np.r_[modes.Phi.T @ mass @ full_q, modes.Phi.T @ mass @ full_v]
            if observer is not None:
                measurement = (sample.Cy @ state + sample.Dy @ applied)[indices]
                if feedback_trace is not None:
                    # Independently assemble the actual nonlinear chord sensor,
                    # including direct electrical feedthrough at the left boundary.
                    length_change = np.hypot(full_q[0] - 1., .5 + full_q[1]) - np.sqrt(1.25)
                    measurement = np.array([.5 * applied[0] - 2. * length_change])
                prior = control.observer_correction(observer, sample, prior, measurement, applied).corrected_state
                feedback = prior
            if kind == "LQR":
                requested = control.lqr_action(controller, sample, feedback)
            elif kind == "MPC":
                proposal = control.mpc_proposal(controller, sample, feedback, applied,
                    warm_start=warm, verification_tol=configuration.get("verificationTolerance", 1e-6),
                    max_iterations=configuration.get("maxIterations", 500))
                requested, warm = proposal.first_action, proposal.next_warm_start
        if kind != "none":
            bounded = np.clip(requested, lower, upper)
            applied = np.clip(bounded, applied - delta / stride, applied + delta / stride)
        if feedback_trace is not None:
            # The native plant owns the applied interval; only its feedback action
            # is independently reconstructed here, not a second closed loop.
            applied = np.array([feedback_trace["appliedV"][index + 1]])
        state = substep.A @ state + substep.B @ applied
        if observer is not None:
            prior = substep.A @ prior + substep.B @ applied
        record(index + 1)
    return np.asarray(rows)


def main(directory):
    summaries = {}
    for kind in ("none", "lqr", "mpc"):
        plant = json.loads((directory / f"{kind}-export.json").read_text())
        trace = rollout(plant)
        with (directory / f"{kind}-independent-rom.csv").open("w", newline="") as file:
            writer = csv.writer(file)
            writer.writerow(["step", "timeS", "qX", "qY", "vX", "vY", "requestedV", "appliedV"])
            writer.writerows(trace)
        summaries[kind] = {
            "feedbackSource": plant["configuration"]["controller"].get("stateSource", "none"),
            "apexYRMSM": float(np.sqrt(np.mean(trace[:, 3]**2))),
            "peakRequestedV": float(np.max(np.abs(trace[:, -2]))),
            "peakAppliedV": float(np.max(np.abs(trace[:, -1]))),
            "initialReducedProjectionQX": float(trace[0, 2]),
            "initialReducedProjectionQY": float(trace[0, 3]),
        }
    for entry in summaries.values():
        entry["apexYRMSReductionPercent"] = 100 * (1 - entry["apexYRMSM"] / summaries["none"]["apexYRMSM"])
    for kind in ("lqr", "mpc"):
        if summaries[kind]["apexYRMSReductionPercent"] < 30.:
            raise RuntimeError(f"{kind} ROM-first suppression gate is below 30 percent")
    (directory / "independent-rom-summary.json").write_text(json.dumps(summaries, indent=2) + "\n")
    print(json.dumps(summaries, indent=2))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    main(parser.parse_args().directory.resolve())
