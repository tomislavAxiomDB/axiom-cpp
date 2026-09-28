#!/usr/bin/env python3
"""Small native content and continuous-lifecycle gates, never performance scores."""
import argparse
import fcntl
import json
import os
import pathlib
import shlex
import shutil
import subprocess
import tempfile
import build_phases
import validate_phases

HERE = pathlib.Path(__file__).resolve().parent
SCHEDULE = 'C:2000,A:2000,E:2000,M1:2000,C:2000'


def properties(path):
    return dict(line.split('=', 1) for line in path.read_text().splitlines()
                if '=' in line and not line.lstrip().startswith('#'))


def old_args(path):
    result = {}
    args = shlex.split(path.read_text())
    for i, token in enumerate(args[:-1]):
        if token == '-P':
            result.update(properties(pathlib.Path(args[i + 1])))
    for i, token in enumerate(args[:-1]):
        if token == '-p':
            key, value = args[i + 1].split('=', 1)
            result[key] = value
    return result


def main(root):
    build_phases.no_measurement()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        build_phases.no_measurement()
        result = json.loads((root / 'build-result.json').read_text())
        for name, sha in result['binaries'].items():
            assert build_phases.digest(root / 'bin' / name) == sha
        qualify(root)


def qualify(root):
    output = root / 'qualification-production'
    output.mkdir()
    for name in ('qualify_phases.py', 'validate_phases.py', 'test_transition_tools.py',
                 'transition_inputs.py', 'report_phases.py', 'build_phases.py'):
        shutil.copy2(HERE / name, output / name)
    with (output / 'tool-gates.log').open('x') as out:
        subprocess.run(['python3', '-B', str(output / 'test_transition_tools.py')],
                       stdout=out, stderr=subprocess.STDOUT, check=True)
    scratch = pathlib.Path(tempfile.mkdtemp(prefix='axiom-phase-native.', dir='/mnt/nvme1'))
    (output / 'scratch.json').write_text(json.dumps({'scratch': str(scratch)}, indent=2))
    common = dict(recordcount='10000000', operationcount='0', doload='true', dotransaction='true',
                  loadthreadcount='4', runthreadcount='8', fieldcount='1', fieldlength='120',
                  readallfields='true', writeallfields='true', keyencoding='uint64be',
                  insertorder='hashed', requestdistribution='zipfian', minscanlength='1',
                  maxscanlength='100', scanlengthdistribution='uniform')
    sources = {
        'rocks': pathlib.Path('/home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe/runs/rocks-M1.f17sZw7S'),
        'splinter': pathlib.Path('/home/ubuntu/axiom-splinter-lock-fixed.20260924.4eue_2iz/runs/mixed')}
    reports = {}
    env = {k: v for k, v in os.environ.items()
           if not k.startswith('AXIOM_') and k not in ('MALLOC_CONF', 'LD_PRELOAD', 'LD_LIBRARY_PATH', 'MALLOC_ARENA_MAX')}
    env.update(TZ='UTC', LC_ALL='C')
    for arm in ('axiom-on', 'axiom-off', 'rocks', 'splinter'):
        engine = arm.split('-')[0]
        arm_env = dict(env)
        if engine == 'axiom':
            arm_env.update(properties(build_phases.F_ROOT / 'runs/F-off/environment.txt'))
        for mode in ('content', 'phases'):
            directory = output / (arm + '-' + mode)
            directory.mkdir()
            props = old_args((build_phases.F_ROOT / 'runs/F-on' if engine == 'axiom' else sources[engine]) / 'command.txt')
            props.update(common)
            if mode == 'content':
                props['recordcount'] = '64'
            if engine == 'axiom':
                props.update({'axiom.dbpath': str(scratch / directory.name), 'axiom.storage_backend': 'directory',
                              'axiom.storage_path': '', 'axiom.trlmap_governor_fill': '0.785',
                              'axiom.align_small_records': 'true', 'axiom.page_cache_share_pipeline': str(arm.endswith('-on')).lower(),
                              'axiom.routing_samples_path': str(directory / 'routing-samples.tsv'),
                              'axiom.memory_samples_path': str(directory / 'memory-samples.tsv')})
            elif engine == 'rocks':
                props['rocksdb.dbname'] = str(scratch / directory.name)
            else:
                props.update({'splinterdb.dbpath': str(scratch / (directory.name + '.db')),
                              'splinterdb.disk_gb': '8', 'splinterdb.open_existing': 'false'})
            if mode == 'phases':
                props.update({'phase.schedule': SCHEDULE, 'phase.seed': '20260925',
                              'phase.insert_budget': '1000000', 'phase.sample_ms': '100',
                              'phase.output': str(directory / 'phases.jsonl')})
            config = directory / 'properties.txt'
            config.write_text(''.join(f'{k}={v}\n' for k, v in sorted(props.items())))
            dbname = {'axiom': 'axiom', 'rocks': 'rocksdb', 'splinter': 'splinterdb'}[engine]
            command = ([str(root / 'bin' / ('native-' + engine)), dbname, str(config)] if mode == 'content'
                       else [str(root / 'bin' / engine), '-db', dbname, '-P', str(config), '-load', '-run'])
            (directory / 'command.json').write_text(json.dumps(command, indent=2))
            with (directory / 'run.log').open('x') as out:
                subprocess.run(command, stdout=out, stderr=subprocess.STDOUT, env=arm_env, check=True)
            if mode == 'content':
                assert 'PASS native values, overwrites, scans, EOF, preparation and clean reopen' in (directory / 'run.log').read_text()
                reports[directory.name] = {'validation': 'PASS', 'kind': 'content and reopen'}
            else:
                metrics = validate_phases.check_metrics(directory / 'phases.jsonl', 10000000, SCHEDULE, 8)
                metrics['native'] = validate_phases.check_native((directory / 'run.log').read_text(), engine, False,
                                                                arm.endswith('-on'), metrics)
                metrics['validation'] = 'PASS'
                (directory / 'summary.json').write_text(json.dumps(metrics, indent=2))
                reports[directory.name] = {'validation': 'PASS', 'kind': 'continuous phases'}
    (root / 'qualification-result.json').write_text(json.dumps({
        'state': 'QUALIFIED', 'gates': reports,
        'scope': 'common driver content/lifecycle with production memory/tier settings; directory/file native checks',
        'known_failed_out_of_profile_check': {
            'new_driver': str(root / 'qualification/axiom-on-phases'),
            'unchanged_static_driver': '/home/ubuntu/axiom-tiny-static-check.vst4kgqo',
            'settings': '256KiB shard,8MiB pipeline,k_l0=2; fails during load before workload',
            'issue': 'active incoming routes cannot be represented by destination geometry',
            'resolution': 'OPEN; not waived or claimed fixed by production-profile qualification'}}, indent=2))
    # Bind the actual qualified binaries, frozen source, tests and all eight
    # native gate outputs. No status-only certificate can qualify new bytes.
    expected = json.loads((root / 'build-result.json').read_text())
    for name, sha in expected['binaries'].items():
        assert build_phases.digest(root / 'bin' / name) == sha
    for name, sha in json.loads((root / 'source-hashes.json').read_text()).items():
        assert build_phases.digest(root / name) == sha
    with (root / 'qualified-artifacts.sha256').open('x') as manifest:
        for path in sorted(p for p in root.rglob('*') if p.is_file() and p.name != 'qualified-artifacts.sha256'):
            manifest.write(build_phases.digest(path) + '  ' + str(path) + '\n')
    print('PASS native qualification: ' + ', '.join(reports), flush=True)


if __name__ == '__main__':
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('root', type=pathlib.Path)
    main(p.parse_args().root.resolve())
