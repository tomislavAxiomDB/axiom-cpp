#!/usr/bin/env python3
"""Pressure candidate: native E -> fresh5B/E -> native mixed -> fresh5B/mixed.

One measured storage job, one frozen engine, no new control/retry/stop. Every
successor requires successful completion and restored predecessor permissions.
"""
import argparse
import importlib.util
import json
import os
import pathlib
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

HERE = pathlib.Path('/home/ubuntu/axiom-rolling-oversized/bench/checkpoints/20260924-relative-sizing')
sys.path.insert(0, str(HERE))
import prepare
import grouped_endpoint
import finish
import followup
from shared_followup import publish

INITIAL = pathlib.Path('/home/ubuntu/axiom-pressure-e-5b.20260924.jg62m5p4')
INITIAL_SHA = '079faae575a490ba78f48a794bb9edc548d13f2512d554b5b9c575fc8ae41e9b'
REVISION = 'foreground-pressure-sibling-v10'
QUALIFICATION = 'qualified-v10-attempt2'
MARKER = ('optional_pressure=foreground_scan_get_write optional_io=prequeue_workspace_share '
          'optional_runtime_cost=direct_foreground same_tier_scans=complete_substantial_cohort')
require, command, digest = prepare.require, prepare.command, prepare.digest
support, campaign = prepare.support, prepare.campaign


def arm(workload, qualification):
    require(workload in ('E', 'M1') and type(qualification) is bool, 'explicit requested arm')
    return dict(workload=workload, records=10_000_000 if qualification else 5_000_000_000,
        operations=20_000_000 if qualification else 200_000_000 if workload == 'E' else 1_000_000_000,
        sharing=True)


def runner_text(text):
    text = prepare.runner_text(text)
    text = campaign.replace_one(text,
        '[[ $workload == M1 || $workload == E || $workload == F ]]',
        '[[ $workload == M1 || $workload == E ]]')
    text = campaign.replace_one(text, '[[ $workload == M1 ]] || fail qualification-profile',
        '[[ $workload == M1 || $workload == E ]] || fail qualification-profile')
    return campaign.replace_one(text, '    validation=PASS\nelse',
        f"    rg -q '{MARKER}' run.log || fail missing-pressure-policy\n    validation=PASS\nelse")


def identity(root, config, workload, qualification):
    expected = dict(root=str(root), candidate='foreground-pressure', revision=REVISION,
        qualification_only=qualification, **arm(workload, qualification))
    require(all(config.get(k) == v for k, v in expected.items()) and
        config.get('qualification_only') is qualification and config.get('sharing') is True,
        'wrong pressure endpoint identity')
    phase = 'qualify' if qualification else '5b'
    prefix = 'axiom-ycsb-eval-static-pressure-'+workload.lower()+'-'+phase+'-'
    require(config.get('unit', '').startswith(prefix) and config['unit'].endswith('.service'),
        'wrong pressure unit')
    require(len(config.get('binary_sha256', '')) == 64 and
        digest(root/'ycsb') == config['binary_sha256'], 'pressure binary mismatch')
    if workload == 'E' and qualification:
        require(config.get('predecessor') == str(INITIAL), 'wrong initial pressure predecessor')


def initial_completed():
    config = json.loads((INITIAL/'candidate.json').read_text())
    require(config.get('binary_sha256') == INITIAL_SHA and
        config.get('revision') == 'foreground-pressure-growth-v9', 'wrong v9 predecessor')
    # Validate the exact archived v9 identity with its own frozen rules. Do not
    # make the v10 identity checker accept old revisions or reuse a stopped arm.
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=INITIAL)
    spec = importlib.util.spec_from_file_location('pressure_v9_predecessor', INITIAL/'pressure_endpoint.py')
    require(spec is not None and spec.loader is not None, 'missing frozen v9 verifier')
    previous = importlib.util.module_from_spec(spec); spec.loader.exec_module(previous)
    status = previous.completed(INITIAL, 'E', False)
    command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=INITIAL)
    for unit in ('axiom-ycsb-eval-static-pressure-followup-ea-dgn2m.service',
                 'axiom-ycsb-eval-static-runtime-report-vxysj4ej.service'):
        require(support.live(unit) == dict(MainPID='0', ActiveState='inactive'),
            'v9 continuation/reporter active')
    return status


def completed(root, workload, qualification):
    config = json.loads((root/'candidate.json').read_text())
    identity(root, config, workload, qualification)
    campaign.SHA = config['binary_sha256']
    status, _ = campaign.verify_completed(root, config['unit'], arm(workload, qualification))
    require(MARKER in (root/'run.log').read_text(), 'pressure policy not activated')
    return status


def launch(previous=None, workload='E', qualification=True):
    require(shutil.disk_usage('/home/ubuntu').free >= (768+300)*2**20, 'root evidence headroom')
    settings = arm(workload, qualification)
    initial = previous is None
    if initial:
        require(workload == 'E' and qualification, 'initial native E required')
        previous = INITIAL; old = initial_completed()
    else:
        previous = previous.resolve()
        prior = json.loads((previous/'candidate.json').read_text())
        transition = (prior.get('workload'), prior.get('qualification_only'), workload, qualification)
        require(transition in (('E', True, 'E', False), ('E', False, 'M1', True),
            ('M1', True, 'M1', False)), 'unrequested pressure transition')
        old = completed(previous, prior['workload'], prior['qualification_only'])
    require(not (previous/'next-run.json').exists(), 'successor already exists')
    phase = 'qualify' if qualification else '5b'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-pressure-'+workload.lower()+'-'+phase+'.20260924.',
        dir='/home/ubuntu'))
    unit = 'axiom-ycsb-eval-static-pressure-'+workload.lower()+'-'+phase+'-'+root.name.rsplit('.', 1)[1].replace('_', '-')+'.service'
    if initial:
        prepare.freeze(root, QUALIFICATION)
        (root/'runner.sh').write_text(runner_text((prepare.TEMPLATE/'runner.sh').read_text()))
    else:
        for name in prepare.FILES: os.link(previous/name, root/name)
    sha = digest(root/'ycsb')
    if not initial: require(sha == prior['binary_sha256'], 'successor engine changed')
    env = dict(unit=unit, workload=workload, records=str(settings['records']), sharing='true',
        expected_binary_sha256=sha, implementation_version='V39-'+REVISION,
        predecessor=str(previous), prior_unit=old['unit'], prior_service_pid=old['service_pid'],
        prior_service_ticks=old['service_start_ticks'], prior_ycsb_pid=old['ycsb_pid'],
        prior_ycsb_ticks=old['ycsb_start_ticks'], predecessor_terminal_kind='completed')
    (root/'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in env.items()))
    paths = [previous/name for name in ('tracked-service.status', 'input.sha256', 'manifest.sha256',
        'completed-results.sha256')]
    paths += [previous/line.split(None, 1)[1] for line in (previous/'completed-results.sha256').read_text().splitlines()]
    support.freeze(root, 'predecessor.sha256', paths)
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit='+unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(root/'runner.sh'), '--inside']
    config = dict(root=str(root), candidate='foreground-pressure', revision=REVISION, unit=unit,
        binary_sha256=sha, predecessor=str(previous), qualification_only=qualification,
        argv=argv, no_new_control=True, no_stop_request=True, **settings)
    identity(root, config, workload, qualification)
    (root/'candidate.json').write_text(json.dumps(config, indent=2)+'\n')
    for name in ('pressure_endpoint.py', 'test_pressure_endpoint.py'):
        shutil.copy2((HERE if initial else previous)/name, root/name)
    support.freeze(root, 'input.sha256', [p for p in root.iterdir() if p.is_file()])
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=root)
    command('bash', '-n', str(root/'runner.sh')); subprocess.run(argv, check=True)
    value = dict(root=str(root), unit=unit, binary_sha256=sha, **settings)
    with (previous/'next-run.json').open('x') as out: json.dump(value, out, indent=2)
    print(json.dumps(value, indent=2), flush=True); return value


def report(root, workload):
    completed(root, workload, False); reports = finish.reports
    analysis = reports.compare_fold_policy.analyze(root, allow_elastic=True)
    reports.check_report_inputs(arm(workload, False), analysis)
    require(not analysis['emitted_transient_profile_checks']['violations'], 'transient memory violation')
    topology = finish.geometry.analyze(root); finish.validate_geometry(topology)
    widths = finish.effective_k.analyze(root, topology)
    sharing = reports.analyze_cache_sharing.analyze(root)
    shared = json.loads((root/'shared-cache.json').read_text())
    text = reports.report_text('Foreground pressure coalescing '+workload+'-on', arm(workload, False),
        analysis, sharing, shared, topology, widths)
    text += ('\nExisting controls: v9 E125,842tx/s, load3,674,290/s, HWM7.914925GiB, '
        'scan5.43runs/7.57pages/1.84waves, workload writes444.864841GiB and CPU123.934350us/tx; '
        'v8 E125,029tx/s, load3,673,560/s, HWM7.972771GiB, '
        'workload writes417.513466GiB and CPU123.849350us/tx; '
        'v7 E125,804tx/s, load3,679,720/s, HWM7.868984GiB; '
        'v5 mixed489,123tx/s, load3,551,300/s, HWM8.147221GiB. Same memory, clients, FPR target, '
        'sharing and WAL mode, but independent request seeds and realized topology. This is a '
        'version comparison, not a paired-seed isolated ablation or statistical repetition. '
        'Historical E169,158tx/s used an older loader/fold policy. No new control was run.\n')
    log = (root/'run.log').read_text()
    telemetry = dict(scope='whole-process, including load and cleanup',
        completed_optional_jobs=[dict(re.findall(r'([\w-]+)=([^\s]+)', line))
            for line in log.splitlines() if '[optional-compaction-io]' in line],
        pressure_funded_claims=sum('[scan-fold-policy]' in line and 'pressure-funded=1' in line
            for line in log.splitlines()),
        same_tier_claims=[dict(re.findall(r'([\w-]+)=([^\s]+)', line))
            for line in log.splitlines() if '[scan-fold-policy]' in line and 'same-tier=1' in line],
        completed_same_tier_jobs=[dict(re.findall(r'([\w-]+)=([^\s]+)', line))
            for line in log.splitlines() if '[tiering] same-tier route conservation out=' in line])
    artifacts = []
    for name, value in (('standalone-analysis.json', analysis), ('geometry.json', topology),
        ('live-run-effective-k.json', widths), ('sharing-analysis.json', sharing),
        ('pressure-analysis.json', telemetry)):
        reports.save_json(root/name, value); artifacts.append(root/name)
    reports.immutable(root/'RESULTS.md', text.encode()); artifacts.append(root/'RESULTS.md')
    snapshot = root/'analysis-tools'; snapshot.mkdir(exist_ok=True)
    sources = [pathlib.Path(__file__).resolve(), HERE/'test_pressure_endpoint.py',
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
    config = json.loads((qualified/'candidate.json').read_text()); identity(qualified, config, 'E', True)
    previous = qualified
    try:
        publish(root, 'NATIVE_E_QUALIFICATION', qualification=str(previous), unit=config['unit'])
        followup.wait_inactive(config['unit'], previous/'tracked-service.status')
        results = []
        for workload, qualification in (('E', False), ('M1', True), ('M1', False)):
            successor = launch(previous, workload, qualification); previous = pathlib.Path(successor['root'])
            publish(root, 'NATIVE_QUALIFICATION' if qualification else 'FULL_RUNNING', successor=successor)
            followup.wait_inactive(successor['unit'], previous/'tracked-service.status')
            completed(previous, workload, qualification)
            if not qualification:
                publish(root, 'REPORTING', successor=successor); report(previous, workload); results.append(successor)
        publish(root, 'COMPLETE', results=results)
    except Exception as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False); raise


def start():
    qualified = launch(); qroot = pathlib.Path(qualified['root'])
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-pressure-followup.20260924.', dir='/home/ubuntu'))
    unit = 'axiom-ycsb-eval-static-pressure-followup-'+root.name.rsplit('.', 1)[1].replace('_', '-')+'.service'
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit='+unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        sys.executable, '-B', str(qroot/'pressure_endpoint.py'), '--continue', str(root), str(qroot)]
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
    elif args.report:
        path = args.report.resolve(); report(path, json.loads((path/'candidate.json').read_text())['workload'])
    else: continuation(*(p.resolve() for p in args.continuation))
