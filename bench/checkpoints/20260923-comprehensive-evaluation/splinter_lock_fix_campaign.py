#!/usr/bin/env python3
"""Explicit patched-Splinter continuation; qualification then fresh 5B+1B.

No stop, retry, or successor-stop authority. The stopped original is evidence,
not a successful performance result. Reuse frozen workload and validation gates.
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
ORIGINAL = pathlib.Path('/home/ubuntu/axiom-eval-splinter-mixed.20260923.ltt6e84k')
PRIOR = ORIGINAL / 'runs/mixed'
FIX = pathlib.Path('/home/ubuntu/splinter-scan-lock-fix.20260924.LbfQbnMf')
STOP_UTC = '2026-09-24T02:18:13Z'
LIBRARY_SHA = '67134a4cdb90431bc5a703d5cf752948ed095ed508c7483d54b9b350fb0b8a1e'
if not (HERE / 'bcd_campaign.py').exists():
    sys.path.insert(0, str(ORIGINAL))
import splinter_mixed_campaign as original_campaign
support = original_campaign.support
original_campaign.LIBRARY_SHA = LIBRARY_SHA  # Scoped only to this explicit fork.
require, command, digest = support.require, support.command, support.digest


def create_text(path, value):
    with path.open('x') as stream:
        stream.write(value)


def stopped_predecessor():
    old = support.fields(PRIOR / 'tracked-service.status')
    expected = dict(unit='axiom-ycsb-eval-splinter-mixed-ltt6e84k-mixed.service',
        result_dir=str(PRIOR), state='FAILED', exit='143', permission_restore='PASS',
        service_pid='1787233', service_start_ticks='61002328', ycsb_pid='1787543',
        ycsb_start_ticks='61008571', wrapper_pid='1787540',
        started_utc='2026-09-23T21:40:21Z')
    require(all(old.get(k) == v for k, v in expected.items()), 'wrong stopped predecessor')
    require(support.live(old['unit']) == {'MainPID': '0', 'ActiveState': 'inactive'}, 'old run active')
    require(all(not pathlib.Path('/proc', old[k]).exists()
                for k in ('service_pid', 'ycsb_pid', 'wrapper_pid')), 'old process remains')
    request = support.fields(PRIOR / 'stop-request.env')
    verified = support.fields(PRIOR / 'stop-verification.env')
    require(request.get('stop_request_utc') == verified.get('stop_request_utc') == STOP_UTC and
        request.get('unit') == old['unit'] and request.get('service_pid') == old['service_pid'] and
        verified.get('stop_authorization_exhausted') == '1' and
        verified.get('original_processes_absent') == 'PASS' and
        verified.get('permission_restore') == 'PASS', 'unverified exact stop')
    for manifest in ('input.sha256', 'manifest.sha256'):
        command('sha256sum', '--check', '--quiet', manifest, cwd=PRIOR)
    for root in (ORIGINAL, pathlib.Path('/home/ubuntu/axiom-eval-rocks-mixed.20260923.1fz8xmn_')):
        config = json.loads((root / 'campaign.json').read_text())
        state = json.loads((root / 'campaign-status.json').read_text())
        require(state['state'] == 'HALTED' and support.live(config['unit']) == {
            'MainPID': '0', 'ActiveState': 'inactive'}, 'old coordinator active')
    return old


def runner_text(text):
    old = '''   $(field "$prior_status" state) == EXITED && $(field "$prior_status" exit) == 0 &&
   $(field "$prior_status" validation) == PASS &&
'''
    require(text.count(old) == 1, 'original predecessor guard changed')
    text = text.replace(old, '')
    old = '(cd "$predecessor" && sha256sum -c completed-results.sha256)'
    require(text.count(old) == 1, 'original predecessor manifest changed')
    branch = '''case $predecessor_terminal_kind in
    completed)
        [[ $(field "$prior_status" state) == EXITED && $(field "$prior_status" exit) == 0 &&
           $(field "$prior_status" validation) == PASS ]] || fail predecessor-not-completed
        (cd "$predecessor" && sha256sum -c completed-results.sha256)
        ;;
    explicitly-stopped)
        [[ $records == 10000000 &&
           $predecessor == /home/ubuntu/axiom-eval-splinter-mixed.20260923.ltt6e84k/runs/mixed &&
           $prior_unit == axiom-ycsb-eval-splinter-mixed-ltt6e84k-mixed.service &&
           $prior_service_pid == 1787233 && $prior_service_ticks == 61002328 &&
           $prior_ycsb_pid == 1787543 && $prior_ycsb_ticks == 61008571 &&
           $prior_wrapper_pid == 1787540 &&
           $(field "$prior_status" state) == FAILED && $(field "$prior_status" exit) == 143 &&
           $(field "$predecessor/stop-request.env" stop_request_utc) == 2026-09-24T02:18:13Z &&
           $(field "$predecessor/stop-verification.env" stop_request_utc) == 2026-09-24T02:18:13Z &&
           $(field "$predecessor/stop-verification.env" stop_authorization_exhausted) == 1 ]]
           || fail predecessor-not-explicitly-stopped
        (cd "$predecessor" && sha256sum -c stopped-results.sha256)
        ;;
    *) fail predecessor-kind ;;
esac'''
    # Keep the failure operator on the compound command's closing line.
    branch = branch.replace(' == 1 ]]\n           ||', ' == 1 ]] ||')
    return text.replace(old, branch)


def prepare_arm(root, config, name, records, prior, old):
    result = root / 'runs' / name
    result.mkdir()
    unit = 'axiom-ycsb-eval-splinter-mixed-' + config['tag'] + '-' + name + '.service'
    for filename in config['run_files']:
        os.link(root / filename, result / filename)
    stopped = prior == PRIOR
    require(not stopped or records == 10000000, 'full run requires completed qualification')
    identity = dict(unit=unit, workload='M1', records=str(records), campaign_root=str(result),
        expected_binary_sha256=original_campaign.BINARY_SHA, expected_library_sha256=LIBRARY_SHA,
        predecessor=str(prior), prior_unit=old['unit'], prior_service_pid=old['service_pid'],
        prior_service_ticks=old['service_start_ticks'], prior_ycsb_pid=old['ycsb_pid'],
        prior_ycsb_ticks=old['ycsb_start_ticks'], prior_wrapper_pid=old['wrapper_pid'],
        predecessor_terminal_kind='explicitly-stopped' if stopped else 'completed',
        discard_bytes='1211180777472')
    create_text(result / 'run-identity.env', ''.join(f'{k}={shlex.quote(v)}\n' for k, v in identity.items()))
    manifest = 'stopped-results.sha256' if stopped else 'completed-results.sha256'
    previous = [prior / f for f in ('tracked-service.status', 'input.sha256', 'manifest.sha256', manifest)]
    previous += [pathlib.Path(line.split(None, 1)[1]) if line.split(None, 1)[1].startswith('/')
        else prior / line.split(None, 1)[1] for line in (prior / manifest).read_text().splitlines()]
    support.freeze(result, 'predecessor.sha256', previous)
    if records == 5000000000:
        (result / 'qualification').mkdir()
        os.link(prior / 'summary.json', result / 'qualification/fresh-result.json')
        support.freeze(result, 'qualification/fresh-results.sha256', [result / 'qualification/fresh-result.json'])
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {result}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(result / 'runner.sh'), '--inside']
    create_text(result / 'launch.json', json.dumps(dict(unit=unit, result=str(result), argv=argv,
        authorized_by=str(root / 'campaign.json'), records=records, workload='M1',
        no_stop_request=True, predecessor=str(prior), patched_library_sha256=LIBRARY_SHA), indent=2) + '\n')
    support.freeze(result, 'input.sha256', [p for p in result.rglob('*') if p.is_file()])
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=result)
    command('bash', '-n', str(result / 'runner.sh'))
    return result, unit, argv


def prepare():
    stopped_predecessor()
    manifest = PRIOR / 'stopped-results.sha256'
    if not manifest.exists():
        support.freeze(PRIOR, manifest.name, [PRIOR / f for f in (
            'tracked-service.status', 'stop-request.env', 'stop-verification.env', 'STOPPED.md',
            'run.log', 'time.log', 'command.txt', 'environment.txt', 'preparation.env',
            'cpu-io-samples.tsv', 'iostat.log', 'service.log')])
    command('sha256sum', '--check', '--quiet', manifest.name, cwd=PRIOR)
    command('sha256sum', '--check', '--quiet', 'qualified-evidence.sha256', cwd=FIX)
    require(digest(FIX / 'libsplinterdb.so') == LIBRARY_SHA and
        digest(PRIOR / 'ycsb') == original_campaign.BINARY_SHA, 'candidate input hashes')
    require(shutil.disk_usage('/home/ubuntu').free >= 1024 * 2**20, 'root headroom')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-splinter-lock-fixed.20260924.', dir='/home/ubuntu'))
    (root / 'runs').mkdir()
    tag = 'lockfix-' + root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-eval-splinter-mixed-' + tag + '.service'
    for filename in ('splinter_mixed_campaign.py', 'competitor_profiles.py', 'static_campaign.py',
                     'bcd_campaign.py', 'validate.py', 'validate_ycsb_5b.py', 'progress.py',
                     'sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh', 'workload.properties',
                     'ycsb', 'competitor-decision-record.md'):
        os.link(ORIGINAL / filename, root / filename)
    shutil.copy2(FIX / 'libsplinterdb.so', root / 'libsplinterdb.so')
    shutil.copy2(HERE / 'splinter_lock_fix_campaign.py', root / 'splinter_lock_fix_campaign.py')
    shutil.copy2(HERE / 'test_splinter_lock_fix_campaign.py', root / 'test_splinter_lock_fix_campaign.py')
    create_text(root / 'runner.sh', runner_text((ORIGINAL / 'runner.sh').read_text()))
    command('bash', '-n', str(root / 'runner.sh'))
    for filename in ('RESULTS.md', 'DECISION.md', 'scan-lock-order.patch', 'source.sha256',
                     'qualified-evidence.sha256', 'candidate-build-config.txt'):
        shutil.copy2(FIX / filename, root / ('fix-' + filename))
    support.freeze(root, 'candidate-provenance.sha256', [FIX / f for f in (
        'qualified-evidence.sha256', 'source.sha256', 'scan-lock-order.patch', 'libsplinterdb.so')])
    tested = subprocess.run([sys.executable, '-B', str(root / 'test_splinter_lock_fix_campaign.py')],
                            capture_output=True, text=True)
    create_text(root / 'runner-tests.log', tested.stdout + tested.stderr)
    require(tested.returncode == 0, 'candidate runner tests failed: ' + tested.stderr)
    config = dict(root=str(root), unit=unit, tag=tag, arms=original_campaign.ARMS,
        prior=str(PRIOR), prior_kind='explicitly-stopped', prior_stop_request_utc=STOP_UTC,
        prior_stopped_manifest_sha256=digest(manifest),
        binary_sha256=original_campaign.BINARY_SHA, library_sha256=LIBRARY_SHA,
        candidate_source=str(FIX), authorized_utc=STOP_UTC,
        authorization='Explicit user approval: stop original deadlock and run patched fresh5B+1Bmixed.',
        no_stop_request=True, no_harness_or_profile_changes=True,
        run_files=['runner.sh', 'validate.py', 'validate_ycsb_5b.py', 'progress.py',
            'sample_process_system_io.sh', 'stop_tracked_ycsb_run.sh', 'workload.properties',
            'ycsb', 'libsplinterdb.so'])
    create_text(root / 'campaign.json', json.dumps(config, indent=2) + '\n')
    support.freeze(root, 'campaign-inputs.sha256', [p for p in root.iterdir() if p.is_file()])
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        sys.executable, '-B', str(root / 'splinter_lock_fix_campaign.py'), '--run']
    subprocess.run(argv, check=True)
    print(json.dumps(dict(root=str(root), unit=unit, state='LAUNCHING', library_sha256=LIBRARY_SHA), indent=2))


def run():
    root = HERE
    config = json.loads((root / 'campaign.json').read_text())
    require(config['root'] == str(root) and config['prior'] == str(PRIOR) and
        config['library_sha256'] == LIBRARY_SHA and config['prior_stop_request_utc'] == STOP_UTC,
        'wrong candidate campaign')
    require(support.live(config['unit'])['MainPID'] == str(os.getpid()), 'coordinator identity')
    require(not (root / 'campaign-status.json').exists(), 'no automatic restart')
    command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
    completed, active = {}, {}
    try:
        old = stopped_predecessor()
        require(digest(PRIOR / 'stopped-results.sha256') == config['prior_stopped_manifest_sha256'],
                'stopped receipt changed')
        prior = PRIOR
        for name, (records, operations) in original_campaign.ARMS.items():
            require(shutil.disk_usage(root).free >= 1024 * 2**20, 'root headroom')
            result, unit, argv = prepare_arm(root, config, name, records, prior, old)
            active = dict(active_arm=name, result_dir=str(result), unit=unit)
            support.publish(root, 'LAUNCHING', completed=completed, **active)
            subprocess.run(argv, check=True)
            while support.live(unit)['ActiveState'] in ('active', 'activating', 'deactivating'):
                support.publish(root, 'RUNNING', completed=completed, **active)
                time.sleep(10)
            old, summary = original_campaign.verify_completed(result, unit, records, operations)
            completed[name] = dict(result=str(result), validation='PASS', metrics=summary['metrics'],
                                   resources=summary['whole_process_resources'])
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
    prepare() if args.launch else run()
