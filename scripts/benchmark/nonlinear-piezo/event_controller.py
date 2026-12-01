"""Charge-only external MPC for the manufactured two-DOF truss benchmark."""

import argparse
import json
from pathlib import Path
import sys
import time

import numpy as np

from event_observer import ChargeObserver
from event_two_mode import VARIANTS, affine_schedule, branch_schedule
from range_workflow import piezo_control_design as control
from range_workflow import piezo_design as design
from range_workflow import piezo_external_io as external


PERIOD = .05
STRIDE = 5
FE_LIMIT = .1
VOLTAGE_LIMIT = 3.
HORIZON = 10
CONTROL_HORIZON = 5
ALGORITHM = {"id": "coursework-cable-mpc", "version": "1"}
READOUT = ("readout:drive", "C", "increment")
ACTUATOR = ("actuator:drive", "V", "absolute")


def _port(value):
    return value["id"], value["unit"], value["reference"]


def _voltage(value):
    if type(value) not in (float, int) or not np.isfinite(value) or abs(value) > VOLTAGE_LIMIT:
        raise ValueError("Absolute voltage lies outside the benchmark envelope")
    return float(value)


def applied_ramp(previous, targets):
    """Native right-boundary voltages for feasible five-interval held requests."""
    intervals = []
    for target in targets:
        for _ in range(STRIDE):
            previous += float(np.clip(target-previous, -FE_LIMIT, FE_LIMIT))
            intervals.append(previous)
    return np.asarray(intervals)


def feasible_targets(targets, previous):
    limited = []
    for target in targets:
        previous = float(np.clip(target, max(-VOLTAGE_LIMIT, previous-STRIDE*FE_LIMIT),
                                 min(VOLTAGE_LIMIT, previous+STRIDE*FE_LIMIT)))
        limited.append(previous)
    return np.asarray(limited)


def lifted_schedule(schedule, nominal_applied, nominal_targets):
    """Compose FE affine steps, exact at the nominal slew-limited trajectory.

    QP deviations still use one held voltage decision per control interval.
    The same affine slew correction is used for every compared variant.
    """
    ads, bds, cds = schedule
    transitions_a, transitions_b, offsets = [], [], []
    for k, target in enumerate(nominal_targets):
        a, b, c = np.eye(4), np.zeros((4, 1)), np.zeros(4)
        for j in range(k*STRIDE, (k+1)*STRIDE):
            c = ads[j]@c + cds[j] + bds[j, :, 0]*(nominal_applied[j]-target)
            b = ads[j]@b + bds[j]
            a = ads[j]@a
        transitions_a.append(a)
        transitions_b.append(b)
        offsets.append(c)
    return np.asarray(transitions_a), np.asarray(transitions_b), np.asarray(offsets)


class Provider:
    def __init__(self, plant, variant, deadline_ms=None, *, clock=time.perf_counter):
        if (variant not in VARIANTS or plant["inputs"] != [["drive", "V"]] or
                plant["V0"] != [0] or plant["outputs"][0] != ["drive", "C"]):
            raise ValueError("MPC requires the manufactured zero-bias charge-feedback plant")
        if deadline_ms is not None and (not np.isfinite(deadline_ms) or deadline_ms <= 0):
            raise ValueError("The callback budget must be positive")
        names = tuple(tuple(dof) for dof in plant["dofs"])
        outputs = names + tuple((f"{key}:v", "m/s") for key, _ in names)
        source = design.SourceIdentity(plant["sourceFingerprint"], names, (("drive", "V"),), outputs)
        continuous = design.continuous_state_space(
            plant["M"], plant["K"], plant["C"], plant["B"], source=source,
            Lq=np.eye(4)[:, :2], Lv=np.eye(4)[:, 2:])
        self.system = design.exact_zoh(continuous, PERIOD)
        weights = np.diag([40., 40., 2., 2.])
        self.mpc = control.constrained_mpc(
            self.system, weights, [[.01]], weights, HORIZON, lower=[-VOLTAGE_LIMIT],
            upper=[VOLTAGE_LIMIT], delta=[STRIDE*FE_LIMIT], control_horizon=CONTROL_HORIZON)
        self.plant = plant
        self.variant = variant
        self.budget = None if deadline_ms is None else deadline_ms/1000
        self.clock = clock
        self.fixed = affine_schedule(plant, np.zeros(4), np.zeros(HORIZON*STRIDE), "fixed")

    def initialize(self, request):
        ports = {(v["role"], v["direction"], *_port(v)) for v in request["ports"]}
        expected = {("controller", "input", *READOUT), ("controller", "output", *ACTUATOR)}
        if ports != expected or len(request["ports"]) != len(expected):
            raise ValueError("Provider requires exactly one charge input and absolute voltage output")
        return {"controller": {}}

    def _observer(self, request, tick, charge, previous):
        state = request["state"]
        if tick == 0 and state == {} and previous == 0.:
            return ChargeObserver(charge, previous), np.zeros(HORIZON)
        if (tick <= 0 or not isinstance(state, dict) or state.get("tick") != tick-1 or
                state.get("variant") != self.variant or state.get("schema") != 1):
            raise ValueError("Prior observer state does not match the accepted control tick")
        observer = ChargeObserver.from_snapshot(state["observer"])
        if abs(observer.time - (tick-1)*PERIOD) > 1e-10:
            raise ValueError("Prior observer time does not match its control tick")
        intervals = applied_ramp(_voltage(state["previous"]), [_voltage(state["requested"])])
        if abs(intervals[-1]-previous) > 2e-12:
            raise ValueError("Reconstructed FE slew differs from the measured accepted voltage")
        intervals[-1] = previous
        observer.step(charge, previous, intervals)
        warm = np.asarray(state["warm"], dtype=float)
        if warm.shape != (HORIZON,) or not np.isfinite(warm).all():
            raise ValueError("Prior warm start has an invalid shape or value")
        return observer, warm

    def _solve(self, variant, state, previous, warm):
        targets = feasible_targets(warm, previous)
        applied = applied_ramp(previous, targets)
        if variant == "event":
            schedule, nominal_branch = branch_schedule(self.plant, state, applied)
        else:
            schedule = self.fixed if variant == "fixed" else affine_schedule(self.plant, state, applied, variant)
        a, b, c = lifted_schedule(schedule, applied, targets)
        result = control.mpc_proposal(
            self.mpc, self.system, state, [previous], warm_start=targets[:, None],
            state_transitions=a, input_transitions=b, state_offsets=c, max_iterations=100)
        next_targets = feasible_targets(result.trajectory[:, 0], previous)
        if variant == "event":
            proposed_branch = branch_schedule(self.plant, state, applied_ramp(previous, next_targets),
                                              operators=False)
            # A one-interval change in the crossing is accepted. A different
            # number/direction of events or a larger shift requires fallback.
            reference = _crossings(nominal_branch)
            observed = _crossings(proposed_branch)
            if (len(reference) != len(observed) or nominal_branch[0] != proposed_branch[0] or
                    any(d != e or abs(i-j) > 1 for (i, d), (j, e) in zip(reference, observed))):
                return next_targets, nominal_branch, False
            return next_targets, proposed_branch, True
        return next_targets, None, True

    def evaluate(self, request):
        started = self.clock()
        inputs, applied = request["inputs"], request["previousApplied"]
        tick = int(request["tick"])
        if (request["role"] != "controller" or len(inputs) != 1 or len(applied) != 1 or
                _port(inputs[0]) != READOUT or _port(applied[0]) != ACTUATOR or
                int(request["step"]) != STRIDE*tick or tick < 0 or
                abs(request["time"]-tick*PERIOD) > 1e-10 or
                abs(request["samplePeriod"]-PERIOD) > 1e-12):
            raise ValueError("External controller sample or signal binding differs from the benchmark")
        previous = _voltage(applied[0]["value"])
        observer, warm = self._observer(request, tick, inputs[0]["value"], previous)
        targets, branch, fallback = np.full(HORIZON, previous), None, None

        def expired():
            return self.budget is not None and self.clock()-started >= self.budget

        if expired():
            fallback = "deadline-hold"
        else:
            try:
                proposal, branch, consistent = self._solve(self.variant, observer.state, previous, warm)
                if consistent:
                    targets = proposal
                else:
                    # One bounded reschedule, using the first feasible proposal.
                    if not expired():
                        proposal, branch, consistent = self._solve(self.variant, observer.state, previous, proposal)
                    if consistent:
                        targets = proposal
                    else:
                        fallback = "branch-mismatch"
            except (design.DesignError, ValueError):
                fallback = "proposal-failure"
            if fallback and self.variant != "fixed" and not expired():
                try:
                    targets, _, _ = self._solve("fixed", observer.state, previous, warm)
                    fallback += "-fixed"
                except (design.DesignError, ValueError):
                    fallback += "-hold"
            elif fallback:
                fallback += "-hold"
            if expired():
                targets.fill(previous)
                fallback = "deadline-hold"

        command = float(targets[0])
        output = [dict(id=ACTUATOR[0], unit=ACTUATOR[1], reference=ACTUATOR[2], value=command)]
        state = {"schema": 1, "variant": self.variant, "tick": tick, "observer": observer.snapshot(),
                 "previous": previous, "requested": command, "warm": np.r_[targets[1:], targets[-1]].tolist(),
                 "plannedCableTaut": None if branch is None else [bool(value) for value in branch],
                 "fallback": fallback}
        return output, state


def _crossings(branch):
    return [(int(index+1), bool(branch[index+1])) for index in np.flatnonzero(branch[1:] != branch[:-1])]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("plant", type=Path)
    parser.add_argument("variant", choices=VARIANTS)
    parser.add_argument("--deadline-ms", type=float)
    args = parser.parse_args()
    provider = Provider(json.loads(args.plant.read_bytes()), args.variant, args.deadline_ms)

    def timed_evaluate(request):
        started = time.perf_counter()
        output, state = provider.evaluate(request)
        elapsed_ms = (time.perf_counter()-started)*1000
        print(json.dumps({"tick": state["tick"], "callbackMs": elapsed_ms,
                          "fallback": state["fallback"]}, separators=(",", ":")), file=sys.stderr, flush=True)
        return output, state

    external.serve(sys.stdin.buffer, sys.stdout.buffer, algorithm=ALGORITHM,
                   initialize=provider.initialize, evaluate=timed_evaluate)


if __name__ == "__main__":
    main()
