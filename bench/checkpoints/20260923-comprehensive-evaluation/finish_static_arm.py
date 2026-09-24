#!/usr/bin/env python3
"""Report completed static 5B arms; never open, launch, or stop a database.

Native inputs/results are immutable. Derived files are create-only or verified
identical on reuse. Qualifications are deliberately excluded from 5B reports.
"""
import argparse
import json
import pathlib
import subprocess
import sys

import static_campaign as campaign

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parents[2]
CACHE_TOOLS = REPO / 'bench/checkpoints/20260923-shared-pipeline-cache'
sys.path.insert(0, str(CACHE_TOOLS))
sys.path.insert(0, str(REPO / 'bench'))
import analyze_cache_sharing
import compare_fold_policy

GEOMETRY = pathlib.Path('/home/ubuntu/axiom-main/bench/checkpoints/20260922-rolling-cohorts/geometry.py')
EFFECTIVE_K = REPO / 'bench/checkpoints/20260922-oversized-incoming/effective_k.py'


def immutable(path, content):
    if path.exists():
        campaign.require(path.read_bytes() == content, 'derived artifact changed: ' + str(path))
    else:
        with path.open('xb') as stream:
            stream.write(content)


def save_json(path, value):
    immutable(path, (json.dumps(value, indent=2, allow_nan=False) + '\n').encode())
    return value


def check_report_inputs(arm, analysis):
    campaign.require(arm['records'] == 5_000_000_000, 'qualification is not a 5B result')
    campaign.require(analysis['validation'] == 'PASS', 'unvalidated result')
    campaign.require(analysis['workload'] == arm['workload'], 'wrong workload')
    campaign.require(analysis['metrics']['Run operations(ops)'] == arm['operations'],
                     'wrong logical operation count')
    expected_mode = 'pipeline-sharing' if arm['sharing'] else 'fixed'
    campaign.require(analysis['cache_contract']['mode'] == expected_mode, 'wrong cache mode')
    if arm['workload'] == 'M1':
        counts = analysis['mixed_logical_counts']
        campaign.require(set(counts) == {'READ', 'UPDATE', 'INSERT', 'READMODIFYWRITE', 'SCAN'}
                         and sum(counts.values()) == arm['operations'], 'mixed logical counts')
        campaign.require(sum(analysis['workload_calls'].values()) ==
                         arm['operations'] + counts['READMODIFYWRITE'], 'mixed engine calls')


def report_text(name, arm, analysis, sharing, shared, geometry, effective_k):
    check_report_inputs(arm, analysis)
    metrics = analysis['metrics']
    resource = analysis['workload_resources']
    scan = analysis['final_scan']
    live_k = sorted({r['effective_k'] for level in effective_k['non_l0_levels']
                     for r in level['runs'] if r['effective_k'] is not None})
    rows = [
        ('Load inserts/s', metrics['Load throughput(ops/sec)']),
        ('Workload logical operations/s', metrics['Run throughput(ops/sec)']),
        ('Workload incl cleanup logical operations/s', analysis['throughput_including_cleanup_ops_s']),
        ('Load seconds', metrics['Load runtime(sec)']),
        ('Workload seconds', metrics['Run runtime(sec)']),
        ('Cleanup seconds', metrics['Run cleanup(sec)']),
        ('Whole-process RSS HWM GiB', analysis['peak_process_RSS_GiB']),
        ('Mean charged cache loan MiB', sharing['weighted_loan_MiB']),
        ('Peak charged cache loan MiB', shared['charged_peak_loan_bytes'] / 2**20),
        ('Combined point/scan SST-cache lookup hit %', 100 * sharing['page_cache_hit_fraction']),
        ('Workload CPU us/logical operation', analysis['workload_cpu_us_per_operation']),
        ('Whole-process CPU seconds', analysis['whole_process_cpu_seconds']),
        ('Workload device read GiB', resource['read_GiB']),
        ('Workload device write GiB', resource['write_GiB']),
        ('Routing bits/physical entry excluding fences', analysis['routing']['bpe_without_fences']),
        ('Measured negative-query FPR %', 100 * analysis['fpr']['query_fpr'])]
    for operation, values in analysis['latency_microseconds'].items():
        for percentile in ('Avg', '90', '99', '99.9', '99.99'):
            if percentile in values:
                rows.append((f'{operation} call latency {percentile} us', values[percentile]))
    profile = {
        'M1': 'Custom synthetic mix: 50% point reads, 20% updates, 10% inserts, '
              '10% client RMW, 10% scans. Investigator-chosen, not canonical or trace-derived.',
        'E': 'YCSB E: 95% scans, 5% inserts.',
        'F': 'YCSB F: 50% point reads, 50% client RMW.'}[arm['workload']]
    return f'''# {name}: completed, validated 5B result

{profile}
Fresh 5B records, {arm['operations']:,} logical operations, 16 load/96 workload
clients, WAL off, target FPR 2.5%, 608 MiB pipeline, 64 KiB separately funded
obligatory cache floor, sharing {'ON' if arm['sharing'] else 'OFF'}, current loader,
rolling bottom and oversized-incoming fold. Scan lengths are uniform 1..100.
One client RMW is one logical operation but two engine calls; no atomic RMW
guarantee is implied. The unchanged driver records per-call latencies, not
combined RMW latency. This is one trial, not a statistical speedup claim.

| Metric | Result |
|---|---:|
''' + '\n'.join(f'| {label} | {value:,.6f} |' for label, value in rows) + f'''

Exact logical mixed counts: {json.dumps(analysis['mixed_logical_counts'], sort_keys=True)}.
Engine calls: {json.dumps(analysis['workload_calls'], sort_keys=True)}.

Cache lookup counters combine scan and point-read page-cache consultations;
they are not the fraction of point Gets served from cache. Mean/peak loans
include payload plus slab metadata, not useful resident pages. Point-read
ratios in sharing-analysis.json use actual READ calls (including RMW reads),
not total logical operations. A missing READ denominator is null.

Native exit0, operation/error checks, memory/workspace checks and restored
permissions PASS. Final reconstructed non-L0 populations match native routing
counts. Live effective TRLMap K values: {live_k}; global K: {effective_k['global_k']}.
Historical missing logged inputs: {len(geometry['missing_logged_inputs'])};
ambiguity/coverage limitations remain explicit in the JSON reports. These K
values are routing precision, not the number of runs permitted in a tree level.

```json
{json.dumps(dict(scan=scan, fold_claims=analysis['fold_claims_by_phase']), indent=2)}
```

Sampled CPU/I/O intervals include background work and are bounded by recorded
phase timestamps; they are not exact foreground-only attribution. No extra
profiling, database reads, or benchmark execution is performed by this analysis.
Native inputs/results and derived reports/tools have separate SHA256 manifests.
The parent comprehensive evaluation remains unfinished after this individual arm.
'''


def foreground_arm(root, name, config):
    campaign.require(config['root'] == str(root) and name == 'M1-on' and
        config['candidate'] == 'foreground-byte-folds' and config['qualification_only'] is False and
        config['records'] == 5000000000 and config['operations'] == 1000000000,
        'wrong/full-scale candidate identity')
    return dict(workload='M1', records=5000000000, operations=1000000000, sharing=True)


def remaining_control_arm(root, name, config):
    """Bind a missing sharing control to its exact archived on-build/profile."""
    import remaining_controls_campaign as controls
    campaign.require(config.get('root') == str(root) and
        config.get('arms') == controls.ARMS and config.get('profiles') == controls.PROFILES,
        'wrong remaining-controls campaign')
    campaign.require(name in ('M1-off', 'E-off', 'F-off'),
                     'not a full remaining sharing-off control')
    arm = dict(config['arms'][name])
    reference = (controls.MODERN if name == 'M1-off' else
                 controls.EF / arm['workload'])
    campaign.require(config.get('controls', {}).get(name) == str(reference),
                     'wrong matched sharing-on reference')
    return arm, controls.PROFILES[arm['profile']]['sha'], reference


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    parser.add_argument('arm', choices=tuple(campaign.ARMS))
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--foreground-candidate', action='store_true',
                        help='report a completed standalone foreground-byte policy candidate')
    mode.add_argument('--remaining-controls', action='store_true',
                      help='report a completed archived-build sharing-off control')
    args = parser.parse_args()
    root = args.root.resolve()
    if args.foreground_candidate:
        config = json.loads((root / 'candidate.json').read_text())
        arm = foreground_arm(root, args.arm, config)
        campaign.SHA = config['binary_sha256']
        result = root
    elif args.remaining_controls:
        import remaining_controls_campaign as controls
        config = json.loads((root / 'campaign.json').read_text())
        arm, campaign.SHA, reference = remaining_control_arm(root, args.arm, config)
        for manifest in ('campaign-inputs.sha256', 'comparison-references.sha256'):
            campaign.command('sha256sum', '--check', '--quiet', manifest, cwd=root)
        controls.verify_reference(reference, arm['workload'], arm['records'],
                                  arm['operations'], campaign.SHA, True)
        result = root / 'runs' / args.arm
    else:
        config = json.loads((root / 'campaign.json').read_text())
        campaign.require(config['root'] == str(root) and config['arms'] == campaign.ARMS,
                         'wrong static campaign')
        arm = config['arms'][args.arm]
        result = root / 'runs' / args.arm
    campaign.require(arm['records'] == 5_000_000_000, 'qualification is not a 5B result')
    status = campaign.support.fields(result / 'tracked-service.status')
    if args.foreground_candidate:
        campaign.require(status['unit'] == config['unit'], 'candidate unit mismatch')
    campaign.verify_completed(result, status['unit'], arm)
    analysis = compare_fold_policy.analyze(result, allow_elastic=True)
    sharing = analyze_cache_sharing.analyze(result)
    geometry = json.loads(subprocess.check_output(
        [sys.executable, '-B', str(GEOMETRY), str(result)], text=True))
    campaign.require(len(geometry) == 1 and all(t['reconstructed_records'] == t['routing']['entries']
        for t in geometry[0]['final_non_l0']), 'geometry/routing disagreement')
    campaign.require(not analysis['emitted_transient_profile_checks']['violations'],
                     'emitted transient memory violation')
    save_json(result / 'geometry.json', geometry)
    effective_k = json.loads(subprocess.check_output([sys.executable, '-B', str(EFFECTIVE_K),
        str(result), str(result / 'geometry.json')], text=True))
    shared = json.loads((result / 'shared-cache.json').read_text())
    name = 'Foreground-byte policy ' + args.arm if args.foreground_candidate else args.arm
    text = report_text(name, arm, analysis, sharing, shared, geometry[0], effective_k)
    if args.foreground_candidate:
        text += ('\nThe baseline was stopped by the user at approximately487M logical operations; '
                 'it is NOT a completed1B comparison. Compare matched workload windows separately.\n')
    if args.remaining_controls:
        text += ('\nEngineering-mechanism ablation of pipeline/cache borrowing, not a '
                 'core TRLMap ablation. Actual RSS is measured, not forced identical.\n'
                 f'Matched sharing-on reference: {reference}\n'
                 f'Exact common binary SHA256: {campaign.SHA}\n'
                 f'Archived profile: {arm["profile"]}. M1 uses the foreground-byte '
                 'fold policy; E/F use their earlier matched build and do not evaluate '
                 'that later policy change. One independent-seed trial per arm.\n')
    for name, value in (('standalone-analysis.json', analysis), ('sharing-analysis.json', sharing),
                        ('live-run-effective-k.json', effective_k)):
        save_json(result / name, value)
    immutable(result / 'RESULTS.md', text.encode())
    snapshot = result / 'analysis-tools'
    snapshot.mkdir(exist_ok=True)
    sources = [pathlib.Path(__file__).resolve(), HERE / 'test_finish_static_arm.py',
        HERE / 'static_campaign.py', pathlib.Path(campaign.support.__file__),
        pathlib.Path(analyze_cache_sharing.__file__), pathlib.Path(compare_fold_policy.__file__),
        REPO / 'bench/analyze_ycsb_interval.py', REPO / 'bench/test_compare_fold_policy.py',
        CACHE_TOOLS / 'test_cache_sharing_analysis.py', GEOMETRY, EFFECTIVE_K]
    if args.remaining_controls:
        sources += [HERE / name for name in ('remaining_controls_campaign.py',
            'test_remaining_controls_campaign.py', 'rocks_mixed_campaign.py',
            'splinter_mixed_campaign.py')]
    for source in sources:
        immutable(snapshot / source.name, source.read_bytes())
    artifacts = [result / name for name in ('RESULTS.md', 'standalone-analysis.json',
        'sharing-analysis.json', 'geometry.json', 'live-run-effective-k.json')] + list(snapshot.iterdir())
    manifest = ''.join(f'{campaign.digest(path)}  {path}\n' for path in sorted(artifacts))
    immutable(result / 'analysis-results.sha256', manifest.encode())
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256', 'analysis-results.sha256'):
        campaign.command('sha256sum', '--check', '--quiet', name, cwd=result)
    print(json.dumps(dict(arm=args.arm, validation='PASS', metrics=analysis['metrics'],
        RSS_HWM_GiB=analysis['peak_process_RSS_GiB'], mixed_logical_counts=analysis['mixed_logical_counts']), indent=2))


if __name__ == '__main__':
    main()
