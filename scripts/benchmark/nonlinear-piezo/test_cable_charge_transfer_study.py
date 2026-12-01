"""Check causal windows and residual-based abstention on known examples."""

import unittest

import numpy as np

from cable_charge_observability_study import LocalDynamics
from cable_charge_transfer_study import forecast, summarize


class CableChargeTransferTests(unittest.TestCase):
    def test_later_measurements_cannot_change_earlier_forecasts(self):
        model = LocalDynamics(np.array([[.9]]), np.array([.04]), np.array([[.2]]), np.array([.5]), np.array([1.]))
        readings = np.linspace(-.1, .1, 24)[:, None]
        issue, mean, width, residual = forecast(model, readings, history_steps=5)
        changed = readings.copy()
        changed[14:] += .4
        other_issue, other_mean, other_width, other_residual = forecast(model, changed, history_steps=5)
        before_change = issue < 14
        np.testing.assert_array_equal(issue, other_issue)
        np.testing.assert_allclose(mean[before_change], other_mean[before_change], atol=1e-14)
        np.testing.assert_allclose(residual[before_change], other_residual[before_change], atol=1e-12)
        self.assertEqual(width, other_width)
        self.assertGreater(np.max(np.abs(mean[~before_change] - other_mean[~before_change])), .1)

    def test_residual_rejects_an_incorrect_confident_prediction(self):
        truth = np.array([-.10, .07, .9])
        mean = np.array([.20, .02, 1.])
        result = summarize(truth, mean, np.array([.03, .03, .2]), np.array([8., 0., 1.]))
        self.assertEqual(result["near_switch"]["false_confident_before_residual_gate"], 1)
        self.assertEqual(result["near_switch"]["false_confident_after_residual_gate"], 0)
        self.assertEqual(result["near_switch"]["availability_after_residual_gate"], 0.)
        self.assertAlmostEqual(result["all"]["availability_after_residual_gate"], 1/3)


if __name__ == "__main__":
    unittest.main()
