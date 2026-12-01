"""Frozen passive repeated-cycle qualification, separate from controlled holdouts.

The two physical coordinates span this entire teaching plant. Forecasts share
accepted-charge-only posterior states, absolute zero applied input, and a 0.5 s
horizon. This study qualifies offline event prediction, not closed-loop control
or a general model-reduction speedup. Reference crossing times come from a
step-refined independent simulation; native crossings are reported separately.
"""
import argparse
import csv
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory
import time

import numpy as np
import scipy

from event_observer import charge_and_jacobian, replay
from event_predictors import trial_tension
from event_study import events, matches
from event_two_mode import VARIANTS, predict
from run import ROOT, sha256
from verify import independent_nonlinear, read_trace

BASE = ROOT / 'artifacts/coursework-cable-events-20261201/repeated-cycles'
ANCHOR = ROOT / 'artifacts/coursework-next-20261130/nonlinear-sensor'
FILES = ('none.csv', 'none-sensors.csv', 'none-export.json', 'none-fixture.json')
PHYSICS = ('M', 'C', 'K', 'B', 'members', 'nodes', 'backgroundForce')


def _json(path):
    return json.loads(path.read_text())


def _write(path, value):
    with path.open('x') as stream:
        json.dump(value, stream, indent=2, allow_nan=False)
        stream.write('\n')


def analysis_identity():
    names = ('event_repeated_study.py', 'event_two_mode.py', 'event_observer.py',
             'event_predictors.py', 'event_study.py', 'verify.py', 'rom.py', 'run.py')
    sources = [Path(__file__).with_name(name) for name in names]
    sources.extend(ROOT/'src/range-workflow/python/range_workflow'/name
                   for name in ('piezo_design.py', 'piezo_control_design.py'))
    return {'sources': {str(p.relative_to(ROOT)): sha256(p) for p in sources},
            'python': {'version': sys.version.split()[0], 'sha256': sha256(Path(sys.executable))},
            'numpy': np.__version__, 'scipy': scipy.__version__}


def _producer(receipt):
    identity = {key: receipt[key] for key in ('native_build', 'python_inputs')}
    # Bind every listed native library, compiler input and Python runtime/source
    # to its actual current bytes, not merely to a copied producer declaration.
    for group in (identity['native_build']['compile_inputs'], identity['python_inputs']):
        if not group:
            raise ValueError('Empty producer input identity')
        for filename, digest in group.items():
            if sha256(Path(filename)) != digest:
                raise ValueError(f'Producer input changed: {filename}')
    if not identity['native_build'].get('executable_sha256'):
        raise ValueError('Missing native executable digest')
    return identity


def freeze(root, amplitudes, native_receipt):
    if (len(amplitudes) < 8 or len(set(amplitudes)) != len(amplitudes)
            or not all(isinstance(a, int) and 70 <= a <= 98 for a in amplitudes)):
        raise ValueError('Freeze at least eight distinct integer amplitudes in 70–98 mm')
    if (root/'cases').exists() and any((root/'cases').iterdir()):
        raise ValueError('Freeze must precede all new passive case outputs')
    trace = read_trace(ANCHOR/'none.csv')
    anchor_events = events(trace['cableTaut'])
    if anchor_events != [(118, -1), (149, 1), (309, -1), (347, 1), (506, -1), (543, 1)]:
        raise ValueError('Archived 100 mm calibration anchor changed')
    producer = _producer(_json(native_receipt))
    contract = {'schema': 1, 'scope': 'passive repeated-cycle qualification; separate from controlled holdouts',
                'amplitudes_mm': sorted(amplitudes), 'analysis_identity': analysis_identity(),
                'native_identity': producer, 'native_seed_receipt_sha256': sha256(native_receipt),
                'anchor_sha256': {name: sha256(ANCHOR/name) for name in
                                 ('none.csv', 'none-export.json', 'none-fixture.json')},
                'physics': {key: _json(ANCHOR/'none-export.json')[key] for key in PHYSICS},
                'anchor_native_events': anchor_events, 'forecast_steps': 50, 'stride': 5,
                'event_tolerance_steps': 2, 'min_event_f1': .8,
                'min_rms_reduction_vs_fixed': .20, 'min_rms_reduction_vs_current': .10,
                'minimum_complete_cycles_per_case': 2, 'minimum_cases': 8,
                'reference_substeps': [32, 64], 'reference_position_tolerance_m': 1e-7,
                'reference_velocity_tolerance_m_per_s': 1e-6,
                'native_position_peak_tolerance_m': .0005,
                'native_velocity_peak_tolerance_m_per_s': .005,
                'observer_contract': 'qX=0,vX=vY=0; qY from first accepted charge, positive-height branch',
                'timing_scope': 'all four forecasts including nominal path, branch schedule, exact ZOH and propagation; observer separately',
                'timing_budget_s': .05}
    root.mkdir(parents=True, exist_ok=True)
    _write(root/'contract.json', contract)
    return contract


def load_case(directory, amplitude, contract):
    receipt_path = directory/'identities.json'
    if receipt_path.is_symlink():
        raise ValueError('Symlinked producer receipt')
    receipt = _json(receipt_path)
    if (receipt.get('execution') != 'native-passive-cable-repeated-cycles'
            or receipt.get('amplitudeMm') != amplitude
            or _producer(receipt) != contract['native_identity']):
        raise ValueError('Passive producer differs from frozen identity')
    digests = {'identities.json': sha256(receipt_path)}
    for name in FILES:
        path = directory/name
        digest = sha256(path)
        if path.is_symlink() or receipt['verified_outputs'].get(str(path.resolve())) != digest:
            raise ValueError(f'Accepted output differs from receipt: {path}')
        digests[name] = digest
    plant, fixture = _json(directory/'none-export.json'), _json(directory/'none-fixture.json')
    if ({key: plant[key] for key in PHYSICS} != contract['physics']
            or plant['dt'] != .01 or plant['steps'] != 600 or plant['controlEveryFESteps'] != 5
            or fixture['dt'] != .01 or fixture['steps'] != 600
            or fixture['fullMechanicalDOFs'] != 2 or fixture['initialDisplacementM'] != amplitude/1000
            or fixture['recipe']['controller']['kind'] != 'none'):
        raise ValueError('Unexpected passive plant or launch definition')
    trace, sensor = read_trace(directory/'none.csv'), read_trace(directory/'none-sensors.csv')
    np.testing.assert_array_equal(trace['step'], np.arange(601))
    np.testing.assert_allclose(trace['timeS'], np.arange(601)*.01, atol=1e-15, rtol=0)
    initial = [trace[key][0] for key in ('qX', 'qY', 'vX', 'vY')]
    np.testing.assert_allclose(initial, [0., amplitude/1000, 0., 0.], atol=1e-15, rtol=0)
    for key in ('appliedV', 'requestedV'):
        np.testing.assert_array_equal(trace[key], np.zeros(601))
    if np.max(trace['residualNorm']) > 1e-7:
        raise ValueError('Native accepted force residual exceeds tolerance')
    tension = trial_tension(np.c_[trace['qX'], trace['qY']])
    np.testing.assert_array_equal(trace['cableTaut'], tension > 0)
    np.testing.assert_allclose(trace['cableN'], np.maximum(tension, 0), atol=1e-11, rtol=1e-11)
    if tuple(sensor) != ('controlTick', 'timeS', 'chargeC'):
        raise ValueError('Accepted charge CSV must contain exactly controlTick,timeS,chargeC')
    np.testing.assert_array_equal(sensor['controlTick'], np.arange(120))
    np.testing.assert_allclose(sensor['timeS'], np.arange(120)*.05, atol=1e-14, rtol=0)
    indices = np.arange(120)*5
    # Mechanical truth validates the native charge channel only. It never
    # enters observer initialization or the incremental charge-only replay.
    expected_charge = [charge_and_jacobian(np.array([trace[k][i] for k in
                       ('qX', 'qY', 'vX', 'vY')]), 0.)[0] for i in indices]
    np.testing.assert_allclose(sensor['chargeC'], expected_charge, atol=1e-12, rtol=0)
    return plant, trace, sensor, digests


def preflight(root, contract):
    if analysis_identity() != contract['analysis_identity']:
        raise ValueError('Analysis source or runtime changed since freezing')
    _producer(contract['native_identity'])
    for name, digest in contract['anchor_sha256'].items():
        if sha256(ANCHOR/name) != digest:
            raise ValueError('Calibration anchor changed after freezing')
    return {a: load_case(root/'cases'/f'mm-{a:03d}', a, contract) for a in contract['amplitudes_mm']}


def complete_cycles(crossings):
    return sum(1 for first, second in zip(crossings, crossings[1:]) if first[1] == -1 and second[1] == 1)


def f1(counts):
    tp, fp, fn = counts
    return float(2*tp/(2*tp+fp+fn)) if 2*tp+fp+fn else None


def score_case(writer, amplitude, plant, trace, sensor, contract):
    initial = np.array([0., amplitude/1000, 0., 0.])
    applied = trace['appliedV'][1:]
    coarse, fine = [independent_nonlinear(initial, applied, .01, subdivisions)
                    for subdivisions in contract['reference_substeps']]
    refinement = np.max(abs(fine-coarse), axis=0)
    if (max(refinement[:2]) > contract['reference_position_tolerance_m']
            or max(refinement[2:]) > contract['reference_velocity_tolerance_m_per_s']):
        raise ValueError(f'{amplitude} mm reference did not converge: {refinement}')
    native = np.column_stack([trace[k] for k in ('qX', 'qY', 'vX', 'vY')])
    native_gap = np.max(abs(fine-native), axis=0)
    if (max(native_gap[:2]) > contract['native_position_peak_tolerance_m']
            or max(native_gap[2:]) > contract['native_velocity_peak_tolerance_m_per_s']):
        raise ValueError(f'{amplitude} mm native reference gap exceeds frozen tolerance: {native_gap}')
    start = time.perf_counter()
    posterior = replay(sensor['chargeC'], np.zeros(120), applied[:595])
    observer_seconds = time.perf_counter()-start
    horizon = contract['forecast_steps']
    matching = {key: np.zeros(3, dtype=int) for key in VARIANTS}
    squared = {key: [] for key in VARIANTS}
    seconds, window_rows = [], []
    reference_events = events(trial_tension(fine[:, :2]) > 0)
    for tick, left in enumerate(range(0, 601-horizon, contract['stride'])):
        right = left+horizon+1
        start = time.perf_counter()
        forecast = predict(plant, posterior[tick], applied[left:left+horizon])
        seconds.append(time.perf_counter()-start)
        expected = events(trial_tension(fine[left:right, :2]) > 0)
        window = {'left_step': left, 'reference_events': expected, 'forecast_events': {}}
        for key in VARIANTS:
            predicted = events(trial_tension(forecast[key][:, :2]) > 0)
            window['forecast_events'][key] = predicted
            matching[key] += matches(expected, predicted, contract['event_tolerance_steps'])
            if expected:
                squared[key].append(float(np.mean((forecast[key][1:, 1]-fine[left+1:right, 1])**2)))
        window_rows.append(window)
        for offset, step in enumerate(range(left, right)):
            writer.writerow((amplitude, left, step, step*.01, bool(expected), native[step, 1], fine[step, 1],
                             *(forecast[key][offset, 1] for key in VARIANTS)))
    return {'reference_events': reference_events, 'complete_reference_cycles': complete_cycles(reference_events),
            'native_events': events(trace['cableTaut']), 'reference_refinement_component_peaks': refinement.tolist(),
            'native_reference_component_peaks': native_gap.tolist(),
            'observer_q_rms_m': float(np.sqrt(np.mean((posterior[:, :2]-native[::5][:120, :2])**2))),
            'observer_seconds': observer_seconds, 'forecast_seconds': seconds,
            'event_windows': len(squared['event']), 'windows': window_rows,
            'event_matching': {key: value.tolist() for key, value in matching.items()},
            'event_f1': {key: f1(value) for key, value in matching.items()},
            'event_window_mse_m2': {key: float(np.mean(value)) if value else None for key, value in squared.items()}}


def evaluate(root):
    contract_path = root/'contract.json'
    contract = _json(contract_path)
    target = root/'evaluation'
    if target.exists():
        raise ValueError('Evaluation already exists; frozen result cannot be overwritten')
    inputs = preflight(root, contract)  # Validate every input before any result output.
    with TemporaryDirectory(prefix='.qualification-', dir=root) as temporary:
        staged = Path(temporary)/'evaluation'
        staged.mkdir()
        cases = {}
        with (staged/'forecasts.csv').open('x', newline='') as stream:
            writer = csv.writer(stream)
            writer.writerow(('amplitude_mm', 'left_step', 'sample_step', 'time_s', 'window_has_event',
                             'native_y_m', 'reference_y_m', *(f'{key}_y_m' for key in VARIANTS)))
            for amplitude, (plant, trace, sensor, digests) in inputs.items():
                cases[amplitude] = score_case(writer, amplitude, plant, trace, sensor, contract)
                cases[amplitude]['source_sha256'] = digests
        rms = {key: float(np.sqrt(np.mean([case['event_window_mse_m2'][key] for case in cases.values()
                                          if case['event_windows']]))) for key in VARIANTS}
        reduction = {key: float(1-rms['event']/rms[key]) if rms[key] else None
                     for key in ('fixed', 'current', 'locked')}
        case_f1 = [case['event_f1']['event'] for case in cases.values()]
        macro = float(np.mean([value if value is not None else 0. for value in case_f1]))
        coverage = all(case['complete_reference_cycles'] >= contract['minimum_complete_cycles_per_case']
                       for case in cases.values()) and len(cases) >= contract['minimum_cases']
        gates = {'distinct_passive_cases_with_repeated_cycles': coverage,
                 'event_macro_f1': macro >= contract['min_event_f1'],
                 'every_case_event_f1': all(value is not None and value >= contract['min_event_f1'] for value in case_f1),
                 'rms_improvement_vs_fixed': reduction['fixed'] is not None and reduction['fixed'] >= contract['min_rms_reduction_vs_fixed'],
                 'rms_improvement_vs_current': reduction['current'] is not None and reduction['current'] >= contract['min_rms_reduction_vs_current']}
        all_seconds = [s for case in cases.values() for s in case['forecast_seconds']]
        result = {'scope': contract['scope'], 'coordinate_scope': 'two retained coordinates are full order on this two-DOF teaching example',
                  'event_metric': 'same-direction one-to-one displacement-derived crossings, 20ms tolerance, fine-reference truth',
                  'contract_sha256': sha256(contract_path), 'analysis_identity': analysis_identity(), 'cases': cases,
                  'equal_case_event_window_rms_m': rms, 'event_rms_reduction': reduction, 'event_macro_f1': macro,
                  'timing': {'scope': contract['timing_scope'], 'median_s': float(np.median(all_seconds)),
                             'p95_s': float(np.quantile(all_seconds, .95)), 'over_50ms': sum(s > .05 for s in all_seconds)},
                  'gates': gates, 'passed': all(gates.values())}
        # Recheck frozen source and all accepted inputs after computation.
        again = preflight(root, contract)
        if any(again[a][3] != inputs[a][3] for a in inputs):
            raise ValueError('Accepted input changed during evaluation')
        _write(staged/'verification.json', result)
        _write(staged/'receipt.json', {'contract_sha256': sha256(contract_path),
               'accepted_input_sha256': {a: item[3] for a, item in inputs.items()},
               'outputs_sha256': {name: sha256(staged/name) for name in ('forecasts.csv', 'verification.json')},
               'preflight_and_postflight_passed': True})
        staged.rename(target)
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='operation', required=True)
    freezing = sub.add_parser('freeze')
    freezing.add_argument('--amplitudes-mm', nargs='+', type=int, default=[70, 74, 78, 82, 86, 90, 94, 98])
    freezing.add_argument('--native-receipt', required=True, type=Path)
    sub.add_parser('preflight')
    sub.add_parser('score')
    options = parser.parse_args()
    if options.operation == 'freeze':
        freeze(BASE, options.amplitudes_mm, options.native_receipt)
        return 0
    if options.operation == 'preflight':
        inputs = preflight(BASE, _json(BASE/'contract.json'))
        print(json.dumps({'accepted_cases': list(inputs)}))
        return 0
    result = evaluate(BASE)
    print(json.dumps({key: result[key] for key in ('event_macro_f1', 'event_rms_reduction', 'gates', 'passed')}, indent=2))
    return 0 if result['passed'] else 1


if __name__ == '__main__':
    raise SystemExit(main())
