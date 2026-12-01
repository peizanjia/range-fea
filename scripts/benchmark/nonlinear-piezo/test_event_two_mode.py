"""Focused two-coordinate forecast checks, without reading holdout data."""
import time
import unittest
from unittest.mock import patch

import numpy as np
from scipy.integrate import solve_ivp

import event_two_mode as enriched
from event_predictors import force_and_tangent, trial_tension
from verify import fixed_tangent, independent_acceleration, independent_nonlinear


def manufactured_plant():
    _, stiffness, drive = force_and_tangent(np.zeros(2), 0.)
    return {"M": (2*np.eye(2)).tolist(), "C": (.2*np.eye(2)).tolist(),
            "K": stiffness.tolist(), "B": (-drive[:, None]).tolist(),
            "dt": .01, "design": {"Phi": np.eye(2).tolist()}}


class TwoCoordinateTests(unittest.TestCase):
    def setUp(self):
        self.plant = manufactured_plant()

    def test_fixed_matches_full_tangent_and_schedule_replays_all_variants(self):
        initial, voltage = np.array([.02, .1, .03, -.02]), np.linspace(-.7, .9, 50)
        histories = enriched.predict(self.plant, initial, voltage[:, None])
        expected = fixed_tangent(self.plant, initial, voltage, .01)
        np.testing.assert_allclose(histories["fixed"], expected, atol=1e-14, rtol=1e-12)
        for key in enriched.VARIANTS:
            ad, bd, cd = enriched.affine_schedule(self.plant, initial, voltage, key)
            self.assertEqual(ad.shape, (50, 4, 4))
            self.assertEqual(bd.shape, (50, 4, 1))
            self.assertEqual(cd.shape, (50, 4))
            history = [initial]
            for a, b, c, v in zip(ad, bd, cd, voltage):
                history.append(a@history[-1]+b[:, 0]*v+c)
            np.testing.assert_array_equal(history, histories[key])

    def test_rhs_derivatives_on_both_physical_branches(self):
        for initial in (np.array([.03, .04, -.1, .2]), np.array([-.08, -.05, .1, -.2])):
            value, a, b = enriched.rhs_and_jacobian(initial, .7)
            h = 1e-7
            finite_a = np.column_stack([
                (enriched.rhs_and_jacobian(initial+h*e, .7)[0]-
                 enriched.rhs_and_jacobian(initial-h*e, .7)[0])/(2*h) for e in np.eye(4)])
            finite_b = (enriched.rhs_and_jacobian(initial, .7+h)[0]-
                        enriched.rhs_and_jacobian(initial, .7-h)[0])/(2*h)
            np.testing.assert_allclose(a, finite_a, atol=2e-7, rtol=1e-7)
            np.testing.assert_allclose(b, finite_b, atol=1e-8, rtol=1e-7)
            reference = independent_nonlinear(initial, [.7], 1e-6, 4)[1]
            np.testing.assert_allclose((reference-initial)/1e-6, value, atol=2e-6, rtol=1e-5)

    def test_scalar_nominal_matches_independent_member_assembly(self):
        generator = np.random.default_rng(702)
        states = generator.uniform([-.18, -.18, -1., -1.], [.18, .18, 1., 1.], (60, 4))
        self.assertTrue(np.any(trial_tension(states[:, :2]) < 0))
        self.assertTrue(np.any(trial_tension(states[:, :2]) > 0))
        for state, voltage in zip(states, generator.uniform(-3., 3., len(states))):
            derivative = enriched._nominal_derivative(state, voltage)
            np.testing.assert_allclose(derivative[2:], independent_acceleration(state[:2], state[2:], voltage),
                                       atol=1e-14, rtol=0.)
            reference = independent_nonlinear(state, [voltage], .005, 4)[1]
            np.testing.assert_allclose(enriched._advance_nominal(state, voltage, .005), reference, atol=1e-14, rtol=0.)

    def test_exact_absolute_voltage_affine_zoh_and_frozen_input_derivative(self):
        initial, voltage = np.array([.02, .1, .03, -.02]), .7
        value, a, b = enriched.rhs_and_jacobian(initial, voltage)
        c = value-a@initial-b*voltage
        ad, bd, cd = enriched.affine_schedule(self.plant, initial, [voltage], "current")
        # A different voltage exercises absolute input and the affine offset.
        applied = -.4
        integrated = solve_ivp(lambda t, x: a@x+b*applied+c, [0., .01], initial,
                               rtol=1e-12, atol=1e-14).y[:, -1]
        expected = ad[0]@initial+bd[0, :, 0]*applied+cd[0]
        np.testing.assert_allclose(expected, integrated, atol=1e-13, rtol=1e-11)
        h = 1e-6
        difference = ((ad[0]@initial+bd[0, :, 0]*(applied+h)+cd[0])-
                      (ad[0]@initial+bd[0, :, 0]*(applied-h)+cd[0]))/(2*h)
        np.testing.assert_allclose(difference, bd[0, :, 0], atol=1e-11)

    def test_empty_equilibrium_small_motion_and_no_event_ablation(self):
        for voltage in (np.empty(0), np.zeros(20)):
            histories = enriched.predict(self.plant, np.zeros(4), voltage)
            for history in histories.values():
                np.testing.assert_allclose(history, 0., atol=1e-14)
                self.assertEqual(history.shape, (len(voltage)+1, 4))
            for variant in enriched.VARIANTS:
                a, b, c = enriched.affine_schedule(self.plant, np.zeros(4), [], variant)
                self.assertEqual((a.shape, b.shape, c.shape), ((0, 4, 4), (0, 4, 1), (0, 4)))
        histories = enriched.predict(self.plant, [0., 1e-5, 0., 0.], np.zeros(50))
        np.testing.assert_array_equal(histories["event"], histories["locked"])
        np.testing.assert_allclose(histories["event"], histories["fixed"], atol=2e-9, rtol=0)

    def test_crossing_independent_refinement_reproducibility_and_locked_ablation(self):
        initial, voltage = np.array([0., .1, 0., 0.]), np.zeros(150)
        histories = enriched.predict(self.plant, initial, voltage)
        again = enriched.predict(self.plant, initial, voltage)
        fine = independent_nonlinear(initial, voltage, .01, 64)
        check = independent_nonlinear(initial, voltage, .01, 32)
        np.testing.assert_allclose(fine, check, atol=1e-7, rtol=0)
        self.assertTrue(np.any(trial_tension(fine[:, :2]) < 0))
        for key in enriched.VARIANTS:
            np.testing.assert_array_equal(histories[key], again[key])
        event_error = np.linalg.norm(histories["event"]-fine)
        locked_error = np.linalg.norm(histories["locked"]-fine)
        self.assertLess(event_error, .05*locked_error)
        self.assertLess(np.max(np.abs(histories["event"]-fine)), 5e-4)

    def test_whole_forecast_includes_nominal_and_discretization(self):
        # This measures the complete public call, without imposing a machine-
        # dependent speed gate or claiming that two coordinates are a ROM.
        with patch.object(enriched, "_advance_nominal", wraps=enriched._advance_nominal) as nominal:
            with patch.object(enriched, "_discretize", wraps=enriched._discretize) as discrete:
                start = time.perf_counter()
                result = enriched.predict(self.plant, [0., .1, 0., 0.], np.zeros(50))
                elapsed = time.perf_counter()-start
        self.assertGreater(elapsed, 0.)
        self.assertEqual(nominal.call_count, 100)
        self.assertEqual(discrete.call_count, 102)
        self.assertTrue(all(np.isfinite(x).all() for x in result.values()))

    def test_invalid_inputs_and_no_mutation(self):
        for state, voltage in (([0.]*3, [0.]), ([0., 0., np.nan, 0.], [0.]),
                               ([0.]*4, [[0., 1.]]), ([0.]*4, [np.inf])):
            with self.assertRaises(ValueError):
                enriched.predict(self.plant, state, voltage)
        state, voltage = np.array([0., .1, 0., 0.]), np.array([0., .2])
        enriched.predict(self.plant, state, voltage)
        np.testing.assert_array_equal(state, [0., .1, 0., 0.])
        np.testing.assert_array_equal(voltage, [0., .2])
        with self.assertRaises(ValueError):
            enriched.affine_schedule(self.plant, state, voltage, "invalid")
        self.plant["dt"] = .02
        with self.assertRaises(ValueError):
            enriched.predict(self.plant, state, voltage)


if __name__ == "__main__":
    unittest.main()
