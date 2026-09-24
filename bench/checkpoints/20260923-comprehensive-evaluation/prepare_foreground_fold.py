#!/usr/bin/env python3
"""Freeze/launch the traffic-policy candidate, small qualification then fresh5B.

No retry/stop authority. Reuse the exact preserved partial baseline; never
misrepresent its user-requested stop as completed workload evidence.
"""
import argparse
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import tempfile
import time

import static_campaign as campaign

HERE = pathlib.Path(__file__).resolve().parent
REPO = HERE.parents[2]
BASE = pathlib.Path('/home/ubuntu/axiom-eval-static.20260923.31r5rjbe/runs/M1-on')
BUILD = pathlib.Path('/mnt/nvme1/axiom-oversized-build.XTR07bkE')
STOP_UTC = '2026-09-23T20:23:22Z'
support = campaign.support
require, command, digest = support.require, support.command, support.digest
FILES = ('runner.sh', 'validate.py', 'verify_cache_mode.py', 'verify_full_cache.py',
         'verify_fold_policy.py', 'verify_workspace.py', 'sample_process_system_io.sh',
         'stop_tracked_ycsb_run.sh', 'progress.py', 'decision-record.md',
         'source-commit.txt', 'source.patch', 'source.tar.gz', 'source-additions.tar.gz',
         'build-config.txt', 'qualified-gates.log', 'ycsb')


def stopped_predecessor():
    old = support.fields(BASE / 'tracked-service.status')
    expected = dict(unit='axiom-ycsb-eval-static-31r5rjbe-m1-on.service',
        state='FAILED', exit='143', permission_restore='PASS', service_pid='1648329',
        service_start_ticks='60246736', ycsb_pid='1648642', ycsb_start_ticks='60253225',
        wrapper_pid='1648639')
    require(all(old.get(k) == v for k, v in expected.items()), 'wrong stopped predecessor')
    require(support.live(old['unit']) == {'MainPID': '0', 'ActiveState': 'inactive'}, 'baseline active')
    require(all(not pathlib.Path('/proc', old[k]).exists()
                for k in ('service_pid', 'ycsb_pid', 'wrapper_pid')), 'baseline process remains')
    request = support.fields(BASE / 'stop-request.env')
    verified = support.fields(BASE / 'stop-verification.env')
    require(request.get('stop_request_utc') == verified.get('stop_request_utc') == STOP_UTC and
            verified.get('stop_authorization_exhausted') == '1', 'unverified stop request')
    for manifest in ('input.sha256', 'manifest.sha256', 'stopped-results.sha256'):
        command('sha256sum', '--check', '--quiet', manifest, cwd=BASE)
    for unit in ('axiom-ycsb-eval-static-31r5rjbe.service',
                 'axiom-ycsb-eval-splinter-mixed-3igbpedl.service'):
        require(support.live(unit) == {'MainPID': '0', 'ActiveState': 'inactive'}, 'old queue active')
    return old


def freeze_candidate(root):
    gates = HERE / 'foreground-fold-qualified-gates.log'
    require('100% tests passed, 0 tests failed out of 44' in gates.read_text(), 'missing44gates')
    command('git', 'diff', '--check', cwd=REPO)
    require(command('git', 'rev-parse', 'HEAD', cwd=REPO) ==
            (BASE / 'source-commit.txt').read_text().strip(), 'different archive base')
    for filename in FILES:
        if filename in ('source.patch', 'source-additions.tar.gz', 'ycsb', 'build-config.txt',
                        'qualified-gates.log', 'decision-record.md', 'stop_tracked_ycsb_run.sh'):
            continue
        os.link(BASE / filename, root / filename)
    shutil.copy2(BUILD / 'ycsb', root / 'ycsb')
    shutil.copy2(BUILD / 'CMakeCache.txt', root / 'build-config.txt')
    shutil.copy2(gates, root / 'qualified-gates.log')
    shutil.copy2(HERE / 'foreground-fold-decision-record.md', root / 'decision-record.md')
    shutil.copy2(REPO / 'bench/stop_tracked_ycsb_run.sh', root / 'stop_tracked_ycsb_run.sh')
    with (root / 'source.patch').open('xb') as out:
        subprocess.run(['git', 'diff', '--binary', 'HEAD'], cwd=REPO, stdout=out, check=True)
    extras = subprocess.check_output(['git', 'ls-files', '--others', '--exclude-standard', '-z',
                                     'include', 'src', 'tests', 'docs'], cwd=REPO)
    with (root / 'source-additions.tar.gz').open('xb') as out:
        subprocess.run(['tar', '-czf', '-', '--null', '-T', '-'], input=extras, cwd=REPO,
                       stdout=out, check=True)


def launch(qualification=None):
    require(shutil.disk_usage('/home/ubuntu').free >= (768 + 400) * 2**20, 'root headroom')
    if qualification is None:
        prior, old, records = BASE, stopped_predecessor(), 10000000
        kind = 'explicitly-stopped'
    else:
        prior = qualification.resolve()
        require(prior == qualification and prior.name.startswith('axiom-foreground-fold-qualify.'),
                'wrong qualification path')
        config = json.loads((prior / 'candidate.json').read_text())
        require(config['candidate'] == 'foreground-byte-folds' and config['records'] == 10000000,
                'wrong qualification')
        campaign.SHA = config['binary_sha256']
        old, _ = campaign.verify_completed(prior, config['unit'],
            dict(workload='M1', records=10000000, operations=20000000, sharing=True))
        require('scan_fold_demand=foreground_bytes idle_delay_scope=l0_close' in
                (prior / 'run.log').read_text(), 'candidate policy not active')
        records, kind = 5000000000, 'completed'
    phase = 'qualify' if records == 10000000 else '5b'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-foreground-fold-' + phase + '.20260923.',
                                      dir='/home/ubuntu'))
    unit = 'axiom-ycsb-eval-static-foreground-' + phase + '-' + root.name.rsplit('.', 1)[1] + '.service'
    if qualification is None:
        freeze_candidate(root)
    else:
        for filename in FILES:
            os.link(prior / filename, root / filename)
    sha = digest(root / 'ycsb')
    identity = dict(unit=unit, workload='M1', records=str(records), sharing='true',
        expected_binary_sha256=sha, implementation_version='V39-foreground-byte-folds',
        predecessor=str(prior), prior_unit=old['unit'], prior_service_pid=old['service_pid'],
        prior_service_ticks=old['service_start_ticks'], prior_ycsb_pid=old['ycsb_pid'],
        prior_ycsb_ticks=old['ycsb_start_ticks'], predecessor_terminal_kind=kind)
    if kind == 'explicitly-stopped':
        identity['prior_stop_request_utc'] = STOP_UTC
    (root / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    manifest = 'stopped-results.sha256' if kind == 'explicitly-stopped' else 'completed-results.sha256'
    previous = [prior / p for p in ('tracked-service.status', 'input.sha256', 'manifest.sha256', manifest)]
    previous += [prior / line.split(None, 1)[1] for line in (prior / manifest).read_text().splitlines()]
    support.freeze(root, 'predecessor.sha256', previous)
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    (root / 'candidate.json').write_text(json.dumps(dict(candidate='foreground-byte-folds',
        root=str(root), unit=unit, records=records, operations=20000000 if records == 10000000 else 1000000000,
        binary_sha256=sha, predecessor=str(prior), partial_baseline=str(BASE), argv=argv,
        qualification_only=records == 10000000, no_new_stop_request=True), indent=2) + '\n')
    shutil.copy2(HERE / 'prepare_foreground_fold.py', root / 'prepare_foreground_fold.py')
    support.freeze(root, 'input.sha256', [p for p in root.iterdir() if p.is_file()])
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=root)
    command('bash', '-n', str(root / 'runner.sh'))
    subprocess.run(argv, check=True)
    print(json.dumps(dict(root=str(root), unit=unit, records=records, binary_sha256=sha, launched=True), indent=2))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument('--qualify', action='store_true')
    choice.add_argument('--full', type=pathlib.Path)
    choice.add_argument('--await-full', type=pathlib.Path)
    args = parser.parse_args()
    if args.await_full:
        config = json.loads((args.await_full / 'candidate.json').read_text())
        require(config['qualification_only'] is True and config['root'] == str(args.await_full),
                'wrong queued qualification')
        deadline = time.monotonic() + 900
        while support.live(config['unit'])['ActiveState'] in ('active', 'activating', 'deactivating'):
            require(time.monotonic() < deadline, 'qualification exceeded15minutes; no automatic stop')
            time.sleep(2)
        # launch() requires exact successful completion/manifests before reuse.
        # A user stop or failed qualification can never fall through to5B.
        launch(args.await_full)
    else:
        launch(args.full)
