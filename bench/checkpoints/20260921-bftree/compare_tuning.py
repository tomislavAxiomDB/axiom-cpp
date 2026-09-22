#!/usr/bin/env python3
"""Read-only matched-key-count load comparison; no new control or payload reads.

Milestone times are interpolated between status heartbeats. Disk traffic is
host-device traffic in the corresponding interval, not per-file accounting.
Do not treat a partial control as a completed workload/cleanup result.
"""
import argparse
import bisect
import csv
import datetime
import json
import pathlib
import re


def interpolate(points, target):
    for lo, hi in zip(points, points[1:]):
        if lo[0] <= target <= hi[0] and hi[0] > lo[0]:
            weight = (target - lo[0]) / (hi[0] - lo[0])
            return tuple(a + weight * (b - a) for a, b in zip(lo[1:], hi[1:]))
    return None


def device_interval(previous, current):
    """Host-device counters, not per-process I/O or a saturation claim.

    Weighted I/O milliseconds / elapsed milliseconds estimates average device
    queue depth. Busy time on blk-mq does not establish capacity utilization.
    Completed-request latency includes queueing/merging and is not a native
    operation's critical-path latency.
    """
    delta = {key: int(current[key]) - int(previous[key]) for key in
             ('unix_us', 'dev_reads', 'dev_writes', 'dev_read_ms', 'dev_write_ms',
              'dev_io_ms', 'dev_weighted_io_ms')}
    if delta['unix_us'] <= 0 or any(value < 0 for value in delta.values()):
        raise ValueError('non-monotonic device interval')
    milliseconds = delta['unix_us'] / 1000
    return dict(interval_device_read_iops=delta['dev_reads'] * 1000 / milliseconds,
                interval_device_write_iops=delta['dev_writes'] * 1000 / milliseconds,
                interval_device_avg_queue_depth=delta['dev_weighted_io_ms'] / milliseconds,
                interval_device_busy_fraction=delta['dev_io_ms'] / milliseconds,
                interval_device_read_await_ms=(delta['dev_read_ms'] / delta['dev_reads']
                                               if delta['dev_reads'] else None),
                interval_device_write_await_ms=(delta['dev_write_ms'] / delta['dev_writes']
                                                if delta['dev_writes'] else None))


def load(root):
    points = []
    for line in (root / 'run.log').read_text().splitlines():
        if line.startswith('Run threads:'):
            break
        match = re.search(r'([0-9-]+ [0-9:]+) ([0-9]+) sec: ([0-9]+) operations;', line)
        if match:
            unix = datetime.datetime.fromisoformat(match[1]).replace(tzinfo=datetime.timezone.utc).timestamp()
            points.append((int(match[3]), float(match[2]), unix))
    with (root / 'run-cpu-io.tsv').open() as stream:
        stream.readline()
        samples = list(csv.DictReader(stream, delimiter='\t'))
    times = [int(sample['unix_us']) / 1e6 for sample in samples]
    memory = [json.loads(line) for line in (root / 'memory-samples.jsonl').read_text().splitlines()
              if line.endswith('}')]

    def nearest(unix):
        pos = min(bisect.bisect_left(times, unix), len(times) - 1)
        if pos and abs(times[pos - 1] - unix) < abs(times[pos] - unix):
            pos -= 1
        return samples[pos]

    milestones = []
    previous = None
    for keys in range(100000000, 500000001, 100000000):
        point = interpolate(points, keys)
        if point is None:
            break
        elapsed, unix = point
        sample = nearest(unix)
        mem = min(memory, key=lambda row: abs(row['unix_ns'] / 1e9 - unix))
        row = dict(keys=keys, seconds=elapsed, cumulative_ops_s=keys / elapsed,
                   sampled_rss_gib=mem['native_rss_bytes'] / 2**30)
        if previous:
            old_keys, old_elapsed, old_sample = previous
            delta = keys - old_keys
            row.update(interval_ops_s=delta / (elapsed - old_elapsed),
                       interval_device_read_bytes_per_insert=
                           (int(sample['dev_read_sectors']) - int(old_sample['dev_read_sectors'])) * 512 / delta,
                       interval_device_write_bytes_per_insert=
                           (int(sample['dev_write_sectors']) - int(old_sample['dev_write_sectors'])) * 512 / delta,
                       interval_cpu_us_per_insert=sum(int(sample[key]) - int(old_sample[key])
                           for key in ('proc_user_ticks', 'proc_system_ticks')) * 10000 / delta)
            row.update(device_interval(old_sample, sample))
        milestones.append(row)
        previous = keys, elapsed, sample
    return dict(root=str(root), milestones=milestones,
                caveat='Interpolated 10-second heartbeats and nearby resource samples; host-device I/O. '
                       'Queue depth/await are device-counter estimates; busy fraction is not proof of saturation. '
                       'Compare configuration and key-stream differences; partial runs are not full scores.')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('roots', nargs='+', type=pathlib.Path)
    args = parser.parse_args()
    print(json.dumps([load(root) for root in args.roots], indent=2))
