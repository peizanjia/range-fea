"""Checks for cable-targeted modal selection and independent-study gates."""

from itertools import combinations
import unittest

import numpy as np

from reduced_cable_basis_study import PLANT, cable_length_gradient, grade, projection, select_pair
from reduced_fixture_screen import evaluate


class ReducedCableBasisTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.physical = evaluate(PLANT)
        cls.basis = np.array(cls.physical["mass_normalized_basis"])

    def test_static_ranking_matches_projected_compliance(self):
        rankings, selected = select_pair(self.physical)
        stiffness = np.array(self.physical["K_N_per_m"])
        output = cable_length_gradient()
        compliance = output @ np.linalg.solve(stiffness, output)
        self.assertEqual([tuple(row["modes"]) for row in rankings], list(combinations(range(4), 2)))
        for row in rankings:
            basis = self.basis[:, row["modes"]]
            projected = basis.T @ output
            expected = projected @ np.linalg.solve(basis.T @ stiffness @ basis, projected)/compliance
            self.assertAlmostEqual(row["cable_compliance_fraction"], expected, places=12)
        eligible = [row for row in rankings if row["eligible"]]
        self.assertEqual(next(row for row in eligible if row["modes"] == selected)["cable_compliance_fraction"],
                         max(row["cable_compliance_fraction"] for row in eligible))

    def test_oracle_projection_leaves_mass_orthogonal_residual(self):
        history = np.array([[.12, -.07, .01, -.05], [0., .05, -.08, -.11]])
        mass = np.array(self.physical["M_kg"])
        basis = self.basis[:, [0, 2]]
        projected = projection(history, mass, basis)
        np.testing.assert_allclose((history-projected)@mass@basis, 0., atol=1e-14)
        np.testing.assert_allclose(projection(projected, mass, basis), projected, atol=1e-14)

    def test_qualification_demands_two_complete_cycles_and_no_false_event(self):
        def case(expected, produced, f1):
            return {"reference_qualified": True, "reference_events": expected,
                    "results": {"selected": {"events": produced, "f1": f1}}}

        pair = [(12, -1), (50, 1)]
        cases = {"small_02mm": case([], [], None), "large": case(pair, pair, 1.),
                 "partial": case([(9, -1)], [(9, -1)], 1.)}
        self.assertFalse(grade(cases)["coverage_two_event_cases"])
        cases["partial"] = case(pair, pair, .79)
        self.assertTrue(grade(cases)["coverage_two_event_cases"])
        self.assertFalse(grade(cases)["event_f1"])
        cases["small_02mm"] = case([], pair, 0.)
        self.assertFalse(grade(cases)["no_small_false_events"])


if __name__ == "__main__":
    unittest.main()
