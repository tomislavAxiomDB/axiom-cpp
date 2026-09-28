#!/usr/bin/env python3
"""Read-only, provisional same-elapsed-time comparison; final validation wins."""
import json
import pathlib
import observe_candidate as live

BASELINE = pathlib.Path('/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k/growth.growth-x0nnr9-k/runs/axiom-on-growth-x0nnr9-k')


def p99_bounds(histogram):
    """Live log2-us bounds, not an interpolated/exact HDR percentile.

    The benchmark samples counters concurrently. Use the histogram's own
    population, and expose any counter/sample discrepancy to the caller.
    """
    assert histogram.get('histogram_overflow', 0) == 0
    bins = sorted((int(k), v) for k, v in histogram['latency_log2_us'].items())
    assert all(1 <= k < 64 and isinstance(v, int) and v >= 0 for k, v in bins)
    population = sum(v for _, v in bins)
    result = dict(histogram_count=population,
                  counter_difference=histogram['count']-population,
                  ceil_us_bounds=None)
    threshold = (99*population+99)//100
    cumulative = 0
    if population:
        for k, v in bins:
            cumulative += v
            if cumulative >= threshold:
                result['ceil_us_bounds'] = [2**(k-1), 2**k-1]
                break
    return result


def events(root):
    with (root/'phases.jsonl').open() as f:
        for line in f:
            try:
                e = json.loads(line)
            except ValueError:
                if not line.endswith('\n'):
                    break
                raise
            if e['event'] in ('offered_sample', 'offered_final'):
                yield e


def metrics(event, index):
    elapsed = event['elapsed_ns'] / 1e9
    seconds = min(1200, max(0, elapsed - index * 1200))
    ops = event['slots'][index]['ops']
    result = dict(elapsed_s=elapsed, phase=index+1, phase_seconds=seconds)
    for key in ('completed', 'offered', 'rejected'):
        result[key] = sum(o[key] for o in ops.values())
    result['completed_tx_s'] = result['completed'] / seconds if seconds else None
    result['rejected_percent'] = 100 * result['rejected'] / result['offered'] if result['offered'] else 0
    count = sum(o['response']['count'] for o in ops.values())
    result['mean_response_ms'] = sum(o['response']['latency_ns'] for o in ops.values()) / count / 1e6 if count else None
    for kind, scale in (('response', 1e6), ('queue_wait', 1e6), ('execution', 1e3)):
        h = ops['READ'][kind]
        result['get_mean_'+kind+('_us' if kind == 'execution' else '_ms')] = h['latency_ns'] / h['count'] / scale if h['count'] else None
        result['get_p99_'+kind] = (dict(exact_hdr_us=h['p99_us'])
            if 'p99_us' in h else p99_bounds(h))
    return result


def compare():
    # Read each stream once. This does not alter frozen benchmark packets,
    # force checkpoints, profile native threads, or claim a validated result.
    current = None
    for e in events(live.ROOT):
        current = e
    if current is None:
        return dict(state='NO_WORKLOAD_SAMPLES')
    target = current['elapsed_ns']
    nearest = None
    for e in events(BASELINE):
        if nearest is None or abs(e['elapsed_ns']-target) < abs(nearest['elapsed_ns']-target):
            nearest = e
        if e['elapsed_ns'] >= target:
            break
    index = min(5, int(target // 1200000000000))
    return dict(provisional=True, candidate=metrics(current, index), baseline=metrics(nearest, index),
        sample_gap_seconds=(nearest['elapsed_ns']-target)/1e9,
        caveat='Near-matched live snapshots, not final phase results; accepted histories/topology can differ.')


if __name__ == '__main__':
    print(json.dumps(compare()))
