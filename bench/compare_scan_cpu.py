#!/usr/bin/env python3
"""Read-only comparison of completed 5B / 200M E arms; never opens the DB."""
import argparse
import datetime
import json
import pathlib
import re
import subprocess

HELPER = pathlib.Path(__file__).with_name('analyze_ycsb_interval.py')


def fields(line):
    out = {}
    for key, value in re.findall(r'([A-Za-z0-9_.]+)=([^\s\]]+)', line):
        if re.fullmatch(r'-?\d+', value):
            value = int(value)
        elif re.fullmatch(r'-?\d+\.\d+(?:[eE][+-]?\d+)?', value):
            value = float(value)
        out[key] = value
    return out


def analyze(directory):
    summary = json.loads((directory / 'summary.json').read_text())
    assert summary['validation'] == 'PASS'
    assert summary['records'] == 5_000_000_000
    assert summary['transactions'] == 200_000_000
    assert summary['cache_capacity_bytes'] == 65536
    metrics = summary['metrics']
    running, start, tags = False, None, {}
    prefixes = ('[axiom-scan] phase=foreground ', '[axiom-routing-memory] ',
                '[axiom-routing-fpr] ', '[axiom-fence-lookup] ',
                '[axiom-cache] phase=foreground ', '[axiom-memory] ')
    for line in (directory / 'run.log').open():
        if line.startswith('Run threads:'):
            running = True
        if running and start is None:
            m = re.match(r'^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) 0 sec: 0 operations;', line)
            if m:
                start = datetime.datetime.strptime(m[1], '%Y-%m-%d %H:%M:%S').replace(
                    tzinfo=datetime.timezone.utc).timestamp()
        for prefix in prefixes:
            if line.startswith(prefix):
                assert prefix not in tags, f'duplicate final tag: {prefix}'
                tags[prefix] = fields(line)
    assert start is not None and len(tags) == len(prefixes)
    interval = json.loads(subprocess.check_output([
        'python3', str(HELPER), str(directory), '--start', str(start),
        '--end', str(start + metrics['Run runtime(sec)'])], text=True))
    resources = interval['resources']
    # Linux device millisecond counters have shown anomalies in this campaign.
    # Read/write counts and bytes and process CPU ticks are independent of them.
    resources.pop('device_weighted_queue', None)
    cpu_s = resources['cpu_user_seconds'] + resources['cpu_system_seconds']
    latencies = {}
    for kind, block in re.findall(r'\[([A-Z_]+): ([^\]]+)\]', summary['final_workload_histogram']):
        latencies[kind] = fields(block)
    route = tags['[axiom-routing-memory] ']
    routing = {key: route[key] for key in (
        'bytes_without_fences', 'bytes_with_fences', 'physical_routes',
        'bpe_without_fences', 'fence_bpe_physical', 'bpe_with_fences',
        'logical_route_allocation_bytes', 'logical_fence_bytes',
        'fence_chunks', 'fence_buckets', 'fence_chunk_struct_bytes',
        'bucket_metadata_allocation_bytes', 'duplicate_entries')}
    return {
        'directory': str(directory), 'validation': summary['validation'],
        'metrics': metrics, 'workload_calls': summary['workload_calls'],
        'latency_microseconds': latencies,
        'peak_process_RSS_GiB': summary['whole_process_resources'][
            'Maximum resident set size (kbytes)'] / 2**20,
        'whole_process_resources_including_load_cleanup': summary['whole_process_resources'],
        'workload_start_unix_s_from_zero_heartbeat': start,
        'workload_resources': resources,
        'workload_cpu_us_per_operation': cpu_s * 1e6 / summary['transactions'],
        'workload_user_cpu_us_per_operation': resources['cpu_user_seconds'] * 1e6 / summary['transactions'],
        'workload_system_cpu_us_per_operation': resources['cpu_system_seconds'] * 1e6 / summary['transactions'],
        'throughput_including_cleanup_ops_s': summary['transactions'] / (
            metrics['Run runtime(sec)'] + metrics['Run cleanup(sec)']),
        'final_scan': tags['[axiom-scan] phase=foreground '],
        'routing': routing, 'fpr': tags['[axiom-routing-fpr] '],
        'fence_lookup': tags['[axiom-fence-lookup] '],
        'cache': tags['[axiom-cache] phase=foreground '],
        'memory_bounds': tags['[axiom-memory] '],
        'large_merges_overlapping_workload': [job for job in interval['overlapping_merges']
                                              if job['overlap_seconds'] >= 30],
    }


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('baseline', type=pathlib.Path)
    parser.add_argument('candidate', type=pathlib.Path)
    args = parser.parse_args()
    old, new = analyze(args.baseline), analyze(args.candidate)
    print(json.dumps({
        'method': 'Existing completed control vs CPU-only candidate, full fresh 5B + 200M E, 16/96 clients, 64KiB micro-cache. No new control, profiler, folding or benchmark-harness change.',
        'cpu_boundary_caveat': 'CPU samples wholly enclosed between second-resolution zero heartbeat and reported runtime; <1s timestamp precision and sub-second sampling gaps. No extrapolation. CPU includes background and internal telemetry threads.',
        'io_caveat': 'Device-wide bytes/counts on exclusively locked benchmark device. Millisecond-derived queue/latency claims deliberately excluded.',
        'baseline': old, 'candidate': new,
        'throughput_ratio': new['metrics']['Run throughput(ops/sec)'] / old['metrics']['Run throughput(ops/sec)'],
        'throughput_ratio_including_cleanup': new['throughput_including_cleanup_ops_s'] / old['throughput_including_cleanup_ops_s'],
        'cpu_per_operation_ratio': new['workload_cpu_us_per_operation'] / old['workload_cpu_us_per_operation'],
        'peak_RSS_ratio': new['peak_process_RSS_GiB'] / old['peak_process_RSS_GiB'],
        'fixed_post_opening_window': {
            name: json.loads((args.candidate / f'post-opening-300-420-{name}.json').read_text())
            for name in ('baseline', 'candidate')},
    }, indent=2))
