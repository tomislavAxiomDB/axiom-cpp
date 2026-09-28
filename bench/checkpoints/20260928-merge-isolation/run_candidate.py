#!/usr/bin/env python3
"""One isolated-merge fresh5B + two-hour candidate; reuse completed baseline."""
import argparse
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
if not (HERE/'growth_campaign.py').exists():
    sys.path.insert(0, str(HERE.parent/'20260926-frontier-and-realism'))
import growth_campaign as growth
import check_stopped_candidate as stopped

BUILD = pathlib.Path('/home/ubuntu/axiom-merge-isolation.20260928.vyHzzhKp')
ANCHOR = pathlib.Path('/home/ubuntu/axiom-growth-splinter.20260927.ogp8nabu/growth.growth-ogp8nabu/runs/splinter-growth-ogp8nabu')
BASELINE = pathlib.Path('/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k/growth.growth-x0nnr9-k/runs/axiom-on-growth-x0nnr9-k')


def continuation(root):
    c = growth.c
    assert not (root/'status.json').exists(), 'no automatic retry'
    try:
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        c.base.command('sha256sum', '--check', '--quiet', 'stopped-predecessor.sha256', cwd=root)
        stopped.check()
        c.base.completed(ANCHOR); c.base.completed(BASELINE)
        growth.build.common.prior.support.no_measurement()
        child = growth.child_path(root)
        growth.settings.configure(child)
        result, identity = c.base.launch_arm(child, BUILD, 'axiom-on', ANCHOR,
            support_root=root/'helpers')
        c.base.publish(root, 'RUNNING', active=identity, baseline=str(BASELINE),
            most_recent_stopped_run=str(stopped.STOPPED), completed_anchor=str(ANCHOR))
        c.base.wait_inactive(result, identity['unit'])
        c.base.publish(root, 'REPORTING', result=str(result))
        report = c.report_offered.report(result, 'axiom-on-isolated')
        assert all(p['generator_qualified'] for p in report['phases'])
        assert report['complete']['offered_stream_hash'] == 8670319918756205816
        c.base.freeze(result, 'offered-analysis.sha256',
            [result/'OFFERED-RESULTS.md', result/'offered-intervals.jsonl'])
        baseline = json.loads((BASELINE/'summary.json').read_text())
        c.save(root/'comparison.json', dict(baseline_root=str(BASELINE), baseline=baseline,
            candidate=report, caveat='single chronological trials; identical offered streams, accepted histories/topology may differ'))
        c.base.freeze(root, 'comparison-results.sha256', [root/'comparison.json'])
        c.base.publish(root, 'CANDIDATE_COMPLETE', comparison=str(root/'comparison.json'),
            acceptance='pending throughput, tails, resource and debt analysis; not parent completion')
    except BaseException as error:
        c.base.publish(root, 'HALTED', error=repr(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch():
    c = growth.c
    marker = HERE/'launch.json'
    assert not marker.exists(), 'already submitted'
    stop_receipt = stopped.check()
    c.base.completed(ANCHOR); c.base.completed(BASELINE)
    growth.build.common.prior.support.no_measurement()
    assert json.loads((BUILD/'qualification-result.json').read_text())['state'] == 'QUALIFIED'
    c.base.command('sha256sum', '--check', '--quiet', 'qualified-artifacts.sha256', cwd=BUILD)
    assert shutil.disk_usage('/home/ubuntu').free >= 1200*2**20, 'candidate evidence headroom'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-merge-isolated-run.20260928.', dir='/home/ubuntu'))
    growth.freeze_packet(root)
    shutil.copy2(__file__, root/'run_candidate.py')
    shutil.copy2(HERE/'check_stopped_candidate.py', root/'check_stopped_candidate.py')
    shutil.copy2(HERE/'DECISION.md', root/'ISOLATED-MERGE.md')
    c.save(root/'stopped-predecessor.json', stop_receipt)
    c.base.freeze(root, 'stopped-predecessor.sha256', [stopped.STOPPED/'tracked-service.status',
        stopped.STOPPED/'stop-request.env', stopped.CAMPAIGN/'status.json'])
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    unit = 'axiom-ycsb-merge-isolated-'+tag+'.service'
    config = dict(root=str(root), unit=unit, build=str(BUILD), baseline=str(BASELINE),
        completed_anchor=str(ANCHOR), most_recent_stopped_run=str(stopped.STOPPED),
        authorization='2026-09-28 rollback to committed checkpoint then implement and verify merge correction',
        schedule=growth.settings.SCHEDULE, rates=growth.settings.RATES,
        fresh_records=5000000000, load_workers=16, service_workers=96,
        no_stop_request=True, no_competitor_rerun=True, no_new_control=True)
    c.save(root/'launch.json', config)
    c.base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    c.save(marker, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit='+unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', root/'run_candidate.py', '--continue', root], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    g = p.add_mutually_exclusive_group(required=True)
    g.add_argument('--launch', action='store_true')
    g.add_argument('--continue', dest='resume', type=pathlib.Path)
    a = p.parse_args()
    launch() if a.launch else continuation(a.resume.resolve())
