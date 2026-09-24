#!/usr/bin/env python3
"""Stage 1: qualify M1, then run current-loader mixed traffic and missing controls.

No engine changes, no automatic retries, and no benchmark termination authority.
The detached queue advances only through exact, validated completed identities.
"""
import argparse
import datetime
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile
import time

HERE = pathlib.Path(__file__).resolve().parent
QUALIFIED = pathlib.Path('/home/ubuntu/axiom-shared-cache-ef.20260923.3pt1_wi1')
INITIAL = QUALIFIED / 'runs/F'
INITIAL_UNIT = 'axiom-ycsb-postload-shared-cache-bcd-idle-ef-3pt1-wi1-f.service'
SHA = '124572f07efedae7ad9dc9fa1d5a1d0cb050d850b3aa493011151fe618674174'
if not (HERE / 'bcd_campaign.py').exists():
    sys.path.append(str(QUALIFIED))
import bcd_campaign as support

require, command, digest = support.require, support.command, support.digest
ARMS = {
    'qualify-M1-on': dict(workload='M1', records=10000000, operations=20000000, sharing=True),
    'qualify-M1-off': dict(workload='M1', records=10000000, operations=20000000, sharing=False),
    'M1-on': dict(workload='M1', records=5000000000, operations=1000000000, sharing=True),
    'M1-off': dict(workload='M1', records=5000000000, operations=1000000000, sharing=False),
    'E-off': dict(workload='E', records=5000000000, operations=200000000, sharing=False),
    'F-off': dict(workload='F', records=5000000000, operations=1000000000, sharing=False),
}


def replace_one(text, old, new):
    require(text.count(old) == 1, 'qualified template changed: ' + old[:100])
    return text.replace(old, new)


def runner_text(text):
    text = replace_one(text, '[[ $workload == E || $workload == F ]]',
        '[[ $workload == M1 || $workload == E || $workload == F ]]')
    text = replace_one(text, 'axiom-ycsb-postload-shared-cache-bcd-*.service',
        'axiom-ycsb-eval-static-*.service')
    text = replace_one(text, '    *) fail unsupported-workload ;;',
        '''    M1) source_run=$study/runs/axiom-F.nRaQBQ8B; operations=1000000000
        distribution=zipfian; reads=0.5; updates=0.2; inserts=0.1; scans=0.1; rmw=0.1 ;;
    *) fail unsupported-workload ;;''')
    text = replace_one(text, 'esac\nexec >> service.log', '''esac
[[ $sharing == true || $sharing == false ]] || fail unspecified-sharing-mode
[[ $records == 5000000000 || $records == 10000000 ]] || fail unsupported-scale
if [[ $records == 10000000 ]]; then
    [[ $workload == M1 ]] || fail qualification-profile
    operations=20000000
fi
exec >> service.log''')
    text = replace_one(text,
        "printf 'records=5000000000\\noperations=%s\\nthreads=96\\nphases=load run\\nworkload_letter=%s\\n' \"$operations\" \"$workload\"",
        "printf 'records=%s\\noperations=%s\\nthreads=96\\nphases=load run\\nworkload_letter=%s\\ncache_share_pipeline=%s\\n' \"$records\" \"$operations\" \"$workload\" \"$sharing\"")
    text = replace_one(text, '-p recordcount=5000000000', '-p "recordcount=$records"')
    text = replace_one(text, '-p axiom.page_cache_share_pipeline=true',
        '-p "axiom.page_cache_share_pipeline=$sharing"')
    text = replace_one(text, 'validation=FAIL\nif [[ $exit_code', '''validation=FAIL
cache_validation=()
if [[ $sharing == true ]]; then cache_validation+=(--axiom-cache-share-pipeline); fi
if [[ $exit_code''')
    text = replace_one(text, '--telemetry --wal-disabled', '--records "$records" --telemetry --wal-disabled')
    text = replace_one(text, '--axiom-cache-share-pipeline --axiom-memtable-bytes',
        '"${cache_validation[@]}" --axiom-memtable-bytes')
    return replace_one(text, 'python3 "$result/verify_full_cache.py" "$result"',
        'python3 "$result/verify_cache_mode.py" "$result" "$sharing"')


def progress_text(text):
    text = replace_one(text, '    beats.append({"utc": stamp,', '''    estimated = status.get("workload_letter") == "M1" and kind == "WORKLOAD"
    if estimated:
        # Only final Run operations is exact. Mid-run M1 has no separate RMW
        # counter in this unchanged binary; label the expectation-based estimate.
        count = calls * 10 // 11
    beats.append({"estimated_transactions": estimated, "utc": stamp,''')
    return text


def verify_completed(result, unit, arm):
    require(result.resolve() == result and result.is_dir(), 'aliased result directory')
    status = support.fields(result / 'tracked-service.status')
    expected = dict(state='EXITED', exit='0', validation='PASS', permission_restore='PASS',
                    unit=unit, result_dir=str(result), workload_letter=arm['workload'],
                    records=str(arm['records']), operations=str(arm['operations']),
                    cache_share_pipeline=str(arm['sharing']).lower())
    require(all(status.get(k) == v for k, v in expected.items()), 'incomplete/wrong arm identity')
    require(support.live(unit) == {'MainPID': '0', 'ActiveState': 'inactive'}, 'arm remains active')
    require(all(status.get(k, '').isdigit() and not pathlib.Path('/proc', status[k]).exists()
                for k in ('service_pid', 'ycsb_pid', 'wrapper_pid')), 'arm process remains')
    require(all(status.get(k, '').isdigit() for k in ('service_start_ticks', 'ycsb_start_ticks')),
            'missing process start ticks')
    for manifest in ('input.sha256', 'manifest.sha256', 'completed-results.sha256'):
        command('sha256sum', '--check', '--quiet', manifest, cwd=result)
    summary = json.loads((result / 'summary.json').read_text())
    require(summary['validation'] == 'PASS' and summary['records'] == arm['records'] and
            summary['transactions'] == arm['operations'] and summary['workload'] == arm['workload'] and
            summary['cache_share_pipeline'] is arm['sharing'] and summary['cache_obligatory_floor_bytes'] == 65536 and
            summary['wal_enabled'] is False and summary['axiom_target_fpr'] == '0.025' and
            summary['axiom_rolling_bottom'] is True, 'arm settings mismatch')
    require(digest(result / 'ycsb') == SHA, 'engine binary changed')
    return status, summary


def prepare_arm(root, config, name, arm, prior, old):
    result = root / 'runs' / name
    result.mkdir()
    unit = 'axiom-ycsb-eval-static-' + config['tag'] + '-' + name.lower() + '.service'
    for name_copy in config['run_files']:
        source = root / name_copy
        # Every input is immutable and run-local; hardlinks avoid duplicating
        # archived source/binaries without changing any content or pathname.
        os.link(source, result / name_copy)
    identity = dict(unit=unit, workload=arm['workload'], records=str(arm['records']),
        sharing=str(arm['sharing']).lower(), expected_binary_sha256=SHA,
        implementation_version='V39-qualified-static-M1',
        predecessor=str(prior), prior_unit=old['unit'], prior_service_pid=old['service_pid'],
        prior_service_ticks=old['service_start_ticks'], prior_ycsb_pid=old['ycsb_pid'],
        prior_ycsb_ticks=old['ycsb_start_ticks'], predecessor_terminal_kind='completed')
    (result / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    previous = [prior / n for n in ('tracked-service.status', 'input.sha256', 'manifest.sha256',
                                   'completed-results.sha256', 'summary.json')]
    previous += [prior / line.split(None, 1)[1]
                 for line in (prior / 'completed-results.sha256').read_text().splitlines()]
    support.freeze(result, 'predecessor.sha256', previous)
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {result}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(result / 'runner.sh'), '--inside']
    (result / 'launch.json').write_text(json.dumps(dict(root=str(result), unit=unit, argv=argv,
        authorized_by=str(root / 'campaign.json'), arm=arm, binary_sha256=SHA,
        predecessor=str(prior), qualification_only=arm['records'] != 5000000000), indent=2) + '\n')
    support.freeze(result, 'input.sha256', [p for p in result.iterdir() if p.is_file()])
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=result)
    command('bash', '-n', str(result / 'runner.sh'))
    return result, unit, argv


def prepare():
    old, _ = support.verify_completed(INITIAL, INITIAL_UNIT, 'F', SHA)
    require(old['service_pid'] == '1590634' and old['service_start_ticks'] == '59748900' and
            old['ycsb_pid'] == '1591059' and old['ycsb_start_ticks'] == '59755914' and
            old['finished_utc'] == '2026-09-23T18:57:03Z', 'initial F identity changed')
    require(json.loads((QUALIFIED / 'campaign-status.json').read_text())['state'] == 'COMPLETE',
            'previous campaign incomplete')
    require(support.live('axiom-ycsb-shared-cache-idle-ef-3pt1-wi1.service') ==
            {'MainPID': '0', 'ActiveState': 'inactive'}, 'previous coordinator active')
    require('100% tests passed, 0 tests failed out of 38' in
            (INITIAL / 'qualified-gates.log').read_text(), 'engine qualification changed')
    free = shutil.disk_usage('/home/ubuntu').free
    require(free >= (768 + 4 * 220 + 2 * 30) * 2**20, 'insufficient queue evidence capacity')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-eval-static.20260923.', dir='/home/ubuntu'))
    (root / 'runs').mkdir()
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-eval-static-' + tag + '.service'
    archived = ('verify_full_cache.py', 'verify_fold_policy.py', 'verify_workspace.py',
        'sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh', 'source-commit.txt',
        'source.patch', 'source-additions.tar.gz', 'source.tar.gz', 'build-config.txt',
        'qualified-gates.log', 'qualified-asan-ubsan.log', 'qualified-tsan.log', 'ycsb')
    for name in archived:
        os.link(INITIAL / name, root / name)
    for name in ('static_campaign.py', 'test_static_campaign.py', 'validate.py',
                 'verify_cache_mode.py', 'static-decision-record.md'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(QUALIFIED / 'bcd_campaign.py', root / 'bcd_campaign.py')
    shutil.copy2(HERE / 'static-decision-record.md', root / 'decision-record.md')
    repo = HERE.parents[2]
    shutil.copy2(repo / 'docs/evaluation_plan_2026-09-23.md', root / 'evaluation-plan.md')
    (root / 'runner.sh').write_text(runner_text((INITIAL / 'runner.sh').read_text()))
    (root / 'progress.py').write_text(progress_text((INITIAL / 'progress.py').read_text()))
    command('bash', '-n', str(root / 'runner.sh'))
    for script, args in (('validate.py', ['--self-test']), ('verify_full_cache.py', ['--self-test']),
                         ('test_static_campaign.py', [])):
        test = subprocess.run(['python3', '-B', str(root / script), *args], capture_output=True, text=True)
        (root / (script + '.tests.log')).write_text(test.stdout + test.stderr)
        require(test.returncode == 0, script + ': ' + test.stderr)
    run_files = list(archived) + ['validate.py', 'verify_cache_mode.py', 'runner.sh', 'progress.py',
                                'decision-record.md', 'evaluation-plan.md']
    config = dict(root=str(root), tag=tag, unit=unit, arms=ARMS, initial=str(INITIAL),
        initial_unit=INITIAL_UNIT, initial_status_sha256=digest(INITIAL / 'tracked-service.status'),
        binary_sha256=SHA, run_files=run_files, initial_root_free_bytes=free,
        authorized_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
        parent_plan=str(repo / 'docs/evaluation_plan_2026-09-23.md'),
        authorization='User requested the comprehensive plan and execution of all stages, including missing controls.',
        no_engine_changes=True, no_stop_request=True, fresh_load_per_arm=True,
        current_loader=True, controls={'E-off': str(QUALIFIED / 'runs/E'), 'F-off': str(INITIAL)})
    (root / 'campaign.json').write_text(json.dumps(config, indent=2) + '\n')
    support.freeze(root, 'campaign-inputs.sha256', [p for p in root.iterdir() if p.is_file()])
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
            '--property=Type=exec', '--property=KillMode=control-group',
            '/usr/bin/python3', '-B', str(root / 'static_campaign.py'), '--run']
    subprocess.run(argv, check=True)
    print(json.dumps(dict(root=str(root), unit=unit, launched=True, arms=ARMS), indent=2))


def run():
    root = HERE
    config = json.loads((root / 'campaign.json').read_text())
    require(config['root'] == str(root) and config['arms'] == ARMS and config['binary_sha256'] == SHA,
            'campaign plan changed')
    require(support.live(config['unit'])['MainPID'] == str(os.getpid()), 'coordinator identity')
    require(not (root / 'campaign-status.json').exists(), 'no automatic campaign restart')
    command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
    require(digest(INITIAL / 'tracked-service.status') == config['initial_status_sha256'],
            'initial identity changed')
    prior = INITIAL
    old, _ = support.verify_completed(INITIAL, INITIAL_UNIT, 'F', SHA)
    completed, active = {}, {}
    try:
        for name, arm in ARMS.items():
            result, unit, argv = prepare_arm(root, config, name, arm, prior, old)
            active = dict(active_arm=name, result_dir=str(result), unit=unit,
                          qualification_only=arm['records'] != 5000000000)
            support.publish(root, 'LAUNCHING', completed=completed, **active)
            subprocess.run(argv, check=True)
            while support.live(unit)['ActiveState'] in ('active', 'activating', 'deactivating'):
                progress = {}
                if (result / 'tracked-service.status').exists():
                    s = support.fields(result / 'tracked-service.status')
                    require(s.get('unit') == unit and support.live(unit)['MainPID'] in ('0', s.get('service_pid')),
                            'child identity changed')
                    progress = json.loads(command('python3', '-B', str(result / 'progress.py')))
                support.publish(root, 'RUNNING', completed=completed, progress=progress, **active)
                time.sleep(10)
            old, summary = verify_completed(result, unit, arm)
            completed[name] = dict(result=str(result), validation='PASS', metrics=summary['metrics'],
                resources=summary['whole_process_resources'], mixed_logical_counts=summary['mixed_logical_counts'])
            prior = result
        support.publish(root, 'COMPLETE', completed=completed)
    except Exception as exc:
        support.publish(root, 'HALTED', completed=completed, error=str(exc), **active)
        raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument('--launch', action='store_true')
    choice.add_argument('--run', action='store_true')
    args = parser.parse_args()
    run() if args.run else prepare()
