"""Check endpoint and static response preservation independently of event times."""

import unittest

import numpy as np

from reduced_cable_basis_study import projection
from reduced_cable_interface_study import PLANT, interface_basis
from reduced_cable_replay import cable_trial
from reduced_fixture_screen import evaluate


class CableInterfaceBasisTests(unittest.TestCase):
    def test_mass_projection_preserves_the_nonlinear_cable_geometry(self):
        physical = evaluate(PLANT)
        basis, diagnostics = interface_basis(physical)
        mass = np.asarray(physical["M_kg"])
        self.assertEqual(basis.shape, (4, 3))
        self.assertTrue(all(diagnostics["checks"].values()))
        displacements = np.array([[.03, -.105, -.04, .07], [-.01, -.06, .08, -.015]])
        projected = projection(displacements, mass, basis)
        np.testing.assert_allclose(projected[:, :2], displacements[:, :2], rtol=0., atol=1e-14)
        np.testing.assert_allclose(cable_trial(projected), cable_trial(displacements), rtol=0., atol=1e-12)
        self.assertGreater(np.linalg.norm(projected[:, 2:] - displacements[:, 2:]), .01)

    def test_rank_two_B_recovery_is_outside_this_fixture_method(self):
        physical = evaluate(PLANT)
        stiffness = np.asarray(physical["K_N_per_m"])
        stiffness[2:, :2] += np.eye(2)
        stiffness[:2, 2:] = stiffness[2:, :2].T
        physical["K_N_per_m"] = stiffness.tolist()
        with self.assertRaisesRegex(ValueError, "rank-one B recovery"):
            interface_basis(physical)


if __name__ == "__main__":
    unittest.main()
