#!/usr/bin/env python3
"""Read-only native inputs; create immutable mixed competitor result reports."""
import argparse
import csv
import datetime
import json
import pathlib
import re

import rocks_mixed_campaign as rocks
import splinter_mixed_campaign as splinter

support = rocks.support
HEARTBEAT = re.compile(r'^(\d{4}-\d\d-\d\d \d\d:\d\d:\d\d) (\d+) sec:')


def phase_starts(path):
    phase, starts = 'load', {}
    for line in path.read_text().splitlines():
        if line.startswith('Run threads:'):
            phase = 'run'
        elif line.startswith('Run runtime(sec):'):
            phase = 'cleanup'
        match = HEARTBEAT.match(line)
        if match and int(match[2]) == 0:
            support.require(phase in ('load', 'run') and phase not in starts, 'ambiguous phase start')
            starts[phase] = datetime.datetime.strptime(match[1], '%Y-%m-%d %H:%M:%S').replace(
                tzinfo=datetime.timezone.utc).timestamp()
    support.require(set(starts) == {'load', 'run'}, 'missing phase zero heartbeat')
    return starts


def resource_intervals(path, intervals):
    endpoints = {name: [] for name in intervals}
    with path.open() as stream:
        metadata = dict(re.findall(r'(\w+)=(\d+)', stream.readline()))
        hz = int(metadata['clk_tck'])
        support.require(hz > 0, 'invalid clock ticks')
        for row in csv.DictReader(stream, delimiter='\t'):
            stamp = int(row['unix_us']) / 1e6
            for name, (start, duration) in intervals.items():
                if start <= stamp <= start + duration:
                    pair = endpoints[name]
                    if not pair:
                        pair.append(row)
                    if len(pair) == 1:
                        pair.append(row)
                    else:
                        pair[-1] = row
    results = {}
    keys = ('proc_user_ticks', 'proc_system_ticks', 'dev_read_sectors', 'dev_write_sectors',
            'dev_reads', 'dev_writes')
    for name, pair in endpoints.items():
        support.require(len(pair) == 2, 'no enclosed resource samples: ' + name)
        first, last = pair
        seconds = (int(last['unix_us']) - int(first['unix_us'])) / 1e6
        delta = {key: int(last[key]) - int(first[key]) for key in keys}
        support.require(seconds > 0 and all(value >= 0 for value in delta.values()),
                        'invalid resource counter interval: ' + name)
        cpu = (delta['proc_user_ticks'] + delta['proc_system_ticks']) / hz
        results[name] = dict(sample_seconds=seconds, requested_seconds=intervals[name][1],
            coverage_fraction=seconds / intervals[name][1], cpu_total_seconds=cpu,
            cpu_user_seconds=delta['proc_user_ticks'] / hz,
            cpu_system_seconds=delta['proc_system_ticks'] / hz,
            read_GiB=delta['dev_read_sectors'] / 2**21, write_GiB=delta['dev_write_sectors'] / 2**21,
            reads=delta['dev_reads'], writes=delta['dev_writes'])
    return results


def analyze(result, summary):
    support.require(summary['records'] == 5000000000 and summary['transactions'] == 1000000000 and
                    summary['workload'] == 'M1', 'not a full 5B mixed result')
    starts = phase_starts(result / 'run.log')
    metrics = summary['metrics']
    intervals = {phase: (starts[phase], metrics[phase.title() + ' runtime(sec)'])
                 for phase in ('load', 'run')}
    resources = resource_intervals(result / 'cpu-io-samples.tsv', intervals)
    latency = {}
    for op, content in re.findall(r'\[([A-Z]+): ([^\]]+)\]', summary['final_workload_histogram']):
        latency[op] = {key: float(value) for key, value in re.findall(r'(\w+(?:\.\d+)?)=([\d.]+)', content)
                       if key != 'Count'}
    whole = summary['whole_process_resources']
    run_seconds = metrics['Run runtime(sec)']
    cleanup = metrics['Run cleanup(sec)']
    transition = metrics.get('Load-to-run transition(sec)', 0)
    return dict(engine=summary['engine'], validation='PASS', records=summary['records'],
        transactions=summary['transactions'], metrics=metrics,
        logical_counts=summary['mixed_logical_counts'], engine_calls=summary['workload_calls'],
        latency_microseconds=latency, resources=resources,
        whole_process_RSS_HWM_GiB=whole['Maximum resident set size (kbytes)'] / 2**20,
        workload_cpu_us_per_transaction=resources['run']['cpu_total_seconds'] / 1000,
        workload_including_cleanup_tx_s=1000000000 / (run_seconds + cleanup),
        load_transition_workload_cleanup_seconds=metrics['Load runtime(sec)'] + transition + run_seconds + cleanup,
        cache_capacity_bytes=summary['cache_capacity_bytes'], wal_enabled=summary['wal_enabled'],
        caveats=['Single independently random-seeded trial, not identical replay or a statistical claim.',
                 'RMW is non-atomic client Read+Update; per-call latency does not measure combined RMW latency.',
                 'Resources include background activity. Second-resolution zero heartbeats bound enclosed samples; no extrapolation.',
                 'This frozen common driver does not count competitor scan rows/bytes returned. Successful scan counts alone do not prove equal useful rows.',
                 'Configured cache capacity is not measured whole-process memory. RSS HWM covers load, transition, workload and cleanup.'])


def immutable(path, content):
    if path.exists():
        support.require(path.read_bytes() == content, 'derived artifact changed: ' + str(path))
    else:
        with path.open('xb') as stream:
            stream.write(content)


def verified_summary(engine, root):
    status = support.fields(root / 'tracked-service.status')
    if engine == 'rocks':
        return rocks.verify_completed(root, status['unit'], 5000000000, 1000000000)
    campaign_root = root.parent.parent
    config = json.loads((campaign_root / 'campaign.json').read_text())
    support.require(config['root'] == str(campaign_root) and
        config['binary_sha256'] == splinter.BINARY_SHA and
        config['library_sha256'] in rocks.QUALIFIED_SPLINTER_LIBRARIES,
        'unqualified Splinter report library')
    return splinter.verify_completed(root, status['unit'], 5000000000, 1000000000,
        expected_library_sha=config['library_sha256'])[1]


def report_text(data):
    metrics = data['metrics']
    rows = [('Load inserts/s', metrics['Load throughput(ops/sec)']),
            ('Mixed logical tx/s', metrics['Run throughput(ops/sec)']),
            ('Mixed incl cleanup tx/s', data['workload_including_cleanup_tx_s']),
            ('Cleanup seconds', metrics['Run cleanup(sec)']),
            ('Load-to-run transition seconds', metrics.get('Load-to-run transition(sec)', 0)),
            ('Whole-process RSS HWM GiB', data['whole_process_RSS_HWM_GiB']),
            ('Workload CPU us/logical transaction', data['workload_cpu_us_per_transaction']),
            ('Workload device read GiB', data['resources']['run']['read_GiB']),
            ('Workload device write GiB', data['resources']['run']['write_GiB'])]
    for op, values in data['latency_microseconds'].items():
        for percentile in ('Avg', '90', '99', '99.9', '99.99'):
            if percentile in values:
                rows.append((op + ' call ' + percentile + ' us', values[percentile]))
    return (f"# {data['engine']}: completed validated 5B mixed result\n\n"
        'Fresh5B +1B logical operations:50%Get,20%update,10%insert,10%clientRMW,10%scan.\n'
        'Zipfian requests, uniform scans1..100, WALoff,96workload clients.\n'
        f"Load clients:{metrics['Load threads']:g}; configured cache:{data['cache_capacity_bytes']:,}bytes.\n"
        'This is a custom synthetic mix, not an official YCSB workload letter.\n\n'
        '| Metric | Result |\n|---|---:|\n' + '\n'.join(f'| {label} | {value:,.6f} |' for label, value in rows) +
        '\n\n' + '\n\n'.join(data['caveats']) +
        '\n\nExact logical counts: ' + json.dumps(data['logical_counts'], sort_keys=True) +
        '\n\nThe parent comprehensive evaluation remains unfinished.\n')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('engine', choices=('rocks', 'splinter'))
    parser.add_argument('result', type=pathlib.Path)
    args = parser.parse_args()
    root = args.result.resolve()
    summary = verified_summary(args.engine, root)
    data = analyze(root, summary)
    if args.engine == 'splinter':
        data['library_sha256'] = support.digest(root / 'libsplinterdb.so')
        if data['library_sha256'] != splinter.LIBRARY_SHA:
            data['caveats'].append('Patched Splinter: existing mutable-leaf copy/read-reference release '
                'moved before bound recomputation in sync/async iterators to remove reproduced root/leaf '
                'deadlock. No cache increase or workload change. Library SHA256: ' + data['library_sha256'])
    immutable(root / 'mixed-analysis.json', (json.dumps(data, indent=2, allow_nan=False) + '\n').encode())
    immutable(root / 'RESULTS.md', report_text(data).encode())
    snapshot = root / 'analysis-tools'
    snapshot.mkdir(exist_ok=True)
    sources = [pathlib.Path(__file__).resolve(), pathlib.Path(__file__).with_name('test_finish_competitor_mixed.py'),
               pathlib.Path(rocks.__file__), pathlib.Path(splinter.__file__),
               pathlib.Path(rocks.static_campaign.__file__), pathlib.Path(rocks.competitor_profiles.__file__),
               pathlib.Path(support.__file__)]
    for source in sources:
        immutable(snapshot / source.name, source.read_bytes())
    artifacts = [root / 'RESULTS.md', root / 'mixed-analysis.json', *snapshot.iterdir()]
    manifest = ''.join(f'{support.digest(path)}  {path}\n' for path in sorted(artifacts))
    immutable(root / 'analysis-results.sha256', manifest.encode())
    support.command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=root)
    print(json.dumps(data, indent=2, allow_nan=False))


if __name__ == '__main__':
    main()
