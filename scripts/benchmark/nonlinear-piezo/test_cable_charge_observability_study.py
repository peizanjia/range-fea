"""Verify the known-input history and the cable-target uncertainty calculation."""

import unittest

import numpy as np

from cable_charge_observability_study import (
    PLANT, LocalDynamics, history_operator, local_dynamics, posterior, trial_gradient,
)
from reduced_cable_inertia_study import enriched_basis
from reduced_cable_replay import cable_trial
from reduced_fixture_screen import evaluate


class CableChargeInformationTests(unittest.TestCase):
    def test_history_includes_known_input_and_charge_feedthrough_causally(self):
        model = LocalDynamics(np.array([[1., .1], [0., .9]]), np.array([.2, .4]),
                              np.array([[.2, -.5]]), np.array([.5]), np.array([1., 0.]))
        voltages = np.array([.1, -.3, .4, .8])
        design, offset = history_operator(model, voltages[:-1])
        initial = np.array([.5, -.6])
        state = initial.copy()
        charges = []
        for voltage in voltages[:-1]:
            charges.extend(model.charge_jacobian @ state + model.charge_feedthrough * voltage)
            state = model.transition @ state + model.voltage_step * voltage
        np.testing.assert_allclose(design @ initial + offset, charges, rtol=0., atol=1e-15)
        appended = history_operator(model, voltages)
        np.testing.assert_array_equal(appended[0][:len(design)], design)
        np.testing.assert_array_equal(appended[1][:len(offset)], offset)

    def test_posterior_agrees_with_information_solve_and_keeps_unmeasured_direction(self):
        design = np.array([[1., 2., 0.], [3., -1., 0.]])
        prior_std, noise_std = .7, .2
        covariance, _, _ = posterior(design, prior_std, noise_std)
        information = np.eye(3) / prior_std**2 + design.T @ design / noise_std**2
        np.testing.assert_allclose(covariance, np.linalg.solve(information, np.eye(3)), atol=1e-13)
        self.assertAlmostEqual(covariance[2, 2], prior_std**2)

    def test_additional_channel_preserves_or_reduces_cable_target_uncertainty(self):
        physical = evaluate(PLANT)
        basis, _ = enriched_basis(physical)
        one = local_dynamics(physical, basis, -.03, 1)
        two = local_dynamics(physical, basis, -.03, 2)
        self.assertEqual(one.transition.shape, (6, 6))
        np.testing.assert_allclose(one.transition, two.transition)
        single_design, _ = history_operator(one, np.zeros(5))
        paired_design, _ = history_operator(two, np.zeros(5))
        target = one.cable_force_row @ np.linalg.matrix_power(one.transition, 8)
        single, _, _ = posterior(single_design)
        paired, _, _ = posterior(paired_design)
        self.assertGreater(target @ single @ target, target @ paired @ target)

    def test_signed_cable_force_gradient_matches_nonlinear_geometry(self):
        q = np.array([-.026, -.009, .03, -.015])
        step = 1e-6
        perturbation = step * np.eye(4)
        expected = (cable_trial(q + perturbation) - cable_trial(q - perturbation)) / (2 * step)
        np.testing.assert_allclose(trial_gradient(q), expected, atol=1e-8)


if __name__ == "__main__":
    unittest.main()
