#!/usr/bin/env python3
"""Freeze qualified binaries and a reviewable comparison; never open a DB."""
import argparse
import datetime
import json
from pathlib import Path
import re
import shutil
import subprocess

from run_semantic_comparison import digest, require, save, utc
from snapshot_profile import PROFILE, PROFILE_PATH, environment, preflight


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--source', type=Path, required=True)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--qualification', type=Path, required=True)
    parser.add_argument('--packet', type=Path, required=True)
    parser.add_argument('--workload', choices=('graph', 'relational', 'relational-mixed'), required=True)
    parser.add_argument('--retained-comparison', type=Path, required=True)
    parser.add_argument('--raw-headroom', type=Path, help='Recorded workload-specific admission estimate')
    args = parser.parse_args()
    require(args.workload != 'relational-mixed' or args.raw_headroom is not None,
            'sustained mixed workload requires a recorded raw headroom estimate')
    source, build, qualification = (path.resolve() for path in (args.source, args.build, args.qualification))
    root, retained = args.packet.resolve(), args.retained_comparison.resolve()
    state = json.loads((qualification / 'status.json').read_text())
    require(state['state'] == 'PASS', 'qualification must have completed')
    sources = json.loads((qualification / 'sources.json').read_text())
    require(state['source'] == str(source), 'qualification source mismatch')
    for name, expected in sources.items():
        require(digest(source / name) == expected, 'source changed since qualification: ' + name)
    finished = datetime.datetime.fromisoformat(state['finished_utc']).timestamp()
    dynamic_libraries = {}
    for engine in ('axiom', 'rocksdb'):
        binary = build / f'{engine}-{args.workload}'
        require(binary.stat().st_mtime <= finished, 'binary rebuilt after qualification')
        require(any(command[0] == str(binary) and '--check-config' not in command
                    for command in state['commands']), 'binary was not exercised by qualification')
        require(any(command[0] == str(binary) and '--check-config' in command
                    for command in state['commands']), 'binary production preflight missing')
    prior = json.loads((retained / 'comparison.json').read_text())
    require(prior['state'] == 'PASS', 'retained reference incomplete')
    require(json.loads((retained / 'axiom/representative/validation.json').read_text())['status'] == 'PASS',
            'retained reference validation incomplete')
    require(not root.exists(), 'new packet directory required')
    root.mkdir(parents=True)
    for name in ('comparison.json', 'axiom/representative/status.json', 'axiom/representative/validation.json'):
        destination = root / 'retained-evidence' / name
        destination.parent.mkdir(parents=True, exist_ok=True); shutil.copy2(retained / name, destination)
    for file in qualification.iterdir():
        if file.is_file():
            destination = root / 'qualification' / file.name
            destination.parent.mkdir(exist_ok=True); shutil.copy2(file, destination)
    for name in sources:
        destination = root / 'source' / name
        destination.parent.mkdir(parents=True, exist_ok=True); shutil.copy2(source / name, destination)
    tools = source / 'bench/workloads'
    for name in ('run_semantic_comparison.py', 'prepare_semantic_comparison.py', 'semantic_workloads.json',
                 'snapshot_profile.py', PROFILE_PATH.name, f'validate_{args.workload.replace("-", "_")}.py'):
        shutil.copy2(tools / name, root / name)
    if args.workload == 'relational-mixed':
        for name in ('relational_mixed_profile.json', 'validate_relational.py'):
            shutil.copy2(tools / name, root / name)
    shutil.copy2(source / 'bench/fiocal.sh', root / 'fiocal.sh')
    if args.raw_headroom:
        shutil.copy2(tools / 'read_pool_headroom.py', root / 'read_pool_headroom.py')
        shutil.copy2(source / 'bench/inspect_storage_pool.py', root / 'inspect_storage_pool.py')
    for name in ('CMakeCache.txt', 'compile_commands.json'):
        shutil.copy2(build / name, root / name)
    spec = {'workload': args.workload, 'commands': {},
            'retained_pool': {'logical_root': str(retained / 'axiom/representative/db'),
                              'device': PROFILE['engines']['axiom']['storage_path'],
                              'serial': 'AWS648C7147E0B6DA632', 'physical_bytes': 3750000000000,
                              'capacity_bytes': PROFILE['raw_capacity_bytes']},
            'filesystem_calibration': {'SIZE': '4G', 'DUR': '30', 'DURC': '30'}}
    if args.raw_headroom:
        spec['raw_headroom'] = json.loads(args.raw_headroom.read_text())
    dimensions = json.loads((root / 'semantic_workloads.json').read_text())[args.workload]
    for engine in ('axiom', 'rocksdb'):
        name = f'{engine}-{args.workload}'
        shutil.copy2(build / name, root / name)
        with (root / (engine + '-dynamic-libraries.txt')).open('w') as log:
            subprocess.run(['ldd', str(root / name)], stdout=log, stderr=subprocess.STDOUT, check=True)
        for library in re.findall(r'(?:=>\s+)?(/[^\s]+)', (root / (engine + '-dynamic-libraries.txt')).read_text()):
            path = Path(library).resolve(); dynamic_libraries[str(path)] = digest(path)
        database = (Path(spec['retained_pool']['logical_root']) / (root.name + '-' + args.workload)
                    if engine == 'axiom' else root / 'rocksdb/db')
        command = [str(root / name), '--db', str(database), '--profile', PROFILE['profile'],
                   '--profile-lock', str(root / PROFILE_PATH.name)]
        for key, value in dimensions.items():
            command.extend(['--' + key, str(value)])
        if args.workload == 'relational-mixed':
            command.extend(['--mixed-profile', str(root / 'relational_mixed_profile.json')])
        spec['commands'][engine] = command
        config = preflight(command, engine, environment(engine))
        save(root / (engine + '-expected-config.json'), config)
    save(root / 'experiment.json', spec)
    files = {str(path.relative_to(root)): digest(path) for path in root.rglob('*') if path.is_file()}
    save(root / 'manifest.json', {'created_utc': utc(), 'qualification': {'state': 'PASS', 'origin': str(qualification)},
                                 'workload': args.workload, 'source': str(source), 'files': files,
                                 'dynamic_libraries': dynamic_libraries})
    print(json.dumps({'packet': str(root), 'files': len(files), 'database_opened': False}, indent=2))


if __name__ == '__main__':
    main()
