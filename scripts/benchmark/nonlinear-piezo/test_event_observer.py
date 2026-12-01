"""Focused causal observer tests; no native/holdout artifacts required."""
import unittest
import copy
import json

import numpy as np

from event_observer import ChargeObserver, advance, charge_and_jacobian, replay
from verify import independent_nonlinear


class ObserverTests(unittest.TestCase):
    def test_snapshot_roundtrip_and_retriable_continuation(self):
        charge = charge_and_jacobian([0., .1, 0., 0.], 0.)[0]
        original = ChargeObserver(charge, 0.)
        original.step(charge, .2, [.2]*5)
        snapshot = json.loads(json.dumps(original.snapshot(), allow_nan=False))
        restored = ChargeObserver.from_snapshot(snapshot)
        self.assertEqual(restored.snapshot(), original.snapshot())
        untouched = copy.deepcopy(snapshot)
        expected = original.step(charge, -.1, [-.1]*5)
        np.testing.assert_array_equal(restored.step(charge, -.1, [-.1]*5), expected)
        np.testing.assert_array_equal(restored.covariance, original.covariance)
        self.assertEqual(snapshot, untouched)
        snapshot['state'][0] = 99.
        self.assertNotEqual(restored.state[0], 99.)

    def test_snapshot_rejects_invalid_fields_geometry_covariance_and_time(self):
        charge = charge_and_jacobian([0., .1, 0., 0.], 0.)[0]
        valid = ChargeObserver(charge, 0.).snapshot()
        mutations = {
            'schema': [2, True], 'state': [[0., 0.], [0., .1, np.nan, 0.], [1., -.5, 0., 0.]],
            'covariance': [[[0.]], (np.eye(4)*-1).tolist(),
                           np.full((4, 4), np.inf).tolist(),
                           (np.eye(4)+np.diag([1.], 3)).tolist()],
            'measurement_variance': [0., np.nan], 'acceleration_variance': [-1.],
            'time': [-.05, .051, np.inf], 'innovation': [np.nan],
        }
        for field, values in mutations.items():
            for value in values:
                with self.subTest(field=field, value=value):
                    invalid = copy.deepcopy(valid)
                    invalid[field] = value
                    with self.assertRaises(ValueError):
                        ChargeObserver.from_snapshot(invalid)
        for invalid in (None, {}, {**valid, 'extra': 0}):
            with self.assertRaises(ValueError):
                ChargeObserver.from_snapshot(invalid)

    def test_charge_jacobian_and_transition(self):
        state = np.array([.02, .08, -.03, .1])
        _, h = charge_and_jacobian(state, .3)
        eps = 1e-7
        numeric = [(charge_and_jacobian(state+eps*e, .3)[0] -
                    charge_and_jacobian(state-eps*e, .3)[0])/(2*eps) for e in np.eye(4)]
        np.testing.assert_allclose(h, numeric, atol=3e-9)
        result, transition = advance(state, .3)
        numeric = np.column_stack([(advance(state+eps*e, .3)[0] -
                                    advance(state-eps*e, .3)[0])/(2*eps) for e in np.eye(4)])
        np.testing.assert_allclose(transition, numeric, atol=2e-9)
        independent = independent_nonlinear(state, [.3], .01, 16)[-1]
        np.testing.assert_allclose(result, independent, atol=1e-11)

    def test_known_launch_recovery_and_independent_trajectory(self):
        initial = np.array([0., .1, 0., 0.])
        inputs = .3 * np.sin(np.arange(100)*.1)
        truth = independent_nonlinear(initial, inputs, .01, 16)
        indices = np.arange(0, 101, 5)
        voltage = np.r_[0., inputs][indices]
        charges = [charge_and_jacobian(truth[i], u)[0] for i, u in zip(indices, voltage)]
        estimated = replay(charges, voltage, inputs)
        np.testing.assert_allclose(estimated[0], initial, atol=1e-14)
        np.testing.assert_allclose(estimated, truth[indices], atol=2e-9)

    def test_incremental_causality_and_no_truth_input(self):
        inputs = np.linspace(0., .5, 15)
        truth = independent_nonlinear(np.array([0., .1, 0., 0.]), inputs, .01, 8)
        voltage = np.r_[0., inputs][::5]
        charges = np.array([charge_and_jacobian(s, u)[0] for s, u in zip(truth[::5], voltage)])
        whole = replay(charges, voltage, inputs)
        prefix = replay(charges[:3], voltage[:3], inputs[:10])
        np.testing.assert_array_equal(whole[:3], prefix)
        # Arbitrary future measurement/inputs cannot affect prior posteriors.
        changed = replay(np.r_[charges[:3], charges[3]+.002],
                         np.r_[voltage[:3], -.2], np.r_[inputs[:10], [-.2]*5])
        np.testing.assert_array_equal(whole[:3], changed[:3])
        with self.assertRaises(TypeError):
            ChargeObserver(charges[0], 0., q=truth[0, :2])
        observer = ChargeObserver(charges[0], 0.)
        state = observer.state
        state[:] = 99
        self.assertLess(np.max(np.abs(observer.state)), 1.)
        observer.step(charges[1], voltage[1], inputs[:5])
        self.assertGreater(np.linalg.eigvalsh(observer.covariance).min(), 0.)

    def test_invalid_data_rejected_without_mutating_state(self):
        charge = charge_and_jacobian([0., .1, 0., 0.], 0.)[0]
        for c, u in ((np.nan, 0.), (0., np.inf), (10., 0.), ([0.], 0.)):
            with self.assertRaises(ValueError):
                ChargeObserver(c, u)
        for kwargs in ({'measurement_variance': 0}, {'acceleration_variance': -1}):
            with self.assertRaises(ValueError):
                ChargeObserver(charge, 0., **kwargs)
        observer = ChargeObserver(charge, 0.)
        before = observer.state
        for c, u, history in ((np.nan, 0., [0.]*5), (charge, 0., [0.]*4),
                              (charge, 0., [np.nan]*5), (charge, 1., [0.]*5),
                              (10., 0., [0.]*5)):
            with self.assertRaises(ValueError):
                observer.step(c, u, history)
            np.testing.assert_array_equal(observer.state, before)
        for args in (([], [], []), ([charge], [0.], [0.]), ([charge, np.nan], [0., 0.], [0.]*5)):
            with self.assertRaises(ValueError):
                replay(*args)


if __name__ == '__main__':
    unittest.main()
