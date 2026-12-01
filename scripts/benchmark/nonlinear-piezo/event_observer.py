"""Calibration-only cable diagnosis and causal two-coordinate charge EKF.

The two physical coordinates span the complete two-DOF benchmark design ROM;
this is an observer candidate, not an extension of the native one-mode ROM.
Initialization uses the synthetic launch contract: qX=0, vX=vY=0 and apex above
its anchors. qY is inferred from the first charge. Unknown initial geometry,
velocity, noisy charge and uncertain mechanics require separate calibration.
No displacement/velocity trace enters the incremental observer or replay API.
"""
import argparse
import json
from pathlib import Path

import numpy as np

from event_predictors import (DAMPING, MASS, REFERENCE_LENGTH, force_and_tangent,
                              project_and_basis, trial_tension)
from verify import independent_acceleration, read_trace


def _scalar(value, name):
    array = np.asarray(value, dtype=float)
    if array.ndim != 0 or not np.isfinite(array):
        raise ValueError(f"{name} must be a finite scalar")
    return float(array)


def charge_and_jacobian(state, voltage):
    """Nonlinear drive charge [C] and analytic derivative in [qX,qY,vX,vY]."""
    state = np.asarray(state, dtype=float)
    if state.shape != (4,) or not np.all(np.isfinite(state)):
        raise ValueError("State must have finite shape (4,)")
    voltage = _scalar(voltage, "Voltage")
    chord = state[:2] + [-1., .5]
    length = np.linalg.norm(chord)
    if length <= 1e-12:
        raise ValueError("Collapsed drive member")
    return .5 * voltage - 2 * (length - REFERENCE_LENGTH), np.r_[-2 * chord / length, 0., 0.]


def advance(state, voltage, dt=.01, subdivisions=4):
    """RK4 physical state and variational transition using analytic tangents."""
    state = np.asarray(state, dtype=float)
    charge_and_jacobian(state, voltage)  # Validate before arithmetic.
    dt = _scalar(dt, "Time step")
    if dt <= 0 or not isinstance(subdivisions, int) or subdivisions < 1:
        raise ValueError("Positive time step and integer subdivisions required")
    value = np.r_[state, np.eye(4).ravel()]

    def rhs(y):
        q, v = y[:2], y[2:4]
        _, tangent, _ = force_and_tangent(q, voltage)
        jacobian = np.block([[np.zeros((2, 2)), np.eye(2)],
                             [-tangent / MASS, -DAMPING / MASS * np.eye(2)]])
        return np.r_[v, independent_acceleration(q, v, voltage),
                     (jacobian @ y[4:].reshape(4, 4)).ravel()]

    h = dt / subdivisions
    for _ in range(subdivisions):
        k1 = rhs(value)
        k2 = rhs(value + h * k1 / 2)
        k3 = rhs(value + h * k2 / 2)
        k4 = rhs(value + h * k3)
        value += h * (k1 + 2*k2 + 2*k3 + k4) / 6
    if not np.all(np.isfinite(value)):
        raise ValueError("Nonfinite propagated state")
    return value[:4], value[4:].reshape(4, 4)


class ChargeObserver:
    """Incremental 50 ms correction, using five already-applied 10 ms voltages.

    ``step`` receives charge at the new tick, voltage at that measurement, and
    applied voltages ordered over the *preceding* five mechanical intervals.
    No future voltage or mechanical state is accepted. Default covariance is a
    fixed calibration candidate for this deterministic benchmark, not a noise
    certificate. Joseph correction and symmetric PSD flooring protect roundoff.
    """
    def __init__(self, initial_charge, initial_voltage, *, measurement_variance=1e-10,
                 acceleration_variance=1e-5):
        charge = _scalar(initial_charge, "Charge")
        voltage = _scalar(initial_voltage, "Voltage")
        self.measurement_variance = _scalar(measurement_variance, "Measurement variance")
        self.acceleration_variance = _scalar(acceleration_variance, "Acceleration variance")
        if self.measurement_variance <= 0 or self.acceleration_variance < 0:
            raise ValueError("Positive measurement and nonnegative process variance required")
        length = REFERENCE_LENGTH + (.5 * voltage - charge) / 2
        if length <= 1.:
            raise ValueError("Charge incompatible with known qX=0 and positive apex height")
        self._state = np.array([0., np.sqrt(length**2 - 1.) - .5, 0., 0.])
        # Known launch coordinates/velocities; qY inherits first-charge error.
        _, h = charge_and_jacobian(self._state, voltage)
        self._covariance = np.diag([1e-14, self.measurement_variance / h[1]**2, 1e-14, 1e-14])
        self.time = 0.
        self.innovation = 0.

    @property
    def state(self):
        return self._state.copy()

    @property
    def covariance(self):
        return self._covariance.copy()

    def snapshot(self):
        """Return a detached JSON-compatible checkpoint for retriable providers."""
        return {
            'schema': 1,
            'state': self._state.tolist(),
            'covariance': self._covariance.tolist(),
            'measurement_variance': self.measurement_variance,
            'acceleration_variance': self.acceleration_variance,
            'time': self.time,
            'innovation': self.innovation,
        }

    @classmethod
    def from_snapshot(cls, snapshot):
        """Restore a checkpoint without consuming a measurement or advancing time."""
        fields = {'schema', 'state', 'covariance', 'measurement_variance',
                  'acceleration_variance', 'time', 'innovation'}
        if (not isinstance(snapshot, dict) or set(snapshot) != fields or
                type(snapshot['schema']) is not int or snapshot['schema'] != 1):
            raise ValueError('Unsupported observer snapshot schema or fields')
        state = np.asarray(snapshot['state'], dtype=float)
        covariance = np.asarray(snapshot['covariance'], dtype=float)
        charge_and_jacobian(state, 0.)
        force_and_tangent(state[:2], 0.)
        if (covariance.shape != (4, 4) or not np.all(np.isfinite(covariance)) or
                not np.allclose(covariance, covariance.T, atol=1e-14, rtol=0)):
            raise ValueError('Snapshot covariance must be finite symmetric shape (4,4)')
        if np.linalg.eigvalsh((covariance + covariance.T) / 2).min() < 0:
            raise ValueError('Snapshot covariance must be positive semidefinite')
        measurement = _scalar(snapshot['measurement_variance'], 'Measurement variance')
        acceleration = _scalar(snapshot['acceleration_variance'], 'Acceleration variance')
        time = _scalar(snapshot['time'], 'Snapshot time')
        innovation = _scalar(snapshot['innovation'], 'Innovation')
        if measurement <= 0 or acceleration < 0:
            raise ValueError('Invalid snapshot variance')
        if time < 0 or not np.isclose(time, round(time / .05) * .05, atol=1e-10, rtol=0):
            raise ValueError('Snapshot time must be a nonnegative 50 ms tick boundary')
        observer = cls.__new__(cls)
        observer._state, observer._covariance = state.copy(), covariance.copy()
        observer.measurement_variance, observer.acceleration_variance = measurement, acceleration
        observer.time, observer.innovation = time, innovation
        return observer

    def step(self, charge, voltage, applied_voltage):
        charge, voltage = _scalar(charge, "Charge"), _scalar(voltage, "Voltage")
        applied = np.asarray(applied_voltage, dtype=float)
        if applied.shape != (5,) or not np.all(np.isfinite(applied)):
            raise ValueError("Exactly five finite already-applied voltages required")
        # The last interval voltage also supplies the direct charge feedthrough.
        if voltage != applied[-1]:
            raise ValueError("Measurement voltage differs from last applied interval")
        measured_length = REFERENCE_LENGTH + (.5 * voltage - charge) / 2
        if measured_length <= 1e-12:
            raise ValueError("Charge implies a nonphysical drive length")
        state, covariance = self.state, self.covariance
        dt = .01
        process_map = np.r_[.5 * dt**2 * np.eye(2), dt * np.eye(2)]
        process = self.acceleration_variance * process_map @ process_map.T
        for applied_value in applied:
            state, transition = advance(state, applied_value)
            covariance = transition @ covariance @ transition.T + process
        predicted, h = charge_and_jacobian(state, voltage)
        innovation = charge - predicted
        gain = covariance @ h / (h @ covariance @ h + self.measurement_variance)
        state += gain * innovation
        residual = np.eye(4) - np.outer(gain, h)
        covariance = (residual @ covariance @ residual.T +
                      self.measurement_variance * np.outer(gain, gain))
        eigenvalues, eigenvectors = np.linalg.eigh((covariance + covariance.T) / 2)
        covariance = (eigenvectors * np.maximum(eigenvalues, 1e-18)) @ eigenvectors.T
        charge_and_jacobian(state, voltage)
        force_and_tangent(state[:2], voltage)
        self._state, self._covariance = state, covariance
        self.innovation = float(innovation)
        self.time += .05
        return self.state


def replay(charge, measurement_voltage, applied_voltage):
    """Replay tick charges using only preceding FE inputs; return tick posteriors.

    applied_voltage contains interval inputs (no initial boundary placeholder),
    exactly five intervals for each charge after the first.
    """
    charge, voltage, applied = [np.asarray(x, dtype=float) for x in
                               (charge, measurement_voltage, applied_voltage)]
    if (charge.ndim != 1 or not len(charge) or voltage.shape != charge.shape or
            applied.shape != (5 * (len(charge)-1),) or
            not all(np.all(np.isfinite(x)) for x in (charge, voltage, applied))):
        raise ValueError("Inconsistent finite tick charges and applied interval history")
    observer = ChargeObserver(charge[0], voltage[0])
    history = [observer.state]
    for index in range(1, len(charge)):
        history.append(observer.step(charge[index], voltage[index], applied[5*(index-1):5*index]))
    return np.array(history)


def _events(q):
    change = np.diff((trial_tension(q) > 0).astype(int))
    return [[int(i+1), int(change[i])] for i in np.flatnonzero(change)]


def diagnose(directory):
    """Truth is used only after replay, for calibration scoring and projection diagnosis."""
    directory = Path(directory).resolve()
    root = Path(__file__).resolve().parents[3]
    calibration = root / 'artifacts/coursework-cable-events-20261201/calibration'
    archive = root / 'artifacts/coursework-next-20261130/nonlinear-sensor'
    if not (directory.is_relative_to(calibration) or directory == archive):
        raise ValueError("Diagnosis is restricted to declared calibration or archived anchor")
    plant = json.loads((directory / 'mpc-export.json').read_text())
    trace, sensor = read_trace(directory / 'mpc.csv'), read_trace(directory / 'mpc-observer.csv')
    times = sensor['timeS']
    indices = np.rint(times / .01).astype(int)
    if not np.array_equal(indices, np.arange(len(times))*5):
        raise ValueError("Expected 50 ms sensor ticks from the launch boundary")
    np.testing.assert_allclose(times, trace['timeS'][indices], atol=1e-12, rtol=0)
    estimated = replay(sensor['chargeC'], trace['appliedV'][indices], trace['appliedV'][1:indices[-1]+1])
    basis, mass = project_and_basis(plant)
    true_q = np.column_stack([trace[k] for k in ('qX', 'qY')])
    true_v = np.column_stack([trace[k] for k in ('vX', 'vY')])
    projected = (true_q @ mass @ basis)[:, None] * basis
    one_mode = sensor['modalDisplacement'][:, None] * basis
    truth = np.c_[true_q[indices], true_v[indices]]
    return {
        'source': str(directory.relative_to(root)),
        'scope': 'calibration only; two-coordinate design observer candidate',
        'initialization': 'known qX=0 and vX=vY=0; qY from first charge, positive-height branch',
        'full_truth_events_fe_steps': _events(true_q),
        'true_projected_one_mode_events_fe_steps': _events(projected),
        'native_one_mode_posterior_events_tick_indices': _events(one_mode),
        'two_coordinate_posterior_events_tick_indices': _events(estimated[:, :2]),
        'true_events_tick_indices': _events(true_q[indices]),
        'true_projection_q_rms_m': float(np.sqrt(np.mean((projected-true_q)**2))),
        'native_posterior_vs_true_projection_q_rms_m': float(np.sqrt(np.mean((one_mode-projected[indices])**2))),
        'two_coordinate_q_rms_m': float(np.sqrt(np.mean((estimated[:, :2]-truth[:, :2])**2))),
        'two_coordinate_v_rms_m_per_s': float(np.sqrt(np.mean((estimated[:, 2:]-truth[:, 2:])**2))),
        'two_coordinate_q_peak_m': float(np.max(np.abs(estimated[:, :2]-truth[:, :2]))),
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    parser.add_argument('--output', type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    output = args.output.resolve()
    if not output.is_relative_to(root / 'artifacts/coursework-cable-events-20261201/observer'):
        raise ValueError('Output must remain inside the assigned observer artifacts directory')
    summary = diagnose(args.directory)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(json.dumps(summary, indent=2, allow_nan=False) + '\n')
    print(json.dumps(summary, indent=2, allow_nan=False))


if __name__ == '__main__':
    main()
