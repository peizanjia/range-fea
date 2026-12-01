"""Compare a six-state static tail closure with an eight-state linear tail diagnostic."""

import argparse
import csv
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

import numpy as np
import scipy
from scipy.integrate import solve_ivp
from scipy.linalg import null_space

from event_study import events
from reduced_cable_inertia_study import (
    PLANT, REFERENCE_TOLERANCES, REFINEMENT_TOLERANCES, SOURCES, THRESHOLDS,
    applied_voltage, crossing_metrics, enriched_basis, initial_coordinates, integrate,
)
from reduced_cable_interface_study import gates_for
from reduced_cable_replay import DT, TIMES, cable_trial
from reduced_fixture_screen import DOFS, evaluate, mechanics
from run import ROOT, sha256, under


CASES = {
    "small_05mm_voltage": ((-.002, .005, .002, -.003), .11, .70, .32),
    "large_90mm": ((.002, .090, .010, -.008), 0., .72, 0.),
    "large_97mm_voltage": ((-.005, .097, -.012, .014), .14, .67, .47),
    "large_106mm": ((-.009, .106, .015, -.017), 0., .72, 0.),
    "large_115mm_voltage": ((.006, .115, -.020, .011), .17, .82, .21),
}
ROOT_TOLERANCE = 1e-11


def voltage_rate(time, spec):
    frequency = 2 * np.pi * spec["frequency_hz"]
    window_frequency = np.pi / TIMES[-1]
    phase = frequency * time + spec["phase_rad"]
    window = window_frequency * time
    return spec["amplitude_v"] * (frequency * np.cos(phase) * np.sin(window)**2
                                 + window_frequency * np.sin(phase) * np.sin(2 * window))


class TailMechanics:
    def __init__(self, physical):
        self.basis, self.diagnostics = enriched_basis(physical)
        self.mass = np.asarray(physical["M_kg"])
        self.damping = np.asarray(physical["C_N_s_per_m"])
        self.external = np.asarray(physical["equilibrium_external_force_N"])
        complement = null_space(self.basis.T @ self.mass)
        if complement.shape != (4, 1):
            raise ValueError("Expected one omitted coordinate")
        direction = complement[:, 0]
        self.tail = direction / np.sqrt(direction @ self.mass @ direction)
        stiffness = np.asarray(physical["K_N_per_m"])
        self.tail_stiffness = float(self.tail @ stiffness @ self.tail)
        complete = np.column_stack((self.basis, self.tail))
        self.diagnostics["checks"].update({
            "orthonormal_complete_coordinates": bool(np.allclose(
                complete.T @ self.mass @ complete, np.eye(4), rtol=0., atol=1e-12)),
            "positive_equilibrium_tail_stiffness": self.tail_stiffness > 0.,
        })

    def recover(self, z, voltage):
        """Solve the scalar elastic equilibrium omitted by Galerkin projection."""
        q_base = self.basis @ z
        eta = 0.
        for _ in range(8):
            q = q_base + self.tail * eta
            force, tangent, input_derivative, _ = mechanics(PLANT, q, voltage)
            residual = self.tail @ (force - self.external)
            row = self.tail @ tangent
            stiffness = row @ self.tail
            if not np.isfinite(stiffness) or stiffness <= 0.:
                raise ValueError("Omitted-coordinate tangent lost positive stiffness")
            if abs(residual) <= ROOT_TOLERANCE:
                eta_z = -(row @ self.basis) / stiffness
                eta_u = -(self.tail @ input_derivative) / stiffness
                return q, force, eta, eta_z, eta_u
            eta -= residual / stiffness
        raise ValueError("Omitted-coordinate elastic equilibrium did not converge")

    def static_rhs(self, state, voltage, rate):
        z, speed = state[:3], state[3:]
        _, force, _, eta_z, eta_u = self.recover(z, voltage)
        tangent = self.basis + np.outer(self.tail, eta_z)
        velocity = tangent @ speed + self.tail * eta_u * rate
        # The reduced elastic force is the derivative of the minimized potential.
        # Project the physical damping with the displacement reconstruction tangent.
        accel = self.basis.T @ (self.external - force) - tangent.T @ (self.damping @ velocity)
        return np.r_[speed, accel]

    def dynamic_rhs(self, state, voltage):
        z, eta, speed, eta_rate = state[:3], state[3], state[4:7], state[7]
        q_base = self.basis @ z
        velocity = self.basis @ speed + self.tail * eta_rate
        force = mechanics(PLANT, q_base + self.tail * eta, voltage)[0]
        force_base = mechanics(PLANT, q_base, voltage)[0]
        available = self.external - self.damping @ velocity
        retained_accel = self.basis.T @ (available - force)
        tail_accel = self.tail @ (available - force_base) - self.tail_stiffness * eta
        return np.r_[speed, eta_rate, retained_accel, tail_accel]


def integrate_tail(system, start, spec, *, static):
    z = initial_coordinates(system.basis, system.mass, start)
    if static:
        initial = np.r_[z, np.zeros(3)]

        def derivative(time, state):
            return system.static_rhs(state, applied_voltage(time, spec), voltage_rate(time, spec))

    else:
        # Zero unknown omitted initial displacement and velocity in the diagnostic.
        initial = np.r_[z, 0., np.zeros(4)]

        def derivative(time, state):
            return system.dynamic_rhs(state, applied_voltage(time, spec))

    rtol, atol, max_step = REFERENCE_TOLERANCES
    solution = solve_ivp(derivative, (0., TIMES[-1]), initial, t_eval=TIMES,
                         method="DOP853", rtol=rtol, atol=atol, max_step=max_step)
    if not solution.success or not np.all(np.isfinite(solution.y)):
        raise ValueError(f"Tail integration failed: {solution.message}")
    if static:
        recovery = [system.recover(state[:3], voltage) for state, voltage in
                    zip(solution.y.T, applied_voltage(TIMES, spec))]
        motion = np.asarray([fields[0] for fields in recovery])
        eta = np.asarray([fields[2] for fields in recovery])
        elastic_residual = max(abs(system.tail @ (x[1] - system.external)) for x in recovery)
        return motion, eta, float(elastic_residual)
    eta = solution.y[3]
    motion = solution.y[:3].T @ system.basis.T + eta[:, None] * system.tail
    return motion, eta, None


def compare_case(system, physical, specification, output):
    q0 = np.asarray(specification["initial_displacement_m"])
    voltage = specification["voltage"]
    reference, velocity = integrate(physical, np.eye(4), q0, voltage, REFERENCE_TOLERANCES)
    coarse, coarse_velocity = integrate(physical, np.eye(4), q0, voltage, REFINEMENT_TOLERANCES)
    baseline_start = initial_coordinates(system.basis, system.mass, q0)
    baseline, _ = integrate(physical, system.basis, baseline_start, voltage, REFERENCE_TOLERANCES)
    static, eta_static, root_defect = integrate_tail(system, q0, voltage, static=True)
    dynamic, eta_dynamic, _ = integrate_tail(system, q0, voltage, static=False)
    eta_ref = reference @ system.mass @ system.tail
    history = {"reference": reference, "cb_mass": baseline, "static_tail": static, "dynamic_tail": dynamic}
    columns = {"time_s": TIMES, "actual_voltage_v": applied_voltage(TIMES, voltage),
               "reference_tail": eta_ref, "static_tail_estimate": eta_static, "dynamic_tail_estimate": eta_dynamic}
    for name, q in history.items():
        for index, dof in enumerate(DOFS):
            columns[f"{name}_{dof.replace('.', '').lower()}_m"] = q[:, index]
        columns[f"{name}_trial_force_n"] = cable_trial(q)
    with output.open("x", newline="") as stream:
        writer = csv.writer(stream)
        writer.writerow(columns)
        writer.writerows(zip(*columns.values()))
    reference_events = events(cable_trial(reference) > 0.)
    max_q = float(np.max(np.abs(reference - coarse)))
    max_v = float(np.max(np.abs(velocity - coarse_velocity)))
    return {
        "reference_events": reference_events,
        "reference_qualified": (max_q <= THRESHOLDS["reference_position_m"] and
                                max_v <= THRESHOLDS["reference_velocity_m_per_s"] and
                                reference_events == events(cable_trial(coarse) > 0.)),
        "reference_refinement_m": max_q, "reference_refinement_m_per_s": max_v,
        "static_projected_elastic_residual_max": root_defect,
        "omitted_displacement_initial_kg_half_m": float(eta_ref[0]),
        "omitted_displacement_rms_error_kg_half_m": {
            "cb_mass": float(np.sqrt(np.mean(eta_ref**2))),
            "static_tail": float(np.sqrt(np.mean((eta_ref - eta_static)**2))),
            "dynamic_tail": float(np.sqrt(np.mean((eta_ref - eta_dynamic)**2))),
        },
        "results": {name: crossing_metrics(reference, q) for name, q in history.items() if name != "reference"},
        "csv_sha256": sha256(output),
    }


def contract(system):
    return {
        "schema": 1, "plant": PLANT.name, "dt_s": DT, "last_step": len(TIMES) - 1,
        "basis": system.basis.tolist(), "tail": system.tail.tolist(), "tail_stiffness_s_minus_2": system.tail_stiffness,
        "basis_checks": system.diagnostics["checks"], "thresholds": THRESHOLDS,
        "reference_tolerances": list(REFERENCE_TOLERANCES), "refinement_tolerances": list(REFINEMENT_TOLERANCES),
        "root_tolerance": ROOT_TOLERANCE, "states": {"cb_mass": 6, "static_tail": 6, "dynamic_tail": 8},
        "cases": {name: {"initial_displacement_m": list(q), "voltage": {"amplitude_v": amplitude,
                   "frequency_hz": f, "phase_rad": phase}} for name, (q, amplitude, f, phase) in CASES.items()},
        "initialization": "projected retained state, zero velocity; dynamic tail initial displacement zero",
        "runtime": {"python": sys.version.split()[0], "numpy": np.__version__, "scipy": scipy.__version__},
        "sources_sha256": {name: sha256(Path(__file__).with_name(name)) for name in
                           (*SOURCES, "reduced_cable_interface_study.py", Path(__file__).name)},
    }


def score(directory, frozen, system, physical):
    target = directory / "evaluation"
    if target.exists():
        raise ValueError("This frozen study already has an evaluation")
    with TemporaryDirectory(dir=directory, prefix=".tail-") as scratch:
        staged = Path(scratch) / "evaluation"
        staged.mkdir()
        cases = {}
        for name, specification in frozen["cases"].items():
            cases[name] = compare_case(system, physical, specification, staged / f"{name}.csv")
            print(f"Evaluated {name}", flush=True)
        gates = {name: gates_for(cases, frozen["basis_checks"], name) for name in frozen["states"]}
        gates["static_tail"]["elastic_equilibrium"] = all(
            x["static_projected_elastic_residual_max"] <= ROOT_TOLERANCE for x in cases.values())
        report = {"scope": "independent prescribed-voltage replay; dynamic tail diagnostic has eight states",
                  "contract_sha256": sha256(directory / "contract.json"), "cases": cases, "gates": gates,
                  "passed": all(gates["static_tail"].values())}
        (staged / "verification.json").write_text(json.dumps(report, indent=2, allow_nan=False) + "\n")
        staged.rename(target)
    print(json.dumps(gates, indent=2))
    return 0 if report["passed"] else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("freeze", "score"))
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    directory = under(args.output, ROOT / "artifacts")
    physical = evaluate(PLANT)
    system = TailMechanics(physical)
    expected = contract(system)
    receipt = directory / "contract.json"
    if args.operation == "freeze":
        directory.mkdir(parents=True)
        with receipt.open("x") as stream:
            stream.write(json.dumps(expected, indent=2, allow_nan=False) + "\n")
        return 0
    frozen = json.loads(receipt.read_text())
    if frozen != expected:
        raise ValueError("Frozen tail study, source or runtime changed before scoring")
    return score(directory, frozen, system, physical)


if __name__ == "__main__":
    raise SystemExit(main())
