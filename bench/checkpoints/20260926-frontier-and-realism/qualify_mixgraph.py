#!/usr/bin/env python3
"""Exact native content/reopen plus10M common-driver accounting gates."""
import fcntl
import os
import pathlib
import subprocess
import tempfile
import build_mixgraph as build
import mixgraph_inputs as inputs
import validate_offered

BASE = build.common.prior.PRIOR.parent / 'native-qualification'
SCHEDULE, RATES = 'M1:2000,M1:3000,M1:2000', [8000, 20000, 8000]


def properties(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines()
                if '=' in line and not line.lstrip().startswith('#'))


def qualify(bundle):
    build.predecessor_complete(); build.common.prior.support.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        inputs.c.base.command('sha256sum', '--check', '--quiet', 'mixgraph-build.sha256', cwd=bundle)
        root = bundle / 'native-qualification'; root.mkdir()
        scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-mixgraph-qualification.', dir='/mnt/nvme1'))
        inputs.c.save(root / 'scratch.json', dict(path=str(scratch), disposable=True))
        env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_') and
               k not in ('MALLOC_CONF', 'MALLOC_ARENA_MAX', 'LD_PRELOAD', 'LD_LIBRARY_PATH')}
        env.update(TZ='UTC', LC_ALL='C', LD_LIBRARY_PATH=str(bundle / 'bin'))
        gates, hashes = {}, []
        for engine in ('axiom', 'rocks', 'splinter'):
            for mode in ('content', 'offered'):
                name = engine + '-' + mode; dest = root / name; dest.mkdir()
                p = properties(BASE / name / 'properties.txt')
                p.update(recordcount='4096' if mode == 'content' else '10000000', fieldlength='43',
                    requestdistribution='uniform', threadcount='96', loadthreadcount='16', runthreadcount='96',
                    **{'phase.output': str(dest / 'phases.jsonl')})
                if engine == 'axiom':
                    p.update({'axiom.dbpath': str(scratch / name), 'axiom.page_cache_idle_tail_policy': 'drain',
                        'axiom.memory_samples_path': str(dest / 'memory-samples.tsv'),
                        'axiom.routing_samples_path': str(dest / 'routing-samples.tsv')})
                elif engine == 'rocks': p['rocksdb.dbname'] = str(scratch / name)
                else: p['splinterdb.dbpath'] = str(scratch / (name + '.db'))
                if mode == 'offered':
                    p.update({'offered.workload_model': 'mixgraph-prefix', 'phase.schedule': SCHEDULE,
                        'phase.seed': str(inputs.c.SEED), 'offered.rates': ','.join(map(str, RATES)),
                        'offered.arrivals': 'poisson', 'offered.key_domain': 'initial', 'offered.queue_capacity': '65536'})
                path = dest / 'properties.txt'
                path.write_text(''.join(f'{k}={v}\n' for k, v in sorted(p.items())))
                arm_env = dict(env)
                if engine == 'axiom': arm_env.update(properties(inputs.c.PREVIOUS / 'environment.txt'))
                binding = {'axiom': 'axiom', 'rocks': 'rocksdb', 'splinter': 'splinterdb'}[engine]
                argv = ([str(bundle / 'bin' / ('native-' + engine)), binding, str(path)] if mode == 'content' else
                        [str(bundle / 'bin' / engine), '-db', binding, '-P', str(path), '-load', '-run'])
                inputs.c.save(dest / 'command.json', argv)
                inputs.c.save(dest / 'environment.json', {k: v for k, v in arm_env.items()
                    if k.startswith(('AXIOM_', 'MALLOC_', 'LD_')) or k in ('TZ', 'LC_ALL')})
                inputs.c.base.publish(root, 'QUALIFYING', engine=engine, mode=mode, result=str(dest))
                with (dest / 'run.log').open('x') as out:
                    process = subprocess.Popen(argv, stdout=out, stderr=subprocess.STDOUT, env=arm_env)
                    inputs.c.save(dest / 'process.json', dict(pid=process.pid, started_utc=inputs.c.base.utc(),
                        start_ticks=pathlib.Path('/proc', str(process.pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]))
                    assert process.wait() == 0, dest
                log = (dest / 'run.log').read_text()
                if mode == 'content': assert 'PASS MixGraph native48-byte ordered keys' in log
                else:
                    r = validate_offered.check_metrics(dest / 'phases.jsonl', 10000000, SCHEDULE, 96, RATES)
                    assert r['config']['load_clients'] == 16 and all(p['generator_qualified'] for p in r['phases'])
                    r['native'] = validate_offered.native.check_native(log, engine, False, engine == 'axiom', r)
                    inputs.c.save(dest / 'summary.json', r); hashes.append(r['complete']['offered_stream_hash'])
                gates[name] = 'PASS'
        assert len(set(hashes)) == 1, 'native MixGraph offered stream mismatch'
        inputs.c.save(bundle / 'qualification-result.json', dict(state='QUALIFIED', gates=gates,
            offered_stream_hash=hashes[0], scope='exact48-byte keys, variable content/grow/shrink, scans, clean reopens, accounting; not crashes'))
        inputs.c.base.freeze(bundle, 'qualified-artifacts.sha256', sorted(p for p in bundle.rglob('*') if p.is_file()))
