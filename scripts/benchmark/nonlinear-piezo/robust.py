"""Tune ROM MPC effort on uncertain truss cases and evaluate withheld combinations."""
import argparse
from dataclasses import dataclass
import json
import math
from pathlib import Path

import numpy as np

from rom import control, design


@dataclass(frozen=True)
class Case:
    name: str
    displacement: float = .1
    rigidity_factor: float = 1.
    actuator_factor: float = 1.
    damping_factor: float = 1.
    disturbance_n: float = 0.


DESIGN_CASES = (
    Case("nominal"),
    Case("weak_actuator", actuator_factor=.75),
    Case("stiff_low_damping", rigidity_factor=1.15, damping_factor=.65),
    Case("soft_high_displacement", displacement=.13, rigidity_factor=.85),
)
HOLDOUT_CASES = (
    Case("soft_weak_forced", .12, .88, .72, .7, .12),
    Case("stiff_high_displacement", .14, 1.18, .85, 1.25),
    Case("light_excitation", .06, 1.05, 1.15, 1.1, .08),
)
REFERENCE_LENGTH = math.sqrt(1.25)


def derivative(state, voltage, time, case):
    x, y, vx, vy = state
    height = .5 + y
    left = math.hypot(x+1, height)
    right = math.hypot(x-1, height)
    stiffness = 40 * case.rigidity_factor / REFERENCE_LENGTH
    extension_force = stiffness * (left - REFERENCE_LENGTH)
    left_force = (extension_force + max(0., 1 + extension_force)) / left
    right_force = (stiffness * (right - REFERENCE_LENGTH) + 2*case.actuator_factor*voltage) / right
    damping = .2 * case.damping_factor
    background = 1 / REFERENCE_LENGTH
    transverse = .5*background + case.disturbance_n*math.sin(2*math.pi*.55*time)
    return np.array([vx, vy,
                     (background - damping*vx - left_force*(x+1) - right_force*(x-1))/2,
                     (transverse - damping*vy - (left_force+right_force)*height)/2])


def advance(state, voltage, time, dt, case, subdivisions):
    h = dt / subdivisions
    for index in range(subdivisions):
        left = time + index*h
        k1 = derivative(state, voltage, left, case)
        k2 = derivative(state+h*k1/2, voltage, left+h/2, case)
        k3 = derivative(state+h*k2/2, voltage, left+h/2, case)
        k4 = derivative(state+h*k3, voltage, left+h, case)
        state = state + h*(k1+2*k2+2*k3+k4)/6
    return state


def prepare_model(plant):
    mass, stiffness, damping, actuator = (np.array(plant[key]) for key in ("M", "K", "C", "B"))
    source = design.SourceIdentity(plant["sourceFingerprint"], tuple(map(tuple, plant["dofs"])),
                                   tuple(map(tuple, plant["inputs"])), tuple(map(tuple, plant["outputs"])))
    modes = design.select_modes(design.compute_modes(mass, stiffness, source=source),
                                plant["design"]["selectedModes"])
    measurement = {key: np.array(plant[key]) for key in ("Lq", "Lv", "La", "D")}
    reduced = design.reduce_model(mass, stiffness, damping, actuator, modes, source=source,
                                  Lq=measurement["Lq"], Lv=measurement["Lv"],
                                  La=measurement["La"], Dinput=measurement["D"])
    dt, stride = plant["dt"], plant["controlEveryFESteps"]
    configuration = plant["configuration"]["controller"]
    if (mass.shape != (2, 2) or actuator.shape != (2, 1) or modes.Phi.shape != (2, 1)
            or configuration["kind"] != "MPC" or configuration.get("stateSource") != "full_fe"):
        raise ValueError("This study requires the two-DOF mixed truss MPC export with full-state projection")
    np.testing.assert_allclose(mass, 2*np.eye(2), atol=1e-13, rtol=0)
    np.testing.assert_allclose(reduced.state_space.A, plant["design"]["continuous"]["A"],
                               atol=1e-12, rtol=1e-12)
    return design.exact_zoh(reduced.state_space, dt*stride), modes.Phi.T@mass


def rollout(plant, model, projection, regulator, case, subdivisions):
    configuration = plant["configuration"]["controller"]
    low, high, delta = (float(configuration[key][0]) for key in
                        ("voltageLower", "voltageUpper", "deltaVoltageLimits"))
    state = np.array([0., case.displacement, 0., 0.])
    dt, stride, steps = (plant[key] for key in ("dt", "controlEveryFESteps", "steps"))
    warm = None
    requested = 0.
    applied = 0.
    slew = delta / stride
    motion, voltages = [state[1]], [0.]
    for index in range(steps):
        if regulator is not None and index % stride == 0:
            feedback = np.r_[projection@state[:2], projection@state[2:]]
            proposal = control.mpc_proposal(regulator, model, feedback, [applied], warm_start=warm)
            requested, warm = float(proposal.first_action[0]), proposal.next_warm_start
        applied = min(max(min(max(requested, low), high), applied-slew), applied+slew)
        state = advance(state, applied, index*dt, dt, case, subdivisions)
        motion.append(state[1])
        voltages.append(applied)
    peak = max(map(abs, voltages))
    if peak > max(abs(low), abs(high)) + 1e-12 or np.max(abs(np.diff(voltages))) > slew + 1e-12:
        raise RuntimeError("The applied-voltage envelope was violated")
    return {"tip_rms_m": float(np.linalg.norm(motion)/math.sqrt(len(motion))),
            "voltage_peak_v": peak,
            "voltage_rms_v": float(np.linalg.norm(voltages)/math.sqrt(len(voltages)))}


def study(plant):
    model, projection = prepare_model(plant)
    config = plant["configuration"]["controller"]
    input_limits = dict(lower=config["voltageLower"], upper=config["voltageUpper"],
                        delta=config["deltaVoltageLimits"])
    candidates = {
        scale: control.constrained_mpc(model, config["Q"], scale*np.array(config["R"]), config["Qf"],
                                       config["horizon"], control_horizon=config.get("controlHorizon"), **input_limits)
        for scale in (.5, 1., 2., 4.)
    }
    def compare(cases, scales, subdivisions):
        summary = {}
        for case in cases:
            passive = rollout(plant, model, projection, None, case, subdivisions)
            controlled = {}
            for scale in scales:
                metrics = rollout(plant, model, projection, candidates[scale], case, subdivisions)
                metrics["rms_reduction"] = 1 - metrics["tip_rms_m"]/passive["tip_rms_m"]
                controlled[str(scale)] = metrics
            summary[case.name] = {"uncontrolled": passive, "controlled": controlled}
        return summary

    training = compare(DESIGN_CASES, candidates, 4)
    worst = {scale:min(row["controlled"][str(scale)]["rms_reduction"] for row in training.values())
             for scale in candidates}
    chosen = max(worst, key=worst.get)
    validation = compare(HOLDOUT_CASES, sorted({1., chosen}), 8)
    refinement = compare(HOLDOUT_CASES, sorted({1., chosen}), 16)
    differences = [abs(result["rms_reduction"] - refinement[name]["controlled"][scale]["rms_reduction"])
                   for name, row in validation.items() for scale, result in row["controlled"].items()]
    max_change = max(differences)
    if max_change > .001:
        raise RuntimeError("Time integration must resolve the held-out controller comparison")
    worst_heldout = min(row["controlled"][str(chosen)]["rms_reduction"] for row in refinement.values())
    if worst_heldout < .5:
        raise RuntimeError("The selected controller did not meet the 50% held-out reduction target")
    return {"scope": "offline full-coordinate nonlinear truss; fixed nominal ROM and full-state projection",
            "source_fingerprint": plant["sourceFingerprint"], "selected_effort_multiplier": chosen,
            "worst_design_reductions": worst, "design": training, "held_out": refinement,
            "selected_worst_heldout_rms_reduction": worst_heldout,
            "max_heldout_reduction_change_on_step_halving": max_change}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("native_mpc_export", type=Path)
    args = parser.parse_args()
    study_result = study(json.loads(args.native_mpc_export.read_text(encoding="utf-8")))
    print(json.dumps(study_result, indent=2, allow_nan=False))


if __name__ == "__main__":
    main()
