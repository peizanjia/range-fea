"""Compare native nonlinear FE to independent mechanics and the frozen full tangent."""
import argparse
import csv
import json
import math
from pathlib import Path

import numpy as np
from scipy.linalg import expm

from rom import rollout


def read_trace(path):
    with path.open(newline="") as file:
        rows = list(csv.DictReader(file))
    assert rows, path
    result = {key: np.array([float(row[key]) for row in rows]) for key in rows[0]}
    assert all(np.all(np.isfinite(values)) for values in result.values()), path
    return result


def rms(values):
    return float(np.sqrt(np.mean(np.square(values))))


def independent_acceleration(position, velocity, voltage):
    """Effective scalar laws assembled directly, independent of native element calls."""
    length0 = math.sqrt(1.25)
    apex = np.array([position[0], .5 + position[1]])
    force = np.zeros(2)
    for kind, anchor in (("passive", (-1., 0.)), ("piezo", (1., 0.)), ("cable", (-1., 0.))):
        chord = apex - anchor
        length = np.linalg.norm(chord)
        tension = 40. / length0 * (length - length0)
        if kind == "piezo":
            tension += 2. * voltage
        elif kind == "cable":
            tension = max(0., 1. + tension)
        force += tension * chord / length
    external = np.array([1., .5]) / length0
    return (external - .2 * velocity - force) / 2.


def independent_nonlinear(initial, applied, dt, subdivisions):
    history = [initial.copy()]
    state = initial.copy()
    step = dt / subdivisions

    def derivative(value, voltage):
        return np.r_[value[2:], independent_acceleration(value[:2], value[2:], voltage)]

    for voltage in applied:
        for _ in range(subdivisions):
            k1 = derivative(state, voltage)
            k2 = derivative(state + step * k1 / 2, voltage)
            k3 = derivative(state + step * k2 / 2, voltage)
            k4 = derivative(state + step * k3, voltage)
            state += step * (k1 + 2 * k2 + 2 * k3 + k4) / 6
        history.append(state.copy())
    return np.asarray(history)


def fixed_tangent(plant, initial, applied, dt, selected=False):
    matrix_m, matrix_c, matrix_k, matrix_b = (np.asarray(plant[key]) for key in ("M", "C", "K", "B"))
    basis = np.asarray(plant["design"]["Phi"])
    full_m = matrix_m.copy()
    if selected:
        matrix_m = basis.T @ matrix_m @ basis
        matrix_c = basis.T @ matrix_c @ basis
        matrix_k = basis.T @ matrix_k @ basis
        matrix_b = basis.T @ matrix_b
        state = np.r_[basis.T @ full_m @ initial[:2], basis.T @ full_m @ initial[2:]]
    else:
        state = initial.copy()
    count = len(matrix_m)
    a = np.block([[np.zeros((count, count)), np.eye(count)],
                  [-np.linalg.solve(matrix_m, matrix_k), -np.linalg.solve(matrix_m, matrix_c)]])
    b = np.r_[np.zeros((count, 1)), np.linalg.solve(matrix_m, matrix_b)]
    augmented = np.block([[a, b], [np.zeros((1, 2 * count + 1))]])
    transition = expm(dt * augmented)
    ad, bd = transition[:-1, :-1], transition[:-1, -1]
    history = []
    for voltage in np.r_[applied, 0.]:
        if selected:
            history.append(np.r_[basis @ state[:count], basis @ state[count:]])
        else:
            history.append(state.copy())
        state = ad @ state + bd * voltage
    return np.asarray(history)


def write_comparison(path, time, native, nonlinear, linear, modal):
    with path.open("w", newline="") as file:
        writer = csv.writer(file)
        writer.writerow(["timeS", "nativeQX", "nativeQY", "independentNonlinearQX",
                         "independentNonlinearQY", "fixedFullTangentQX", "fixedFullTangentQY",
                         "fixedROMQX", "fixedROMQY"])
        for t, n, reference, full, rom in zip(time, native, nonlinear, linear, modal):
            writer.writerow([t, *n[:2], *reference[:2], *full[:2], *rom[:2]])


def verify_charge_observer(directory, kind, trace, plant, ticks):
    configuration = plant["configuration"]["controller"]
    assert configuration["selectedOutputs"] == ["drive"], kind
    sensor = read_trace(directory / f"{kind}-observer.csv")
    samples = ticks - 1
    np.testing.assert_array_equal(sensor["controlTick"], np.arange(len(ticks)))
    np.testing.assert_array_equal(sensor["timeS"], trace["timeS"][samples])
    length_change = np.hypot(trace["qX"][samples] - 1., .5 + trace["qY"][samples]) - math.sqrt(1.25)
    charge = .5 * trace["appliedV"][samples] - 2 * length_change
    np.testing.assert_allclose(sensor["chargeC"], charge, rtol=0, atol=1e-12)

    design = plant["design"]
    certificate = design["controller"]["observer"]
    gain = np.array(certificate["correctionGain"]).ravel()
    poles = max(abs(complex(*pole)) for pole in certificate["closedPoles"])
    assert poles < 1 and certificate["riccatiRelativeResidual"] < 1e-8, kind
    sensor_index = plant["outputs"].index(["drive", "C"])
    readout = np.array(design["discrete"]["Cy"][sensor_index])
    direct = design["discrete"]["D"][sensor_index][0]
    state = np.array(configuration["observer"]["initialPrior"])
    a = np.array(design["substep"]["A"])
    b = np.array(design["substep"]["B"]).ravel()
    estimate_error = 0.
    innovation_error = 0.
    for sequence, left in enumerate(samples):
        innovation = charge[sequence] - readout @ state - direct * trace["appliedV"][left]
        state = state + gain * innovation
        estimate = np.array([sensor["modalDisplacement"][sequence], sensor["modalVelocity"][sequence]])
        estimate_error = max(estimate_error, float(np.max(np.abs(estimate - state))))
        innovation_error = max(innovation_error, abs(innovation - sensor["innovationC"][sequence]))
        right = samples[sequence+1] if sequence+1 < len(samples) else len(trace["step"]) - 1
        for applied in trace["appliedV"][left+1:right+1]:
            state = a @ state + b * applied
    assert estimate_error < 1e-9 and innovation_error < 1e-10, (kind, estimate_error, innovation_error)
    return {
        "sensor": "drive actuator charge",
        "acceptedControlSamples": len(samples),
        "maximumObserverPoleMagnitude": poles,
        "peakInnovationC": float(max(abs(sensor["innovationC"]))),
        "peakRecomputedInnovationErrorC": float(innovation_error),
        "peakRecomputedModalCorrectionError": estimate_error,
    }


def verify(directory):
    contract_path = directory / "study-contract.json"
    contract = json.loads(contract_path.read_text()) if contract_path.exists() else None
    summaries = {}
    baseline = None
    for kind in ("none", "lqr", "mpc"):
        trace = read_trace(directory / f"{kind}.csv")
        fixture = json.loads((directory / f"{kind}-fixture.json").read_text())
        plant = json.loads((directory / f"{kind}-export.json").read_text())
        dt, steps = fixture["dt"], fixture["steps"]
        small = fixture["initialDisplacementM"] == .001
        assert fixture["initialDisplacementM"] in (.001, .1), kind
        assert dt == .01 and steps == 600, kind
        assert plant["dt"] == dt and plant["steps"] == steps and plant["controlEveryFESteps"] == 5, kind
        if contract is not None:
            assert contract["initialDisplacementM"] == fixture["initialDisplacementM"], kind
            assert contract["dtS"] == dt and contract["steps"] == steps, kind
            assert contract["controlPeriodS"] == dt * plant["controlEveryFESteps"], kind
        assert np.array_equal(trace["step"], np.arange(steps + 1)), kind
        assert np.allclose(trace["timeS"], dt * np.arange(steps + 1), atol=1e-15, rtol=0), kind
        assert len(plant["M"]) == 2 and len(plant["design"]["selectedModes"]) == 1, kind
        assert np.allclose(plant["M"], 2 * np.eye(2), atol=1e-14, rtol=0), kind
        native = np.stack([trace[key] for key in ("qX", "qY", "vX", "vY")], axis=1)
        initial = np.array([0., fixture["initialDisplacementM"], 0., 0.])
        assert np.array_equal(native[0], initial), kind
        applied = trace["appliedV"][1:]
        reference = independent_nonlinear(initial, applied, dt, 128)
        reference_check = independent_nonlinear(initial, applied, dt, 64)
        native_error = np.linalg.norm(native[:, :2] - reference[:, :2], axis=1).max()
        native_velocity_error = np.linalg.norm(native[:, 2:] - reference[:, 2:], axis=1).max()
        refinement_errors = []
        refinement_velocity_errors = []
        for subdivisions in (2, 4):
            refined = read_trace(directory / f"{kind}-refine{subdivisions}.csv")
            assert np.array_equal(refined["step"], trace["step"]), kind
            assert np.array_equal(refined["timeS"], trace["timeS"]), kind
            assert np.array_equal(refined["appliedV"], trace["appliedV"]), kind
            refined_states = np.stack([refined[key] for key in ("qX", "qY", "vX", "vY")], axis=1)
            error = np.linalg.norm(refined_states[:, :2] - reference[:, :2], axis=1).max()
            refinement_errors.append(float(error))
            refinement_velocity_errors.append(float(np.linalg.norm(
                refined_states[:, 2:] - reference[:, 2:], axis=1).max()))
        assert refinement_errors[0] < .4 * native_error, (kind, native_error, refinement_errors)
        assert refinement_errors[1] < .4 * refinement_errors[0], (kind, refinement_errors)
        assert refinement_velocity_errors[0] < .4 * native_velocity_error, kind
        assert refinement_velocity_errors[1] < .4 * refinement_velocity_errors[0], kind
        reference_position_error = float(np.linalg.norm(
            reference[:, :2] - reference_check[:, :2], axis=1).max())
        reference_velocity_error = float(np.linalg.norm(
            reference[:, 2:] - reference_check[:, 2:], axis=1).max())
        # The reference must meet absolute SI budgets and resolve the finest
        # native error by at least three orders of magnitude, including cable kinks.
        position_budget = min(1e-8, .001 * refinement_errors[1])
        velocity_budget = min(1e-7, .001 * refinement_velocity_errors[1])
        assert reference_position_error < position_budget, (kind, reference_position_error, position_budget)
        assert reference_velocity_error < velocity_budget, (kind, reference_velocity_error, velocity_budget)
        assert np.max(trace["residualNorm"]) < 1e-7, kind
        if kind == "none":
            assert np.all(trace["appliedV"] == 0), kind
            baseline = rms(trace["qY"])
        else:
            assert np.max(np.abs(applied)) <= 3. + 1e-12, kind
            assert np.max(np.abs(np.diff(trace["appliedV"]))) <= .1 + 1e-12, kind
        fixed = fixed_tangent(plant, initial, applied, dt)
        modal = fixed_tangent(plant, initial, applied, dt, selected=True)
        nonlinear_linear_gap = rms(reference[:, 1] - fixed[:, 1])
        # This threshold requires a resolved geometric effect well above time discretization.
        if not small:
            assert nonlinear_linear_gap > 5 * rms(native[:, 1] - reference[:, 1]), kind
        reference_rms = rms(reference[:, 1])
        normalized_gap = nonlinear_linear_gap / reference_rms if reference_rms > 1e-12 else None
        if kind == "none":
            if small:
                assert np.all(trace["cableTaut"] == 1), kind
                assert nonlinear_linear_gap <= (.05 * reference_rms if normalized_gap is not None else 1e-8), kind
            else:
                assert normalized_gap is not None and normalized_gap >= .10, kind
        summary = {
            "acceptedFESteps": steps,
            "fullFreeDOFs": 2,
            "retainedModes": 1,
            "apexYRMSM": rms(trace["qY"]),
            "apexYRMSReductionPercent": 100 * (1 - rms(trace["qY"]) / baseline),
            "peakAppliedV": float(np.max(np.abs(applied))),
            "peakRequestedAppliedGapV": float(np.max(np.abs(trace["requestedV"] - trace["appliedV"]))),
            "nativeVsIndependentNonlinearPositionPeakM": float(native_error),
            "nativeVsIndependentNonlinearVelocityPeakMS": float(native_velocity_error),
            "halfStepVsIndependentPositionPeakM": refinement_errors[0],
            "quarterStepVsIndependentPositionPeakM": refinement_errors[1],
            "halfStepVsIndependentVelocityPeakMS": refinement_velocity_errors[0],
            "quarterStepVsIndependentVelocityPeakMS": refinement_velocity_errors[1],
            "independentRK4RefinementPositionPeakM": float(np.max(np.abs(reference[:, :2] - reference_check[:, :2]))),
            "independentRK4RefinementVelocityPeakMS": float(np.max(np.abs(reference[:, 2:] - reference_check[:, 2:]))),
            "referencePositionPeakBudgetM": position_budget,
            "referenceVelocityPeakBudgetMS": velocity_budget,
            "halfStepPositionErrorRatio": refinement_errors[0] / native_error,
            "quarterStepPositionErrorRatio": refinement_errors[1] / refinement_errors[0],
            "halfStepVelocityErrorRatio": refinement_velocity_errors[0] / native_velocity_error,
            "quarterStepVelocityErrorRatio": refinement_velocity_errors[1] / refinement_velocity_errors[0],
            "nativeVsIndependentNonlinearYRMSM": rms(native[:, 1] - reference[:, 1]),
            "nonlinearVsFixedFullTangentYRMSM": nonlinear_linear_gap,
            "independentNonlinearYRMSM": reference_rms,
            "nonlinearVsFixedFullTangentYNormalizedGap": normalized_gap,
            "initialDisplacementM": fixture["initialDisplacementM"],
            "modelValidityGateApplied": kind == "none",
            "modelValidityGatePassed": True if kind == "none" else None,
            "modelValidityRegime": "small" if small else "large",
            "fixedROMVsFixedFullTangentYRMSM": rms(modal[:, 1] - fixed[:, 1]),
            "peakRelativeTangentChange": float(np.max(trace["maxTangentChangeRel"])),
            "slackAcceptedStates": int(np.sum(trace["cableTaut"] == 0)),
            "tautAcceptedStates": int(np.sum(trace["cableTaut"] == 1)),
            "peakFreeResidualN": float(np.max(trace["residualNorm"])),
            "peakEnergyBalanceJ": float(np.max(np.abs(trace["energyBalanceJ"]))),
        }
        independent_rom = read_trace(directory / f"{kind}-independent-rom.csv")
        assert np.array_equal(independent_rom["step"], trace["step"]), kind
        assert np.array_equal(independent_rom["timeS"], trace["timeS"]), kind
        previous = trace["appliedV"][:-1]
        bounded = np.clip(trace["requestedV"][1:], -3., 3.)
        expected_applied = np.clip(bounded, previous - .1, previous + .1)
        np.testing.assert_allclose(applied, expected_applied, rtol=0, atol=1e-12)
        amplitude_limited = np.abs(trace["requestedV"][1:]) > 3. + 1e-12
        slew_limited = np.abs(bounded - previous) > .1 + 1e-12
        summary["amplitudeLimitedIntervals"] = int(np.sum(amplitude_limited))
        summary["slewLimitedIntervals"] = int(np.sum(slew_limited))
        summary["peakAppliedLimitReconstructionErrorV"] = float(np.max(np.abs(applied - expected_applied)))
        for field, expected in (("amplitudeLimited", amplitude_limited), ("slewLimited", slew_limited)):
            if field in trace:
                np.testing.assert_array_equal(trace[field][1:], expected.astype(float))
        for left in range(0, steps, plant["controlEveryFESteps"]):
            held = trace["requestedV"][left + 1:left + 1 + plant["controlEveryFESteps"]]
            np.testing.assert_array_equal(held, np.full(len(held), held[0]))
        feedback_check = rollout(plant, feedback_trace=trace)
        request_error = np.max(np.abs(feedback_check[:, -2] - trace["requestedV"]))
        assert request_error < 1e-8, (kind, request_error)
        summary["peakRecomputedFeedbackRequestErrorV"] = float(request_error)
        ticks = np.arange(0, steps, plant["controlEveryFESteps"]) + 1
        configuration = plant["configuration"]["controller"]
        summary["feedbackSource"] = configuration.get("stateSource", "none")
        if summary["feedbackSource"] == "sensor_only":
            summary["chargeObserver"] = verify_charge_observer(directory, kind, trace, plant, ticks)
        summary["independentROMYRMSM"] = rms(independent_rom["qY"])
        summary["nativeVsIndependentROMYRMSM"] = rms(trace["qY"] - independent_rom["qY"])
        summary["controlTickRequestedDifferenceVsIndependentROMPeakV"] = float(np.max(np.abs(
            trace["requestedV"][ticks] - independent_rom["requestedV"][ticks])))
        summary["controlTickRequestedDifferenceVsIndependentROMRMSV"] = rms(
            trace["requestedV"][ticks] - independent_rom["requestedV"][ticks])
        summary["initialROMProjectionDisplacementErrorM"] = float(np.hypot(
            independent_rom["qX"][0] - native[0, 0], independent_rom["qY"][0] - native[0, 1]))
        if not small:
            assert summary["slackAcceptedStates"] > 0 and summary["tautAcceptedStates"] > 0, kind
            transitions = np.diff(trace["cableTaut"])
            assert np.any(transitions < 0) and np.any(transitions > 0), kind
        if kind != "none":
            assert summary["apexYRMSReductionPercent"] >= 30., kind
            assert 100 * (1 - summary["independentROMYRMSM"] / summaries["none"]["independentROMYRMSM"]) >= 30., kind
        with (directory / f"{kind}-controller-comparison.csv").open("w", newline="") as file:
            writer = csv.writer(file)
            writer.writerow(["controlTick", "leftTimeS", "nativeRequestedV", "independentROMRequestedV",
                             "nativePreviousAppliedV", "independentROMPreviousAppliedV",
                             "nativeAppliedV", "recomputedNativeRequestedV", "nativeLeftQX", "nativeLeftQY",
                             "nativeLeftVX", "nativeLeftVY", "amplitudeLimited", "slewLimited"])
            for tick, index in enumerate(ticks):
                writer.writerow([tick, trace["timeS"][index - 1], trace["requestedV"][index],
                                 independent_rom["requestedV"][index], trace["appliedV"][index - 1],
                                 independent_rom["appliedV"][index - 1], trace["appliedV"][index],
                                 feedback_check[index, -2], *native[index - 1],
                                 int(amplitude_limited[index - 1]), int(slew_limited[index - 1])])
        summaries[kind] = summary
        write_comparison(directory / f"{kind}-comparison.csv", trace["timeS"], native, reference, fixed, modal)
    return summaries


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    arguments = parser.parse_args()
    result = verify(arguments.directory.resolve())
    output = arguments.directory / "verification.json"
    output.write_text(json.dumps(result, indent=2, allow_nan=False) + "\n")
    print(json.dumps(result, indent=2, allow_nan=False))
