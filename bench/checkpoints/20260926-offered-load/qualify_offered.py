#!/usr/bin/env python3
"""Native content/reopen and common offered-load accounting on disposable10M DBs."""
import fcntl
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile
import validate_offered

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / '20260925-f-and-transitions'))
import build_phases
import transition_campaign as base

OLD = pathlib.Path('/home/ubuntu/axiom-phase-build.20260925.vELRm6ee/build/qualification-production')
PREVIOUS = pathlib.Path('/home/ubuntu/axiom-idle-tail.20260926.iowxiq_w/runs/axiom-on-iowxiq-w')
SCHEDULE = 'C:2000,M1:3000,C:2000'
RATES = [8000, 20000, 8000]
SEED = 2026092601


def properties(path):
    return dict(s.split('=', 1) for s in path.read_text().splitlines()
                if '=' in s and not s.lstrip().startswith('#'))


def save(path, value):
    with path.open('x') as out:
        out.write(json.dumps(value, indent=2) + '\n')


def qualify(build, root):
    base.completed(PREVIOUS)
    build_phases.no_measurement()
    base.command('sha256sum', '--check', '--quiet', 'offered-build.sha256', cwd=build)
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        build_phases.no_measurement()
        root.mkdir()
        for path in (pathlib.Path(__file__), HERE / 'validate_offered.py',
                     HERE.parent / '20260925-f-and-transitions/validate_phases.py'):
            shutil.copy2(path, root / path.name)
        scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-offered-native.', dir='/mnt/nvme1'))
        save(root / 'scratch.json', dict(path=str(scratch), disposable=True))
        env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_') and
               k not in ('MALLOC_CONF', 'MALLOC_ARENA_MAX', 'LD_PRELOAD', 'LD_LIBRARY_PATH')}
        env.update(TZ='UTC', LC_ALL='C', LD_LIBRARY_PATH=str(build / 'bin'))
        gates = {}
        hashes = []
        for engine in ('axiom', 'rocks', 'splinter'):
            arm = 'axiom-on' if engine == 'axiom' else engine
            for mode in ('content', 'offered'):
                dest = root / (engine + '-' + mode)
                dest.mkdir()
                props = properties(OLD / (arm + '-phases/properties.txt'))
                props.update({'phase.schedule': SCHEDULE, 'phase.seed': str(SEED),
                              'phase.output': str(dest / 'phases.jsonl'),
                              'offered.rates': ','.join(map(str, RATES)), 'offered.arrivals': 'poisson',
                              'offered.queue_capacity': '4096', 'offered.key_domain': 'initial',
                              'recordcount': '64' if mode == 'content' else '10000000'})
                arm_env = dict(env)
                if engine == 'axiom':
                    arm_env.update(properties(PREVIOUS / 'environment.txt'))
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
                argv = ([str(build / 'bin' / ('native-' + engine)), binding, str(config)] if mode == 'content'
                        else [str(build / 'bin' / engine), '-db', binding, '-P', str(config), '-load', '-run'])
                save(dest / 'command.json', argv)
                save(dest / 'environment.json', {k: v for k, v in arm_env.items()
                     if k.startswith(('AXIOM_', 'MALLOC_', 'LD_')) or k in ('TZ', 'LC_ALL')})
                base.publish(root, 'QUALIFYING', engine=engine, mode=mode, no_performance_claim=True)
                print(engine, mode, flush=True)
                with (dest / 'run.log').open('x') as out:
                    child = subprocess.Popen(argv, stdout=out, stderr=subprocess.STDOUT, env=arm_env)
                    save(dest / 'process.json', dict(pid=child.pid, started_utc=base.utc(),
                        start_ticks=pathlib.Path('/proc', str(child.pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]))
                    assert child.wait() == 0, dest
                if mode == 'offered':
                    metrics = validate_offered.check_metrics(dest / 'phases.jsonl', 10000000, SCHEDULE, 8, RATES)
                    metrics['native'] = validate_offered.native.check_native((dest / 'run.log').read_text(),
                                             engine, False, engine == 'axiom', metrics)
                    hashes.append(metrics['complete']['offered_stream_hash'])
                    save(dest / 'summary.json', metrics)
                else:
                    assert 'PASS native values, overwrites, scans, EOF, preparation and clean reopen' in (dest / 'run.log').read_text()
                gates[dest.name] = 'PASS'
        assert len(set(hashes)) == 1, 'native adapters received different offered streams'
        save(root / 'qualification-result.json', dict(state='QUALIFIED', gates=gates,
             scope='native content/reopen and10M offered C/mixed/C; not representative performance',
             build=str(build), offered_stream_hash=hashes[0]))
        base.publish(root, 'QUALIFIED', gates=gates)
        base.freeze(root, 'qualified-artifacts.sha256', sorted(p for p in root.rglob('*') if p.is_file()))
        print('PASS native offered qualifications across all three engines', flush=True)


if __name__ == '__main__':
    qualify(pathlib.Path(sys.argv[1]).resolve(), pathlib.Path(sys.argv[2]).resolve())
