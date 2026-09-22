#!/usr/bin/env python3
"""Freeze the requested rolling-bottom + 8x candidate; never opens raw storage."""
import hashlib
import json
import pathlib
import shlex
import shutil
import subprocess
import tempfile

REPO = pathlib.Path('/home/ubuntu/axiom-main')
BASE = pathlib.Path('/home/ubuntu/axiom-memtable8x-A-5b.20260922.iefgpbbm')
PRIOR = pathlib.Path('/home/ubuntu/axiom-bottom-k2-A-5b.20260922.sch528h3')
MEMTABLE = 11960320 * 8
PIPELINE = 637534208 * 8
BINARY_SHA = '880ce22d36cd23f11d309c70ae9f3adfabaa4e33a202bfe490bb71381ad47360'


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def replacement(text, old, new):
    require(text.count(old) == 1, 'frozen runner template changed: ' + old)
    return text.replace(old, new)


def transform_runner(runner):
    for old, new in (
        ('axiom-ycsb-postload-bottom-k2-axiom-a-5b-*.service',
         'axiom-ycsb-postload-bottom-k2-memtable8x-axiom-a-5b-*.service'),
        ('Rolling-bottom Axiom candidate refused:',
         'Rolling-bottom 8x Axiom candidate refused:'),
        ('-p axiom.rolling_bottom=true\n',
         '-p axiom.rolling_bottom=true\n'
         f'    -p axiom.memtable_bytes={MEMTABLE} '
         f'-p axiom.memtable_pipeline_budget_bytes={PIPELINE}\n'),
        ('--axiom-memtable-bytes 11960320 > summary.json',
         f'--axiom-memtable-bytes {MEMTABLE} '
         f'--axiom-memtable-pipeline-budget-bytes {PIPELINE} > summary.json'),
    ):
        runner = replacement(runner, old, new)
    require(runner.count(f'-p axiom.memtable_bytes={MEMTABLE}') == 1 and
            runner.count(f'-p axiom.memtable_pipeline_budget_bytes={PIPELINE}') == 1,
            'missing/duplicate 8x settings')
    require('--axiom-rolling-bottom' in runner and '-ge 805306368' in runner,
            'rolling validation or root-space guard changed')
    return runner


def main():
    for root in (BASE, PRIOR):
        status = fields(root / 'tracked-service.status')
        require(all(status.get(k) == v for k, v in dict(
            state='EXITED', exit='0', validation='PASS', permission_restore='PASS',
            result_dir=str(root)).items()), 'incomplete control/predecessor: ' + str(root))
        for packet in ('input.sha256', 'manifest.sha256', 'completed-results.sha256'):
            subprocess.run(['sha256sum', '-c', packet], cwd=root, check=True,
                           stdout=subprocess.DEVNULL)
    require(digest(PRIOR / 'ycsb') == BINARY_SHA, 'not the measured rolling binary')
    prior = fields(PRIOR / 'tracked-service.status')
    root = pathlib.Path(tempfile.mkdtemp(
        prefix='axiom-bottom-k2-memtable8x-A-5b.20260922.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].lower().replace('_', '-')
    unit = f'axiom-ycsb-postload-bottom-k2-memtable8x-axiom-a-5b-{tag}.service'
    (root / 'runner.sh').write_text(transform_runner((PRIOR / 'runner.sh').read_text()))
    for name in ('progress.py', 'sample_process_system_io.sh',
                 'stop_tracked_ycsb_run.sh', 'ycsb', 'source-head.txt', 'source.patch',
                 'source-additions.tar.gz', 'regressions.log', 'storage-scans.log',
                 'rolling-crashes.log', 'no-carry.log'):
        shutil.copy2(PRIOR / name, root / name)
    for name in ('regressions.log', 'storage-scans.log', 'rolling-crashes.log', 'no-carry.log'):
        require('100% tests passed, 0 tests failed' in (root / name).read_text(),
                'unfinished/failed frozen gate: ' + name)
    shutil.copy2(REPO / 'bench/validate_ycsb_5b.py', root / 'validate.py')
    shutil.copy2(pathlib.Path(__file__), root / 'prepare.py')
    identity = dict(unit=unit, workload='A', expected_binary_sha256=BINARY_SHA,
        predecessor=str(PRIOR), prior_unit=prior['unit'],
        prior_service_pid=prior['service_pid'], prior_service_ticks=prior['service_start_ticks'],
        prior_ycsb_pid=prior['ycsb_pid'], prior_ycsb_ticks=prior['ycsb_start_ticks'],
        predecessor_terminal_kind='completed')
    (root / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    (root / 'decision-record.md').write_text(
        '# User-requested rolling-bottom + 8x memtable/pipeline\n\n'
        'Fresh 5B load then 1B A, WAL off, 64KiB point microcache, 16 load/96 A clients. '
        'Same tested rolling-bottom binary as the completed 608MiB candidate. '
        f'Only memory settings change: memtable_bytes={MEMTABLE}, '
        f'memtable_pipeline_budget_bytes={PIPELINE}. Both are exactly 8x the original. '
        'No engine or shared-harness changes, no speculative fingerprint headroom, '
        'no new control. Compare against the archived 8x singleton result.\n\n'
        'Question: does layering the two changes reach roughly 4.4M inserts/s over '
        'the entire 5B load? A short peak does not establish that target. Also report '
        'A, cleanup, CPU/I/O, HWM, routing BPE, FPR and memory bounds; memory is an '
        'intentional trade. Final FPR is regeneration-cycle dependent; do not '
        'confuse unchanged configured target with equal measured FPR.\n\n'
        'Reuse the exact completed rolling candidate raw database scratch only; '
        'all root logs/results remain intact. Raw serial, identity/idle/lock, '
        'permission restoration, fresh format and 60s quiet guards unchanged. '
        'Root artifact floor remains 768MiB. No stop request applies.\n\n'
        'Frozen source/gate evidence is copied from the already tested binary '
        'packet rather than representing a new build.\n\n'
        f'Primary control: {BASE}\nPredecessor / 608MiB rolling control: {PRIOR}\n'
        f'Binary SHA256: {BINARY_SHA}\n')
    bound = [PRIOR / name for name in ('tracked-service.status', 'completed-results.sha256',
                                      'summary.json', 'run-identity.env')]
    (root / 'predecessor.sha256').write_text(''.join(f'{digest(p)}  {p}\n' for p in bound))
    command = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        '--property=TimeoutStopSec=30s', '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    (root / 'launch.json').write_text(json.dumps(dict(state='PREPARED_NOT_LAUNCHED',
        root=str(root), unit=unit, argv=command, binary_sha256=BINARY_SHA,
        records=5000000000, operations=1000000000, wal_enabled=False,
        cache_bytes=65536, rolling_bottom=True, memtable_bytes=MEMTABLE,
        memtable_pipeline_budget_bytes=PIPELINE, control=str(BASE),
        predecessor=str(PRIOR)), indent=2) + '\n')
    inputs = ('runner.sh', 'validate.py', 'progress.py', 'sample_process_system_io.sh',
        'stop_tracked_ycsb_run.sh', 'ycsb', 'prepare.py', 'run-identity.env',
        'decision-record.md', 'predecessor.sha256', 'launch.json', 'source-head.txt',
        'source.patch', 'source-additions.tar.gz', 'regressions.log', 'storage-scans.log',
        'rolling-crashes.log', 'no-carry.log')
    (root / 'input.sha256').write_text(''.join(f'{digest(root / p)}  {p}\n' for p in inputs))
    subprocess.run(['bash', '-n', str(root / 'runner.sh')], check=True)
    print(json.dumps(dict(state='PREPARED_NOT_LAUNCHED', root=str(root), unit=unit), indent=2))


if __name__ == '__main__':
    main()
