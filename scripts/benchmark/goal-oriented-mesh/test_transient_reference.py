"""Focused independent temporal/mass/projection tests, without native runs."""
import unittest

import numpy as np
from scipy.integrate import solve_ivp

from transient_reference import (AMPLITUDE, OMEGA, ModalReference, assemble,
                                 newmark, oscillator, window_average)


class TransientReferenceTests(unittest.TestCase):
    def test_resonance_and_near_resonance_match_independent_ode(self):
        frequencies = OMEGA*np.array([1., 1+1e-12, 1-1e-12, .7, 2.])
        force = np.linspace(.1, .5, 5)
        velocity = np.linspace(-.1, .1, 5)
        times = np.linspace(0, 1, 31)
        q, v = oscillator(times, frequencies, force, velocity)
        def rhs(t, y):
            return np.r_[y[5:], force*np.sin(OMEGA*t)-frequencies**2*y[:5]]
        result = solve_ivp(rhs, (0, 1), np.r_[np.zeros(5), velocity],
                           t_eval=times, method='DOP853', rtol=1e-12, atol=1e-14)
        np.testing.assert_allclose(q, result.y[:5].T, atol=2e-13, rtol=1e-10)
        np.testing.assert_allclose(v, result.y[5:].T, atol=2e-12, rtol=1e-10)

    def test_mass_entries_and_l2_projection(self):
        system = assemble(4)
        # Interior scalar diagonal sums area/6 over six incident triangles.
        self.assertAlmostEqual(system.mass[0, 0], 1/32)
        self.assertEqual(system.mass[0, 1], 0.)
        np.testing.assert_allclose(system.mass.toarray(), system.mass.toarray().T, atol=0.)
        self.assertGreater(np.linalg.eigvalsh(system.mass.toarray()).min(), 0.)
        np.testing.assert_allclose(system.mass@system.initial_velocity, system.projection_rhs, atol=1e-18)
        # Localized U requires an L2 projection, not merely sampled nodal values.
        self.assertGreater(np.linalg.norm(system.initial_velocity), AMPLITUDE*OMEGA*.01)

    def test_reference_crosscheck_and_newmark_refines(self):
        system = assemble(4)
        reference = ModalReference(system)
        exact = reference.goal()
        np.testing.assert_allclose(exact, reference.first_order_crosscheck(), atol=1e-10)
        errors = []
        for dt in (.02, .01, .005):
            times, goals, residual = newmark(system, dt)
            self.assertLess(residual, 1e-12)
            errors.append(np.abs(window_average(times, goals)-exact))
        orders = np.log2(np.array(errors[:-1])/errors[1:])
        self.assertTrue(np.all((orders > 1.7)&(orders < 2.3)), orders)

    def test_invalid_inputs(self):
        for value in (0, 1, 17, 4., True):
            with self.assertRaises(ValueError):
                assemble(value)
        with self.assertRaises(ValueError):
            oscillator(0., [0.], [1.], [0.])
        with self.assertRaises(ValueError):
            oscillator(np.nan, [1.], [1.], [0.])
        with self.assertRaises(ValueError):
            window_average(np.array([0., 1.]), np.zeros((2, 2)))
        with self.assertRaises(ValueError):
            newmark(assemble(2), .1)


if __name__ == '__main__':
    unittest.main()
