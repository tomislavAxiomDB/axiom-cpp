#!/usr/bin/env python3
"""Report the completed all-tier E candidate; no database access or new control."""
import argparse
import json
import pathlib
import sys

HERE = pathlib.Path('/home/ubuntu/axiom-rolling-oversized/bench/checkpoints/20260924-relative-sizing')
sys.path.insert(0, str(HERE))
import endpoint
import finish


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=pathlib.Path)
    root = parser.parse_args().root.resolve()
    endpoint.completed(root, False)
    reports = finish.reports
    arm = endpoint.arm(False)
    analysis = reports.compare_fold_policy.analyze(root, allow_elastic=True)
    reports.check_report_inputs(arm, analysis)
    endpoint.require(not analysis['emitted_transient_profile_checks']['violations'],
                     'transient memory violation')
    topology = finish.geometry.analyze(root)
    finish.validate_geometry(topology)
    widths = finish.effective_k.analyze(root, topology)
    sharing = reports.analyze_cache_sharing.analyze(root)
    shared = json.loads((root/'shared-cache.json').read_text())
    text = reports.report_text('All-tier small-resident growth E-on', arm, analysis,
                               sharing, shared, topology, widths)
    text += ('\nThis is the same frozen engine SHA256 as the completed all-tier mixed candidate: '
             + endpoint.SHA + '. E tests high scan pressure with only 5% inserts. '
             'No new control was run. The earlier sharing-on E result, 169,158 tx/s at '
             '/home/ubuntu/axiom-shared-cache-ef.20260923.3pt1_wi1/runs/E, used an earlier '
             'loader/folding policy; it is a historical version comparison, not an '
             'isolated all-tier-growth ablation. Requests are independently random-seeded.\n')
    artifacts = []
    for name, value in (('standalone-analysis.json', analysis), ('geometry.json', topology),
        ('live-run-effective-k.json', widths), ('sharing-analysis.json', sharing)):
        reports.save_json(root/name, value)
        artifacts.append(root/name)
    reports.immutable(root/'RESULTS.md', text.encode())
    artifacts.append(root/'RESULTS.md')
    snapshot = root/'analysis-tools'
    snapshot.mkdir(exist_ok=True)
    sources = [pathlib.Path(__file__).resolve(), pathlib.Path(endpoint.__file__),
        HERE/'test_endpoint.py', pathlib.Path(finish.__file__),
        pathlib.Path(finish.geometry.__file__), pathlib.Path(finish.effective_k.__file__),
        pathlib.Path(reports.__file__), pathlib.Path(reports.campaign.__file__),
        pathlib.Path(reports.campaign.support.__file__),
        pathlib.Path(reports.compare_fold_policy.__file__),
        pathlib.Path(reports.analyze_cache_sharing.__file__),
        HERE.parents[2]/'bench/analyze_ycsb_interval.py']
    for source in sources:
        target = snapshot/source.name
        reports.immutable(target, source.read_bytes())
        artifacts.append(target)
    reports.immutable(root/'analysis-results.sha256', ''.join(
        f'{endpoint.digest(p)}  {p}\n' for p in sorted(artifacts)).encode())
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256', 'analysis-results.sha256'):
        endpoint.command('sha256sum', '--check', '--quiet', name, cwd=root)
    print(json.dumps(dict(validation='PASS', metrics=analysis['metrics'],
        HWM_GiB=analysis['peak_process_RSS_GiB'], parent_evaluation_complete=False), indent=2))


if __name__ == '__main__':
    main()
