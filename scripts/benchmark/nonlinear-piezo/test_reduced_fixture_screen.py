"""Independent mechanics and modal-screen verification; no native traces."""
import unittest

import numpy as np
from scipy.linalg import eigh

from event_predictors import force_and_tangent
from reduced_fixture_screen import (A, B, ANCHORS, CANDIDATES, Candidate,
                                    charge, evaluate, mechanics, observability)


class ReducedFixtureScreenTests(unittest.TestCase):
    def test_original_properties_equilibrium_mass_and_stable_order(self):
        candidate = CANDIDATES[0]
        force, tangent, drive, mass = mechanics(candidate, np.zeros(4))
        original_force, original_tangent, original_drive = force_and_tangent(np.zeros(2), 0.)
        np.testing.assert_allclose(force, np.r_[original_force, 0., 0.], atol=1e-14)
        np.testing.assert_allclose(drive, np.r_[original_drive, 0., 0.], atol=1e-14)
        chord = B-A
        coupling_tangent = candidate.coupling_rigidity_N/np.linalg.norm(chord)*np.outer(chord, chord)/(chord@chord)
        np.testing.assert_allclose(tangent[:2, :2], original_tangent+coupling_tangent, atol=1e-14)
        moving_coupling_mass = candidate.coupling_density_kg_per_m3*np.linalg.norm(chord)/2
        self.assertAlmostEqual(mass[0, 0], 2+moving_coupling_mass)
        self.assertAlmostEqual(mass[2, 2], candidate.B_density_kg_per_m3*(np.linalg.norm(B-ANCHORS[2])+np.linalg.norm(B-ANCHORS[3]))/2+moving_coupling_mass)
        self.assertGreater(np.linalg.eigvalsh(tangent).min(), 0.)

    def test_nonlinear_tangent_and_voltage_derivative(self):
        for q in (np.array([.01, .04, -.02, .03]), np.array([-.06, -.05, .01, -.02])):
            _, tangent, drive, _ = mechanics(CANDIDATES[1], q, .3)
            eps = 1e-7
            numerical = np.column_stack([(mechanics(CANDIDATES[1], q+eps*e, .3)[0]-
                                          mechanics(CANDIDATES[1], q-eps*e, .3)[0])/(2*eps) for e in np.eye(4)])
            np.testing.assert_allclose(tangent, numerical, atol=2e-7, rtol=1e-7)
            numeric_drive = (mechanics(CANDIDATES[1], q, .3+eps)[0]-mechanics(CANDIDATES[1], q, .3-eps)[0])/(2*eps)
            np.testing.assert_allclose(drive, numeric_drive, atol=1e-8)

    def test_charge_jacobian_and_actual_feedthrough(self):
        q = np.array([.01, .02, -.01, .015])
        values, h = charge(q, .3, True)
        eps = 1e-7
        numerical = np.column_stack([(charge(q+eps*e, .3, True)[0]-charge(q-eps*e, .3, True)[0])/(2*eps) for e in np.eye(4)])
        np.testing.assert_allclose(h, numerical, atol=3e-9)
        np.testing.assert_allclose(values-charge(q, 0., True)[0], [.15, 0.], atol=1e-16)
        np.testing.assert_array_equal(h[0, 2:], [0., 0.])

    def test_mass_modal_energy_and_energy_scaled_observability(self):
        _, stiffness, _, mass = mechanics(CANDIDATES[0], np.zeros(4))
        eigenvalues, basis = eigh(stiffness, mass)
        np.testing.assert_allclose(basis.T@mass@basis, np.eye(4), atol=1e-14)
        q = np.array([0., .1, 0., .02])
        z = basis.T@mass@q
        self.assertAlmostEqual(float(.5*np.sum(eigenvalues*z*z)), float(.5*q@stiffness@q))
        blind = observability(eigenvalues[:2], np.eye(2)*.01, np.zeros((1, 2)))
        self.assertFalse(blind['passed'])
        self.assertEqual(blind['rank'], 0)
        observed = observability(eigenvalues[:2], np.eye(2)*.01, np.ones((1, 2)))
        self.assertEqual(observed['rank'], 4)
        row = evaluate(CANDIDATES[0])
        self.assertEqual(row['dof_order'], ['A.x', 'A.y', 'B.x', 'B.y'])
        self.assertEqual(row['retained_mode_indices'], [0, 1])
        self.assertEqual(row['passed'], not row['failed_gates'])

    def test_invalid_mechanics_and_candidates(self):
        for q in ([0., 0.], [0., 0., np.nan, 0.], [1., -.5, 0., 0.]):
            with self.assertRaises(ValueError):
                mechanics(CANDIDATES[0], q)
        with self.assertRaises(ValueError):
            mechanics(Candidate('bad', (-1., 1.), 1., 1.), np.zeros(4))
        with self.assertRaises(ValueError):
            charge([0., 0., 0., 0.], np.nan)


if __name__ == '__main__':
    unittest.main()
