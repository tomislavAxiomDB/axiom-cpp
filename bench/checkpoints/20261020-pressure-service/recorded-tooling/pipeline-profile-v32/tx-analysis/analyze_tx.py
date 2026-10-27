#!/usr/bin/env python3
"""Read retained TX streams; never launch, signal, accept, or change a run.

baseline: cache the completed v23 evidence once. live: bounded resource tail.
final: parse the completed candidate streams once and compare with the cache.
All optional output files are restricted to this analyzer's own directory.
"""
import argparse
import collections
import datetime
import hashlib
import json
import os
from pathlib import Path
import re
import sys

sys.dont_write_bytecode = True
HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
BASELINE = ROOT / 'relational-durable-v23'
CANDIDATE = HERE.parent / 'followups/tx'
HZ = os.sysconf('SC_CLK_TCK')


def read(path):
    return json.loads(path.read_text()) if path.exists() else None


def receipt(path):
    if not path.exists():
        return None
    return dict(path=str(path), size_bytes=path.stat().st_size,
                sha256=hashlib.sha256(path.read_bytes()).hexdigest())


def rows(path, tail_bytes=None):
    if not path.exists():
        return [], dict(path=str(path), state='ABSENT')
    result, invalid = [], []
    with path.open('rb') as stream:
        size = os.fstat(stream.fileno()).st_size
        offset = max(0, size - tail_bytes) if tail_bytes else 0
        stream.seek(offset)
        if offset:
            stream.readline()  # Exclude only the leading partial row.
        for line_no, line in enumerate(stream, 1):
            try:
                result.append(json.loads(line))
            except json.JSONDecodeError:
                invalid.append(dict(line_in_capture=line_no,
                                    incomplete_tail=not line.endswith(b'\n')))
    return result, dict(path=str(path), file_size_bytes=size,
                        tail_limit_bytes=tail_bytes, parsed_rows=len(result),
                        invalid_rows=invalid)


def numeric_fields(text):
    return {k: int(v) for k, v in re.findall(r'^([A-Za-z_]+):\s*(\d+)', text, re.M)}


def compact_resource(row):
    status, io = numeric_fields(row['status']), numeric_fields(row['io'])
    return dict(ns=row['monotonic_ns'], utc=row['utc'], pid=row['pid'],
                start_ticks=row['start_ticks'], cpu_ticks=row['cpu_ticks'],
                rss_kib=status.get('VmRSS'), hwm_kib=status.get('VmHWM'), io=io,
                disk=row['device_stat'],
                threads={x['tid']: dict(name=x['name'], cpu_ticks=x['cpu_ticks'],
                                        schedstat=[int(v) for v in x['schedstat'].split()])
                         for x in row.get('threads', [])})


def resource_rows(path, live=False):
    # Stream the full file to avoid retaining /proc status and wchan strings.
    if live:
        raw, coverage = rows(path, 3_000_000)
        return [compact_resource(r) for r in raw], coverage
    if not path.exists():
        return [], dict(path=str(path), state='ABSENT')
    result, invalid = [], []
    with path.open() as stream:
        for line_no, line in enumerate(stream, 1):
            try:
                result.append(compact_resource(json.loads(line)))
            except json.JSONDecodeError:
                invalid.append(dict(line=line_no, incomplete_tail=not line.endswith('\n')))
    return result, dict(path=str(path), file_size_bytes=path.stat().st_size,
                       parsed_rows=len(result), invalid_rows=invalid)


def resource_window(data, start, end):
    selected = [r for r in data if start <= r['ns'] <= end]
    if len(selected) < 2:
        return dict(state='INSUFFICIENT_SAMPLES', samples=len(selected))
    a, b = selected[0], selected[-1]
    dt = (b['ns'] - a['ns']) / 1e9
    issues, gaps, names = [], [], collections.defaultdict(lambda: [0, 0])
    bad_counts = False
    for x, y in zip(selected, selected[1:]):
        gap = (y['ns'] - x['ns']) / 1e9
        if gap <= 0:
            issues.append(dict(utc=y['utc'], issue='non-increasing monotonic time'))
        if gap > 2.5:
            gaps.append(dict(utc=y['utc'], seconds=gap))
        if (x['pid'], x['start_ticks']) != (y['pid'], y['start_ticks']):
            raise ValueError('resource stream contains multiple native identities')
        for i in (0, 1, 2, 4, 5, 6):
            if y['disk'][i] < x['disk'][i]:
                bad_counts = True
                issues.append(dict(utc=y['utc'], issue='device count decreased', index=i))
        for i in (3, 7, 9, 10):
            if y['disk'][i] < x['disk'][i]:
                issues.append(dict(utc=y['utc'], issue='device time counter decreased', index=i,
                                   delta=y['disk'][i] - x['disk'][i]))
        for tid in x['threads'].keys() & y['threads'].keys():
            p, q = x['threads'][tid], y['threads'][tid]
            if p['name'] == q['name'] and q['cpu_ticks'] >= p['cpu_ticks']:
                names[q['name']][0] += (q['cpu_ticks'] - p['cpu_ticks']) / HZ
                if len(p['schedstat']) >= 2 and q['schedstat'][1] >= p['schedstat'][1]:
                    names[q['name']][1] += (q['schedstat'][1] - p['schedstat'][1]) / 1e9
    delta = [y - x for x, y in zip(a['disk'], b['disk'])]
    time_valid = not any('time counter' in x['issue'] for x in issues)
    device = dict(counts_valid=not bad_counts, time_counters_valid=time_valid,
                  counter_issues=issues, inflight_sample_mean=sum(x['disk'][8] for x in selected) / len(selected),
                  inflight_sample_max=max(x['disk'][8] for x in selected))
    if not bad_counts:
        device.update(read_bytes=delta[2] * 512, write_bytes=delta[6] * 512,
                      read_MB_s=delta[2] * 512 / 1e6 / dt, write_MB_s=delta[6] * 512 / 1e6 / dt,
                      read_completed_requests=delta[0], write_completed_requests=delta[4],
                      read_merged_requests=delta[1], write_merged_requests=delta[5],
                      read_requests_s=delta[0] / dt, write_requests_s=delta[4] / dt)
    device.update(read_request_mean_ms=delta[3] / delta[0] if time_valid and not bad_counts and delta[0] else None,
                  write_request_mean_ms=delta[7] / delta[4] if time_valid and not bad_counts and delta[4] else None,
                  weighted_inflight_mean=delta[10] / 1000 / dt if time_valid else None,
                  io_busy_fraction=delta[9] / 1000 / dt if time_valid else None)
    cpu = (b['cpu_ticks'] - a['cpu_ticks']) / HZ
    return dict(state='SAMPLED', samples=len(selected), seconds=dt,
                begin_monotonic_ns=a['ns'], end_monotonic_ns=b['ns'],
                requested_begin_monotonic_ns=start, requested_end_monotonic_ns=end,
                excluded_begin_seconds=(a['ns'] - start) / 1e9,
                excluded_end_seconds=(end - b['ns']) / 1e9,
                sample_gaps_over_2_5s=gaps, process_cpu_seconds=cpu,
                process_cpu_cores=cpu / dt,
                sampled_peak_rss_kib=max(r['rss_kib'] or 0 for r in selected),
                hwm_at_last_sample_kib=b['hwm_kib'],
                process_io_delta={k: b['io'][k] - a['io'][k] for k in ('read_bytes', 'write_bytes', 'cancelled_write_bytes')},
                device=device,
                thread_cpu_and_runqueue_seconds={k: dict(cpu_seconds=v[0], runnable_wait_seconds=v[1])
                                                for k, v in sorted(names.items())},
                thread_coverage='Adjacent samples with the same TID and comm; creation/exit tails are missed. Process CPU is authoritative.')


def outcome(row):
    result = {k: v for k, v in row.items() if k != 'caller_attempts'}
    if row.get('attempts'):
        result['conflict_attempt_percent'] = 100 * row['conflicts'] / row['attempts']
        result['conflicts_s'] = row['conflicts'] / row['seconds']
        result['extra_attempts_per_commit'] = row['attempts'] / row['committed'] - 1 if row['committed'] else None
        result['retry_same_transaction_rate'] = None
    if 'by_type' in row:
        result['by_type'] = {k: outcome(dict(v, seconds=row['seconds'])) for k, v in row['by_type'].items()}
    return result


def sampled_work(samples, begin, end, stage, initial=None):
    selected = [s for s in samples if begin <= s['monotonic_ns'] <= end]
    if initial is not None:
        selected.insert(0, dict(initial, monotonic_ns=initial['begin_monotonic_ns'], stages=[{}, {}],
                                **initial['process_io']))
    if len(selected) < 2:
        return None
    a, b = selected[0], selected[-1]
    dt = (b['monotonic_ns'] - a['monotonic_ns']) / 1e9
    count = lambda row, key: sum(x.get(key, 0) for x in row['stages'][stage].values())
    commits, attempts = count(b, 'committed') - count(a, 'committed'), count(b, 'attempts') - count(a, 'attempts')
    result = dict(begin_monotonic_ns=a['monotonic_ns'], end_monotonic_ns=b['monotonic_ns'], seconds=dt,
                  committed=commits, attempts=attempts, committed_s=commits / dt,
                  conflicts=attempts - commits, excluded_begin_seconds=(a['monotonic_ns'] - begin) / 1e9,
                  excluded_end_seconds=(end - b['monotonic_ns']) / 1e9)
    for kind in ('read', 'write'):
        d = b['process_' + kind + '_bytes'] - a['process_' + kind + '_bytes']
        result['process_' + kind + '_bytes'] = d
        result['process_' + kind + '_bytes_per_commit'] = d / commits if commits else None
    for kind in ('get', 'scan'):
        sa, sb = a['read_service'], b['read_service']
        n, ns = sb[kind + '_device_ops'] - sa[kind + '_device_ops'], sb[kind + '_device_ns'] - sa[kind + '_device_ns']
        result[kind + '_device_ops_per_commit'] = n / commits if commits else None
        result[kind + '_mean_device_us'] = ns / n / 1000 if n else None
    wa, wb = a['read_service'].get('wal', {}), b['read_service'].get('wal', {})
    result['wal_counter_delta'] = {k: wb[k] - wa[k] for k in ('requests', 'completions', 'submitted_blocks', 'completed_blocks', 'errors', 'pipeline_errors') if k in wa and k in wb}
    result['wal_block_bytes'] = 4096
    return result


def identity(status):
    if not status or 'native_pid' not in status:
        return dict(state='NOT_LAUNCHED')
    path = Path('/proc') / str(status['native_pid']) / 'stat'
    try:
        fields = path.read_text().rsplit(')', 1)[1].split()
        ticks = int(fields[19])
        return dict(state='MATCH' if ticks == status['native_start_ticks'] else 'PID_REUSED',
                    pid=status['native_pid'], recorded_start_ticks=status['native_start_ticks'], observed_start_ticks=ticks)
    except FileNotFoundError:
        return dict(state='PROCESS_EXITED', pid=status['native_pid'])
    except PermissionError:
        return dict(state='UNREADABLE', pid=status['native_pid'])


def analyze(packet, live=False):
    events, event_coverage = rows(packet / 'diagnostic.jsonl')
    resources, resource_coverage = resource_rows(packet / 'resources.jsonl', live)
    phases = {r['phase']: outcome(r) for r in events if r.get('event') == 'phase'}
    samples = [r for r in events if r.get('event') == 'mixed-sample']
    start = next((r for r in events if r.get('event') == 'mixed-begin'), None)
    status, plan, summary = read(packet / 'run-status.json'), read(packet / 'plan.json'), read(packet / 'summary.json')
    config = next((r for r in events if r.get('event') == 'config'), None)
    complete = next((r for r in events if r.get('event') == 'complete'), None)
    result = dict(packet=str(packet), state=status['state'] if status else 'NOT_LAUNCHED',
                  run_status=status, live_identity=identity(status), native_config=config,
                  plan=plan, phases=phases, maintenance=[r for r in events if r.get('event') == 'maintenance'],
                  validations=[r for r in events if r.get('event') == 'validation'],
                  completion=complete, peak_rss_kib=complete.get('peak_rss_kib') if complete else None,
                  acceptance=read(packet / 'acceptance.json'), archive=read(packet / 'archive.json'),
                  resource_coverage=resource_coverage, diagnostic_coverage=event_coverage,
                  resource_windows={}, sampled_work={},
                  routing=[r for r in events if r.get('event') == 'resources'],
                  calibration=dict(state='NOT_RECORDED_IN_TX_PACKET',
                                   note='No device ceiling or matched calibration conclusion is drawn from throughput alone.'),
                  provenance={n: receipt(packet / n) for n in ('plan.json', 'snapshot_production_profile.json',
                              'relational_mixed_profile.json', 'run-status.json', 'summary.json', 'acceptance.json',
                              'validation.log', 'archive.json', 'native-build.json')})
    if status and status.get('native_finished_utc'):
        stamp = lambda s: datetime.datetime.fromisoformat(s.replace('Z', '+00:00'))
        result['controller_start_to_native_exit_seconds'] = (stamp(status['native_finished_utc']) - stamp(status['started_utc'])).total_seconds()
    if start and samples:
        latest = samples[-1]
        stage = int(latest['monotonic_ns'] >= start['warmup_end_monotonic_ns'])
        origin = start['warmup_end_monotonic_ns'] if stage else start['begin_monotonic_ns']
        secs = (latest['monotonic_ns'] - origin) / 1e9
        committed = sum(t['committed'] for t in latest['stages'][stage].values())
        attempts = sum(t['attempts'] for t in latest['stages'][stage].values())
        result['progress'] = dict(phase='measurement' if stage else 'warmup', seconds=secs,
                                  committed=committed, committed_s=committed / secs if secs else None,
                                  attempts=attempts, conflicts=attempts - committed)
        result['recent_sampled_work'] = sampled_work(samples, max(origin, latest['monotonic_ns'] - 60_000_000_000), latest['monotonic_ns'], stage)
        for name, stage, begin, end in [('warmup', 0, start['begin_monotonic_ns'], start['warmup_end_monotonic_ns']),
                                       ('measurement', 1, start['warmup_end_monotonic_ns'], start['measurement_end_monotonic_ns'])]:
            phase = phases.get('mixed-' + name)
            end = phase['end_monotonic_ns'] if phase else min(end, latest['monotonic_ns'])
            if end > begin:
                result['sampled_work'][name] = sampled_work(samples, begin, end, stage, start if stage == 0 else None)
                if not live:
                    result['resource_windows'][name] = resource_window(resources, begin, end)
        if resources and not live:
            result['resource_windows']['pre_mixed_including_load_and_loaded_validation'] = resource_window(resources, resources[0]['ns'], start['begin_monotonic_ns'])
            if 'mixed-measurement' in phases:
                result['resource_windows']['post_mixed_including_validation_close_reopen'] = resource_window(resources, phases['mixed-measurement']['end_monotonic_ns'], resources[-1]['ns'])
    else:
        loads = [r for r in events if r.get('event') == 'progress' and r.get('phase') == 'load']
        if loads:
            last = loads[-1]
            result['progress'] = dict(phase='load', seconds=last['seconds'], records=last['keys'], inserts_s=last['keys'] / last['seconds'])
            if len(loads) >= 2:
                prev = loads[-2]
                result['progress']['recent_inserts_s'] = (last['keys'] - prev['keys']) / (last['seconds'] - prev['seconds'])
    if resources:
        end = resources[-1]['ns']
        result['resource_windows']['recent_60s'] = resource_window(resources, max(resources[0]['ns'], end - 60_000_000_000), end)
        result['latest_resource_utc'] = resources[-1]['utc']
        result['latest_rss_kib'], result['latest_hwm_kib'] = resources[-1]['rss_kib'], resources[-1]['hwm_kib']
    if complete:
        result['observed_phase'] = 'complete; final controller validation/cleanup status is separate'
    elif 'mixed-measurement' in phases:
        result['observed_phase'] = 'post-measurement validation/close/reopen'
    else:
        result['observed_phase'] = result.get('progress', {}).get('phase', 'not started or opening')
    if summary:
        result['summary_consistency'] = dict(committed_s_matches=summary.get('committed_s') == phases.get('mixed-measurement', {}).get('committed_s'),
                                            rss_matches=summary.get('peak_rss_kib') == result['peak_rss_kib'])
    return result


def normalized_plan(plan):
    if not plan:
        return None
    args = dict(zip(plan['argv'][1::2], plan['argv'][2::2]))
    for key in ('--db', '--profile-lock', '--mixed-profile'):
        args.pop(key, None)
    return dict(arguments=args, environment=plan['environment'])


def percent(a, b):
    return 100 * (a / b - 1) if a is not None and b else None


def compare(candidate, baseline):
    result = dict(normalized_plan_equal=normalized_plan(candidate['plan']) == normalized_plan(baseline['plan']),
                  profile_hashes_equal={n: (candidate['provenance'][n] or {}).get('sha256') == (baseline['provenance'][n] or {}).get('sha256')
                                        for n in ('snapshot_production_profile.json', 'relational_mixed_profile.json')},
                  changes={}, latency_changes_percent={}, sampled_resource_changes_percent={})
    if candidate['native_config'] and baseline['native_config']:
        result['runtime_engine_config_equal'] = candidate['native_config']['engine_config'] == baseline['native_config']['engine_config']
        result['runtime_workload_equal'] = {
            key: candidate['native_config'].get(key) == baseline['native_config'].get(key)
            for key in ('records', 'transaction_callers', 'mixed_profile', 'isolation')}
    a, b = candidate['phases'].get('mixed-measurement'), baseline['phases'].get('mixed-measurement')
    if a and b:
        for key in ('committed_s', 'conflicts_s', 'conflict_attempt_percent', 'extra_attempts_per_commit'):
            result['changes'][key] = dict(candidate=a[key], baseline=b[key], change_percent=percent(a[key], b[key]))
        for key, value in a['latency_committed'].items():
            if key != 'count':
                result['latency_changes_percent'][key] = percent(value, b['latency_committed'][key])
    for key in ('peak_rss_kib', 'controller_start_to_native_exit_seconds'):
        result['changes'][key] = dict(candidate=candidate.get(key), baseline=baseline.get(key), change_percent=percent(candidate.get(key), baseline.get(key)))
    result['phase_duration_changes_percent'] = {}
    def durations(run):
        values = {k: v['seconds'] for k, v in run['phases'].items()}
        values.update({'maintenance/' + r['phase']: r['seconds'] for r in run['maintenance']})
        values.update({'validation/' + r['stage']: r['seconds'] for r in run['validations']})
        return values
    x, y = durations(candidate), durations(baseline)
    result['phase_duration_changes_percent'] = {key: percent(x[key], y[key]) for key in x.keys() & y.keys()}
    result['routing_snapshot_changes_percent'] = {}
    if candidate['routing'] and baseline['routing']:
        for when in ('before', 'after'):
            x, y = candidate['routing'][-1][when], baseline['routing'][-1][when]
            result['routing_snapshot_changes_percent'][when] = {
                key: percent(x.get(key), y.get(key)) for key in
                ('routing_bytes_without_fences', 'routing_bpe_without_fences', 'physical_route_entries')}
    for phase in ('warmup', 'measurement'):
        x, y = candidate['resource_windows'].get(phase, {}), baseline['resource_windows'].get(phase, {})
        if x.get('state') == y.get('state') == 'SAMPLED':
            result['sampled_resource_changes_percent'][phase] = {
                'process_cpu_cores': percent(x['process_cpu_cores'], y['process_cpu_cores']),
                'sampled_peak_rss_kib': percent(x['sampled_peak_rss_kib'], y['sampled_peak_rss_kib']),
                **{k: percent(x['device'].get(k), y['device'].get(k)) for k in ('read_MB_s', 'write_MB_s', 'read_requests_s', 'write_requests_s')}}
    return result


CAVEATS = [
    'No automatic performance acceptance. Frozen v32 contains intervening qualified engine changes since v23; these independent runs do not isolate one patch or establish statistical equivalence.',
    'Closed-loop latency is per attempt, with a separate committed-attempt distribution; histogram percentiles are bucket upper bounds. A conflict advances to the next ordinal, not a same-transaction retry. Extra attempts/commit is an accounting ratio, not retry latency.',
    'WAL is on; successful modifying transaction acknowledgement waits for its durable WAL prefix. Ordinary load Put uses asynchronous WAL followed by explicit load-flush. Snapshot isolation tracks writes and update-point keys; this is not general serializable predicate protection or compliant TPC-C.',
    'Native getrusage RSS HWM covers open/load/flush, warmup/measurement, validation, close/reopen and final close. Routing bytes/BPE exclude fences and are only before/after mixed snapshots; no routing-memory peak can be inferred.',
    'Load and maintenance events have exact durations but no monotonic endpoints. CPU/device pre-mixed and post-mixed windows deliberately combine these phases instead of inventing exact boundaries. Warmup and measured windows use explicit monotonic endpoints and exclude outside samples.',
    'process_read_bytes/process_write_bytes on load and maintenance events are cumulative process counters, not per-phase I/O. Explicit sampled_work and process_io_delta fields are differences over their recorded intervals.',
    'Device bytes/requests are host block-layer accounting on the recorded shared raw device. Inflight snapshots are not average request concurrency; weighted-inflight is separately derived only when all retained device time counters are monotone. Device busy fraction is not proof of saturation.',
    'Any decreasing device time counter invalidates latency/busy/weighted-inflight for the whole window. No wrap correction is guessed. Count/byte validity is checked separately. Get/scan device service includes synchronous transfer accounting and is not end-to-end transaction latency.',
    'One-second resource and mixed-sample boundaries differ; sampled per-commit I/O uses actual same-stream commit deltas. Partial live JSON tails are reported. Missing samples and thread creation/exit CPU are not silently filled in.',
    'No dedicated TX calibration is recorded in v23 or the staged v32 controller; calibration from a different run/engine is not substituted. Archive hashes are existing receipts, not re-verification of multi-gigabyte archives by this observer.'
]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--mode', choices=['baseline', 'live', 'final'], default='live')
    parser.add_argument('--packet', type=Path, default=CANDIDATE)
    parser.add_argument('--output', type=Path)
    args = parser.parse_args()
    cache = HERE / 'baseline-v23.json'
    if args.mode == 'baseline':
        data = analyze(BASELINE)
        assert data['state'] == 'PASS' and data['run_status']['returncode'] == 0
        assert data['summary_consistency'] == {'committed_s_matches': True, 'rss_matches': True}
        assert data['acceptance']['state'] == 'ACCEPTED'
        target = cache
        result = data
    else:
        baseline = read(cache)
        if baseline is None:
            parser.error('run --mode baseline once before observing the candidate')
        data = analyze(args.packet.resolve(), live=args.mode == 'live')
        if args.mode == 'final':
            if data['state'] != 'PASS' or data['run_status'].get('returncode') != 0:
                parser.error('final mode requires completed controller PASS with native exit zero; live mode reports incomplete or failed runs')
            if data['summary_consistency'] != {'committed_s_matches': True, 'rss_matches': True}:
                parser.error('native final outcome differs from summary')
        result = dict(utc=datetime.datetime.now(datetime.timezone.utc).isoformat(), mode=args.mode,
                      candidate=data, baseline=baseline, comparison=compare(data, baseline),
                      baseline_cache=receipt(cache), caveats=CAVEATS,
                      reference_semantics=str(HERE.parent / 'full5b/tx-references.json'))
        target = args.output
    if target:
        target = target if target.is_absolute() else HERE / target
        target = target.resolve()
        if target.parent != HERE:
            parser.error('output must stay inside ' + str(HERE))
        tmp = target.with_suffix(target.suffix + '.tmp')
        tmp.write_text(json.dumps(result, indent=2) + '\n')
        tmp.replace(target)
    recent = data['resource_windows'].get('recent_60s')
    brief_recent = None
    if recent and recent.get('state') == 'SAMPLED':
        brief_recent = {k: recent[k] for k in ('samples', 'seconds', 'process_cpu_cores', 'sampled_peak_rss_kib', 'sample_gaps_over_2_5s')}
        brief_recent['device'] = {k: recent['device'].get(k) for k in
            ('read_MB_s', 'write_MB_s', 'read_requests_s', 'write_requests_s', 'time_counters_valid',
             'weighted_inflight_mean', 'io_busy_fraction')}
    summary = dict(mode=args.mode, output=str(target) if target else None,
                   state=data['state'], observed_phase=data.get('observed_phase'), progress=data.get('progress'),
                   measurement={k: data['phases'].get('mixed-measurement', {}).get(k) for k in ('committed_s', 'conflict_attempt_percent')},
                   peak_rss_kib=data['peak_rss_kib'], latest_rss_kib=data.get('latest_rss_kib'),
                   recent_resources=brief_recent,
                   comparison=result.get('comparison'))
    print(json.dumps(summary, indent=2))


if __name__ == '__main__':
    main()
