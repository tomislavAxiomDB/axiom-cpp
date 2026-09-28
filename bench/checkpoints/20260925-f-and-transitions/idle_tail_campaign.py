#!/usr/bin/env python3
"""Wait for the current comparison, qualify bounded-tail retention, run one5B arm."""
import argparse
import fcntl
import json
import pathlib
import shutil
import subprocess
import sys
import tempfile
import time

import build_phases
import locality_campaign as locality
import qualify_idle_tail
import report_phases
import transition_campaign as base
import transition_inputs

HERE = pathlib.Path(__file__).resolve().parent
CURRENT = qualify_idle_tail.REFERENCE
PREVIOUS = CURRENT / 'runs/splinter-0kljrx8r'
CURRENT_UNIT = 'axiom-ycsb-eval-static-locality-queue-0kljrx8r.service'
POLICY = 'retain-bounded'


def configure():
    locality.configure()
    original = transition_inputs.axiom_runner
    transition_inputs.axiom_runner = lambda: transition_inputs.replace_once(
        original(), '-p "axiom.page_cache_share_pipeline=$sharing"',
        '-p "axiom.page_cache_share_pipeline=$sharing" -p axiom.page_cache_idle_tail_policy=' + POLICY)


def save(path, value):
    with path.open('x') as out:
        out.write(json.dumps(value, indent=2) + '\n')


def ready():
    s = json.loads((CURRENT / 'status.json').read_text())
    if s['state'] == 'HALTED':
        raise RuntimeError('predecessor campaign halted; no implicit retry or stop')
    return (s['state'] == 'LOCALITY_COMPLETE' and
            base.command('systemctl', '--user', 'show', CURRENT_UNIT,
                         '-p', 'MainPID', '--value').strip() == '0')


def continuation(root):
    assert not (root / 'status.json').exists(), 'automatic restart forbidden'
    try:
        base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        base.publish(root, 'WAITING_FOR_EXISTING_COMPARISON', predecessor=str(CURRENT),
                     benchmark_stop=False, policy=POLICY)
        while not ready():
            time.sleep(20)
        base.completed(PREVIOUS)
        base.command('sha256sum', '--check', '--quiet', 'comparison-results.sha256', cwd=CURRENT)
        with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            build_phases.no_measurement()
            assert shutil.disk_usage(root).free >= 1024 * 2**20, 'durable build/results headroom'
            bundle = qualify_idle_tail.qualify(root)
        # One candidate, existing controls. No competitor tuning or reruns.
        configure()
        result, candidate = base.launch_arm(root, bundle, 'axiom-on', PREVIOUS)
        base.publish(root, 'RUNNING', active=candidate, idle_tail_policy=POLICY)
        base.wait_inactive(result, candidate['unit'])
        base.publish(root, 'REPORTING', result=str(result))
        text = (result / 'run.log').read_text()
        assert 'idle_tail_policy=retain-bounded' in text, 'wrong measured policy'
        # Activation is an outcome: an ineligible full tail is not fabricated
        # into a successful retention experiment merely because a flag is on.
        activation = '[pipeline-cache] idle-write-tail retained reservation_bytes=' in text
        report = report_phases.report(result, 'axiom-retain-bounded')
        subprocess.run([sys.executable, '-B', root / 'report_locality.py', result], check=True)
        reports = []
        for name in ('axiom-on', 'axiom-off'):
            old = CURRENT / 'runs' / (name + '-0kljrx8r')
            base.command('sha256sum', '--check', '--quiet', 'analysis-results.sha256', cwd=old)
            reports.append(json.loads((old / 'transition-analysis.json').read_text()))
        reports.append(report)
        locality.compare(root, reports)
        save(root / 'candidate-result.json', dict(state='MEASURED', result=str(result),
             retained_tail_exercised=activation, policy=POLICY,
             acceptance='requires review of throughput, latency, memory, load and cleanup versus existing controls',
             record_cache_implemented=False, live_reservation_shrink_implemented=False))
        base.publish(root, 'CANDIDATE_MEASURED', results=str(root / 'RESULTS.md'),
                     retained_tail_exercised=activation, improvement_not_automatically_claimed=True,
                     remaining='Assess candidate, resolve negative evidence, continue parent evaluation')
    except BaseException as error:
        base.publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


def start():
    assert not (HERE / 'idle-tail-launch.json').exists(), 'candidate already queued'
    launch = json.loads((CURRENT / 'launch.json').read_text())
    assert launch['unit'] == CURRENT_UNIT and launch['records'] == 5000000000
    state = json.loads((CURRENT / 'status.json').read_text())
    assert state['state'] in ('RUNNING', 'REPORTING', 'LOCALITY_COMPLETE'), state
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-idle-tail.20260925.', dir='/home/ubuntu'))
    (root / 'runs').mkdir()
    for name in ('idle_tail_campaign.py', 'qualify_idle_tail.py', 'test_idle_tail_campaign.py',
                 'idle-tail-policy.md', 'locality_campaign.py', 'LOCALITY.md', 'build_phases.py',
                 'transition_campaign.py', 'transition_inputs.py', 'check_phase_predecessor.py',
                 'validate_phases.py', 'report_phases.py', 'report_locality.py', 'phase_progress.py',
                 'reclaim_transition_scratch.py', 'test_phase_native.cc'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(HERE / 'idle-tail-policy.md', root / 'TRANSITIONS.md')
    sources = qualify_idle_tail.source_hashes()
    save(root / 'source-hashes.json', sources)
    # Retain all changed implementation/test files and a full path/hash ledger;
    # the source repo itself is already on persistent root storage.
    for name in ('include/database.h', 'include/pipeline_cache_policy.h', 'src/database.cpp',
                 'src/database_cache.cpp', 'tests/test_shared_pipeline_cache.cpp',
                 'tests/test_shared_page_cache.cpp', 'CMakeLists.txt',
                 'third_party/YCSB-cpp/axiom/axiom_db.cc'):
        target = root / 'source' / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(build_phases.REPO / name, target)
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-eval-static-idle-tail-queue-' + tag + '.service'
    config = dict(root=str(root), unit=unit, predecessor_campaign=str(CURRENT),
                  predecessor=str(PREVIOUS), policy=POLICY, records=5000000000,
                  schedule=locality.SCHEDULE, seed=locality.SEED,
                  authorization='User2026-09-25: gate the discussed bounded retention policy and test it',
                  no_stop_request=True, no_new_control=True, parent_evaluation_complete=False)
    save(root / 'launch.json', config)
    base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    save(HERE / 'idle-tail-launch.json', config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', str(root / 'idle_tail_campaign.py'), '--continue', str(root)], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    action = p.add_mutually_exclusive_group(required=True)
    action.add_argument('--launch', action='store_true')
    action.add_argument('--continue', dest='resume', type=pathlib.Path)
    args = p.parse_args()
    start() if args.launch else continuation(args.resume.resolve())
