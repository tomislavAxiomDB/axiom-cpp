#!/usr/bin/env python3
"""Fresh disposable native value/lifecycle tests, then small offered profiles."""
import fcntl
import json
import os
import pathlib
import shutil
import subprocess
import tempfile

import build_variable as build
import variable_inputs as inputs
import validate_offered

BASE = build.prior.PRIOR.parent / 'native-qualification'
SCHEDULE, RATES = 'C:2000,M1:3000,C:2000', [8000, 20000, 8000]


def properties(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines()
                if '=' in line and not line.lstrip().startswith('#'))


def config(root, scratch, engine, model, content=False):
    name = engine + ('-content' if content else '-' + model)
    dest = root / name
    props = properties(BASE / (engine + ('-content' if content else '-offered')) / 'properties.txt')
    props.update(recordcount='4096' if content else '10000000', threadcount='96', loadthreadcount='16',
                 runthreadcount='96', **{'phase.output': str(dest / 'phases.jsonl')})
    if engine == 'axiom':
        props.update({'axiom.dbpath': str(scratch / name), 'axiom.page_cache_idle_tail_policy': 'drain',
            'axiom.memory_samples_path': str(dest / 'memory-samples.tsv'),
            'axiom.routing_samples_path': str(dest / 'routing-samples.tsv')})
    elif engine == 'rocks':
        props['rocksdb.dbname'] = str(scratch / name)
    else:
        props['splinterdb.dbpath'] = str(scratch / (name + '.db'))
    if not content:
        assert model in inputs.MODELS
        props.update({'offered.value_lengths': model, 'phase.schedule': SCHEDULE,
            'phase.seed': str(inputs.c.SEED), 'offered.rates': ','.join(map(str, RATES)),
            'offered.arrivals': 'poisson', 'offered.key_domain': 'initial', 'offered.queue_capacity': '65536'})
    return dest, props


def qualify(bundle):
    build.predecessor_complete(); build.prior.support.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        build.prior.support.no_measurement()
        inputs.c.base.command('sha256sum', '--check', '--quiet', 'variable-build.sha256', cwd=bundle)
        root = bundle / 'native-qualification'; root.mkdir()
        scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-variable-qualification.', dir='/mnt/nvme1'))
        inputs.c.save(root / 'scratch.json', dict(path=str(scratch), disposable=True))
        env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_') and
               k not in ('MALLOC_CONF', 'MALLOC_ARENA_MAX', 'LD_PRELOAD', 'LD_LIBRARY_PATH')}
        env.update(TZ='UTC', LC_ALL='C', LD_LIBRARY_PATH=str(bundle / 'bin'))
        gates, signatures = {}, {model: [] for model in inputs.MODELS}
        for engine in ('axiom', 'rocks', 'splinter'):
            for model in (None, *inputs.MODELS):
                dest, props = config(root, scratch, engine, model, content=model is None); dest.mkdir()
                path = dest / 'properties.txt'
                path.write_text(''.join(f'{k}={v}\n' for k, v in sorted(props.items())))
                arm_env = dict(env)
                if engine == 'axiom':
                    arm_env.update(properties(inputs.c.PREVIOUS / 'environment.txt'))
                binding = {'axiom': 'axiom', 'rocks': 'rocksdb', 'splinter': 'splinterdb'}[engine]
                argv = ([str(bundle / 'bin' / ('native-' + engine)), binding, str(path)] if model is None else
                        [str(bundle / 'bin' / engine), '-db', binding, '-P', str(path), '-load', '-run'])
                inputs.c.save(dest / 'command.json', argv)
                inputs.c.save(dest / 'environment.json', {k: v for k, v in arm_env.items()
                    if k.startswith(('AXIOM_', 'MALLOC_', 'LD_')) or k in ('TZ', 'LC_ALL')})
                inputs.c.base.publish(root, 'QUALIFYING', engine=engine, model=model, result=str(dest))
                with (dest / 'run.log').open('x') as out:
                    process = subprocess.Popen(argv, stdout=out, stderr=subprocess.STDOUT, env=arm_env)
                    inputs.c.save(dest / 'process.json', dict(pid=process.pid, started_utc=inputs.c.base.utc(),
                        start_ticks=pathlib.Path('/proc', str(process.pid), 'stat').read_text().rsplit(') ', 1)[1].split()[19]))
                    assert process.wait() == 0, dest
                log = (dest / 'run.log').read_text()
                if model is None:
                    assert 'PASS variable native16..1032-byte binary values' in log
                else:
                    result = validate_offered.check_metrics(dest / 'phases.jsonl', 10000000, SCHEDULE, 96, RATES)
                    assert result['config']['value_length_model'] == model
                    assert result['config']['load_clients'] == 16 and all(p['generator_qualified'] for p in result['phases'])
                    result['native'] = validate_offered.native.check_native(log, engine, False, engine == 'axiom', result)
                    inputs.c.save(dest / 'summary.json', result)
                    signatures[model].append((result['complete']['offered_stream_hash'],
                        result['load']['slots'][0]['value_sizes']['field_lengths']['supplied']))
                gates[dest.name] = 'PASS'
        for model, values in signatures.items():
            assert all(value == values[0] for value in values), model + ' native request/load disagreement'
        inputs.c.save(bundle / 'qualification-result.json', dict(state='QUALIFIED', gates=gates,
            signatures=signatures, scope='content, grow/shrink, scan, clean reopen, offered accounting; not crashes'))
        inputs.c.base.freeze(bundle, 'qualified-artifacts.sha256', sorted(p for p in bundle.rglob('*') if p.is_file()))
