#!/usr/bin/env python3
"""Freeze, build/qualify, then serial fresh5B + two-hour growing variable-KV trials."""
import argparse
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import growth_inputs as settings
import build_growth as build
import qualify_growth

HERE=pathlib.Path(__file__).resolve().parent
c=settings.c
OWN=('growth_campaign.py','growth_inputs.py','build_growth.py','qualify_growth.py',
     'mixgraph_inputs.py','build_variable.py','build_frontier.py','rocks_cache_config.py',
     'test_growth_model.cc','test_growth_driver.cc','test_growth_native.cc','test_growth_output.py',
     'test_growth_tools.py','test_mixgraph_model.cc','test_mixgraph_driver.cc','test_mixgraph_output.py',
     'test_value_lengths.cc','test_value_metrics.cc','test_variable_native.cc','GROWTH-VARIABLE-KV.md')


def child_path(root):
    tag=root.name.rsplit('.',1)[1].replace('_','-').lower()
    return root/('growth.growth-'+tag)


def freeze_packet(root):
    for name in c.SUPPORT:shutil.copy2(c.TOOLS/name,root/name)
    for name in c.OWN:shutil.copy2(pathlib.Path(c.__file__).parent/name,root/name)
    for name in OWN:shutil.copy2(HERE/name,root/name)
    for name in ('test_offered_driver.cc','test_offered_output.py'):
        shutil.copy2(pathlib.Path(c.__file__).parent/name,root/name)
    shutil.copy2(c.TOOLS/'test_phase_output.py',root/'test_phase_output.py')
    (root/'growth-source').mkdir()
    for name in build.common.SOURCE_FILES:
        shutil.copy2(build.common.prior.support.CORE/'core'/name,root/'growth-source'/name)
    old=json.loads((build.common.prior.PRIOR/'build-result.json').read_text())
    objects=set()
    for item in json.loads((build.common.prior.PRIOR/'commands.json').read_text()):
        if item['label'] in ('link-axiom','link-rocks','link-splinter'):
            objects.update(pathlib.Path(a) for a in item['argv'] if a.startswith('/') and a.endswith('.o')
                and a not in old['common_objects'] and pathlib.Path(a).name!='ycsbc.o')
    assert {p.name for p in objects}=={'axiom-axiom_db.o','axiom-memory_ledger.o','rocks-adapter.o','splinter-adapter.o'}
    c.save(root/'adapter-inputs.json',{str(p):build.common.prior.support.digest(p) for p in sorted(objects)})
    (root/'helpers').mkdir()
    for name in c.base.SUPPORT:shutil.copy2(c.base.F_ROOT/'runs/F-on'/name,root/'helpers'/name)
    child=child_path(root);(child/'runs').mkdir(parents=True)
    for name in (*c.SUPPORT,*c.OWN):os.link(root/name,child/name)
    os.link(root/'offered_progress.py',child/'phase_progress.py')
    os.link(root/'GROWTH-VARIABLE-KV.md',child/'TRANSITIONS.md')
    c.save(child/'profile.json',dict(profile='mixgraph-growth-variable',schedule=settings.SCHEDULE,
        rates=settings.RATES,records=5000000000,seed=c.SEED,workers=96,load_workers=16,
        splinter_disk_bytes=settings.SPLINTER_DISK_BYTES,parent=str(root)))
    c.base.freeze(child,'campaign-inputs.sha256',sorted(p for p in child.iterdir() if p.is_file()))


def continue_campaign(root):
    assert not (root/'status.json').exists(),'no automatic restart/retry'
    try:
        c.base.command('sha256sum','--check','--quiet','campaign-inputs.sha256',cwd=root)
        reports=build.predecessor_complete();build.common.prior.support.no_measurement()
        previous=pathlib.Path(reports[-1]['root'])
        last_rocks=next(pathlib.Path(r['root']) for r in reports if r['arm']=='rocks')
        bundle=pathlib.Path('/home/ubuntu')/('axiom-growth-build.'+root.name.rsplit('.',1)[1])
        c.base.publish(root,'BUILDING_COMMON_DRIVER',build=str(bundle),no_engine_changes=True)
        build.build(bundle)
        c.base.publish(root,'QUALIFYING_GROWTH',build=str(bundle))
        qualify_growth.qualify(bundle)
        assert shutil.disk_usage(root).free>=1474*2**20,'three-arm durable evidence headroom'
        child=child_path(root);settings.configure(child)
        results,hashes=[],[]
        for arm in c.ORDER:
            c.base.completed(previous)
            if arm=='rocks':
                c.reclaim.OLD=last_rocks
                c.reclaim.DATA=pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.'+last_rocks.name+'/db')
                c.reclaim.main(child/'retired-rocks-scratch.json')
                assert shutil.disk_usage('/mnt/nvme1').free>=1536*2**30,'Rocks scratch headroom'
            result,identity=c.base.launch_arm(child,bundle,arm,previous,support_root=root/'helpers',
                splinter_disk_bytes=settings.SPLINTER_DISK_BYTES)
            c.base.publish(root,'RUNNING',profile='mixgraph-growth-variable',arm=arm,active=identity)
            c.base.wait_inactive(result,identity['unit'])
            c.base.publish(root,'REPORTING',arm=arm,result=str(result))
            report=c.report_offered.report(result,arm)
            assert report['config']['workload_model']=='mixgraph-growth-variable'
            assert all(p['generator_qualified'] for p in report['phases']),'generator not qualified'
            hashes.append(report['complete']['offered_stream_hash'])
            assert len(set(hashes))==1,'different offered streams'
            c.base.freeze(result,'offered-analysis.sha256',[result/'OFFERED-RESULTS.md',result/'offered-intervals.jsonl'])
            results.append(dict(profile='mixgraph-growth-variable',**report));previous=result
        c.save(root/'comparison.json',results)
        c.base.freeze(root,'comparison-results.sha256',[root/'comparison.json'])
        c.base.publish(root,'GROWTH_VARIABLE_KV_COMPLETE',comparison=str(root/'comparison.json'),
            remaining='analysis; new-key point locality; repetitions; recovery/durability; deferred sensitivities')
    except BaseException as error:
        c.base.publish(root,'HALTED',error=repr(error),automatic_retry=False,benchmark_stop=False)
        raise


def launch(supersedes=None):
    marker=HERE/'growth-launch.json'
    if supersedes is None:
        assert not marker.exists(),'already submitted'
    else:
        assert supersedes.parent==pathlib.Path('/home/ubuntu') and supersedes.name.startswith('axiom-growth-variable.20260927.')
        old=json.loads((supersedes/'launch.json').read_text())
        assert json.loads(marker.read_text())['root']==str(supersedes),'not current submission'
        assert json.loads((supersedes/'status.json').read_text())['state']=='HALTED','not failed qualification/build'
        assert not list((child_path(supersedes)/'runs').iterdir()),'cannot replace measured campaign'
        assert c.base.command('systemctl','--user','show',old['unit'],'-p','MainPID','--value').strip()=='0'
        c.base.command('sha256sum','--check','--quiet','campaign-inputs.sha256',cwd=supersedes)
    build.predecessor_complete();build.common.prior.support.no_measurement()
    assert shutil.disk_usage('/home/ubuntu').free>=1536*2**20,'build headroom'
    root=pathlib.Path(tempfile.mkdtemp(prefix='axiom-growth-variable.20260927.',dir='/home/ubuntu'))
    freeze_packet(root)
    tag=root.name.rsplit('.',1)[1].replace('_','-').lower()
    unit='axiom-ycsb-growth-variable-'+tag+'.service'
    config=dict(root=str(root),unit=unit,predecessor=str(build.PREDECESSOR),
        schedule=settings.SCHEDULE,rates=settings.RATES,order=c.ORDER,workers=96,load_workers=16,
        authorization='User new inserts/highly variable KV; launch and monitor; comprehensive evaluation',
        no_stop_request=True,parent_evaluation_complete=False,
        supersedes_failed_qualification=str(supersedes) if supersedes else None)
    c.save(root/'launch.json',config)
    for name in ('test_growth_tools.py','test_offered_tools.py'):
        with (root/(name+'.log')).open('x') as out:
            subprocess.run([sys.executable,'-B',root/name],stdout=out,stderr=subprocess.STDOUT,check=True)
    c.base.freeze(root,'campaign-inputs.sha256',sorted(p for p in root.rglob('*') if p.is_file()))
    if supersedes:
        os.link(marker,HERE/('growth-launch.'+supersedes.name.rsplit('.',1)[1]+'.json'))
        replacement=HERE/('growth-launch.new-'+tag+'.json');c.save(replacement,config)
        os.replace(replacement,marker)
    else:c.save(marker,config)
    subprocess.run(['systemd-run','--user','--quiet','--collect','--unit='+unit,
        '--property=Type=exec','--property=KillMode=control-group','--property=LimitNOFILE=1048576',
        sys.executable,'-B',root/'growth_campaign.py','--continue',root],check=True)
    print(json.dumps(config,indent=2),flush=True)


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    group=parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch',action='store_true')
    group.add_argument('--continue',dest='resume',type=pathlib.Path)
    parser.add_argument('--supersedes',type=pathlib.Path)
    args=parser.parse_args()
    assert not args.supersedes or args.launch,'supersedes requires launch'
    launch(args.supersedes.resolve() if args.supersedes else None) if args.launch else continue_campaign(args.resume.resolve())
