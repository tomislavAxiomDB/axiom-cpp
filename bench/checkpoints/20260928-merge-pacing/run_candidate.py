#!/usr/bin/env python3
"""One detached fresh5B + two-hour Axiom candidate; reuse completed baseline."""
import argparse
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile

HERE=pathlib.Path(__file__).resolve().parent
if not (HERE/'growth_campaign.py').exists():
    sys.path.insert(0,str(HERE.parent/'20260926-frontier-and-realism'))
import growth_campaign as growth

BUILD=pathlib.Path('/home/ubuntu/axiom-merge-pacing.20260928.crwef7Y6')
PREVIOUS=pathlib.Path('/home/ubuntu/axiom-growth-splinter.20260927.ogp8nabu/growth.growth-ogp8nabu/runs/splinter-growth-ogp8nabu')
BASELINE=pathlib.Path('/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k/growth.growth-x0nnr9-k/runs/axiom-on-growth-x0nnr9-k')


def continuation(root):
    c=growth.c
    assert not (root/'status.json').exists(), 'no automatic retry'
    try:
        c.base.command('sha256sum','--check','--quiet','campaign-inputs.sha256',cwd=root)
        c.base.completed(PREVIOUS); c.base.completed(BASELINE)
        growth.build.common.prior.support.no_measurement()
        child=growth.child_path(root)
        growth.settings.configure(child)
        result,identity=c.base.launch_arm(child,BUILD,'axiom-on',PREVIOUS,support_root=root/'helpers')
        c.base.publish(root,'RUNNING',active=identity,baseline=str(BASELINE))
        c.base.wait_inactive(result,identity['unit'])
        c.base.publish(root,'REPORTING',result=str(result))
        report=c.report_offered.report(result,'axiom-on-paced')
        assert all(p['generator_qualified'] for p in report['phases'])
        assert report['complete']['offered_stream_hash']==8670319918756205816
        c.base.freeze(result,'offered-analysis.sha256',[result/'OFFERED-RESULTS.md',result/'offered-intervals.jsonl'])
        baseline=json.loads((BASELINE/'summary.json').read_text())
        c.save(root/'comparison.json',dict(baseline_root=str(BASELINE),baseline=baseline,candidate=report,
            caveat='single chronological trials; identical offered streams, accepted histories/topology may differ'))
        c.base.freeze(root,'comparison-results.sha256',[root/'comparison.json'])
        c.base.publish(root,'CANDIDATE_COMPLETE',comparison=str(root/'comparison.json'),
            acceptance='pending throughput, tails, resource and debt analysis; not parent completion')
    except BaseException as error:
        c.base.publish(root,'HALTED',error=repr(error),automatic_retry=False,benchmark_stop=False)
        raise


def launch():
    c=growth.c
    marker=HERE/'launch.json'
    assert not marker.exists(), 'already submitted'
    c.base.completed(PREVIOUS); c.base.completed(BASELINE)
    growth.build.common.prior.support.no_measurement()
    assert json.loads((BUILD/'qualification-result.json').read_text())['state']=='QUALIFIED'
    c.base.command('sha256sum','--check','--quiet','qualified-artifacts.sha256',cwd=BUILD)
    assert shutil.disk_usage('/home/ubuntu').free >= 1200*2**20, 'candidate evidence headroom'
    root=pathlib.Path(tempfile.mkdtemp(prefix='axiom-merge-paced-run.20260928.',dir='/home/ubuntu'))
    growth.freeze_packet(root)
    shutil.copy2(__file__,root/'run_candidate.py')
    shutil.copy2(HERE/'DECISION.md',root/'PACED-MERGE.md')
    tag=root.name.rsplit('.',1)[1].replace('_','-').lower()
    unit='axiom-ycsb-merge-paced-'+tag+'.service'
    config=dict(root=str(root),unit=unit,build=str(BUILD),baseline=str(BASELINE),
        predecessor=str(PREVIOUS),authorization='2026-09-28 commit then improve merges; representative verification',
        schedule=growth.settings.SCHEDULE, rates=growth.settings.RATES,
        fresh_records=5000000000,load_workers=16,service_workers=96,
        no_stop_request=True,no_competitor_rerun=True,no_new_control=True)
    c.save(root/'launch.json',config)
    c.base.freeze(root,'campaign-inputs.sha256',sorted(p for p in root.rglob('*') if p.is_file()))
    c.save(marker,config)
    subprocess.run(['systemd-run','--user','--quiet','--collect','--unit='+unit,
        '--property=Type=exec','--property=KillMode=control-group','--property=LimitNOFILE=1048576',
        sys.executable,'-B',root/'run_candidate.py','--continue',root],check=True)
    print(json.dumps(config,indent=2),flush=True)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    g=p.add_mutually_exclusive_group(required=True)
    g.add_argument('--launch',action='store_true'); g.add_argument('--continue',dest='resume',type=pathlib.Path)
    a=p.parse_args()
    launch() if a.launch else continuation(a.resume.resolve())
