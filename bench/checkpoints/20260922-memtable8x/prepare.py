#!/usr/bin/env python3
"""Freeze the requested 8x Axiom candidate; preparation never opens a database."""
import hashlib
import json
import pathlib
import shlex
import shutil
import subprocess
import tempfile

REPO = pathlib.Path('/home/ubuntu/axiom-main')
BASE = pathlib.Path('/home/ubuntu/axiom-wal-off-A-5b.20260921.iqbcm8b3')
PRIOR = pathlib.Path('/home/ubuntu/axiom-splinter-wal-off-A-5b.20260921.0jmn41s8')
PROPS = pathlib.Path('/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm/runs/axiom-A.vr2ub1Qg/workload.properties')
MEMTABLE = 11960320 * 8
PIPELINE = 637534208 * 8
BINARY_SHA = '52ef27aac6134816ad9bab58a547c0afc8c42307cfcd62532ce32f5577dfadfd'


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def replace_once(text, old, new):
    require(text.count(old) == 1, 'template changed: ' + old)
    return text.replace(old, new)


def main():
    prior = fields(PRIOR / 'tracked-service.status')
    base = fields(BASE / 'tracked-service.status')
    for root, status in ((BASE, base), (PRIOR, prior)):
        require(all(status.get(k) == v for k, v in
                    {'state': 'EXITED', 'exit': '0', 'validation': 'PASS',
                     'permission_restore': 'PASS', 'result_dir': str(root)}.items()),
                'control/predecessor not successfully complete: ' + str(root))
        for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256'):
            subprocess.run(['sha256sum', '-c', name], cwd=root, check=True,
                           stdout=subprocess.DEVNULL)
    require(digest(BASE / 'ycsb') == BINARY_SHA, 'not the measured control binary')
    props = fields(PROPS)
    require(props['axiom.memtable_bytes'] == '11960320' and
            props['axiom.memtable_pipeline_budget_bytes'] == '637534208',
            'control memtable settings changed')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-memtable8x-A-5b.20260922.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].lower().replace('_', '-')
    unit = f'axiom-ycsb-postload-memtable8x-axiom-a-5b-{tag}.service'
    runner = (BASE / 'runner.sh').read_text()
    for old, new in (
        ('axiom-ycsb-postload-wal-off-axiom-a-5b-*.service',
         'axiom-ycsb-postload-memtable8x-axiom-a-5b-*.service'),
        ('WAL-off Axiom candidate refused:', '8x memtable Axiom candidate refused:'),
        ('-p axiom.disable_wal=true -p axiom.page_cache_bytes=65536',
         f'-p axiom.disable_wal=true -p axiom.page_cache_bytes=65536\n'
         f'    -p axiom.memtable_bytes={MEMTABLE} -p axiom.memtable_pipeline_budget_bytes={PIPELINE}'),
        ('run.log --telemetry --wal-disabled > summary.json',
         f'run.log --telemetry --wal-disabled --axiom-memtable-bytes {MEMTABLE} '
         f'--axiom-memtable-pipeline-budget-bytes {PIPELINE} > summary.json'),
    ):
        runner = replace_once(runner, old, new)
    (root / 'runner.sh').write_text(runner)
    for source, name in (
        (REPO / 'bench/validate_ycsb_5b.py', 'validate.py'),
        (BASE / 'progress.py', 'progress.py'),
        (BASE / 'sample_process_system_io.sh', 'sample_process_system_io.sh'),
        (BASE / 'stop_tracked_ycsb_run.sh', 'stop_tracked_ycsb_run.sh'),
        (BASE / 'ycsb', 'ycsb'),
        (pathlib.Path(__file__), 'prepare.py'),
    ):
        shutil.copy2(source, root / name)
    identity = dict(unit=unit, workload='A', expected_binary_sha256=BINARY_SHA,
                    predecessor=str(PRIOR), prior_unit=prior['unit'],
                    prior_service_pid=prior['service_pid'], prior_service_ticks=prior['service_start_ticks'],
                    prior_ycsb_pid=prior['ycsb_pid'], prior_ycsb_ticks=prior['ycsb_start_ticks'],
                    predecessor_terminal_kind='completed')
    (root / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    (root / 'decision-record.md').write_text(
        '# User-requested 8x memtable experiment\n\n'
        'Fresh 5B load then 1B workload A, WAL off, 64KiB microcache, 16 load/96 workload '
        'clients. Only two engine settings change versus the completed WAL-off Axiom control: '
        f'memtable_bytes=11960320 -> {MEMTABLE}; '
        f'memtable_pipeline_budget_bytes=637534208 -> {PIPELINE}. '
        'No new control, engine modification or shared-harness modification.\n\n'
        'Question: do larger generations and proportionally larger pipeline headroom improve '
        'end-to-end load/A throughput? Measure foreground rates, cleanup, CPU/I/O, routing '
        'and whole-process HWM; a memory-cost increase is expected and must be reported. '
        'All operation/error/cache/WAL/cleanup/telemetry validation remains enabled, with '
        'explicit exact checks for both new memory settings.\n\n'
        'Budgeted AdaptiveSetBytes returns the fixed aggregate target before the legacy '
        'adaptive 4GiB ceiling. Thus no adaptive ceiling change is needed. Initial 32 shards '
        'and adaptive shard-count policy remain unchanged. Preferred aggregate set is '
        f'{32 * MEMTABLE} bytes; total memtable reservation cap is {PIPELINE} bytes. '
        'This cap is not a whole-process RSS limit.\n\n'
        'Raw predecessor is completed Splinter6GiB WAL-off A. Its database scratch may be '
        'replaced under the user authorization; all results/logs remain on root. Reuse '
        'the identity/idle/permissions/format/stop guards and 60s quiet interval unchanged. '
        'Root-artifact floor remains the prior 1GiB. BF cleanup stop authorization is '
        'exhausted and never applies to this candidate.\n\n'
        f'Control: {BASE}\nPredecessor: {PRIOR}\n')
    bound = [PRIOR / name for name in ('tracked-service.status', 'completed-results.sha256',
                                      'summary.json', 'run-identity.env')]
    (root / 'predecessor.sha256').write_text(''.join(f'{digest(p)}  {p}\n' for p in bound))
    inputs = ('runner.sh', 'validate.py', 'progress.py', 'sample_process_system_io.sh',
              'stop_tracked_ycsb_run.sh', 'ycsb', 'prepare.py', 'run-identity.env',
              'decision-record.md', 'predecessor.sha256')
    (root / 'input.sha256').write_text(''.join(f'{digest(root / p)}  {p}\n' for p in inputs))
    command = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
               '--property=Type=exec', '--property=KillMode=control-group',
               '--property=TimeoutStopSec=30s', '--property=LimitNOFILE=1048576',
               f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
               '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    (root / 'launch.json').write_text(json.dumps(dict(state='PREPARED_NOT_LAUNCHED',
        root=str(root), unit=unit, argv=command, records=5000000000, operations=1000000000,
        wal_enabled=False, cache_bytes=65536, memtable_bytes=MEMTABLE,
        memtable_pipeline_budget_bytes=PIPELINE, control=str(BASE), predecessor=str(PRIOR)), indent=2) + '\n')
    subprocess.run(['bash', '-n', str(root / 'runner.sh')], check=True)
    print(json.dumps(dict(state='PREPARED_NOT_LAUNCHED', root=str(root), unit=unit), indent=2))


if __name__ == '__main__':
    main()
