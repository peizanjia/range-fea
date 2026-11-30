"""Focused mechanical and prediction checks; run with python -m unittest discover."""
import unittest

import numpy as np

import event_predictors as predictors
from verify import fixed_tangent, independent_acceleration


def manufactured_plant():
    _, stiffness, drive = predictors.force_and_tangent(np.zeros(2), 0.)
    return {"M": (2 * np.eye(2)).tolist(), "C": (.2 * np.eye(2)).tolist(),
            "K": stiffness.tolist(), "B": (-drive[:, None]).tolist(),
            "sourceFingerprint": "0" * 64,
            "dofs": [["apexX", "m"], ["apexY", "m"]],
            "inputs": [["drive", "V"]], "outputs": [["apex", "Y"]],
            "design": {"selectedModes": [0]}, "dt": .01}


class CableLawTests(unittest.TestCase):
    def test_trial_tension_vectorization_and_boundary_force_continuity(self):
        radius = predictors.REFERENCE_LENGTH - 1 / predictors.AXIAL_STIFFNESS
        boundary = np.array([radius - 1, -.5])
        np.testing.assert_allclose(predictors.trial_tension(boundary), 0., atol=1e-14)
        tensions = predictors.trial_tension(np.array([boundary + [1e-5, 0], boundary - [1e-5, 0]]))
        self.assertGreater(tensions[0], 0)
        self.assertLess(tensions[1], 0)
        taut, _, _ = predictors.force_and_tangent(boundary, .4, True)
        slack, _, _ = predictors.force_and_tangent(boundary, .4, False)
        np.testing.assert_allclose(taut, slack, atol=1e-13, rtol=0)
        plus, _, _ = predictors.force_and_tangent(boundary + [1e-9, 0], .4)
        minus, _, _ = predictors.force_and_tangent(boundary - [1e-9, 0], .4)
        self.assertLess(np.linalg.norm(plus - minus), 3e-7)

    def test_branch_tangents_and_independent_mechanics(self):
        for q in (np.array([.03, .04]), np.array([-.08, -.05])):
            for voltage in (-1.2, 0., .7):
                force, tangent, drive = predictors.force_and_tangent(q, voltage)
                h = 1e-7
                difference = np.column_stack([
                    (predictors.force_and_tangent(q + h * e, voltage)[0] -
                     predictors.force_and_tangent(q - h * e, voltage)[0]) / (2*h)
                    for e in np.eye(2)])
                np.testing.assert_allclose(tangent, difference, atol=2e-7, rtol=1e-7)
                voltage_difference = (predictors.force_and_tangent(q, voltage+h)[0] -
                                      predictors.force_and_tangent(q, voltage-h)[0]) / (2*h)
                np.testing.assert_allclose(drive, voltage_difference, atol=1e-8)
                velocity = np.array([.1, -.2])
                external = np.array([1., .5]) / predictors.REFERENCE_LENGTH
                expected = (external - .2 * velocity - force) / 2
                np.testing.assert_allclose(expected, independent_acceleration(q, velocity, voltage), atol=1e-14)

    def test_tangent_jump_has_expected_axial_stiffness(self):
        radius = predictors.REFERENCE_LENGTH - 1 / predictors.AXIAL_STIFFNESS
        boundary = np.array([radius - 1, -.5])
        _, taut, _ = predictors.force_and_tangent(boundary, 0., True)
        _, slack, _ = predictors.force_and_tangent(boundary, 0., False)
        np.testing.assert_allclose(taut-slack, np.diag([predictors.AXIAL_STIFFNESS, 0.]), atol=1e-12)
        force = predictors.force_and_tangent(boundary, 0.)[0]
        h = 1e-7
        right = (predictors.force_and_tangent(boundary + [h, 0.], 0.)[0] - force) / h
        left = (force - predictors.force_and_tangent(boundary - [h, 0.], 0.)[0]) / h
        np.testing.assert_allclose(right, taut[:, 0], atol=2e-6)
        np.testing.assert_allclose(left, slack[:, 0], atol=2e-6)


class PredictorTests(unittest.TestCase):
    def setUp(self):
        self.plant = manufactured_plant()
        self.basis, self.mass = predictors.project_and_basis(self.plant)
        self.plant["design"]["Phi"] = self.basis[:, None].tolist()

    def test_mass_basis_and_fixed_match_existing_baseline(self):
        np.testing.assert_allclose(self.basis @ self.mass @ self.basis, 1., atol=1e-14)
        initial = np.array([.04, -.01])
        voltage = np.linspace(-.7, .9, 50)
        histories = predictors.predict(self.plant, initial, voltage)
        physical_initial = np.r_[self.basis * initial[0], self.basis * initial[1]]
        baseline = fixed_tangent(self.plant, physical_initial, voltage, .01, selected=True)
        expected = np.column_stack([baseline[:, :2] @ self.mass @ self.basis,
                                    baseline[:, 2:] @ self.mass @ self.basis])
        np.testing.assert_allclose(histories["fixed"], expected, atol=2e-15, rtol=1e-12)
        self.assertEqual(set(histories), {"fixed", "current", "event", "locked"})
        for history in histories.values():
            self.assertEqual(history.shape, (51, 2))
            np.testing.assert_array_equal(history[0], initial)
            self.assertTrue(np.isfinite(history).all())

    def test_equilibrium_and_empty_window(self):
        for voltage in (np.zeros(20), np.empty(0)):
            histories = predictors.predict(self.plant, np.zeros(2), voltage)
            for history in histories.values():
                np.testing.assert_allclose(history, 0., atol=1e-14)

    def test_no_event_ablation_and_small_motion_limit(self):
        histories = predictors.predict(self.plant, [1e-5, 0.], np.zeros(50))
        np.testing.assert_array_equal(histories["event"], histories["locked"])
        np.testing.assert_allclose(histories["event"], histories["fixed"], atol=2e-9, rtol=0)

    def test_crossing_uses_common_path_and_differs_from_locked_branch(self):
        initial = np.array([.25, 0.])
        voltages = np.zeros(300)
        histories = predictors.predict(self.plant, initial, voltages)
        nominal = initial.copy()
        reference = [nominal.copy()]
        for voltage in voltages:
            nominal = predictors._advance_nominal(nominal, voltage, self.basis, .01, subdivisions=64)
            reference.append(nominal.copy())
        reference = np.asarray(reference)
        tensions = predictors.trial_tension(reference[:, :1] * self.basis)
        self.assertTrue(np.any(tensions < 0))
        self.assertTrue(np.any(tensions > 0))
        event_error = np.linalg.norm(histories["event"] - reference)
        locked_error = np.linalg.norm(histories["locked"] - reference)
        self.assertLess(event_error, .05 * locked_error)
        self.assertLess(np.max(np.abs(histories["event"] - reference)), 5e-4)

    def test_shape_and_time_validation(self):
        for state, voltages in (([0.], [0.]), ([0., np.nan], [0.]), ([0., 0.], [[0., 1.]])):
            with self.assertRaises(ValueError):
                predictors.predict(self.plant, state, voltages)
        self.plant["dt"] = .02
        with self.assertRaises(ValueError):
            predictors.predict(self.plant, [0., 0.], [0.])

    def test_projected_jacobian_on_both_branches(self):
        for state in (np.array([.1, .03]), np.array([-.3, -.04])):
            rhs, jacobian, voltage_derivative = predictors.modal_rhs_and_jacobian(state, .5, self.basis)
            self.assertEqual(rhs.shape, (2,))
            h = 1e-7
            difference = np.column_stack([
                (predictors.modal_rhs_and_jacobian(state+h*e, .5, self.basis)[0] -
                 predictors.modal_rhs_and_jacobian(state-h*e, .5, self.basis)[0]) / (2*h)
                for e in np.eye(2)])
            np.testing.assert_allclose(jacobian, difference, atol=1e-7, rtol=1e-7)
            voltage_difference = (predictors.modal_rhs_and_jacobian(state, .5+h, self.basis)[0] -
                                  predictors.modal_rhs_and_jacobian(state, .5-h, self.basis)[0]) / (2*h)
            np.testing.assert_allclose(voltage_derivative, voltage_difference, atol=1e-8)


if __name__ == "__main__":
    unittest.main()
