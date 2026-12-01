"""Check static reduction, readout, and event qualification for the attachment basis."""

import unittest

import numpy as np

from reduced_cable_attachment_study import PLANT, attachment_basis, qualify
from reduced_cable_basis_study import cable_length_gradient, projection
from reduced_fixture_screen import evaluate


class ReducedCableAttachmentTests(unittest.TestCase):
    def test_two_attachment_coordinates_reproduce_loads_at_A(self):
        physical = evaluate(PLANT)
        basis, diagnostics = attachment_basis(physical)
        mass = np.asarray(physical["M_kg"])
        stiffness = np.asarray(physical["K_N_per_m"])
        self.assertEqual(basis.shape, (4, 2))
        self.assertTrue(all(diagnostics["checks"].values()), diagnostics)
        np.testing.assert_allclose(basis.T @ mass @ basis, np.eye(2), atol=1e-14)

        radial = cable_length_gradient()
        transverse = np.array([-radial[1], radial[0], 0., 0.])
        for load in (radial, transverse):
            full = np.linalg.solve(stiffness, load)
            coordinates = np.linalg.solve(basis.T @ stiffness @ basis, basis.T @ load)
            np.testing.assert_allclose(basis @ coordinates, full, atol=1e-14)
        off_space = np.array([[.01, .09, .012, -.02]])
        residual = off_space - projection(off_space, mass, basis)
        np.testing.assert_allclose(residual @ mass @ basis, 0., atol=1e-14)

    def test_event_gate_rejects_an_inaccurate_cycle_or_any_false_event(self):
        def case(reference, predicted, f1):
            return {"reference_qualified": True, "reference_events": reference,
                    "results": {"attachment": {"events": predicted, "f1": f1}}}

        cycle = [(25, -1), (45, 1)]
        cases = {"small_03mm": case([], [], None), "second_no_event": case([], [], None),
                 "large1": case(cycle, cycle, 1.), "large2": case(cycle, cycle, 1.)}
        self.assertTrue(all(qualify(cases, {"matrix": True}).values()))
        cases["large2"] = case(cycle, [(26, -1)], 2/3)
        self.assertFalse(qualify(cases, {"matrix": True})["event_f1"])
        cases["second_no_event"] = case([], cycle, 0.)
        self.assertFalse(qualify(cases, {"matrix": True})["no_small_false_events"])
        self.assertFalse(qualify(cases, {"matrix": False})["basis_physics"])


if __name__ == "__main__":
    unittest.main()
