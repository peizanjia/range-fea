"""Time integrators and sampled strain feedback for the fixed-elbow antenna."""

from __future__ import annotations

import numpy as np
from scipy import linalg, sparse
from scipy.sparse.linalg import eigsh, splu


def mass_normal_modes(stiffness, mass, count):
    """Return the lowest positive frequencies and M-orthonormal modes."""
    n = stiffness.shape[0]
    if n <= count + 1:
        values, vectors = linalg.eigh(stiffness.toarray(), mass.toarray())
        values, vectors = values[:count], vectors[:, :count]
    else:
        # A deterministic starting vector makes the mode selection repeatable.
        start = np.random.default_rng(14587).normal(size=n)
        values, vectors = eigsh(stiffness, k=count, M=mass, sigma=0.0, which="LM", v0=start)
        order = np.argsort(values)
        values, vectors = values[order], vectors[:, order]
    if values.size == 0 or not np.isfinite(values).all() or np.any(values <= 0):
        raise ValueError("The equilibrium has no positive-definite modal linearization")
    return np.sqrt(values), vectors


class Newmark:
    """Average-acceleration Newmark with two independent right-hand sides."""

    def __init__(self, stiffness, mass, damping, dt, restoring=None, *, restoring_force=None):
        self.stiffness = stiffness
        self.mass = mass
        self.damping = damping
        self.half_dt = dt / 2
        self.beta_dt2 = dt * dt / 4
        self.restoring = restoring
        self.restoring_force = restoring_force
        self.inertia = mass + self.half_dt * damping
        effective = self.inertia + self.beta_dt2 * stiffness
        self._reference_solve = None
        self._case_solvers = {}
        if restoring is None:
            self.solve_effective = splu(effective.tocsc()).solve
        elif restoring_force is not None:
            try:
                self._reference_solve = splu(effective.tocsc(), permc_spec="MMD_AT_PLUS_A").solve
            except RuntimeError:
                # The current tangent may still be usable if the reference is singular.
                pass

    def start(self, displacement, velocity, force, incremental_voltage=None):
        internal = self.stiffness @ displacement
        if self.restoring is not None:
            internal = np.column_stack([
                self.restoring(q, incremental_voltage[:, case])[0]
                for case, q in enumerate(displacement.T)
            ])
        acceleration = splu(self.mass.tocsc()).solve(force - internal - self.damping @ velocity)
        return displacement, velocity, acceleration

    def step(self, state, force, incremental_voltage=None):
        displacement, velocity, acceleration = state
        q_predict = displacement + self.half_dt * 2 * velocity + self.beta_dt2 * acceleration
        v_predict = velocity + self.half_dt * acceleration
        rhs = force - self.damping @ v_predict
        if self.restoring is None:
            next_acceleration = self.solve_effective(rhs - self.stiffness @ q_predict)
        else:
            next_acceleration = np.column_stack([
                self._nonlinear_step(q_predict[:, case], acceleration[:, case], rhs[:, case],
                                     incremental_voltage[:, case], case)
                for case in range(force.shape[1])
            ])
        return (q_predict + self.beta_dt2 * next_acceleration,
                v_predict + self.half_dt * next_acceleration, next_acceleration)

    def _modified_newton_step(self, q_predict, acceleration, rhs, incremental_voltage, tolerance, solve):
        previous_norm = np.inf
        for trial in range(9):
            try:
                internal = self.restoring_force(q_predict + self.beta_dt2 * acceleration,
                                                incremental_voltage)
            except (ValueError, FloatingPointError):
                return None
            residual = rhs - internal - self.inertia @ acceleration
            norm = np.linalg.norm(residual)
            if norm <= tolerance:
                return acceleration
            if trial == 8 or not norm < 0.8 * previous_norm:
                return None
            previous_norm = norm
            acceleration = acceleration + solve(residual)

    def _nonlinear_step(self, q_predict, acceleration, rhs, incremental_voltage, case):
        tolerance = 1e-7 + 1e-8 * np.linalg.norm(rhs)
        solve = self._case_solvers.get(case, self._reference_solve)
        if solve is not None:
            updated = self._modified_newton_step(q_predict, acceleration, rhs, incremental_voltage,
                                                 tolerance, solve)
            if updated is not None:
                return updated

        # When reuse fails, repeat exact Newton from the original acceleration guess.
        solve = None
        for _ in range(16):
            internal, tangent = self.restoring(q_predict + self.beta_dt2 * acceleration,
                                               incremental_voltage)
            residual = rhs - internal - self.inertia @ acceleration
            if np.linalg.norm(residual) <= tolerance:
                if self.restoring_force is not None and solve is not None:
                    self._case_solvers[case] = solve
                return acceleration
            matrix = self.inertia + self.beta_dt2 * tangent
            solve = splu(matrix.tocsc(), permc_spec="MMD_AT_PLUS_A").solve
            acceleration = acceleration + solve(residual)
        raise ValueError("Nonlinear cable equilibrium did not converge at this step. Reduce fe_dt_s.")


def project_dynamics(stiffness, mass, omega, modes, mass_damping, stiffness_damping):
    if modes is None:
        return stiffness, mass, mass_damping * mass + stiffness_damping * stiffness
    frequency_squared = omega**2
    return (sparse.diags(frequency_squared, format="csr"),
            sparse.eye(len(omega), format="csr"),
            sparse.diags(mass_damping + stiffness_damping * frequency_squared, format="csr"))


def collocated_pairing(coupling, sensing):
    """Find sensor gradients proportional to the actuator work gradients."""
    actuator_norm = np.linalg.norm(coupling, axis=0)
    sensor_norm = np.linalg.norm(sensing, axis=1)
    if np.any(actuator_norm == 0) or np.any(sensor_norm == 0):
        raise ValueError("A selected actuator or sensor has zero effective coupling")
    correlation = (coupling.T @ sensing.T) / actuator_norm[:, None] / sensor_norm[None, :]
    sensors = np.argmax(np.abs(correlation), axis=1)
    matches = correlation[np.arange(len(sensors)), sensors]
    if np.any(np.abs(matches) < 1 - 1e-10):
        return None
    return sensors, np.sign(matches)


class VoltageRamp:
    """Track each limited target through a continuous constant-slope ramp."""

    def __init__(self, settings, bias, channels):
        self.voltage = np.zeros(channels)
        self.target = self.voltage.copy()
        self.slope = self.voltage.copy()
        self.slew_limited = np.zeros(channels, dtype=bool)
        self.low = settings.voltage_min_v - bias
        self.high = settings.voltage_max_v - bias
        self.rise_time = settings.driver_rise_time_s
        self.slew = settings.slew_v_per_s

    def command(self, requested):
        target = np.clip(requested, self.low, self.high)
        changed = self.target != target
        desired_slope = (target - self.voltage) / self.rise_time
        new_slope = np.clip(desired_slope, -self.slew, self.slew)
        self.slope = np.where(changed, new_slope, self.slope)
        self.slew_limited = np.where(changed, desired_slope != new_slope, self.slew_limited)
        self.target = target
        return bool(np.any(target != requested))

    def step(self, dt):
        previous = self.voltage
        remaining = self.target - previous
        attempted = self.slope * dt
        reached = np.abs(remaining) <= np.abs(attempted)
        self.voltage = np.where(reached, self.target, previous + attempted)
        moving = self.voltage - previous
        # A ramp that reaches the target in this interval stays there for its remainder.
        moving_duration = np.divide(moving, self.slope, out=np.zeros_like(moving), where=self.slope != 0)
        mean = self.voltage - moving * np.clip(moving_duration / dt, 0.0, 1.0) / 2
        limited = bool(np.any(self.slew_limited & (moving != 0)))
        return self.voltage, moving / dt, mean, limited


class StrainRateFeedback:
    """Causal band-limited differentiation of measured, collocated strain."""

    def __init__(self, settings, dt, pairing):
        self.gain = settings.gain_v_per_strain_rate
        self.dt = dt
        self.pairing = pairing
        self.low_alpha = -np.expm1(-2 * np.pi * settings.band_low_hz * dt)
        self.high_alpha = -np.expm1(-2 * np.pi * settings.band_high_hz * dt)
        self.last_measurement = None
        self.smoothed_rate = 0.0
        self.slow_rate = 0.0

    def update(self, measurement, applied_voltage):
        if self.last_measurement is not None:
            rate = (measurement - self.last_measurement) / self.dt
            self.smoothed_rate += self.high_alpha * (rate - self.smoothed_rate)
            self.slow_rate += self.low_alpha * (self.smoothed_rate - self.slow_rate)
        else:
            self.smoothed_rate = np.zeros_like(measurement)
            self.slow_rate = np.zeros_like(measurement)
        self.last_measurement = measurement.copy()
        channels, signs = self.pairing
        return -self.gain * signs * (self.smoothed_rate - self.slow_rate)[channels]


class ModalObserverFeedback:
    """Steady-state discrete Kalman observer and velocity feedback in a modal band."""

    def __init__(self, settings, dt, noise_std, damping, omega, modes, coupling, sensing):
        frequencies = omega / (2 * np.pi)
        in_band = (frequencies >= settings.band_low_hz) & (frequencies <= settings.band_high_hz)
        omega = omega[in_band]
        modes = modes[:, in_band]
        b_modal = modes.T @ coupling
        h_modal = sensing @ modes
        # Exclude modes with no projected actuator or strain authority. Record the retained modes.
        observable = np.linalg.norm(h_modal, axis=0)
        controllable = np.linalg.norm(b_modal, axis=1)
        keep = ((observable > 1e-10 * np.linalg.norm(sensing))
                & (controllable > 1e-10 * np.linalg.norm(coupling)))
        if not keep.any():
            raise ValueError("The selected observer band has no sensor-observable and actuator-controllable modes")
        omega = omega[keep]
        count = len(omega)
        b_modal = b_modal[keep, :]
        h_modal = h_modal[:, keep]
        self.frequencies_hz = (omega / (2 * np.pi)).tolist()
        # A mode's states are (omega * modal displacement, modal velocity).
        oscillator = np.diag(omega)
        a = np.block([[np.zeros((count, count)), oscillator],
                      [-oscillator, -np.diag(damping[0] + damping[1] * omega**2)]])
        b = np.vstack((np.zeros_like(b_modal), b_modal))
        actuators = coupling.shape[1]
        augmented = np.zeros((2 * count + actuators, 2 * count + actuators))
        augmented[:2 * count, :2 * count] = a
        augmented[:2 * count, 2 * count:] = b
        discrete = linalg.expm(dt * augmented)
        self.a = discrete[:2 * count, :2 * count]
        self.b = discrete[:2 * count, 2 * count:]
        self.h = np.hstack((h_modal / omega, np.zeros_like(h_modal)))
        # Row scaling avoids losing the strain covariance in the Riccati solve.
        noise_std = max(noise_std, settings.observer_noise_floor_strain)
        self.measurement_scale = np.maximum(np.linalg.norm(self.h, axis=1), noise_std)
        self.h /= self.measurement_scale[:, None]
        q = np.eye(2 * count) * settings.observer_process_velocity_std**2
        r = np.diag((noise_std / self.measurement_scale)**2)
        try:
            prior = linalg.solve_discrete_are(self.a.T, self.h.T, q, r)
            innovation = self.h @ prior @ self.h.T + r
            self.observer_gain = linalg.solve(innovation, self.h @ prior, assume_a="pos").T
        except linalg.LinAlgError as exc:
            raise ValueError("The strain channels do not define a numerically stable observer in this band") from exc
        strain_scale = np.median(np.linalg.norm(sensing, axis=1))
        rates = b_modal.T * strain_scale / np.linalg.norm(coupling, axis=0)[:, None]
        self.feedback = settings.gain_v_per_strain_rate * np.hstack((np.zeros_like(rates), rates))
        self.feedback_radius = float(np.max(np.abs(linalg.eigvals(self.a - self.b @ self.feedback))))
        if self.feedback_radius >= 1:
            raise ValueError("The reduced sampled feedback is unstable. Reduce gain or control_dt_s.")
        self.state = np.zeros(2 * count)

    def update(self, measurement, applied_voltage):
        prediction = self.a @ self.state + self.b @ applied_voltage
        innovation = measurement / self.measurement_scale - self.h @ prediction
        self.state = prediction + self.observer_gain @ innovation
        return -self.feedback @ self.state
