#!/usr/bin/env python3
"""Relink the unchanged YCSB harness against the qualified handle-cost core."""
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import subprocess
import time

P = Path(__file__).resolve().parent
R = P.parent
W = Path('/home/ubuntu/axiom-pressure-service')
B = Path('/mnt/ebs-archive/axiom-durability-build')
OUT = Path('/mnt/ebs-archive/axiom-handle-cost-v35-bin')
OLD_OUT = Path('/mnt/ebs-archive/axiom-pipeline-profile-v32-bin')
OLD_BUILD = R / 'ycsb-v16'
state = {'state': 'PREPARING', 'pid': os.getpid(), 'steps': []}

def digest(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()

def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    dest = P / 'benchmark-build.json'
    temp = dest.with_suffix('.tmp')
    temp.write_text(json.dumps(state, indent=2) + '\n')
    temp.replace(dest)

def check_source(manifest):
    for name, expected in manifest['files'].items():
        if name.startswith(('src/', 'include/', 'tests/', 'lib/', 'third_party/', 'bench/workloads/')) or name == 'CMakeLists.txt':
            if digest(W / name) != expected:
                raise RuntimeError('qualified source changed: ' + name)

with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    try:
        qualification = P / 'qualification-status.json'
        q = json.loads(qualification.read_text())
        assert q['state'] == 'PASS'
        source = R / 'source-v35-manifest.json'
        assert q['source_manifest'] == str(source)
        assert q['source_manifest_sha256'] == digest(source)
        manifest = json.loads(source.read_text())
        check_source(manifest)
        prior = json.loads((R / 'pipeline-profile-v32/benchmark-build.json').read_text())
        assert prior['state'] == 'PASS'
        OUT.mkdir()
        state['state'] = 'BUILDING'
        save()
        for old_step in prior['steps']:
            name = old_step['name']
            argv = [arg.replace(str(OLD_OUT), str(OUT)) for arg in old_step['argv']]
            cwd = OLD_BUILD if name == 'link-ycsb' else W
            state['current'] = name
            save()
            began = time.monotonic()
            with (P / (name + '.log')).open('w') as output:
                result = subprocess.run(argv, cwd=cwd, stdout=output,
                                        stderr=subprocess.STDOUT)
            state['steps'].append({'name': name, 'argv': argv,
                                   'returncode': result.returncode,
                                   'seconds': time.monotonic() - began})
            save()
            if result.returncode:
                raise RuntimeError(name + ' failed')
        check_source(manifest)
        binary = OUT / 'ycsb'
        binary_hash = digest(binary)
        assert binary_hash != prior['binaries'][str(OLD_OUT / 'ycsb')]
        state.update(state='PASS', binaries={str(binary): binary_hash},
                     source_manifest=str(source), source_manifest_sha256=digest(source),
                     qualification=str(qualification), qualification_sha256=digest(qualification),
                     cores={str(B / 'libaxiom_core.a'): digest(B / 'libaxiom_core.a')},
                     profile_notes='Preserved v32 compiler/link flags and unchanged shared YCSB generator/measurement objects. Only handle-cost model and consistent capacity coefficients changed. TX native build deferred to its evaluation turn.')
        save()
    except BaseException as error:
        state.update(state='FAILED', error=repr(error))
        save()
        raise
