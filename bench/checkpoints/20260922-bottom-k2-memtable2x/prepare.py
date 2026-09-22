#!/usr/bin/env python3
"""Freeze the requested 2x/2x rolling candidate; never touches raw storage."""
import hashlib
import json
import pathlib
import shlex
import shutil
import subprocess
import tempfile

PRIOR = pathlib.Path('/home/ubuntu/axiom-bottom-k2-memtable4x-A-5b.20260922.qface_sk')
MEMTABLE = 11960320 * 2
PIPELINE = 637534208 * 2
BINARY_SHA = '880ce22d36cd23f11d309c70ae9f3adfabaa4e33a202bfe490bb71381ad47360'


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def transform_runner(text):
    for old, new in (
        ('axiom-ycsb-postload-bottom-k2-memtable4x-axiom-a-5b-*.service',
         'axiom-ycsb-postload-bottom-k2-memtable2x-axiom-a-5b-*.service'),
        ('Rolling-bottom 4x Axiom candidate refused:', 'Rolling-bottom 2x Axiom candidate refused:'),
        ('-p axiom.memtable_bytes=47841280 -p axiom.memtable_pipeline_budget_bytes=2550136832',
         f'-p axiom.memtable_bytes={MEMTABLE} -p axiom.memtable_pipeline_budget_bytes={PIPELINE}'),
        ('--axiom-memtable-bytes 47841280 --axiom-memtable-pipeline-budget-bytes 2550136832',
         f'--axiom-memtable-bytes {MEMTABLE} --axiom-memtable-pipeline-budget-bytes {PIPELINE}'),
    ):
        require(text.count(old) == 1, 'unexpected frozen template: ' + old)
        text = text.replace(old, new)
    require(text.count(f'-p axiom.memtable_bytes={MEMTABLE}') == 1 and
            text.count(f'-p axiom.memtable_pipeline_budget_bytes={PIPELINE}') == 1,
            'missing/duplicate 2x settings')
    require('--axiom-rolling-bottom' in text and '-ge 805306368' in text,
            'mode or storage-space guard changed')
    return text


def main():
    prior = dict(line.split('=', 1) for line in
                 (PRIOR / 'tracked-service.status').read_text().splitlines() if '=' in line)
    require(all(prior.get(k) == v for k, v in dict(state='EXITED', exit='0',
        validation='PASS', permission_restore='PASS', result_dir=str(PRIOR)).items()),
        'predecessor/control not successfully completed')
    for manifest in ('input.sha256', 'manifest.sha256', 'completed-results.sha256',
                     'analysis-results.sha256'):
        subprocess.run(['sha256sum', '-c', manifest], cwd=PRIOR, check=True,
                       stdout=subprocess.DEVNULL)
    require(digest(PRIOR / 'ycsb') == BINARY_SHA, 'wrong measured binary')
    root = pathlib.Path(tempfile.mkdtemp(
        prefix='axiom-bottom-k2-memtable2x-A-5b.20260922.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].lower().replace('_', '-')
    unit = f'axiom-ycsb-postload-bottom-k2-memtable2x-axiom-a-5b-{tag}.service'
    (root / 'runner.sh').write_text(transform_runner((PRIOR / 'runner.sh').read_text()))
    copied = ('validate.py', 'progress.py', 'sample_process_system_io.sh',
        'stop_tracked_ycsb_run.sh', 'ycsb', 'source-head.txt', 'source.patch',
        'source-additions.tar.gz', 'regressions.log', 'storage-scans.log',
        'rolling-crashes.log', 'no-carry.log')
    for name in copied:
        if name == 'ycsb':
            # Identical immutable binary; retain each packet path without another
            # 45MiB copy on root. No existing executable is rewritten.
            (root / name).hardlink_to(PRIOR / name)
            require(digest(root / name) == BINARY_SHA, 'hardlinked binary mismatch')
        else:
            shutil.copy2(PRIOR / name, root / name)
    for name in ('regressions.log', 'storage-scans.log', 'rolling-crashes.log', 'no-carry.log'):
        require('100% tests passed, 0 tests failed' in (root / name).read_text(),
                'unfinished/failed frozen gate: ' + name)
    shutil.copy2(pathlib.Path(__file__), root / 'prepare.py')
    identity = dict(unit=unit, workload='A', expected_binary_sha256=BINARY_SHA,
        predecessor=str(PRIOR), prior_unit=prior['unit'],
        prior_service_pid=prior['service_pid'], prior_service_ticks=prior['service_start_ticks'],
        prior_ycsb_pid=prior['ycsb_pid'], prior_ycsb_ticks=prior['ycsb_start_ticks'],
        predecessor_terminal_kind='completed')
    (root / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    (root / 'decision-record.md').write_text(
        '# User-requested rolling-bottom with BOTH memory settings at 2x\n\n'
        'User explicitly requested 2x/2x next after the completed 4x/4x result. '
        f'Memtable bytes per shard={MEMTABLE}; pipeline bytes={PIPELINE}. '
        'Both are exactly 2x original and half the preceding 4x/4x settings. '
        'Fresh 5B load + 1B A, WAL off, 64KiB microcache, 16/96 clients. '
        'Same frozen tested rolling-bottom binary and unchanged environment.\n\n'
        'Question: what throughput/memory tradeoff does halving both settings give? '
        'Compare full load/A/cleanup and RSS HWM against the completed 4x rolling run; '
        'report CPU, I/O, latency, routing BPE, actual FPR and memory bounds. '
        'Do not treat early windows as the result or hide cost in cleanup. '
        'The known full-L0 admission gate is unchanged, as are fingerprint policy '
        'and all correctness/recovery/physical-run and memory bounds.\n\n'
        'Reuse only the exact completed predecessor raw scratch database. All root '
        'logs/results/source/gates are preserved. Serial/identity/idle/lock checks, '
        'fresh-format proof, 60s quiet period, root-space floor and permission '
        'restoration are unchanged. The immutable binary is hardlinked to preserve '
        'all paths/checksums without another duplicate on root. '
        'No stop request applies. No fresh control. '
        'The copied 30 passing engine gates belong to the same binary, not a new build.\n\n'
        f'Control/predecessor: {PRIOR}\nBinary SHA256: {BINARY_SHA}\n')
    bound = [PRIOR / name for name in ('tracked-service.status', 'completed-results.sha256',
                                      'analysis-results.sha256', 'summary.json', 'run-identity.env')]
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
        memtable_pipeline_budget_bytes=PIPELINE, control=str(PRIOR),
        predecessor=str(PRIOR)), indent=2) + '\n')
    inputs = ('runner.sh', 'prepare.py', 'run-identity.env', 'decision-record.md',
              'predecessor.sha256', 'launch.json') + copied
    (root / 'input.sha256').write_text(''.join(f'{digest(root / p)}  {p}\n' for p in inputs))
    subprocess.run(['bash', '-n', str(root / 'runner.sh')], check=True)
    require(shutil.disk_usage(root).free >= 805306368, 'root-space floor after packet copy')
    print(json.dumps(dict(state='PREPARED_NOT_LAUNCHED', root=str(root), unit=unit), indent=2))


if __name__ == '__main__':
    main()

