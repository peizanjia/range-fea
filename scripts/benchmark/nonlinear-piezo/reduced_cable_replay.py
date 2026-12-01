"""Compare independent four-DOF and two-mode dynamics under identical passive input."""

import argparse
import csv
import json
from pathlib import Path

import numpy as np
from scipy.integrate import solve_ivp
from scipy.linalg import expm

from event_study import events, matches
from reduced_fixture_screen import A, ANCHORS, CANDIDATES, DISTURBANCES, evaluate, mechanics
from run import ROOT, sha256, under


DT = .01
TIMES = np.arange(601)*DT
VARIANTS = ("nonlinear_full", "fixed_full", "fixed_rom", "nonlinear_rom")


def cable_trial(q):
    reference = A-ANCHORS[0]
    length = np.linalg.norm(reference)
    return 1 + 40/length*(np.linalg.norm(reference+q[..., :2], axis=-1)-length)


def trajectory(candidate, q0, basis, mass, damping, external, *, refinest=False):
    """Integrate the projected equilibrium with the generalized state dimension fixed by basis."""
    dimension = basis.shape[1]
    reduction = basis.T @ mass @ basis
    damping_reduced = basis.T @ damping @ basis
    initial = np.linalg.solve(reduction, basis.T @ mass @ q0)
    inverse = np.linalg.solve(reduction, basis.T)

    def derivative(_time, state):
        q, v = state[:dimension], state[dimension:]
        force = mechanics(candidate, basis @ q)[0]
        a = inverse @ (external-force)-np.linalg.solve(reduction, damping_reduced @ v)
        return np.concatenate((v, a))

    result = solve_ivp(derivative, (0., TIMES[-1]), np.r_[initial, np.zeros(dimension)], t_eval=TIMES,
                       method="DOP853", rtol=1e-11 if refinest else 1e-9,
                       atol=1e-13 if refinest else 1e-11, max_step=.005 if refinest else .02)
    if not result.success:
        raise ValueError(result.message)
    return result.y[:dimension].T @ basis.T, result.y[dimension:].T @ basis.T, result.nfev


def linear_trajectory(q0, basis, mass, damping, stiffness):
    reduced_mass = basis.T @ mass @ basis
    n = basis.shape[1]
    initial = np.linalg.solve(reduced_mass, basis.T @ mass @ q0)
    operator = np.block([[np.zeros((n, n)), np.eye(n)],
                         [-np.linalg.solve(reduced_mass, basis.T @ stiffness @ basis),
                          -np.linalg.solve(reduced_mass, basis.T @ damping @ basis)]])
    transition = expm(DT*operator)
    histories = [np.r_[initial, np.zeros(n)]]
    for _ in TIMES[1:]:
        histories.append(transition @ histories[-1])
    return np.asarray(histories)[:, :n] @ basis.T


def case(candidate, amplitude, q0, matrices, output):
    basis, mass, damping, stiffness, external = matrices
    full, velocity, full_calls = trajectory(candidate, q0, np.eye(4), mass, damping, external, refinest=True)
    comparison, velocity_comparison, _ = trajectory(candidate, q0, np.eye(4), mass, damping, external)
    reduced, _, reduced_calls = trajectory(candidate, q0, basis, mass, damping, external, refinest=True)
    histories = dict(nonlinear_full=full, fixed_full=linear_trajectory(q0, np.eye(4), mass, damping, stiffness),
                     fixed_rom=linear_trajectory(q0, basis, mass, damping, stiffness), nonlinear_rom=reduced)
    geometry_loss = histories["fixed_full"]-full
    modal_loss = histories["fixed_rom"]-histories["fixed_full"]
    observed = {name: events(cable_trial(q) > 0) for name, q in histories.items()}
    counts = {name: matches(observed["nonlinear_full"], crossing, 2) for name, crossing in observed.items()}
    y_rms = float(np.sqrt(np.mean(full[:, 1]**2)))
    y_error = {name: float(np.sqrt(np.mean((state[:, 1]-full[:, 1])**2))) for name, state in histories.items()}
    event_scores = {name: float(2*tp/(2*tp+fp+fn)) if 2*tp+fp+fn else None for name, (tp, fp, fn) in counts.items()}
    position_refinement = float(np.max(np.abs(full-comparison)))
    velocity_refinement = float(np.max(np.abs(velocity-velocity_comparison)))
    gates = {"reference_position": position_refinement <= 1e-7, "reference_velocity": velocity_refinement <= 1e-6}
    if amplitude == "small_A_1mm":
        gates.update(fixed_linear_range=y_error["fixed_full"]/y_rms <= .05,
                     no_false_events=all(not values for values in observed.values()))
    else:
        gates.update(reference_has_slack_and_retaut=len(observed["nonlinear_full"]) >= 2,
                     reduced_event_f1=event_scores["nonlinear_rom"] is not None and event_scores["nonlinear_rom"] >= .8)
    with output.open("x", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(["step", "time_s", "applied_v", *(f"{model}_{dof}_m" for model in VARIANTS
                          for dof in ("ax", "ay", "bx", "by")), *(f"{model}_cable_trial_n" for model in VARIANTS)])
        tensions = {model: cable_trial(history) for model, history in histories.items()}
        for index, time in enumerate(TIMES):
            writer.writerow([index, time, 0., *(value for model in VARIANTS for value in histories[model][index]),
                             *(tensions[model][index] for model in VARIANTS)])
    return {"gates": gates, "reference_sample_difference_m": position_refinement,
            "reference_velocity_difference_m_per_s": velocity_refinement,
            "Ay_nonlinear_full_rms_m": y_rms, "Ay_rms_error_m": y_error,
            "Ay_geometry_rms_gap_m": float(np.sqrt(np.mean(geometry_loss[:, 1]**2))),
            "Ay_modal_truncation_rms_gap_m": float(np.sqrt(np.mean(modal_loss[:, 1]**2))),
            "cable_events_step_and_direction": observed, "event_f1": event_scores,
            "rhs_evaluations": {"nonlinear_full": full_calls, "nonlinear_rom": reduced_calls},
            "csv_sha256": sha256(output)}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    output = under(args.output, ROOT / "artifacts")
    output.mkdir(parents=True)
    candidate = next(value for value in CANDIDATES if value.name == "stiff_light_auxiliary")
    physical = evaluate(candidate)
    basis = np.array(physical["mass_normalized_basis"])[:, :2]
    matrices = (basis, *(np.array(physical[key]) for key in ("M_kg", "C_N_s_per_m", "K_N_per_m",
                                                            "equilibrium_external_force_N")))
    np.testing.assert_allclose(basis.T @ matrices[1] @ basis, np.eye(2), atol=1e-13, rtol=0)
    contract = {"plant": candidate.name, "dt_s": DT, "steps": len(TIMES)-1, "input": "zero absolute voltage",
                "disturbances_m": DISTURBANCES, "retained_modes": [0, 1], "thresholds": {"small_y_error": .05,
                "position_refinement_m": 1e-7, "velocity_refinement_m_per_s": 1e-6, "event_f1": .8, "event_tolerance_steps": 2},
                "source_hashes": {name: sha256(Path(__file__).with_name(name)) for name in
                    ("reduced_fixture_screen.py", "reduced_cable_replay.py", "event_study.py")}}
    contract_path = output / "contract.json"
    contract_path.write_text(json.dumps(contract, indent=2, allow_nan=False)+"\n")
    results = {name: case(candidate, name, np.array(initial), matrices, output / f"{name}.csv")
               for name, initial in DISTURBANCES.items()}
    report = {"scope": "independent passive mechanics; no native solver or feedback observer",
              "contract_sha256": sha256(contract_path), "full_states": 8, "rom_states": 4, "cases": results,
              "passed": all(all(result["gates"].values()) for result in results.values())}
    (output / "verification.json").write_text(json.dumps(report, indent=2, allow_nan=False)+"\n")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
