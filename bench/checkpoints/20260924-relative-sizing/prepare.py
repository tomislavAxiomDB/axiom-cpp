#!/usr/bin/env python3
"""Freeze a size-policy candidate; qualify then run fresh5B+1Bmixed.

No new control, no automatic retry or stop authority. Completed qualification
is the exact raw-device predecessor required for the full run.
"""
import argparse
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parents[2]
sys.path.insert(0,str(HERE.parent/'20260923-comprehensive-evaluation'))
import static_campaign as campaign
import qualify
support = campaign.support
require, command, digest = support.require, support.command, support.digest
BUILD = pathlib.Path('/mnt/nvme1/axiom-oversized-build.XTR07bkE')
REVISION = 'all-tier-growth-v5'
MARKER = 'growth_scope=all_disk_tiers'
TEMPLATE = pathlib.Path('/home/ubuntu/axiom-foreground-fold-5b.20260923.rddeylcr')
STOPPED = pathlib.Path('/home/ubuntu/axiom-eval-sharing-controls.20260924.x8pa6chb/runs/E-off')
STOP_UTC = '2026-09-24T07:13:44Z'
FILES = ('runner.sh','validate.py','verify_cache_mode.py','verify_full_cache.py',
    'verify_fold_policy.py','verify_workspace.py','sample_process_system_io.sh',
    'stop_tracked_ycsb_run.sh','progress.py','decision-record.md','source-commit.txt',
    'source.patch','source.tar.gz','source-additions.tar.gz','build-config.txt',
    'qualified-gates.log','ycsb')

def stopped():
    status = support.fields(STOPPED/'tracked-service.status')
    expected = dict(unit='axiom-ycsb-eval-static-controls-x8pa6chb-e-off.service',
        state='FAILED',exit='143',permission_restore='PASS',service_pid='2038992',
        service_start_ticks='64388366',ycsb_pid='2039237',ycsb_start_ticks='64395355',
        wrapper_pid='2039234',started_utc='2026-09-24T07:04:42Z')
    require(all(status.get(k)==v for k,v in expected.items()),'wrong stopped predecessor')
    require(support.live(status['unit'])==dict(MainPID='0',ActiveState='inactive'),'predecessor active')
    require(support.live('axiom-ycsb-eval-static-controls-x8pa6chb.service')==
        dict(MainPID='0',ActiveState='inactive'),'old coordinator active')
    require(all(not pathlib.Path('/proc',status[k]).exists()
        for k in ('service_pid','ycsb_pid','wrapper_pid')),'old processes remain')
    for name in ('input.sha256','manifest.sha256','stopped-results.sha256'):
        command('sha256sum','--check','--quiet',name,cwd=STOPPED)
    request = support.fields(STOPPED/'stop-request.env')
    verified = support.fields(STOPPED/'stop-verification.env')
    require(request['stop_request_utc']==verified['stop_request_utc']==STOP_UTC and
        verified['stop_authorization_exhausted']=='1','unverified stop')
    return status

def runner_text(text):
    return campaign.replace_one(text, 'validation=PASS\nelse',
        '''rg -q '\\[config\\] rolling_relative_sizing=1 reference=largest_next_tier_run .*optional_growth_bound=fanout_or_full_feeder growth_scope=all_disk_tiers' run.log || fail missing-sizing-policy
    validation=PASS
else''')

def freeze(root, qualification='qualified-v5-attempt2'):
    require(qualification in ('qualified-v5-attempt2', 'qualified-v6', 'qualified-v6-attempt2',
                              'qualified-v6-attempt3', 'qualified-v7', 'qualified-v7-attempt2',
                              'qualified-v7-attempt3', 'qualified-v8', 'qualified-v8-attempt2',
                              'qualified-v8-attempt3', 'qualified-v9', 'qualified-v9-attempt2',
                              'qualified-v9-attempt3', 'qualified-v10', 'qualified-v10-attempt2',
                              'qualified-v10-attempt3'),
            'unknown qualification record')
    gates = HERE/(qualification+'-gates.log')
    count = 52 if qualification.startswith('qualified-v10') else 51 if qualification.startswith(('qualified-v8', 'qualified-v9')) else 50 if qualification.startswith('qualified-v7') else 48
    require(f'100% tests passed, 0 tests failed out of {count}' in gates.read_text(),f'missing{count}gates')
    require(qualify.sources()==json.loads((HERE/(qualification+'-sources.json')).read_text()),
        'engine sources changed after qualification')
    command('git','diff','--check',cwd=REPO)
    source_files = ('validate.py','verify_cache_mode.py','verify_full_cache.py',
        'verify_fold_policy.py','verify_workspace.py','sample_process_system_io.sh','progress.py')
    for name in source_files: os.link(TEMPLATE/name,root/name)
    # Preserve all existing raw-device/identity/validation guards and workload.
    runner = runner_text((TEMPLATE/'runner.sh').read_text())
    (root/'runner.sh').write_text(runner)
    shutil.copy2(BUILD/'ycsb',root/'ycsb')
    shutil.copy2(BUILD/'CMakeCache.txt',root/'build-config.txt')
    shutil.copy2(gates,root/'qualified-gates.log')
    shutil.copy2(HERE/'DECISION.md',root/'decision-record.md')
    shutil.copy2(REPO/'bench/stop_tracked_ycsb_run.sh',root/'stop_tracked_ycsb_run.sh')
    (root/'source-commit.txt').write_text(command('git','rev-parse','HEAD',cwd=REPO)+'\n')
    command('git','archive','--format=tar.gz','--output='+str(root/'source.tar.gz'),'HEAD',cwd=REPO)
    with (root/'source.patch').open('xb') as out:
        subprocess.run(['git','diff','--binary','HEAD'],cwd=REPO,stdout=out,check=True)
    extras = subprocess.check_output(['git','ls-files','--others','--exclude-standard','-z',
        'src','include','tests','docs','bench/checkpoints/20260924-relative-sizing'],cwd=REPO)
    with (root/'source-additions.tar.gz').open('xb') as out:
        subprocess.run(['tar','-czf','-','--null','-T','-'],cwd=REPO,input=extras,stdout=out,check=True)

def full_predecessor(previous, config):
    require(config.get('root')==str(previous) and config.get('candidate')=='relative-sizing' and
        config.get('records')==5000000000 and config.get('operations')==1000000000 and
        type(config.get('sharing')) is bool and config.get('qualification_only') is False,
        'wrong completed sizing predecessor')
    campaign.SHA = config['binary_sha256']
    return campaign.verify_completed(previous,config['unit'],
        dict(workload='M1',records=5000000000,operations=1000000000,sharing=config['sharing']))[0]

def qualification_predecessor(previous, config, sharing):
    require(type(sharing) is bool and config.get('root') == str(previous) and
        config.get('candidate') == 'relative-sizing' and
        config.get('revision') == REVISION and
        config.get('records') == 10000000 and config.get('operations') == 20000000 and
        config.get('qualification_only') is True and config.get('sharing') is sharing,
        'wrong qualification or sharing mode')
    campaign.SHA = config['binary_sha256']
    old, _ = campaign.verify_completed(previous, config['unit'],
        dict(workload='M1', records=10000000, operations=20000000, sharing=sharing))
    require(MARKER in (previous/'run.log').read_text(),
        'old policy')
    return old

def launch(prior=None, qualify_after=None, *, sharing=False):
    require(type(sharing) is bool, 'explicit boolean sharing mode required')
    require(shutil.disk_usage('/home/ubuntu').free >= (768+300)*2**20,'root evidence headroom')
    require((prior is None) != (qualify_after is None),'explicit completed predecessor required')
    if qualify_after is not None:
        previous = qualify_after.resolve()
        config = json.loads((previous/'candidate.json').read_text())
        old = full_predecessor(previous,config)
        records, kind = 10000000, 'completed'
    else:
        previous = prior.resolve()
        config = json.loads((previous/'candidate.json').read_text())
        require(previous == prior, 'aliased qualification')
        old = qualification_predecessor(previous, config, sharing)
        records,kind = 5000000000,'completed'
    phase = 'qualify' if records==10000000 else '5b'
    mode = '-on' if sharing else ''
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-relative-sizing-'+phase+mode+'.20260924.',dir='/home/ubuntu'))
    unit = 'axiom-ycsb-eval-static-sizing-'+phase+'-'+root.name.rsplit('.',1)[1].replace('_','-')+'.service'
    if prior is None: freeze(root)
    else:
        # Full scale reuses the exact natively qualified candidate, including
        # its sharing mode. No mutable build-directory copy or new build.
        for name in FILES: os.link(previous/name,root/name)
    sha = digest(root/'ycsb')
    identity = dict(unit=unit,workload='M1',records=str(records),sharing=str(sharing).lower(),
        expected_binary_sha256=sha,implementation_version='V39-relative-sizing-all-tier-growth',
        predecessor=str(previous),prior_unit=old['unit'],prior_service_pid=old['service_pid'],
        prior_service_ticks=old['service_start_ticks'],prior_ycsb_pid=old['ycsb_pid'],
        prior_ycsb_ticks=old['ycsb_start_ticks'],predecessor_terminal_kind=kind)
    (root/'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k,v in identity.items()))
    manifest = 'completed-results.sha256'
    paths = [previous/name for name in ('tracked-service.status','input.sha256','manifest.sha256',manifest)]
    paths += [previous/line.split(None,1)[1] for line in (previous/manifest).read_text().splitlines()]
    support.freeze(root,'predecessor.sha256',paths)
    argv = ['systemd-run','--user','--quiet','--collect','--unit='+unit,
        '--property=Type=exec','--property=KillMode=control-group','--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
        '/usr/bin/bash',str(root/'runner.sh'),'--inside']
    (root/'candidate.json').write_text(json.dumps(dict(candidate='relative-sizing',revision=REVISION,root=str(root),
        unit=unit,records=records,operations=20000000 if prior is None else 1000000000,sharing=sharing,
        binary_sha256=sha,predecessor=str(previous),argv=argv,qualification_only=prior is None,
        no_new_stop_request=True),indent=2)+'\n')
    shutil.copy2(HERE/'prepare.py',root/'prepare.py')
    support.freeze(root,'input.sha256',[p for p in root.iterdir() if p.is_file()])
    command('sha256sum','--check','--quiet','input.sha256',cwd=root)
    command('bash','-n',str(root/'runner.sh'))
    subprocess.run(argv,check=True)
    result = dict(root=str(root),unit=unit,binary_sha256=sha,records=records)
    print(json.dumps(result,indent=2),flush=True)
    return result

def await_full(prior):
    config=json.loads((prior/'candidate.json').read_text())
    require(config['candidate']=='relative-sizing' and config.get('revision')==REVISION and config['qualification_only'] is True and
        config['root']==str(prior) and type(config.get('sharing')) is bool,
        'wrong queued qualification')
    require(not (prior/'next-run.json').exists(),'full run already launched')
    deadline=time.monotonic()+900
    while support.live(config['unit'])['ActiveState'] in ('active','activating','deactivating'):
        require(time.monotonic()<deadline,'qualification exceeded15minutes; no automatic stop')
        time.sleep(2)
    # launch rechecks successful completion and every frozen identity. A stop
    # or a failed qualification cannot advance the queue.
    result=launch(prior, sharing=config['sharing'])
    with (prior/'next-run.json').open('x') as out: json.dump(result,out,indent=2)

if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    g=p.add_mutually_exclusive_group(required=True)
    g.add_argument('--qualify-after',type=pathlib.Path); g.add_argument('--full',type=pathlib.Path)
    g.add_argument('--await-full',type=pathlib.Path)
    p.add_argument('--sharing', choices=('off', 'on'), default=None,
        help='Qualification/full mode; an awaited qualification carries its frozen mode.')
    args=p.parse_args()
    if args.await_full:
        require(args.sharing is None, 'awaited qualification already specifies sharing')
        await_full(args.await_full)
    else: launch(args.full,args.qualify_after,sharing=args.sharing=='on')
