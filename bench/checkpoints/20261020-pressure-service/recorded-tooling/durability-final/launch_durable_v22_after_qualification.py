#!/usr/bin/env python3
"""Freeze the qualified correction and launch its unchanged representative TX profile."""
import ast
import datetime
import fcntl
import hashlib
import json
import os
import re
from pathlib import Path
import shutil
import subprocess
import time

R = Path(__file__).resolve().parent
W = Path('/home/ubuntu/axiom-pressure-service')
Q = R / 'barrier-tail-v22'
PACKET = R / 'relational-durable-v22'
state = {'state': 'WAITING_FOR_QUALIFICATION', 'pid': os.getpid()}

def sha(path):
    h = hashlib.sha256()
    with Path(path).open('rb') as source:
        while data := source.read(4 << 20): h.update(data)
    return h.hexdigest()

def write(path, value):
    path.write_text(json.dumps(value, indent=2) + '\n')

def save():
    state['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
    write(Q / 'candidate-launch-status.json', state)

save()
try:
    while True:
        qualified = json.loads((Q / 'qualification-status.json').read_text())
        if qualified['state'] in ('PASS', 'FAILED'): break
        time.sleep(1)
    assert qualified['state'] == 'PASS', qualified.get('error')
    while True:
        retirement = json.loads((R/'namespace-retirement-v22/status.json').read_text())
        if retirement['state'] in ('PASS','FAILED'): break
        time.sleep(1)
    assert retirement['state'] == 'PASS' and retirement['permission_restore'] == 'PASS', retirement
    assert retirement['deletion']['namespace'] == 'axiom-durable-tx-v18.20261021'
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        assert not PACKET.exists(), 'candidate packet already exists'
        PACKET.mkdir()
        state['state'] = 'FINAL_DRIVER_CHECK'
        save()
        # The shared driver's source/configuration is unchanged. Check the
        # final uninstrumented Axiom binary's synchronous path once; RocksDB
        # is unchanged and its previous checks remain valid.
        checks = Q / 'driver-check'
        checks.mkdir()
        old_checks = json.loads((R / 'durability-driver-checks/results.json').read_text())
        argv = next(x['argv'] for x in old_checks if x['name'] == 'axiom-sync').copy()
        argv[argv.index('--db') + 1] = str(checks / 'db')
        env = {k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and
               k not in ('LD_PRELOAD', 'MALLOC_CONF', 'MALLOC_ARENA_MAX')}
        with (checks / 'diagnostic.jsonl').open('w') as out, (checks / 'stderr.log').open('w') as err:
            completed = subprocess.run(argv, env=env, stdout=out, stderr=err)
        assert completed.returncode == 0, 'final small Axiom driver failed'
        validator = W / 'bench/workloads/validate_relational_mixed.py'
        valid = subprocess.run(['/usr/bin/python3', str(validator), str(checks / 'diagnostic.jsonl'),
                                '--durable-transactions'], text=True, capture_output=True)
        (checks / 'validation.log').write_text(valid.stdout + valid.stderr)
        assert valid.returncode == 0, 'final small driver validation failed'
        write(checks / 'result.json', {'state': 'PASS', 'argv': argv,
                                      'scope': 'Small correctness settings; not representative performance.'})

        old_manifest = json.loads((R / 'source-v21-manifest.json').read_text())
        changed = json.loads((Q / 'source-manifest.json').read_text())
        for name, hashes in changed.items():
            assert sha(W / name) == hashes['after'], name
        for name, digest in old_manifest['files'].items():
            if name not in changed and (Path(name).suffix in ('.cpp', '.cc', '.c', '.h', '.hpp') or
                                         Path(name).name == 'CMakeLists.txt'):
                assert sha(W / name) == digest, 'unqualified source change: ' + name
        snapshot = R / 'source-v22'
        snapshot.mkdir()
        files = {}
        for name in old_manifest['files']:
            dest = snapshot / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(W / name, dest)
            files[name] = sha(dest)
        manifest = dict(old_manifest, created_utc=datetime.datetime.now(datetime.timezone.utc).isoformat(),
                        snapshot=str(snapshot), files=files, parent_manifest=str(R / 'source-v21-manifest.json'))
        write(R / 'source-v22-manifest.json', manifest)
        bindir = R / 'durability-v22-bin'
        bindir.mkdir()
        binary = bindir / 'axiom-relational-mixed'
        shutil.copy2('/mnt/ebs-archive/axiom-durability-workload/axiom-relational-mixed', binary)
        qualification = {'state': 'PASS', 'release': qualified['release'],
            'asan_ubsan': qualified['asan_ubsan'],
            'previous_engine_dependency_reproduced': True,
            'final_axiom_sync_driver': str(checks / 'result.json'),
            'binary_sha256': sha(binary), 'source_manifest_sha256': sha(R / 'source-v22-manifest.json'),
            'scope': 'Correctness qualification; performance remains to be measured.'}
        write(R / 'validation-durability-v22.json', qualification)
        old_packet = R / 'relational-durable-v21'
        for name in ('snapshot_production_profile.json', 'relational_mixed_profile.json'):
            shutil.copy2(old_packet / name, PACKET / name)
        old_plan = json.loads((old_packet / 'plan.json').read_text())
        plan = json.loads(json.dumps(old_plan).replace('v21', 'v22'))
        plan['argv'] = [x.replace('axiom-durable-tx-v22.20261021', 'axiom-durable-tx-v22.20261022') for x in plan['argv']]
        plan.update(state='PREPARED', binary_sha256=sha(binary),
                    source_difference_caveat='Qualified v17 ownership correction, WAL durability, bounded barrier pipeline, bottom sibling growth and pending-tail preparation at barrier claim relative to retained v16. Same fresh-load lifecycle as v18/v19/v20/v21; retained v16 restored a post-load image.',
                    previous_candidate=json.loads((old_packet / 'summary.json').read_text()),
                    preserve=old_plan['preserve'] + ' V18 namespace was retired after verified archive; retain v19/v20/v21 and original F. Latest completed packet: ' + str(old_packet))
        assert plan['environment'] == old_plan['environment']
        assert plan['argv'][0] == str(binary)
        write(PACKET / 'plan.json', plan)
        runner = (R / 'run_relational_durable_v18.py').read_text().replace('v18', 'v22')
        # Preserve all retained namespaces; reject inadequate free space before
        # database creation, using the observed predecessor peak as a minimum.
        needle = "        ns = pathlib.Path(plan['argv'][plan['argv'].index('--db') + 1]).name"
        assert runner.count(needle) == 1
        runner = runner.replace(needle, """        prior_growth = []
        for previous_name in ['relational-durable-v18', 'relational-durable-v19', 'relational-durable-v20', 'relational-durable-v21']:
            prior = json.loads((ROOT / previous_name / 'catalog-before.json').read_text())
            rows = [json.loads(line) for line in (ROOT / previous_name / 'diagnostic.jsonl').read_text().splitlines()]
            for row in rows:
                if row.get('event') == 'resources':
                    prior_growth.append(row['after']['shared_pool_peak_allocated_bytes'] - prior['allocated_bytes'])
            stopped = ROOT / previous_name / 'catalog-stopped.json'
            if stopped.exists():
                prior_growth.append(json.loads(stopped.read_text())['allocated_bytes'] - prior['allocated_bytes'])
        assert before['allocated_bytes'] + max(prior_growth) < CAPACITY - before['info']['data_start_bytes'], 'insufficient pool headroom'
""" + needle)
        ast.parse(runner)
        (R / 'run_relational_durable_v22.py').write_text(runner)
        monitor = (R / 'status_durable_v21.py').read_text().replace('v21', 'v22')
        (R / 'status_durable_v22.py').write_text(monitor)
        state['state'] = 'READY'
        state['binary_sha256'] = sha(binary)
        state['packet'] = str(PACKET)
        save()
    # The run controller takes the same exclusive lock and repeats binary,
    # source, effective configuration, serial, idle-device and namespace checks.
    command = ['systemd-run', '--user', '--unit=axiom-ycsb-eval-relational-durable-v22',
               '--property=WorkingDirectory=' + str(R), '--property=LimitNOFILE=1048576',
               '--property=MemoryMax=infinity', '--property=MemoryHigh=infinity',
               '--property=MemorySwapMax=infinity',
               '--property=StandardOutput=append:' + str(PACKET / 'controller.log'),
               '--property=StandardError=append:' + str(PACKET / 'controller.log'),
               '/usr/bin/python3', str(R / 'run_relational_durable_v22.py')]
    subprocess.run(command, check=True)
    state['state'] = 'LAUNCHED'
    state['unit'] = 'axiom-ycsb-eval-relational-durable-v22.service'
    save()
except BaseException as error:
    state['state'] = 'FAILED'
    state['error'] = repr(error)
    save()
    raise
