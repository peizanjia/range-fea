"""Focused time-domain regressions for antenna feedback and force input."""

from io import BytesIO
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import numpy as np
from scipy import sparse

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "python"))

from range_workflow.antenna_control import Controller, RunConfig, main, run_analysis
from range_workflow.antenna_dynamics import Newmark, VoltageRamp


class TwoModeAntenna:
    K = sparse.csr_matrix([[100.0, 0.5], [0.5, 900.0]])
    M = sparse.eye(2, format="csr")
    B = np.array([[-0.1], [0.0]])
    H = np.array([[0.04, 0.0]])
    force_basis = np.array([[0.0, 0.0, 1.0], [0.5, 0.0, 0.0]])
    observation = np.array([1.0, 0.0])
    capacitance = np.array([2e-6])
    actuator_ids = (77,)
    sensor_ids = (77,)
    cable_reference_tension = np.array([10.0, 12.0])
    translational_dofs = np.array([[-1, -1, -1], [1, -1, 0]])

    def surface_error(self, displacement):
        return float(np.linalg.norm(displacement) / np.sqrt(2))

    def cable_tension(self, displacement):
        return np.maximum(0, self.cable_reference_tension + displacement * 1000)

    def restoring_force_and_tangent(self, displacement, incremental_voltage):
        return self.K @ displacement - self.B @ incremental_voltage, self.K

    def current(self, displacement, velocity, voltage_rate):
        return self.capacitance * voltage_rate + self.B.T @ velocity

    def charge(self, displacement, incremental_voltage):
        return self.capacitance * incremental_voltage + self.B.T @ displacement

    def sensor_strain(self, displacement):
        return self.H @ displacement


def run(settings=None, assembly=None, **kwargs):
    values = {
        "duration_s": 1.0,
        "fe_dt_s": 0.001,
        "control_dt_s": 0.005,
        "noise": {"mean_strain": 2e-10, "std_strain": 1e-9, "seed": 891},
        "controller": {"gain_v_per_strain_rate": 1000},
    }
    values.update(settings or {})
    events = []
    results = run_analysis(assembly or TwoModeAntenna(), RunConfig.from_dict(values), events.append, **kwargs)
    samples = [event for event in events if event["type"] == "sample"]
    return results, samples


class AntennaControlTest(unittest.TestCase):
    def test_driver_ramp_has_grid_independent_fixed_rate_and_can_retarget(self):
        settings = Controller(driver_rise_time_s=0.002, slew_v_per_s=500)
        coarse = VoltageRamp(settings, 0, 1)
        fine = VoltageRamp(settings, 0, 1)
        for drive in (coarse, fine):
            drive.command(np.array([0.5]))
        voltage, rate, mean, limited = coarse.step(0.001)
        np.testing.assert_allclose([voltage, rate, mean], [[0.25], [250.0], [0.125]])
        self.assertFalse(limited)
        _, fine_rate, first_mean, _ = fine.step(0.0005)
        fine.command(np.array([0.5]))
        fine_voltage, next_rate, second_mean, _ = fine.step(0.0005)
        np.testing.assert_allclose([fine_voltage, fine_rate, next_rate, (first_mean + second_mean) / 2],
                                   [[0.25], [250.0], [250.0], [0.125]])
        fine.command(np.array([-1.0]))
        picked, reverse_rate, _, limited = fine.step(0.001)
        self.assertTrue(limited)
        np.testing.assert_allclose([picked, reverse_rate], [[-0.25], [-500.0]])

    def test_collocated_signed_work_pair_reduces_response_and_uses_measured_strain(self):
        summary, records = run()
        self.assertEqual(summary["controller"]["strain_polarity"], [-1])
        self.assertLess(summary["closed"]["rms_displacement_m"], 0.7 * summary["open"]["rms_displacement_m"])
        self.assertAlmostEqual(summary["force_impulse_ns"][2], 0.01)
        self.assertEqual(len(records), 201)
        self.assertEqual(records[-1]["time_s"], 1.0)
        np.testing.assert_allclose(
            [row["sensor_strain"] for row in records],
            np.add([row["closed_sensor_strain"] for row in records],
                   [row["sensor_noise_strain"] for row in records]),
        )
        _, repeated = run()
        self.assertEqual(records, repeated)

    def test_tail_peak_to_peak_uses_signed_samples_inside_the_final_quarter(self):
        assembly = TwoModeAntenna()
        assembly.summary = {"observation_node_id": 5}
        settings = {"duration_s": 0.999, "control_dt_s": 0.001}
        dense, records = run(settings, assembly=assembly)
        sparse, sparse_records = run({**settings, "output_every_controls": 1000}, assembly=assembly)
        tail = dense["tail_displacement"]
        self.assertEqual(tail, sparse["tail_displacement"])
        self.assertEqual(len(sparse_records), 2)
        self.assertEqual(tail["observation_node_id"], 5)
        self.assertAlmostEqual(tail["start_time_s"], 0.750)
        self.assertAlmostEqual(tail["end_time_s"], 0.999)
        tail_records = [row for row in records if row["time_s"] >= 0.75 * settings["duration_s"]]
        self.assertEqual(tail["sample_count"], len(tail_records))
        for case in ("open", "closed"):
            displacements = [row[f"{case}_displacement_m"] for row in tail_records]
            self.assertLess(min(displacements), 0)
            self.assertAlmostEqual(tail[f"{case}_peak_to_peak_m"], max(displacements) - min(displacements))
        self.assertNotEqual(tail["open_peak_to_peak_m"], tail["closed_peak_to_peak_m"])
        self.assertAlmostEqual(tail["reduction_percent"],
                               100 * (1 - tail["closed_peak_to_peak_m"] / tail["open_peak_to_peak_m"]))

    def test_tail_peak_to_peak_is_independent_of_the_control_sampling_interval(self):
        settings = {"duration_s": 0.999, "controller": {"gain_v_per_strain_rate": 0}}
        dense, _ = run({**settings, "control_dt_s": 0.001})
        sparse, _ = run({**settings, "control_dt_s": 0.003, "output_every_controls": 1000})
        self.assertEqual(dense["tail_displacement"], sparse["tail_displacement"])

    def test_tail_peak_to_peak_preserves_zero_and_tiny_ranges_without_a_percentage(self):
        for initial_displacement in (0.0, 1e-15):
            with self.subTest(initial_displacement=initial_displacement):
                result, _ = run({"excitation": {"kind": "none"}, "noise": {"std_strain": 0},
                                 "initial": {"displacement_m": initial_displacement}})
                tail = result["tail_displacement"]
                self.assertGreater(tail["sample_count"], 1)
                self.assertIsNone(tail["reduction_percent"])
                for case in ("open", "closed"):
                    self.assertLess(tail[f"{case}_peak_to_peak_m"], 1e-12)
                    if initial_displacement:
                        self.assertGreater(tail[f"{case}_peak_to_peak_m"], 0)
                    else:
                        self.assertEqual(tail[f"{case}_peak_to_peak_m"], 0)

    def test_one_tail_endpoint_has_no_peak_to_peak_or_percentage(self):
        result, _ = run({"duration_s": 0.003, "control_dt_s": 0.001, "excitation": {"kind": "none"}})
        tail = result["tail_displacement"]
        self.assertEqual(tail["sample_count"], 1)
        self.assertAlmostEqual(tail["start_time_s"], 0.003)
        self.assertEqual(tail["start_time_s"], tail["end_time_s"])
        self.assertIsNone(tail["open_peak_to_peak_m"])
        self.assertIsNone(tail["closed_peak_to_peak_m"])
        self.assertIsNone(tail["reduction_percent"])

    def test_zero_gain_keeps_independent_noisy_trajectory_equal_to_baseline(self):
        summary, records = run({"controller": {"gain_v_per_strain_rate": 0},
                                "bias_voltage_v": 15, "initial": {"velocity_m_per_s": 0.02}})
        self.assertEqual(summary["open"], summary["closed"])
        self.assertTrue(all(row["voltage_v"] == [15] == row["open_voltage_v"] for row in records))
        self.assertTrue(all(row["open_current_a"] == row["current_a"] for row in records))
        self.assertNotEqual(records[0]["sensor_strain"], records[0]["closed_sensor_strain"])

    def test_integer_json_numbers_are_valid_for_real_settings(self):
        summary, _ = run({"bias_voltage_v": 0, "initial": {"displacement_m": 0, "velocity_m_per_s": 0},
                          "damping": {"mass_coefficient_per_s": 1, "stiffness_coefficient_s": 0}})
        self.assertGreater(summary["peak_current_a"][0], 0)
        self.assertGreater(summary["peak_voltage_v"][0], 0)

    def test_slew_saturation_and_early_sample_are_physical(self):
        summary, records = run({"controller": {"gain_v_per_strain_rate": 1e6,
                                                "voltage_min_v": -0.2, "voltage_max_v": 0.1,
                                                "slew_v_per_s": 1.0}})
        voltages = np.array([row["voltage_v"][0] for row in records])
        self.assertGreater(summary["voltage_saturated_samples"], 0)
        self.assertGreater(summary["slew_limited_fe_steps"], 0)
        self.assertGreater(summary["peak_current_a"][0], 0)
        self.assertGreaterEqual(voltages.min(), -0.2)
        self.assertLessEqual(voltages.max(), 0.1)
        self.assertLessEqual(np.abs(np.diff(voltages)).max(), 0.005 + 1e-12)
        self.assertEqual(records[0]["voltage_v"], [0.0])

    def test_grid_shifted_impact_and_refinement(self):
        settings = {"excitation": {"start_s": 0.0217, "width_s": 0.0042, "direction": [1, 0, 1]}}
        coarse, _ = run(settings)
        fine, _ = run({**settings, "fe_dt_s": 0.0005})
        for result in (coarse, fine):
            np.testing.assert_allclose(result["force_impulse_ns"], np.array([1, 0, 1]) * 0.01 / np.sqrt(2))
        self.assertAlmostEqual(coarse["closed"]["rms_displacement_m"], fine["closed"]["rms_displacement_m"],
                               delta=2e-6)

    def test_impact_only_steps_preserve_force_controller_clock_and_tail_window(self):
        load = {"kind": "impulse", "start_s": 0.0925, "width_s": 0.006, "impulse_ns": 0.02}
        settings = {"duration_s": 0.12, "control_dt_s": 0.01, "noise": {"std_strain": 0}}
        mixed, series = run(settings | {"fe_dt_s": 0.005, "excitation": load | {"pulse_substeps": 5}})
        uniform, reference = run(settings | {"fe_dt_s": 0.001, "excitation": load})
        self.assertEqual(mixed["fe_steps"], 24 + 2 * 4)
        self.assertEqual(mixed["fe_step_range_s"], [0.001, 0.005])
        self.assertEqual(mixed["control_intervals"], 12)
        self.assertEqual(mixed["tail_displacement"]["sample_count"], 15)
        self.assertAlmostEqual(mixed["tail_displacement"]["start_time_s"], 0.09)
        np.testing.assert_allclose(mixed["force_impulse_ns"], [0, 0, 0.02], atol=1e-14)
        np.testing.assert_allclose(mixed["force_impulse_ns"], uniform["force_impulse_ns"])
        np.testing.assert_allclose([s["time_s"] for s in series], [s["time_s"] for s in reference])
        for key in ("open_displacement_m", "closed_displacement_m", "voltage_v"):
            np.testing.assert_allclose(series[10][key], reference[10][key], atol=1e-16)

    def test_full_duration_substeps_match_uniform_dynamics_and_driver(self):
        load = {"kind": "impulse", "start_s": 0, "width_s": 0.1, "impulse_ns": 0.01}
        settings = {"duration_s": 0.1, "control_dt_s": 0.005}
        mixed, series = run(settings | {"fe_dt_s": 0.005, "excitation": load | {"pulse_substeps": 5}})
        uniform, reference = run(settings | {"fe_dt_s": 0.001, "excitation": load})
        self.assertEqual(mixed["fe_steps"], uniform["fe_steps"])
        self.assertEqual(mixed["fe_step_range_s"], [0.001, 0.001])
        for key in ("open_displacement_m", "closed_displacement_m", "voltage_v", "current_a"):
            np.testing.assert_allclose([s[key] for s in series], [s[key] for s in reference], rtol=1e-13)

    def test_impact_cell_boundaries_and_trace_interval_force(self):
        settings = {"duration_s": 0.16, "fe_dt_s": 0.005, "control_dt_s": 0.01,
                    "output_every_controls": 2}
        for start, width, duration, cells in ((0.145, 0.005, 0.16, 1), (0.005, 0.065, 0.16, 13),
                                               (0.05, 0.01, 0.06, 2), (0.14499, 0.005, 0.16, 2)):
            load = {"start_s": start, "width_s": width, "pulse_substeps": 5}
            result, _ = run(settings | {"duration_s": duration, "excitation": load})
            self.assertEqual(result["fe_steps"], round(duration / 0.005) + 4 * cells)
        result, series = run(settings | {"excitation": {"start_s": 0.02, "width_s": 0.004, "pulse_substeps": 5}})
        self.assertEqual(max(abs(s["force_n"][2]) for s in series), 0)
        intervals = np.diff([s["time_s"] for s in series])
        mean_forces = np.asarray([s["interval_mean_force_n"] for s in series[1:]])
        np.testing.assert_allclose(intervals @ mean_forces, result["force_impulse_ns"], atol=1e-15)
        self.assertAlmostEqual(mean_forces[:, 2].max(), 0.5)

    def test_observer_input_is_time_weighted_across_mixed_structural_steps(self):
        previous_means = []

        def request_one_volt(measurement, applied_voltage):
            previous_means.append(applied_voltage.item())
            return np.array([1.0])

        settings = {"duration_s": 0.02, "fe_dt_s": 0.005, "control_dt_s": 0.01,
                    "controller": {"driver_rise_time_s": 0.04},
                    "excitation": {"start_s": 0.005, "width_s": 0.004, "pulse_substeps": 5}}
        with patch("range_workflow.antenna_control.StrainRateFeedback.update", side_effect=request_one_volt):
            run(settings)
        # A 40 ms ramp reaches 0.25 V at the first 10 ms feedback sample.
        np.testing.assert_allclose(previous_means, [0.0, 0.125], atol=1e-15)

    def test_csv_force_and_callback_share_the_same_time_grid(self):
        with TemporaryDirectory() as path:
            directory = Path(path)
            (directory / "input.csv").write_text(
                "time_s,fx_n,fy_n,fz_n\n0,0,0,0\n0.005,1,0,2\n0.010,0,0,0\n", encoding="utf-8")
            settings = {"excitation": {"kind": "csv", "file": "input.csv"}}
            csv_summary, csv_samples = run(settings, config_directory=directory)
        calls = []
        collected_at_call_counts = []

        def callback(time):
            calls.append(time)
            return np.array([1, 0, 2]) * np.interp(time, [0, 0.005, 0.010], [0, 1, 0], right=0)

        def collect(event):
            if event["type"] == "sample":
                collected_at_call_counts.append(len(calls))

        callback_settings = {"excitation": {"kind": "callback"}, "fe_dt_s": 0.001, "control_dt_s": 0.005,
                             "noise": {"mean_strain": 2e-10, "std_strain": 1e-9, "seed": 891},
                             "controller": {"gain_v_per_strain_rate": 1000}}
        callback_summary = run_analysis(TwoModeAntenna(), RunConfig.from_dict(callback_settings), collect,
                                        force_callback=callback)
        np.testing.assert_allclose(csv_summary["force_impulse_ns"], [0.005, 0, 0.01])
        self.assertEqual(csv_summary["open"], callback_summary["open"])
        self.assertEqual(csv_summary["closed"], callback_summary["closed"])
        self.assertEqual(len(calls), 1001)
        self.assertEqual(collected_at_call_counts[:2], [1, 6])
        self.assertEqual(csv_samples[1]["force_n"], [1.0, 0.0, 2.0])

    def test_callback_can_reuse_its_result_buffer(self):
        buffer = np.zeros(3)

        def callback(time):
            buffer[:] = (time, 0, 2 * time)
            return buffer

        summary, _ = run({"excitation": {"kind": "callback"}}, force_callback=callback)
        np.testing.assert_allclose(summary["force_impulse_ns"], [0.5, 0, 1.0], rtol=1e-12)

    def test_under_resolved_csv_is_rejected_even_when_signed_impulse_cancels(self):
        with TemporaryDirectory() as path:
            directory = Path(path)
            source = directory / "short.csv"
            settings = {"excitation": {"kind": "csv", "file": source.name}, "fe_dt_s": 0.0005}
            source.write_text("time_s,force_n\n0.0201,0\n0.0202,100\n0.0203,0\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "under-resolved.*Reduce fe_dt_s"):
                run(settings, config_directory=directory)
            source.write_text("time_s,force_n\n0.0201,0\n0.0202,100\n0.0203,0\n"
                              "0.0204,-100\n0.0205,0\n", encoding="utf-8")
            with self.assertRaisesRegex(ValueError, "under-resolved.*Reduce fe_dt_s"):
                run(settings, config_directory=directory)

    def test_noncollocated_uses_observer_with_sensor_only(self):
        assembly = TwoModeAntenna()
        assembly.H = np.array([[0.04, 0.02]])
        observed, _ = run(assembly=assembly)
        self.assertEqual(observed["controller"]["kind"], "modal_observer")
        self.assertLess(observed["controller"]["model_feedback_spectral_radius"], 1)
        self.assertLess(observed["closed"]["rms_displacement_m"], observed["open"]["rms_displacement_m"])
        with self.assertRaisesRegex(ValueError, "noncollocated"):
            run({"controller": {"kind": "collocated"}}, assembly=assembly)

    def test_full_modal_and_nonlinear_paths(self):
        full, _ = run()
        for method in ("modal", "nonlinear"):
            other, _ = run({"method": method})
            self.assertEqual(other["method"], method)
            self.assertAlmostEqual(other["closed"]["rms_displacement_m"], full["closed"]["rms_displacement_m"],
                                   delta=1e-9)

    def test_cli_nodal_history_precedes_each_sample_and_recovers_arbitrary_direction(self):
        assembly = TwoModeAntenna()
        assembly.summary = {"node_count": 2}
        direction = np.array([1., -2., 3.])
        direction /= np.linalg.norm(direction)
        assembly.observation = direction[[2, 0]]
        for method in ("full", "modal", "nonlinear"):
            with self.subTest(method=method), TemporaryDirectory() as path:
                directory = Path(path)
                model_path = directory / "model.npz"
                model_path.touch()
                config_path = directory / "settings.json"
                history_path = directory / "nodal.bin"
                settings = {
                    "duration_s": .025, "fe_dt_s": .001, "control_dt_s": .005,
                    "output_every_controls": 2, "method": method, "modal_modes": 1,
                    "observation_direction": direction.tolist(),
                    "initial": {"displacement_m": .0002},
                    "excitation": {"kind": "impulse", "start_s": 0, "direction": [1, 0, 1]},
                }
                config_path.write_text(json.dumps(settings), encoding="utf-8")
                times = []
                samples = []

                def emit(entry):
                    if entry["type"] != "sample":
                        return
                    times.append(entry["time_s"])
                    samples.append(entry)
                    rows = np.fromfile(history_path, dtype="<f4").reshape(-1, 2, 2, 3)
                    self.assertEqual(len(rows), len(times))
                    row = rows[-1]
                    np.testing.assert_array_equal(row[0], 0.)
                    np.testing.assert_allclose(
                        row[1] @ direction, [entry["open_displacement_m"], entry["closed_displacement_m"]],
                        rtol=1e-7, atol=1e-12,
                    )
                    if len(times) == 1:
                        np.testing.assert_array_equal(row[:, 0, :], row[:, 1, :])
                        self.assertTrue(np.any(row[1] != 0.))

                with patch("range_workflow.antenna_mechanics.assemble", return_value=assembly), \
                        patch("range_workflow.antenna_control._emit_json", side_effect=emit):
                    self.assertEqual(main(["--model", str(model_path), "--config", str(config_path),
                                           "--nodal-history", str(history_path)]), 0)
                np.testing.assert_allclose(times, [0., .01, .02, .025], rtol=0, atol=1e-15)
                baseline = []
                run_analysis(assembly, RunConfig.from_dict(settings), baseline.append)
                self.assertEqual(samples, [entry for entry in baseline if entry["type"] == "sample"])

    def test_failed_nodal_history_write_emits_no_sample(self):
        class FailingHistory(BytesIO):
            def flush(self):
                raise OSError("disk full")

        events = []
        with self.assertRaisesRegex(OSError, "Could not write nodal history at t=0 s: disk full"):
            run_analysis(TwoModeAntenna(), RunConfig(), events.append, nodal_history=FailingHistory())
        self.assertFalse(any(entry["type"] == "sample" for entry in events))

    def test_nodal_history_rejects_float32_overflow_before_writing(self):
        config = RunConfig.from_dict({"initial": {"displacement_m": 1e40}})
        events = []
        with BytesIO() as history:
            with self.assertRaisesRegex(ValueError, "Nodal displacement.*exceeds float32 range at t=0 s"):
                run_analysis(TwoModeAntenna(), config, events.append, nodal_history=history)
            self.assertEqual(history.getvalue(), b"")
        self.assertFalse(any(entry["type"] == "sample" for entry in events))

    def test_nonlinear_solver_samples_the_exact_gauge(self):
        class FiniteGauge(TwoModeAntenna):
            def sensor_strain(self, displacement):
                return super().sensor_strain(displacement) + 0.2 * displacement[0]**2

        result, samples = run({"method": "nonlinear", "initial": {"displacement_m": 0.01}},
                              assembly=FiniteGauge())
        self.assertAlmostEqual(samples[0]["closed_sensor_strain"][0], 0.00042)
        self.assertGreaterEqual(result["closed"]["peak_sensor_strain"][0], 0.00042)

    def test_nonlinear_tangent_reuse_keeps_slack_and_taut_histories_independent(self):
        taut = sparse.csr_matrix([[9.]])
        slack = sparse.csr_matrix((1, 1))
        tangent_displacements = []

        def restoring_force(displacement, voltage):
            return 9 * np.maximum(0., displacement) - voltage

        def restoring(displacement, voltage):
            tangent_displacements.append(float(displacement[0]))
            return restoring_force(displacement, voltage), taut if displacement[0] > 0 else slack

        mass = sparse.eye(1, format="csr")
        exact = Newmark(taut, mass, slack, 2., restoring)
        accelerated = Newmark(taut, mass, slack, 2., restoring, restoring_force=restoring_force)
        zero = np.zeros((1, 2))
        initial = accelerated.start(zero, zero, zero, zero)
        tangent_displacements.clear()
        np.testing.assert_array_equal(accelerated.step(initial, zero, zero), initial)
        self.assertEqual(tangent_displacements, [])

        force = np.array([[-1., 1.5]])
        voltage = np.array([[0., .5]])
        accelerated_state = accelerated.step(initial, force, voltage)
        # The slack trajectory refreshes its factor from the original guess.
        # The taut trajectory can continue with the reference factor.
        self.assertEqual(tangent_displacements, [0., -1.])
        self.assertLess(accelerated_state[0][0, 0], 0)
        self.assertGreater(accelerated_state[0][0, 1], 0)
        exact_state = exact.step(initial, force, voltage)
        np.testing.assert_allclose(accelerated_state, exact_state, atol=1e-12, rtol=0)

        tangent_displacements.clear()
        accelerated_state = accelerated.step(accelerated_state, force, voltage)
        self.assertEqual(tangent_displacements, [])
        np.testing.assert_allclose(accelerated_state, exact.step(exact_state, force, voltage), atol=1e-12, rtol=0)

    def test_slack_flag_does_not_silently_validate_a_linear_run(self):
        summary, _ = run({"initial": {"displacement_m": -0.02}, "excitation": {"kind": "none"}})
        self.assertFalse(summary["diagnostics"]["valid_linearization"])
        self.assertEqual(summary["diagnostics"]["cable_active_set_changed"], [True, True])
        self.assertEqual(summary["diagnostics"]["min_tension_n"], [0.0, 0.0])

    def test_slack_is_detected_between_control_samples(self):
        class BriefSlack(TwoModeAntenna):
            K = sparse.diags([(np.pi / 0.01)**2, 900], format="csr")

            def cable_tension(self, displacement):
                return np.array([0 if displacement[0] < -0.003 else 10, 12])

        summary, records = run({"duration_s": 0.02, "control_dt_s": 0.01,
                                "initial": {"velocity_m_per_s": -2},
                                "excitation": {"kind": "none"},
                                "controller": {"gain_v_per_strain_rate": 0}}, assembly=BriefSlack())
        self.assertFalse(summary["diagnostics"]["valid_linearization"])
        self.assertEqual(summary["diagnostics"]["min_tension_n"], [0.0, 0.0])
        self.assertTrue(all(row["open_min_tension_n"] > 0 for row in records))


if __name__ == "__main__":
    unittest.main()
