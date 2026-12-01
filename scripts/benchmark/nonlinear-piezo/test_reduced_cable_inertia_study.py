"""Independent mechanics and gate checks for the Craig–Bampton cable study."""

import unittest

import numpy as np
from scipy.linalg import eigh

from reduced_cable_inertia_study import (
    PLANT,
    applied_voltage,
    enriched_basis,
    initial_coordinates,
    qualify,
)
from reduced_fixture_screen import evaluate


class ReducedCableInertiaTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.physical = evaluate(PLANT)
        cls.mass = np.asarray(cls.physical["M_kg"])
        cls.stiffness = np.asarray(cls.physical["K_N_per_m"])
        cls.basis, cls.diagnostics = enriched_basis(cls.physical)

    def test_enriched_basis_reproduces_mass_static_a_loads_and_fixed_interface_mode(self):
        basis = self.basis
        diagnostics = self.diagnostics
        self.assertEqual(basis.shape, (4, 3))
        self.assertTrue(diagnostics["checks"])
        self.assertTrue(all(isinstance(value, (bool, np.bool_))
                            for value in diagnostics["checks"].values()))
        self.assertTrue(all(diagnostics["checks"].values()), diagnostics)
        np.testing.assert_allclose(basis.T @ self.mass @ basis, np.eye(3), atol=1e-13, rtol=0.)

        # Independent full and reduced static solutions for both unit loads at A.
        loads_at_a = np.eye(4)[:, :2]
        full_static = np.linalg.solve(self.stiffness, loads_at_a)
        reduced_static = basis @ np.linalg.solve(
            basis.T @ self.stiffness @ basis, basis.T @ loads_at_a
        )
        np.testing.assert_allclose(reduced_static, full_static, atol=1e-12, rtol=1e-12)

        # With A fixed, independently solve the two-DOF generalized eigenproblem at B.
        interface_values, interface_modes = eigh(
            self.stiffness[2:, 2:], self.mass[2:, 2:]
        )
        expected_frequencies = np.sqrt(interface_values) / (2 * np.pi)
        np.testing.assert_allclose(
            diagnostics["fixed_interface_frequency_hz"], expected_frequencies,
            atol=1e-12, rtol=1e-12,
        )
        fixed_mode = np.r_[np.zeros(2), interface_modes[:, 0]]
        reduced_coordinates = np.linalg.solve(basis.T @ self.mass @ basis,
                                              basis.T @ self.mass @ fixed_mode)
        np.testing.assert_allclose(basis @ reduced_coordinates, fixed_mode, atol=1e-12, rtol=1e-12)

    def test_initial_coordinates_use_mass_projection_or_preserve_common_reconstruction(self):
        displacement = np.array([.013, .082, -.017, .021])
        coordinates = initial_coordinates(self.basis, self.mass, displacement)
        expected_coordinates = np.linalg.solve(
            self.basis.T @ self.mass @ self.basis,
            self.basis.T @ self.mass @ displacement,
        )
        np.testing.assert_allclose(coordinates, expected_coordinates, atol=1e-14, rtol=1e-14)
        projected = self.basis @ coordinates
        np.testing.assert_allclose(
            (displacement - projected) @ self.mass @ self.basis, 0., atol=1e-13, rtol=0.
        )

        # The static B recovery defines a common in-span configuration with the
        # requested A displacement, which the optional path must represent exactly.
        recovery = np.asarray(self.diagnostics["cartesian_B_recovery"])
        exact_a = np.array([.013, .082])
        common = np.r_[exact_a, recovery @ exact_a]
        common_coordinates = initial_coordinates(
            self.basis, self.mass, displacement, reconstruction=common
        )
        np.testing.assert_allclose(self.basis @ common_coordinates, common, atol=1e-13, rtol=0.)
        np.testing.assert_allclose((self.basis @ common_coordinates)[:2], exact_a, atol=1e-13, rtol=0.)

        # A vector orthogonal to the basis span is an impossible reconstruction.
        _, _, right_vectors = np.linalg.svd(self.basis.T, full_matrices=True)
        outside_span = right_vectors[-1]
        with self.assertRaisesRegex(ValueError, "outside the selected basis"):
            initial_coordinates(self.basis, self.mass, displacement, reconstruction=outside_span)

    def test_voltage_waveform_matches_spec_and_is_windowed_at_both_endpoints(self):
        spec = {"amplitude_v": 1.7, "frequency_hz": .83, "phase_rad": .37}
        duration = 6.
        times = np.linspace(0., duration, 301)
        actual = applied_voltage(times, spec)
        expected = (spec["amplitude_v"] * np.sin(2 * np.pi * spec["frequency_hz"] * times
                                                 + spec["phase_rad"])
                    * np.sin(np.pi * times / duration) ** 2)
        np.testing.assert_allclose(actual, expected, atol=1e-14, rtol=1e-14)
        self.assertAlmostEqual(float(actual[0]), 0., places=14)
        self.assertAlmostEqual(float(actual[-1]), 0., places=14)
        self.assertLessEqual(float(np.max(np.abs(actual))), spec["amplitude_v"] + 1e-14)

        scalar_time = 1.234
        scalar_expected = (spec["amplitude_v"]
                           * np.sin(2 * np.pi * spec["frequency_hz"] * scalar_time + spec["phase_rad"])
                           * np.sin(np.pi * scalar_time / duration) ** 2)
        self.assertAlmostEqual(float(applied_voltage(scalar_time, spec)), float(scalar_expected), places=14)

    @staticmethod
    def _case(reference_events, predicted_events=None, *, qualified=True, branch_agrees=True, f1=1.):
        if predicted_events is None:
            predicted_events = reference_events
        return {
            "reference_qualified": qualified,
            "reference_events": list(reference_events),
            "results": {"cb_mass": {
                "events": list(predicted_events),
                "f1": f1,
                "initial_branch_agrees": branch_agrees,
            }},
        }

    @classmethod
    def _passing_cases(cls):
        cycle_a = [(12, -1), (48, 1)]
        cycle_b = [(15, -1), (51, 1)]
        return {
            "small_04mm": cls._case([], [], f1=None),
            "large_a": cls._case(cycle_a),
            "large_b": cls._case(cycle_b),
        }

    def test_qualify_passes_complete_event_cases_and_checks_each_gate(self):
        checks = {"mass_normalized": True, "exact_static_A_loads": True}
        cases = self._passing_cases()
        gates = qualify(cases, checks)
        self.assertEqual(set(gates), {
            "basis_physics", "reference_refinement", "coverage_two_event_cases",
            "no_small_false_events", "initial_branch_agreement", "event_f1",
        })
        self.assertTrue(all(gates.values()), gates)

        failed_checks = dict(checks, mass_normalized=False)
        self.assertFalse(qualify(cases, failed_checks)["basis_physics"])

        unqualified = self._passing_cases()
        unqualified["large_a"]["reference_qualified"] = False
        self.assertFalse(qualify(unqualified, checks)["reference_refinement"])

        insufficient_coverage = {
            "small_04mm": self._case([], [], f1=None),
            "large_a": self._case([(12, -1), (48, 1)]),
        }
        self.assertFalse(qualify(insufficient_coverage, checks)["coverage_two_event_cases"])

        false_small_event = self._passing_cases()
        false_small_event["small_04mm"]["results"]["cb_mass"]["events"] = [(4, -1)]
        self.assertFalse(qualify(false_small_event, checks)["no_small_false_events"])

        wrong_branch = self._passing_cases()
        wrong_branch["large_b"]["results"]["cb_mass"]["initial_branch_agrees"] = False
        self.assertFalse(qualify(wrong_branch, checks)["initial_branch_agreement"])

        poor_event_score = self._passing_cases()
        poor_event_score["large_a"]["results"]["cb_mass"]["f1"] = .5
        self.assertFalse(qualify(poor_event_score, checks)["event_f1"])

    def test_qualify_handles_empty_event_history_without_claiming_event_coverage(self):
        checks = {"basis_physics": True}
        no_event_cases = {"small_04mm": self._case([], [], f1=None)}
        gates = qualify(no_event_cases, checks)
        self.assertTrue(gates["basis_physics"])
        self.assertTrue(gates["reference_refinement"])
        self.assertFalse(gates["coverage_two_event_cases"])
        self.assertTrue(gates["no_small_false_events"])
        self.assertTrue(gates["initial_branch_agreement"])
        self.assertFalse(gates["event_f1"])

        empty_cases = qualify({}, checks)
        self.assertFalse(empty_cases["reference_refinement"])
        self.assertFalse(empty_cases["coverage_two_event_cases"])
        self.assertFalse(empty_cases["event_f1"])


if __name__ == "__main__":
    unittest.main()
