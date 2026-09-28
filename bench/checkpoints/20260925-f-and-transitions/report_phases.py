#!/usr/bin/env python3
"""Final and interval metrics; never turn a five-minute phase into steady state."""
import bisect
import csv
import json
import math
import pathlib
import re
import subprocess
import build_phases
import validate_phases


def save(path, value):
    with path.open('x') as out:
        out.write(json.dumps(value, indent=2) + '\n')


def table(path):
    if not path.exists():
        return []
    with path.open() as f:
        return list(csv.DictReader((x for x in f if not x.startswith('#')), delimiter='\t'))


def nearest(rows, key, target):
    stamps = [int(row[key]) for row in rows]
    index = bisect.bisect_left(stamps, target)
    choices = [i for i in (index - 1, index) if 0 <= i < len(rows)]
    return rows[min(choices, key=lambda i: abs(stamps[i] - target))]


def coarse_percentile(buckets, fraction):
    n = sum(buckets.values())
    if not n:
        return None
    threshold = math.ceil(n * fraction)
    total = 0
    for i, count in sorted(buckets.items()):
        total += count
        if total >= threshold:
            # Buckets use ceil(ns/1000). Include its one-microsecond
            # quantization uncertainty in bounds on the original latency.
            return {'lower_us': (1 << (i - 1)) - 1, 'upper_us': (1 << i) - 1}
    raise ValueError('coarse percentile accounting')


def intervals(root, metrics):
    previous = {'elapsed_us': 0, 'slots': []}
    output = []
    names = {p['slot']: p['name'] for p in metrics['config']['schedule']}
    with (root / 'phases.jsonl').open() as f:
        for line in f:
            event = json.loads(line)
            if event['event'] not in ('run_sample', 'run_final'):
                continue
            dt = (event['elapsed_us'] - previous['elapsed_us']) / 1e6
            if dt <= 0:
                previous = event
                continue
            old_slots = {s['slot']: s for s in previous['slots']}
            for s in event['slots'][1:]:
                old = old_slots.get(s['slot'], {}).get('logical', {})
                for op, counter in s['logical'].items():
                    before = old.get(op, {})
                    n = counter['count'] - before.get('count', 0)
                    buckets = {int(i): value - before.get('latency_log2_us', {}).get(i, 0)
                               for i, value in counter['latency_log2_us'].items()}
                    assert n >= 0 and min(buckets.values(), default=0) >= 0
                    if not n and not sum(buckets.values()):
                        continue
                    output.append(dict(begin_us=previous['elapsed_us'], end_us=event['elapsed_us'],
                                       slot=s['slot'], phase=names[s['slot']], operation=op,
                                       completions=n, completed_tx_s=n / dt,
                                       mean_us=(counter['latency_ns'] - before.get('latency_ns', 0)) / n / 1000 if n else None,
                                       p99_coarse_us=coarse_percentile(buckets, .99),
                                       p999_coarse_us=coarse_percentile(buckets, .999),
                                       histogram_completions=sum(buckets.values()),
                                       live_counter_skew=n - sum(buckets.values()),
                                       histogram_log2_us=buckets))
            previous = event
    with (root / 'intervals.jsonl').open('x') as out:
        for item in output:
            out.write(json.dumps(item) + '\n')
    return len(output)


def resources(root, metrics):
    cpu = table(root / 'cpu-io-samples.tsv')
    memory = table(root / 'memory-samples.tsv')
    scans = table(root / 'routing-samples.tsv.scans.tsv')
    header = (root / 'cpu-io-samples.tsv').open().readline()
    tick_hz = int(re.search(r'clk_tck=(\d+)', header)[1])
    page_bytes = int(re.search(r'page_bytes=(\d+)', header)[1])
    epoch = metrics['epoch']['unix_us']
    results = []
    for phase, logical in zip(metrics['config']['schedule'], metrics['phases']):
        begin, end = epoch + phase['begin_us'], epoch + phase['end_us']
        a, b = [nearest(cpu, 'unix_us', t) for t in (begin, end)]
        delta = lambda key: int(b[key]) - int(a[key])
        seconds = delta('unix_us') / 1e6
        observed = [row for row in cpu if begin <= int(row['unix_us']) <= end]
        n = logical['logical_transactions']
        item = dict(slot=phase['slot'], name=phase['name'], observed_seconds=seconds,
                    begin_gap_us=int(a['unix_us']) - begin, end_gap_us=int(b['unix_us']) - end,
                    process_user_seconds=delta('proc_user_ticks') / tick_hz,
                    process_system_seconds=delta('proc_system_ticks') / tick_hz,
                    cpu_us_per_admitted_tx=(delta('proc_user_ticks') + delta('proc_system_ticks')) * 1e6 / tick_hz / n if n else None,
                    device_read_GiB=delta('dev_read_sectors') * 512 / 2**30,
                    device_write_GiB=delta('dev_write_sectors') * 512 / 2**30,
                    sampled_peak_rss_GiB=max((int(x['proc_rss_pages']) * page_bytes / 2**30 for x in observed), default=None))
        if memory:
            ma, mb = [nearest(memory, 'unix_ms', t // 1000) for t in (begin, end)]
            inside = [r for r in memory if begin <= int(r['unix_ms']) * 1000 <= end]
            item['cache'] = dict(begin_sample_gap_ms=int(ma['unix_ms']) - begin // 1000,
                                 end_sample_gap_ms=int(mb['unix_ms']) - end // 1000,
                                 begin_loan_bytes=int(ma['cache_pipeline_reserved_now']),
                                 end_loan_bytes=int(mb['cache_pipeline_reserved_now']),
                                 sampled_max_loan_bytes=max((int(r['cache_pipeline_reserved_now']) for r in inside), default=None),
                                 reclaim_count=int(mb['cache_pipeline_reclaims']) - int(ma['cache_pipeline_reclaims']),
                                 reclaim_ns=int(mb['cache_pipeline_reclaim_ns']) - int(ma['cache_pipeline_reclaim_ns']))
        if scans:
            sa, sb = [nearest(scans, 'unix_us', t) for t in (begin, end)]
            scan_delta = {k: int(sb[k]) - int(sa[k]) for k in
                          ('scans', 'items', 'runs', 'pages', 'scan_io_bytes', 'cmp_read_bytes', 'cmp_write_bytes',
                           'admission_requests', 'admission_wait_ns')}
            item['engine_interval'] = dict(begin_gap_us=int(sa['unix_us']) - begin,
                                            end_gap_us=int(sb['unix_us']) - end,
                                            **scan_delta,
                                            runs_per_scan=scan_delta['runs'] / scan_delta['scans'] if scan_delta['scans'] else None,
                                            pages_per_scan=scan_delta['pages'] / scan_delta['scans'] if scan_delta['scans'] else None)
        results.append(item)
    return results


def report(root, arm):
    metrics = json.loads((root / 'summary.json').read_text())
    assert metrics['validation'] == 'PASS'
    text = (root / 'run.log').read_text()
    result = dict(arm=arm, root=str(root), load_inserts_s=metrics['load_inserts_s'],
                  phases=metrics['phases'], complete=metrics['complete'], resources=resources(root, metrics),
                  whole_process_hwm_GiB=metrics['whole_process_resources']['Maximum resident set size (kbytes)'] / 2**20,
                  histogram_bytes=metrics['config']['histogram_bytes'],
                  interval_records=intervals(root, metrics))
    if arm.startswith('axiom'):
        marker = '[axiom-write-stalls] phase=foreground'
        assert text.count(marker) == 1
        before, after = text.split(marker)
        result['close'] = dict(optional_admissions_before=before.count('[scan-fold-policy]'),
                               optional_admissions_after=after.count('[scan-fold-policy]'))
        assert result['close']['optional_admissions_after'] == 0
        fpr = [validate_phases.fields(s) for s in text.splitlines() if s.startswith('[axiom-routing-fpr]')]
        assert len(fpr) == 1
        result['routing_fpr'] = fpr[0]
        result['sharing'] = json.loads((root / 'shared-cache.json').read_text())
    save(root / 'transition-analysis.json', result)
    report_text = (f'# Continuous transitions — {arm}\n\n'
                   f'Fresh 5B load: {result["load_inserts_s"]:,.0f} inserts/s. Whole-process HWM: '
                   f'{result["whole_process_hwm_GiB"]:.6f} GiB. Final cleanup: '
                   f'{metrics["complete"]["cleanup_seconds"]:.6f}s.\n\n'
                   '| Phase | Successful tx/s | Scan rows/s | Late completions | Tail ms |\n'
                   '|---|---:|---:|---:|---:|\n')
    for p in metrics['phases']:
        report_text += (f'| {p["slot"]}: {p["name"]} | {p["admitted_successful_tx_s"]:,.2f} | '
                        f'{p["scan_rows_s"]:,.2f} | {p["late_completions"]} | {p["tail_us"]/1000:.3f} |\n')
    report_text += ('\nEach phase is 300s of admissions, with late calls charged to their original phase; '
                    'within-deadline rates are separately retained in summary.json. All clients remain open '
                    'across workload phases. No forced drain or reset at those boundaries. Splinter retains '
                    'its separately timed load-to-run reopen before the first C phase.\n\n'
                    'Per-operation exact phase HDR percentiles are in summary.json. intervals.jsonl retains '
                    'completion-rate/mean-latency changes and coarse p99 bounds from cumulative log2 buckets. '
                    'Live atomic fields are not a single transactional snapshot; their count skew is disclosed. '
                    'Do not present coarse bounds as exact interval percentiles.\n\n'
                    'Resource intervals use the nearest samples, with boundary gaps recorded. Device I/O '
                    'includes foreground and background work. CPU/op similarly includes the engine and driver. '
                    'A five-minute endpoint is not proof of steady state. Seeds match, but concurrency and '
                    'timed completion differ; request streams and database histories are not identical. '
                    'One trial per arm, no statistical-significance claim.\n')
    with (root / 'RESULTS.md').open('x') as out:
        out.write(report_text)
    paths = [root / n for n in ('transition-analysis.json', 'intervals.jsonl', 'RESULTS.md')]
    with (root / 'analysis-results.sha256').open('x') as out:
        for p in paths:
            out.write(build_phases.digest(p) + '  ' + str(p) + '\n')
    subprocess.run(['sha256sum', '-c', 'analysis-results.sha256'], cwd=root, check=True)
    return result


def comparison(root, reports):
    with (root / 'RESULTS.md').open('x') as out:
        out.write('# Initial 5B continuous-workload comparison\n\n')
        out.write('| Arm | Load inserts/s | C1 tx/s | A tx/s | E tx/s | Mixed tx/s | C2 tx/s | HWM GiB | Cleanup s |\n')
        out.write('|---|---:|---:|---:|---:|---:|---:|---:|---:|\n')
        for r in reports:
            rates = ' | '.join(f'{p["admitted_successful_tx_s"]:,.0f}' for p in r['phases'])
            out.write(f'| {r["arm"]} | {r["load_inserts_s"]:,.0f} | {rates} | '
                      f'{r["whole_process_hwm_GiB"]:.3f} | {r["complete"]["cleanup_seconds"]:.3f} |\n')
        out.write('\nFive 300s phases, 96 clients, WAL off; per-arm reports contain lifecycle, sampling, '
                  'different-history and single-trial caveats, latency and useful-work accounting. '
                  'These complete the initial schedule, not moving-hot-set, burst, steady-state or larger-plan work.\n')
    save(root / 'comparison.json', reports)
