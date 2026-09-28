#!/usr/bin/env python3
"""Create-only report for a completed relative-sizing candidate; no DB access."""
import argparse
import json
import pathlib
import sys

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parents[2]
sys.path.insert(0, str(HERE.parent / '20260923-comprehensive-evaluation'))
sys.path.insert(0, str(HERE.parent / '20260922-oversized-incoming'))
import finish_static_arm as reports
import effective_k
import geometry

campaign = reports.campaign
BASELINE = pathlib.Path('/home/ubuntu/axiom-eval-sharing-controls.20260924.x8pa6chb/runs/M1-off')
BASELINE_ON = pathlib.Path('/home/ubuntu/axiom-foreground-fold-5b.20260923.rddeylcr')
BASELINE_V3_ON = pathlib.Path('/home/ubuntu/axiom-relative-sizing-5b-on.20260924.fnbe6thc')
BASELINE_SHA = '46d47622d62ced593c2595680d6c02972f03becd45325f322cfd23bd555e06e3'
BASELINE_V3_SHA = '747fcfd71fd7de42549f2414d268f5394a8b5fe183867e1c1fbba290224f406f'
ARM = dict(workload='M1', records=5_000_000_000, operations=1_000_000_000, sharing=False)


def candidate_identity(root, config):
    campaign.require(config.get('root') == str(root) and
        config.get('candidate') == 'relative-sizing' and
        config.get('qualification_only') is False and
        config.get('records') == ARM['records'] and
        config.get('operations') == ARM['operations'] and
        type(config.get('sharing')) is bool, 'wrong full-scale sizing candidate')
    campaign.require(len(config.get('binary_sha256', '')) == 64 and
        config.get('unit', '').startswith('axiom-ycsb-eval-static-sizing-5b-'),
        'missing candidate provenance')


def comparison_inputs(config):
    campaign.require(type(config.get('sharing')) is bool, 'missing candidate sharing mode')
    arm = dict(ARM, sharing=config['sharing'])
    if config.get('revision') in ('scan-pressure-v4', 'all-tier-growth-v5') and arm['sharing']:
        return arm, BASELINE_V3_ON
    return arm, BASELINE_ON if arm['sharing'] else BASELINE


def analyze_candidate(root, arm):
    # The arm has already passed strict identity/cache-mode validation. Opt in
    # explicitly for ON, without relabelling a borrowed cache as microcache-only.
    return reports.compare_fold_policy.analyze(root, allow_elastic=arm['sharing'])


def validate_geometry(value):
    campaign.require(bool(value['final_non_l0']) and
        all(t['matches_routing'] and t['reconstructed_records'] == t['routing']['entries']
            for t in value['final_non_l0']), 'geometry/routing disagreement')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    args = parser.parse_args()
    root = args.root.resolve()
    config = json.loads((root / 'candidate.json').read_text())
    candidate_identity(root, config)
    arm, baseline_root = comparison_inputs(config)
    mode = 'on' if arm['sharing'] else 'off'
    campaign.SHA = config['binary_sha256']
    campaign.verify_completed(root, config['unit'], arm)
    reference_marker = ('largest_next_tier_run' if config.get('revision') == 'all-tier-growth-v5'
                        else 'largest_bottom_run')
    campaign.require('[config] rolling_relative_sizing=1 reference='+reference_marker in
        (root / 'run.log').read_text(), 'missing activated policy')
    baseline_status = campaign.support.fields(baseline_root / 'tracked-service.status')
    campaign.SHA = BASELINE_V3_SHA if baseline_root == BASELINE_V3_ON else BASELINE_SHA
    campaign.verify_completed(baseline_root, baseline_status['unit'], arm)
    campaign.command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=baseline_root)
    campaign.SHA = config['binary_sha256']
    analysis = analyze_candidate(root, arm)
    reports.check_report_inputs(arm, analysis)
    campaign.require(not analysis['emitted_transient_profile_checks']['violations'],
                     'emitted transient memory violation')
    topology = geometry.analyze(root)
    validate_geometry(topology)
    widths = effective_k.analyze(root, topology)
    sharing = reports.analyze_cache_sharing.analyze(root)
    shared = json.loads((root / 'shared-cache.json').read_text())
    baseline = json.loads((baseline_root / 'standalone-analysis.json').read_text())
    comparison = reports.compare_fold_policy.compare(baseline, analysis)
    content = reports.report_text('Relative-sizing M1-' + mode, arm, analysis, sharing,
                                  shared, topology, widths)
    content += ('\nRelative-sizing candidate versus existing sharing-' + mode + ' reference: ' + str(baseline_root) +
        '\nSame workload distributions and settings, independently random-seeded requests. '
        'No new control. Stable-value fold populations use selected-value conservation counts, '
        'not route-flip work counts. This policy change can change topology, regeneration age '
        'and effective FPR; report those outcomes rather than assume they stayed equal.\n')
    rows = [
        ('Load inserts/s', baseline['metrics']['Load throughput(ops/sec)'], analysis['metrics']['Load throughput(ops/sec)']),
        ('Mixed tx/s', baseline['metrics']['Run throughput(ops/sec)'], analysis['metrics']['Run throughput(ops/sec)']),
        ('Mixed tx/s including cleanup', baseline['throughput_including_cleanup_ops_s'], analysis['throughput_including_cleanup_ops_s']),
        ('Load + mixed + cleanup seconds', baseline['load_run_cleanup_seconds'], analysis['load_run_cleanup_seconds']),
        ('Whole-process HWM GiB', baseline['peak_process_RSS_GiB'], analysis['peak_process_RSS_GiB']),
        ('Whole-process CPU seconds', baseline['whole_process_cpu_seconds'], analysis['whole_process_cpu_seconds']),
        ('Mixed device read GiB', baseline['workload_resources']['read_GiB'], analysis['workload_resources']['read_GiB']),
        ('Mixed device write GiB', baseline['workload_resources']['write_GiB'], analysis['workload_resources']['write_GiB']),
        ('Total sampled device read GiB', baseline['whole_process_sampled_resources_including_load_cleanup']['read_GiB'], analysis['whole_process_sampled_resources_including_load_cleanup']['read_GiB']),
        ('Total sampled device write GiB', baseline['whole_process_sampled_resources_including_load_cleanup']['write_GiB'], analysis['whole_process_sampled_resources_including_load_cleanup']['write_GiB']),
        ('Routing bits/entry, excluding fences', baseline['routing']['bpe_without_fences'], analysis['routing']['bpe_without_fences']),
        ('Negative-query FPR %', 100 * baseline['fpr']['query_fpr'], 100 * analysis['fpr']['query_fpr'])]
    content += '\n| Metric | Previous | Candidate |\n|---|---:|---:|\n'
    content += '\n'.join(f'| {name} | {old:,.6f} | {new:,.6f} |' for name, old, new in rows) + '\n'
    artifacts = []
    for name, value in [('standalone-analysis.json', analysis), ('geometry.json', topology),
        ('live-run-effective-k.json', widths), ('sharing-analysis.json', sharing),
        ('comparison.json', comparison)]:
        reports.save_json(root / name, value)
        artifacts.append(root / name)
    reports.immutable(root / 'RESULTS.md', content.encode())
    artifacts.append(root / 'RESULTS.md')
    snapshot = root / 'analysis-tools'
    snapshot.mkdir(exist_ok=True)
    sources = [pathlib.Path(__file__).resolve(), HERE / 'test_finish.py',
        pathlib.Path(geometry.__file__), HERE / 'test_geometry.py',
        pathlib.Path(effective_k.__file__), pathlib.Path(reports.__file__),
        pathlib.Path(campaign.__file__), pathlib.Path(campaign.support.__file__),
        pathlib.Path(reports.compare_fold_policy.__file__),
        pathlib.Path(reports.analyze_cache_sharing.__file__),
        REPO / 'bench/analyze_ycsb_interval.py']
    for source in sources:
        target = snapshot / source.name
        reports.immutable(target, source.read_bytes())
        artifacts.append(target)
    reports.immutable(root / 'analysis-results.sha256', ''.join(
        f'{campaign.digest(p)}  {p}\n' for p in sorted(artifacts)).encode())
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256', 'analysis-results.sha256'):
        campaign.command('sha256sum', '--check', '--quiet', name, cwd=root)
    print(json.dumps(dict(validation='PASS', metrics=analysis['metrics'],
        RSS_HWM_GiB=analysis['peak_process_RSS_GiB'],
        throughput_ratio=comparison['throughput_ratio'],
        total_seconds_ratio=comparison['load_run_cleanup_time_ratio']), indent=2))


if __name__ == '__main__':
    main()
