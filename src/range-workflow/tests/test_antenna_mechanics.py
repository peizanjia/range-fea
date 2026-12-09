"""Clamped-antenna element and working-point acceptance checks."""

from dataclasses import replace
import json
from pathlib import Path
import sys
import unittest

import numpy as np
from numpy.testing import assert_allclose

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "python"))

from range_workflow.antenna_mechanics import (
    AntennaMechanicsError, D31Properties, _Scatter, _beam_matrices, _chord_state, _decode_native_mechanics,
    _unit_direction, assemble, condense_d31,
)
from range_workflow.antenna_control import _direction


_MODEL = Path(__file__).resolve().parents[2] / "fea/examples/antenna-control/antenna.npz"


class AntennaElementsTest(unittest.TestCase):
    def test_scaled_load_and_observation_directions(self):
        expected = np.array([1., 0., -1.]) / np.sqrt(2.)
        for scale in (1e-300, 1e300):
            vector = [scale, 0., -scale]
            assert_allclose(_unit_direction({"axis": vector}, "axis"), expected)
            assert_allclose(_direction(vector), expected)

    def test_native_mechanics_decodes_same_arrays_as_the_archive(self):
        with np.load(_MODEL, allow_pickle=False) as archive:
            source = {key: archive[key].tolist() for key in archive.files}
            source["schema"] = "range.coursework-antenna-mechanics/v1"
            decoded = _decode_native_mechanics(json.loads(json.dumps(source)))
            for name, values in decoded.items():
                np.testing.assert_array_equal(values, archive[name], err_msg=name)

            damaged = {**source, "beam_conn": [[0, 1], [0]]}
            with self.assertRaisesRegex(AntennaMechanicsError, "beam_conn"):
                _decode_native_mechanics(damaged)
            with self.assertRaisesRegex(AntennaMechanicsError, "schema"):
                _decode_native_mechanics({**source, "schema": "unrelated"})

    def test_d31_free_stroke_blocked_force_and_mass(self):
        p = D31Properties()
        mod, density, length = 140e9, 1600, .185
        result = condense_d31(length, mod, density, p)
        k = 1 / ((length - p.active_length_m) / (mod * p.rod_area_m2)
                 + p.s11e_pa_inv * p.active_length_m / p.active_area_m2)
        self.assertAlmostEqual(result.stiffness / k, 1.)
        self.assertAlmostEqual(result.free_stroke_per_volt, -54e-9, places=17)
        self.assertAlmostEqual(result.stiffness * -54e-9 - result.coupling, 0.)
        self.assertGreater(-result.coupling, 0.)  # Positive blocked voltage creates tension.
        self.assertGreater(result.capacitance, 0.)
        self.assertAlmostEqual(
            result.free_capacitance - result.capacitance,
            result.coupling**2 / result.stiffness, places=18,
        )
        mass = density * p.rod_area_m2 * (length - p.active_length_m)
        mass += p.active_density_kg_m3 * p.active_area_m2 * p.active_length_m
        self.assertAlmostEqual(result.axial_mass.sum(), mass)
        self.assertAlmostEqual(result.transverse_mass.sum(), mass)
        reversed_port = condense_d31(length, mod, density, replace(p, polarity=-1))
        self.assertAlmostEqual(result.coupling, -reversed_port.coupling)
        self.assertAlmostEqual(result.capacitance, reversed_port.capacitance)
        with self.assertRaisesRegex(AntennaMechanicsError, "permittivity"):
            condense_d31(length, mod, density, replace(p, relative_permittivity_t=1.))

    def test_3d_beam_retains_bending_torsion_and_signed_geometric_response(self):
        length, modulus, shear, area, moment, polar, density = 2., 70e9, 26e9, 2e-4, 1e-8, 2e-8, 2700.
        beam, mass, geometric = _beam_matrices(
            length, np.array([1., 0., 0.]), modulus, shear, area, moment, moment, polar, density,
        )
        axial = np.zeros(12)
        axial[[0, 6]] = [-1., 1.]
        beam += modulus * area / length * np.outer(axial, axial)
        free = np.arange(6, 12)
        tip = np.linalg.inv(beam[np.ix_(free, free)])
        self.assertAlmostEqual(tip[0, 0], length / (modulus * area))
        self.assertAlmostEqual(tip[1, 1], length**3 / (3 * modulus * moment))
        self.assertAlmostEqual(tip[2, 2], tip[1, 1])
        self.assertAlmostEqual(tip[3, 3], length / (shear * polar))
        for direction in range(3):
            rigid = np.zeros(12)
            rigid[[direction, direction + 6]] = 1.
            assert_allclose(beam @ rigid, 0., atol=1e-10)
            assert_allclose(geometric @ rigid, 0., atol=1e-10)
            self.assertAlmostEqual(rigid @ mass @ rigid, density * area * length)
        lateral = np.eye(12)[7]
        self.assertGreater(lateral @ (beam + 10 * geometric) @ lateral, lateral @ beam @ lateral)
        self.assertLess(lateral @ (beam - 10 * geometric) @ lateral, lateral @ beam @ lateral)

    def test_tension_only_cable_geometric_tangent_and_slack_branch(self):
        element = _Scatter(np.arange(6).reshape(1, 6), 6)
        delta = np.zeros(6)
        def response():
            return _chord_state(
                element, delta, np.array([[1., 0., 0.]]), np.ones(1),
                np.full(1, 100.), np.full(1, 20.), 0., True, True,
            )
        force, tangent, tension, _, _ = response()
        assert_allclose(force, [-20, 0, 0, 20, 0, 0])
        assert_allclose(tension, [20.])
        self.assertAlmostEqual(tangent[4, 4], 20.)
        self.assertAlmostEqual(tangent[3, 3], 100.)
        delta[3] = -.201
        force, tangent, tension, _, _ = response()
        assert_allclose(tension, [0.])
        assert_allclose(force, np.zeros(6))
        self.assertEqual(tangent.nnz, 0)


class AntennaWorkingPointTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.assembly = assemble(_MODEL)

    def test_actual_axial_only_assembly_absolute_equilibrium_and_mass(self):
        m = self.assembly
        report = m.summary
        self.assertEqual(report["node_count"], 6648)
        self.assertEqual(report["free_dofs"], 22539)
        self.assertEqual(report["element_count"], 7320)
        self.assertEqual(report["cable_count"], 6416)
        self.assertEqual(report["beam_count"], 903)
        self.assertFalse(report["retained_passive_flexure"])
        self.assertEqual(report["slack_cables"], 0)
        self.assertGreater(report["equilibrium_initial_residual"], 19.)
        self.assertLess(report["equilibrium_residual"], report["equilibrium_tolerance"])
        self.assertGreater(report["stiffness_min_scaled_pivot"], 0.)
        self.assertGreater(report["mass_min_scaled_pivot"], 0.)
        assert_allclose(report["support_force_n"], 0., atol=1e-8)
        assert_allclose(report["support_moment_nm"], 0., atol=1e-7)
        p = report["actuator_ports"][0]
        self.assertEqual(p["node_ids"], [401, 402])
        mass_expected = 42.36660913518365 + p["mass_kg"] - p["replaced_host_mass_kg"]
        self.assertAlmostEqual(report["total_mass_kg"], mass_expected)
        zero = np.zeros(m.K.shape[0])
        force, tangent = m.restoring_force_and_tangent(zero)
        assert_allclose(force, 0.)
        np.testing.assert_array_equal(m.restoring_force(zero), force)
        self.assertEqual((tangent - m.K).nnz, 0)
        assert_allclose(m.cable_tension(zero), m.cable_reference_tension)
        self.assertEqual(m.surface_error(zero), 0.)
        self.assertTrue(np.all(m.translational_dofs[6647] == -1))

    def test_real_coaxial_force_moment_and_electromechanical_derivatives(self):
        m = self.assembly
        port = m.summary["actuator_ports"][0]
        u_dofs = m.translational_dofs[np.asarray(port["node_ids"]) - 1].ravel()
        nonzero_indices = np.flatnonzero(m.B[:, 0])
        self.assertTrue(set(nonzero_indices).issubset(u_dofs))
        assert_allclose(port["force_resultant_n_v"], 0., atol=1e-12)
        assert_allclose(port["moment_resultant_nm_v"], 0., atol=1e-12)
        self.assertAlmostEqual(port["free_stroke_m_v"], -54e-9)
        q = np.zeros(m.K.shape[0])
        plus, _ = m.restoring_force_and_tangent(q, [1.])
        minus, _ = m.restoring_force_and_tangent(q, [-1.])
        assert_allclose((plus - minus) / 2, -m.B[:, 0], atol=1e-12)
        self.assertAlmostEqual(m.charge(q, [1.])[0], m.capacitance[0], places=15)
        direction = m.B[:, 0] / np.linalg.norm(m.B[:, 0])
        eps = 1e-8
        assert_allclose(
            (m.charge(eps * direction, [0.]) - m.charge(-eps * direction, [0.])) / (2 * eps),
            m.B.T @ direction, rtol=2e-7,
        )
        plus, _ = m.restoring_force_and_tangent(eps * direction)
        minus, _ = m.restoring_force_and_tangent(-eps * direction)
        assert_allclose((plus - minus) / (2 * eps), m.K @ direction, rtol=8e-6, atol=.02)

    def test_current_and_voltage_power_follow_the_deformed_axial_chord(self):
        m = self.assembly
        port = m.summary["actuator_ports"][0]
        endpoint = m.translational_dofs[port["node_ids"][1] - 1]
        axis = np.asarray(port["axis"])
        transverse = np.cross(axis, np.eye(3)[np.argmin(np.abs(axis))])
        transverse /= np.linalg.norm(transverse)
        q = np.zeros(m.K.shape[0])
        q[endpoint] = .02 * transverse
        velocity = np.zeros_like(q)
        velocity[endpoint] = .1 * transverse
        dv = np.array([.4])
        dt = 1e-6
        measured = m.current(q, velocity, dv)
        charge_plus = m.charge(q + dt * velocity, dt * dv)
        charge_minus = m.charge(q - dt * velocity, -dt * dv)
        assert_allclose(measured, (charge_plus - charge_minus) / (2 * dt), rtol=1e-7)
        unloaded, _ = m.restoring_force_and_tangent(q)
        loaded, _ = m.restoring_force_and_tangent(q, [2.])
        np.testing.assert_array_equal(m.restoring_force(q, [2.]), loaded)
        force = unloaded - loaded
        self.assertAlmostEqual(force @ velocity, 2 * (measured - m.capacitance * dv)[0], places=9)
        self.assertGreater(abs(measured[0]), 1e-3)

    def test_sensor_uses_equilibrium_chord_and_has_h_as_reference_derivative(self):
        m = self.assembly
        gauge = m.summary["sensor_gauges"][0]
        nodes = np.asarray(gauge["node_ids"]) - 1
        endpoint = m.translational_dofs[nodes[1]]
        chord = m.coordinates_equilibrium[nodes[1]] - m.coordinates_equilibrium[nodes[0]]
        length = np.linalg.norm(chord)
        axis = chord / length
        transverse = np.cross(axis, np.eye(3)[np.argmin(np.abs(axis))])
        transverse /= np.linalg.norm(transverse)
        zero = np.zeros(m.K.shape[0])
        assert_allclose(m.sensor_strain(zero), 0.)

        transverse_motion = zero.copy()
        transverse_motion[endpoint] = length * .12 * transverse
        expected = length * (np.hypot(1., .12) - 1.) / gauge["gauge_length_m"]
        self.assertGreater(expected, .007)
        assert_allclose(m.sensor_strain(transverse_motion), [expected], rtol=1e-12)
        assert_allclose(m.H @ transverse_motion, 0., atol=1e-14)

        direction = zero.copy()
        direction[endpoint] = .4 * axis + .7 * transverse
        dt = 1e-7
        difference = (m.sensor_strain(dt * direction) - m.sensor_strain(-dt * direction)) / (2 * dt)
        assert_allclose(difference, m.H @ direction, rtol=1e-12)

        same_translation = transverse_motion.copy()
        same_translation[m.translational_dofs[nodes[0]]] = transverse_motion[endpoint]
        assert_allclose(m.sensor_strain(same_translation), 0.)

    def test_historic_e77_requires_bending_support_at_this_preload(self):
        settings = {"actuator_ids": [77], "sensor_ids": [77]}
        with self.assertRaisesRegex(AntennaMechanicsError, "positive-definiteness"):
            assemble(_MODEL, settings)
        guide = assemble(_MODEL, {**settings, "replacement": "axial_with_guide"})
        report = guide.summary
        self.assertTrue(report["retained_passive_flexure"])
        self.assertLess(report["equilibrium_residual"], report["equilibrium_tolerance"])
        self.assertGreater(report["stiffness_min_scaled_pivot"], 0.)
        p = report["actuator_ports"][0]
        self.assertAlmostEqual(
            report["total_mass_kg"], 42.36660913518365 + p["mass_kg"] - p["replaced_host_mass_kg"],
        )
        indices = guide.translational_dofs[np.asarray(p["node_ids"]) - 1].ravel()
        self.assertTrue(set(np.flatnonzero(guide.B[:, 0])).issubset(indices))
        assert_allclose(p["moment_resultant_nm_v"], 0., atol=1e-12)


if __name__ == "__main__":
    unittest.main()
