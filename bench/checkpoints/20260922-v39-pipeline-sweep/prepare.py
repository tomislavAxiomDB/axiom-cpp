#!/usr/bin/env python3
"""Freeze the user-authorized V39 sweep. Never opens or formats a database."""
import hashlib
import json
import os
import pathlib
import secrets
import shutil
import subprocess
import tempfile

from arm import BINARY_SHA, MEMTABLE, PIPELINE, transform_runner
from controller import ORDER, EXPECTED_COUNTS, command, require, utc, verify_completed, validate_plan

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parents[2]
BASE = pathlib.Path('/home/ubuntu/axiom-oversized-incoming-A-5b.20260922.qg94hep9')
ENGINE_COMMIT = 'e27b36054ff116625be8439878b0e88d2f77d7bb'


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def main():
    require(command('git', 'branch', '--show-current', cwd=REPO) ==
            'perf/rolling-oversized-incoming', 'wrong implementation branch')
    require(command('git', 'status', '--porcelain', cwd=REPO) == '', 'commit the reviewed sweep tools first')
    head = command('git', 'rev-parse', 'HEAD', cwd=REPO)
    command('git', 'diff', '--exit-code', ENGINE_COMMIT, head, '--',
            'CMakeLists.txt', 'include', 'src', 'tests', 'lib', 'third_party', cwd=REPO)
    prior, _ = verify_completed(BASE, 'axiom-ycsb-postload-oversized-incoming-axiom-a-5b-qg94hep9.service')
    command('sha256sum', '-c', 'analysis.sha256', cwd=BASE)
    require(digest(BASE / 'ycsb') == BINARY_SHA, 'wrong measured executable')
    require('100% tests passed, 0 tests failed out of 22' in (BASE / 'gates.log').read_text(),
            'missing engine qualification')
    require('OK' in (HERE / 'test-tools.log').read_text(), 'sweep checks did not pass')
    require(shutil.disk_usage('/home/ubuntu').free >= 1280*2**20, 'insufficient root headroom for three logs')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-v39-pipeline-sweep.20260922.', dir='/home/ubuntu'))
    tag = secrets.token_hex(4)
    unit = f'axiom-ycsb-v39-pipeline-sweep-5b-20260922-{tag}.service'
    (root / 'runs').mkdir()
    for name in ('controller.py', 'arm.py', 'verify_fold_policy.py', 'prepare.py',
                 'test_tools.py', 'test-tools.log', 'README.md'):
        shutil.copy2(HERE / name, root / name)
    for name in ('runner.sh', 'progress.py', 'validate.py', 'sample_process_system_io.sh',
                 'stop_tracked_ycsb_run.sh', 'gates.log'):
        shutil.copy2(BASE / name, root / name)
    for name in ('compare_fold_policy.py', 'analyze_ycsb_interval.py'):
        shutil.copy2(REPO / 'bench' / name, root / name)
    os.link(BASE / 'ycsb', root / 'ycsb')
    require(digest(root / 'ycsb') == BINARY_SHA, 'hardlinked binary changed')
    (root / 'source-commit.txt').write_text(head + '\n')
    (root / 'implementation-commit.txt').write_text(ENGINE_COMMIT + '\n')
    command('git', 'archive', '--format=tar.gz', '-o', str(root / 'source.tar.gz'), head, cwd=REPO)
    config = dict(version='V39', workload='A', order=list(ORDER), operations=EXPECTED_COUNTS,
        records=5_000_000_000, cache_bytes=65536, memtable_bytes=MEMTABLE, pipeline_bytes=PIPELINE,
        tag=tag, unit=unit, binary_sha256=BINARY_SHA, source_commit=head,
        implementation_commit=ENGINE_COMMIT, initial_predecessor=str(BASE),
        initial_predecessor_unit=prior['unit'],
        baselines={arm: {'2x': str(BASE)} for arm in ORDER}, authorized_utc=utc(),
        no_stop_request=True)
    validate_plan(config)
    (root / 'campaign.json').write_text(json.dumps(config, indent=2) + '\n')
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit='+unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        '--property=TimeoutStopSec=30s', '--property=LimitNOFILE=1048576',
        '/usr/bin/python3', '-B', str(root / 'controller.py')]
    (root / 'launch.json').write_text(json.dumps(dict(state='PREPARED_NOT_LAUNCHED',
        result_dir=str(root), unit=unit, argv=argv), indent=2)+'\n')
    for arm in ORDER:
        subprocess.run(['bash', '-n'], input=transform_runner((root/'runner.sh').read_text(), arm),
                       text=True, check=True)
    inputs = sorted(p for p in root.iterdir() if p.is_file())
    (root / 'campaign-inputs.sha256').write_text(''.join(f'{digest(p)}  {p.name}\n' for p in inputs))
    command('python3', '-B', str(root / 'controller.py'), '--check')
    print(json.dumps(dict(root=str(root), unit=unit, source_commit=head,
                         implementation_commit=ENGINE_COMMIT, argv=argv), indent=2))


if __name__ == '__main__':
    main()
