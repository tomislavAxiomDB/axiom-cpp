#!/usr/bin/env python3
"""Qualify and run the authorized short-burst sequence with frozen engines."""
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
import finalize_initial_transitions as incident
import reclaim_transition_scratch as reclaim

HERE = pathlib.Path(__file__).resolve().parent
ORIGINAL = pathlib.Path('/home/ubuntu/axiom-continuous-phases.20260925.pycz0c0q')
QUALIFIED = pathlib.Path('/home/ubuntu/axiom-phase-build.20260925.vELRm6ee/build')
FIXED = pathlib.Path('/home/ubuntu/axiom-reachable-phases-on.20260925.mu1w25vt')
FIRST_PREDECESSOR = ORIGINAL / 'runs/splinter-pycz0c0q'
SCHEDULE = 'C:300000,A:30000,C:150000,A:30000,C:150000,A:30000,M1:300000,C:300000'
TINY = 'C:2000,A:500,C:1000,A:500,C:1000,A:500,M1:2000,C:2000'
SEED = 2026092502
SHA = '26bc29542b356a4e89c629e15d366f2c9af713bb28b464cea9a6ffd0372e39e6'
ORIGINAL_COMPLETED = base.completed
ORIGINAL_SPLINTER = transition_inputs.splinter_runner


def require(ok, why):
    if not ok:
        raise ValueError(why)


def save(path, value):
    with path.open('x') as out:
        out.write(json.dumps(value, indent=2) + '\n')


def fixed_splinter_runner():
    return transition_inputs.replace_once(ORIGINAL_SPLINTER(), 'restore() {\n    identity; idle\n',
        'restore() {\n    identity; idle\n'
        '    if [[ $(field "$status" permission_restore) == PASS && '
        '$(stat -c "%U:%G %a" "$raw") == "root:disk 660" ]]; then return; fi\n')


def configure():
    transition_inputs.SCHEDULE = SCHEDULE
    transition_inputs.SEED = SEED
    transition_inputs.splinter_runner = fixed_splinter_runner
    base.completed = completed


def completed(root):
    if root != FIRST_PREDECESSOR:
        return ORIGINAL_COMPLETED(root)
    base.command('sha256sum', '--check', '--quiet', 'finalization-results.sha256', cwd=ORIGINAL)
    receipt = json.loads((ORIGINAL / 'completion-finalization.json').read_text())
    require(receipt['state'] == 'VERIFIED_EXACT_DUPLICATE_STATUS_APPEND', 'predecessor incident proof')
    manifest = (root / 'completed-results.sha256').read_bytes()
    prefix = incident.prove_duplicate((root / 'tracked-service.status').read_bytes(), manifest)
    for line in manifest.decode().splitlines():
        sha, name = line.split('  ', 1)
        data = prefix if name == 'tracked-service.status' else (root / name).read_bytes()
        require(incident.digest(data) == sha, 'original predecessor artifact: ' + name)
    s = base.check_phase_predecessor.fields(root / 'tracked-service.status')
    for key in ('service_pid', 'ycsb_pid', 'wrapper_pid'):
        require(s[key].isdigit() and not pathlib.Path('/proc', s[key]).exists(), 'predecessor process present')
    require(base.command('systemctl', '--user', 'show', s['unit'], '-p', 'MainPID', '--value').strip() == '0'
            and base.command('systemctl', '--user', 'show', s['unit'], '-p', 'ActiveState', '--value').strip() == 'inactive',
            'predecessor active')
    require(s['state'] == 'EXITED' and s['exit'] == '0' and s['validation'] == 'PASS'
            and s['permission_restore'] == 'PASS', 'predecessor result')
    return s


def properties(path):
    return dict(s.split('=', 1) for s in path.read_text().splitlines()
                if '=' in s and not s.lstrip().startswith('#'))


def qualify(root):
    bundle = root / 'bundle'
    output = bundle / 'qualification'
    output.mkdir()
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-burst-qualification.', dir='/mnt/nvme1'))
    save(output / 'scratch.json', dict(scratch=str(scratch), disposable=True))
    env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_')
           and k not in ('MALLOC_CONF', 'MALLOC_ARENA_MAX', 'LD_PRELOAD', 'LD_LIBRARY_PATH')}
    env.update(TZ='UTC', LC_ALL='C', LD_LIBRARY_PATH=str(bundle / 'bin'))
    gates = {}
    for arm in base.ORDER:
        engine = arm.split('-')[0]
        dest = output / arm
        dest.mkdir()
        props = properties(QUALIFIED / 'qualification-production' / (arm + '-phases') / 'properties.txt')
        props.update({'phase.schedule': TINY, 'phase.seed': str(SEED),
                      'phase.output': str(dest / 'phases.jsonl')})
        arm_env = dict(env)
        if engine == 'axiom':
            arm_env.update(properties(FIXED / 'runs/axiom-on/environment.txt'))
            props.update({'axiom.dbpath': str(scratch / arm),
                          'axiom.memory_samples_path': str(dest / 'memory-samples.tsv'),
                          'axiom.routing_samples_path': str(dest / 'routing-samples.tsv')})
        elif engine == 'rocks':
            props['rocksdb.dbname'] = str(scratch / arm)
        else:
            props['splinterdb.dbpath'] = str(scratch / (arm + '.db'))
        config = dest / 'properties.txt'
        with config.open('x') as out:
            out.write(''.join(f'{k}={v}\n' for k, v in sorted(props.items())))
        binding = {'axiom': 'axiom', 'rocks': 'rocksdb', 'splinter': 'splinterdb'}[engine]
        argv = [str(bundle / 'bin' / engine), '-db', binding, '-P', str(config), '-load', '-run']
        save(dest / 'command.json', argv)
        save(dest / 'environment.json', {k: v for k, v in arm_env.items()
                                       if k.startswith(('AXIOM_', 'MALLOC_', 'LD_')) or k in ('TZ', 'LC_ALL')})
        base.publish(root, 'QUALIFYING', arm=arm, records=10000000, no_performance_claim=True)
        with (dest / 'run.log').open('x') as out:
            child = subprocess.Popen(argv, stdout=out, stderr=subprocess.STDOUT, env=arm_env)
            save(dest / 'process.json', dict(pid=child.pid, started_utc=base.utc(),
                start_ticks=pathlib.Path('/proc', str(child.pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]))
            require(child.wait() == 0, 'native qualification exit: ' + arm)
        metrics = validate_phases.check_metrics(dest / 'phases.jsonl', 10000000, TINY, 8)
        require(metrics['config']['seed'] == SEED, 'qualification seed')
        metrics['native'] = validate_phases.check_native((dest / 'run.log').read_text(), engine, False,
                                                       arm == 'axiom-on', metrics)
        metrics['validation'] = 'PASS'
        save(dest / 'summary.json', metrics)
        gates[arm] = dict(validation='PASS', records=10000000, schedule=TINY)
    save(bundle / 'qualification-result.json', dict(state='QUALIFIED', gates=gates,
         scope='unchanged binaries; eight-phase scheduling/count/error/native lifecycle qualification',
         prior_content_and_concurrency_qualification=str(QUALIFIED), fixed_axiom_qualification=str(FIXED)))
    base.freeze(bundle, 'qualified-artifacts.sha256', sorted(p for p in bundle.rglob('*') if p.is_file()))


def compare(root, reports):
    with (root / 'RESULTS.md').open('x') as out:
        out.write('# Short-write-burst comparison\n\n' + (root / 'BURSTS.md').read_text() + '\n')
        out.write('| Arm | Load inserts/s | C1 | A1 | C2 | A2 | C3 | A3 | Mixed | C4 | HWM GiB | Cleanup s |\n')
        out.write('|---|' + '---:|' * 11 + '\n')
        for report in reports:
            rates = ' | '.join(f'{p["admitted_successful_tx_s"]:,.0f}' for p in report['phases'])
            out.write(f'| {report["arm"]} | {report["load_inserts_s"]:,.0f} | {rates} | '
                      f'{report["whole_process_hwm_GiB"]:.6f} | {report["complete"]["cleanup_seconds"]:.6f} |\n')
        out.write('\nPhase columns are successful logical tx/s, using each declared duration. '
                  'One trial per arm; no identical-history, statistical-significance or steady-state claim.\n')
    save(root / 'comparison.json', reports)
    base.freeze(root, 'comparison-results.sha256', [root / 'RESULTS.md', root / 'comparison.json'])


def continuation(root):
    require(not (root / 'status.json').exists(), 'automatic restart forbidden')
    configure()
    try:
        base.command('sha256sum', '--check', '--quiet', 'campaign-inputs.sha256', cwd=root)
        completed(FIRST_PREDECESSOR)
        build_phases.no_measurement()
        # Only this exact, completed and metadata-archived old DB is disposable.
        reclaim.OLD = ORIGINAL / 'runs/rocks-pycz0c0q'
        reclaim.DATA = pathlib.Path('/mnt/nvme1/axiom-5b-af64-data.rocks-pycz0c0q/db')
        reclaim.main(root / 'retired-rocks-scratch.json')
        require(shutil.disk_usage('/mnt/nvme1').free >= 1536 * 2**30, 'Rocks scratch headroom')
        with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
            build_phases.no_measurement()
            qualify(root)
        previous = FIRST_PREDECESSOR
        reports = []
        for name in base.ORDER:
            result, candidate = base.launch_arm(root, root / 'bundle', name, previous)
            base.publish(root, 'RUNNING', arm=name, active=candidate)
            base.wait_inactive(result, candidate['unit'])
            base.publish(root, 'REPORTING', arm=name, result=str(result))
            require(json.loads((result / 'summary.json').read_text())['config']['seed'] == SEED, 'measured seed')
            reports.append(report_phases.report(result, name))
            previous = result
        compare(root, reports)
        base.publish(root, 'BURSTS_COMPLETE', results=str(root / 'RESULTS.md'),
                     remaining='moving hot sets and other comprehensive evaluation stages')
    except BaseException as error:
        base.publish(root, 'HALTED', error=str(error), automatic_retry=False, benchmark_stop=False)
        raise


def start():
    require(not (HERE / 'burst-launch.json').exists(), 'already launched')
    build_phases.no_measurement()
    configure()
    completed(FIRST_PREDECESSOR)
    require(shutil.disk_usage('/home/ubuntu').free >= (1024 + 450) * 2**20, 'root evidence headroom')
    base.command('sha256sum', '--check', '--quiet', 'qualified-artifacts.sha256', cwd=QUALIFIED)
    base.command('sha256sum', '--check', '--quiet', 'queued-inputs.sha256', cwd=FIXED)
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-burst-phases.20260925.', dir='/home/ubuntu'))
    (root / 'runs').mkdir()
    for name in ('burst_campaign.py', 'test_burst_campaign.py', 'BURSTS.md', 'reclaim_transition_scratch.py',
                 'finalize_initial_transitions.py'):
        shutil.copy2(HERE / name, root / name)
    for name in ('transition_campaign.py', 'transition_inputs.py', 'check_phase_predecessor.py',
                 'validate_phases.py', 'report_phases.py', 'phase_progress.py', 'build_phases.py'):
        shutil.copy2(ORIGINAL / name, root / name)
    # A presentation-only change in a NEW copy: variable-duration phases must
    # not be described as five-minute phases. Frozen old reports stay intact.
    reporter = root / 'report_phases.py'
    reporter.write_text(transition_inputs.replace_once(reporter.read_text(),
        'Each phase is 300s of admissions', 'Each phase uses its declared admission duration'))
    shutil.copy2(HERE / 'BURSTS.md', root / 'TRANSITIONS.md')
    bundle = root / 'bundle'
    (bundle / 'bin').mkdir(parents=True)
    binaries = {}
    for engine in ('axiom', 'rocks', 'splinter', 'libsplinterdb.so'):
        source = FIXED / 'ycsb' if engine == 'axiom' else QUALIFIED / 'bin' / engine
        os.link(source, bundle / 'bin' / engine)
        binaries[engine] = build_phases.digest(source)
    require(binaries['axiom'] == SHA, 'fixed Axiom binary')
    save(bundle / 'build-result.json', dict(binaries=binaries, rebuilt=False,
         provenance=[str(QUALIFIED), str(FIXED)], engine_changes='none'))
    tag = root.name.rsplit('.', 1)[1].replace('_', '-')
    unit = 'axiom-ycsb-eval-static-bursts-queue-' + tag + '.service'
    config = dict(root=str(root), unit=unit, order=base.ORDER, schedule=SCHEDULE, seed=SEED,
                  records=5000000000, predecessor=str(FIRST_PREDECESSOR),
                  authorization='authorized comprehensive evaluation, Stage2 short write bursts',
                  no_stop_request=True, parent_evaluation_complete=False)
    save(root / 'launch.json', config)
    with (root / 'offline-tests.log').open('x') as out:
        subprocess.run([sys.executable, '-B', root / 'test_burst_campaign.py'],
                       stdout=out, stderr=subprocess.STDOUT, check=True)
    base.freeze(root, 'campaign-inputs.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
    save(HERE / 'burst-launch.json', config)
    subprocess.run(['systemd-run', '--user', '--quiet', '--collect', '--unit=' + unit,
        '--property=Type=exec', '--property=KillMode=control-group', '--property=LimitNOFILE=1048576',
        sys.executable, '-B', str(root / 'burst_campaign.py'), '--continue', str(root)], check=True)
    print(json.dumps(config, indent=2), flush=True)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    choice = p.add_mutually_exclusive_group(required=True)
    choice.add_argument('--launch', action='store_true')
    choice.add_argument('--continue', dest='resume', type=pathlib.Path)
    args = p.parse_args()
    if args.launch:
        start()
    else:
        continuation(args.resume.resolve())
