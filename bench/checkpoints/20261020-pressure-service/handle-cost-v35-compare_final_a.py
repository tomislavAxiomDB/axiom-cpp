#!/usr/bin/env python3
"""Read completed v35/v32 A packets and print JSON; never write results or control a run.

Usage after lifecycle completion: ./compare_final_a.py > final-a-comparison.json
No result is emitted for an incomplete candidate. Independent of sealed launch tooling.
"""
import collections
import datetime
import hashlib
from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True
P = Path(__file__).resolve().parent
R = P.parent
BASE = R / 'pipeline-profile-v32/full5b/a5b'
CANDIDATE = P / 'a5b'


def definitions(name, digest, marker):
    """Reuse existing parsers, stopping before their old candidate-specific execution."""
    path = R / 'pipeline-both-2x-v34' / name
    source = path.read_bytes()
    assert hashlib.sha256(source).hexdigest() == digest, 'comparison helper changed: ' + name
    text = source.decode()
    assert text.count(marker) == 1
    namespace = {'__file__': str(path)}
    exec(compile(text.split(marker)[0], str(path), 'exec'), namespace)
    return namespace


def retained_window(retained, start, end):
    lo = max(start, retained.resource[0]['time'])
    hi = min(end, retained.resource[-1]['time'])
    if hi <= lo:
        return {'state': 'NO_RETAINED_COVERAGE', 'requested_unix_seconds': [start, end]}
    a, b = retained.resource_at(lo), retained.resource_at(hi)
    return {'state': 'SAMPLED', 'requested_unix_seconds': [start, end],
            'covered_unix_seconds': [lo, hi], 'covered_seconds': hi - lo,
            'omitted_start_seconds': lo - start, 'omitted_end_seconds': end - hi,
            'start_bracket': a['sample_bracket_seconds'], 'end_bracket': b['sample_bracket_seconds'],
            **{key: b['values'][key] - a['values'][key] for key in a['values']}}


def sampled_routing(rows, when):
    selected = min(rows, key=lambda row: abs(row['unix_ms'] / 1000 - when))
    stable = [row for row in rows if row['unix_ms'] / 1000 <= when and
              row.get('physical_accounting_valid') == 1 and row.get('route_memory_accounting_stable') == 1]
    def summarize(row):
        keys = ['sequence', 'unix_ms', 'elapsed_ms', 'exact', 'physical_accounting_valid',
                'route_memory_accounting_stable', 'fence_accounting_stable', 'bucket_metadata_accounting_stable',
                'entries', 'accounting_entries', 'duplicate_entries', 'staging_entries', 'retiring_entries', 'migrating',
                'bytes_without_fences', 'bytes_with_fences', 'bpe_without_fences', 'fence_bpe_physical',
                'bpe_with_fences', 'rinne_rss_bytes', 'topology_allocation_bytes', 'buffer_cap_bytes',
                'chunk_segment_allocation_bytes', 'attached_segments', 'useful_segments', 'segment_bytes',
                'logical_capacity_bits_per_route', 'logical_fence_bits_per_route']
        return {**{key: row.get(key) for key in keys}, 'offset_seconds': row['unix_ms'] / 1000 - when}
    return {'nearest': summarize(selected), 'latest_stable_at_or_before': summarize(stable[-1]) if stable else None}


def geometry_events(path, fields):
    phase = 'load' if path.name == 'run.log' else 'reopen'
    heartbeat = None
    counts = collections.Counter()
    events, incoming, pending, incomplete = [], [], {}, []
    for number, line in enumerate(path.open(), 1):
        if line.startswith('Load runtime(sec):'):
            phase, heartbeat = 'A', None
        elif line.startswith('Run runtime(sec):'):
            phase = 'cleanup' if path.name == 'run.log' else 'reopen_cleanup'
        if re.match(r'^\d{4}-\d\d-\d\d .* sec: \d+ operations;', line):
            heartbeat = line.strip()
        if line.startswith('[trl-active-incoming] '):
            row = fields(line)
            if isinstance(row.get('level'), int) and row['level'] >= 6:
                incoming.append({'line': number, 'phase': phase, **row, 'preceding_heartbeat': heartbeat})
        if line.startswith(('[trl-lazy-widen-begin] ', '[trl-lazy-narrow-begin] ')):
            row = fields(line)
            if not all(key in row for key in ('level', 'from', 'to', 'parents')):
                incomplete.append(number)
                continue
            try:
                old_q, old_r = map(int, str(row['from']).split('/'))
                new_q, new_r = map(int, str(row['to']).split('/'))
            except ValueError:
                incomplete.append(number)
                continue
            counts[(phase, old_q, new_q)] += 1
            event = {'line': number, 'phase': phase, 'tag': line.split(']', 1)[0] + ']',
                     **row, 'old_q': old_q, 'new_q': new_q,
                     'preceding_heartbeat': heartbeat, 'completion': None}
            if row['level'] in pending:
                pending[row['level']]['completion_ambiguous'] = True
            pending[row['level']] = event
            if old_q != new_q and (old_q >= 30 or new_q >= 30):
                events.append(event)
        elif line.startswith('[trl-lazy-widen-complete] '):
            row = fields(line)
            event = pending.pop(row.get('level'), None)
            if event is not None and row.get('parents') == event['parents']:
                event['completion'] = {'line': number, 'phase': phase, **row}
    return {'source': str(path),
            'begin_counts': [{'phase': phase, 'old_q': old, 'new_q': new, 'count': count}
                             for (phase, old, new), count in sorted(counts.items())],
            'large_geometry_transitions': events,
            'q30_to_31': [event for event in events if event['old_q'] == 30 and event['new_q'] == 31],
            'deep_incoming_targets': incoming, 'unparsed_begin_lines': incomplete,
            'interpretation': 'Incoming target-bsp is a requested geometry; begin/complete records establish actual transitions. Only complete anchored records are parsed; interleaved logs may omit evidence.'}


def main():
    # These functions contain no queries or writes. Do not run old report copying,
    # candidate-specific assertions, observer loops, or acceptance policies.
    helpers = definitions('finalize_a_comparison.py',
        '2922ed375c3c2f52d6969e041fa1e6ff895de1d185e0c5b03a6accde21b8227b', '\nb=arm(BASE);c=arm(CAND)\n')
    observer = definitions('observe_milestones.py',
        '909293019644e938a9657cf5157ca59d48974769d8c80419ab36afabd1beffd4', '\ncontrol=Retained(CONTROL);control.update();candidate=Retained(CANDIDATE)\n')
    read, delta, fields = helpers['read'], helpers['delta'], helpers['fields']
    for packet in (BASE, CANDIDATE):
        required = ['summary.json', 'native-result.json', 'reopen-native-result.json', 'run-status.json', 'archive.json', 'deletion.json']
        missing = [name for name in required if not (packet / name).exists()]
        if missing:
            raise SystemExit('NOT_READY: ' + str(packet) + ': missing ' + ', '.join(missing))
        assert read(packet / 'run-status.json')['state'] == 'PASS', 'lifecycle incomplete'
        assert read(packet / 'run-status.json')['permission_restore'] == 'PASS'
        assert read(packet / 'summary.json')['reopen'] == 'PASS'
        assert read(packet / 'archive.json')['state'] == 'VERIFIED'
        assert read(packet / 'deletion.json')['state'] == 'PASS'

    b, c = helpers['arm'](BASE), helpers['arm'](CANDIDATE)
    assert b['configuration'] == c['configuration'], 'configuration differs from the original 1x control'
    bp, cp = read(BASE / 'plan.json'), read(CANDIDATE / 'plan.json')
    assert bp['environment'] == cp['environment']
    normalized = [str(arg).replace(str(CANDIDATE), str(BASE)).replace(cp['namespace'], bp['namespace']) for arg in cp['argv']]
    normalized[0] = bp['argv'][0]
    assert normalized == bp['argv'], 'benchmark command differs beyond binary/namespace/output paths'
    metrics = {}
    for arm in (b, c):
        assert arm['summary']['phases']['load']['operations'] == 5_000_000_000
        assert arm['summary']['phases']['run']['operations'] == 1_000_000_000
        assert arm['native']['returncode'] == arm['reopen']['returncode'] == 0
        packet = Path(arm['packet'])
        retained = observer['Retained'](packet)
        retained.update()
        load_start, run_start = retained.start('load'), retained.start('run')
        load_end = load_start + arm['summary']['phases']['load']['seconds']
        run_end = run_start + arm['summary']['phases']['run']['seconds']
        cleanup_end = run_end + arm['summary']['phases']['run']['cleanup_seconds']
        arm['sampled_phase_work'] = {name: retained_window(retained, start, end)
            for name, start, end in [('load', load_start, load_end), ('A', run_start, run_end), ('cleanup', run_end, cleanup_end)]}
        arm['sampled_phase_rss'] = {}
        for name, start, end in [('load', load_start, load_end), ('A', run_start, run_end), ('cleanup', run_end, cleanup_end)]:
            rows = [row for row in retained.mem if start <= row['unix_ms'] / 1000 <= end]
            arm['sampled_phase_rss'][name] = {'sample_count': len(rows),
                'max_sampled_physical_rss_kib': max((row['physical_rss_kib'] for row in rows), default=None),
                'max_sampled_vmrss_kib': max((max(row['vmrss_before_kib'], row['vmrss_after_kib']) for row in rows), default=None),
                'process_cumulative_hwm_at_last_phase_sample_kib': rows[-1]['vmhwm_kib'] if rows else None}
        arm['routing_samples_at_phase_end'] = {name: sampled_routing(retained.route, when)
                                              for name, when in [('load', load_end), ('A', run_end), ('cleanup', cleanup_end)]}
        arm['geometry_events'] = {phase: geometry_events(packet / log, fields)
                                   for phase, log in [('native', 'run.log'), ('reopen', 'reopen-run.log')]}
        arm['native_tiers'] = helpers['tags'](packet / 'run.log', 'axiom-tiers')
        arm['derived'] = {
            'A_with_cleanup_ops_s': 1e9 / (arm['summary']['phases']['run']['seconds'] + arm['summary']['phases']['run']['cleanup_seconds']),
            'native_cpu_seconds': arm['native']['user_seconds'] + arm['native']['system_seconds'],
            'reopen_cpu_seconds': arm['reopen']['user_seconds'] + arm['reopen']['system_seconds'],
            'native_plus_reopen_seconds': arm['native']['elapsed_seconds'] + arm['reopen']['elapsed_seconds'],
            'native_plus_reopen_cpu_seconds': sum(arm[phase][key] for phase in ('native', 'reopen') for key in ('user_seconds', 'system_seconds')),
            'sampled_native_plus_reopen_read_bytes': arm['resources']['read_bytes'] + arm['reopen_resources']['read_bytes'],
            'sampled_native_plus_reopen_write_bytes': arm['resources']['write_bytes'] + arm['reopen_resources']['write_bytes'],
        }
    for phase in ('load', 'run'):
        for key in ('seconds', 'ops_s'):
            metrics[phase + '_' + key] = delta(c['summary']['phases'][phase][key], b['summary']['phases'][phase][key])
    metrics['cleanup_seconds'] = delta(c['summary']['phases']['run']['cleanup_seconds'], b['summary']['phases']['run']['cleanup_seconds'])
    for phase in ('native', 'reopen'):
        for key in ('elapsed_seconds', 'user_seconds', 'system_seconds', 'peak_rss_kib'):
            metrics[phase + '_' + key] = delta(c[phase][key], b[phase][key])
    for key in c['derived']:
        metrics[key] = delta(c['derived'][key], b['derived'][key])
    routing_comparison = {}
    for phase in ('native', 'reopen'):
        route_key, fpr_key = phase + '_routing_memory', phase + '_routing_fpr'
        bm, cm = b[route_key][-1:] or [None], c[route_key][-1:] or [None]
        bf, cf = b[fpr_key][-1:] or [None], c[fpr_key][-1:] or [None]
        routing_comparison[phase] = {
            'physical_memory_and_population': {key: delta(cm[0][key], bm[0][key])
                for key in ('physical_routes', 'distinct_hashes', 'bytes_without_fences', 'bytes_with_fences',
                            'bpe_without_fences', 'fence_bpe_physical', 'bpe_with_fences', 'rinne_rss_bytes',
                            'topology_allocation_bytes', 'buffer_cap_bytes', 'chunk_segment_allocation_bytes')
                if bm[0] is not None and cm[0] is not None and key in bm[0] and key in cm[0]},
            'query_fpr': delta(cf[0]['query_fpr'], bf[0]['query_fpr']) if bf[0] and cf[0] else None,
            'native_gap_filled_by_reopen': False}
    report = {'schema': 'retained-handle-cost-A-comparison-v1', 'state': 'COMPLETED_MEASUREMENTS_NO_PERFORMANCE_ACCEPTANCE',
        'created_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(), 'configuration_changes': {},
        'candidate_binding': read(P / 'candidate-binding.json'),
        'control_engine': {key: read(R / 'pipeline-profile-v32/benchmark-build.json')[key]
                           for key in ('binaries', 'source_manifest', 'qualification')},
        'metrics_candidate_minus_control': metrics,
        'separate_terminal_routing_comparisons': routing_comparison,
        'latency_comparison_us': {op: {key: delta(c['latency_us'][op][key], b['latency_us'][op][key])
                                      for key in ('Avg', '90', '99', '99.9', '99.99', 'Max')} for op in ('READ', 'UPDATE')},
        'control': b, 'candidate': c,
        'measurement_limits': [
            'Whole native/reopen CPU and HWM are wait4 measurements. Phase CPU/device work uses existing sampled counters and heartbeat-derived boundaries; omitted startup/tail coverage is explicit.',
            'Device counters are device-wide. Load, A, and cleanup windows have roughly second-scale boundary uncertainty; whole native and reopen resource endpoints remain separately available.',
            'Routing samples are non-atomic. Entry/accounting/staging/retiring populations and stability flags are retained. Physical-route BPE and distinct-hash counts are not interchangeable denominators.',
            'Allocator handles already contribute to measured Rinne residency. No handle bytes are added to RSS, route numerator, or BPE. Allocation capacities and physical residency must not be summed.',
            'Native terminal routing-memory/FPR records can be absent when shutdown reports rollback-requires-reopen. Empty arrays mean unavailable; independently reconstructed reopen metrics cannot fill the native measurement gap.',
            'Incoming target-bsp alone is not a completed split. Actual q30-to31 begin/completion records, all large transitions, final level populations, FPR and physical memory must be assessed together.',
            'No workload-wide FPR history is available: final native/reopen negative probes cover their own reported states. Native live samples carry BPE but do not provide equivalent negative-query FPR probes.',
            'This compares one new A candidate against the retained original1x A control. It does not establish E/TX acceptance or repeat-run confidence intervals.'
        ]}
    report['candidate_profiling_intervals'] = []
    for relative in ('cpu-diagnosis/failed-process-attach/load-cpu-capture.json',
                     'cpu-diagnosis/load-cpu-capture.json'):
        path = P / relative
        if path.exists():
            receipt = read(path)
            report['candidate_profiling_intervals'].append({
                'source': str(path), 'sha256': hashlib.sha256(path.read_bytes()).hexdigest(),
                **{key: receipt.get(key) for key in ('state', 'returncode', 'start_utc', 'end_utc',
                    'elapsed_seconds', 'identity', 'scope', 'comparison_caveat')}})
    if report['candidate_profiling_intervals']:
        report['measurement_limits'].append(
            'Candidate load includes the user-requested profiling intervals recorded here; overhead was not independently measured or subtracted.')
    helpers['json'].dump(report, sys.stdout, indent=2)
    sys.stdout.write('\n')


if __name__ == '__main__':
    main()
