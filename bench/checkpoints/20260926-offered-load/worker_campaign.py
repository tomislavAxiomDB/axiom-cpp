#!/usr/bin/env python3
"""Frozen worker-only extension of completed offered curves; no engine rebuild."""
import argparse
import fcntl
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

import offered_campaign as c

HERE = pathlib.Path(__file__).resolve().parent
BASELINE = pathlib.Path('/home/ubuntu/axiom-offered-resume.20260926.nvzgpgtk')
PRIOR_ROOT = pathlib.Path('/home/ubuntu/axiom-offered-curves.20260926.hh85prv6')
PREVIOUS = PRIOR_ROOT / 'm1.m1-hh85prv6/runs/splinter-m1-hh85prv6'
OLD_ROCKS = PRIOR_ROOT / 'm1.m1-hh85prv6/runs/rocks-m1-hh85prv6'
COUNTS = (16, 32, 64)
OWN = ('worker_campaign.py', 'test_worker_tools.py', 'WORKERS.md')
QUAL_PROPS = pathlib.Path('/home/ubuntu/axiom-phase-build.20260925.vELRm6ee/build/qualification-production')
QUAL_SCHEDULE = 'C:2000,M1:3000,C:2000'
QUAL_RATES = [8000, 20000, 8000]


def child_path(root, workers, profile):
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    return root / f'w{workers}-{profile.lower()}.w{workers}-{profile.lower()}-{tag}'


def configure(root, profile, workers):
    assert workers in COUNTS
    c.configure(root, profile)
    axiom, rocks, splinter = c.inputs.axiom_runner, c.inputs.rocks_runner, c.inputs.splinter_runner
    def adjust(text, engine):
        text = c.inputs.replace_once(text, '--clients 96', f'--clients {workers}')
        if engine == 'splinter':
            text = c.inputs.replace_once(text, 'rmw=0; run_threads=96; normal_bg=16',
                                         f'rmw=0; run_threads={workers}; normal_bg=16')
        else:
            text = c.inputs.replace_once(text, '-threads 96 ', f'-threads {workers} ')
            text = c.inputs.replace_once(text, '-p runthreadcount=96 ', f'-p runthreadcount={workers} ')
            if engine == 'axiom':
                text = c.inputs.replace_once(text, r'threads=96\n', rf'threads={workers}\n')
        return text
    c.inputs.axiom_runner = lambda: adjust(axiom(), 'axiom')
    c.inputs.rocks_runner = lambda r: adjust(rocks(r), 'rocks')
    c.inputs.splinter_runner = lambda: adjust(splinter(), 'splinter')


def verify_baseline():
    c.base.command('sha256sum', '--check', '--quiet', 'comparison-results.sha256', cwd=BASELINE)
    assert json.loads((BASELINE / 'status.json').read_text())['state'] == 'OFFERED_INITIAL_COMPLETE'
    reports = json.loads((BASELINE / 'comparison.json').read_text())
    assert len(reports) == 6
    hashes = {}
    for report in reports:
        result = pathlib.Path(report['root'])
        c.base.completed(result)
        c.base.command('sha256sum', '--check', '--quiet', 'offered-analysis.sha256', cwd=result)
        assert report['complete']['valid'] and all(p['generator_qualified'] for p in report['phases'])
        h = report['complete']['offered_stream_hash']
        assert hashes.setdefault(report['profile'], h) == h
    return hashes


def properties(path):
    return dict(s.split('=', 1) for s in path.read_text().splitlines()
                if '=' in s and not s.lstrip().startswith('#'))


def qualify(root):
    """Worker-shape qualification, not new performance tuning or content rewrite."""
    c.build_phases.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        root.mkdir()
        scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-worker-qualification.', dir='/mnt/nvme1'))
        c.save(root / 'scratch.json', dict(path=str(scratch), disposable=True))
        env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_') and
               k not in ('MALLOC_CONF', 'MALLOC_ARENA_MAX', 'LD_PRELOAD', 'LD_LIBRARY_PATH')}
        env.update(TZ='UTC', LC_ALL='C', LD_LIBRARY_PATH=str(c.BUILD / 'bin'))
        import validate_offered
        hashes = []
        gates = {}
        for workers in COUNTS:
            for engine in ('axiom', 'rocks', 'splinter'):
                arm = 'axiom-on' if engine == 'axiom' else engine
                dest = root / f'{engine}-w{workers}'
                dest.mkdir()
                props = properties(QUAL_PROPS / (arm + '-phases/properties.txt'))
                props.update({'phase.schedule': QUAL_SCHEDULE, 'phase.seed': str(c.SEED),
                    'phase.output': str(dest / 'phases.jsonl'), 'offered.rates': ','.join(map(str, QUAL_RATES)),
                    'offered.arrivals': 'poisson', 'offered.queue_capacity': '65536',
                    'offered.key_domain': 'initial', 'recordcount': '10000000',
                    'threadcount': str(workers), 'loadthreadcount': '16', 'runthreadcount': str(workers)})
                arm_env = dict(env)
                if engine == 'axiom':
                    arm_env.update(properties(c.PREVIOUS / 'environment.txt'))
                    props.update({'axiom.dbpath': str(scratch / dest.name),
                        'axiom.page_cache_idle_tail_policy': 'drain',
                        'axiom.memory_samples_path': str(dest / 'memory-samples.tsv'),
                        'axiom.routing_samples_path': str(dest / 'routing-samples.tsv')})
                elif engine == 'rocks':
                    props['rocksdb.dbname'] = str(scratch / dest.name)
                else:
                    props['splinterdb.dbpath'] = str(scratch / (dest.name + '.db'))
                config = dest / 'properties.txt'
                with config.open('x') as out:
                    out.write(''.join(f'{k}={v}\n' for k, v in sorted(props.items())))
                binding = {'axiom': 'axiom', 'rocks': 'rocksdb', 'splinter': 'splinterdb'}[engine]
                argv = [str(c.BUILD / 'bin' / engine), '-db', binding, '-P', str(config), '-load', '-run']
                c.save(dest / 'command.json', argv)
                c.save(dest / 'environment.json', {k: v for k, v in arm_env.items()
                    if k.startswith(('AXIOM_', 'MALLOC_', 'LD_')) or k in ('TZ', 'LC_ALL')})
                c.base.publish(root.parent, 'QUALIFYING', engine=engine, workers=workers,
                               result=str(dest), no_performance_claim=True)
                with (dest / 'run.log').open('x') as out:
                    child = subprocess.Popen(argv, stdout=out, stderr=subprocess.STDOUT, env=arm_env)
                    c.save(dest / 'process.json', dict(pid=child.pid, started_utc=c.base.utc(),
                        start_ticks=pathlib.Path('/proc', str(child.pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]))
                    assert child.wait() == 0, dest
                data = validate_offered.check_metrics(dest / 'phases.jsonl', 10000000, QUAL_SCHEDULE,
                                                       workers, QUAL_RATES)
                assert data['config']['load_clients'] == 16
                data['native'] = validate_offered.native.check_native((dest / 'run.log').read_text(),
                    engine, False, engine == 'axiom', data)
                c.save(dest / 'summary.json', data)
                hashes.append(data['complete']['offered_stream_hash'])
                gates[dest.name] = 'PASS'
        assert len(set(hashes)) == 1, 'worker-count-dependent offered stream'
        c.save(root / 'qualification-result.json', dict(state='QUALIFIED', gates=gates,
            offered_stream_hash=hashes[0], scope='worker plumbing/accounting, not5B performance'))
        c.base.freeze(root, 'qualified-artifacts.sha256', sorted(p for p in root.rglob('*') if p.is_file()))


def continuation(root):
    assert not (root / 'status.json').exists(), 'no automatic restart/retry'
    try:
        c.base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        expected_hashes = verify_baseline()
        c.verify_gate()
        qualify(root / 'worker-qualification')
        c.base.command('sha256sum', '--check', '--quiet', 'qualified-artifacts.sha256',
                       cwd=root / 'worker-qualification')
        previous, last_rocks = PREVIOUS, OLD_ROCKS
        reports = []
        for workers in COUNTS:
            for profile in c.GRIDS:
                child = child_path(root, workers, profile)
                configure(child, profile, workers)
                for arm in c.ORDER:
                    c.base.completed(previous)
                    if arm == 'rocks':
                        c.reclaim.OLD = last_rocks
                        c.reclaim.DATA = pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.' + last_rocks.name + '/db')
                        c.reclaim.main(child / 'retired-rocks-scratch.json')
                        assert shutil.disk_usage('/mnt/nvme1').free >= 1536 * 2**30, 'Rocks scratch headroom'
                    result, identity = c.base.launch_arm(child, root / 'bundle', arm, previous)
                    c.base.publish(root, 'RUNNING', workers=workers, profile=profile, arm=arm, active=identity)
                    c.base.wait_inactive(result, identity['unit'])
                    c.base.publish(root, 'REPORTING', workers=workers, profile=profile, arm=arm, result=str(result))
                    report = c.report_offered.report(result, arm)
                    assert report['complete']['offered_stream_hash'] == expected_hashes[profile]
                    reports.append(dict(workers=workers, profile=profile, **report))
                    c.base.freeze(result, 'offered-analysis.sha256',
                                  [result / 'OFFERED-RESULTS.md', result / 'offered-intervals.jsonl'])
                    previous = result
                    if arm == 'rocks':
                        last_rocks = result
        c.save(root / 'comparison.json', reports)
        c.base.freeze(root, 'comparison-results.sha256', [root / 'comparison.json'])
        c.base.publish(root, 'WORKER_SWEEP_COMPLETE', comparison=str(root / 'comparison.json'),
            reused_96_worker_comparison=str(BASELINE / 'comparison.json'),
            remaining='analysis, memory frontier, variable records, aging, correctness and repetitions')
    except BaseException as error:
        c.base.publish(root, 'HALTED', error=repr(error), automatic_retry=False, benchmark_stop=False)
        raise


def launch():
    marker = HERE / 'worker-launch.json'
    assert not marker.exists(), 'already launched'
    c.build_phases.no_measurement()
    verify_baseline()
    c.verify_gate()
    # Prior six arms produced roughly400MiB of non-shared evidence. Reserve
    #1800MiB for18 new arms plus1024MiB free; per-arm guard remains in force.
    assert shutil.disk_usage('/home/ubuntu').free >= 2824 * 2**20, 'worker queue evidence headroom'
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-offered-workers.20260926.', dir='/home/ubuntu'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-').lower()
    for name in c.SUPPORT:
        shutil.copy2(c.TOOLS / name, root / name)
    for name in (*c.OWN, *OWN):
        shutil.copy2(HERE / name, root / name)
    bundle = root / 'bundle'
    (bundle / 'bin').mkdir(parents=True)
    for path in (PRIOR_ROOT / 'bundle/bin').iterdir():
        os.link(path, bundle / 'bin' / path.name)
    for name in ('build-result.json', 'qualification-result.json'):
        shutil.copy2(PRIOR_ROOT / 'bundle' / name, bundle / name)
    c.base.freeze(bundle, 'qualified-artifacts.sha256', sorted(p for p in bundle.rglob('*') if p.is_file()))
    for workers in COUNTS:
        for profile in c.GRIDS:
            child = child_path(root, workers, profile)
            (child / 'runs').mkdir(parents=True)
            for name in (*c.SUPPORT, *c.OWN, *OWN):
                os.link(root / name, child / name)
            os.link(root / 'offered_progress.py', child / 'phase_progress.py')
            os.link(root / 'WORKERS.md', child / 'TRANSITIONS.md')
            c.save(child / 'profile.json', dict(profile=profile, rates=c.GRIDS[profile],
                workers=workers, load_workers=16, records=5000000000, seed=c.SEED, parent=str(root)))
            c.base.freeze(child, 'campaign-inputs.sha256', sorted(p for p in child.iterdir() if p.is_file()))
    unit = 'axiom-ycsb-offered-workers-' + tag + '.service'
    config = dict(root=str(root), unit=unit, workers=COUNTS, grids=c.GRIDS, order=c.ORDER,
                  predecessor=str(PREVIOUS), reused_96=str(BASELINE), no_stop_request=True,
                  authorization='2026-09-23 comprehensive evaluation Stage3', parent_evaluation_complete=False)
    c.save(root / 'launch.json', config)
    with (root / 'offline-tests.log').open('x') as out:
        subprocess.run([sys.executable, '-B', root / 'test_worker_tools.py'], stdout=out,
                       stderr=subprocess.STDOUT, check=True)
    c.base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    c.save(marker, config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', root / 'worker_campaign.py', '--continue', root], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument('--launch', action='store_true')
    group.add_argument('--continue', dest='resume', type=pathlib.Path)
    args = parser.parse_args()
    launch() if args.launch else continuation(args.resume.resolve())
