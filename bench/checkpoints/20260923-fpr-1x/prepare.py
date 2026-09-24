#!/usr/bin/env python3
"""Prepare one authorized 1x FPR arm; reuse the qualified executable unchanged."""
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
BASE = pathlib.Path('/home/ubuntu/axiom-flush-workspace-64x.20260923.4qjz_rki')
BINARY_SHA = 'b97845e6dee10ac3d87b5508da10baeafd50a962842d5c6bfc75943bb5200652'
TARGETS = {'half': '0.025', 'quarter': '0.0125'}
MEMTABLE = 11960320
PIPELINE = 637534208


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def command(*args, cwd=None):
    return subprocess.check_output(args, cwd=cwd, text=True).strip()


def digest(path):
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def fields(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines() if '=' in line)


def replace(text, old, new, count=1):
    require(text.count(old) == count, 'frozen template changed: ' + old)
    return text.replace(old, new)


def runner_text(arm):
    require(arm in TARGETS, 'unrequested arm')
    text = (BASE / 'runner.sh').read_text()
    for old, new, count in (
        ('axiom-ycsb-postload-flush-workspace-64x-*.service',
         'axiom-ycsb-postload-fpr-1x-' + arm + '-*.service', 1),
        ('765460480', str(MEMTABLE), 2),
        ('40802189312', str(PIPELINE), 2),
        ('-p axiom.rolling_bottom=true',
         '-p axiom.rolling_bottom=true -p axiom.trlmap_governor_fpr=' + TARGETS[arm], 1),
        ('--axiom-rolling-bottom --axiom-memtable-bytes',
         '--axiom-rolling-bottom --axiom-target-fpr ' + TARGETS[arm] +
         ' --axiom-memtable-bytes', 1),
    ):
        text = replace(text, old, new, count)
    return text


def validator_text():
    """Only parameterize the exact expected target; preserve all other gates."""
    text = (BASE / 'validate.py').read_text()
    for old, new in (
        ('rolling_bottom=False):',
         'rolling_bottom=False, target_fpr="0.05"):'),
        ('    scalars = collections.defaultdict(list)',
         '    require(target_fpr in ("0.05", "0.025", "0.0125"), "explicit supported FPR target")\n'
         '    scalars = collections.defaultdict(list)'),
        ('"trl_governor_fpr": "0.05"', '"trl_governor_fpr": target_fpr'),
        ('            "axiom_rolling_bottom":',
         '            "axiom_target_fpr": target_fpr if engine == "axiom" else None,\n'
         '            "axiom_rolling_bottom":'),
        ('        args = parser.parse_args()',
         '        parser.add_argument("--axiom-target-fpr", choices=("0.05", "0.025", "0.0125"), default="0.05")\n'
         '        args = parser.parse_args()'),
        ('rolling_bottom=args.axiom_rolling_bottom)',
         'rolling_bottom=args.axiom_rolling_bottom, target_fpr=args.axiom_target_fpr)'),
    ):
        text = replace(text, old, new)
    return text


def workspace_text():
    # Small 1x batches need not exceed the legacy allowance. Still require
    # observed events and check every parallel admission against its bound.
    text = (BASE / 'verify_workspace.py').read_text()
    text = replace(text, '    if not rescued:', '    if not events:')
    return replace(text, 'no witnessed parallel flush above the old cutoff',
                   'no parseable flush-workspace admissions')


def verify_completed(prior, arm):
    status = fields(prior / 'tracked-service.status')
    for key, value in dict(state='EXITED', exit='0', validation='PASS',
                           permission_restore='PASS').items():
        require(status.get(key) == value, 'predecessor not complete: ' + key)
    if arm == 'half':
        require(prior == BASE, 'half must follow the completed 64x')
        expected = dict(unit='axiom-ycsb-postload-flush-workspace-64x-4qjz-rki.service',
                        service_pid='979891', service_start_ticks='54322124',
                        ycsb_pid='980057', ycsb_start_ticks='54329096',
                        finished_utc='2026-09-23T03:35:21Z')
        require(all(status.get(k) == v for k, v in expected.items()), 'wrong 64x identity')
    else:
        launch = json.loads((prior / 'launch.json').read_text())
        require(launch['arm'] == 'half' and launch['target_fpr'] == TARGETS['half'] and
                launch['unit'] == status['unit'] and launch['root'] == str(prior) and
                launch['binary_sha256'] == BINARY_SHA and
                launch['memtable_bytes'] == MEMTABLE and launch['pipeline_bytes'] == PIPELINE,
                'quarter requires the completed half-target 1x arm')
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256'):
        command('sha256sum', '--check', '--quiet', name, cwd=prior)
    if (prior / 'analysis-results.sha256').exists():
        command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=prior)
    require(command('systemctl', '--user', 'show', status['unit'], '-p',
                    'ActiveState', '--value') == 'inactive', 'predecessor active')
    require(command('systemctl', '--user', 'show', status['unit'], '-p',
                    'MainPID', '--value') == '0', 'predecessor PID remains')
    require(all(not pathlib.Path('/proc', status[k]).exists()
                for k in ('service_pid', 'ycsb_pid', 'wrapper_pid')),
            'predecessor process remains')
    return status


def main(arm, prior, launch):
    prior = prior.resolve()
    old = verify_completed(prior, arm)
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=BASE)
    require(digest(BASE / 'ycsb') == BINARY_SHA, 'wrong qualified executable')
    require('100% tests passed, 0 tests failed out of 19' in
            (BASE / 'gates.log').read_text(), 'missing engine qualification')
    require(shutil.disk_usage('/home/ubuntu').free >= 1024 * 2**20,
            'insufficient root headroom')
    root = pathlib.Path(tempfile.mkdtemp(
        prefix='axiom-fpr-1x-' + arm + '.20260923.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-postload-fpr-1x-' + arm + '-' + tag + '.service'
    for name, content in (('runner.sh', runner_text(arm)), ('validate.py', validator_text()),
                          ('verify_workspace.py', workspace_text())):
        (root / name).write_text(content)
    subprocess.run(['bash', '-n', str(root / 'runner.sh')], check=True)
    for name in ('ycsb', 'source-commit.txt', 'source.patch', 'source.tar.gz',
                 'source-additions.tar.gz', 'build-config.txt', 'gates.log',
                 'test-build.log', 'progress.py', 'sample_process_system_io.sh',
                 'stop_tracked_ycsb_run.sh', 'verify_fold_policy.py'):
        shutil.copy2(BASE / name, root / name)
    for name in ('prepare.py', 'test_tools.py', 'README.md'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(HERE / 'README.md', root / 'decision-record.md')
    require(digest(root / 'ycsb') == BINARY_SHA, 'binary copy mismatch')
    for script, args in (('test_tools.py', []), ('validate.py', ['--self-test'])):
        result = subprocess.run(['python3', '-B', str(root / script), *args],
                                text=True, capture_output=True)
        (root / (script + '.tests.log')).write_text(result.stdout + result.stderr)
        require(result.returncode == 0, 'runner tests failed: ' + result.stderr)
    identity = dict(unit=unit, workload='A', expected_binary_sha256=BINARY_SHA,
        implementation_version='V39-reserved-flush-workspace', target_fpr=TARGETS[arm],
        source_commit=(root / 'source-commit.txt').read_text().strip(),
        predecessor=str(prior), prior_unit=old['unit'],
        prior_service_pid=old['service_pid'], prior_service_ticks=old['service_start_ticks'],
        prior_ycsb_pid=old['ycsb_pid'], prior_ycsb_ticks=old['ycsb_start_ticks'],
        predecessor_terminal_kind='completed')
    (root / 'run-identity.env').write_text(''.join(
        f'{key}={shlex.quote(value)}\n' for key, value in identity.items()))
    previous = [prior / name for name in
                ('tracked-service.status', 'input.sha256', 'manifest.sha256',
                 'completed-results.sha256', 'summary.json')]
    previous += [prior / line.split(None, 1)[1] for line in
                 (prior / 'completed-results.sha256').read_text().splitlines()]
    for name in ('analysis-results.sha256', 'RESULTS.md'):
        if (prior / name).exists():
            previous.append(prior / name)
    (root / 'predecessor.sha256').write_text(''.join(
        f'{digest(path)}  {path}\n' for path in sorted(set(previous))))
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        '--property=TimeoutStopSec=30s', '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    (root / 'launch.json').write_text(json.dumps(dict(
        state='PREPARED_NOT_LAUNCHED', root=str(root), unit=unit, argv=argv,
        authorized_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        arm=arm, target_fpr=TARGETS[arm], baseline_target_fpr='0.05',
        binary_sha256=BINARY_SHA, exact_binary_reused_from=str(BASE),
        records=5000000000, operations=1000000000, load_clients=16, workload_clients=96,
        memtable_bytes=MEMTABLE, pipeline_bytes=PIPELINE, cache_bytes=65536,
        wal_enabled=False, predecessor=str(prior), no_stop_request=True), indent=2) + '\n')
    inputs = sorted(path for path in root.iterdir() if path.is_file())
    (root / 'input.sha256').write_text(''.join(
        f'{digest(path)}  {path.name}\n' for path in inputs))
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=root)
    if launch:
        subprocess.run(argv, check=True)
    print(json.dumps(dict(root=str(root), unit=unit, launched=launch,
                         arm=arm, target_fpr=TARGETS[arm]), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('arm', choices=tuple(TARGETS))
    parser.add_argument('--prior', type=pathlib.Path, default=BASE)
    parser.add_argument('--launch', action='store_true')
    args = parser.parse_args()
    main(args.arm, args.prior, args.launch)
