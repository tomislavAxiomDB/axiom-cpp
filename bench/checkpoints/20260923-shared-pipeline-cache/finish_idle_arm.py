#!/usr/bin/env python3
"""Validate and archive a completed repair arm; reads logs, never database data."""
import json
import pathlib
import subprocess
import sys

import bcd_campaign as support

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parents[2]
campaign = pathlib.Path(sys.argv[1]).resolve()
letter = sys.argv[2]
config = json.loads((campaign / 'campaign.json').read_text())
assert letter in config['arms']
root = campaign / 'runs' / letter
status = support.fields(root / 'tracked-service.status')
support.verify_completed(root, status['unit'], letter, config['binary_sha256'])
control = pathlib.Path(config['controls'][letter])


def run_json(name, argv, redirect=False):
    output = root / name
    if not output.exists():
        if redirect:
            with output.open('x') as stream:
                subprocess.run(argv, stdout=stream, check=True)
        else:
            subprocess.run([*argv, '--output', str(output)], check=True)
    return json.loads(output.read_text())


comparison = run_json('comparison-vs-original-sharing.json', [
    'python3', '-B', str(REPO / 'bench/compare_fold_policy.py'), str(control), str(root), '--allow-elastic-cache'])
sharing = run_json('sharing-analysis.json', [
    'python3', '-B', str(HERE / 'analyze_cache_sharing.py'), str(root)])
geometry = run_json('geometry.json', [
    'python3', '-B', '/home/ubuntu/axiom-main/bench/checkpoints/20260922-rolling-cohorts/geometry.py', str(root)], True)[0]
k = run_json('live-run-effective-k.json', [
    'python3', '-B', str(REPO / 'bench/checkpoints/20260922-oversized-incoming/effective_k.py'),
    str(root), str(root / 'geometry.json')])
assert all(t['reconstructed_records'] == t['routing']['entries'] for t in geometry['final_non_l0'])
before, after = comparison['baseline'], comparison['candidate']
old_sharing = json.loads((control / 'sharing-analysis.json').read_text())
old_metrics, metrics = before['metrics'], after['metrics']
rows = []


def row(label, a, b, fmt='.6f'):
    rows.append(f'| {label} | {format(a, fmt)} | {format(b, fmt)} |')


for label, key, fmt in (
    ('Load inserts/s', 'Load throughput(ops/sec)', ',.0f'),
    ('Workload ops/s', 'Run throughput(ops/sec)', ',.0f'),
    ('Load seconds', 'Load runtime(sec)', '.3f'),
    ('Workload seconds', 'Run runtime(sec)', '.3f'),
    ('Cleanup seconds', 'Run cleanup(sec)', '.5f')):
    row(label, old_metrics[key], metrics[key], fmt)
row('Workload incl cleanup ops/s', before['throughput_including_cleanup_ops_s'], after['throughput_including_cleanup_ops_s'], ',.0f')
row('Load+workload+cleanup seconds', before['load_run_cleanup_seconds'], after['load_run_cleanup_seconds'], '.5f')
row('Whole-process RSS HWM GiB', before['peak_process_RSS_GiB'], after['peak_process_RSS_GiB'])
row('Mean cache loan MiB', old_sharing['weighted_loan_MiB'], sharing['weighted_loan_MiB'])
row('Zero-loan time %', old_sharing['zero_loan_percent'], sharing['zero_loan_percent'])
row('SST page-cache hit %', 100 * old_sharing['page_cache_hit_fraction'], 100 * sharing['page_cache_hit_fraction'])
row('Workload read GiB', before['workload_resources']['read_GiB'], after['workload_resources']['read_GiB'])
row('Workload write GiB', before['workload_resources']['write_GiB'], after['workload_resources']['write_GiB'])
row('Workload CPU seconds', before['workload_resources']['cpu_total_seconds'], after['workload_resources']['cpu_total_seconds'], '.2f')
row('Workload CPU us/op', before['workload_cpu_us_per_operation'], after['workload_cpu_us_per_operation'])
row('Whole-process CPU seconds', before['whole_process_cpu_seconds'], after['whole_process_cpu_seconds'], '.2f')
row('Routing BPE excluding fences', before['routing']['bpe_without_fences'], after['routing']['bpe_without_fences'])
row('Measured negative-query FPR %', 100 * before['fpr']['query_fpr'], 100 * after['fpr']['query_fpr'])
for op, values in after['latency_microseconds'].items():
    for metric in ('Avg', '99'):
        row(f'{op} latency {metric} us', before['latency_microseconds'][op][metric], values[metric], '.2f')
relative = {key: (comparison[key] - 1) * 100 for key in (
    'throughput_ratio', 'throughput_ratio_including_cleanup', 'workload_cpu_per_operation_ratio',
    'whole_process_cpu_ratio', 'load_run_cleanup_time_ratio', 'peak_RSS_ratio',
    'workload_read_bytes_ratio', 'workload_write_bytes_ratio')}
live_k = sorted({r['effective_k'] for level in k['non_l0_levels'] for r in level['runs']
                 if r['effective_k'] is not None})
report = root / 'RESULTS.md'
if not report.exists():
    text = f'''# {letter}: cache-policy repair, completed PASS

Fresh5B records,{config['arms'][letter]:,} operations,16load/96workload,WALoff,
608MiB pipeline,64KiB obligatory floor,sharingon,targetFPR.025,rolling bottom+
oversizedincomingfold. Control: {control}.

| Metric | Original sharing | Repaired policy |
|---|---:|---:|
''' + '\n'.join(rows) + f'''

Throughput change {relative['throughput_ratio']:+.3f}%; including cleanup
{relative['throughput_ratio_including_cleanup']:+.3f}%; CPU/op
{relative['workload_cpu_per_operation_ratio']:+.3f}%; read I/O
{relative['workload_read_bytes_ratio']:+.3f}%. One fresh-load pair, not statistical
significance. Phase resource samples include background work and omit partial
boundary intervals; independent compaction timing/topology can differ. A small
throughput difference is not established as a causal win or regression.

Live non-L0 effective K values: {live_k}, globalK{k['global_k']}.
All reconstructed final populations match native routing counts; historical
missing input-log records: {len(geometry['missing_logged_inputs'])}. See full
geometry/K caveats in their JSON, not a claim of complete transient coverage.
Pipeline/fold/workspace validators passed; obligatory floor remains65536B;
terminal memtable/cache reservations are0. Sampled shrink with writer reclaims:
{sharing['observed_shrink_in_intervals_with_write_reclaims_MiB']:.6f}MiB out of
{sharing['observed_net_shrink_MiB']:.6f}MiB observed reductions (interval correlation,
not exact causal attribution). Source implementation uses no forecast shedding.

Native workload/read-failure validators passed, exit0, permissions restored.
Exact unit/PID/ticks and final timings: tracked-service.status. All source,
binary, logs and derived results reside on root EBS with separate SHA manifests.
'''
    report.write_text(text)
support.freeze(root, 'analysis-results.sha256', [root / name for name in (
    'RESULTS.md', 'comparison-vs-original-sharing.json', 'sharing-analysis.json',
    'geometry.json', 'live-run-effective-k.json')])
for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256', 'analysis-results.sha256'):
    support.command('sha256sum', '--check', '--quiet', name, cwd=root)
print(json.dumps(dict(arm=letter, validation='PASS', metrics=metrics, changes_percent=relative,
    mean_loan_MiB=sharing['weighted_loan_MiB'], zero_loan_percent=sharing['zero_loan_percent'],
    cache_hit_percent=100 * sharing['page_cache_hit_fraction'], live_effective_k=live_k,
    RSS_HWM_GiB=after['peak_process_RSS_GiB'], fpr=after['fpr']['query_fpr']), indent=2))
