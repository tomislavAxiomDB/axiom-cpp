#!/usr/bin/env python3
"""Run one sealed SQLite disk/WAL/FULL/FK arm and verify a new-process reopen."""
import argparse
import fcntl
import json
import os
from pathlib import Path
import shutil
import signal
import subprocess
import time
from run_representative import cgroup_path, digest, identity, read, run_child, save, utc, verify_memory_allowance


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('plan', type=Path)
    args = parser.parse_args()
    plan = read(args.plan); packet = Path(plan['packet'])
    assert plan['engine'] == 'sqlite' and plan['profile'] == 'validated-production-v1'
    assert packet.is_dir() and not (packet / 'tracked-service.status').exists()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        for path, expected in read(plan['seal'])['files'].items():
            assert digest(path) == expected, f'Sealed input changed: {path}'
        for receipt in plan['qualification']:
            assert read(receipt)['returncode'] == 0, f'Qualification failed: {receipt}'
        group = cgroup_path(); assert group.name == plan['unit'], 'Wrong tracked unit'
        effective = verify_memory_allowance(plan, group)
        assert (group / 'memory.swap.max').read_text().strip() == '0'
        bounds = {}; ancestor = group
        while ancestor != Path('/sys/fs/cgroup'):
            bounds[str(ancestor)] = {n: (ancestor / n).read_text().strip() for n in
                ('memory.max', 'memory.high', 'memory.swap.max', 'cpu.max') if (ancestor / n).exists()}
            ancestor = ancestor.parent
        save(packet / 'cgroup-allowance.json', bounds)
        save(packet / 'effective-memory-policy.json', {'policy': plan['memory_allowance'], 'effective': effective})
        record = {'state': 'RUNNING', 'engine': 'sqlite', 'unit': plan['unit'], 'started_utc': utc(),
                  'controller_pid': os.getpid(), 'controller_start_ticks': identity(os.getpid())['start_ticks'],
                  'invocation_id': os.environ.get('INVOCATION_ID')}
        (packet / 'tracked-service.status').write_text(f'state=RUNNING\nunit={plan["unit"]}\nservice_pid={os.getpid()}\n'
            f'started_utc={record["started_utc"]}\nresult_dir={packet}\nservice_scope=user\n')
        save(packet / 'run-status.json', record)
        environment = {k: v for k, v in os.environ.items() if not k.startswith('AXIOM_') and k not in
            ('LD_PRELOAD', 'LD_LIBRARY_PATH', 'MALLOC_CONF', 'MALLOC_ARENA_MAX', 'ASAN_OPTIONS', 'UBSAN_OPTIONS')}
        environment.update(plan['environment'])
        environment['LD_LIBRARY_PATH'] = plan['dependency_library_path']
        command = [plan['binary'], str(args.plan.resolve()), 'sqlite']
        try:
            check = subprocess.run(command + ['--check-config'], env=environment, capture_output=True, text=True)
            (packet / 'preflight.jsonl').write_text(check.stdout); (packet / 'preflight.stderr').write_text(check.stderr)
            assert check.returncode == 0, 'Native configuration preflight failed before DB creation'
            rows = [json.loads(line) for line in check.stdout.splitlines()]
            config = next(row for row in rows if row['event'] == 'config')
            sqlite_config = next(row for row in rows if row['event'] == 'sqlite-config')
            assert config['axiom_effective'] == read(plan['engine_profile'])['engines']['axiom']
            assert plan['foreign_keys'] is True and config['foreign_keys'] is True
            assert plan.get('extra_indexes', False) is False and config['extra_indexes'] is False
            assert config['records'] == 1768361142 and config['base_rows'] == 941901142
            assert config['fk_constraints'] == 9 and config['secondary_indexes'] == 4
            assert config['mixed_profile'] == read(plan['mixed_profile'])
            assert sqlite_config['profile'] == read(plan['sqlite_profile'])
            scratch = Path(plan['scratch'])
            assert scratch.parent.resolve() == packet.parent.resolve()
            assert Path(plan['sqlite_path']) == scratch / 'orders.db'
            assert sqlite_config['path'] == plan['sqlite_path']
            assert not scratch.exists(), 'SQLite scratch already exists'
            assert shutil.disk_usage(scratch.parent).free >= plan['minimum_scratch_free_bytes']
            scratch.mkdir()
            events = run_child(packet, command, environment, group, 'run', record)
            measured = next(r for r in events if r['event'] == 'phase' and r.get('phase') == 'mixed-measurement')
            assert measured['seconds'] >= 1800 and measured['committed'] > 0
            assert measured['attempts'] == measured['committed'] + measured['conflicts']
            assert all(r['attempts'] > 0 for r in measured['by_type'].values())
            save(packet / 'totals.json', events[-1])
            start = time.monotonic()
            run_child(packet, command + ['--verify', str(packet / 'totals.json')], environment, group, 'process-restart', record)
            save(packet / 'process-lifecycle.json', {'new_process_verification_seconds': time.monotonic()-start,
                'verification': 'PASS', 'scope': 'Independent native process opens persisted SQLite file and validates acknowledged totals'})
            files = [path.stat() for path in scratch.rglob('*') if path.is_file()]
            save(packet / 'storage.json', {'scope': 'Whole private SQLite directory after all connections and verification process close, including any retained WAL/SHM',
                'files': len(files), 'logical_bytes': sum(s.st_size for s in files), 'allocated_bytes': sum(s.st_blocks*512 for s in files)})
            save(packet / 'summary.json', {'state': 'PASS', 'engine': 'sqlite', 'measurement': measured, 'complete': events[-1],
                'resource_profile': plan['sqlite_profile'], 'memory_policy': plan['memory_allowance'],
                'claim_limit': 'Native SQLite WAL/FULL/FK profile at full scale; report native single-writer behavior and total measured cache memory.',
                'storage_retained_for_review': True})
            record['state'] = 'PASS'
        except BaseException as error:
            record.update(state='FAILED', error=repr(error)); raise
        finally:
            save(packet / 'cgroup-final.json', {n: (group/n).read_text() for n in
                ('memory.current', 'memory.peak', 'memory.stat', 'memory.events', 'cpu.stat', 'io.stat') if (group/n).exists()})
            record['finished_utc'] = utc(); save(packet / 'run-status.json', record)
            with (packet / 'tracked-service.status').open('a') as status:
                status.write(f'state={"EXITED" if record["state"]=="PASS" else "FAILED"}\nfinished_utc={record["finished_utc"]}\n')
        assert record['state'] == 'PASS', record


if __name__ == '__main__':
    def interrupted(signum, frame):
        raise InterruptedError(f'Tracked service received signal {signum}')
    signal.signal(signal.SIGTERM, interrupted)
    main()
