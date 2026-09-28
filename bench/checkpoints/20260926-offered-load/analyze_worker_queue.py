#!/usr/bin/env python3
"""Read-only attribution of an existing offered phase, not a new benchmark."""
import argparse
import csv
import json
import pathlib


def analyze(root, slot):
    summary = json.loads((root / 'summary.json').read_text())
    assert summary['validation'] == 'PASS'
    config = summary['config']
    assert 1 <= slot <= len(summary['phases']), 'phase slot out of range'
    phase = summary['phases'][slot - 1]
    boundary = config['schedule'][slot - 1]
    epoch = summary['epoch']['unix_us']
    lo, hi = epoch + boundary['begin_us'], epoch + boundary['end_us']
    duration_s = (hi - lo) / 1e6
    output = dict(root=str(root), slot=slot, profile=phase['name'], workers=config['run_clients'],
                  target_rate=phase['target_rate'], begin_unix_us=lo, end_unix_us=hi,
                  completed=phase['completed'], rejected=phase['rejected'],
                  completed_by_phase_deadline=phase['completed_by_phase_deadline'])
    operations = {}
    for op, m in phase['offered_metrics'].items():
        if not m['offered']:
            continue
        operations[op] = dict(execution_mean_us=m['execution']['mean_us'],
            execution_p99_us=m['execution']['p99_us'], response_p99_us=m['response']['p99_us'],
            queue_mean_us=m['queue_wait']['mean_us'], queue_p99_us=m['queue_wait']['p99_us'],
            producer_p99_us=m['producer_lag']['p99_us'],
            cohort_execution_equivalent_workers=m['execution']['latency_ns'] / (duration_s * 1e9))
    output['operations'] = operations
    output['worker_time_caveat'] = ('summed execution of the admission cohort divided by phase duration; '
        'includes any post-deadline completion; not sampled runnable/CPU utilization')
    queue_samples = []
    with (root / 'phases.jsonl').open() as stream:
        for line in stream:
            sample = json.loads(line)
            if sample['event'] != 'offered_sample':
                continue
            t = sample['elapsed_ns'] / 1000
            if boundary['begin_us'] <= t <= boundary['end_us']:
                queue_samples.append(dict(run_seconds=t / 1e6, queue=sample['queue_size']))
    output['largest_sampled_queues'] = sorted(queue_samples, key=lambda x: x['queue'], reverse=True)[:8]
    output['queue_sample_count'] = len(queue_samples)

    def window(file):
        with file.open() as stream:
            rows = csv.DictReader((line for line in stream if not line.startswith('#')), delimiter='\t')
            selected = [row for row in rows if lo <= int(row['unix_us']) <= hi]
        assert len(selected) >= 2, 'insufficient interior telemetry samples'
        a, b = selected[0], selected[-1]
        coverage = dict(first_unix_us=int(a['unix_us']), last_unix_us=int(b['unix_us']),
                        start_gap_us=int(a['unix_us']) - lo, end_gap_us=hi - int(b['unix_us']))
        return a, b, coverage

    scans = root / 'routing-samples.tsv.scans.tsv'
    if scans.exists():
        a, b, coverage = window(scans)
        output['compaction_io_interior'] = dict(coverage=coverage, **{
            k: int(b[k]) - int(a[k]) for k in ('cmp_read_ops', 'cmp_read_bytes', 'cmp_write_ops', 'cmp_write_bytes')})
    cpu = root / 'cpu-io-samples.tsv'
    if cpu.exists():
        a, b, coverage = window(cpu)
        header = cpu.open().readline()
        hz = int(next(p.split('=', 1)[1] for p in header.split() if p.startswith('clk_tck=')))
        output['resources_interior'] = dict(coverage=coverage,
            process_cpu_seconds=sum(int(b[k])-int(a[k]) for k in ('proc_user_ticks', 'proc_system_ticks')) / hz,
            device_read_bytes=(int(b['dev_read_sectors'])-int(a['dev_read_sectors'])) * 512,
            device_write_bytes=(int(b['dev_write_sectors'])-int(a['dev_write_sectors'])) * 512)
    return output


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    parser.add_argument('--slot', type=int, default=2)
    args = parser.parse_args()
    print(json.dumps(analyze(args.root, args.slot), indent=2))
