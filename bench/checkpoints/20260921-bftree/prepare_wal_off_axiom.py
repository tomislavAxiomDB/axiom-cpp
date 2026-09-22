#!/usr/bin/env python3
"""Prepare, but do not launch, the fresh WAL-off Axiom 5B/1B-A arm.

Reuse the measured latest-policy binary and exact raw-device lifecycle runner.
Only WAL selection, campaign identity and the documented root-artifact floor
change. No database/device is opened, formatted, discarded or removed here.
"""
import hashlib
import json
import pathlib
import shlex
import shutil
import subprocess
import tempfile

REPO = pathlib.Path('/home/ubuntu/axiom-main')
BASE = pathlib.Path('/home/ubuntu/axiom-post-policy-abcdf-5b.20260920.oMo21NqI/runs/A')
PRIOR = pathlib.Path('/home/ubuntu/axiom-splinter-5g-af-5b.20260920.zrzhi2FM/runs/F')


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
    require(all(prior.get(k) == v for k, v in
                {'state': 'EXITED', 'exit': '0', 'validation': 'PASS',
                 'permission_restore': 'PASS', 'result_dir': str(PRIOR)}.items()),
            'raw predecessor not successfully complete')
    for name in ('manifest.sha256', 'completed-results.sha256'):
        subprocess.run(['sha256sum', '-c', name], cwd=BASE, check=True, stdout=subprocess.DEVNULL)
        subprocess.run(['sha256sum', '-c', name], cwd=PRIOR, check=True, stdout=subprocess.DEVNULL)
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-wal-off-A-5b.20260921.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].lower().replace('_', '-')
    unit = f'axiom-ycsb-postload-wal-off-axiom-a-5b-{tag}.service'
    source = REPO / 'bench/checkpoints/20260919-young-run/runner.sh'
    runner = source.read_text()
    for old, new in (
        ('axiom-ycsb-postload-young-*-5b-*.service', 'axiom-ycsb-postload-wal-off-axiom-a-5b-*.service'),
        ('young-run candidate refused:', 'WAL-off Axiom candidate refused:'),
        ('-ge 2147483648', '-ge 1073741824'),
        ('-p axiom.page_cache_bytes=65536', '-p axiom.disable_wal=true -p axiom.page_cache_bytes=65536'),
        ('run.log --telemetry > summary.json', 'run.log --telemetry --wal-disabled > summary.json'),
    ):
        runner = replace_once(runner, old, new)
    # Bind this A-only request before any device preparation. Historical cases
    # remain inert inside the proven lifecycle template.
    runner = replace_once(runner, 'source run-identity.env\n',
                          'source run-identity.env\n[[ $workload == A ]] || fail unrequested-workload\n')
    (root / 'runner.sh').write_text(runner)
    for source_path, name in (
        (REPO / 'bench/validate_ycsb_5b.py', 'validate.py'),
        (REPO / 'bench/checkpoints/20260919-young-run/progress.py', 'progress.py'),
        (REPO / 'bench/sample_process_system_io.sh', 'sample_process_system_io.sh'),
        (REPO / 'bench/stop_tracked_ycsb_run.sh', 'stop_tracked_ycsb_run.sh'),
        (BASE / 'ycsb', 'ycsb'),
    ):
        shutil.copy2(source_path, root / name)
    identity = dict(unit=unit, workload='A', expected_binary_sha256=digest(root / 'ycsb'),
                    predecessor=str(PRIOR), prior_unit=prior['unit'],
                    prior_service_pid=prior['service_pid'], prior_service_ticks=prior['service_start_ticks'],
                    prior_ycsb_pid=prior['ycsb_pid'], prior_ycsb_ticks=prior['ycsb_start_ticks'],
                    predecessor_terminal_kind='completed')
    (root / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    (root / 'decision-record.md').write_text(
        '# Explicit WAL-off Axiom A\n\nFresh 5B load and 1B A; 16 load/96 workload clients; '
        '64KiB microcache; exact latest-policy binary and prior environment/row framing. '
        'Native axiom.disable_wal=true is the only engine configuration change. '
        'No crash-durability equivalence to logged controls is claimed.\n\n'
        'Raw scratch predecessor is completed Splinter5GiB F, not its earlier incomplete E. '
        'The runner binds exact identity, hashes, terminal state, idle device, serial and permissions '
        'before replacing disposable raw scratch. It retains every root artifact. '
        'Root artifact startup floor is 1GiB (currently ~1.5GiB free); no database data is on root.\n')
    bound = [PRIOR / name for name in ('tracked-service.status', 'completed-results.sha256',
                                      'summary.json', 'run-identity.env')]
    (root / 'predecessor.sha256').write_text(''.join(f'{digest(p)}  {p}\n' for p in bound))
    inputs = ('runner.sh', 'validate.py', 'progress.py', 'sample_process_system_io.sh',
              'stop_tracked_ycsb_run.sh', 'ycsb', 'run-identity.env', 'decision-record.md', 'predecessor.sha256')
    (root / 'input.sha256').write_text(''.join(f'{digest(root / p)}  {p}\n' for p in inputs))
    command = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
               '--property=Type=exec', '--property=KillMode=control-group',
               '--property=TimeoutStopSec=30s', '--property=LimitNOFILE=1048576',
               f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
               '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    (root / 'launch.json').write_text(json.dumps(dict(state='PREPARED_NOT_LAUNCHED',
        root=str(root), unit=unit, argv=command, records=5000000000, operations=1000000000,
        wal_enabled=False, cache_bytes=65536, predecessor=str(PRIOR)), indent=2) + '\n')
    subprocess.run(['bash', '-n', str(root / 'runner.sh')], check=True)
    print(json.dumps(dict(state='PREPARED_NOT_LAUNCHED', root=str(root), unit=unit), indent=2))


if __name__ == '__main__':
    main()
