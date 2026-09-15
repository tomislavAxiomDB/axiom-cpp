#!/usr/bin/env python3
"""Read saved logs only; emit progress JSON or --full phase/CPU/I/O comparison.

Typical monitoring: python3 bench/analyze_route_admission_run.py RESULT
Completed comparison: ... RESULT --full
Explicit candidate window: ... RESULT --full --window producer UNIX_SEC UNIX_SEC

No database, device, process or service is opened. This is an on-demand reader,
appropriate for ~40-second monitoring, not a 250 ms polling loop. CPU and I/O
coincident with a phase are observations, not exclusive ownership by that phase.
"""
import argparse
import csv
import datetime as dt
import json
import re
from collections import Counter, defaultdict
from pathlib import Path

from analyze_axiom_io_phases import (
    NS, PHASES as MERGE_PHASES, PRIORITY as MERGE_PRIORITY, FLUSH_PRIORITY,
    ns, read_phases)

PHASES = {**MERGE_PHASES, **{kind: kind for kind in FLUSH_PRIORITY}}
PRIORITY = MERGE_PRIORITY[:-1] + FLUSH_PRIORITY + ('none',)

BASELINE = Path('/mnt/nvme1/axiom-raw-nvme2-5b-A1b.peak-space64KiB.tpZCqhAU')
EVENT = re.compile(
    r'(?P<header>Load|Run) threads:[ \t]*(?P<threads>\d+)'
    r'|(?P<summary_phase>Load|Run) (?P<summary_kind>runtime\(sec\)|operations\(ops\)|throughput\(ops/sec\)|cleanup\(sec\)):[ \t]*(?P<value>[\d.eE+\-]+)'
    r'|(?P<stamp>\d{4}-\d\d-\d\d \d\d:\d\d:\d\d)[ \t]+(?P<elapsed>\d+) sec:[ \t]+(?P<count>\d+) operations;')


def status_fields(path):
    if not path.exists():
        return {}
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def parse_progress(log):
    """Match intact records anywhere; never join interrupted log fragments."""
    phase = 'load'
    result = {p: {'points': [], 'summary': {}} for p in ('load', 'workload')}
    warnings = []
    relevant = '\n'.join(line for line in log.splitlines()
                         if 'operations;' in line or 'Load ' in line or 'Run ' in line)
    for match in EVENT.finditer(relevant):
        if match['header']:
            phase = 'load' if match['header'] == 'Load' else 'workload'
        elif match['summary_phase']:
            target = 'load' if match['summary_phase'] == 'Load' else 'workload'
            result[target]['summary'][match['summary_kind']] = float(match['value'])
        else:
            timestamp = dt.datetime.fromisoformat(match['stamp']).replace(tzinfo=dt.timezone.utc).timestamp()
            point = {'unix_seconds': timestamp, 'elapsed_seconds': int(match['elapsed']),
                     'operations': int(match['count'])}
            points = result[phase]['points']
            if points and (point['operations'] < points[-1]['operations'] or
                           point['elapsed_seconds'] < points[-1]['elapsed_seconds']):
                warnings.append(f'{phase}: skipped nonmonotonic heartbeat at {match["stamp"]}')
                continue
            if points and point['elapsed_seconds'] == points[-1]['elapsed_seconds']:
                points[-1] = point
            else:
                points.append(point)
    result['phase'] = phase
    result['warnings'] = warnings
    return result


def progress_curve(section):
    points = [(p['operations'], p['elapsed_seconds']) for p in section['points']]
    if not points:
        return []
    if points[0][0] != 0:
        points.insert(0, (0, 0))
    summary = section['summary']
    if 'operations(ops)' in summary and 'runtime(sec)' in summary:
        count, runtime = int(summary['operations(ops)']), summary['runtime(sec)']
        points = [(n, t) for n, t in points if n < count]
        points.append((count, runtime))
    return points


def interpolate(section, operations):
    points = progress_curve(section)
    for count, elapsed in points:
        if count == operations:
            return elapsed
    for (a, ta), (b, tb) in zip(points, points[1:]):
        if a < operations < b:
            return ta + (tb - ta) * (operations - a) / (b - a)
    return None


def progress_report(candidate, baseline, fields, now):
    phase = candidate['phase']
    section = candidate[phase]
    points, summary = section['points'], section['summary']
    result = {'phase': phase, 'state': fields.get('state', 'UNKNOWN')}
    if not points:
        result['heartbeat'] = None
        return result
    last = points[-1]
    count = last['operations']
    elapsed = last['elapsed_seconds']
    complete = 'runtime(sec)' in summary and 'operations(ops)' in summary
    if complete:
        count, elapsed = int(summary['operations(ops)']), summary['runtime(sec)']
    first = next((p for p in reversed(points[:-1])
                  if p['elapsed_seconds'] < last['elapsed_seconds']), None)
    if first:
        recent_seconds = last['elapsed_seconds'] - first['elapsed_seconds']
        recent_rate = (last['operations'] - first['operations']) / recent_seconds
    else:
        recent_seconds = recent_rate = None
    matched = interpolate(baseline[phase], count)
    result.update(operations=count, elapsed_seconds=elapsed, phase_complete=complete,
                  cumulative_ops_s=count / elapsed if elapsed else None,
                  recent_ops_s=recent_rate, recent_seconds=recent_seconds,
                  heartbeat_utc=dt.datetime.fromtimestamp(last['unix_seconds'], dt.timezone.utc).isoformat(),
                  heartbeat_age_seconds=max(0, now - last['unix_seconds']),
                  baseline_same_operations_seconds=matched,
                  seconds_ahead_of_baseline=matched - elapsed if matched is not None else None,
                  elapsed_speedup_vs_baseline=matched / elapsed if matched is not None and elapsed else None)
    if complete and phase == 'workload' and fields.get('state') == 'RUNNING':
        result['phase'] = 'cleanup'
    return result


def load_epoch(directory, section):
    memory = directory / 'memory-samples.tsv'
    if memory.exists():
        with memory.open() as source:
            first = next(csv.DictReader(source, delimiter='\t'), None)
        if first:
            return (int(first['unix_ms']) - int(first['elapsed_ms'])) * 10**6
    if section['points']:
        first = section['points'][0]
        return ns(first['unix_seconds'] - first['elapsed_seconds'])
    return None


def windows(directory, progress):
    result = {}
    for phase in ('load', 'workload'):
        section = progress[phase]
        if not section['points']:
            continue
        first, last = section['points'][0], section['points'][-1]
        start = (load_epoch(directory, section) if phase == 'load' else
                 ns(first['unix_seconds'] - first['elapsed_seconds']))
        duration = section['summary'].get('runtime(sec)', last['elapsed_seconds'])
        result[phase] = (start, start + ns(duration))
    return result


def read_iostat(path, device):
    samples, previous, timestamp, header = [], None, None, None
    anomalies = 0
    if not path.exists():
        return samples, {'available': False}
    with path.open() as source:
        for line in source:
            if not line.endswith('\n'):
                continue
            if re.match(r'^\d{4}-\d\d-\d\dT', line):
                previous, timestamp = timestamp, ns(dt.datetime.fromisoformat(line.strip()).timestamp())
            elif line.startswith('Device '):
                header = line.split()[1:]
            elif line.startswith(device + ' ') and timestamp is not None and header:
                values = line.split()[1:]
                if len(values) != len(header):
                    continue  # A concurrently written trailing record can be incomplete.
                values = dict(zip(header, map(float, values)))
                begin = previous if previous is not None else timestamp - NS
                if timestamp - begin != NS:
                    anomalies += 1
                if timestamp <= begin:
                    continue
                samples.append((begin, timestamp, {
                    'read_GiB_s': values['rMB/s'] / 1024,
                    'write_GiB_s': values['wMB/s'] / 1024,
                    'device_util_percent': values['%util'], 'queue_depth': values['aqu-sz']}))
    return samples, {'available': True, 'non_one_second_intervals': anomalies}


CPU_FIELDS = ('user', 'nice', 'system', 'idle', 'iowait', 'irq', 'softirq', 'steal')


def cpu_interval(first, second, hz):
    """Counter differences; exclude guest fields to avoid double counting."""
    if first['start_ticks'] != second['start_ticks'] or first['pid'] != second['pid']:
        return None
    elapsed = float(second['uptime_seconds']) - float(first['uptime_seconds'])
    begin, end = int(first['unix_us']) * 1000, int(second['unix_us']) * 1000
    if elapsed <= 0 or end <= begin:
        return None
    def delta(field):
        return int(second[field]) - int(first[field])
    ticks = {name: delta('cpu_' + name + '_ticks') for name in CPU_FIELDS}
    proc = delta('proc_user_ticks') + delta('proc_system_ticks')
    read, write = delta('dev_read_sectors'), delta('dev_write_sectors')
    if min(*ticks.values(), proc, read, write) < 0:
        return None
    total = sum(ticks.values())
    if total <= 0:
        return None
    busy = sum(ticks[k] for k in ('user', 'nice', 'system', 'irq', 'softirq'))
    metrics = {'process_cores': proc / hz / elapsed,
               'system_busy_cores': busy / hz / elapsed,
               'system_idle_cores': ticks['idle'] / hz / elapsed,
               'system_iowait_cores': ticks['iowait'] / hz / elapsed,
               'system_steal_cores': ticks['steal'] / hz / elapsed,
               'system_idle_percent': ticks['idle'] / total * 100,
               'system_iowait_percent': ticks['iowait'] / total * 100,
               'read_GiB_s': read * 512 / 1024**3 / elapsed,
               'write_GiB_s': write * 512 / 1024**3 / elapsed}
    return begin, end, metrics


def read_cpu(path):
    samples, skipped = [], 0
    if not path.exists():
        return samples, {'available': False}
    with path.open() as source:
        meta = dict(re.findall(r'(\w+)=([^\s]+)', next(source, '')))
        if 'clk_tck' not in meta:
            return samples, {'available': False, 'note': 'CPU sample header not yet complete'}
        hz = int(meta['clk_tck'])
        previous = None
        for row in csv.DictReader((line for line in source if line.endswith('\n')), delimiter='\t'):
            if None in row or None in row.values():
                skipped += 1
                continue
            if previous:
                interval = cpu_interval(previous, row, hz)
                if interval:
                    samples.append(interval)
                else:
                    skipped += 1
            previous = row
    return samples, {'available': True, 'skipped_intervals': skipped, **meta}


def segments(phases, start, end):
    """Sweep once; emit disjoint spans with every active phase kind."""
    events = defaultdict(Counter)
    events[start]; events[end]
    for a, b, kind in phases:
        a, b = max(a, start), min(b, end)
        if a < b:
            events[a][kind] += 1
            events[b][kind] -= 1
    active, previous = Counter(), start
    for instant, changes in sorted(events.items()):
        if instant > previous:
            yield previous, instant, frozenset(k for k, value in active.items() if value > 0)
        active.update(changes)
        previous = instant


def phase_wall(phases, start, end):
    unions = defaultdict(float)
    overlap = 0
    for a, b, kinds in segments(phases, start, end):
        seconds = (b - a) / NS
        for kind in kinds:
            unions[kind] += seconds
        if len(kinds) > 1:
            overlap += seconds
    return {'phase_union_seconds': dict(unions), 'different_phase_overlap_seconds': overlap,
            'note': 'Unions can overlap; do not add them to obtain wall time.'}


def integrate(samples, phases, start, end):
    spans = list(segments(phases, start, end))
    totals = defaultdict(lambda: defaultdict(float))
    cursor = 0
    for a, b, metrics in samples:
        a, b = max(a, start), min(b, end)
        if a >= b:
            continue
        while cursor < len(spans) and spans[cursor][1] <= a:
            cursor += 1
        index = cursor
        while index < len(spans) and spans[index][0] < b:
            lo, hi, kinds = spans[index]
            seconds = (min(hi, b) - max(lo, a)) / NS
            label = next((kind for kind in PRIORITY if kind in kinds), 'none')
            rate = metrics['read_GiB_s'] + metrics['write_GiB_s']
            band = 'lt1_GiB_s_seconds' if rate < 1 else '1to3_GiB_s_seconds' if rate < 3 else 'ge3_GiB_s_seconds'
            for name in ('whole', label):
                totals[name]['sample_seconds'] += seconds
                totals[name][band] += seconds
                for key, value in metrics.items():
                    totals[name][key] += value * seconds
            index += 1
    output = {}
    for label, values in totals.items():
        seconds = values['sample_seconds']
        row = {key: value if key.endswith('_seconds') else value / seconds
               for key, value in values.items()}
        row['read_GiB'] = values['read_GiB_s']
        row['write_GiB'] = values['write_GiB_s']
        output[label] = row
    return output


def full_report(directory, log, progress, device, cpu_samples, extra_windows=()):
    phases = read_phases(log, PHASES)
    samples, meta = read_iostat(directory / 'iostat.log', device)
    selected = windows(directory, progress)
    selected.update({name: (ns(begin), ns(end)) for name, begin, end in extra_windows})
    output = {'iostat': meta, 'phase_priority': PRIORITY, 'windows': {}}
    for name, (begin, end) in selected.items():
        if end < begin:
            raise ValueError(f'Window {name}: end precedes start')
        bins = integrate(samples, phases, begin, end)
        covered = bins.get('whole', {}).get('sample_seconds', 0)
        output['windows'][name] = {
            'begin_unix_ns': begin, 'end_unix_ns': end,
            'wall_seconds': (end - begin) / NS,
            'iostat_uncovered_seconds': max(0, (end - begin) / NS - covered),
            'iostat_1s_bins': bins, **phase_wall(phases, begin, end)}
        if cpu_samples:
            output['windows'][name]['cpu_io_250ms_bins'] = integrate(cpu_samples, phases, begin, end)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('candidate', type=Path)
    parser.add_argument('--baseline', type=Path, default=BASELINE)
    parser.add_argument('--device', default='nvme2n1')
    parser.add_argument('--full', action='store_true')
    parser.add_argument('--recent-seconds', type=float, default=30)
    parser.add_argument('--window', nargs=3, action='append', default=[], metavar=('NAME', 'START', 'END'))
    args = parser.parse_args()
    if args.recent_seconds <= 0:
        parser.error('--recent-seconds must be positive')
    candidate_log = (args.candidate / 'run.log').read_text(errors='replace')
    baseline_log = (args.baseline / 'run.log').read_text(errors='replace')
    candidate, baseline = parse_progress(candidate_log), parse_progress(baseline_log)
    fields = status_fields(args.candidate / 'tracked-service.status')
    samples, meta = read_cpu(args.candidate / 'cpu-io-samples.tsv')
    output = {'candidate': str(args.candidate), 'baseline': str(args.baseline),
              'progress': progress_report(candidate, baseline, fields, dt.datetime.now(dt.timezone.utc).timestamp()),
              'warnings': candidate['warnings'], 'cpu_io': meta}
    if samples:
        end = samples[-1][1]
        output['recent_cpu_io'] = integrate(samples, [], end - ns(args.recent_seconds), end).get('whole', {})
        output['recent_cpu_io']['end_unix_ns'] = end
    if args.full:
        matched_windows = []
        base_windows = windows(args.baseline, baseline)
        for phase in ('load', 'workload'):
            curve = progress_curve(candidate[phase])
            if not curve or phase not in base_windows:
                continue
            elapsed = interpolate(baseline[phase], curve[-1][0])
            if elapsed is not None:
                begin = base_windows[phase][0]
                matched_windows.append((phase + '_same_operations', str(begin / NS),
                                        str((begin + ns(elapsed)) / NS)))
        output['method'] = [
            'Baseline timing interpolates phase-specific ten-second operation checkpoints; final summaries supply exact runtimes.',
            'Load bounds use memory-ledger epoch plus runtime; workload bounds use rounded heartbeat epoch. Both are approximate.',
            'Comparable bandwidth bins use saved one-second iostat; the first report covers its preceding second. Missing coverage is reported.',
            'Baseline *_same_operations windows end at the interpolated count reached by the candidate; ordinary baseline windows cover its full phase.',
            'Rate clipping assumes constant rates inside each sample; no sub-interval behavior is observed.',
            'Phase priority makes bins disjoint. Union/overlap seconds derive from completed phase trace timestamps, never worker-summed timers.',
            'An unfinished phase without a completion trace is unclassified; active-run phase statistics remain provisional.',
            'System CPU includes all processes; process CPU is aggregate, not worker-specific. Iowait and steal are separate from busy and idle.',
            'CPU/device counters use uptime intervals with 10ms granularity. NVMe utilization is not percentage of peak bandwidth.']
        output['candidate_stats'] = full_report(args.candidate, candidate_log, candidate, args.device, samples, args.window)
        output['baseline_stats'] = full_report(args.baseline, baseline_log, baseline, args.device, [], matched_windows)
    print(json.dumps(output, indent=2 if args.full else None, allow_nan=False))


if __name__ == '__main__':
    main()
