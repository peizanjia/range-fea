import unittest

import numpy as np
from numpy.testing import assert_allclose

from benchmark import benchmark, estimate, exact_goals, level, mark, refine, square_mesh, validate_mesh
from native_study import candidate_stop, comparisons, geometry_evidence, reference_check, resultant_reference
from benchmark import element_forms


class GoalOrientedMeshTest(unittest.TestCase):
    def test_candidate_preflight_rejects_without_solving(self):
        self.assertIsNone(candidate_stop('left', 'same', 'same', 1, 1))
        self.assertEqual(candidate_stop('outside', 'same', 'same', 1, 10), 'invalid_goal_location')
        self.assertEqual(candidate_stop('right', 'old', 'new', 1, 10), 'stale_baseline')
        self.assertEqual(candidate_stop('left', 'same', 'same', 11, 10), 'budget_exceeded')
        self.assertEqual(candidate_stop('left', 'same', 'same', np.nan, 10), 'budget_exceeded')
        self.assertEqual(candidate_stop('right', 'same', 'same', 1, 10, True), 'cancelled')

    def test_equivalent_load_resultants_match_separable_reference(self):
        mesh = square_mesh(8)
        evidence = geometry_evidence(mesh, element_forms(mesh), resultant_reference())
        assert_allclose(evidence['normalized_goal_weight_integrals'], [1, 1], atol=2e-10)
        self.assertEqual(evidence['fixed_boundary_nodes'], 32)
        self.assertTrue(evidence['orientation_area_edge_incidence_passed'])

    def test_reference_agrees_with_direct_tensor_quadrature(self):
        self.assertTrue(reference_check()['cross_check_passed'])

    def test_empty_budget_stopped_histories_have_defined_comparisons(self):
        evidence = comparisons({'uniform': [], 'goal_left': [], 'goal_right': []})
        self.assertEqual(evidence['goal_left']['same_free_dofs'], [])
        self.assertIsNone(evidence['goal_right']['same_goal_error'][0]['adaptive'])

    def test_refinement_closes_internal_edges(self):
        coarse = square_mesh(3)
        for marked in ([0], [0, 3], [0, 3, 5], range(len(coarse.cells))):
            with self.subTest(marked=marked):
                fine, owner, parents = refine(coarse, marked)
                validate_mesh(fine)
                self.assertEqual(len(owner), len(fine.cells))
                self.assertEqual(len(parents), len(fine.nodes) - len(coarse.nodes))
                assert_allclose(fine.nodes[len(coarse.nodes):], coarse.nodes[parents].mean(axis=1))

    def test_nested_adjoint_identity_and_distinct_targets(self):
        mesh = square_mesh(8)
        solution, goals, row = level(mesh, exact_goals())
        contribution, enriched_goals = estimate(mesh, solution)
        assert_allclose(contribution.sum(axis=0), enriched_goals-goals, rtol=3e-7, atol=2e-10)
        assert_allclose(row['relative_residual'], 0, atol=1e-12)
        centres = mesh.nodes[mesh.cells].mean(axis=1)
        self.assertLess(centres[mark(contribution[:,0],.55),0].mean(), .4)
        self.assertGreater(centres[mark(contribution[:,1],.55),0].mean(), .6)

    def test_goal_errors_decline_against_manufactured_solution(self):
        evidence = benchmark()
        for goal, label in enumerate(('goal_left','goal_right')):
            errors = [step['absolute_goal_error'][goal] for step in evidence[label]]
            self.assertLess(errors[-1], .2*errors[0])
            self.assertGreater(evidence[label][-1]['absolute_goal_error'][1-goal],errors[-1])
            comparison = evidence['uniform'][3]
            matched = next(step for step in evidence[label]
                           if step['absolute_goal_error'][goal] <= comparison['absolute_goal_error'][goal])
            self.assertLess(matched['free_dofs'], .3*comparison['free_dofs'])


if __name__ == '__main__':
    unittest.main()
