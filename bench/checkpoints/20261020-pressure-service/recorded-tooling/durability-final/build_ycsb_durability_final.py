#!/usr/bin/env python3
"""After TX exits, reuse its qualified engine implementation for YCSB."""
import datetime
import fcntl
import hashlib
import json
import os
import pathlib
import shlex
import subprocess

R = pathlib.Path(__file__).resolve().parent
W = pathlib.Path('/home/ubuntu/axiom-pressure-service')
OLD = R / 'ycsb-v16'
CORE = pathlib.Path('/mnt/ebs-archive/axiom-durability-build')
OUT = pathlib.Path('/mnt/ebs-archive/axiom-durability-ycsb-final')
state = {'state': 'PREPARING', 'stages': {}, 'reuse': 'Qualified instrumented engine; unchanged shared YCSB generator/measurement objects and dependency libraries. Recompile both Axiom adapter translation units against current engine headers.'}

def digest(path):
    return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()

def save():
    (R / 'benchmark-build-durability-final.json').write_text(json.dumps(state, indent=2) + '\n')

def run(name, argv, cwd=W):
    state['stages'][name] = {'argv': list(map(str, argv)), 'started_utc': datetime.datetime.now(datetime.timezone.utc).isoformat()}
    save()
    with (R / ('build-durability-final-' + name + '.log')).open('w') as log:
        result = subprocess.run(state['stages'][name]['argv'], cwd=cwd, stdout=log, stderr=subprocess.STDOUT)
    state['stages'][name]['returncode'] = result.returncode
    save()
    if result.returncode: raise RuntimeError(name + ' failed')

with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    assert json.loads((R / 'relational-durable-v22/run-status.json').read_text())['state'] == 'PASS'
    review = json.loads((R / 'ycsb-durability-final/tx-review.json').read_text())
    assert json.loads((pathlib.Path(review['selected_run']) / 'run-status.json').read_text()).get('state') == 'PASS'
    assert json.loads((R / 'ycsb-durability-final/tx-review.json').read_text())['proceed_with_ordered_ycsb'] is True
    assert json.loads(pathlib.Path(review['qualification']).read_text())['state'] == 'PASS'
    manifest = json.loads(pathlib.Path(review['source_manifest']).read_text())
    for name, sha in manifest['files'].items():
        if name.startswith(('src/', 'include/')):
            assert digest(W / name) == sha, 'engine changed: ' + name
    OUT.mkdir(exist_ok=False)
    try:
        state['state'] = 'BUILDING'; save()
        run('namespace-patch-check', ['git', 'apply', '--check', R / 'ycsb-namespace-pending.patch'])
        run('namespace-patch', ['git', 'apply', R / 'ycsb-namespace-pending.patch'])
        # Reuse the already qualified engine; CMake only rebuilds if a source changed.
        run('core', ['cmake', '--build', CORE, '-j4', '--target', 'axiom_core'])
        core = CORE / 'libaxiom_core.a'
        assert core.is_file()
        flags = {}
        for line in (OLD / 'CMakeFiles/ycsb.dir/flags.make').read_text().splitlines():
            if ' = ' in line:
                k, v = line.split(' = ', 1)
                flags[k] = shlex.split(v.replace(str(R / 'source-v16'), str(W)))
        new_objects = {}
        for name in ['axiom_db', 'memory_ledger']:
            obj = OUT / (name + '.cc.o')
            run(name, ['/usr/bin/c++', *flags['CXX_DEFINES'], *flags['CXX_INCLUDES'], *flags['CXX_FLAGS'],
                       '-c', W / ('third_party/YCSB-cpp/axiom/' + name + '.cc'), '-o', obj])
            new_objects['CMakeFiles/ycsb.dir/axiom/' + name + '.cc.o'] = str(obj)
        link = []
        for arg in shlex.split((OLD / 'CMakeFiles/ycsb.dir/link.txt').read_text()):
            if arg.startswith('-Wl,--dependency-file='): continue
            if arg == 'ycsb': arg = str(OUT / 'ycsb')
            elif arg == 'axiom-build/libaxiom_core.a': arg = str(core)
            else: arg = new_objects.get(arg, arg)
            link.append(arg)
        run('link', link, OLD)
        # Use the same core/dependencies as YCSB, with a small administrative main.
        helper = ['/usr/bin/c++', *flags['CXX_DEFINES'], *flags['CXX_INCLUDES'], *flags['CXX_FLAGS'],
                  str(R / 'namespace_delete.cpp'), '-o', str(OUT / 'namespace-delete')]
        helper.extend(link[link.index(str(core)):])
        run('namespace-delete', helper, OLD)
        state.update(state='PASS', binaries={str(p): digest(p) for p in [OUT / 'ycsb', OUT / 'namespace-delete']},
                     core_sha256=digest(core), adapter_sources={name: digest(W / name) for name in
                     ['third_party/YCSB-cpp/axiom/axiom_db.cc','third_party/YCSB-cpp/axiom/axiom_db.h','third_party/YCSB-cpp/axiom/memory_ledger.cc']})
    except BaseException as error:
        state.update(state='FAILED', error=repr(error)); raise
    finally:
        state['finished_utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat(); save()
