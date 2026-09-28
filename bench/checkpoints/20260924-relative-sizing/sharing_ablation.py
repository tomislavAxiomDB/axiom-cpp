#!/usr/bin/env python3
"""User-requested v10 E-off -> M1-off, reusing the exact measured ON binary.

No engine/driver changes, qualification rerun, control beyond these two arms,
automatic retry, or benchmark stop. Every arm starts from a fresh 5B load.
"""
import argparse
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
import finish
import followup
from shared_followup import publish

SHA = 'ac433c1dd11fb631fe87ca43c4e233628657960b8f8a8b81bf8918ca0bbb2796'
REVISION = 'foreground-pressure-sibling-v10'
REFERENCES = {
    'E': pathlib.Path('/home/ubuntu/axiom-pressure-e-5b.20260924.s2a1pdit'),
    'M1': pathlib.Path('/home/ubuntu/axiom-pressure-m1-5b.20260924.ddn7her8'),
}
INITIAL = REFERENCES['M1']
PREVIOUS_COORDINATOR = pathlib.Path('/home/ubuntu/axiom-pressure-followup.20260924.uv_xkziv')
PREVIOUS_UNIT = 'axiom-ycsb-eval-static-pressure-followup-uv-xkziv.service'
EXPECTED_INITIAL = dict(unit='axiom-ycsb-eval-static-pressure-m1-5b-ddn7her8.service',
    service_pid='3131293', service_start_ticks='69761179', ycsb_pid='3131542',
    ycsb_start_ticks='69767672', wrapper_pid='3131539', started_utc='2026-09-24T22:00:10Z')
MARKER = ('optional_pressure=foreground_scan_get_write optional_io=prequeue_workspace_share '
          'optional_runtime_cost=direct_foreground same_tier_scans=complete_substantial_cohort')
require, command, digest = prepare.require, prepare.command, prepare.digest
support, campaign, reports = prepare.support, prepare.campaign, finish.reports


def arm(workload, sharing=False):
    require(workload in REFERENCES and type(sharing) is bool, 'explicit E/M1 and boolean cache mode')
    return dict(workload=workload, records=5_000_000_000,
        operations=200_000_000 if workload == 'E' else 1_000_000_000, sharing=sharing)


def reference_completed(workload):
    root = REFERENCES[workload]
    config = json.loads((root/'candidate.json').read_text())
    expected = dict(root=str(root), candidate='foreground-pressure', revision=REVISION,
        qualification_only=False, binary_sha256=SHA, **arm(workload, True))
    require(all(config.get(k) == v for k, v in expected.items()) and
        config.get('sharing') is True and config.get('qualification_only') is False,
        'wrong v10 sharing-on reference')
    campaign.SHA = SHA
    status, _ = campaign.verify_completed(root, config['unit'], arm(workload, True))
    require(MARKER in (root/'run.log').read_text(), 'missing v10 reference policy')
    command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=root)
    return status


def initial_completed():
    status = reference_completed('M1')
    require(all(status.get(k) == v for k, v in EXPECTED_INITIAL.items()), 'initial process identity changed')
    require(support.live(PREVIOUS_UNIT) == dict(MainPID='0', ActiveState='inactive') and
        json.loads((PREVIOUS_COORDINATOR/'status.json').read_text()).get('state') == 'COMPLETE',
        'sharing-on continuation not complete')
    reference_completed('E')
    require('100% tests passed, 0 tests failed out of 52' in
        (INITIAL/'qualified-gates.log').read_text(), 'missing frozen v10 engine gates')
    require(digest(INITIAL/'runner.sh') == digest(REFERENCES['E']/'runner.sh'),
        'on references used different runners')
    return status


def identity(root, config, workload):
    expected = dict(root=str(root), candidate='pipeline-sharing-ablation', revision=REVISION,
        binary_sha256=SHA, qualification_only=False, sharing_on_reference=str(REFERENCES[workload]),
        no_stop_request=True, **arm(workload))
    require(all(config.get(k) == v for k, v in expected.items()) and
        config.get('sharing') is False and config.get('qualification_only') is False and
        config.get('no_stop_request') is True, 'wrong sharing-off identity')
    require(config.get('unit', '').startswith('axiom-ycsb-eval-static-v10-'+workload.lower()+'-off-')
        and config['unit'].endswith('.service'), 'wrong sharing-off unit')
    require(digest(root/'ycsb') == SHA and
        digest(root/'runner.sh') == digest(INITIAL/'runner.sh'), 'frozen engine/runner changed')
    if workload == 'E':
        require(config.get('predecessor') == str(INITIAL), 'wrong initial off predecessor')


def completed(root, workload):
    config = json.loads((root/'candidate.json').read_text())
    identity(root, config, workload)
    campaign.SHA = SHA
    status, _ = campaign.verify_completed(root, config['unit'], arm(workload))
    require(MARKER in (root/'run.log').read_text(), 'v10 policy missing in off arm')
    cache = json.loads((root/'shared-cache.json').read_text())
    require(cache.get('sharing_enabled') is False and cache.get('charged_peak_loan_bytes') == 0,
        'cache borrowing occurred in sharing-off arm')
    return status


def launch(previous=None, workload='E'):
    require(shutil.disk_usage('/home/ubuntu').free >= (768+300)*2**20, 'root evidence headroom')
    settings = arm(workload)
    if previous is None:
        require(workload == 'E', 'E-off must run first')
        previous = INITIAL
        old = initial_completed()
    else:
        require(workload == 'M1' and previous.resolve() == previous, 'only E-off -> M1-off requested')
        old = completed(previous, 'E')
        command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=previous)
    require(not (previous/'next-run.json').exists(), 'successor already exists')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-v10-'+workload.lower()+'-off.20260924.',
        dir='/home/ubuntu'))
    unit = 'axiom-ycsb-eval-static-v10-'+workload.lower()+'-off-'+root.name.rsplit('.', 1)[1].replace('_', '-')+'.service'
    for name in prepare.FILES:
        os.link(INITIAL/name, root/name)
    env = dict(unit=unit, workload=workload, records=str(settings['records']), sharing='false',
        expected_binary_sha256=SHA, implementation_version='V39-'+REVISION+'-sharing-off',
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
    config = dict(root=str(root), candidate='pipeline-sharing-ablation', revision=REVISION,
        unit=unit, binary_sha256=SHA, predecessor=str(previous), qualification_only=False,
        sharing_on_reference=str(REFERENCES[workload]), argv=argv, no_stop_request=True,
        authorization='User 2026-09-24: run a no-sharing arm on E and then mixed; retain v10.',
        **settings)
    identity(root, config, workload)
    (root/'candidate.json').write_text(json.dumps(config, indent=2)+'\n')
    for name in ('sharing_ablation.py', 'test_sharing_ablation.py'):
        shutil.copy2(pathlib.Path(__file__).resolve().parent/name, root/name)
    support.freeze(root, 'input.sha256', [p for p in root.iterdir() if p.is_file()])
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=root)
    command('bash', '-n', str(root/'runner.sh'))
    subprocess.run(argv, check=True)
    value = dict(root=str(root), unit=unit, binary_sha256=SHA, **settings)
    with (previous/'next-run.json').open('x') as out:
        json.dump(value, out, indent=2)
    print(json.dumps(value, indent=2), flush=True)
    return value


def report(root, workload):
    completed(root, workload)
    reference_completed(workload)
    analysis = reports.compare_fold_policy.analyze(root, allow_elastic=False)
    reports.check_report_inputs(arm(workload), analysis)
    require(not analysis['emitted_transient_profile_checks']['violations'], 'transient memory violation')
    topology = finish.geometry.analyze(root)
    finish.validate_geometry(topology)
    widths = finish.effective_k.analyze(root, topology)
    sharing = reports.analyze_cache_sharing.analyze(root)
    shared = json.loads((root/'shared-cache.json').read_text())
    baseline = json.loads((REFERENCES[workload]/'standalone-analysis.json').read_text())
    reports.check_report_inputs(arm(workload, True), baseline)
    text = reports.report_text('V10 '+workload+' sharing OFF', arm(workload), analysis,
        sharing, shared, topology, widths)
    text += ('\nEngineering-mechanism ablation, not a core TRLMap ablation. The only engine '
        'configuration difference is pipeline-cache sharing. Same frozen binary and runner; '
        'independently random-seeded requests and realized topology, not paired streams or '
        'a statistical repetition. Actual RSS is measured, not forced identical.\n'
        f'\nSharing-on reference: {REFERENCES[workload]}\nCommon SHA256: {SHA}\n')
    rows = [('Load inserts/s', baseline['metrics']['Load throughput(ops/sec)'], analysis['metrics']['Load throughput(ops/sec)']),
        ('Workload tx/s', baseline['metrics']['Run throughput(ops/sec)'], analysis['metrics']['Run throughput(ops/sec)']),
        ('Workload incl cleanup tx/s', baseline['throughput_including_cleanup_ops_s'], analysis['throughput_including_cleanup_ops_s']),
        ('Whole-process HWM GiB', baseline['peak_process_RSS_GiB'], analysis['peak_process_RSS_GiB']),
        ('Workload CPU us/tx', baseline['workload_cpu_us_per_operation'], analysis['workload_cpu_us_per_operation']),
        ('Workload device read GiB', baseline['workload_resources']['read_GiB'], analysis['workload_resources']['read_GiB']),
        ('Workload device write GiB', baseline['workload_resources']['write_GiB'], analysis['workload_resources']['write_GiB'])]
    text += '\n| Metric | Sharing ON | Sharing OFF |\n|---|---:|---:|\n'
    text += '\n'.join(f'| {label} | {on:,.6f} | {off:,.6f} |' for label, on, off in rows)+'\n'
    log = (root/'run.log').read_text()
    telemetry = dict(scope='whole process, including load and cleanup',
        completed_optional_jobs=[dict(re.findall(r'([\w-]+)=([^\s]+)', line))
            for line in log.splitlines() if '[optional-compaction-io]' in line],
        same_tier_claims=[dict(re.findall(r'([\w-]+)=([^\s]+)', line))
            for line in log.splitlines() if '[scan-fold-policy]' in line and 'same-tier=1' in line],
        completed_same_tier_jobs=[dict(re.findall(r'([\w-]+)=([^\s]+)', line))
            for line in log.splitlines() if '[tiering] same-tier route conservation out=' in line])
    artifacts = []
    for name, value in (('standalone-analysis.json', analysis), ('geometry.json', topology),
        ('live-run-effective-k.json', widths), ('sharing-analysis.json', sharing),
        ('pressure-analysis.json', telemetry)):
        reports.save_json(root/name, value)
        artifacts.append(root/name)
    reports.immutable(root/'RESULTS.md', text.encode())
    artifacts.append(root/'RESULTS.md')
    snapshot = root/'analysis-tools'
    snapshot.mkdir(exist_ok=True)
    sources = [pathlib.Path(__file__).resolve(), root/'test_sharing_ablation.py',
        pathlib.Path(finish.__file__), pathlib.Path(finish.geometry.__file__),
        pathlib.Path(finish.effective_k.__file__), pathlib.Path(reports.__file__),
        pathlib.Path(campaign.__file__), pathlib.Path(support.__file__),
        pathlib.Path(reports.compare_fold_policy.__file__), pathlib.Path(reports.analyze_cache_sharing.__file__),
        HERE.parents[2]/'bench/analyze_ycsb_interval.py']
    for source in sources:
        target = snapshot/source.name
        reports.immutable(target, source.read_bytes())
        artifacts.append(target)
    reports.immutable(root/'analysis-results.sha256', ''.join(
        f'{digest(p)}  {p}\n' for p in sorted(artifacts)).encode())
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256', 'analysis-results.sha256'):
        command('sha256sum', '--check', '--quiet', name, cwd=root)
    print(json.dumps(dict(validation='PASS', metrics=analysis['metrics'],
        HWM_GiB=analysis['peak_process_RSS_GiB'], parent_evaluation_complete=False), indent=2), flush=True)


def continuation(root, first):
    require(root.is_dir() and not (root/'status.json').exists(), 'no automatic restart')
    config = json.loads((first/'candidate.json').read_text())
    identity(first, config, 'E')
    try:
        results = []
        previous = first
        for workload in ('E', 'M1'):
            if workload == 'M1':
                previous = pathlib.Path(launch(previous, workload)['root'])
            config = json.loads((previous/'candidate.json').read_text())
            publish(root, 'FULL_RUNNING', workload=workload, sharing=False,
                successor=dict(root=str(previous), unit=config['unit'], **arm(workload)))
            followup.wait_inactive(config['unit'], previous/'tracked-service.status')
            publish(root, 'REPORTING', workload=workload, result=str(previous))
            report(previous, workload)
            results.append(str(previous))
        publish(root, 'COMPLETE', results=results)
    except Exception as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


def start():
    require(shutil.disk_usage('/home/ubuntu').free >= (768+2*220)*2**20,
        'two-arm root evidence headroom')
    first = launch()
    first_root = pathlib.Path(first['root'])
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-v10-sharing-off.20260924.', dir='/home/ubuntu'))
    unit = 'axiom-ycsb-eval-static-v10-sharing-off-'+root.name.rsplit('.', 1)[1].replace('_', '-')+'.service'
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit='+unit,
        '--property=Type=exec', '--property=KillMode=control-group',
        sys.executable, '-B', str(first_root/'sharing_ablation.py'), '--continue', str(root), str(first_root)]
    (root/'launch.json').write_text(json.dumps(dict(root=str(root), unit=unit,
        first=first, order=['E-off', 'M1-off'], argv=argv, no_stop_request=True), indent=2)+'\n')
    subprocess.run(argv, check=True)
    print(json.dumps(dict(continuation=str(root), unit=unit, first=first), indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument('--launch', action='store_true')
    choice.add_argument('--continue', dest='continuation', nargs=2, type=pathlib.Path)
    choice.add_argument('--report', type=pathlib.Path)
    args = parser.parse_args()
    if args.launch:
        start()
    elif args.report:
        path = args.report.resolve()
        report(path, json.loads((path/'candidate.json').read_text())['workload'])
    else:
        continuation(*(p.resolve() for p in args.continuation))
