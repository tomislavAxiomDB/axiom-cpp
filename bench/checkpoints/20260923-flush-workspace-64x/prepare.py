#!/usr/bin/env python3
"""Freeze/launch the authorized 64x arm using the completed funded32x binary."""
import argparse
import datetime
import hashlib
import json
import pathlib
import shlex
import shutil
import subprocess
import tempfile

HERE = pathlib.Path(__file__).resolve().parent
PRIOR = pathlib.Path('/home/ubuntu/axiom-flush-workspace-32x.20260923.2ehnuwwy')
PRIOR_UNIT = 'axiom-ycsb-postload-flush-workspace-32x-2ehnuwwy.service'
BINARY_SHA = 'b97845e6dee10ac3d87b5508da10baeafd50a962842d5c6bfc75943bb5200652'
MEMTABLE = 765460480
PIPELINE = 40802189312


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


def runner_text():
    text = (PRIOR / 'runner.sh').read_text()
    for old, new, count in (
        ('axiom-ycsb-postload-flush-workspace-32x-*.service',
         'axiom-ycsb-postload-flush-workspace-64x-*.service', 1),
        ('382730240', str(MEMTABLE), 2),
        ('20401094656', str(PIPELINE), 2),
    ):
        require(text.count(old) == count, 'frozen runner changed: ' + old)
        text = text.replace(old, new)
    return text


def main(launch):
    old = fields(PRIOR / 'tracked-service.status')
    require(all(old.get(k) == v for k, v in dict(
        state='EXITED', exit='0', validation='PASS', permission_restore='PASS',
        unit=PRIOR_UNIT, service_pid='965660', service_start_ticks='54040049',
        ycsb_pid='965862', ycsb_start_ticks='54046905',
        finished_utc='2026-09-23T02:44:50Z').items()), 'wrong completed32x predecessor')
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256',
                 'analysis-results.sha256'):
        command('sha256sum', '--check', '--quiet', name, cwd=PRIOR)
    require(command('systemctl', '--user', 'show', PRIOR_UNIT, '-p',
                    'ActiveState', '--value') == 'inactive', 'predecessor active')
    require(command('systemctl', '--user', 'show', PRIOR_UNIT, '-p',
                    'MainPID', '--value') == '0', 'predecessor main PID remains')
    require(all(not pathlib.Path('/proc', str(pid)).exists()
                for pid in (965660, 965859, 965862)), 'predecessor process remains')
    require(digest(PRIOR / 'ycsb') == BINARY_SHA, 'wrong qualified binary')
    require('100% tests passed, 0 tests failed out of 19' in
            (PRIOR / 'gates.log').read_text(), 'missing engine qualification')
    memory = dict(line.split(':', 1) for line in
                  pathlib.Path('/proc/meminfo').read_text().splitlines())
    require(int(memory['MemAvailable'].split()[0]) * 1024 >= 96 * 2**30,
            'insufficient RAM headroom')
    require(shutil.disk_usage('/home/ubuntu').free >= 1024 * 2**20,
            'insufficient root headroom')
    root = pathlib.Path(tempfile.mkdtemp(
        prefix='axiom-flush-workspace-64x.20260923.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-postload-flush-workspace-64x-' + tag + '.service'
    (root / 'runner.sh').write_text(runner_text())
    subprocess.run(['bash', '-n', str(root / 'runner.sh')], check=True)
    for name in ('ycsb', 'source-commit.txt', 'source.patch', 'source.tar.gz',
                 'source-additions.tar.gz', 'build-config.txt', 'gates.log',
                 'test-build.log', 'validate.py', 'progress.py',
                 'sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh',
                 'verify_fold_policy.py', 'verify_workspace.py'):
        shutil.copy2(PRIOR / name, root / name)
    for name in ('prepare.py', 'test_tools.py', 'README.md'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(HERE / 'README.md', root / 'decision-record.md')
    require(digest(root / 'ycsb') == BINARY_SHA, 'binary copy mismatch')
    tests = subprocess.run(['python3', '-B', str(root / 'test_tools.py')],
                           text=True, capture_output=True)
    (root / 'tool-tests.log').write_text(tests.stdout + tests.stderr)
    require(tests.returncode == 0, 'runner tests failed: ' + tests.stderr)
    head = (root / 'source-commit.txt').read_text().strip()
    identity = dict(unit=unit, workload='A', expected_binary_sha256=BINARY_SHA,
        implementation_version='V39-reserved-flush-workspace', source_commit=head,
        predecessor=str(PRIOR), prior_unit=PRIOR_UNIT,
        prior_service_pid=old['service_pid'], prior_service_ticks=old['service_start_ticks'],
        prior_ycsb_pid=old['ycsb_pid'], prior_ycsb_ticks=old['ycsb_start_ticks'],
        predecessor_terminal_kind='completed')
    (root / 'run-identity.env').write_text(''.join(
        f'{key}={shlex.quote(value)}\n' for key, value in identity.items()))
    previous = [PRIOR / name for name in ('tracked-service.status',
        'input.sha256', 'manifest.sha256', 'completed-results.sha256',
        'analysis-results.sha256', 'summary.json', 'RESULTS.md')]
    # Bind native evidence too, not only the checksum-file contents.
    previous += [PRIOR / line.split(None, 1)[1] for line in
                 (PRIOR / 'completed-results.sha256').read_text().splitlines()]
    previous = sorted(set(previous))
    (root / 'predecessor.sha256').write_text(''.join(
        f'{digest(path)}  {path}\n' for path in previous))
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        '--property=TimeoutStopSec=30s', '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    (root / 'launch.json').write_text(json.dumps(dict(
        state='PREPARED_NOT_LAUNCHED', root=str(root), unit=unit, argv=argv,
        authorized_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        binary_sha256=BINARY_SHA, source_commit=head, source_patch=True,
        exact_binary_reused_from=str(PRIOR), records=5000000000,
        operations=1000000000, load_clients=16, workload_clients=96,
        memtable_bytes=MEMTABLE, pipeline_bytes=PIPELINE, cache_bytes=65536,
        wal_enabled=False, predecessor=str(PRIOR), no_stop_request=True), indent=2) + '\n')
    inputs = sorted(p for p in root.iterdir() if p.is_file())
    (root / 'input.sha256').write_text(''.join(
        f'{digest(path)}  {path.name}\n' for path in inputs))
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=root)
    if launch:
        subprocess.run(argv, check=True)
    print(json.dumps(dict(root=str(root), unit=unit, launched=launch,
                         binary_sha256=BINARY_SHA), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--launch', action='store_true')
    main(parser.parse_args().launch)
