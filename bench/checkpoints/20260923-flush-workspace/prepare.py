#!/usr/bin/env python3
"""Freeze and optionally launch the authorized fixed 32x candidate."""
import argparse
import hashlib
import json
import pathlib
import shlex
import shutil
import subprocess
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parents[2]
PRIOR = pathlib.Path('/home/ubuntu/axiom-v39-large-pipeline.20260923.haal62_q/runs/32x')
BUILD = pathlib.Path('/mnt/nvme1/axiom-oversized-build.XTR07bkE')
OLD_UNIT = 'axiom-ycsb-postload-v39-32x-axiom-a-5b-20260923-d59cd6c1.service'


def require(okay, reason):
    if not okay:
        raise RuntimeError(reason)


def command(*args, cwd=None):
    return subprocess.check_output(args, cwd=cwd, text=True).strip()


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def change(text, old, new):
    require(text.count(old) == 1, 'frozen runner changed: ' + old)
    return text.replace(old, new)


def runner_text():
    runner = (PRIOR / 'runner.sh').read_text()
    for old, new in (
        ('axiom-ycsb-postload-v39-*-axiom-a-5b-*.service',
         'axiom-ycsb-postload-flush-workspace-32x-*.service'),
        ('V39 memory sweep candidate refused:', 'Flush workspace candidate refused:'),
        ('   python3 "$result/verify_fold_policy.py" run.log > fold-policy.json; then',
         '   python3 "$result/verify_fold_policy.py" run.log > fold-policy.json &&\n'
         '   python3 "$result/verify_workspace.py" run.log > flush-workspace.json; then'),
        ('summary.json fold-policy.json tracked-service.status',
         'summary.json fold-policy.json flush-workspace.json tracked-service.status')):
        runner = change(runner, old, new)
    return runner


def main(launch):
    old = fields(PRIOR / 'tracked-service.status')
    require(all(old.get(k) == v for k, v in dict(
        state='FAILED', exit='143', permission_restore='PASS', unit=OLD_UNIT,
        service_pid='941853', service_start_ticks='53826303',
        ycsb_pid='942033', ycsb_start_ticks='53833274').items()),
        'wrong explicitly stopped predecessor')
    for name in ('partial-results.sha256', 'stopped-results.sha256'):
        command('sha256sum', '--check', '--quiet', name, cwd=PRIOR)
    require(command('systemctl', '--user', 'show', OLD_UNIT, '-p', 'ActiveState', '--value')
            == 'inactive', 'old child active')
    require(all(not pathlib.Path('/proc', str(pid)).exists()
                for pid in (925647, 941853, 942030, 942033)), 'old process remains')
    require(command('git', 'branch', '--show-current', cwd=REPO) ==
            'perf/rolling-oversized-incoming', 'wrong branch')
    command('git', 'diff', '--check', cwd=REPO)
    command('git', 'diff', '--exit-code', 'HEAD', '--', 'third_party/YCSB-cpp', cwd=REPO)
    gates = (HERE / 'gates.log').read_text()
    require('100% tests passed, 0 tests failed' in gates and
            all(name in gates for name in ('parallel_flush', 'flush_workspace',
                'memtable_budget', 'rolling_finish_crash_recovery')),
            'required tests have not passed')
    require(shutil.disk_usage('/home/ubuntu').free > 1024 * 2**20,
            'insufficient root space')
    root = pathlib.Path(tempfile.mkdtemp(
        prefix='axiom-flush-workspace-32x.20260923.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-postload-flush-workspace-32x-' + tag + '.service'
    (root / 'runner.sh').write_text(runner_text())
    subprocess.run(['bash', '-n', str(root / 'runner.sh')], check=True)
    for name in ('validate.py', 'progress.py', 'sample_process_system_io.sh',
                 'stop_tracked_ycsb_run.sh', 'verify_fold_policy.py'):
        shutil.copy2(PRIOR / name, root / name)
    for name in ('prepare.py', 'verify_workspace.py', 'test_tools.py',
                 'README.md', 'gates.log', 'test-build.log', 'tool-tests.log'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(HERE / 'README.md', root / 'decision-record.md')
    shutil.copy2(BUILD / 'ycsb', root / 'ycsb')
    binary_sha = digest(root / 'ycsb')
    require(binary_sha == digest(BUILD / 'ycsb') and binary_sha !=
        '3d1b151679abe9ce436c44e9112275d87b868891b82e231d8287280d4148fc74',
        'candidate copy is not the rebuilt implementation')
    head = command('git', 'rev-parse', 'HEAD', cwd=REPO)
    (root / 'source-commit.txt').write_text(head + '\n')
    (root / 'source.patch').write_bytes(subprocess.check_output(
        ['git', 'diff', '--binary', 'HEAD'], cwd=REPO))
    command('git', 'archive', '--format=tar.gz', '-o', str(root / 'source.tar.gz'), head, cwd=REPO)
    command('tar', '-czf', str(root / 'source-additions.tar.gz'),
        'include/flush_workspace.h', 'tests/test_flush_workspace.cpp',
        'bench/checkpoints/20260923-flush-workspace', cwd=REPO)
    shutil.copy2(BUILD / 'CMakeCache.txt', root / 'build-config.txt')
    identity = dict(unit=unit, workload='A', expected_binary_sha256=binary_sha,
        implementation_version='V39-reserved-flush-workspace', source_commit=head,
        predecessor=str(PRIOR), prior_unit=OLD_UNIT,
        prior_service_pid=old['service_pid'], prior_service_ticks=old['service_start_ticks'],
        prior_ycsb_pid=old['ycsb_pid'], prior_ycsb_ticks=old['ycsb_start_ticks'],
        predecessor_terminal_kind='explicitly-stopped',
        prior_stop_request_utc='2026-09-23T02:01:38Z')
    (root / 'run-identity.env').write_text(''.join(
        f'{key}={shlex.quote(value)}\n' for key, value in identity.items()))
    previous = [PRIOR / name for name in ('tracked-service.status',
        'partial-results.sha256', 'stopped-results.sha256', 'partial-stop-summary.json',
        'stop-request.env', 'stop-verification.env')]
    (root / 'predecessor.sha256').write_text(''.join(
        f'{digest(path)}  {path}\n' for path in previous))
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        '--property=TimeoutStopSec=30s', '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    (root / 'launch.json').write_text(json.dumps(dict(
        state='PREPARED_NOT_LAUNCHED', root=str(root), unit=unit, argv=argv,
        binary_sha256=binary_sha, source_commit=head, source_patch=True,
        records=5000000000, operations=1000000000, memtable_bytes=382730240,
        pipeline_bytes=20401094656, cache_bytes=65536, wal_enabled=False,
        predecessor=str(PRIOR), no_stop_request=True), indent=2) + '\n')
    inputs = sorted(p for p in root.iterdir() if p.is_file())
    (root / 'input.sha256').write_text(''.join(
        f'{digest(path)}  {path.name}\n' for path in inputs))
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=root)
    if launch:
        subprocess.run(argv, check=True)
    print(json.dumps(dict(root=str(root), unit=unit, launched=launch,
                         binary_sha256=binary_sha), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--launch', action='store_true')
    main(parser.parse_args().launch)
