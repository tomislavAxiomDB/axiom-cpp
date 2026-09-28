#!/usr/bin/env python3
"""Discriminate a tiny-geometry load failure from the new phase driver."""
import fcntl
import json
import os
import pathlib
import subprocess
import tempfile
import build_phases
from qualify_phases import properties

build_phases.no_measurement()
with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    root = pathlib.Path(tempfile.mkdtemp(prefix='axiom-tiny-static-check.', dir='/home/ubuntu'))
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-tiny-static.', dir='/mnt/nvme1'))
    old = build_phases.F_ROOT / 'runs/F-on/ycsb'
    assert build_phases.digest(old) == '40152fdd419176f6c6fa505a1a33c36aa39fd32ab316c718c5b1a2974103366f'
    props = properties(pathlib.Path('/home/ubuntu/axiom-phase-build.20260925.vELRm6ee/build/qualification/axiom-on-phases/properties.txt'))
    props = {k: v for k, v in props.items() if not k.startswith('phase.')}
    props.update({'axiom.dbpath': str(scratch / 'db'), 'operationcount': '10000',
                  'readproportion': '1', 'updateproportion': '0', 'insertproportion': '0',
                  'scanproportion': '0', 'readmodifywriteproportion': '0'})
    config = root / 'properties.txt'
    config.write_text(''.join(f'{k}={v}\n' for k, v in sorted(props.items())))
    env = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_')}
    env.update(properties(build_phases.F_ROOT / 'runs/F-on/environment.txt'))
    argv = [str(old), '-db', 'axiom', '-P', str(config), '-s', '-load', '-run']
    (root / 'command.json').write_text(json.dumps(argv, indent=2))
    print('STATIC_REPRO_ROOT=' + str(root), flush=True)
    with (root / 'run.log').open('x') as out:
        rc = subprocess.run(argv, stdout=out, stderr=subprocess.STDOUT, env=env).returncode
    text = (root / 'run.log').read_text()
    result = dict(returncode=rc, same_routing_geometry_failure=
                  'FATAL: active incoming routes cannot be represented by destination geometry:' in text,
                  new_phase_driver=False, root=str(root))
    (root / 'result.json').write_text(json.dumps(result, indent=2))
    print(json.dumps(result, indent=2), flush=True)
