#!/usr/bin/env python3
"""Interrupt pinned legacy compaction, then verify current rewrite and reopen."""
import argparse
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess


def sha(path):
    with Path(path).open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def utc():
    return datetime.datetime.now(datetime.timezone.utc).isoformat()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--old', type=Path, required=True)
    parser.add_argument('--current', type=Path, required=True)
    parser.add_argument('--golden-qualification', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--phase-timeout-seconds', type=int, default=180)
    parser.add_argument('--phases', nargs='+', choices=('before', 'after', 'l0'),
                        default=['before', 'after', 'l0'])
    args = parser.parse_args()
    if args.phase_timeout_seconds <= 0 or any(k.startswith(('AXIOM_', 'RINNE_')) for k in os.environ):
        parser.error('requires a positive deadline and no inherited engine overrides')
    golden = json.loads((args.golden_qualification / 'status.json').read_text())
    assert golden['state'] == 'PASS' and golden['configuration_parity'] == 'PASS'
    assert golden['old_commit'] == '2acfe68e0e8397decf969c46c7cfc0e9e1d6255b'
    old_config = next(step for step in golden['steps'] if step['name'] == 'old-config')
    keys = old_config['argv'][4]
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        args.output.mkdir(parents=True, exist_ok=False)
        inputs = {str(p.resolve()): sha(p) for p in (args.old, args.current, Path(__file__),
                  args.golden_qualification / 'status.json')}
        state = dict(state='RUNNING', started_utc=utc(), inputs_sha256=inputs,
                     old_commit=golden['old_commit'], steps=[], cases=[], parent_production_complete=False)
        env = {**os.environ, 'LANG': 'C', 'LC_ALL': 'C', 'TZ': 'UTC', 'MALLOC_ARENA_MAX': '16'}

        def save():
            temp = args.output / 'status.tmp'
            temp.write_text(json.dumps(state, indent=2) + '\n'); temp.replace(args.output / 'status.json')

        def run(name, binary, mode, database, pool, checksums, expected=0):
            argv = [str(binary.resolve()), mode, str(database), str(pool), keys, str(checksums)]
            step = dict(name=name, argv=argv, expected_exit=expected, started_utc=utc())
            state['steps'].append(step); save()
            with (args.output / (name + '.log')).open('x') as log:
                code = subprocess.run(argv, env=env, stdout=log, stderr=subprocess.STDOUT,
                                      timeout=args.phase_timeout_seconds).returncode
            step.update(exit=code, finished_utc=utc()); save()
            if code != expected:
                raise RuntimeError(f'{name}: expected exit {expected}, got {code}; retained evidence')
            print(utc(), name, 'PASS', flush=True)

        try:
            for name, binary in (('old', args.old), ('current', args.current)):
                run(name + '-config', binary, 'fixture-check', args.output / 'unused', '-', args.output / 'unused')
                records = [json.loads(line) for line in (args.output / (name + '-config.log')).read_text().splitlines()
                           if line.startswith('{')]
                assert records == [golden['fixture']], 'fixture configuration drift'
            for case in golden['cases']:
                backend = case['backend']; seals = case['golden_sha256']
                assert all(sha(path) == digest for path, digest in seals.items()), 'golden fixture changed'
                source = args.golden_qualification / backend / 'golden'
                checksums = args.golden_qualification / backend / 'checksums.bin'
                for phase in args.phases:
                    expected_exit = {'before': 87, 'after': 88, 'l0': 90}[phase]
                    name = backend + '-' + phase; interrupted = args.output / name / 'interrupted'
                    current = args.output / name / 'current'
                    shutil.copytree(source, interrupted)
                    pool = interrupted / 'pool.bin' if backend == 'pool' else '-'
                    run(name + '-interrupt', args.old, 'interrupt-' + phase, interrupted / 'db', pool,
                        checksums, expected_exit)
                    assert 'INTERRUPT ARMED interrupt-' + phase in (args.output / (name + '-interrupt.log')).read_text()
                    hits = [json.loads(line.removeprefix('INTERRUPT HIT '))
                            for line in (args.output / (name + '-interrupt.log')).read_text().splitlines()
                            if line.startswith('INTERRUPT HIT ')]
                    assert len(hits) == 1 and hits[0]['phase'] == phase, 'missing registration boundary receipt'
                    if phase == 'l0':
                        assert hits[0]['slot'] == 0 and hits[0]['span'] == 1 and hits[0]['complete_slots'] == 1
                    interrupted_seals = {str(p): sha(p) for p in interrupted.rglob('*') if p.is_file()}
                    assert interrupted_seals, 'missing interrupted database'
                    record = dict(name=name, interrupted_sha256=interrupted_seals, boundary=hits[0])
                    state['cases'].append(record); save()
                    shutil.copytree(interrupted, current)
                    pool = current / 'pool.bin' if backend == 'pool' else '-'
                    run(name + '-upgrade', args.current, 'upgrade', current / 'db', pool, checksums)
                    run(name + '-reopen', args.current, 'verify-upgraded', current / 'db', pool, checksums)
                    assert all(sha(path) == digest for path, digest in interrupted_seals.items()), 'interrupted fixture changed'
                    record['state'] = 'PASS'; save()
                assert all(sha(path) == digest for path, digest in seals.items()), 'golden fixture changed'
            assert all(sha(path) == digest for path, digest in inputs.items()), 'qualification inputs changed'
            state.update(state='PASS', phases=args.phases, scope='Unmodified pinned legacy Directory/pool engine with test-only output-registration/open-L0 wrappers. Receipts identify actual fragment publication or exactly one filled slot in the established K=2 generation. Exact full model, current-format rewrite and reopen. Bounded selected boundaries, not exhaustive crash coverage.')
        except BaseException as error:
            state.update(state='FAILED', error=repr(error)); raise
        finally:
            state['finished_utc'] = utc(); save()


if __name__ == '__main__':
    main()
