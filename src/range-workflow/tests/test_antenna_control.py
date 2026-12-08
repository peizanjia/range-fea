"""Focused time-domain regressions for antenna feedback and force input."""

from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import unittest

import numpy as np
from scipy import sparse

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "python"))

from range_workflow.antenna_control import Controller, RunConfig, run_analysis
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
