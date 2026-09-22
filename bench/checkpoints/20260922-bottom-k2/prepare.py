#!/usr/bin/env python3
"""Freeze the opt-in bottom candidate; does not launch or touch raw storage."""
import argparse
import hashlib
import json
import pathlib
import shlex
import shutil
import subprocess
import tempfile

REPO = pathlib.Path('/home/ubuntu/axiom-main')
BASE = pathlib.Path('/home/ubuntu/axiom-wal-off-A-5b.20260921.iqbcm8b3')
PRIOR = pathlib.Path('/home/ubuntu/axiom-splinter-matched-A-5b.20260922.way3xcfk')


def require(ok, message):
    if not ok:
        raise RuntimeError(message)


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def replace_once(text, old, new):
    require(text.count(old) == 1, 'template changed: ' + old)
    return text.replace(old, new)


def prepare(binary):
    binary = binary.resolve(strict=True)
    require(binary.is_file(), 'candidate binary missing')
    prior = fields(PRIOR / 'tracked-service.status')
    for root in (BASE, PRIOR):
        status = fields(root / 'tracked-service.status')
        require(all(status.get(k) == v for k, v in dict(
            state='EXITED', exit='0', validation='PASS', permission_restore='PASS',
            result_dir=str(root)).items()), 'incomplete baseline/predecessor: ' + str(root))
        for packet in ('input.sha256', 'manifest.sha256', 'completed-results.sha256'):
            subprocess.run(['sha256sum', '-c', packet], cwd=root, check=True,
                           stdout=subprocess.DEVNULL)
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-bottom-k2-A-5b.20260922.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].lower().replace('_', '-')
    unit = f'axiom-ycsb-postload-bottom-k2-axiom-a-5b-{tag}.service'
    runner = (BASE / 'runner.sh').read_text()
    for old, new in (
        ('axiom-ycsb-postload-wal-off-axiom-a-5b-*.service',
         'axiom-ycsb-postload-bottom-k2-axiom-a-5b-*.service'),
        ('WAL-off Axiom candidate refused:', 'Rolling-bottom Axiom candidate refused:'),
        ('-p axiom.disable_wal=true -p axiom.page_cache_bytes=65536',
         '-p axiom.disable_wal=true -p axiom.page_cache_bytes=65536 -p axiom.rolling_bottom=true'),
        ('run.log --telemetry --wal-disabled > summary.json',
         'run.log --telemetry --wal-disabled --axiom-rolling-bottom '
         '--axiom-memtable-bytes 11960320 > summary.json'),
        ('-ge 1073741824', '-ge 805306368'),
    ):
        runner = replace_once(runner, old, new)
    (root / 'runner.sh').write_text(runner)
    for source, name in (
        (REPO / 'bench/validate_ycsb_5b.py', 'validate.py'),
        (BASE / 'progress.py', 'progress.py'),
        (BASE / 'sample_process_system_io.sh', 'sample_process_system_io.sh'),
        (BASE / 'stop_tracked_ycsb_run.sh', 'stop_tracked_ycsb_run.sh'),
        (binary, 'ycsb'), (pathlib.Path(__file__), 'prepare.py'),
    ):
        shutil.copy2(source, root / name)
    sha = digest(root / 'ycsb')
    identity = dict(unit=unit, workload='A', expected_binary_sha256=sha,
        predecessor=str(PRIOR), prior_unit=prior['unit'],
        prior_service_pid=prior['service_pid'], prior_service_ticks=prior['service_start_ticks'],
        prior_ycsb_pid=prior['ycsb_pid'], prior_ycsb_ticks=prior['ycsb_start_ticks'],
        predecessor_terminal_kind='completed')
    (root / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    (root / 'decision-record.md').write_text(
        '# Opt-in graded K=2 ultimate tier\n\n'
        'Fresh 5B load + 1B workload A; WAL off, 64KiB point cache, 16/96 clients, '
        'original 11960320-byte per-shard target and 637534208-byte memtable pipeline. '
        'Same qualified workload/environment, with axiom.rolling_bottom=true. '
        'No shared-harness change. Existing control reused; no fresh control.\n\n'
        'Remove resident singleton folds: a full/demanded ultimate cohort merges '
        'to a new K=2 tier; emptied ancestors regrade 2->4->8. Preserve fingerprints, '
        'route visibility, exact-cohort carry, memory accounting and crash ordering. '
        'Measure load/A, cleanup, HWM, routing BPE, FPR, CPU and device amplification. '
        'Predicted gains are not measurements; memory cost of extra selector bits '
        'and additional live versions must be reported.\n\n'
        'Only the exact completed Splinter scratch predecessor is replaceable. '
        'Root holds durable logs/results; bulk builds/databases stay on NVMe. '
        'Startup root-artifact floor is 768MiB, retaining substantial headroom '
        'over the previous approximately 10MiB result packet. All device, terminal '
        'identity, permission and 60s quiet-period checks are unchanged.\n\n'
        f'Baseline: {BASE}\nPredecessor: {PRIOR}\nBinary SHA256: {sha}\n')
    return root, unit, sha, identity


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('binary', type=pathlib.Path)
    args = parser.parse_args()
    root, unit, sha, _ = prepare(args.binary)
    bound = [PRIOR / name for name in ('tracked-service.status', 'completed-results.sha256',
                                      'summary.json', 'run-identity.env')]
    (root / 'predecessor.sha256').write_text(''.join(f'{digest(p)}  {p}\n' for p in bound))
    # HEAD plus tracked diff and the two new source files reconstruct this
    # implementation without committing or modifying the shared harness.
    (root / 'source-head.txt').write_bytes(subprocess.check_output(
        ['git', 'rev-parse', 'HEAD'], cwd=REPO))
    (root / 'source.patch').write_bytes(subprocess.check_output(
        ['git', 'diff', '--binary', 'HEAD'], cwd=REPO))
    subprocess.run(['tar', '-czf', str(root / 'source-additions.tar.gz'),
        'src/rolling_tiers.cpp', 'tests/test_rolling_bottom.cpp'], cwd=REPO, check=True)
    gates = REPO / 'bench/checkpoints/20260922-bottom-k2'
    for name in ('regressions.log', 'storage-scans.log', 'rolling-crashes.log', 'no-carry.log'):
        data = (gates / name).read_text()
        require('100% tests passed, 0 tests failed' in data, 'unfinished/failed gate: ' + name)
        shutil.copy2(gates / name, root / name)
    command = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        '--property=TimeoutStopSec=30s', '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    (root / 'launch.json').write_text(json.dumps(dict(state='PREPARED_NOT_LAUNCHED',
        root=str(root), unit=unit, argv=command, binary_sha256=sha,
        records=5000000000, operations=1000000000, wal_enabled=False,
        cache_bytes=65536, rolling_bottom=True, memtable_bytes=11960320,
        memtable_pipeline_budget_bytes=637534208, control=str(BASE),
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
