"""Unit checks for the implicit omitted-coordinate cable tail closure."""

import unittest

import numpy as np

from reduced_cable_inertia_study import PLANT, applied_voltage
from reduced_cable_replay import cable_trial
from reduced_cable_tail_study import TailMechanics, voltage_rate
from reduced_fixture_screen import evaluate, mechanics


class ReducedCableTailMechanicsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.physical = evaluate(PLANT)
        cls.system = TailMechanics(cls.physical)

    def test_complete_basis_is_mass_orthonormal(self):
        system = self.system
        complete = np.column_stack((system.basis, system.tail))

        self.assertEqual(complete.shape, (4, 4))
        np.testing.assert_allclose(
            complete.T @ system.mass @ complete, np.eye(4), rtol=0., atol=1e-12
        )
        self.assertTrue(system.diagnostics["checks"]["orthonormal_complete_coordinates"])
        self.assertTrue(system.diagnostics["checks"]["positive_equilibrium_tail_stiffness"])

    def test_recovery_satisfies_omitted_equilibrium_away_from_cable_transition(self):
        z = np.array([.027, -.014, .019])
        voltage = .24
        q, force, eta, eta_z, eta_u = self.system.recover(z, voltage)

        self.assertTrue(np.all(np.isfinite(q)))
        self.assertTrue(np.all(np.isfinite(force)))
        self.assertTrue(np.all(np.isfinite(eta_z)))
        self.assertTrue(np.isfinite(eta))
        self.assertTrue(np.isfinite(eta_u))
        np.testing.assert_allclose(q, self.system.basis @ z + self.system.tail * eta,
                                   rtol=0., atol=1e-14)
        expected_force = mechanics(PLANT, q, voltage)[0]
        np.testing.assert_allclose(force, expected_force, rtol=0., atol=1e-14)
        residual = float(self.system.tail @ (force - self.system.external))
        self.assertLessEqual(abs(residual), 1e-11)

        # The fixture's unilateral A cable is comfortably taut, so the root and
        # its derivatives are evaluated on one smooth mechanics branch.
        self.assertGreater(float(cable_trial(q)), .5)

    def test_implicit_tail_derivatives_match_centered_recovery_differences(self):
        system = self.system
        z = np.array([.027, -.014, .019])
        voltage = .24
        q, _force, eta, eta_z, eta_u = system.recover(z, voltage)
        step_z = 1e-5
        step_u = 1e-5

        eta_z_fd = np.empty(3)
        q_z_fd = np.empty((4, 3))
        for index in range(3):
            delta = np.eye(3)[index] * step_z
            q_plus, _force_plus, eta_plus, *_ = system.recover(z + delta, voltage)
            q_minus, _force_minus, eta_minus, *_ = system.recover(z - delta, voltage)
            eta_z_fd[index] = (eta_plus - eta_minus) / (2 * step_z)
            q_z_fd[:, index] = (q_plus - q_minus) / (2 * step_z)

        q_plus, _force_plus, eta_plus, *_ = system.recover(z, voltage + step_u)
        q_minus, _force_minus, eta_minus, *_ = system.recover(z, voltage - step_u)
        eta_u_fd = (eta_plus - eta_minus) / (2 * step_u)
        q_u_fd = (q_plus - q_minus) / (2 * step_u)

        np.testing.assert_allclose(eta_z, eta_z_fd, rtol=2e-6, atol=2e-9)
        self.assertAlmostEqual(float(eta_u), float(eta_u_fd), delta=2e-9)
        tangent = system.basis + np.outer(system.tail, eta_z)
        np.testing.assert_allclose(q_z_fd, tangent, rtol=2e-6, atol=2e-9)
        np.testing.assert_allclose(q_u_fd, system.tail * eta_u, rtol=2e-6, atol=2e-9)
        np.testing.assert_allclose(q, system.basis @ z + system.tail * eta,
                                   rtol=0., atol=1e-14)

    def test_static_rhs_speed_increment_has_nonpositive_damping_work(self):
        system = self.system
        z = np.array([.027, -.014, .019])
        speed = np.array([.08, -.05, .04])
        voltage = .24
        moving_rhs = system.static_rhs(np.r_[z, speed], voltage, 0.)
        resting_rhs = system.static_rhs(np.r_[z, np.zeros(3)], voltage, 0.)
        acceleration_increment = moving_rhs[3:] - resting_rhs[3:]
        work = float(speed @ acceleration_increment)

        _q, _force, _eta, eta_z, _eta_u = system.recover(z, voltage)
        tangent = system.basis + np.outer(system.tail, eta_z)
        reconstructed_velocity = tangent @ speed
        expected_work = -float(reconstructed_velocity @ system.damping @ reconstructed_velocity)
        self.assertLessEqual(work, 1e-14)
        self.assertAlmostEqual(work, expected_work, delta=1e-14)

    def test_analytic_voltage_rate_matches_waveform_centered_difference(self):
        spec = {"amplitude_v": .17, "frequency_hz": .72, "phase_rad": .47}
        time = 2.13
        step = 1e-5
        numerical_rate = (applied_voltage(time + step, spec)
                          - applied_voltage(time - step, spec)) / (2 * step)
        self.assertAlmostEqual(float(voltage_rate(time, spec)), float(numerical_rate),
                               delta=5e-10)


if __name__ == "__main__":
    unittest.main()
