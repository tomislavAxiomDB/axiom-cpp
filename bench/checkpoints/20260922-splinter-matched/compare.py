#!/usr/bin/env python3
"""Read-only comparison of completed WAL-off 5B-load/1B-A result packets."""
import argparse
import csv
import json
import pathlib
import re
import subprocess

BASE = pathlib.Path('/home/ubuntu/axiom-splinter-wal-off-A-5b.20260921.0jmn41s8')
AXIOM = pathlib.Path('/home/ubuntu/axiom-memtable8x-A-5b.20260922.iefgpbbm')


def read_result(root):
    status = dict(line.split('=', 1) for line in (root / 'tracked-service.status').read_text().splitlines()
                  if '=' in line)
    for key, value in dict(state='EXITED', exit='0', validation='PASS', permission_restore='PASS').items():
        if status.get(key) != value:
            raise ValueError(f'{root}: not successfully complete: {key}')
    subprocess.run(['sha256sum', '-c', 'completed-results.sha256'], cwd=root,
                   stdout=subprocess.DEVNULL, check=True)
    report = json.loads((root / 'summary.json').read_text())
    if (report['validation'] != 'PASS' or report['wal_enabled'] is not False
            or report['records'] != 5_000_000_000 or report['transactions'] != 1_000_000_000
            or report['workload'] != 'A'):
        raise ValueError('incomparable result: ' + str(root))
    m, r = report['metrics'], report['whole_process_resources']
    latency = {}
    for op, body in re.findall(r'\[(READ|UPDATE): ([^]]+)\]', report['final_workload_histogram']):
        latency[op] = {key: float(value) for key, value in re.findall(
            r'\b(Avg|99|99\.9|99\.99)=([0-9.]+)', body)}
    with (root / 'cpu-io-samples.tsv').open() as stream:
        metadata = stream.readline()
        samples = list(csv.DictReader(stream, delimiter='\t'))
    first, last = samples[0], samples[-1]
    cpu_hz = int(re.search(r'clk_tck=(\d+)', metadata)[1])
    delta = lambda name: int(last[name]) - int(first[name])
    return dict(root=str(root), validation='PASS',
                load_ops_s=m['Load throughput(ops/sec)'], a_ops_s=m['Run throughput(ops/sec)'],
                load_seconds=m['Load runtime(sec)'], a_seconds=m['Run runtime(sec)'],
                transition_seconds=m.get('Load-to-run transition(sec)', 0),
                cleanup_seconds=m['Run cleanup(sec)'],
                end_to_end_phases_seconds=sum(m.get(k, 0) for k in (
                    'Load runtime(sec)', 'Load-to-run transition(sec)',
                    'Run runtime(sec)', 'Run cleanup(sec)')),
                peak_rss_gib=r['Maximum resident set size (kbytes)'] / 2**20,
                cpu_seconds=r['User time (seconds)'] + r['System time (seconds)'],
                sampled_cpu_seconds=(delta('proc_user_ticks') + delta('proc_system_ticks')) / cpu_hz,
                sampled_device_read_gib=delta('dev_read_sectors') / 2**21,
                sampled_device_write_gib=delta('dev_write_sectors') / 2**21,
                workload_latency_us=latency,
                cache_bytes=report['cache_capacity_bytes'],
                memtable_bytes=report.get('memtable_capacity_bytes'),
                load_clients=m['Load threads'], workload_clients=m['Run threads'])


def compare(candidate):
    reports = {'splinter_6g_control': read_result(BASE),
               'splinter_matched_candidate': read_result(candidate),
               'axiom_8x': read_result(AXIOM)}
    c, b, a = (reports[k] for k in ('splinter_matched_candidate', 'splinter_6g_control', 'axiom_8x'))
    metrics = ('load_ops_s', 'a_ops_s', 'peak_rss_gib', 'cpu_seconds',
               'end_to_end_phases_seconds', 'sampled_device_read_gib', 'sampled_device_write_gib')
    return dict(reports=reports,
                candidate_vs_splinter_control_pct={k: 100 * (c[k] / b[k] - 1) for k in metrics},
                candidate_vs_axiom_pct={k: 100 * (c[k] / a[k] - 1) for k in metrics},
                caveats=['Cache and memtable size change together; this measures their combined effect.',
                         'One existing control and one candidate; not a repeated-trial uncertainty estimate.',
                         'All WAL off, direct I/O, same record framing and workload mix.',
                         'Splinter 20 load clients versus Axiom 16; all use 96 workload clients.',
                         'Whole-process HWM is peak RSS, not final RSS or nominal cache size.',
                         'Device counters cover the whole sampled process, including close/reopen and cleanup.'])


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('candidate', type=pathlib.Path)
    args = parser.parse_args()
    print(json.dumps(compare(args.candidate), indent=2))
