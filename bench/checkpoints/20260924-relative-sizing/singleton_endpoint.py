#!/usr/bin/env python3
"""Qualified singleton-growth candidate: E qualification -> fresh5B/E200M -> report."""
import argparse
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import sys
import tempfile

HERE = pathlib.Path('/home/ubuntu/axiom-rolling-oversized/bench/checkpoints/20260924-relative-sizing')
sys.path.insert(0, str(HERE))
import prepare
import endpoint
import finish
import followup
from shared_followup import publish

INITIAL = pathlib.Path('/home/ubuntu/axiom-all-tier-e-5b.20260924.jq20q46r')
REVISION = 'actual-input-growth-v6'
QUALIFICATION = 'qualified-v6-attempt3'
STOP_UTC = '2026-09-24T15:20:29Z'
require, command, digest = prepare.require, prepare.command, prepare.digest
support, campaign = prepare.support, prepare.campaign


def arm(qualification):
    return endpoint.arm(qualification)


def identity(root, config, qualification):
    expected = dict(root=str(root), candidate='singleton-growth-E', revision=REVISION,
                    qualification_only=qualification, **arm(qualification))
    require(all(config.get(k) == v for k, v in expected.items()) and
            config.get('qualification_only') is qualification and config.get('sharing') is True,
            'wrong singleton endpoint identity')
    phase = 'qualify' if qualification else '5b'
    require(config.get('unit', '').startswith('axiom-ycsb-eval-static-singleton-'+phase+'-') and
            config['unit'].endswith('.service'), 'wrong candidate unit')
    require(len(config.get('binary_sha256', '')) == 64 and
            digest(root/'ycsb') == config['binary_sha256'], 'candidate binary mismatch')
    if qualification:
        require(config.get('predecessor') == str(INITIAL), 'wrong stopped predecessor')


def stopped():
    status = support.fields(INITIAL/'tracked-service.status')
    expected = dict(unit='axiom-ycsb-eval-static-endpoint-5b-jq20q46r.service',
        state='FAILED', exit='143', permission_restore='PASS', service_pid='2554740',
        service_start_ticks='67087875', ycsb_pid='2555085', ycsb_start_ticks='67094362',
        wrapper_pid='2555082', started_utc='2026-09-24T14:34:37Z')
    require(all(status.get(k) == v for k, v in expected.items()), 'wrong stopped E identity')
    require(support.live(status['unit']) == dict(MainPID='0', ActiveState='inactive'), 'old E active')
    require(support.live('axiom-ycsb-eval-static-endpoint-followup-2mpsqqj1.service') ==
            dict(MainPID='0', ActiveState='inactive'), 'old continuation active')
    require(all(not pathlib.Path('/proc', status[k]).exists()
                for k in ('service_pid', 'ycsb_pid', 'wrapper_pid')), 'old E processes remain')
    request = support.fields(INITIAL/'stop-request.env')
    verification = support.fields(INITIAL/'stop-verification.env')
    require(request.get('stop_request_utc') == verification.get('stop_request_utc') == STOP_UTC and
            request.get('expected_main_pid') == status['service_pid'] and
            request.get('expected_ycsb_pid') == status['ycsb_pid'] and
            verification.get('stop_authorization_exhausted') == '1' and
            verification.get('guard_identity_validation') == 'PASS' and
            verification.get('original_processes_absent') == 'PASS', 'stop not verified')
    for name in ('input.sha256', 'manifest.sha256'):
        command('sha256sum', '--check', '--quiet', name, cwd=INITIAL)
    if not (INITIAL/'stopped-results.sha256').exists():
        support.freeze(INITIAL, 'stopped-results.sha256',
                       sorted(p for p in INITIAL.iterdir() if p.is_file()))
    command('sha256sum', '--check', '--quiet', 'stopped-results.sha256', cwd=INITIAL)
    return status


def completed(root, qualification):
    config = json.loads((root/'candidate.json').read_text())
    identity(root, config, qualification)
    campaign.SHA = config['binary_sha256']
    status, _ = campaign.verify_completed(root, config['unit'], arm(qualification))
    require(prepare.MARKER in (root/'run.log').read_text(), 'growth policy not activated')
    return status


def launch(prior=None):
    require(shutil.disk_usage('/home/ubuntu').free >= (768+300)*2**20, 'root evidence headroom')
    qualification = prior is None
    previous = INITIAL if qualification else prior.resolve()
    old = stopped() if qualification else completed(previous, True)
    require(not (previous/'next-run.json').exists(), 'successor already exists')
    phase = 'qualify' if qualification else '5b'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-singleton-e-'+phase+'.20260924.', dir='/home/ubuntu'))
    unit = 'axiom-ycsb-eval-static-singleton-'+phase+'-'+root.name.rsplit('.', 1)[1].replace('_', '-')+'.service'
    if qualification:
        prepare.freeze(root, QUALIFICATION)
        (root/'runner.sh').write_text(endpoint.runner_text((root/'runner.sh').read_text()))
    else:
        for name in prepare.FILES:
            os.link(previous/name, root/name)
    sha = digest(root/'ycsb')
    settings = arm(qualification)
    env = dict(unit=unit, workload='E', records=str(settings['records']), sharing='true',
        expected_binary_sha256=sha, implementation_version='V39-actual-input-growth-v6',
        predecessor=str(previous), prior_unit=old['unit'], prior_service_pid=old['service_pid'],
        prior_service_ticks=old['service_start_ticks'], prior_ycsb_pid=old['ycsb_pid'],
        prior_ycsb_ticks=old['ycsb_start_ticks'],
        predecessor_terminal_kind='explicitly-stopped' if qualification else 'completed')
    if qualification:
        env['prior_stop_request_utc'] = STOP_UTC
    (root/'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in env.items()))
    manifest = 'stopped-results.sha256' if qualification else 'completed-results.sha256'
    paths = [previous/name for name in ('tracked-service.status', 'input.sha256', 'manifest.sha256', manifest)]
    paths += [previous/line.split(None, 1)[1] for line in (previous/manifest).read_text().splitlines()]
    support.freeze(root, 'predecessor.sha256', paths)
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit='+unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(root/'runner.sh'), '--inside']
    config = dict(root=str(root), candidate='singleton-growth-E', revision=REVISION, unit=unit,
        binary_sha256=sha, predecessor=str(previous), qualification_only=qualification,
        argv=argv, no_new_control=True, no_stop_request=True, **settings)
    identity(root, config, qualification)
    (root/'candidate.json').write_text(json.dumps(config, indent=2)+'\n')
    for name in ('singleton_endpoint.py', 'test_singleton_endpoint.py'):
        shutil.copy2(HERE/name, root/name)
    support.freeze(root, 'input.sha256', [p for p in root.iterdir() if p.is_file()])
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=root)
    command('bash', '-n', str(root/'runner.sh'))
    subprocess.run(argv, check=True)
    value = dict(root=str(root), unit=unit, binary_sha256=sha, **settings)
    with (previous/'next-run.json').open('x') as out:
        json.dump(value, out, indent=2)
    print(json.dumps(value, indent=2), flush=True)
    return value


def report(root):
    completed(root, False)
    reports = finish.reports
    analysis = reports.compare_fold_policy.analyze(root, allow_elastic=True)
    reports.check_report_inputs(arm(False), analysis)
    require(not analysis['emitted_transient_profile_checks']['violations'], 'transient memory violation')
    topology = finish.geometry.analyze(root)
    finish.validate_geometry(topology)
    widths = finish.effective_k.analyze(root, topology)
    sharing = reports.analyze_cache_sharing.analyze(root)
    shared = json.loads((root/'shared-cache.json').read_text())
    text = reports.report_text('Actual-input resident growth E-on', arm(False), analysis,
                               sharing, shared, topology, widths)
    text += ('\nThe immediate v5 E predecessor was user-stopped at140,996,069/200M '
             'operations,110,153.18tx/s prefix average; it is NOT a completed full-run '
             'baseline. Historical sharing-on E169,158tx/s used an earlier loader/fold '
             'policy. These are version comparisons, not isolated paired-seed ablations. '
             'No new control was run; independent request seeds and cleanup are disclosed.\n')
    artifacts = []
    for name, value in (('standalone-analysis.json', analysis), ('geometry.json', topology),
                       ('live-run-effective-k.json', widths), ('sharing-analysis.json', sharing)):
        reports.save_json(root/name, value); artifacts.append(root/name)
    reports.immutable(root/'RESULTS.md', text.encode()); artifacts.append(root/'RESULTS.md')
    snapshot = root/'analysis-tools'; snapshot.mkdir(exist_ok=True)
    sources = [pathlib.Path(__file__).resolve(), HERE/'test_singleton_endpoint.py',
        pathlib.Path(finish.__file__), pathlib.Path(finish.geometry.__file__),
        pathlib.Path(finish.effective_k.__file__), pathlib.Path(reports.__file__),
        pathlib.Path(reports.campaign.__file__), pathlib.Path(reports.campaign.support.__file__),
        pathlib.Path(reports.compare_fold_policy.__file__), pathlib.Path(reports.analyze_cache_sharing.__file__),
        HERE.parents[2]/'bench/analyze_ycsb_interval.py']
    for source in sources:
        target = snapshot/source.name; reports.immutable(target, source.read_bytes()); artifacts.append(target)
    reports.immutable(root/'analysis-results.sha256', ''.join(
        f'{digest(p)}  {p}\n' for p in sorted(artifacts)).encode())
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256', 'analysis-results.sha256'):
        command('sha256sum', '--check', '--quiet', name, cwd=root)
    print(json.dumps(dict(validation='PASS', metrics=analysis['metrics'],
        HWM_GiB=analysis['peak_process_RSS_GiB'], parent_evaluation_complete=False), indent=2))


def continuation(root, qualified):
    require(root.is_dir() and not (root/'status.json').exists(), 'no automatic restart')
    config = json.loads((qualified/'candidate.json').read_text()); identity(qualified, config, True)
    try:
        publish(root, 'NATIVE_QUALIFICATION', qualification=str(qualified), unit=config['unit'])
        followup.wait_inactive(config['unit'], qualified/'tracked-service.status')
        successor = launch(qualified); full = pathlib.Path(successor['root'])
        publish(root, 'FULL_RUNNING', successor=successor)
        followup.wait_inactive(successor['unit'], full/'tracked-service.status')
        completed(full, False)
        publish(root, 'REPORTING', successor=successor); report(full)
        publish(root, 'COMPLETE', successor=successor)
    except Exception as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


def start():
    qualified = launch(); qroot = pathlib.Path(qualified['root'])
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-singleton-e-followup.20260924.', dir='/home/ubuntu'))
    unit = 'axiom-ycsb-eval-static-singleton-followup-'+root.name.rsplit('.', 1)[1].replace('_', '-')+'.service'
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit='+unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        sys.executable, '-B', str(qroot/'singleton_endpoint.py'), '--continue', str(root), str(qroot)]
    (root/'launch.json').write_text(json.dumps(dict(root=str(root), unit=unit,
        qualification=qualified, argv=argv, no_stop_request=True), indent=2)+'\n')
    subprocess.run(argv, check=True)
    print(json.dumps(dict(continuation=str(root), unit=unit, qualification=qualified), indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument('--launch', action='store_true')
    choice.add_argument('--continue', dest='continuation', nargs=2, type=pathlib.Path)
    choice.add_argument('--report', type=pathlib.Path)
    args = parser.parse_args()
    if args.launch: start()
    elif args.report: report(args.report.resolve())
    else: continuation(*(p.resolve() for p in args.continuation))
