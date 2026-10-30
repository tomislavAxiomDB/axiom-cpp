#!/usr/bin/env python3
"""Replay frozen exact-model traces with charged full-key capture answers.

Launch under an external exclusive benchmark flock. This runner never invokes
the C++ exporter or retrains a model. The original evidence packet is read-only.
"""
from __future__ import annotations

import argparse
from pathlib import Path
import json
import os
import shutil
import subprocess
import sys
import time

import run_learned_disk_simulation as base

SOURCES = (
    'bench/relational/research_learned_disk_simulation.py',
    'bench/relational/test_learned_disk_simulation.py',
    'bench/relational/run_learned_disk_simulation.py',
    'bench/relational/replay_learned_disk_simulation.py',
)
OLD_STRATEGIES = ('direct_cold', 'full_scan_rebuild', 'reconstruct_capture', 'reconstruct_spooled_delta')
ADDED_STRATEGIES = ('full_scan_capture_answers', 'reconstruct_capture_answers', 'buffer_only')
LAYOUTS = ('key_only_lower_bound', 'inline_128', 'inline_128_scan_4x', 'inline_128_point_2x')
PROFILES = ('uniform_live', 'recent_hot')


def read(path: Path) -> dict:
    return json.loads(path.read_text())


def scenario_identity(row: dict) -> tuple:
    return row['layout']['name'], row['profile'], row['strategy']


def preserve_fields(old: object, new: object, path: str = '') -> None:
    """Every baseline field must be equal; additional metadata is permitted."""
    if isinstance(old, dict):
        if not isinstance(new, dict):
            raise RuntimeError(f'Baseline structure changed at {path}')
        for name, value in old.items():
            if name not in new:
                raise RuntimeError(f'Baseline field omitted: {path}.{name}')
            preserve_fields(value, new[name], path + '.' + name)
    elif isinstance(old, list):
        if not isinstance(new, list) or len(new) != len(old):
            raise RuntimeError(f'Baseline list changed at {path}')
        for index, (before, after) in enumerate(zip(old, new)):
            preserve_fields(before, after, f'{path}[{index}]')
    elif type(old) is not type(new) or old != new:
        raise RuntimeError(f'Baseline field changed at {path}: {old!r} -> {new!r}')


def validate_replay(old: dict, new: dict, trace_sha256: str) -> dict:
    if old.get('status') != 'PASS' or new.get('status') != 'PASS':
        raise RuntimeError('Baseline or replay did not report PASS')
    for field in ('config', 'source_trace_fnv1a64', 'mutation_fnv1a64', 'export_query_fnv1a64', 'correctness'):
        preserve_fields(old[field], new[field], field)
    if old['trace_sha256'] != trace_sha256 or new['trace_sha256'] != trace_sha256:
        raise RuntimeError('Replay trace hash differs from frozen baseline')
    for field in ('mutations', 'rebuilds', 'queries'):
        preserve_fields(old['counts'][field], new['counts'][field], 'counts.' + field)
    before = {scenario_identity(row): row for row in old['scenarios']}
    after = {scenario_identity(row): row for row in new['scenarios']}
    expected_old = {(layout, profile, strategy) for layout in LAYOUTS for profile in PROFILES for strategy in OLD_STRATEGIES}
    expected_new = expected_old | {(layout, profile, strategy) for layout in LAYOUTS for profile in PROFILES for strategy in ADDED_STRATEGIES}
    if len(old['scenarios']) != 32 or set(before) != expected_old:
        raise RuntimeError('Baseline does not contain the original 32-scenario matrix')
    if len(new['scenarios']) != 56 or set(after) != expected_new or new['counts']['scenarios'] != 56:
        raise RuntimeError('Replay does not contain the expected 56-scenario matrix')
    for identity, row in before.items():
        replay = after[identity]
        preserve_fields(row, replay, '.'.join(identity))
        if replay.get('additional_captured_key_proofs') != 0:
            raise RuntimeError('An original strategy unexpectedly used captured-key answers')
        if replay.get('model_certified_probes') != row['certified_probes']:
            raise RuntimeError('An original strategy changed model proof accounting')
    for layout in LAYOUTS:
        for profile in PROFILES:
            for added, original in zip(ADDED_STRATEGIES, ('full_scan_rebuild', 'reconstruct_capture')):
                row = after[(layout, profile, added)]
                prior = before[(layout, profile, original)]
                if row['model_certified_probes'] != prior['certified_probes']:
                    raise RuntimeError('Captured-key answers changed learned-model coverage')
                extra = row['additional_captured_key_proofs']
                if not isinstance(extra, int) or extra < 0:
                    raise RuntimeError('Invalid additional captured-key proof count')
                if row['certified_probes'] != row['model_certified_probes'] + extra:
                    raise RuntimeError('Combined proof count is inconsistent')
                if row['probes'] != prior['probes'] or row['certified_probes'] > row['probes']:
                    raise RuntimeError('Replay probe count is inconsistent')
                preserve_fields(prior['startup_reads'], row['startup_reads'], added + '.startup_reads')
                preserve_fields(prior['rebuild_reads'], row['rebuild_reads'], added + '.rebuild_reads')
                preserve_fields(prior['direct_baseline'], row['direct_baseline'], added + '.direct_baseline')
            buffer = after[(layout, profile, 'buffer_only')]
            if buffer['model_certified_probes'] != 0 or buffer['model_peak_requested_bytes'] != 0:
                raise RuntimeError('Buffer-only attribution control charged or used a learned model')
            if buffer['initial_training_charged'] is not False:
                raise RuntimeError('Buffer-only attribution control charged initial model training')
            if buffer['certified_probes'] != buffer['additional_captured_key_proofs']:
                raise RuntimeError('Buffer-only proof attribution is inconsistent')
            if not 0 <= buffer['certified_probes'] <= buffer['probes']:
                raise RuntimeError('Invalid buffer-only proof count')
            for cost in ('startup_reads', 'rebuild_reads', 'delta_reads', 'delta_writes'):
                if any(buffer[cost][unit] != 0 for unit in ('pages', 'requests', 'bytes')):
                    raise RuntimeError('Buffer-only control has unexpected maintenance I/O')
            preserve_fields(before[(layout, profile, 'direct_cold')]['direct_baseline'],
                            buffer['direct_baseline'], 'buffer_only.direct_baseline')
    preserve_fields(old['maintenance_timeline'], new['maintenance_timeline'], 'maintenance_timeline')
    return dict(status='PASS', original_scenarios_unchanged=32, added_scenarios=24,
                exact_trace_sha256=trace_sha256, learned_model_coverage_unchanged=True,
                original_cost_fields_unchanged=True)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--baseline-root', type=Path, required=True)
    parser.add_argument('--simulator', type=Path, required=True)
    parser.add_argument('--output-root', type=Path, required=True)
    args = parser.parse_args()
    repository = Path(__file__).resolve().parents[2]
    baseline = args.baseline_root.resolve(strict=True)
    simulator_source = args.simulator.resolve(strict=True)
    if simulator_source != repository/'bench/relational/research_learned_disk_simulation.py':
        raise RuntimeError('Use the repository simulator source that this runner seals')
    original_status = read(baseline/'status.json')
    if original_status.get('status') != 'PASS' or original_status.get('state') != 'COMPLETE' or original_status.get('completed_cases') != 12:
        raise RuntimeError('A complete PASS 12-trace baseline is required')
    original_manifest = read(baseline/'manifest.json')
    original_identity = original_manifest['identity']
    original_sealed = baseline/'sealed-inputs'
    if base.sha256(original_sealed/'research_learned_disk_trace') != original_identity['binary_sha256']:
        raise RuntimeError('Frozen baseline exporter binary changed')
    for name, expected in original_identity['sources'].items():
        if base.sha256(original_sealed/name) != expected:
            raise RuntimeError(f'Frozen baseline source changed: {name}')
    if base.sha256(original_sealed/'data/public_suffix_list.dat') != original_identity['corpus']['sha256']:
        raise RuntimeError('Frozen baseline corpus changed')
    if base.sha256(original_sealed/'data/publicsuffix-copyright') != original_identity['corpus']['license_sha256']:
        raise RuntimeError('Frozen baseline corpus license changed')
    accepted_paths = sorted(baseline.glob('*/accepted.json'))
    if len(accepted_paths) != 12:
        raise RuntimeError('Expected exactly 12 baseline accepted traces')
    cases = []
    for path in accepted_paths:
        accepted = read(path)
        if accepted['config'] not in original_manifest['matrix']:
            raise RuntimeError('Baseline configuration differs from its manifest')
        trace = path.parent/'trace.jsonl'
        expected_sha = accepted['trace']['sha256']
        if base.sha256(trace) != expected_sha or accepted['result']['trace_sha256'] != expected_sha:
            raise RuntimeError(f'Frozen trace changed: {trace}')
        cases.append(dict(run_id=accepted['run_id'],config=accepted['config'],trace_path=str(trace),
                          trace_sha256=expected_sha,baseline_accepted_path=str(path),
                          baseline_accepted_sha256=base.sha256(path),baseline_result=accepted['result']))
    output = args.output_root.resolve()
    output.mkdir(parents=True, exist_ok=True)
    if any(output.iterdir()):
        raise RuntimeError(f'Refusing to overwrite nonempty replay packet: {output}')
    sealed = output/'sealed-inputs'
    sealed.mkdir()
    source_hashes = {}
    for name in SOURCES:
        target = sealed/name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(repository/name, target)
        source_hashes[name] = base.sha256(target)
    for name in ('manifest.json','status.json','summary.json'):
        shutil.copy2(baseline/name, sealed/('baseline-' + name))
    simulator = sealed/'bench/relational/research_learned_disk_simulation.py'
    manifest = dict(schema='learned-disk-capture-replay-manifest-v1',created_utc=base.utc(),
        baseline_root=str(baseline),baseline_identity=original_identity,
        baseline_manifest_sha256=base.sha256(baseline/'manifest.json'),sources=source_hashes,
        runner=base.process_identity(os.getpid()),host=base.host_metadata(repository),
        matrix=[{k:v for k,v in case.items() if k!='baseline_result'} for case in cases],
        external_exclusive_lock_required=base.LOCK_PATH,engine_configuration_changed=False,
        native_exporter_invoked=False,model_training_repeated=False,
        scope='Replay frozen proof traces with two learned-model plus captured-full-key answer strategies and an exact pending-buffer-only attribution control; all original 32 scenarios must retain their exact fields/costs.',
        limits='Captured keys are already charged full-key storage. Native transactional visibility, lookup CPU and synchronization remain unimplemented; selective reconstruction still needs the uncharged oracle locator.')
    base.write_json(output/'manifest.json',manifest,immutable=True)
    current=dict(state='RUNNING',started_utc=base.utc(),runner=base.process_identity(os.getpid()),
                 total_cases=12,completed_cases=0,scope='simulation replay only')
    base.write_json(output/'status.json',current)
    records=[]
    time_format=('{"peak_rss_kib":%M,"user_cpu_seconds":%U,"system_cpu_seconds":%S,'
                 '"elapsed_seconds":%e,"major_faults":%F,"minor_faults":%R,'
                 '"voluntary_context_switches":%w,"involuntary_context_switches":%c,"exit_code":%x}')
    try:
        for case in cases:
            for name, expected in source_hashes.items():
                if base.sha256(sealed/name) != expected:
                    raise RuntimeError(f'Sealed replay source changed: {name}')
            trace=Path(case['trace_path'])
            if base.sha256(trace)!=case['trace_sha256'] or base.sha256(Path(case['baseline_accepted_path']))!=case['baseline_accepted_sha256']:
                raise RuntimeError('Frozen baseline trace/result changed before replay')
            run_dir=output/case['run_id'];run_dir.mkdir()
            result_path=run_dir/'result.json';usage_path=run_dir/'resource-usage.json'
            command=['/usr/bin/time','-f',time_format,'-o',str(usage_path),sys.executable,str(simulator),
                     '--trace',str(trace),'--output',str(result_path)]
            base.write_json(run_dir/'manifest.json',dict(case={k:v for k,v in case.items() if k!='baseline_result'},
                                                       command=command,created_utc=base.utc()),immutable=True)
            before=time.monotonic()
            with (run_dir/'stdout.log').open('x') as stdout,(run_dir/'stderr.log').open('x') as stderr:
                process=subprocess.Popen(command,cwd=sealed,stdout=stdout,stderr=stderr)
                current.update(current_run_id=case['run_id'],current_config=case['config'],current_started_utc=base.utc(),
                               current_process=base.process_identity(process.pid))
                base.write_json(output/'status.json',current)
                print(json.dumps(dict(event='case_started',run_id=case['run_id'],pid=process.pid)),flush=True)
                last_status=last_progress=time.monotonic()
                while process.poll() is None:
                    time.sleep(.25);now=time.monotonic()
                    if now-last_status>=2:
                        current.update(current_elapsed_seconds=now-before,current_process=base.process_identity(process.pid),updated_utc=base.utc())
                        base.write_json(output/'status.json',current);last_status=now
                    if now-last_progress>=40:
                        print(json.dumps(dict(event='case_progress',run_id=case['run_id'],elapsed_seconds=now-before)),flush=True)
                        last_progress=now
            elapsed=time.monotonic()-before
            if process.returncode:
                raise RuntimeError(f"Replay {case['run_id']} exited {process.returncode}; inspect {run_dir/'stderr.log'}")
            result=read(result_path);usage=read(usage_path)
            if usage.get('exit_code')!=0:raise RuntimeError('Nonzero GNU time exit receipt')
            if base.sha256(trace)!=case['trace_sha256']:raise RuntimeError('Trace changed during replay')
            comparison=validate_replay(case['baseline_result'],result,case['trace_sha256'])
            record=dict(run_id=case['run_id'],config=case['config'],result=result,
                        resource_usage={'simulator':usage},elapsed_seconds=elapsed,
                        comparison=comparison,baseline_accepted_path=case['baseline_accepted_path'],
                        baseline_accepted_sha256=case['baseline_accepted_sha256'],trace_path=str(trace),trace_sha256=case['trace_sha256'])
            base.write_json(run_dir/'accepted.json',record,immutable=True);records.append(record)
            current.update(completed_cases=len(records),last_completed_run_id=case['run_id'],updated_utc=base.utc())
            base.write_json(output/'status.json',current)
            print(json.dumps(dict(event='case_complete',run_id=case['run_id'],status='PASS',elapsed_seconds=elapsed)),flush=True)
        summary=base.summarize(records)
        summary.update(schema='learned-disk-capture-replay-summary-v1',original_scenarios_preserved=384,
                       added_scenarios=288,total_scenarios=672,native_exporter_invoked=False,model_training_repeated=False)
        summary['limitations'].append('The additional capture-answer strategies consume exact full-key storage already charged as a pending buffer; this does not establish compact learned-model coverage or native transactional visibility/CPU performance.')
        summary['limitations'].append('Selective reconstruction remains an optimistic bound with an unimplemented and uncharged exact locator.')
        base.write_json(output/'summary.json',summary,immutable=True)
        current.update(state='COMPLETE',status='PASS',finished_utc=base.utc(),current_run_id=None,current_process=None,summary=str(output/'summary.json'))
        base.write_json(output/'status.json',current)
        print(json.dumps(dict(event='complete',status='PASS',cases=len(records),summary=str(output/'summary.json'))),flush=True)
        return 0
    except BaseException as error:
        current.update(state='FAILED',status='FAIL',finished_utc=base.utc(),error=repr(error))
        base.write_json(output/'status.json',current)
        raise


if __name__=='__main__':
    sys.exit(main())
