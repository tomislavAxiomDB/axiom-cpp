#!/usr/bin/env python3
"""Read-only post-hoc alignment of offered counts and sampled CPU/device counters.

Only derived output is written, to a fresh path outside immutable run packets.
Counters are linearly interpolated at UTC boundaries; this does not invent
sub-sample timing or distinguish foreground I/O from background I/O. Offered
live counts are asynchronous snapshots. No causal attribution is made.
"""
import argparse
import bisect
import csv
import hashlib
import json
import pathlib


COUNTERS = (
    'proc_user_ticks', 'proc_system_ticks', 'cpu_user_ticks', 'cpu_nice_ticks',
    'cpu_system_ticks', 'cpu_idle_ticks', 'cpu_iowait_ticks', 'cpu_irq_ticks',
    'cpu_softirq_ticks', 'cpu_steal_ticks', 'dev_reads', 'dev_read_sectors',
    'dev_writes', 'dev_write_sectors',
)
COUNT_KEYS = ('offered', 'accepted', 'rejected', 'completed')


class Counters:
    def __init__(self, rows, clk_tck=100):
        self.rows = rows
        self.times = [int(r['unix_us']) for r in rows]
        self.clk_tck = clk_tck
        if len(rows) < 2 or any(b <= a for a, b in zip(self.times, self.times[1:])):
            raise ValueError('counter timestamps must strictly increase')
        for a, b in zip(rows, rows[1:]):
            if any(b[k] < a[k] for k in COUNTERS):
                raise ValueError('counter reset/wrap: do not silently interpolate')

    def at(self, unix_us):
        if not self.times[0] <= unix_us <= self.times[-1]:
            raise ValueError('requested boundary outside telemetry coverage')
        i = min(bisect.bisect_right(self.times, unix_us) - 1, len(self.times) - 2)
        f = (unix_us - self.times[i]) / (self.times[i + 1] - self.times[i])
        return {k: self.rows[i][k] + f * (self.rows[i + 1][k] - self.rows[i][k])
                for k in COUNTERS}

    def delta(self, start_us, end_us):
        if end_us <= start_us:
            raise ValueError('non-positive interval')
        a, b = self.at(start_us), self.at(end_us)
        return {k: b[k] - a[k] for k in COUNTERS}


def read_counters(path):
    with path.open() as f:
        metadata = dict(part.split('=', 1) for part in f.readline().strip('# \n').split())
        rows = [{k: int(r[k]) for k in ('unix_us', *COUNTERS)}
                for r in csv.DictReader(f, delimiter='\t')]
    return Counters(rows, int(metadata['clk_tck'])), metadata


def counts(event):
    return {k: sum(op[k] for slot in event['slots'] for op in slot['ops'].values())
            for k in COUNT_KEYS}


def offered_intervals(path):
    previous = dict.fromkeys(COUNT_KEYS, 0)
    previous_ns = 0
    previous_queue = 0
    with path.open() as f:
        for line in f:
            e = json.loads(line)
            if e['event'] not in ('offered_sample', 'offered_final'):
                continue
            current = counts(e)
            end = e['elapsed_ns']
            if end <= previous_ns:
                raise ValueError('non-monotonic offered timestamps')
            d = {k: current[k] - previous[k] for k in COUNT_KEYS}
            if any(v < 0 for v in d.values()):
                raise ValueError('offered counter reset')
            yield dict(start_s=previous_ns / 1e9, end_s=end / 1e9,
                       queue_start=previous_queue, queue_end=e['queue_size'], **d)
            previous, previous_ns, previous_queue = current, end, e['queue_size']


def metrics(delta, seconds, clk_tck):
    system_total = sum(delta[k] for k in COUNTERS if k.startswith('cpu_'))
    return dict(
        sampled_seconds=seconds,
        process_user_cores=delta['proc_user_ticks'] / clk_tck / seconds,
        process_system_cores=delta['proc_system_ticks'] / clk_tck / seconds,
        host_idle_percent=100 * delta['cpu_idle_ticks'] / system_total if system_total else None,
        host_iowait_percent=100 * delta['cpu_iowait_ticks'] / system_total if system_total else None,
        host_read_GiB=delta['dev_read_sectors'] * 512 / 2**30,
        host_write_GiB=delta['dev_write_sectors'] * 512 / 2**30,
        read_MiB_s=delta['dev_read_sectors'] * 512 / 2**20 / seconds,
        write_MiB_s=delta['dev_write_sectors'] * 512 / 2**20 / seconds,
        read_iops=delta['dev_reads'] / seconds,
        write_iops=delta['dev_writes'] / seconds,
    )


def aggregate(intervals, telemetry):
    seconds = sum(r['end_s'] - r['start_s'] for r in intervals)
    if not seconds:
        return None
    delta = {k: sum(r['counters'][k] for r in intervals) for k in COUNTERS}
    result = metrics(delta, seconds, telemetry.clk_tck)
    result.update({k: sum(r[k] for r in intervals) for k in COUNT_KEYS})
    result['completed_tx_s'] = result['completed'] / seconds
    result['intervals'] = len(intervals)
    return result


def rejection_episodes(intervals):
    """An episode is consecutive observed intervals having rejection increments."""
    episodes, current = [], []
    for r in intervals:
        if r['rejected']:
            current.append(r)
        elif current:
            episodes.append(current)
            current = []
    if current:
        episodes.append(current)
    return episodes


def analyze(root):
    s = json.loads((root / 'summary.json').read_text())
    if s['validation'] != 'PASS':
        raise ValueError('analysis requires a validated complete run')
    telemetry, metadata = read_counters(root / 'cpu-io-samples.tsv')
    epoch = s['epoch']['unix_us']
    scheduled_s = s['complete']['scheduled_us'] / 1e6
    intervals, skipped = [], 0
    for r in offered_intervals(root / 'phases.jsonl'):
        a, b = epoch + r['start_s'] * 1e6, epoch + r['end_s'] * 1e6
        if a < telemetry.times[0] or b > telemetry.times[-1]:
            skipped += 1
            continue
        r['counters'] = telemetry.delta(a, b)
        intervals.append(r)
    phases, start = [], 0.0
    for p in s['phases']:
        end = start + p['seconds']
        d = telemetry.delta(epoch + start * 1e6, epoch + end * 1e6)
        phase = dict(slot=p['slot'], target_rate=p['target_rate'], start_s=start,
                     end_s=end, **metrics(d, end-start, telemetry.clk_tck))
        # Whole live-sample intervals only; cross-boundary observations excluded.
        # These counts sum all admission slots, including work admitted earlier.
        rows = [r for r in intervals if r['start_s'] >= start and r['end_s'] <= end]
        phase['live_intervals'] = aggregate(rows, telemetry)
        phase['rejecting_intervals'] = aggregate([r for r in rows if r['rejected']], telemetry)
        phase['nonrejecting_intervals'] = aggregate([r for r in rows if not r['rejected']], telemetry)
        phase['queue_endpoint_nonzero_fraction'] = sum(r['queue_end'] > 0 for r in rows) / len(rows)
        phase['queue_endpoint_ge_half_fraction'] = sum(r['queue_end'] >= 32768 for r in rows) / len(rows)
        episodes = rejection_episodes(rows)
        phase['rejection_episode_count'] = len(episodes)
        phase['largest_rejection_episodes'] = []
        for episode in sorted(episodes, key=lambda e: sum(r['rejected'] for r in e), reverse=True)[:8]:
            a, b = episode[0]['start_s'], episode[-1]['end_s']
            result = dict(start_s=a, end_s=b, **aggregate(episode, telemetry))
            for label, left, right in [('before', a-5, a), ('after', b, b+5)]:
                neighbors = [r for r in rows if r['start_s'] >= left and r['end_s'] <= right]
                result[label] = aggregate(neighbors, telemetry)
            phase['largest_rejection_episodes'].append(result)
        phases.append(phase)
        start = end
    assert abs(start - scheduled_s) < 1e-6
    inputs = {}
    for name in ('summary.json', 'cpu-io-samples.tsv', 'phases.jsonl'):
        with (root/name).open('rb') as f:
            inputs[name] = hashlib.file_digest(f, 'sha256').hexdigest()
    return dict(root=str(root), input_sha256=inputs, sampler=metadata, epoch_unix_us=epoch,
                telemetry_max_gap_s=max(b-a for a,b in zip(telemetry.times, telemetry.times[1:])) / 1e6,
                skipped_uncovered_intervals=skipped, phases=phases,
                limits=['CPU/device boundary values use linear interpolation of sampled cumulative counters.',
                        'Whole-device I/O is not split into foreground/background or attributed to an engine path.',
                        'Live offered counts are non-simultaneous atomic snapshots; final validated counts remain authoritative.',
                        'Rejecting intervals classify observed overflow, not its start time or a causal engine mechanism.',
                        'Queue fractions are sample-endpoint fractions, not continuous occupancy measurements.'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('roots', nargs='+', type=pathlib.Path)
    parser.add_argument('--output', required=True, type=pathlib.Path)
    args = parser.parse_args()
    target = args.output.resolve()
    if any(target.is_relative_to(r.resolve()) for r in args.roots):
        parser.error('output must be outside immutable input run packets')
    if target.exists():
        parser.error('output must be fresh')
    result = [analyze(r.resolve()) for r in args.roots]
    with target.open('x') as f:
        json.dump(result, f, indent=2)
        f.write('\n')
    print(target)


if __name__ == '__main__':
    main()
