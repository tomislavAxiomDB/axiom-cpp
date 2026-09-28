#!/usr/bin/env python3
"""Published-basis moving-popularity profile: qualify, then four serial5B arms."""
import argparse
import fcntl
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

import build_phases
import transition_campaign as base
import transition_inputs
import validate_phases
import report_phases
import reclaim_transition_scratch as reclaim

HERE = pathlib.Path(__file__).resolve().parent
PREVIOUS_CAMPAIGN = pathlib.Path('/home/ubuntu/axiom-burst-phases.20260925.lqc1bp_g')
PREVIOUS = PREVIOUS_CAMPAIGN / 'runs/splinter-lqc1bp-g'
QUALIFIED = pathlib.Path('/home/ubuntu/axiom-phase-build.20260925.vELRm6ee/build')
FIXED = pathlib.Path('/home/ubuntu/axiom-reachable-phases-on.20260925.mu1w25vt')
SCHEDULE = 'C:300000,C:300000,C:300000'
TINY = 'C:2000,C:2000,C:2000'
SEED = 2026092503
LOCALITY = {'phase.locality': 'zipfian-mirror', 'phase.locality.theta': '0.8',
            'phase.locality.directions': 'forward,reverse,forward',
            'phase.insert_budget': '0', 'requestdistribution': 'uniform',
            'readproportion': '1', 'updateproportion': '0', 'insertproportion': '0',
            'scanproportion': '0', 'readmodifywriteproportion': '0'}
ORIGINAL_AXIOM = transition_inputs.axiom_runner
ORIGINAL_ROCKS = transition_inputs.rocks_runner
ORIGINAL_SPLINTER = transition_inputs.splinter_runner


def require(ok, why):
    if not ok:
        raise ValueError(why)


def save(path, value):
    with path.open('x') as out:
        out.write(json.dumps(value, indent=2) + '\n')


def properties(path):
    return dict(s.split('=', 1) for s in path.read_text().splitlines()
                if '=' in s and not s.lstrip().startswith('#'))


def locality_runner(text):
    args = ' '.join('-p ' + k + '=' + v for k, v in LOCALITY.items()
                    if k != 'phase.insert_budget')
    return transition_inputs.replace_once(text, '-p phase.sample_ms=1000',
                                         '-p phase.sample_ms=1000 ' + args)


def splinter_runner():
    text = transition_inputs.replace_once(ORIGINAL_SPLINTER(), 'restore() {\n    identity; idle\n',
        'restore() {\n    identity; idle\n'
        '    if [[ $(field "$status" permission_restore) == PASS && '
        '$(stat -c "%U:%G %a" "$raw") == "root:disk 660" ]]; then return; fi\n')
    return locality_runner(text)


def configure():
    transition_inputs.SCHEDULE = SCHEDULE
    transition_inputs.SEED = SEED
    transition_inputs.INSERT_BUDGET = 0
    transition_inputs.axiom_runner = lambda: locality_runner(ORIGINAL_AXIOM())
    transition_inputs.rocks_runner = lambda root: locality_runner(ORIGINAL_ROCKS(root))
    transition_inputs.splinter_runner = splinter_runner


def qualify(root):
    bundle = root / 'bundle'
    output = bundle / 'qualification'
    output.mkdir()
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-locality-qualification.', dir='/mnt/nvme1'))
    save(output / 'scratch.json', dict(scratch=str(scratch), disposable=True))
    env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_')
           and k not in ('MALLOC_CONF', 'MALLOC_ARENA_MAX', 'LD_PRELOAD', 'LD_LIBRARY_PATH')}
    env.update(TZ='UTC', LC_ALL='C', LD_LIBRARY_PATH=str(bundle / 'bin'))
    gates = {}
    for arm in base.ORDER:
        engine = arm.split('-')[0]
        for mode in ('content', 'phases'):
            dest = output / (arm + '-' + mode)
            dest.mkdir()
            props = properties(QUALIFIED / 'qualification-production' / (arm + '-phases') / 'properties.txt')
            props.update(LOCALITY)
            props.update({'phase.schedule': TINY, 'phase.seed': str(SEED),
                          'phase.output': str(dest / 'phases.jsonl')})
            if mode == 'content':
                props['recordcount'] = '64'
            arm_env = dict(env)
            if engine == 'axiom':
                arm_env.update(properties(FIXED / 'runs/axiom-on/environment.txt'))
                props.update({'axiom.dbpath': str(scratch / dest.name),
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
            argv = ([str(bundle / 'bin' / ('native-' + engine)), binding, str(config)] if mode == 'content'
                    else [str(bundle / 'bin' / engine), '-db', binding, '-P', str(config), '-load', '-run'])
            save(dest / 'command.json', argv)
            save(dest / 'environment.json', {k: v for k, v in arm_env.items()
                 if k.startswith(('AXIOM_', 'MALLOC_', 'LD_')) or k in ('TZ', 'LC_ALL')})
            base.publish(root, 'QUALIFYING', arm=arm, mode=mode, records=int(props['recordcount']),
                         no_performance_claim=True)
            with (dest / 'run.log').open('x') as out:
                child = subprocess.Popen(argv, stdout=out, stderr=subprocess.STDOUT, env=arm_env)
                save(dest / 'process.json', dict(pid=child.pid, started_utc=base.utc(),
                    start_ticks=pathlib.Path('/proc', str(child.pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]))
                require(child.wait() == 0, 'native qualification exit: ' + dest.name)
            if mode == 'phases':
                metrics = validate_phases.check_metrics(dest / 'phases.jsonl', 10000000, TINY, 8)
                require(metrics['config']['seed'] == SEED and
                        metrics['config']['locality'] == 'zipfian-mirror', 'qualification locality/seed')
                metrics['native'] = validate_phases.check_native((dest / 'run.log').read_text(), engine, False,
                                                               arm == 'axiom-on', metrics)
                metrics['validation'] = 'PASS'
                save(dest / 'summary.json', metrics)
            else:
                require('PASS native values, overwrites, scans, EOF, preparation and clean reopen' in
                        (dest / 'run.log').read_text(), 'native content gate')
            gates[dest.name] = dict(validation='PASS', records=int(props['recordcount']), mode=mode)
    save(bundle / 'qualification-result.json', dict(state='QUALIFIED', gates=gates,
         scope='new shared driver: native content/reopen and10M fixed-domain moving popularity',
         source_build=json.loads((root / 'launch.json').read_text())['build']))
    base.freeze(bundle, 'qualified-artifacts.sha256', sorted(p for p in bundle.rglob('*') if p.is_file()))


def compare(root, reports):
    with (root / 'RESULTS.md').open('x') as out:
        out.write('# Moving-popularity comparison\n\n' + (root / 'LOCALITY.md').read_text() + '\n')
        out.write('| Arm | Load inserts/s | Original tx/s | Reversed tx/s | Return tx/s | HWM GiB | Cleanup s |\n')
        out.write('|---|' + '---:|' * 6 + '\n')
        for report in reports:
            rates = ' | '.join(f'{p["admitted_successful_tx_s"]:,.0f}' for p in report['phases'])
            out.write(f'| {report["arm"]} | {report["load_inserts_s"]:,.0f} | {rates} | '
                      f'{report["whole_process_hwm_GiB"]:.6f} | {report["complete"]["cleanup_seconds"]:.6f} |\n')
        out.write('\nSingle trials; see per-arm interval and locality-recovery reports.\n')
    save(root / 'comparison.json', reports)
    base.freeze(root, 'comparison-results.sha256', [root / 'RESULTS.md', root / 'comparison.json'])


def continuation(root):
    require(not (root / 'status.json').exists(), 'automatic restart forbidden')
    configure()
    try:
        base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        base.completed(PREVIOUS)
        build_phases.no_measurement()
        reclaim.OLD = PREVIOUS_CAMPAIGN / 'runs/rocks-lqc1bp-g'
        reclaim.DATA = pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.rocks-lqc1bp-g/db')
        reclaim.main(root / 'retired-rocks-scratch.json')
        require(shutil.disk_usage('/mnt/nvme1').free >= 1536 * 2**30, 'Rocks scratch headroom')
        with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            build_phases.no_measurement()
            qualify(root)
        previous = PREVIOUS
        reports = []
        for name in base.ORDER:
            result, candidate = base.launch_arm(root, root / 'bundle', name, previous)
            base.publish(root, 'RUNNING', arm=name, active=candidate)
            base.wait_inactive(result, candidate['unit'])
            base.publish(root, 'REPORTING', arm=name, result=str(result))
            config = json.loads((result / 'summary.json').read_text())['config']
            require(config['seed'] == SEED and config['locality'] == 'zipfian-mirror', 'measured locality/seed')
            reports.append(report_phases.report(result, name))
            subprocess.run([sys.executable, '-B', root / 'report_locality.py', result], check=True)
            previous = result
        compare(root, reports)
        base.publish(root, 'LOCALITY_COMPLETE', results=str(root / 'RESULTS.md'),
                     remaining='offered-load/latency curves and other comprehensive evaluation stages')
    except BaseException as error:
        base.publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


def start(build):
    require(not (HERE / 'locality-launch.json').exists(), 'already launched')
    build_phases.no_measurement()
    configure()
    base.completed(PREVIOUS)
    require(shutil.disk_usage('/home/ubuntu').free >= (1024 + 500) * 2**20, 'root evidence headroom')
    result = json.loads((build / 'build-result.json').read_text())
    require(result['state'] == 'BUILT_NOT_NATIVE_QUALIFIED', 'build state')
    for name, sha in result['binaries'].items():
        require(build_phases.digest(build / 'bin' / name) == sha, 'build binary hash')
    for name, sha in result['native_libraries'].items():
        require(build_phases.digest(pathlib.Path(name)) == sha, 'native library hash')
    for name, sha in json.loads((build / 'source-hashes.json').read_text()).items():
        require(build_phases.digest(build / name) == sha, 'build source hash')
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-moving-locality.20260925.', dir='/home/ubuntu'))
    (root / 'runs').mkdir()
    for name in ('locality_campaign.py', 'test_locality_campaign.py', 'LOCALITY.md', 'report_locality.py',
                 'test_report_locality.py', 'transition_campaign.py', 'transition_inputs.py',
                 'check_phase_predecessor.py', 'validate_phases.py', 'report_phases.py',
                 'phase_progress.py', 'build_phases.py', 'reclaim_transition_scratch.py'):
        shutil.copy2(HERE / name, root / name)
    shutil.copy2(HERE / 'LOCALITY.md', root / 'TRANSITIONS.md')
    bundle = root / 'bundle'
    (bundle / 'bin').mkdir(parents=True)
    for name in result['binaries']:
        os.link(build / 'bin' / name, bundle / 'bin' / name)
    shutil.copy2(build / 'build-result.json', bundle / 'build-result.json')
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-eval-static-locality-queue-' + tag + '.service'
    config = dict(root=str(root), unit=unit, build=str(build), order=base.ORDER,
                  schedule=SCHEDULE, seed=SEED, locality=LOCALITY,
                  records=5000000000, predecessor=str(PREVIOUS),
                  authorization='user2026-09-25: execute moving-hot-set evaluation with published basis',
                  no_stop_request=True, parent_evaluation_complete=False)
    save(root / 'launch.json', config)
    with (root / 'offline-tests.log').open('x') as out:
        for test in ('test_locality_campaign.py', 'test_report_locality.py'):
            subprocess.run([sys.executable, '-B', root / test], stdout=out, stderr=subprocess.STDOUT, check=True)
    base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()) +
                sorted(p for p in build.rglob('*') if p.is_file()))
    save(HERE / 'locality-launch.json', config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', str(root / 'locality_campaign.py'), '--continue', str(root)], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    choice = p.add_mutually_exclusive_group(required=True)
    choice.add_argument('--launch', type=pathlib.Path)
    choice.add_argument('--continue', dest='resume', type=pathlib.Path)
    args = p.parse_args()
    if args.launch:
        start(args.launch.resolve())
    else:
        continuation(args.resume.resolve())
