"""Live open/closed comparison for the preloaded fixed-elbow antenna, in SI."""

from __future__ import annotations

import argparse
from contextlib import nullcontext
import csv
from dataclasses import asdict, dataclass, field
import hashlib
import json
import math
from pathlib import Path
import shutil
import sys
from typing import Callable

import numpy as np
from scipy import linalg

from .antenna_dynamics import (ModalObserverFeedback, Newmark, StrainRateFeedback, VoltageRamp,
                               collocated_pairing, mass_normal_modes, project_dynamics)


TAIL_PERCENTAGE_RESOLUTION_M = 1e-12


@dataclass
class Excitation:
    kind: str = "impulse"
    impulse_ns: float = 0.01
    width_s: float = 0.004
    start_s: float = 0.02
    direction: tuple[float, float, float] = (0.0, 0.0, 1.0)
    file: str | None = None
    pulse_substeps: int = 1


@dataclass
class Damping:
    mass_coefficient_per_s: float = 0.2
    stiffness_coefficient_s: float = 0.0001


@dataclass
class Initial:
    displacement_m: float = 0.0
    velocity_m_per_s: float = 0.0


@dataclass
class Noise:
    mean_strain: float = 0.0
    std_strain: float = 1e-9
    seed: int = 123


@dataclass
class Controller:
    kind: str = "auto"
    gain_v_per_strain_rate: float = 10000.0
    band_low_hz: float = 0.0
    band_high_hz: float = 20.0
    voltage_min_v: float = -150.0
    voltage_max_v: float = 150.0
    driver_rise_time_s: float = 0.0005
    slew_v_per_s: float = 50000.0
    observer_modes: int = 12
    observer_noise_floor_strain: float = 1e-11
    observer_process_velocity_std: float = 0.001


@dataclass
class RunConfig:
    duration_s: float = 1.0
    fe_dt_s: float = 0.0005
    control_dt_s: float = 0.002
    method: str = "full"
    modal_modes: int = 40
    actuator_ids: tuple[int, ...] = (437,)
    sensor_ids: tuple[int, ...] = (437,)
    hammer_node_id: int | None = None
    observation_node_id: int | None = None
    observation_direction: tuple[float, float, float] = (0.0, 0.0, 1.0)
    bias_voltage_v: float = 0.0
    preload_scale: float = 1.0
    replacement: str = "axial_only"
    actuator: dict = field(default_factory=dict)
    damping: Damping = field(default_factory=Damping)
    excitation: Excitation = field(default_factory=Excitation)
    initial: Initial = field(default_factory=Initial)
    noise: Noise = field(default_factory=Noise)
    controller: Controller = field(default_factory=Controller)
    output_every_controls: int = 1

    @classmethod
    def from_dict(cls, values):
        if not isinstance(values, dict):
            raise ValueError("The time-domain configuration must be a JSON object")
        settings = dict(values)
        for name, setting_type in (("damping", Damping), ("excitation", Excitation),
                                   ("initial", Initial), ("noise", Noise), ("controller", Controller)):
            if name in settings:
                if not isinstance(settings[name], dict):
                    raise ValueError(f"{name} must be a JSON object")
                settings[name] = setting_type(**settings[name])
        return cls(**settings)

    def validate(self):
        for settings in (self, self.damping, self.excitation, self.initial, self.noise, self.controller):
            for name, value in vars(settings).items():
                if isinstance(value, float) and not math.isfinite(value):
                    raise ValueError(f"{name} must be finite")
        for name in ("duration_s", "fe_dt_s", "control_dt_s"):
            _number(getattr(self, name), name, positive=True)
        _number(self.bias_voltage_v, "bias_voltage_v")
        stride = _integer_ratio(self.control_dt_s, self.fe_dt_s, "control_dt_s / fe_dt_s")
        intervals = _integer_ratio(self.duration_s, self.control_dt_s, "duration_s / control_dt_s")
        if self.method not in ("full", "modal", "nonlinear"):
            raise ValueError("method must be full, modal or nonlinear")
        for name in ("actuator_ids", "sensor_ids"):
            channels = getattr(self, name)
            if not isinstance(channels, (tuple, list)) or not channels:
                raise ValueError(f"{name} requires a nonempty list of physical element IDs")
            for element_id in channels:
                _integer(element_id, name)
            if len(set(channels)) != len(channels):
                raise ValueError(f"{name} contains duplicate element IDs")
        if self.hammer_node_id is not None:
            _integer(self.hammer_node_id, "hammer_node_id")
        if self.observation_node_id is not None:
            _integer(self.observation_node_id, "observation_node_id")
        _direction(self.observation_direction)
        _number(self.preload_scale, "preload_scale", positive=True)
        if self.replacement not in ("axial_only", "axial_with_guide"):
            raise ValueError("replacement must be axial_only or axial_with_guide")
        if not isinstance(self.actuator, dict):
            raise ValueError("actuator must be a JSON object")
        _integer(self.modal_modes, "modal_modes")
        _integer(self.output_every_controls, "output_every_controls")
        _integer(self.noise.seed, "noise.seed", minimum=0)
        _number(self.noise.mean_strain, "noise.mean_strain")
        _number(self.noise.std_strain, "noise.std_strain", nonnegative=True)
        _number(self.initial.displacement_m, "initial.displacement_m")
        _number(self.initial.velocity_m_per_s, "initial.velocity_m_per_s")
        for name, value in vars(self.damping).items():
            _number(value, name, nonnegative=True)
        controller = self.controller
        if controller.kind not in ("auto", "collocated", "modal_observer"):
            raise ValueError("controller.kind must be auto, collocated or modal_observer")
        for name in ("gain_v_per_strain_rate", "band_low_hz"):
            _number(getattr(controller, name), name, nonnegative=True)
        for name in ("band_high_hz", "driver_rise_time_s", "slew_v_per_s", "observer_noise_floor_strain",
                     "observer_process_velocity_std"):
            _number(getattr(controller, name), name, positive=True)
        for name in ("voltage_min_v", "voltage_max_v"):
            _number(getattr(controller, name), name)
        if not controller.band_low_hz < controller.band_high_hz < 0.5 / self.control_dt_s:
            raise ValueError("Controller frequencies must increase and remain below the control Nyquist frequency")
        if not controller.voltage_min_v < controller.voltage_max_v:
            raise ValueError("voltage_min_v must be less than voltage_max_v")
        if not controller.voltage_min_v <= self.bias_voltage_v <= controller.voltage_max_v:
            raise ValueError("bias_voltage_v must lie within the absolute voltage limits")
        _integer(controller.observer_modes, "observer_modes")
        _direction(self.excitation.direction)
        if self.excitation.kind not in ("impulse", "csv", "callback", "none"):
            raise ValueError("excitation.kind must be impulse, csv, callback or none")
        if self.excitation.kind == "impulse":
            _integer(self.excitation.pulse_substeps, "excitation.pulse_substeps")
            _number(self.excitation.impulse_ns, "excitation.impulse_ns", nonnegative=True)
            _number(self.excitation.width_s, "excitation.width_s", positive=True)
            _number(self.excitation.start_s, "excitation.start_s", nonnegative=True)
            pulse_dt = self.fe_dt_s / self.excitation.pulse_substeps
            if self.excitation.impulse_ns and self.excitation.width_s < 4 * pulse_dt * (1 - 1e-12):
                raise ValueError("The half-sine impact pulse requires at least four FE steps")
            end_time = self.excitation.start_s + self.excitation.width_s
            if self.excitation.impulse_ns and _grid_position(end_time, self.duration_s) > 1:
                raise ValueError("The full impact pulse must lie inside the integration interval")
        if self.excitation.kind == "csv" and (not isinstance(self.excitation.file, str) or not self.excitation.file):
            raise ValueError("excitation.file is required for a CSV time history")
        return stride, intervals


def _number(value, name, *, positive=False, nonnegative=False):
    if type(value) not in (int, float) or not math.isfinite(value):
        raise ValueError(f"{name} must be a finite number")
    if positive and value <= 0:
        raise ValueError(f"{name} must be positive")
    if nonnegative and value < 0:
        raise ValueError(f"{name} must be nonnegative")


def _integer(value, name, minimum=1):
    if type(value) is not int or value < minimum:
        raise ValueError(f"{name} must be an integer of at least {minimum}")


def _integer_ratio(numerator, denominator, label):
    ratio = numerator / denominator
    rounded = round(ratio)
    if rounded < 1 or not math.isclose(ratio, rounded, rel_tol=0, abs_tol=1e-8):
        raise ValueError(f"{label} must be a positive integer")
    return rounded


def _direction(value):
    direction = np.asarray(value, dtype=float)
    if direction.shape != (3,) or not np.isfinite(direction).all():
        raise ValueError("excitation.direction requires three finite components")
    scale = np.max(np.abs(direction))
    if scale == 0:
        raise ValueError("excitation.direction requires a nonzero direction")
    scaled = direction / scale
    return scaled / np.linalg.norm(scaled)


def _csv_history(path, direction, dt, duration):
    with path.open(newline="", encoding="utf-8-sig") as stream:
        rows = csv.DictReader(stream)
        if rows.fieldnames == ["time_s", "force_n"]:
            columns = ["force_n"]
        elif rows.fieldnames == ["time_s", "fx_n", "fy_n", "fz_n"]:
            columns = ["fx_n", "fy_n", "fz_n"]
        else:
            raise ValueError("CSV headers must be time_s,force_n or time_s,fx_n,fy_n,fz_n")
        values = np.array([[float(row[key]) for key in ["time_s", *columns]] for row in rows])
    if len(values) < 2 or not np.isfinite(values).all():
        raise ValueError("CSV requires at least two rows of finite values")
    times = values[:, 0]
    if times[0] < 0 or np.any(np.diff(times) <= 0):
        raise ValueError("CSV times must be nonnegative and strictly increasing")
    forces = values[:, 1:] * direction if len(columns) == 1 else values[:, 1:]
    _validate_csv_resolution(times, forces, dt, duration)
    return lambda t: np.array([np.interp(t, times, component, left=0.0, right=0.0)
                               for component in forces.T])


def _absolute_linear_integral(left, right, width):
    left_size, right_size = np.abs(left), np.abs(right)
    total = left_size + right_size
    crossing = np.signbit(left) != np.signbit(right)
    split = np.divide(left_size**2 + right_size**2, total, out=np.zeros_like(total), where=total > 0)
    return 0.5 * width[:, None] * np.where(crossing, split, total)


def _validate_csv_resolution(times, forces, dt, duration):
    # Compare the file against its FE nodal interpolant on every subinterval
    # split by the physical and numerical force knots, keeping both signs.
    first = max(0, math.floor(times[0] / dt) - 1)
    last = min(round(duration / dt), math.ceil(times[-1] / dt) + 1)
    if first >= last:
        return
    grid = np.arange(first, last + 1) * dt
    knots = np.unique(np.r_[grid, times[(times > grid[0]) & (times < grid[-1])]])
    left, right = knots[:-1], knots[1:]
    midpoint = 0.5 * (left + right)
    supported = ((midpoint >= times[0]) & (midpoint <= times[-1]))[:, None]
    raw_left = np.column_stack([np.interp(left, times, component) for component in forces.T]) * supported
    raw_right = np.column_stack([np.interp(right, times, component) for component in forces.T]) * supported
    sampled = np.column_stack([np.interp(grid, times, component, left=0, right=0) for component in forces.T])
    reconstructed = np.column_stack([np.interp(knots, grid, component) for component in sampled.T])
    area = _absolute_linear_integral(raw_left, raw_right, right - left).sum()
    error = _absolute_linear_integral(raw_left - reconstructed[:-1], raw_right - reconstructed[1:],
                                      right - left).sum()
    if error > 0.05 * area + 1e-15:
        relative = f" ({100 * error / area:.1f}% absolute-impulse error)" if area > 0 else ""
        raise ValueError(f"CSV force is under-resolved on the FE grid{relative}. Reduce fe_dt_s.")


def force_history(excitation, directory, dt, duration, callback=None):
    """Build a load source called once per FE endpoint for both trajectories."""
    direction = _direction(excitation.direction)
    if excitation.kind == "callback":
        if callback is None:
            raise ValueError("callback excitation requires a Python force_callback(time_s) -> [fx, fy, fz]")
        return callback
    if excitation.kind == "csv":
        return _csv_history((directory / excitation.file).resolve(), direction, dt, duration)
    if excitation.kind == "none" or not excitation.impulse_ns:
        return lambda t: np.zeros(3)

    # The Newmark load is interpolated in time between FE endpoints. Normalize
    # that applied history so the impulse is unchanged when dt is refined or
    # the beginning and end of the pulse fall between FE endpoints.
    first = math.ceil(_grid_position(excitation.start_s, dt))
    last = math.floor(_grid_position(excitation.start_s + excitation.width_s, dt))
    relative_times = (np.arange(first, last + 1) * dt - excitation.start_s) / excitation.width_s
    discrete_area = dt * np.sin(np.pi * np.clip(relative_times, 0, 1)).sum()
    amplitude = direction * excitation.impulse_ns / discrete_area

    def pulse(time):
        fraction = (time - excitation.start_s) / excitation.width_s
        return np.sin(np.pi * fraction) * amplitude if 0 < fraction < 1 else np.zeros(3)

    return pulse


def _grid_position(time, step):
    ratio = time / step
    nearest = round(ratio)
    return nearest if abs(ratio - nearest) <= 4 * math.ulp(ratio) else ratio


def _integration_ticks(base_steps, subdivisions, first, stop):
    """Integer clock shared by fine impact steps, normal FE steps and feedback samples."""
    yield 0, 0
    for cell in range(base_steps):
        tick = cell * subdivisions
        if first <= cell < stop:
            for part in range(1, subdivisions + 1):
                yield tick + part, 1
        else:
            yield tick + subdivisions, subdivisions


def _evaluate_force(source, time):
    result = np.array(source(time), dtype=float, copy=True)
    if result.shape != (3,) or not np.isfinite(result).all():
        raise ValueError(f"The force source must return three finite forces at t={time:.9g} s")
    return result


class _ResponseMetrics:
    def __init__(self, channels):
        self.peak = np.zeros(2)
        self.integral = np.zeros(2)
        self.previous = np.zeros(2)
        self.tail_min = np.full(2, np.inf)
        self.tail_max = np.full(2, -np.inf)
        self.surface_peak = np.zeros(2)
        self.surface_final = np.zeros(2)
        self.surface_integral = np.zeros(2)
        self.strain_peak = np.zeros((channels, 2))
        self.strain_integral = np.zeros((channels, 2))
        self.previous_strain = np.zeros((channels, 2))

    def displacement(self, data, dt, *, in_tail):
        squares = np.square(data)
        self.integral += 0.5 * dt * (squares + self.previous)
        self.peak = np.maximum(self.peak, np.abs(data))
        self.previous = squares
        if in_tail:
            self.tail_min = np.minimum(self.tail_min, data)
            self.tail_max = np.maximum(self.tail_max, data)

    def tail_report(self, sample_count):
        opened = closed = reduction = None
        if sample_count >= 2:
            opened, closed = (self.tail_max - self.tail_min).tolist()
            # The percentage reporting floor leaves the measured displacement range intact.
            roundoff = 64 * np.finfo(float).eps * self.peak[0]
            if opened > max(TAIL_PERCENTAGE_RESOLUTION_M, roundoff):
                reduction = 100 * (1 - closed / opened)
        return {"open_peak_to_peak_m": opened, "closed_peak_to_peak_m": closed,
                "reduction_percent": reduction}

    def sampled(self, surface, strain, dt):
        self.surface_integral += 0.5 * dt * (np.square(surface) + np.square(self.surface_final))
        self.surface_final = np.asarray(surface)
        self.surface_peak = np.maximum(self.surface_peak, self.surface_final)
        squares = np.square(strain)
        self.strain_integral += 0.5 * dt * (squares + self.previous_strain)
        self.strain_peak = np.maximum(self.strain_peak, np.abs(strain))
        self.previous_strain = squares

    def report(self, case, duration):
        return {
            "peak_displacement_m": float(self.peak[case]),
            "rms_displacement_m": float(np.sqrt(self.integral[case] / duration)),
            "final_surface_rms_m": float(self.surface_final[case]),
            "peak_surface_rms_m": float(self.surface_peak[case]),
            "rms_surface_m": float(np.sqrt(self.surface_integral[case] / duration)),
            "rms_sensor_strain": np.sqrt(self.strain_integral[:, case] / duration).tolist(),
            "peak_sensor_strain": self.strain_peak[:, case].tolist(),
        }


class _TensionMonitor:
    def __init__(self, reference):
        self.reference = np.asarray(reference)
        self.minimum = np.full(2, np.inf)
        self.maximum_change = np.zeros(2)
        self.active_set_changed = np.zeros(2, dtype=bool)
        self.active_tolerance = max(1e-10, self.reference.max(initial=0) * 1e-10)
        self.active = self.reference > self.active_tolerance
        self.active_reference = self.reference[self.active]

    def observe(self, tensions):
        if self.reference.size == 0:
            return [None, None]
        minimum = []
        for case, tension in enumerate(tensions):
            tension = np.asarray(tension)
            if not np.isfinite(tension).all():
                raise ValueError("Cable tension recovery returned a non-finite value")
            minimum.append(float(np.min(tension)))
            self.active_set_changed[case] |= np.any((tension > self.active_tolerance) != self.active)
            if self.active_reference.size:
                change = np.abs(tension[self.active] / self.active_reference - 1)
                self.maximum_change[case] = max(self.maximum_change[case], float(np.max(change)))
        self.minimum = np.minimum(self.minimum, minimum)
        return minimum

    def report(self, method, dt):
        warnings = []
        if self.active_set_changed.any():
            warnings.append("Cable active set changed at an FE endpoint. Use nonlinear time integration for this load.")
        if np.any(self.maximum_change > 0.5):
            warnings.append("At least one cable tension changed by over 50% of its preloaded value.")
        if method == "nonlinear" and self.active_set_changed.any():
            warnings[0] = "The nonlinear cable active set changed at an FE endpoint."
        return {
            "valid_linearization": not bool(warnings),
            "warnings": warnings,
            "tension_check_interval_s": dt,
            "reference_min_tension_n": float(np.min(self.reference)) if self.reference.size else None,
            "min_tension_n": [float(v) if np.isfinite(v) else None for v in self.minimum],
            "maximum_relative_tension_change": self.maximum_change.tolist(),
            "cable_active_set_changed": self.active_set_changed.tolist(),
        }


def _projection(stiffness, mass, config, use_observer):
    plant_count = config.modal_modes if config.method == "modal" else 0
    observer_count = config.controller.observer_modes if use_observer else 0
    count = max(plant_count, observer_count)
    if count == 0:
        return None, None, None, None
    omega, modes = mass_normal_modes(stiffness, mass, count)
    return (omega[:plant_count] if plant_count else None,
            modes[:, :plant_count] if plant_count else None,
            omega[:observer_count] if observer_count else None,
            modes[:, :observer_count] if observer_count else None)


class _NodalHistory:
    """Write one little-endian float32 row of incremental translations per emitted sample."""

    def __init__(self, stream, translational_dofs):
        self.stream = stream
        self.fixed_nodes, self.fixed_axes = np.nonzero(translational_dofs < 0)
        # Convert (free DOF, case) offsets to (physical node, case, xyz) order.
        free_dofs = np.maximum(translational_dofs, 0)
        self.case_dofs = free_dofs[:, None, :] * 2 + np.arange(2)[None, :, None]
        self.row = np.zeros((len(translational_dofs), 2, 3), dtype="<f4")
        self.data = memoryview(self.row).cast("B")

    def append(self, displacement, time):
        with np.errstate(over="ignore", invalid="ignore"):
            self.row[:] = displacement.ravel()[self.case_dofs]
        self.row[self.fixed_nodes, :, self.fixed_axes] = 0.
        if not np.isfinite(self.row).all():
            raise ValueError(f"Nodal displacement is nonfinite or exceeds float32 range at t={time:.9g} s")
        try:
            if self.stream.write(self.data) != len(self.data):
                raise OSError("incomplete row")
            self.stream.flush()
        except OSError as exc:
            raise OSError(f"Could not write nodal history at t={time:.9g} s: {exc}") from exc


def run_analysis(assembly, config: RunConfig, emit: Callable[[dict], None], *,
                 config_directory: Path = Path("."), force_callback=None, nodal_history=None):
    """Advance independent responses and optionally write nodal rows to a binary stream."""
    stride, intervals = config.validate()
    history = _NodalHistory(nodal_history, assembly.translational_dofs) if nodal_history is not None else None
    base_dt = config.fe_dt_s
    base_steps = stride * intervals
    hammer = config.excitation
    subdivisions = hammer.pulse_substeps if hammer.kind == "impulse" and hammer.impulse_ns else 1
    tick_dt = base_dt / subdivisions
    first, stop = 0, 0
    if subdivisions > 1:
        first = max(0, math.floor(_grid_position(hammer.start_s, base_dt)))
        stop = min(base_steps, math.ceil(_grid_position(hammer.start_s + hammer.width_s, base_dt)))
    control_ticks = stride * subdivisions
    end_tick = base_steps * subdivisions
    source = force_history(hammer, config_directory, tick_dt, config.duration_s, force_callback)
    control_dt = config.control_dt_s
    damping = (config.damping.mass_coefficient_per_s, config.damping.stiffness_coefficient_s)
    coupling = assembly.B
    sensing = assembly.H
    force_basis = assembly.force_basis
    pair = collocated_pairing(coupling, sensing)
    if config.controller.kind == "collocated" and pair is None:
        raise ValueError("Selected sensors are noncollocated. Select auto or modal_observer.")
    use_observer = config.controller.kind == "modal_observer" or pair is None
    emit({"type": "progress", "stage": "prepare", "fraction": 0.20,
          "message": "Preparing time integration and strain feedback"})
    omega, modes, observer_omega, observer_modes = _projection(assembly.K, assembly.M, config, use_observer)
    if use_observer:
        policy = ModalObserverFeedback(config.controller, control_dt, config.noise.std_strain,
                                       damping, observer_omega, observer_modes, coupling, sensing)
        controller_info = {"kind": "modal_observer", "frequencies_hz": policy.frequencies_hz,
                           "model_feedback_spectral_radius": policy.feedback_radius}
    else:
        policy = StrainRateFeedback(config.controller, control_dt, pair)
        controller_info = {"kind": "collocated",
                           "paired_sensor_ids": [int(assembly.sensor_ids[i]) for i in pair[0]],
                           "strain_polarity": pair[1].tolist()}

    profile = force_basis @ _direction(config.excitation.direction)
    profile_norm = float(profile @ profile)
    if config.initial.displacement_m or config.initial.velocity_m_per_s:
        if profile_norm <= 0:
            raise ValueError("The initial field direction is restrained at the selected force location")
        profile /= profile_norm
    else:
        profile[:] = 0.0

    observation = assembly.observation
    if modes is not None:
        profile = modes.T @ (assembly.M @ profile)
        force_basis = modes.T @ force_basis
        observation = observation @ modes
        coupling = modes.T @ coupling
        # Preserve the amplitude at the load point after projection.
        if config.initial.displacement_m or config.initial.velocity_m_per_s:
            projected_amplitude = (force_basis @ _direction(config.excitation.direction)) @ profile
            if abs(projected_amplitude) < 1e-12:
                raise ValueError("The selected modes cannot represent the specified initial field")
            profile /= projected_amplitude
    stiffness, mass, damping_matrix = project_dynamics(assembly.K, assembly.M, omega, modes, *damping)
    restoring = assembly.restoring_force_and_tangent if config.method == "nonlinear" else None
    restoring_force = getattr(assembly, "restoring_force", None) if restoring is not None else None
    integrator = Newmark(stiffness, mass, damping_matrix, base_dt, restoring, restoring_force=restoring_force)
    integrators = {subdivisions: integrator}
    if subdivisions > 1:
        integrators[1] = Newmark(stiffness, mass, damping_matrix, tick_dt, restoring,
                                 restoring_force=restoring_force)

    driver = VoltageRamp(config.controller, config.bias_voltage_v, len(assembly.actuator_ids))
    incremental_voltage = np.zeros((len(assembly.actuator_ids), 2))
    voltage_average = driver.voltage.copy()
    voltage_rate = incremental_voltage.copy()
    previous_force = _evaluate_force(source, 0.0)
    initial_force = force_basis @ previous_force
    displacement = np.repeat((profile * config.initial.displacement_m)[:, None], 2, axis=1)
    velocity = np.repeat((profile * config.initial.velocity_m_per_s)[:, None], 2, axis=1)
    state = integrator.start(displacement, velocity, np.column_stack((initial_force, initial_force)),
                             incremental_voltage)
    response = _ResponseMetrics(sensing.shape[0])
    tension_monitor = _TensionMonitor(assembly.cable_reference_tension)
    rng = np.random.default_rng(config.noise.seed)
    impulse = np.zeros(3)
    impulse_since_output = np.zeros(3)
    last_output_tick = 0
    peak_force = np.linalg.norm(previous_force)
    peak_voltage = np.full(len(assembly.actuator_ids), abs(config.bias_voltage_v), dtype=float)
    peak_current = np.zeros_like(peak_voltage)
    interval_peak_current = np.zeros_like(incremental_voltage)
    previous_motion_charge = np.zeros_like(incremental_voltage)
    previous_power = np.zeros_like(peak_voltage)
    mechanical_work = np.zeros_like(peak_voltage)
    saturation_count = 0
    slew_count = 0
    progress_stride = max(1, intervals // 40)
    total_steps = base_steps + (stop - first) * (subdivisions - 1)
    tail_start_tick = end_tick - end_tick // 4
    tail_first_time = None
    tail_sample_count = 0

    emit({"type": "progress", "stage": "integrate", "fraction": 0.25,
          "message": "Advancing open and closed responses"})
    for tick, step_ticks in _integration_ticks(base_steps, subdivisions, first, stop):
        time = tick * tick_dt
        dt = step_ticks * tick_dt
        force_xyz = previous_force
        if tick:
            force_xyz = _evaluate_force(source, time)
            impulse_step = (previous_force + force_xyz) * (0.5 * dt)
            impulse += impulse_step
            impulse_since_output += impulse_step
            peak_force = max(peak_force, np.linalg.norm(force_xyz))
            previous_force = force_xyz
            voltage, rate, mean, slew_limited = driver.step(dt)
            incremental_voltage[:, 1] = voltage
            voltage_rate[:, 1] = rate
            voltage_average += mean * (step_ticks / control_ticks)
            slew_count += int(slew_limited)
            structural_force = force_basis @ force_xyz
            force = np.column_stack((structural_force, structural_force))
            if restoring is None:
                force[:, 1] += coupling @ incremental_voltage[:, 1]
            try:
                state = integrators[step_ticks].step(state, force, incremental_voltage)
            except ValueError as exc:
                raise ValueError(f"{exc} (t={time:.9g} s)") from exc

        q, v, _ = state
        point_displacement = observation @ q
        if not np.isfinite(point_displacement).all():
            raise ValueError(f"The displacement diverged at t={time:.9g} s")
        in_tail = tick >= tail_start_tick
        if in_tail:
            if tail_first_time is None:
                tail_first_time = time
            tail_sample_count += 1
        response.displacement(point_displacement, dt, in_tail=in_tail)
        physical_q = q if modes is None else modes @ q
        tension = tension_monitor.observe([assembly.cable_tension(q_case) for q_case in physical_q.T])
        capacitive_current = assembly.capacitance[:, None] * voltage_rate
        if restoring is None:
            motion_current = coupling.T @ v
            motion_charge = coupling.T @ q
        else:
            rate_zero = np.zeros_like(voltage_rate[:, 0])
            motion_current = np.column_stack([
                assembly.current(q[:, case], v[:, case], rate_zero) for case in range(2)
            ])
            motion_charge = np.column_stack([
                assembly.charge(q_case, rate_zero) for q_case in q.T
            ])
        current = capacitive_current + ((motion_charge - previous_motion_charge) / dt
                                        if tick else motion_current)
        previous_motion_charge = motion_charge
        power = incremental_voltage[:, 1] * motion_current[:, 1]
        if tick:
            mechanical_work += 0.5 * dt * (power + previous_power)
        previous_power = power
        absolute_voltage = incremental_voltage + config.bias_voltage_v
        peak_current = np.maximum(peak_current, np.abs(current[:, 1]))
        interval_peak_current = np.maximum(interval_peak_current, np.abs(current))
        peak_voltage = np.maximum(peak_voltage, np.abs(absolute_voltage[:, 1]))
        if tick % control_ticks:
            continue

        interval = tick // control_ticks
        if not np.isfinite(physical_q).all() or not np.isfinite(current).all():
            raise ValueError(f"The structural or electrical response diverged at t={time:.9g} s")
        clean_strain = (sensing @ physical_q if restoring is None else np.column_stack([
            assembly.sensor_strain(q_case) for q_case in physical_q.T
        ]))
        noise = rng.normal(config.noise.mean_strain, config.noise.std_strain, sensing.shape[0])
        measurement = clean_strain[:, 1] + noise
        surface = [float(assembly.surface_error(q_case)) for q_case in physical_q.T]
        response.sampled(surface, clean_strain, control_dt if tick else 0.0)
        if interval % config.output_every_controls == 0 or tick == end_tick:
            span = (tick - last_output_tick) * tick_dt
            mean_force = impulse_since_output / span if span else force_xyz
            if history is not None:
                history.append(physical_q, time)
            emit({
                "type": "sample", "time_s": time, "force_n": force_xyz.tolist(),
                "interval_mean_force_n": mean_force.tolist(),
                "open_displacement_m": float(point_displacement[0]),
                "closed_displacement_m": float(point_displacement[1]),
                "open_surface_rms_m": surface[0], "closed_surface_rms_m": surface[1],
                "voltage_v": absolute_voltage[:, 1].tolist(), "current_a": current[:, 1].tolist(),
                "open_voltage_v": absolute_voltage[:, 0].tolist(), "open_current_a": current[:, 0].tolist(),
                "interval_peak_current_a": interval_peak_current[:, 1].tolist(),
                "open_interval_peak_current_a": interval_peak_current[:, 0].tolist(),
                "sensor_strain": measurement.tolist(), "sensor_noise_strain": noise.tolist(),
                "open_sensor_strain": clean_strain[:, 0].tolist(),
                "closed_sensor_strain": clean_strain[:, 1].tolist(),
                "open_min_tension_n": tension[0], "closed_min_tension_n": tension[1],
            })
            last_output_tick = tick
            impulse_since_output.fill(0.0)
        interval_peak_current.fill(0.0)
        if tick < end_tick:
            # Feedback receives only the measured strain and the known average of the
            # voltage actually applied over the previous control interval.
            requested_voltage = policy.update(measurement, voltage_average)
            if not np.isfinite(requested_voltage).all():
                raise ValueError(f"The strain feedback command diverged at t={time:.9g} s")
            saturation_count += int(driver.command(requested_voltage))
            voltage_average.fill(0.0)
        if interval and (interval % progress_stride == 0 or interval == intervals):
            emit({"type": "progress", "stage": "integrate", "fraction": 0.25 + 0.75 * interval / intervals,
                  "message": f"Integrated t={time:.4g} s of {config.duration_s:g} s"})

    max_step_dt = tick_dt if stop - first == base_steps else base_dt
    diagnostics = tension_monitor.report(config.method, max_step_dt)
    if config.method == "modal":
        diagnostics["warnings"].append("The structural plant used a truncated equilibrium modal basis.")
        diagnostics["highest_retained_frequency_hz"] = float(omega[-1] / (2 * np.pi))
    if config.controller.driver_rise_time_s < max_step_dt * (1 - 1e-12):
        diagnostics["warnings"].append(
            "The voltage driver rise time is shorter than the FE step. Refine fe_dt_s to resolve peak current.")
    observation_node = getattr(assembly, "summary", {}).get(
        "observation_node_id", config.observation_node_id or config.hammer_node_id)
    return {
        "type": "summary", "protocol_version": 1,
        "method": config.method, "integrator": "Newmark average acceleration",
        "controller": controller_info, "config": asdict(config),
        "actuator_ids": list(map(int, assembly.actuator_ids)), "sensor_ids": list(map(int, assembly.sensor_ids)),
        "open": response.report(0, config.duration_s), "closed": response.report(1, config.duration_s),
        "tail_displacement": {
            "observation_node_id": observation_node,
            "start_time_s": tail_first_time, "end_time_s": end_tick * tick_dt,
            "sample_count": tail_sample_count, **response.tail_report(tail_sample_count),
        },
        "force_impulse_ns": impulse.tolist(), "peak_force_n": float(peak_force),
        "force_impulse_integration": "trapezoidal at FE endpoints",
        "peak_voltage_v": peak_voltage.tolist(), "peak_current_a": peak_current.tolist(),
        "actuator_incremental_mechanical_work_j": mechanical_work.tolist(),
        "voltage_saturated_samples": saturation_count, "slew_limited_fe_steps": slew_count,
        "structural_dofs": int(assembly.K.shape[0]), "integrated_dofs": int(stiffness.shape[0]),
        "fe_steps": total_steps, "fe_step_range_s": [tick_dt, max_step_dt],
        "control_intervals": intervals, "diagnostics": diagnostics,
        "surface_rms_reference": "preloaded equilibrium, area weighted without rigid translation and rotation",
        "measurement_reference": "incremental strain relative to the biased preloaded equilibrium",
        "sampled_metrics_interval_s": control_dt,
        "current_model": ("C*dV/dt + axial charge from the current rod chord rate"
                          if restoring else "equilibrium tangent C*dV/dt + B^T*velocity"),
        "current_sampling": "average over the preceding FE step, instantaneous at t=0",
        "peak_current_definition": "maximum absolute interval-average current across FE steps and t=0",
    }


def _emit_json(row):
    print(json.dumps(row, separators=(",", ":"), allow_nan=False), flush=True)


def _write_receipt(path, report):
    from tempfile import NamedTemporaryFile

    path.parent.mkdir(parents=True, exist_ok=True)
    stream = NamedTemporaryFile("w", encoding="utf-8", dir=path.parent, delete=False)
    temporary = Path(stream.name)
    try:
        with stream:
            json.dump(report, stream, indent=2, allow_nan=False)
            stream.write("\n")
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def _model_digest(path):
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--model", type=Path, help="Antenna mechanics snapshot (JSON) or model archive (NPZ), in SI units")
    parser.add_argument("--config", type=Path, help="Optional time-domain settings JSON. See --print-default-config.")
    parser.add_argument("--receipt", type=Path, help="Write the completed summary as a JSON file")
    parser.add_argument(
        "--nodal-history", type=Path,
        help="Write a new binary file with little-endian float32 translations in metres (node, case, xyz) per sample",
    )
    parser.add_argument("--print-default-config", action="store_true", help="Print the default configuration and exit")
    args = parser.parse_args(argv)
    if args.print_default_config:
        print(json.dumps(asdict(RunConfig()), indent=2))
        return 0
    if args.model is None:
        parser.error("--model is required for a simulation")

    try:
        from time import perf_counter
        import scipy
        from .antenna_mechanics import assemble

        started = perf_counter()
        config_values = json.loads(args.config.read_text(encoding="utf-8-sig")) if args.config else {}
        config = RunConfig.from_dict(config_values)
        _, intervals = config.validate()
        if args.nodal_history is not None and args.receipt is not None:
            if args.nodal_history.resolve() == args.receipt.resolve():
                raise ValueError("The nodal history and receipt require distinct paths")
        directory = args.config.resolve().parent if args.config else Path.cwd()
        model_path = args.model.resolve()
        model_digest = _model_digest(model_path)
        mechanics_settings = {
            "actuator_ids": config.actuator_ids, "sensor_ids": config.sensor_ids,
            "bias_voltage_v": config.bias_voltage_v, "preload_scale": config.preload_scale,
            "replacement": config.replacement, "actuator": config.actuator,
            "force_direction": config.excitation.direction, "observation_direction": config.observation_direction,
        }
        for name in ("hammer_node_id", "observation_node_id"):
            value = getattr(config, name)
            if value is not None:
                mechanics_settings[name] = value

        def preparation(stage, fraction, message):
            _emit_json({"type": "progress", "stage": "prepare", "detail_stage": stage,
                        "fraction": 0.18 * min(max(float(fraction), 0.0), 1.0), "message": message})

        _emit_json({"type": "progress", "stage": "prepare", "fraction": 0.0,
                    "message": "Assembling the fixed-elbow preloaded antenna"})
        assembly = assemble(model_path, mechanics_settings, preparation)
        if args.nodal_history is not None:
            every = config.output_every_controls
            sample_count = 1 + (intervals + every - 1) // every
            byte_count = sample_count * len(assembly.translational_dofs) * 2 * 3 * np.dtype("<f4").itemsize
            available = shutil.disk_usage(args.nodal_history.parent).free
            if byte_count > available:
                raise OSError(f"Nodal history requires {byte_count} bytes but only {available} are available")
        with (args.nodal_history.open("xb") if args.nodal_history is not None else nullcontext()) as history:
            report = run_analysis(assembly, config, _emit_json, config_directory=directory, nodal_history=history)
        report["equilibrium"] = assembly.summary
        report["model_sha256"] = model_digest
        report["elapsed_wall_s"] = perf_counter() - started
        report["environment"] = {"python": sys.version.split()[0], "numpy": np.__version__,
                                 "scipy": scipy.__version__}
        if args.receipt:
            _write_receipt(args.receipt, report)
        _emit_json(report)
        return 0
    except (ArithmeticError, ImportError, KeyError, OSError, RuntimeError, TypeError, ValueError) as exc:
        message = str(exc) or type(exc).__name__
        _emit_json({"type": "error", "message": message})
        print(message, file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
