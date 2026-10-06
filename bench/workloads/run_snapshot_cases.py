#!/usr/bin/env python3
"""Fixed snapshot qualifications or one candidate; caller holds benchmark flock."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess

from run_batch_cases import ENVIRONMENT, save, utc
from validate_snapshot_reads import validate, validate_reopen
from snapshot_profile import PROFILE, PROFILE_NAME, PROFILE_PATH, environment as production_environment, preflight, verify_packet_profile

QUALIFICATION = [
    ('empty-values', 257, 127, 2, 0, 16, 1, 0, 4, 0),
    ('spanning-values', 101, 67, 1, 8192, 8, 1, 0, 4, 0),
    ('retained-churn', 100003, 1000, 3, 128, 24, 1, 0, 4, 0),
    ('sparse-churn', 100003, 1000, 3, 128, 24, 10, 0, 4, 0),
    ('sampled-churn', 100003, 1000, 3, 128, 24, 10, 1000, 4, 0),
    ('concurrent-readers', 100003, 12289, 3, 128, 24, 10, 1000, 96, 1),
]


def command_for(binary, directory, case, production):
    name, records, queries, writers, value_bytes, memtable_mib, churn_stride, validation_keys, readers, read_seconds = case
    command = [str(binary), '--db', str(directory / 'db'), '--records', str(records),
               '--queries', str(queries), '--writers', str(writers), '--value-bytes', str(value_bytes),
               '--memtable-mib', str(memtable_mib), '--churn-stride', str(churn_stride),
               '--validation-keys', str(validation_keys), '--readers', str(readers),
               '--read-seconds', str(read_seconds), '--profile',
               PROFILE_NAME if production else 'correctness-fixture']
    if production:
        command += ['--profile-lock', str(PROFILE_PATH)]
    return command


REPRESENTATIVE = ('representative', 1000000000, 200000, 16, 128, 608, 10, 200000, 96, 60)


def run(root, binary, digest, case, production=False):
    name, records, queries, writers, value_bytes, memtable_mib, churn_stride, validation_keys, readers, read_seconds = case
    directory = root / name
    command = command_for(binary, directory, case, production)
    environment = {key: value for key, value in os.environ.items()
                   if not key.startswith('AXIOM_') and key not in ('LD_PRELOAD', 'MALLOC_CONF')}
    environment.update(ENVIRONMENT)
    engine = 'rocksdb' if binary.name.startswith('rocksdb-') else 'axiom'
    if production:
        environment = production_environment(engine)
        config = preflight(command, engine, environment)
    directory.mkdir()
    if production:
        save(directory / 'preflight.json', config)
    expected = {'engine': engine, 'db': str(directory / 'db'), 'records': records, 'queries': queries,
                'writers': writers, 'value_bytes': value_bytes, 'read_callers': readers, 'read_seconds': read_seconds,
                'profile': PROFILE_NAME if production else 'correctness-fixture',
                'memtable_bytes': PROFILE['engines'][engine]['memtable_bytes'] if production else memtable_mib << 20,
                'churn_stride': churn_stride, 'validation_keys': validation_keys}
    save(directory / 'expected.json', expected)
    status = {'case': name, 'state': 'STARTING', 'started_utc': utc(), 'command': command,
              'environment': PROFILE['environment'][engine] if production else ENVIRONMENT, 'binary_sha256': digest}
    save(directory / 'status.json', status)
    with (directory / 'output.jsonl').open('x') as output, (directory / 'engine.log').open('x') as log:
        process = subprocess.Popen(command, env=environment, stdout=output, stderr=log)
        status.update(state='RUNNING', native_pid=process.pid)
        status['native_start_ticks'] = Path(f'/proc/{process.pid}/stat').read_text().rsplit(')', 1)[1].split()[19]
        save(directory / 'status.json', status)
        print(json.dumps({'case': name, 'state': 'RUNNING', 'pid': process.pid}), flush=True)
        code = process.wait()
    status.update(returncode=code, finished_utc=utc(), state='NATIVE_COMPLETE')
    save(directory / 'status.json', status)
    try:
        if code:
            raise RuntimeError(f'{name}: native exit {code}')
        result = validate(directory / 'output.jsonl', expected)
        if not production:
            reopen_command = [*command, '--reopen-only', '1']
            status.update(state='REOPENING', reopen_command=reopen_command,
                          initial_native_pid=status['native_pid'],
                          initial_native_start_ticks=status['native_start_ticks'])
            with (directory / 'reopen-output.jsonl').open('x') as output, \
                    (directory / 'reopen-engine.log').open('x') as log:
                process = subprocess.Popen(reopen_command, env=environment, stdout=output, stderr=log)
                status.update(native_pid=process.pid, native_start_ticks=Path(f'/proc/{process.pid}/stat')
                              .read_text().rsplit(')', 1)[1].split()[19])
                save(directory / 'status.json', status)
                print(json.dumps({'case': name, 'state': 'REOPENING', 'pid': process.pid}), flush=True)
                status['reopen_returncode'] = process.wait()
            if status['reopen_returncode']:
                raise RuntimeError(f'{name}: reopen-only native exit {status["reopen_returncode"]}')
            reopened = validate_reopen(directory / 'reopen-output.jsonl', expected)
            save(directory / 'reopen-validation.json', reopened)
            result['reopen_only_model_checks'] = reopened['model_checks']
    except BaseException as error:
        status.update(state='FAILED', failure=str(error))
        save(directory / 'status.json', status)
        raise
    save(directory / 'validation.json', result)
    status['state'] = 'PASS'
    status['finished_utc'] = utc()
    save(directory / 'status.json', status)
    print(json.dumps({'case': name, 'state': 'PASS', 'max_rss_kib': result['max_rss_kib']}), flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('packet', type=Path)
    parser.add_argument('mode', choices=('qualify', 'representative'))
    parser.add_argument('--engine', choices=('axiom', 'rocksdb'), default='axiom')
    args = parser.parse_args()
    root = args.packet.resolve()
    binary = root / f'{args.engine}-snapshot-reads'
    digest = hashlib.sha256(binary.read_bytes()).hexdigest()
    manifest = json.loads((root / 'manifest.json').read_text())
    if manifest['binary_sha256'] != digest:
        raise RuntimeError('binary differs from manifest')
    if args.mode == 'representative':
        verify_packet_profile(root, manifest)
        for case in QUALIFICATION:
            status = json.loads((root / case[0] / 'status.json').read_text())
            if status['state'] != 'PASS' or status['binary_sha256'] != digest:
                raise RuntimeError('all fixed cases must qualify this binary')
        cases = [REPRESENTATIVE]
    else:
        cases = QUALIFICATION
    for case in cases:
        run(root, binary, digest, case, args.mode == 'representative')


if __name__ == '__main__':
    main()
