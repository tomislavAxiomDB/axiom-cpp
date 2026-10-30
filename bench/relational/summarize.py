#!/usr/bin/env python3
"""Summarize completed representative packets without reopening their databases."""
import argparse
import bisect
import json
import statistics
from pathlib import Path


def read(path):
    return json.loads(path.read_text())


def pairs(text):
    return {key: int(value) for key, value in (line.split() for line in text.splitlines())}


def windows(events, measurement):
    """Thirty-second display windows, interpolated from the recorded 1s counters."""
    begin, end = measurement['begin_monotonic_ns'], measurement['end_monotonic_ns']
    points = [(begin, 0)]
    for item in events:
        if item['event'] == 'mixed-sample' and begin < item['monotonic_ns'] < end:
            points.append((item['monotonic_ns'], sum(value['committed'] for value in item['stages'][1].values())))
    points.append((end, measurement['committed']))
    assert all(a[0] < b[0] and a[1] <= b[1] for a, b in zip(points, points[1:]))
    times = [point[0] for point in points]

    def count_at(tick):
        if tick == end:
            return points[-1][1]
        i = bisect.bisect_right(times, tick) - 1
        a, b = points[i], points[i + 1]
        return a[1] + (b[1] - a[1]) * (tick - a[0]) / (b[0] - a[0])

    rates = []
    for seconds in range(0, int((end - begin) / 1e9) - 29, 30):
        rate = (count_at(begin + (seconds + 30) * 10**9) - count_at(begin + seconds * 10**9)) / 30
        rates.append({'begin_seconds': seconds, 'end_seconds': seconds + 30, 'committed_s': rate})
    return {'window_seconds': 30, 'method': 'linear interpolation of 1s cumulative counters; full windows only',
            'max_sample_gap_seconds': max(b[0] - a[0] for a, b in zip(points, points[1:])) / 1e9,
            'minimum_committed_s': min(row['committed_s'] for row in rates),
            'median_committed_s': statistics.median(row['committed_s'] for row in rates),
            'maximum_committed_s': max(row['committed_s'] for row in rates), 'windows': rates}


def summarize(packet):
    status, summary = read(packet / 'run-status.json'), read(packet / 'summary.json')
    assert status['state'] == summary['state'] == 'PASS', f'Incomplete arm: {packet}'
    events = [json.loads(line) for line in (packet / 'run.jsonl').read_text().splitlines()]
    assert events[-1]['event'] == 'complete' and events[-1]['status'] == 'PASS'
    measurement = summary['measurement']
    assert measurement['attempts'] == measurement['committed'] + measurement['conflicts']
    assert measurement['seconds'] >= 1800
    begin, end = measurement['begin_monotonic_ns'], measurement['end_monotonic_ns']
    samples = []
    with (packet / 'run-resources.jsonl').open() as source:
        for line in source:
            item = json.loads(line)
            if begin <= item['monotonic_ns'] <= end:
                samples.append({key: item[key] for key in (
                    'monotonic_ns', 'memory.current', 'memory.stat', 'memory.events',
                    'cpu.stat', 'nvme1n1', 'nvme2n1')})
    assert len(samples) >= 2, f'Insufficient measurement samples: {packet}'
    first, last = samples[0], samples[-1]
    seconds = (last['monotonic_ns'] - first['monotonic_ns']) / 1e9
    assert seconds >= measurement['seconds'] - 5, 'Resource coverage misses measurement'
    memory = [int(item['memory.current']) for item in samples]
    stats = [pairs(item['memory.stat']) for item in samples]
    cpu_seconds = (pairs(last['cpu.stat'])['usage_usec'] - pairs(first['cpu.stat'])['usage_usec']) / 1e6
    devices = {}
    for name in ('nvme1n1', 'nvme2n1'):
        # Device sector counters are host-wide, not service-attributed. Never
        # derive latency from time counters that can wrap/discontinue on this host.
        selected = {'read_ios': 0, 'read_bytes': 2, 'write_ios': 4, 'write_bytes': 6}
        assert all(b[name][index] >= a[name][index] for a, b in zip(samples, samples[1:])
                   for index in selected.values()), f'Device counter discontinuity: {name}'
        devices[name] = {key: (last[name][index] - first[name][index]) *
                        (512 if key.endswith('_bytes') else 1) for key, index in selected.items()}
    final = read(packet / 'cgroup-final.json')
    result = {
        'packet': str(packet), 'state': 'PASS', 'engine': summary['engine'],
        'load': next(event for event in events if event.get('phase') == 'load' and event['event'] == 'phase'),
        'measurement': measurement,
        'throughput_windows': windows(events, measurement),
        'conflict_percent': 100 * measurement['conflicts'] / measurement['attempts'],
        'maintenance_seconds': {event['phase']: event['seconds'] for event in events if event['event'] == 'maintenance'},
        'validations': [event for event in events if event['event'] == 'validation'],
        'native_process': read(packet / 'run-result.json'),
        'group_peak_bytes_entire_lifecycle': int(final['memory.peak']),
        'group_memory_events_final': pairs(final['memory.events']),
        'measurement_resources': {
            'sample_count': len(samples), 'covered_seconds': seconds,
            'group_cpu_seconds': cpu_seconds, 'average_cpu_cores': cpu_seconds / seconds,
            'sampled_group_memory_peak_bytes': max(memory),
            'sampled_group_memory_mean_bytes': sum(memory) / len(memory),
            'sampled_anon_peak_bytes': max(item['anon'] for item in stats),
            'sampled_file_peak_bytes': max(item['file'] for item in stats),
            'mean_memory_categories_bytes': {
                'private_anonymous': statistics.mean(item['anon'] for item in stats),
                'shared_memory_shmem': statistics.mean(item['shmem'] for item in stats),
                'file_cache_excluding_shmem': statistics.mean(item['file']-item['shmem'] for item in stats),
                'kernel': statistics.mean(item['kernel'] for item in stats),
            },
            'memory_category_note': 'shmem is included in file; subtract it for ordinary file cache. Residency is not minimum required memory. Counters are sampled, not atomic.',
            'device_io_host_wide': devices,
        },
        'engine_resource_events': [event for event in events if event['event'] == 'resources'],
        'memory_policy': summary['memory_policy'], 'claim_limit': summary['claim_limit'],
    }
    if (packet / 'server-lifecycle.json').exists():
        result['server_lifecycle'] = read(packet / 'server-lifecycle.json')
        result['server_restart_validation'] = [json.loads(line) for line in
            (packet / 'server-restart.jsonl').read_text().splitlines() if json.loads(line)['event'] == 'validation']
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('campaign', type=Path)
    parser.add_argument('--axiom-packet', type=Path, help='Explicit replacement arm, if the first launch was rejected')
    parser.add_argument('--baseline', required=True, type=Path)
    parser.add_argument('--output', required=True, type=Path)
    args = parser.parse_args()
    axiom = summarize(args.axiom_packet or args.campaign / 'representative-axiom')
    postgres = summarize(args.campaign / 'representative-postgresql')
    baseline = read(args.baseline / 'summary.json')
    assert baseline['state'] == 'PASS'
    baseline_events = [json.loads(line) for line in (args.baseline / 'diagnostic.jsonl').read_text().splitlines()]
    result = {
        'axiom': axiom, 'postgresql': postgres,
        'prior_handwritten_tx': {'packet': str(args.baseline), 'measurement': baseline['measurement'],
                                'peak_rss_kib': baseline['peak_rss_kib'],
                                'throughput_windows': windows(baseline_events, baseline['measurement']),
                                'maintenance_seconds': {event['phase']: event['seconds'] for event in baseline_events
                                                        if event['event'] == 'maintenance'}},
        'axiom_over_postgresql_commit_rate': axiom['measurement']['committed_s'] / postgres['measurement']['committed_s'],
        'axiom_change_vs_handwritten_percent': 100 * (axiom['measurement']['committed_s'] / baseline['measurement']['committed_s'] - 1),
        'limitations': [
            'One run per engine; no confidence interval or universal ranking.',
            'Same existing unlimited service allowance; actual memory footprints differ.',
            'PostgreSQL buffered filesystem NVMe1; Axiom existing direct raw NVMe2 profile.',
            'Axiom typed rows and automatic constraints/indexes add work and bytes versus handwritten TX.',
            'Device I/O is host-wide; CPU and memory are for the full service group.',
            'The five-operation workload is TPC-C-style, not a compliant TPC-C result.',
        ],
    }
    args.output.write_text(json.dumps(result, indent=2) + '\n')
    print(json.dumps({key: value for key, value in result.items() if key.endswith(('_rate', '_percent'))}))


if __name__ == '__main__':
    main()
