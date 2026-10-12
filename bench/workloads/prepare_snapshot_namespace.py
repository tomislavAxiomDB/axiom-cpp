#!/usr/bin/env python3
"""Freeze the qualified snapshot adapter; never open a database or format storage."""
import argparse
import json
from pathlib import Path
import re
import shutil
import subprocess

from run_semantic_comparison import digest, require, save, utc
from run_snapshot_cases import REPRESENTATIVE, command_for
from run_snapshot_namespace import retained_control
from snapshot_profile import PROFILE, PROFILE_PATH, environment, preflight


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('source', 'build', 'qualification', 'packet', 'retained'):
        parser.add_argument('--' + name, type=Path, required=True)
    args = parser.parse_args()
    source, build, gate, root, prior = (getattr(args, name).resolve()
        for name in ('source', 'build', 'qualification', 'packet', 'retained'))
    state = json.loads((gate / 'status.json').read_text())
    require(state['state'] == 'PASS' and state['source'] == str(source), 'native qualification incomplete')
    sources = json.loads((gate / 'sources.json').read_text())
    for name, expected in sources.items():
        require(digest(source / name) == expected, 'source changed after qualification: ' + name)
    binary = build / 'axiom-snapshot-namespace-reads'
    require(digest(binary) == state['binary_sha256'], 'qualified binary changed')
    runner_gate = json.loads((gate / 'runner-qualification.json').read_text())
    require(runner_gate['state'] == 'PASS', 'runner qualification incomplete')
    for name, expected in runner_gate['files'].items():
        require(digest(source / name) == expected, 'runner changed after qualification: ' + name)
    require(not root.exists(), 'new packet directory required')
    root.mkdir(parents=True)
    for path in gate.rglob('*'):
        if path.is_file():
            target = root / 'qualification' / path.relative_to(gate)
            target.parent.mkdir(parents=True, exist_ok=True); shutil.copy2(path, target)
    for name in sources.keys() | runner_gate['files'].keys():
        target = root / 'source' / name
        target.parent.mkdir(parents=True, exist_ok=True); shutil.copy2(source / name, target)
    for name in ('run_snapshot_namespace.py', 'run_semantic_comparison.py', 'snapshot_profile.py',
                 'validate_snapshot_reads.py', 'read_pool_headroom.py', PROFILE_PATH.name):
        shutil.copy2(source / 'bench/workloads' / name, root / name)
    shutil.copy2(source / 'bench/inspect_storage_pool.py', root / 'inspect_storage_pool.py')
    shutil.copy2(binary, root / binary.name)
    for name in ('CMakeCache.txt', 'compile_commands.json'):
        shutil.copy2(build / name, root / name)
    libraries = subprocess.check_output(['ldd', str(root / binary.name)], text=True)
    (root / 'dynamic-libraries.txt').write_text(libraries)
    dynamic = {str(Path(path).resolve()): digest(Path(path).resolve())
               for path in re.findall(r'(?:=>\s+)?(/[^\s]+)', libraries)}
    logical_root = prior / 'axiom/representative/db'
    command = command_for(root / binary.name, root, REPRESENTATIVE, True)
    command[command.index('--db') + 1] = str(logical_root / (root.name + '-snapshot'))
    command[command.index('--profile-lock') + 1] = str(root / PROFILE_PATH.name)
    config = preflight(command, 'axiom', environment('axiom'))
    save(root / 'axiom-expected-config.json', config)
    original = prior / 'axiom/representative/output.jsonl'
    rows = [json.loads(line) for line in original.read_text().splitlines()]
    require(rows[-1]['event'] == 'complete' and rows[-1]['status'] == 'PASS', 'reference Axiom incomplete')
    spec = {'workload': 'snapshot-namespace', 'commands': {'axiom': command},
        'retained_pool': {'logical_root': str(logical_root), 'device': PROFILE['engines']['axiom']['storage_path'],
                         'serial': 'AWS648C7147E0B6DA632', 'physical_bytes': 3750000000000,
                         'capacity_bytes': PROFILE['raw_capacity_bytes']},
        'raw_headroom': {'required_bytes': 2 * rows[-1]['disk_bytes'],
                         'basis': 'two completed reference database footprints for resident data plus overlapping compaction output; admission estimate, not an engine capacity setting',
                         'reference_output': str(original), 'reference_sha256': digest(original)}}
    save(root / 'experiment.json', spec)
    save(root / 'retained-control.json', retained_control(prior, spec, {'axiom': config}))
    files = {str(path.relative_to(root)): digest(path) for path in root.rglob('*') if path.is_file()}
    save(root / 'manifest.json', {'created_utc': utc(), 'qualification': {'state': 'PASS', 'origin': str(gate)},
                                'files': files, 'dynamic_libraries': dynamic})
    print(json.dumps({'packet': str(root), 'files': len(files), 'database_opened': False}))


if __name__ == '__main__':
    main()
