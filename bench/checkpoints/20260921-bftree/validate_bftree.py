#!/usr/bin/env python3
"""Validate completed Bf-Tree diagnostics or exact 5B A-F workload results."""
import argparse
import collections
import json
import math
import pathlib
import re
import subprocess

OPERATIONS = dict(A=1000000000, B=1000000000, C=500000000,
                  D=1000000000, E=200000000, F=1000000000)
MIX = dict(A={'READ': .5, 'UPDATE': .5}, B={'READ': .95, 'UPDATE': .05},
           C={'READ': 1}, D={'READ': .95, 'INSERT': .05},
           E={'SCAN': .95, 'INSERT': .05}, F={'READ': 1, 'UPDATE': .5})
DEFAULT_MEMORY_PROFILE = 'buffer4g_rss7p3g'
LARGER_MEMORY_PROFILE = 'buffer8g_rss11p3g_20260921'
HIGH_MEMORY_PROFILE = 'buffer64g_rss67p3g_20260921'
HEADROOM_MEMORY_PROFILE = 'buffer64g_rss80g_20260921'
PAPER_MEMORY_PROFILE = 'buffer222g_rss236g_20260922'
MEMORY_PROFILES = {
    DEFAULT_MEMORY_PROFILE: (4 * 1024**3, int(7.3 * 1024**3)),
    # User authorized an 8 GiB buffer. Preserve the previous non-buffer
    # allowance; this is a safety ceiling, not a predicted or matched RSS.
    LARGER_MEMORY_PROFILE: (8 * 1024**3, int(7.3 * 1024**3) + 4 * 1024**3),
    # Explicit 64 GiB replacement authorized 2026-09-21T21:40:55Z.
    # Keep the same 3.3 GiB non-buffer allowance, not an equal-RSS tier.
    HIGH_MEMORY_PROFILE: (64 * 1024**3, int(7.3 * 1024**3) + 60 * 1024**3),
    # Explicit watchdog-only headroom increase authorized at 22:17:24Z.
    # The native buffer remains 64 GiB; report measured HWM, not this ceiling.
    HEADROOM_MEMORY_PROFILE: (64 * 1024**3, 80 * 1024**3),
    # User-approved aligned capacity support and paper-ratio experiment.
    # The RSS ceiling is safety headroom, not a prediction or measured RSS.
    PAPER_MEMORY_PROFILE: (222 * 1024**3, 236 * 1024**3),
}


def validate_mix(letter, transactions, total, counts):
    require(set(counts) == set(MIX[letter]), 'unexpected workload operation types')
    require(total == transactions + (counts.get('UPDATE', 0) if letter == 'F' else 0),
            'transaction/call count mismatch')
    for operation, fraction in MIX[letter].items():
        expected = transactions * fraction
        require(counts[operation] == transactions if fraction == 1 else
                abs(counts[operation] - expected) < max(1, transactions / 100),
                'incorrect workload ' + letter + ' mix')


def require(ok, message):
    if not ok:
        raise ValueError(message)


def check(root, verify_hashes=True, summary_override=None):
    spec = json.loads((root / 'spec.json').read_text())
    summary = summary_override if summary_override is not None else json.loads((root / 'summary.json').read_text())
    require(spec['kind'] in ('pilot', 'trial', 'screen', 'tuning', 'workload') and summary['validation'] == 'PASS', 'no completed run')
    records = spec.get('records', 100000000)
    transactions = spec.get('transactions', 10000000)
    clients = spec.get('clients', 96)
    letter = spec.get('workload', 'A')
    scored = spec['kind'] == 'workload'
    wal_enabled = spec.get('wal_enabled', True)
    require(type(wal_enabled) is bool, 'WAL enabled must be boolean')
    memory_profile = spec.get('memory_profile', DEFAULT_MEMORY_PROFILE)
    require(memory_profile in MEMORY_PROFILES, 'unknown memory profile')
    buffer_bytes, rss_limit_bytes = MEMORY_PROFILES[memory_profile]
    require(spec.get('buffer_bytes', 4294967296) == buffer_bytes, 'incorrect native buffer budget')
    if memory_profile != DEFAULT_MEMORY_PROFILE:
        require(scored and letter == 'A' and wal_enabled is False,
                'larger memory profile is authorized only for WAL-off 5B A')
    diagnostic_pair_bytes = spec.get('diagnostic_pair_bytes')
    require(diagnostic_pair_bytes in (None, 32), 'unsupported record-size diagnostic')
    require(diagnostic_pair_bytes is None or spec['kind'] == 'screen',
            'small-record diagnostic cannot be a scored comparison')
    final_snapshot = spec.get('snapshot_on_close', True)
    require(letter in OPERATIONS, 'unknown workload')
    if scored:
        require(records == 5000000000 and transactions == OPERATIONS[letter] and clients == 96,
                'incorrect scored scale/client count')
        require(final_snapshot is False and spec['wal_backend'] == 'Std', 'incorrect scored I/O/snapshot policy')
        require(spec['rss_limit_bytes'] == rss_limit_bytes, 'incorrect process-RSS budget')
    elif spec['kind'] in ('screen', 'tuning'):
        require(letter == 'A' and (records, transactions) ==
                ((200000000, 20000000) if spec['kind'] == 'screen' else (500000000, 50000000)),
                'unsupported tuning scale')
        require(final_snapshot is False and spec['snapshot_support'] is False and
                spec['wal_backend'] == 'Std', 'incorrect tuning snapshot/WAL policy')
        require(spec['rss_limit_bytes'] == int(7.3 * 1024**3), 'incorrect tuning RSS budget')
    else:
        require(letter == 'A' and (records, transactions) == ((20000000, 5000000)
                if spec['kind'] == 'trial' else (100000000, 10000000)), 'unsupported diagnostic scale')
    require(clients in (8, 16, 32, 64, 96), 'unsupported client count')
    if verify_hashes:
        subprocess.run(['sha256sum', '--check', '--quiet', 'completed-results.sha256'], cwd=root, check=True)
    text = (root / 'run.log').read_text()
    require(not re.search(r'panicked at|BFTREE_UNCLEAN_CLOSE|terminate called|Assertion .*failed|'
                          r'No space left on device|Segmentation fault|Database .* failed', text), 'fatal log diagnostic')
    scalars = collections.defaultdict(list)
    finals, phase, order = {}, None, []
    for line in text.splitlines():
        metric = re.fullmatch(r'((?:Load|Run) (?:threads|runtime\(sec\)|throughput\(ops/sec\)|'
                              r'operations\(ops\)|cleanup\(sec\))|Load-to-run transition\(sec\)): (\S+)', line)
        if metric:
            scalars[metric[1]].append(float(metric[2]))
        if line.startswith('Load threads:'):
            phase = 'Load'
            order.append(phase)
        elif line.startswith('Run threads:'):
            phase = 'Run'
            order.append(phase)
        blocks = re.findall(r'\[([A-Z_-]+): Count=([0-9]+)([^\]]*)\]', line)
        require(all(not op.endswith(('_FAILED', '-FAILED')) or int(count) == 0
                    for op, count, _ in blocks), 'failed operation')
        beat = re.search(r'[0-9]+ sec: ([0-9]+) operations;', line)
        if beat:
            counts = {op: int(count) for op, count, _ in blocks}
            require(len(counts) == len(blocks) and sum(counts.values()) == int(beat[1]), 'heartbeat count mismatch')
            finals[phase] = (int(beat[1]), counts, line)
    require(order == ['Load', 'Run'], 'unexpected phase sequence')

    def scalar(name, positive=False):
        require(len(scalars[name]) == 1, 'missing/duplicate ' + name)
        value = scalars[name][0]
        require(math.isfinite(value) and (value > 0 if positive else value >= 0), 'invalid ' + name)
        return value

    metrics = {}
    for phase, count in (('Load', records), ('Run', transactions)):
        for key in ('threads', 'operations(ops)', 'runtime(sec)', 'throughput(ops/sec)'):
            name = phase + ' ' + key
            metrics[name] = scalar(name, True)
        require(metrics[phase + ' threads'] == clients, 'client count')
        require(metrics[phase + ' operations(ops)'] == count, 'phase transaction count')
        if phase == 'Load':
            require(finals[phase][0] == count, 'load operation count')
        require(abs(metrics[phase + ' runtime(sec)'] * metrics[phase + ' throughput(ops/sec)'] / count - 1) < .0001,
                'throughput arithmetic')
    for name in ('Load-to-run transition(sec)', 'Run cleanup(sec)'):
        metrics[name] = scalar(name)
    require(not scalars['Load cleanup(sec)'], 'unexpected load close')
    require(finals['Load'][1] == {'INSERT': records}, 'load histogram')
    counts = finals['Run'][1]
    validate_mix(letter, transactions, finals['Run'][0], counts)
    stats = re.findall(r'^BFTREE_STATS reads=([0-9]+) missing=([0-9]+) puts=([0-9]+) scans=([0-9]+) '
                       r'deletes=([0-9]+) clean_snapshot=(true|false) errors=0$', text, re.M)
    require(len(stats) == 1 and tuple(map(int, stats[0][:5])) ==
            (counts.get('READ', 0), 0, records + counts.get('UPDATE', 0) + counts.get('INSERT', 0),
             counts.get('SCAN', 0), 0) and stats[0][5] == str(final_snapshot).lower(),
            'native operation accounting/final snapshot')
    configs = re.findall(r'^BFTREE_CONFIG (.*)$', text, re.M)
    require(len(configs) == 1, 'missing/duplicate native configuration')
    config = dict(item.split('=', 1) for item in configs[0].split())
    wal_backend = spec.get('wal_backend', 'StdDirect')
    require(wal_backend in ('Std', 'StdDirect'), 'unknown WAL backend')
    data_backend = spec.get('data_backend', 'StdDirect')
    require(data_backend in ('StdDirect', 'IoUringBlocking', 'IoUringPolling'), 'non-direct data backend')
    require(spec['native_patches'] in (['scan_clean_mini_base'],
            ['scan_clean_mini_base', 'thread_local_io_rings'],
            ['scan_clean_mini_base', 'thread_local_io_rings', 'aligned_buffer_capacity']),
            'unrecorded native patch set')
    if memory_profile == PAPER_MEMORY_PROFILE:
        require('aligned_buffer_capacity' in spec['native_patches'], 'non-power-of-two capacity patch missing')
    expected = dict(commit=spec['upstream_commit'], patches=','.join(spec['native_patches']),
        buffer_bytes=str(buffer_bytes), page_bytes=str(spec.get('page_bytes', 16384)),
        wal='enabled' if wal_enabled else 'disabled',
        wal_segment_bytes=str(spec.get('wal_segment_bytes', 32768)),
        wal_flush_us=str(spec.get('wal_flush_us', 10)), wal_commit='wait_for_write' if wal_enabled else 'none',
        wal_fsync_per_commit='false',
        data_backend=data_backend, wal_backend=wal_backend,
        snapshot_on_close=str(final_snapshot).lower(), snapshot_backend='Std',
        crash_wal_recovery='upstream_incomplete' if wal_enabled else 'disabled',
        path=spec['database'])
    if 'wal_backend' in spec:
        expected.update(data_direct_io='true', wal_direct_io=str(wal_enabled and wal_backend == 'StdDirect').lower())
    else:
        expected['direct_io'] = 'true'  # Preserve validation of frozen earlier controls.
    if 'snapshot_support' in spec:
        expected['snapshot_support'] = str(spec['snapshot_support']).lower()
    if 'min_record_bytes' in spec:
        require(spec.get('page_bytes', 16384) in (16384, 32768) and
                spec.get('page_bytes', 16384) // 4096 <= spec['min_record_bytes'] <= (diagnostic_pair_bytes or 142) and
                142 <= spec['max_record_bytes'] <= 2048,
                'invalid native record-size bounds')
        expected.update(min_record_bytes=str(spec['min_record_bytes']),
                        max_record_bytes=str(spec['max_record_bytes']))
    if diagnostic_pair_bytes is not None:
        expected.update(diagnostic_pair_bytes='32', field_payload_bytes='10')
    preallocate_bytes = spec.get('preallocate_bytes', 0)
    if 'preallocate_bytes' in spec:
        require(type(preallocate_bytes) is int and (preallocate_bytes == 0 or
                4096 + spec.get('page_bytes', 16384) <= preallocate_bytes < 2**63 and preallocate_bytes % 4096 == 0),
                'invalid data reservation')
        expected['preallocate_bytes'] = str(preallocate_bytes)
    reservations = re.findall(r'^BFTREE_PREALLOCATE bytes=([0-9]+) initial_bytes=([0-9]+) '
                              r'allocated_bytes=([0-9]+) seconds=(\S+)$', text, re.M)
    if preallocate_bytes:
        require(len(reservations) == 1, 'missing/duplicate startup preallocation')
        reserved, initial, allocated, seconds = reservations[0]
        require(int(reserved) == preallocate_bytes and int(initial) == 4096 + spec.get('page_bytes', 16384) and
                int(allocated) >= preallocate_bytes and math.isfinite(float(seconds)) and float(seconds) >= 0,
                'incorrect startup preallocation')
        require(summary['storage']['database']['bytes'] == preallocate_bytes and
                summary['storage']['database']['allocated_bytes'] >= preallocate_bytes,
                'data reservation exhausted or incomplete')
    else:
        require(not reservations, 'unrequested preallocation')
    require(config == expected, 'native configuration mismatch')
    if 'timer_slack_ns' in spec:
        tracked = dict(line.split('=', 1) for line in (root / 'tracked-service.status').read_text().splitlines())
        require(tracked.get('timer_slack_ns') == str(spec['timer_slack_ns']), 'timer slack mismatch')
    for phase in ('load', 'run'):
        io = json.loads((root / ('native-io-' + phase + '.json')).read_text())
        require(io['validation'] == 'PASS' and not io['mappings'] and
                {d['role'] for d in io['descriptors']} == ({'data', 'wal'} if wal_enabled else {'data'}),
                'missing direct-I/O evidence')
        require(io.get('wal_enabled', True) == wal_enabled, 'incorrect observed WAL policy')
        require(all(bool(d['flags'] & 0x4000) == (d['role'] == 'data' or wal_backend == 'StdDirect')
                    and d['bytes'] > 0 for d in io['descriptors']), 'incorrect data/WAL backend')
    snap = re.findall(r'^BFTREE_SNAPSHOT_DONE seconds=(\S+)$', text, re.M)
    if final_snapshot:
        require(len(snap) == 1 and 0 < float(snap[0]) <= metrics['Run cleanup(sec)'] + .01, 'snapshot cleanup accounting')
    else:
        require(not snap and text.count('BFTREE_CLOSE_BEGIN\n') == 1 and
                text.count('BFTREE_SNAPSHOT_SKIPPED reason=explicit_disposable_benchmark\n') == 1,
                'final snapshot was not explicitly omitted')
        require('database.snapshot' not in summary['storage'] and
                not pathlib.Path(spec['database'] + '.snapshot').exists(), 'unexpected snapshot file')
    memory = None
    if 'wal_backend' in spec:
        memory = json.loads((root / 'memory-summary.json').read_text())
        if (root / 'MEMORY-CAVEAT.md').exists():
            memory['ignored_raw_sample_fields'] = ['files.*.writeback']
            memory['measurement_caveat'] = 'See MEMORY-CAVEAT.md; independent cgroup writeback is usable'
        required_phases = {'load', 'run', 'cleanup'} if final_snapshot else {'load', 'run'}
        require(memory['samples'] > 0 and required_phases <= set(memory['phase_sampled_peaks']),
                'incomplete memory accounting')
        require(memory['whole_service_kernel_peak_bytes'] >= summary['steps'][0]['hwm_kib'] * 1024,
                'service memory peak below native RSS peak')
        if spec.get('memory_limit_bytes'):
            require(memory['configured_memory_max'] == str(spec['memory_limit_bytes']) and
                    memory['configured_swap_max'] == '0' and memory['memory_events'].get('oom', 0) == 0 and
                    memory['memory_events'].get('oom_kill', 0) == 0, 'RAM budget/OOM validation failed')
    if scored or spec['kind'] in ('screen', 'tuning'):
        require(summary['steps'][0]['hwm_kib'] * 1024 <= spec['rss_limit_bytes'], 'process RSS exceeded budget')
        require(memory['configured_memory_max'] == 'max', 'whole-service RAM was incorrectly capped')
        require(set(summary['storage']) == ({'database', 'database.wal'} if wal_enabled else {'database'}),
                'unexpected scored database files')
    if not wal_enabled:
        require(not pathlib.Path(spec['database'] + '.wal').exists(), 'disabled WAL file exists')
        require(all(p.get('wal_cached_bytes', 0) == 0 for p in memory['phase_sampled_peaks'].values()),
                'disabled WAL consumed cache')
    resources = {}
    timing = (root / 'run-time.log').read_text()
    for name in ('User time (seconds)', 'System time (seconds)', 'Maximum resident set size (kbytes)',
                 'Major (requiring I/O) page faults', 'Minor (reclaiming a frame) page faults'):
        values = re.findall(r'^\s*' + re.escape(name) + r': ([0-9.]+)$', timing, re.M)
        require(len(values) == 1, 'missing native resource metric ' + name)
        resources[name] = float(values[0])
    return dict(validation='PASS', scope='200M_LOAD_20M_A_32_BYTE_DIAGNOSTIC_ONLY' if diagnostic_pair_bytes else
                '5B_WORKLOAD' if scored else
                ('200M_LOAD_20M_A_SCREEN_ONLY' if spec['kind'] == 'screen' else
                 '500M_LOAD_50M_A_TUNING_ONLY' if spec['kind'] == 'tuning' else
                 'SMALL_DIAGNOSTIC_ONLY' if spec['kind'] == 'trial' else '100M_LOAD_10M_A_PILOT_ONLY'),
                engine='bftree', workload=letter, records=records, transactions=transactions, clients=clients,
                wal_backend=wal_backend, wal_enabled=wal_enabled, data_backend=data_backend,
                memory_profile=memory_profile, buffer_bytes=buffer_bytes,
                rss_limit_bytes=spec.get('rss_limit_bytes'),
                preallocate_bytes=preallocate_bytes,
                preallocate_seconds=float(reservations[0][3]) if reservations else 0,
                wal_segment_bytes=spec.get('wal_segment_bytes', 32768),
                wal_flush_us=spec.get('wal_flush_us', 10), timer_slack_ns=spec.get('timer_slack_ns', 50000),
                durability=spec['durability'], native_patches=spec['native_patches'], metrics=metrics,
                memory=memory,
                hwm_kib=summary['steps'][0]['hwm_kib'], storage=summary['storage'],
                workload_calls=counts, whole_process_resources=resources,
                final_workload_histogram=finals['Run'][2], snapshot_seconds=float(snap[0]) if snap else None,
                snapshot_on_close=final_snapshot,
                snapshot_support=spec.get('snapshot_support', True),
                min_record_bytes=spec.get('min_record_bytes', 4),
                max_record_bytes=spec.get('max_record_bytes', 2048),
                page_bytes=spec.get('page_bytes', 16384),
                logical_pair_bytes=diagnostic_pair_bytes or 142,
                warning=('WAL disabled; not a logged/durable comparison' if not wal_enabled else
                         'Native WAL crash replay incomplete; no final clean-reopenable snapshot' if not final_snapshot else
                         'Not a 5B result; native WAL crash replay incomplete; cleanup snapshot uses buffered I/O'))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    parser.add_argument('--record', action='store_true')
    args = parser.parse_args()
    result = check(args.root)
    output = json.dumps(result, indent=2) + '\n'
    if args.record:
        name = 'WORKLOAD-VALIDATION.json' if result['scope'] == '5B_WORKLOAD' else 'PILOT-VALIDATION.json'
        with (args.root / name).open('x') as stream:
            stream.write(output)
    print(output, end='')
