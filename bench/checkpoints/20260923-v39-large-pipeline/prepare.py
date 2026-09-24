#!/usr/bin/env python3
"""Freeze 16x/32x/64x using the existing tracked sweep, without opening a DB."""
import hashlib
import json
import os
import pathlib
import secrets
import shutil
import subprocess
import sys
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parents[2]
PREVIOUS = HERE.parent/'20260922-v39-pipeline-sweep'
sys.path.insert(0, str(PREVIOUS))
from controller import command, require, utc, verify_completed
from arm import BINARY_SHA

BASE = pathlib.Path('/home/ubuntu/axiom-oversized-incoming-A-5b.20260922.qg94hep9')
PRIOR = pathlib.Path('/home/ubuntu/axiom-v39-sweep-continuation.xx2oxkev/runs/8x')
PRIOR_UNIT = 'axiom-ycsb-postload-v39-8x-axiom-a-5b-20260922-b076c5df.service'
ENGINE = 'e27b36054ff116625be8439878b0e88d2f77d7bb'
SCALES = {'16x':16, '32x':32, '64x':64}


def replace_exact(text, old, new, count=1):
    require(text.count(old) == count, 'unexpected frozen template: '+old)
    return text.replace(old, new)


def templates():
    arm = replace_exact((PREVIOUS/'arm.py').read_text(),
                        "SCALES = {'1x': 1, '4x': 4, '8x': 8}",
                        "SCALES = {'16x': 16, '32x': 32, '64x': 64}")
    controller = (PREVIOUS/'controller.py').read_text()
    for old,new,count in (
        ('ORDER = ("1x", "4x", "8x")','ORDER = ("16x", "32x", "64x")',1),
        ('20260922','20260923',2),
        ('1x/4x/8x','16x/32x/64x',1),
        ('1x, 4x, 8x','16x, 32x, 64x',2),
        ('{"2x"}','{"8x"}',1),
        ('completed 2x control','completed 8x control',1)):
        controller = replace_exact(controller,old,new,count)
    return arm,controller


def digest(path):
    with path.open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()


def main():
    require(command('git','branch','--show-current',cwd=REPO) ==
            'perf/rolling-oversized-incoming','wrong worktree')
    # New checkpoint tooling may be uncommitted; the engine and harness may not
    # differ from the measured source. The new tooling itself is frozen below.
    command('git','diff','--exit-code',ENGINE,'--','CMakeLists.txt','src','include',
            'tests','lib','third_party',cwd=REPO)
    command('git','diff','--exit-code','HEAD','--','bench/ycsb',cwd=REPO)
    head=command('git','rev-parse','HEAD',cwd=REPO)
    prior,_=verify_completed(PRIOR,PRIOR_UNIT)
    command('sha256sum','-c','comparison-results.sha256',cwd=PRIOR)
    require(digest(BASE/'ycsb') == BINARY_SHA,'wrong measured executable')
    require('100% tests passed, 0 tests failed out of 22' in (BASE/'gates.log').read_text(),
            'missing qualification of unchanged binary')
    memory=dict(line.split(':',1) for line in pathlib.Path('/proc/meminfo').read_text().splitlines())
    require(int(memory['MemAvailable'].split()[0])*1024 >= 96*2**30,'insufficient RAM headroom')
    require(shutil.disk_usage('/home/ubuntu').free >= 1280*2**20,'insufficient root headroom')
    arm,controller=templates()
    root=pathlib.Path(tempfile.mkdtemp(prefix='axiom-v39-large-pipeline.20260923.',dir='/home/ubuntu'))
    (root/'runs').mkdir()
    (root/'arm.py').write_text(arm)
    (root/'controller.py').write_text(controller)
    for name in ('prepare.py','test_config.py','README.md'):shutil.copy2(HERE/name,root/name)
    shutil.copy2(PREVIOUS/'verify_fold_policy.py',root/'verify_fold_policy.py')
    for name in ('runner.sh','progress.py','validate.py','sample_process_system_io.sh',
                 'stop_tracked_ycsb_run.sh','gates.log'):shutil.copy2(BASE/name,root/name)
    for name in ('compare_fold_policy.py','analyze_ycsb_interval.py'):
        shutil.copy2(REPO/'bench'/name,root/name)
    os.link(BASE/'ycsb',root/'ycsb')
    (root/'source-commit.txt').write_text(head+'\n')
    (root/'implementation-commit.txt').write_text(ENGINE+'\n')
    command('git','archive','--format=tar.gz','-o',str(root/'source.tar.gz'),head,cwd=REPO)
    tag=secrets.token_hex(4)
    unit=f'axiom-ycsb-v39-pipeline-sweep-5b-20260923-{tag}.service'
    config=dict(version='V39',workload='A',order=list(SCALES),
        operations={arm:1_000_000_000 for arm in SCALES},records=5_000_000_000,cache_bytes=65536,
        memtable_bytes={arm:11960320*scale for arm,scale in SCALES.items()},
        pipeline_bytes={arm:637534208*scale for arm,scale in SCALES.items()},
        tag=tag,unit=unit,binary_sha256=BINARY_SHA,source_commit=head,implementation_commit=ENGINE,
        initial_predecessor=str(PRIOR),initial_predecessor_unit=prior['unit'],
        baselines={arm:{'8x':str(PRIOR)} for arm in SCALES},authorized_utc=utc(),no_stop_request=True)
    (root/'campaign.json').write_text(json.dumps(config,indent=2)+'\n')
    tests=subprocess.run(['python3','-B',str(root/'test_config.py'),str(root)],text=True,capture_output=True)
    (root/'test-config.log').write_text(tests.stdout+tests.stderr)
    require(tests.returncode==0,'configuration regression tests failed: '+tests.stderr)
    argv=['systemd-run','--user','--quiet','--collect','--unit='+unit,
          '--property=Type=exec','--property=KillMode=control-group',
          '--property=TimeoutStopSec=30s','--property=LimitNOFILE=1048576',
          '/usr/bin/python3','-B',str(root/'controller.py')]
    (root/'launch.json').write_text(json.dumps(dict(state='PREPARED_NOT_LAUNCHED',
        result_dir=str(root),unit=unit,argv=argv),indent=2)+'\n')
    inputs=sorted(p for p in root.iterdir() if p.is_file())
    (root/'campaign-inputs.sha256').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in inputs))
    command('python3','-B',str(root/'controller.py'),'--check')
    print(json.dumps(dict(root=str(root),unit=unit,argv=argv,source_commit=head),indent=2))


if __name__ == '__main__':main()
