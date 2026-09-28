#!/usr/bin/env python3
"""Native hit/miss content checks, then all-negative and10/50% offered gates."""
import fcntl
import json
import os
import pathlib
import subprocess
import tempfile

import build_missing as build
import missing_inputs as inputs
import validate_offered

BASE = build.common.prior.PRIOR.parent / 'native-qualification'
SCHEDULE, RATES = 'C:2000,C:2000,C:2000', [8000, 20000, 8000]


def properties(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines()
                if '=' in line and not line.lstrip().startswith('#'))


def config(root, scratch, engine, percent):
    content = percent is None
    name = engine + ('-content' if content else f'-missing-{percent}')
    dest = root / name
    props = properties(BASE / (engine + ('-content' if content else '-offered')) / 'properties.txt')
    props.update(recordcount='4096' if content else '10000000', threadcount='96', loadthreadcount='16',
                 runthreadcount='96', **{'phase.output': str(dest / 'phases.jsonl')})
    if engine == 'axiom':
        props.update({'axiom.dbpath': str(scratch / name), 'axiom.page_cache_idle_tail_policy': 'drain',
            'axiom.memory_samples_path': str(dest / 'memory-samples.tsv'),
            'axiom.routing_samples_path': str(dest / 'routing-samples.tsv')})
    elif engine == 'rocks': props['rocksdb.dbname'] = str(scratch / name)
    else: props['splinterdb.dbpath'] = str(scratch / (name + '.db'))
    if not content:
        assert percent in (*inputs.PERCENTAGES, 100)
        props.update({'offered.missing_get_percent': str(percent), 'phase.schedule': SCHEDULE,
            'phase.seed': str(inputs.c.SEED), 'offered.rates': ','.join(map(str, RATES)),
            'offered.arrivals': 'poisson', 'offered.key_domain': 'initial', 'offered.queue_capacity': '65536'})
    return dest, props


def qualify(bundle):
    build.predecessor_complete(); build.common.prior.support.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        build.common.prior.support.no_measurement()
        inputs.c.base.command('sha256sum', '--check', '--quiet', 'missing-build.sha256', cwd=bundle)
        root = bundle / 'native-qualification'; root.mkdir()
        scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-missing-qualification.', dir='/mnt/nvme1'))
        inputs.c.save(root / 'scratch.json', dict(path=str(scratch), disposable=True))
        env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_') and
               k not in ('MALLOC_CONF', 'MALLOC_ARENA_MAX', 'LD_PRELOAD', 'LD_LIBRARY_PATH')}
        env.update(TZ='UTC', LC_ALL='C', LD_LIBRARY_PATH=str(bundle / 'bin'))
        gates, hashes = {}, {p: [] for p in (*inputs.PERCENTAGES, 100)}
        for engine in ('axiom', 'rocks', 'splinter'):
            for percent in (None, *inputs.PERCENTAGES, 100):
                dest, props = config(root, scratch, engine, percent); dest.mkdir()
                path = dest / 'properties.txt'
                path.write_text(''.join(f'{k}={v}\n' for k, v in sorted(props.items())))
                arm_env = dict(env)
                if engine == 'axiom': arm_env.update(properties(inputs.c.PREVIOUS / 'environment.txt'))
                binding = {'axiom': 'axiom', 'rocks': 'rocksdb', 'splinter': 'splinterdb'}[engine]
                argv = ([str(bundle / 'bin' / ('native-' + engine)), binding, str(path)] if percent is None else
                        [str(bundle / 'bin' / engine), '-db', binding, '-P', str(path), '-load', '-run'])
                inputs.c.save(dest / 'command.json', argv)
                inputs.c.save(dest / 'environment.json', {k: v for k, v in arm_env.items()
                    if k.startswith(('AXIOM_', 'MALLOC_', 'LD_')) or k in ('TZ', 'LC_ALL')})
                inputs.c.base.publish(root, 'QUALIFYING_MISSING', engine=engine, percent=percent, result=str(dest))
                with (dest / 'run.log').open('x') as out:
                    process = subprocess.Popen(argv, stdout=out, stderr=subprocess.STDOUT, env=arm_env)
                    inputs.c.save(dest / 'process.json', dict(pid=process.pid, started_utc=inputs.c.base.utc(),
                        start_ticks=pathlib.Path('/proc', str(process.pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]))
                    assert process.wait() == 0, dest
                log = (dest / 'run.log').read_text()
                if percent is None:
                    assert 'PASS missing native8/9-byte namespace' in log
                else:
                    result = validate_offered.check_metrics(dest / 'phases.jsonl', 10000000, SCHEDULE, 96, RATES)
                    assert result['config']['missing_get_percent'] == percent
                    assert result['config']['load_clients'] == 16 and all(p['generator_qualified'] for p in result['phases'])
                    result['native'] = validate_offered.native.check_native(log, engine, False, engine == 'axiom', result,
                        expected_read_misses=sum(p['calls'].get('READ_MISS', {}).get('count', 0) for p in result['phases']))
                    inputs.c.save(dest / 'summary.json', result)
                    hashes[percent].append(result['complete']['offered_stream_hash'])
                gates[dest.name] = 'PASS'
        assert all(len(set(values)) == 1 for values in hashes.values()), 'missing request stream differs across engines'
        inputs.c.save(bundle / 'qualification-result.json', dict(state='QUALIFIED', gates=gates,
            hashes=hashes, scope='present/absent content, scan population, clean reopen, offered accounting; not crashes'))
        inputs.c.base.freeze(bundle, 'qualified-artifacts.sha256', sorted(p for p in bundle.rglob('*') if p.is_file()))
