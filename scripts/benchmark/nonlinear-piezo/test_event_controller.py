"""Check the charge-only callback, planned branches and fallback contracts."""

import copy
import unittest
from unittest.mock import patch

import numpy as np

from event_controller import (ACTUATOR, READOUT, Provider, applied_ramp,
                              feasible_targets, lifted_schedule)
from event_observer import advance, charge_and_jacobian
from event_two_mode import affine_schedule, branch_schedule
from range_workflow.piezo_design import DesignError
from test_event_two_mode import manufactured_plant


def plant_fixture():
    plant = manufactured_plant()
    plant.update(sourceFingerprint="1"*64, inputs=[["drive", "V"]], V0=[0],
                 outputs=[["drive", "C"]], dofs=[["apex:X", "m"], ["apex:Y", "m"]])
    return plant


def request(tick=0, state=None, charge=None, previous=0.):
    def value(port, value):
        return dict(zip(("id", "unit", "reference", "value"), (*port, float(value))))

    if charge is None:
        charge = charge_and_jacobian([0., .1, 0., 0.], 0.)[0]
    return {"inputs": [value(READOUT, charge)], "previousApplied": [value(ACTUATOR, previous)],
            "role": "controller", "time": tick*.05, "tick": str(tick), "step": str(tick*5),
            "samplePeriod": .05, "state": {} if state is None else state}


class ExternalControllerTests(unittest.TestCase):
    def test_slew_and_lift_are_exact_on_nominal_voltage(self):
        desired = [.9, -2., 1., 3.]*2
        targets = feasible_targets(desired, .2)
        applied = applied_ramp(.2, targets)
        np.testing.assert_allclose(applied[:5], [.3,.4,.5,.6,.7], atol=1e-15)
        np.testing.assert_allclose(applied[4::5], targets, atol=1e-15)
        plant, state = plant_fixture(), np.array([0., .1, 0., 0.])
        schedule, branches = branch_schedule(plant, state, applied)
        expected_schedule = affine_schedule(plant, state, applied, "event")
        for left, right in zip(schedule, expected_schedule):
            np.testing.assert_array_equal(left, right)
        np.testing.assert_array_equal(branches, branch_schedule(plant, state, applied, operators=False))
        a, b, c = lifted_schedule(schedule, applied, targets)
        ad, bd, cd = schedule
        by_fe, by_control = state.copy(), state.copy()
        for k, voltage in enumerate(targets):
            for j in range(k*5, (k+1)*5):
                by_fe = ad[j]@by_fe + bd[j,:,0]*applied[j] + cd[j]
            by_control = a[k]@by_control + b[k,:,0]*voltage + c[k]
            np.testing.assert_allclose(by_fe, by_control, atol=1e-15)

    def test_charge_only_updates_reproduce_after_restart(self):
        provider = Provider(plant_fixture(), "fixed")
        output, accepted = provider.evaluate(request())
        self.assertIsNone(accepted["fallback"])
        self.assertGreater(abs(output[0]["value"]), 1e-3)
        self.assertLessEqual(abs(output[0]["value"]), .5)
        applied = applied_ramp(0., [output[0]["value"]])
        truth = np.array([0., .1, 0., 0.])
        for voltage in applied:
            truth = advance(truth, voltage)[0]
        new_request = request(1, accepted, charge_and_jacobian(truth, applied[-1])[0], applied[-1])
        before = copy.deepcopy(new_request)
        continued = provider.evaluate(new_request)
        self.assertEqual(before, new_request)
        self.assertEqual(continued, Provider(plant_fixture(), "fixed").evaluate(new_request))
        np.testing.assert_allclose(continued[1]["observer"]["state"], truth, rtol=0, atol=1e-13)

    def test_wrong_sample_or_signals_fail_before_proposal(self):
        provider = Provider(plant_fixture(), "fixed")
        extra = {"id": "state:apex:Y:q", "unit": "m", "reference": "increment", "value": .1}
        wrong = request()
        wrong["inputs"].append(extra)
        with self.assertRaisesRegex(ValueError, "signal binding"):
            provider.evaluate(wrong)
        _, state = provider.evaluate(request())
        with self.assertRaisesRegex(ValueError, "slew differs"):
            provider.evaluate(request(1, state, previous=-state["requested"]))
        with self.assertRaisesRegex(ValueError, "accepted control tick"):
            provider.evaluate(request(2, state))

    def test_branch_mismatch_reschedules_once_then_uses_fixed(self):
        provider = Provider(plant_fixture(), "event")
        failed = (np.zeros(10), np.ones(50, dtype=bool), False)
        fixed = (np.full(10, .2), None, True)
        with patch.object(provider, "_solve", side_effect=[failed, failed, fixed]) as solve:
            output, state = provider.evaluate(request())
        self.assertEqual([call.args[0] for call in solve.call_args_list], ["event", "event", "fixed"])
        self.assertEqual(output[0]["value"], .2)
        self.assertEqual(state["fallback"], "branch-mismatch-fixed")

    def test_failed_qp_and_expired_deadline_hold_accepted_voltage(self):
        provider = Provider(plant_fixture(), "fixed")
        with patch.object(provider, "_solve", side_effect=DesignError("certificate")):
            command, state = provider.evaluate(request())
        self.assertEqual(command[0]["value"], 0.)
        self.assertEqual(state["fallback"], "proposal-failure-hold")
        clock = iter((0., .001, .06))
        provider = Provider(plant_fixture(), "fixed", 50, clock=lambda: next(clock))
        with patch.object(provider, "_solve", return_value=(np.full(10,.2), None, True)):
            command, state = provider.evaluate(request())
        self.assertEqual(command[0]["value"], 0.)
        self.assertEqual(state["fallback"], "deadline-hold")
        self.assertEqual(state["observer"]["time"], 0.)


if __name__ == "__main__":
    unittest.main()
