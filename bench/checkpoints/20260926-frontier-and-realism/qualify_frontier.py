#!/usr/bin/env python3
"""Content/reopen and offered-accounting qualification for cache candidates."""
import fcntl
import json
import os
import pathlib
import shutil
import subprocess
import sys
import tempfile

import build_frontier as build
import frontier_inputs as settings
import validate_offered

BASE = build.PRIOR.parent / 'native-qualification'
SCHEDULE = 'C:2000,M1:3000,C:2000'
RATES = [8000, 20000, 8000]


def properties(path):
    return dict(s.split('=', 1) for s in path.read_text().splitlines()
                if '=' in s and not s.lstrip().startswith('#'))


def config(root, scratch, point, engine, mode):
    dest = root / f'{point}-{engine}-{mode}'
    props = properties(BASE / f'{engine}-{mode}' / 'properties.txt')
    capacity = settings.CACHE_BYTES[point][engine]
    props.update(threadcount='96', loadthreadcount='16', runthreadcount='96')
    props['phase.output'] = str(dest / 'phases.jsonl')
    if engine == 'axiom':
        props.update({'axiom.dbpath': str(scratch / dest.name),
            'axiom.page_cache_bytes': str(capacity), 'axiom.page_cache_idle_tail_policy': 'drain',
            'axiom.memory_samples_path': str(dest / 'memory-samples.tsv'),
            'axiom.routing_samples_path': str(dest / 'routing-samples.tsv')})
    elif engine == 'rocks':
        props.update({'rocksdb.dbname': str(scratch / dest.name),
                      'rocksdb.cache_size': str(capacity), 'rocksdb.cache_shard_bits': '6'})
    else:
        props.update({'splinterdb.dbpath': str(scratch / (dest.name + '.db')),
                      'splinterdb.cache_mb': str(capacity // 2**20)})
    if mode == 'offered':
        props.update({'recordcount': '10000000', 'phase.schedule': SCHEDULE,
            'phase.output': str(dest / 'phases.jsonl'), 'phase.seed': str(settings.c.SEED),
            'offered.rates': ','.join(map(str, RATES)), 'offered.arrivals': 'poisson',
            'offered.key_domain': 'initial', 'offered.queue_capacity': '65536'})
    return dest, props


def run_one(bundle, output, scratch, point, engine, mode, env, gates, hashes):
    dest, props = config(output, scratch, point, engine, mode)
    dest.mkdir()
    arm_env = dict(env)
    if engine == 'axiom':
        arm_env.update(properties(settings.c.PREVIOUS / 'environment.txt'))
    path = dest / 'properties.txt'
    path.write_text(''.join(f'{k}={v}\n' for k, v in sorted(props.items())))
    binding = {'axiom': 'axiom', 'rocks': 'rocksdb', 'splinter': 'splinterdb'}[engine]
    argv = ([str(bundle / 'bin' / ('native-' + engine)), binding, str(path)] if mode == 'content'
            else [str(bundle / 'bin' / engine), '-db', binding, '-P', str(path), '-load', '-run'])
    settings.c.save(dest / 'command.json', argv)
    settings.c.save(dest / 'environment.json', {k: v for k, v in arm_env.items()
        if k.startswith(('AXIOM_', 'MALLOC_', 'LD_')) or k in ('TZ', 'LC_ALL')})
    build.base.publish(output, 'QUALIFYING', point=point, engine=engine, mode=mode,
                       result=str(dest), no_performance_claim=True)
    with (dest / 'run.log').open('x') as out:
        child = subprocess.Popen(argv, stdout=out, stderr=subprocess.STDOUT, env=arm_env)
        settings.c.save(dest / 'process.json', dict(pid=child.pid, started_utc=build.base.utc(),
            start_ticks=pathlib.Path('/proc', str(child.pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]))
        assert child.wait() == 0, dest
    text = (dest / 'run.log').read_text()
    if mode == 'content':
        assert 'PASS native values, overwrites, scans, EOF, preparation and clean reopen' in text
    else:
        capacity = settings.CACHE_BYTES[point][engine]
        data = validate_offered.check_metrics(dest / 'phases.jsonl', 10000000, SCHEDULE, 96, RATES)
        assert data['config']['load_clients'] == 16
        data['native'] = validate_offered.native.check_native(text, engine, False, engine == 'axiom', data,
            cache_bytes=capacity, cache_shard_bits=6 if engine == 'rocks' else None)
        hashes.append(data['complete']['offered_stream_hash'])
        settings.c.save(dest / 'summary.json', data)
    gates[dest.name] = 'PASS'


def qualify(bundle):
    build.worker_completion()
    build.support.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        build.support.no_measurement()
        build.base.command('sha256sum', '--check', '--quiet', 'frontier-build.sha256', cwd=bundle)
        output = bundle / 'cache-qualification'
        output.mkdir()
        for path in (pathlib.Path(__file__), pathlib.Path(validate_offered.__file__),
                     pathlib.Path(validate_offered.native.__file__), pathlib.Path(settings.__file__)):
            shutil.copy2(path, output / path.name)
        scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-cache-qualification.', dir='/mnt/nvme1'))
        settings.c.save(output / 'scratch.json', dict(path=str(scratch), disposable=True))
        env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_') and
               k not in ('MALLOC_CONF', 'MALLOC_ARENA_MAX', 'LD_PRELOAD', 'LD_LIBRARY_PATH')}
        env.update(TZ='UTC', LC_ALL='C', LD_LIBRARY_PATH=str(bundle / 'bin'))
        gates, hashes = {}, []
        for point in settings.CACHE_BYTES:
            for engine in ('axiom', 'rocks', 'splinter'):
                for mode in ('content', 'offered'):
                    run_one(bundle, output, scratch, point, engine, mode, env, gates, hashes)
        assert len(set(hashes)) == 1, 'cache-setting-dependent request stream'
        settings.c.save(bundle / 'qualification-result.json', dict(state='QUALIFIED', gates=gates,
            offered_stream_hash=hashes[0], scope='native cache config/content/reopen/accounting, not performance'))
        build.base.freeze(bundle, 'qualified-artifacts.sha256', sorted(p for p in bundle.rglob('*') if p.is_file()))


if __name__ == '__main__':
    qualify(pathlib.Path(sys.argv[1]).resolve())
