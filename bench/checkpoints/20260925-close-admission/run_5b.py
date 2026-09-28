#!/usr/bin/env python3
"""One fresh 5B + 1B mixed/off close-admission verification; no retry or stop."""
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

REPO = pathlib.Path('/home/ubuntu/axiom-rolling-oversized')
HERE = REPO / 'bench/checkpoints/20260925-close-admission'
PRIOR_TOOLS = HERE.parent / '20260924-relative-sizing'
sys.path.insert(0, str(PRIOR_TOOLS))
import prepare
import finish
import followup
import sharing_ablation
from shared_followup import publish

PREVIOUS = pathlib.Path('/home/ubuntu/axiom-v10-m1-off.20260924.h33245gg')
SHA = '40152fdd419176f6c6fa505a1a33c36aa39fd32ab316c718c5b1a2974103366f'
ARM = dict(workload='M1', records=5_000_000_000, operations=1_000_000_000, sharing=False)
require, command, digest = prepare.require, prepare.command, prepare.digest
support, campaign, reports = prepare.support, prepare.campaign, finish.reports


def close_observation(log):
    # BeginShutdown executes before this first Cleanup record. Optional claim
    # records are emitted while holding the same mutex as the close boundary.
    marker = '[axiom-write-stalls] phase=foreground'
    require(log.count(marker) == 1, 'missing or ambiguous close boundary')
    before, after = log.split(marker)
    return dict(boundary=marker,
        optional_admissions_before_close=before.count('[scan-fold-policy]'),
        optional_admissions_after_close=after.count('[scan-fold-policy]'),
        cleanup_io=[dict(re.findall(r'([\w-]+)=([^\s]+)', line))
                    for line in after.splitlines() if '[axiom-io-cleanup]' in line])


def identity(root):
    config = json.loads((root / 'candidate.json').read_text())
    expected = dict(root=str(root), candidate='close-admission', revision='v10-close',
        binary_sha256=SHA, predecessor=str(PREVIOUS), qualification_only=False, **ARM)
    require(root.resolve() == root and all(config.get(k) == v for k, v in expected.items()),
            'wrong close candidate')
    require(config.get('sharing') is False and config.get('qualification_only') is False and
            config['unit'].startswith('axiom-ycsb-eval-static-close-5b-off-') and
            config['unit'].endswith('.service'), 'wrong mode or service')
    require(digest(root / 'ycsb') == SHA and
            digest(root / 'runner.sh') == digest(PREVIOUS / 'runner.sh'), 'engine/runner changed')
    return config


def report(root):
    config = identity(root)
    campaign.SHA = SHA
    campaign.verify_completed(root, config['unit'], ARM)
    command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=PREVIOUS)
    observation = close_observation((root / 'run.log').read_text())
    reports.save_json(root / 'close-admission.json', observation)
    require(observation['optional_admissions_after_close'] == 0, 'optional work admitted after close')
    analysis = reports.compare_fold_policy.analyze(root, allow_elastic=False)
    reports.check_report_inputs(ARM, analysis)
    require(not analysis['emitted_transient_profile_checks']['violations'], 'transient memory violation')
    topology = finish.geometry.analyze(root)
    finish.validate_geometry(topology)
    widths = finish.effective_k.analyze(root, topology)
    sharing = reports.analyze_cache_sharing.analyze(root)
    shared = json.loads((root / 'shared-cache.json').read_text())
    require(shared.get('sharing_enabled') is False and shared.get('charged_peak_loan_bytes') == 0,
            'unexpected cache borrowing')
    baseline = json.loads((PREVIOUS / 'standalone-analysis.json').read_text())
    reports.check_report_inputs(ARM, baseline)
    text = reports.report_text('Close-admission mixed sharing OFF', ARM, analysis,
                               sharing, shared, topology, widths)
    text += ('\nExisting reference: ' + str(PREVIOUS) +
        '\nSame frozen runner and settings, new qualified close-admission engine. '
        'Independent random streams/topologies; not a paired-seed or statistical claim. '
        'No new control. Required work and previously admitted jobs may finish during '
        'close; zero cleanup I/O is NOT required.\n\n' +
        '```json\n' + json.dumps(observation, indent=2) + '\n```\n')
    rows = [(name, baseline['metrics'][name], analysis['metrics'][name]) for name in
        ('Load throughput(ops/sec)', 'Run throughput(ops/sec)', 'Run cleanup(sec)')]
    rows += [(name, baseline[key], analysis[key]) for name, key in (
        ('Mixed including cleanup tx/s', 'throughput_including_cleanup_ops_s'),
        ('Whole-process HWM GiB', 'peak_process_RSS_GiB'),
        ('Workload CPU us/tx', 'workload_cpu_us_per_operation'))]
    text += '\n| Metric | Previous | Candidate |\n|---|---:|---:|\n'
    text += '\n'.join(f'| {name} | {old:,.6f} | {new:,.6f} |' for name, old, new in rows) + '\n'
    artifacts = [root / 'close-admission.json']
    for name, value in (('standalone-analysis.json', analysis), ('geometry.json', topology),
                        ('live-run-effective-k.json', widths), ('sharing-analysis.json', sharing)):
        reports.save_json(root / name, value)
        artifacts.append(root / name)
    reports.immutable(root / 'RESULTS.md', text.encode())
    artifacts.append(root / 'RESULTS.md')
    snapshot = root / 'analysis-tools'
    snapshot.mkdir(exist_ok=True)
    for source in [pathlib.Path(__file__).resolve(), pathlib.Path(finish.__file__),
        pathlib.Path(finish.geometry.__file__), pathlib.Path(finish.effective_k.__file__),
        pathlib.Path(reports.__file__), pathlib.Path(campaign.__file__), pathlib.Path(support.__file__),
        pathlib.Path(reports.compare_fold_policy.__file__), pathlib.Path(reports.analyze_cache_sharing.__file__),
        REPO / 'bench/analyze_ycsb_interval.py']:
        target = snapshot / source.name
        reports.immutable(target, source.read_bytes())
        artifacts.append(target)
    support.freeze(root, 'analysis-results.sha256', artifacts)
    for name in ('input.sha256', 'manifest.sha256', 'completed-results.sha256', 'analysis-results.sha256'):
        command('sha256sum', '--check', '--quiet', name, cwd=root)


def launch():
    require(not (HERE / 'launch.json').exists(), 'already launched; inspect tracked identity')
    require(shutil.disk_usage('/home/ubuntu').free >= (768 + 300) * 2**20, 'root evidence headroom')
    old = sharing_ablation.completed(PREVIOUS, 'M1')
    command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=PREVIOUS)
    require(support.live('axiom-ycsb-eval-static-v10-sharing-off-pf873ywp.service') ==
            dict(MainPID='0', ActiveState='inactive'), 'old continuation active')
    qualified = json.loads((HERE / 'qualified-close-attempt2-result.json').read_text())
    require(qualified['gates'] == 53 and qualified['ycsb_sha256'] == SHA and
            digest(prepare.BUILD / 'ycsb') == SHA, 'wrong qualified binary')
    require(prepare.qualify.sources() == json.loads(
        (HERE / 'qualified-close-attempt2-sources.json').read_text()), 'qualified source changed')
    command('git', 'diff', '--check', cwd=REPO)
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-close-m1-off.20260925.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-eval-static-close-5b-off-' + tag + '.service'
    reporter_unit = 'axiom-ycsb-eval-static-close-report-' + tag + '.service'
    for name in ('runner.sh', 'validate.py', 'verify_cache_mode.py', 'verify_full_cache.py',
                 'verify_fold_policy.py', 'verify_workspace.py', 'sample_process_system_io.sh',
                 'stop_tracked_ycsb_run.sh', 'progress.py'):
        os.link(PREVIOUS / name, root / name)
    for source, name in ((prepare.BUILD / 'ycsb', 'ycsb'),
        (prepare.BUILD / 'CMakeCache.txt', 'build-config.txt'),
        (HERE / 'qualified-close-attempt2-gates.log', 'qualified-gates.log'),
        (HERE / 'qualified-close-attempt2-sources.json', 'qualified-sources.json'),
        (HERE / 'qualified-close-attempt2-result.json', 'qualified-result.json'),
        (HERE / 'README.md', 'decision-record.md'), (HERE / 'run_5b.py', 'run_5b.py')):
        shutil.copy2(source, root / name)
    (root / 'source-commit.txt').write_text(command('git', 'rev-parse', 'HEAD', cwd=REPO) + '\n')
    command('git', 'archive', '--format=tar.gz', '--output=' + str(root / 'source.tar.gz'), 'HEAD', cwd=REPO)
    with (root / 'source.patch').open('xb') as out:
        subprocess.run(['git', 'diff', '--binary', 'HEAD'], cwd=REPO, stdout=out, check=True)
    extras = subprocess.check_output(['git', 'ls-files', '--others', '--exclude-standard', '-z',
        'src', 'include', 'tests', 'docs', 'bench/checkpoints/20260924-relative-sizing',
        'bench/checkpoints/20260925-close-admission'], cwd=REPO)
    with (root / 'source-additions.tar.gz').open('xb') as out:
        subprocess.run(['tar', '-czf', '-', '--null', '-T', '-'], cwd=REPO, input=extras, stdout=out, check=True)
    env = dict(unit=unit, workload='M1', records=str(ARM['records']), sharing='false',
        expected_binary_sha256=SHA, implementation_version='V39-v10-close-admission',
        predecessor=str(PREVIOUS), prior_unit=old['unit'], prior_service_pid=old['service_pid'],
        prior_service_ticks=old['service_start_ticks'], prior_ycsb_pid=old['ycsb_pid'],
        prior_ycsb_ticks=old['ycsb_start_ticks'], predecessor_terminal_kind='completed')
    (root / 'run-identity.env').write_text(''.join(f'{k}={shlex.quote(v)}\n' for k, v in env.items()))
    paths = [PREVIOUS / name for name in ('tracked-service.status', 'input.sha256',
        'manifest.sha256', 'completed-results.sha256')]
    paths += [PREVIOUS / line.split(None, 1)[1] for line in
              (PREVIOUS / 'completed-results.sha256').read_text().splitlines()]
    support.freeze(root, 'predecessor.sha256', paths)
    argv = ['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=TimeoutStopSec=30s',
        '--property=LimitNOFILE=1048576',
        f'--property=ExecStopPost=/usr/bin/bash {root}/runner.sh --restore-after-stop',
        '/usr/bin/bash', str(root / 'runner.sh'), '--inside']
    config = dict(root=str(root), candidate='close-admission', revision='v10-close',
        unit=unit, reporter_unit=reporter_unit, binary_sha256=SHA, predecessor=str(PREVIOUS),
        qualification_only=False, argv=argv, no_stop_request=True,
        authorization='User 2026-09-25: run the proposed fresh5B plus1B mixed/off close test.', **ARM)
    (root / 'candidate.json').write_text(json.dumps(config, indent=2) + '\n')
    identity(root)
    support.freeze(root, 'input.sha256', [p for p in root.iterdir() if p.is_file()])
    command('sha256sum', '--check', '--quiet', 'input.sha256', cwd=root)
    command('bash', '-n', str(root / 'runner.sh'))
    # All raw-device identity/ownership/lock/discard/permission guards remain
    # inside the exact previously used runner; this launcher adds no bypass.
    subprocess.run(argv, check=True)
    with (HERE / 'launch.json').open('x') as out:
        json.dump(config, out, indent=2)
    print(json.dumps(config, indent=2), flush=True)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + reporter_unit,
        '--property=Type=exec', '--property=KillMode=control-group', sys.executable, '-B',
        str(root / 'run_5b.py'), '--follow', str(root)], check=True)


def monitor(root):
    config = identity(root)
    require(not (root / 'status.json').exists(), 'no automatic reporter retry')
    try:
        publish(root, 'FULL_RUNNING', unit=config['unit'], records=ARM['records'], operations=ARM['operations'])
        followup.wait_inactive(config['unit'], root / 'tracked-service.status')
        publish(root, 'REPORTING', unit=config['unit'])
        report(root)
        publish(root, 'COMPLETE', unit=config['unit'], results=str(root / 'RESULTS.md'))
    except Exception as error:
        publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    choice = parser.add_mutually_exclusive_group(required=True)
    choice.add_argument('--launch', action='store_true')
    choice.add_argument('--follow', type=pathlib.Path)
    choice.add_argument('--report', type=pathlib.Path)
    args = parser.parse_args()
    if args.launch: launch()
    elif args.follow: monitor(args.follow.resolve())
    else: report(args.report.resolve())
