#!/usr/bin/env python3
"""Archive completed E/F telemetry without pretending an unmatched control exists."""
import json
import pathlib
import shutil
import subprocess
import sys

import analyze_cache_sharing
import bcd_campaign as support

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parents[2]
sys.path.insert(0, str(REPO / 'bench'))
import compare_fold_policy


def main():
    campaign = pathlib.Path(sys.argv[1]).resolve()
    letter = sys.argv[2]
    config = json.loads((campaign / 'campaign.json').read_text())
    assert config['arms'] == {'E': 200000000, 'F': 1000000000} and letter in config['arms']
    support.ARMS = config['arms']
    root = campaign / 'runs' / letter
    status = support.fields(root / 'tracked-service.status')
    support.verify_completed(root, status['unit'], letter, config['binary_sha256'])

    def derive(name, factory):
        path = root / name
        if not path.exists():
            data = factory()
            with path.open('x') as stream:
                stream.write(json.dumps(data, indent=2, allow_nan=False) + '\n')
        return json.loads(path.read_text())

    analysis = derive('standalone-analysis.json', lambda: compare_fold_policy.analyze(root, allow_elastic=True))
    sharing = derive('sharing-analysis.json', lambda: analyze_cache_sharing.analyze(root))
    geometry_script = pathlib.Path('/home/ubuntu/axiom-main/bench/checkpoints/20260922-rolling-cohorts/geometry.py')
    k_script = REPO / 'bench/checkpoints/20260922-oversized-incoming/effective_k.py'
    geometry = derive('geometry.json', lambda: json.loads(subprocess.check_output(
        ['python3', '-B', str(geometry_script), str(root)], text=True)))[0]
    effective_k = derive('live-run-effective-k.json', lambda: json.loads(subprocess.check_output(
        ['python3', '-B', str(k_script), str(root), str(root / 'geometry.json')], text=True)))
    assert all(t['reconstructed_records'] == t['routing']['entries'] for t in geometry['final_non_l0'])
    assert not analysis['emitted_transient_profile_checks']['violations']
    live_k = sorted({r['effective_k'] for level in effective_k['non_l0_levels'] for r in level['runs']
                     if r['effective_k'] is not None})
    metrics = analysis['metrics']
    resources = analysis['workload_resources']
    shared = json.loads((root / 'shared-cache.json').read_text())
    rows = [
        ('Load inserts/s', f"{metrics['Load throughput(ops/sec)']:,.0f}"),
        ('Workload transactions/s', f"{metrics['Run throughput(ops/sec)']:,.0f}"),
        ('Workload incl cleanup transactions/s', f"{analysis['throughput_including_cleanup_ops_s']:,.0f}"),
        ('Load seconds', f"{metrics['Load runtime(sec)']:.3f}"),
        ('Workload seconds', f"{metrics['Run runtime(sec)']:.3f}"),
        ('Cleanup seconds', f"{metrics['Run cleanup(sec)']:.5f}"),
        ('Whole-process RSS HWM GiB', f"{analysis['peak_process_RSS_GiB']:.6f}"),
        ('Mean cache loan MiB', f"{sharing['weighted_loan_MiB']:.6f}"),
        ('Peak charged cache loan MiB', f"{shared['charged_peak_loan_bytes'] / 2**20:.6f}"),
        ('SST page-cache lookup hit %', f"{100 * sharing['page_cache_hit_fraction']:.6f}"),
        ('Workload CPU us/transaction', f"{analysis['workload_cpu_us_per_operation']:.6f}"),
        ('Whole-process CPU seconds', f"{analysis['whole_process_cpu_seconds']:.2f}"),
        ('Workload read GiB', f"{resources['read_GiB']:.6f}"),
        ('Workload write GiB', f"{resources['write_GiB']:.6f}"),
        ('Routing BPE excluding fences', f"{analysis['routing']['bpe_without_fences']:.9f}"),
        ('Measured negative-query FPR %', f"{100 * analysis['fpr']['query_fpr']:.6f}")]
    for op, values in analysis['latency_microseconds'].items():
        for key in ('Avg', '99'):
            rows.append((f'{op} latency {key} us', f'{values[key]:.2f}'))
    report = root / 'RESULTS.md'
    if not report.exists():
        report.write_text(f'''# {letter}: fixed shared-pipeline cache, completed PASS

Fresh5B records,{config['arms'][letter]:,} transactions,16load/96workload clients,
608MiB pipeline,64KiB separately funded obligatory floor,sharingon,WALoff,
targetFPR.025,rolling bottom+oversizedincomingfold. Same qualified engine binary
as repairedA/B/C/D. This is a standalone result, not a matched-control speedup.
E95% scans/5% inserts with uniform lengths1..100; F50% reads/50% RMW. F counts
transactions, not its additional UPDATE calls. The scan batch reader consults
the same SST-page cache; its cache counters are not point-Get counts. Scan-page
counters below distinguish cache-served pages. Point-Get ratios are undefined
for E and are recorded as null, never divided by zero or invented as hit rates.

| Metric | Result |
|---|---:|
''' + '\n'.join(f'| {label} | {value} |' for label, value in rows) + f'''

All native operation/error/WAL/cleanup checks PASS, native exit0, permissions
restored. Joint memtable+elastic bound608MiB and separate fold/workspace bounds
passed; obligatory floor65536B retained; terminal reservations drained to0.
Live effectiveK values:{live_k}, globalK{effective_k['global_k']}; final reconstructed
populations match native routing counts. Historical missing logged inputs:
{len(geometry['missing_logged_inputs'])}. Profile coverage is limited to emitted,
parseable data; see JSON caveats. Resources use sampled phase boundaries and
include background work, not exact foreground-only CPU or I/O attribution.

Workload operation calls: {json.dumps(analysis['workload_calls'], sort_keys=True)}.
Scan counters and fold claims:
```json
{json.dumps(dict(scan=analysis['final_scan'], fold_claims=analysis['fold_claims_by_phase']), indent=2)}
```

Exact lifecycle: tracked-service.status. Source/binary/configuration, raw logs,
counts/latencies, CPU/I/O/RSS, cache, routing, geometry and validation results
are preserved on root EBS with native and derived SHA manifests. No unchanged
control was launched. See standalone-analysis.json for all phase/resource data.
''')
    snapshot = root / 'analysis-tools'
    snapshot.mkdir(exist_ok=True)
    sources = [pathlib.Path(__file__).resolve(), HERE / 'analyze_cache_sharing.py',
               HERE / 'test_cache_sharing_analysis.py', HERE / 'bcd_campaign.py',
               REPO / 'bench/compare_fold_policy.py', REPO / 'bench/analyze_ycsb_interval.py',
               geometry_script, k_script]
    for source in sources:
        target = snapshot / source.name
        if not target.exists():
            shutil.copy2(source, target)
    support.freeze(root, 'analysis-results.sha256', [root / name for name in (
        'RESULTS.md', 'standalone-analysis.json', 'sharing-analysis.json',
        'geometry.json', 'live-run-effective-k.json')] + list(snapshot.iterdir()))
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256', 'analysis-results.sha256'):
        support.command('sha256sum', '--check', '--quiet', name, cwd=root)
    print(json.dumps(dict(arm=letter, validation='PASS', metrics=metrics,
        mean_loan_MiB=sharing['weighted_loan_MiB'], live_effective_k=live_k,
        RSS_HWM_GiB=analysis['peak_process_RSS_GiB'], fpr=analysis['fpr']['query_fpr'],
        workload_CPU_us_per_transaction=analysis['workload_cpu_us_per_operation']), indent=2))


if __name__ == '__main__':
    main()
