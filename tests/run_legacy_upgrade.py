#!/usr/bin/env python3
"""Create pinned legacy fixtures, preserve them, and verify current rewrite/reopen."""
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

def utc(): return datetime.datetime.now(datetime.timezone.utc).isoformat()

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--old', type=Path, required=True)
    parser.add_argument('--current', type=Path, required=True)
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--keys', type=int, required=True)
    parser.add_argument('--phase-timeout-seconds', type=int, required=True)
    parser.add_argument('--old-commit', required=True)
    args = parser.parse_args()
    if args.keys < 1000 or args.phase_timeout_seconds <= 0 or args.old_commit != '2acfe68e0e8397decf969c46c7cfc0e9e1d6255b':
        parser.error('requires the pinned plan commit, at least 1000 keys and a positive phase timeout')
    if any(k.startswith(('AXIOM_', 'RINNE_')) for k in os.environ):
        parser.error('unexpected engine environment; refuse fixture configuration drift')
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        args.output.mkdir(parents=True, exist_ok=False)
        inputs = {str(p.resolve()): sha(p) for p in (args.old, args.current, Path(__file__))}
        env = {**os.environ, 'LANG': 'C', 'LC_ALL': 'C', 'TZ': 'UTC', 'MALLOC_ARENA_MAX': '16'}
        state = dict(state='RUNNING', started_utc=utc(), pid=os.getpid(), old_commit=args.old_commit,
                     inputs_sha256=inputs, steps=[], cases=[], parent_production_complete=False)
        def save():
            temp = args.output / 'status.tmp'
            temp.write_text(json.dumps(state, indent=2) + '\n'); temp.replace(args.output / 'status.json')
        def run(name, binary, mode, database, pool, checksums):
            argv = [str(binary.resolve()), mode, str(database), str(pool), str(args.keys), str(checksums)]
            record = dict(name=name, argv=argv, started_utc=utc())
            state['steps'].append(record); state['phase'] = name; save(); print(utc(), 'START', name, flush=True)
            with (args.output / (name + '.log')).open('x') as log:
                record['exit'] = subprocess.run(argv, env=env, stdout=log, stderr=subprocess.STDOUT,
                                                timeout=args.phase_timeout_seconds).returncode
            record['finished_utc'] = utc(); save()
            if record['exit'] != 0: raise RuntimeError(name + ' failed; inspect retained log')
            print(utc(), 'PASS', name, flush=True)
        try:
            save()
            for mode, binary in (('old', args.old), ('current', args.current)):
                run(mode + '-config', binary, 'fixture-check', args.output / 'unused', '-', args.output / 'unused-checksums')
            configs = []
            for name in ('old', 'current'):
                lines = (args.output / (name + '-config.log')).read_text().splitlines()
                records = [json.loads(line) for line in lines if line.startswith('{')]
                if len(records) != 1: raise RuntimeError('missing or ambiguous fixture configuration record')
                configs.append(records[0])
            if configs[0] != configs[1]: raise RuntimeError('producer/reader fixture configuration differs')
            state['fixture'] = configs[0]; state['configuration_parity'] = 'PASS'; save()
            for backend in ('directory', 'pool'):
                case_root = args.output / backend; golden = case_root / 'golden'; current = case_root / 'current'
                golden.mkdir(parents=True); checksums = case_root / 'checksums.bin'
                pool = golden / 'pool.bin' if backend == 'pool' else '-'
                run(backend + '-create', args.old, 'create', golden / 'db', pool, checksums)
                run(backend + '-old-verify', args.old, 'verify', golden / 'db', pool, checksums)
                seals = {str(p): sha(p) for p in golden.rglob('*') if p.is_file()}
                seals[str(checksums)] = sha(checksums)
                case = dict(backend=backend, golden_sha256=seals); state['cases'].append(case); save()
                shutil.copytree(golden, current)
                pool = current / 'pool.bin' if backend == 'pool' else '-'
                run(backend + '-upgrade', args.current, 'upgrade', current / 'db', pool, checksums)
                run(backend + '-reopen', args.current, 'verify-upgraded', current / 'db', pool, checksums)
                if any(sha(p) != h for p, h in seals.items()): raise RuntimeError('preserved golden fixture changed')
                case['state'] = 'PASS'; case['golden_seals'] = 'PASS'; save()
            if any(sha(p) != h for p, h in inputs.items()): raise RuntimeError('qualification executable changed')
            state.update(state='PASS', final_input_seals='PASS',
                         scope='Pinned legacy native-key-space Directory/pool upgrade, v2 rewrite and reopen. No public namespace migration, interrupted-merge fixture or performance claim.')
        except BaseException as error:
            state.update(state='FAILED', error=repr(error)); raise
        finally:
            state['finished_utc'] = utc(); save()

if __name__ == '__main__': main()
