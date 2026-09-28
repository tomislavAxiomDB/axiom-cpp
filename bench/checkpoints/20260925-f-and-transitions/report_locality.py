#!/usr/bin/env python3
"""Descriptive moving-popularity recovery using declared windows and real sample gaps."""
import bisect
import json
import pathlib
import statistics
import sys
import build_phases
import report_phases


def window(points, slot, begin, end):
    times = [p['elapsed_us'] for p in points]
    def nearest(t):
        i = bisect.bisect_left(times, t)
        choices = [j for j in (i - 1, i) if 0 <= j < len(times)]
        return points[min(choices, key=lambda j: abs(times[j] - t))]
    a, b = nearest(begin), nearest(end)
    def counter(p):
        return p['slots'][slot]['logical'].get('READ', {})
    ca, cb = counter(a), counter(b)
    n = cb.get('count', 0) - ca.get('count', 0)
    dt = (b['elapsed_us'] - a['elapsed_us']) / 1e6
    if dt <= 0 or n < 0:
        raise ValueError('invalid recovery sample window')
    buckets = {int(i): value - ca.get('latency_log2_us', {}).get(i, 0)
               for i, value in cb.get('latency_log2_us', {}).items()}
    if min(buckets.values(), default=0) < 0:
        raise ValueError('decreasing recovery histogram')
    return dict(begin_us=begin, end_us=end, begin_sample_gap_us=a['elapsed_us']-begin,
                end_sample_gap_us=b['elapsed_us']-end, observed_seconds=dt,
                completions=n, tx_s=n/dt, histogram_completions=sum(buckets.values()),
                live_counter_skew=n-sum(buckets.values()),
                p99_coarse_us=report_phases.coarse_percentile(buckets, .99),
                p999_coarse_us=report_phases.coarse_percentile(buckets, .999))


def describe(points, schedule):
    results = []
    for phase in schedule:
        begin, end, slot = phase['begin_us'], phase['end_us'], phase['slot']
        if end-begin != 300000000:
            raise ValueError('declared report requires300s phases')
        windows = [window(points, slot, t, t+10000000) for t in range(begin, end, 10000000)]
        endpoint = window(points, slot, end-60000000, end)
        threshold = .9 * endpoint['tx_s']
        recovered = next((i for i in range(len(windows)-2)
                          if all(w['tx_s'] >= threshold for w in windows[i:i+3])), None)
        tail_rates = [w['tx_s'] for w in windows[-6:]]
        mean = statistics.mean(tail_rates)
        result = dict(slot=slot, windows=windows, endpoint=endpoint,
                      endpoint_10s_cv=statistics.pstdev(tail_rates)/mean if mean else None,
                      recovery_threshold_tx_s=threshold,
                      recovery_window_start_seconds=None if recovered is None else recovered*10,
                      recovery_confirmed_seconds=None if recovered is None else (recovered+3)*10,
                      endpoint_is_steady_state=False)
        if slot > 1:
            result['previous_last60s'] = window(points, slot-1, begin-60000000, begin)
        results.append(result)
    return results


def main(root):
    metrics = json.loads((root / 'summary.json').read_text())
    assert metrics['validation'] == 'PASS' and metrics['config']['locality'] == 'zipfian-mirror'
    points = []
    with (root / 'phases.jsonl').open() as stream:
        for line in stream:
            event = json.loads(line)
            if event['event'] in ('run_sample', 'run_final'):
                points.append(event)
    result = dict(locality=metrics['config'], phases=describe(points, metrics['config']['schedule']),
                  caveat='10s sample windows; coarse tails; endpoint-relative recovery is not proof of steady state')
    report_phases.save(root / 'locality-recovery.json', result)
    with (root / 'locality-recovery.md').open('x') as out:
        out.write('# Moving-popularity recovery\n\n'
                  '| Phase | First10s tx/s | Final60s tx/s | Endpoint10s CV | Recovery window start s | Confirmed s |\n'
                  '|---|---:|---:|---:|---:|---:|\n')
        for p in result['phases']:
            out.write(f'| {p["slot"]} | {p["windows"][0]["tx_s"]:,.0f} | {p["endpoint"]["tx_s"]:,.0f} | '
                      f'{p["endpoint_10s_cv"]:.4f} | {p["recovery_window_start_seconds"]} | {p["recovery_confirmed_seconds"]} |\n')
        out.write('\nRecovery: three consecutive10s windows at least90% of the final60s rate. '
                  'A0s start means the first three windows already meet the threshold, not an exact instantaneous recovery. '
                  'High endpoint variability/background work can invalidate a cache-adaptation interpretation. '
                  'JSON retains all windows, actual sampling gaps, coarse p99/p99.9 and counter skew. '
                  'No measured pre-shift window is discarded.\n')
    with (root / 'locality-results.sha256').open('x') as out:
        for name in ('locality-recovery.json', 'locality-recovery.md'):
            out.write(build_phases.digest(root / name) + '  ' + name + '\n')


if __name__ == '__main__':
    main(pathlib.Path(sys.argv[1]).resolve())
