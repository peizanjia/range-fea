"""Freeze, accepted-input, and qualification checks without launching native FE."""
import csv
import json
from pathlib import Path
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch

import numpy as np

import event_repeated_study as study
from event_observer import charge_and_jacobian
from event_predictors import trial_tension
from test_event_two_mode import manufactured_plant
from verify import independent_nonlinear


class RepeatedStudyTests(unittest.TestCase):
    def setUp(self):
        testing = study.BASE/'testing'
        testing.mkdir(parents=True, exist_ok=True)
        self.temporary = TemporaryDirectory(dir=testing)
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.native_input = self.root/'native-input'
        self.native_input.write_text('frozen producer input')
        digest = study.sha256(self.native_input)
        self.producer = {'native_build': {'compile_inputs': {str(self.native_input): digest},
                                         'executable_sha256': digest},
                         'python_inputs': {str(self.native_input): digest}}
        self.plant = manufactured_plant()
        self.plant.update(steps=600, controlEveryFESteps=5, members=[], nodes=[], backgroundForce=[])
        self.contract = {'native_identity': self.producer,
                         'physics': {key: self.plant[key] for key in study.PHYSICS}}

    def make_case(self):
        directory = self.root/'case'
        directory.mkdir()
        initial = np.array([0., .012, 0., 0.])
        states = independent_nonlinear(initial, np.zeros(600), .01, 4)
        tension = trial_tension(states[:, :2])
        with (directory/'none.csv').open('w', newline='') as stream:
            writer = csv.writer(stream)
            writer.writerow(('step', 'timeS', 'qX', 'qY', 'vX', 'vY', 'requestedV', 'appliedV',
                             'residualNorm', 'cableTaut', 'cableN'))
            for i, state in enumerate(states):
                writer.writerow((i, i*.01, *state, 0., 0., 0., int(tension[i] > 0), max(tension[i], 0)))
        with (directory/'none-sensors.csv').open('w', newline='') as stream:
            writer = csv.writer(stream)
            writer.writerow(('controlTick', 'timeS', 'chargeC'))
            for tick, step in enumerate(range(0, 600, 5)):
                writer.writerow((tick, step*.01, charge_and_jacobian(states[step], 0.)[0]))
        fixture = {'dt': .01, 'steps': 600, 'fullMechanicalDOFs': 2,
                   'initialDisplacementM': .012, 'recipe': {'controller': {'kind': 'none'}}}
        for name, value in (('none-export.json', self.plant), ('none-fixture.json', fixture)):
            (directory/name).write_text(json.dumps(value))
        receipt = dict(self.producer, execution='native-passive-cable-repeated-cycles', amplitudeMm=12)
        receipt['verified_outputs'] = {str((directory/name).resolve()): study.sha256(directory/name) for name in study.FILES}
        (directory/'identities.json').write_text(json.dumps(receipt))
        return directory

    def refresh_receipt(self, directory, name):
        path = directory/'identities.json'
        receipt = json.loads(path.read_text())
        receipt['verified_outputs'][str((directory/name).resolve())] = study.sha256(directory/name)
        path.write_text(json.dumps(receipt))

    def test_accepted_case_charge_schema_and_receipt_validation(self):
        directory = self.make_case()
        plant, trace, sensor, digests = study.load_case(directory, 12, self.contract)
        self.assertEqual(len(trace['step']), 601)
        self.assertEqual(len(sensor['chargeC']), 120)
        self.assertEqual(len(digests), 5)
        with (directory/'none-sensors.csv').open('a') as stream:
            stream.write('\n')
        with self.assertRaisesRegex(ValueError, 'differs from receipt'):
            study.load_case(directory, 12, self.contract)

    def test_rejects_physical_charge_mismatch_even_with_updated_receipt(self):
        directory = self.make_case()
        path = directory/'none-sensors.csv'
        rows = path.read_text().splitlines()
        values = rows[1].split(',')
        values[2] = str(float(values[2])+.01)
        rows[1] = ','.join(values)
        path.write_text('\n'.join(rows)+'\n')
        self.refresh_receipt(directory, path.name)
        with self.assertRaises(AssertionError):
            study.load_case(directory, 12, self.contract)

    def test_rejects_wrong_native_force_and_missing_accepted_row(self):
        directory = self.make_case()
        path = directory/'none.csv'
        rows = path.read_text().splitlines()
        values = rows[2].split(',')
        values[-1] = '-1'
        rows[2] = ','.join(values)
        path.write_text('\n'.join(rows)+'\n')
        self.refresh_receipt(directory, path.name)
        with self.assertRaises(AssertionError):
            study.load_case(directory, 12, self.contract)
        path.write_text('\n'.join(rows[:-1])+'\n')
        self.refresh_receipt(directory, path.name)
        with self.assertRaises(AssertionError):
            study.load_case(directory, 12, self.contract)

    def test_freeze_rejects_existing_outputs_and_duplicate_amplitudes(self):
        receipt = self.root/'seed.json'
        receipt.write_text(json.dumps(self.producer))
        with self.assertRaisesRegex(ValueError, 'distinct'):
            study.freeze(self.root, [70]*8, receipt)
        (self.root/'cases/mm-070').mkdir(parents=True)
        with self.assertRaisesRegex(ValueError, 'precede'):
            study.freeze(self.root, [70, 74, 78, 82, 86, 90, 94, 98], receipt)

    def test_freeze_binds_analysis_and_amplitudes_without_reading_cases(self):
        receipt = self.root/'seed.json'
        receipt.write_text(json.dumps(self.producer))
        with patch.object(study, 'analysis_identity', return_value={'frozen': True}):
            contract = study.freeze(self.root, [70, 74, 78, 82, 86, 90, 94, 98], receipt)
        self.assertEqual(contract['amplitudes_mm'], [70, 74, 78, 82, 86, 90, 94, 98])
        self.assertEqual(contract['analysis_identity'], {'frozen': True})
        self.assertEqual(contract['min_event_f1'], .8)
        self.assertEqual(contract['minimum_complete_cycles_per_case'], 2)
        with self.assertRaises(FileExistsError):
            study.freeze(self.root, [70, 74, 78, 82, 86, 90, 94, 98], receipt)

    def test_producer_actual_library_drift_and_preflight_before_output(self):
        self.native_input.write_text('changed')
        with self.assertRaisesRegex(ValueError, 'Producer input changed'):
            study._producer(self.producer)
        (self.root/'contract.json').write_text('{}')
        with patch.object(study, 'preflight', side_effect=ValueError('input rejected')):
            with self.assertRaisesRegex(ValueError, 'input rejected'):
                study.evaluate(self.root)
        self.assertFalse((self.root/'evaluation').exists())
        self.assertFalse(list(self.root.glob('.qualification-*')))

    def test_directional_matching_and_distinct_complete_cycles(self):
        crossings = [(118, -1), (149, 1), (309, -1), (347, 1), (506, -1), (543, 1)]
        self.assertEqual(study.complete_cycles(crossings), 3)
        self.assertEqual(study.complete_cycles(crossings[:1]), 0)
        self.assertEqual(study.complete_cycles([(1, 1), (2, 1)]), 0)
        counts = study.matches(crossings, [(120, -1), (147, 1), (309, 1)], 2)
        np.testing.assert_array_equal(counts, [2, 1, 4])
        self.assertAlmostEqual(study.f1(counts), 4/9)
        self.assertIsNone(study.f1([0, 0, 0]))


if __name__ == '__main__':
    unittest.main()
