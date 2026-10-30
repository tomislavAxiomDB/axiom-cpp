#!/usr/bin/env python3
"""Execute one sealed MyRocks arm under its exact tracked service and KV profile."""
import argparse
import fcntl
import os
from pathlib import Path
import shutil
import signal
import subprocess
import time
from myrocks_runtime import MyRocksRuntime
from innodb_runtime import InnoDBRuntime
from run_representative import cgroup_path, digest, identity, read, run_child, save, utc, verify_memory_allowance


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('plan', type=Path)
    args = parser.parse_args()
    plan = read(args.plan)
    packet = Path(plan['packet'])
    engine = plan['engine']
    assert engine in ('myrocks','innodb') and plan['profile'] == 'validated-production-v1'
    assert packet.is_dir() and not (packet/'tracked-service.status').exists(), 'Arm already started'
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        for path, expected in read(plan['seal'])['files'].items():
            assert digest(path) == expected, f'Sealed input changed: {path}'
        for path in plan['qualification']:
            assert read(path)['returncode'] == 0, f'Qualification failed: {path}'
        group = cgroup_path()
        assert group.name == plan['unit'], 'Wrong tracked unit'
        bounds = {}
        ancestor = group
        while ancestor != Path('/sys/fs/cgroup'):
            bounds[str(ancestor)] = {name: (ancestor/name).read_text().strip() for name in
                ('memory.max','memory.high','cpu.max') if (ancestor/name).exists()}
            ancestor = ancestor.parent
        effective = verify_memory_allowance(plan, group)
        assert (group/'memory.swap.max').read_text().strip() == '0', 'Unapproved swap allowance'
        save(packet/'effective-memory-policy.json', {'policy':plan['memory_allowance'],'effective':effective})
        save(packet/'cgroup-allowance.json', bounds)
        record = {'state': 'RUNNING','engine': engine,'unit': plan['unit'],'started_utc': utc(),
                  'controller_pid': os.getpid(),'controller_start_ticks': identity(os.getpid())['start_ticks']}
        (packet/'tracked-service.status').write_text(f'state=RUNNING\nunit={plan["unit"]}\nservice_pid={os.getpid()}\n'
            f'started_utc={record["started_utc"]}\nresult_dir={packet}\nservice_scope=user\n')
        save(packet/'run-status.json', record)
        environment = {k:v for k,v in os.environ.items() if not k.startswith('AXIOM_') and k not in
            ('LD_PRELOAD','LD_LIBRARY_PATH','MALLOC_CONF','MALLOC_ARENA_MAX','ASAN_OPTIONS','UBSAN_OPTIONS')}
        environment.update(plan['environment'])
        environment['LD_LIBRARY_PATH'] = str(Path(plan['myrocks_root'])/'usr/lib/x86_64-linux-gnu')
        command = [plan['binary'],str(args.plan.resolve()),engine]
        server = None
        try:
            check = subprocess.run(command+['--check-config'], env=environment, capture_output=True, text=True)
            (packet/'preflight.jsonl').write_text(check.stdout)
            (packet/'preflight.stderr').write_text(check.stderr)
            assert check.returncode == 0, 'Native configuration preflight failed'
            import json
            config = json.loads(check.stdout.splitlines()[-1])
            assert config['axiom_effective'] == read(plan['engine_profile'])['engines']['axiom']
            foreign_keys = plan.get('foreign_keys', False)
            extra_indexes = plan.get('extra_indexes', False)
            assert type(foreign_keys) is bool and config['foreign_keys'] == foreign_keys
            assert type(extra_indexes) is bool and config['extra_indexes'] == extra_indexes
            assert not foreign_keys or engine == 'innodb'
            assert not extra_indexes or (engine == 'myrocks' and not foreign_keys)
            assert config['records'] == (1768361142 if foreign_keys or extra_indexes else 999561142)
            assert config['base_rows'] == 941901142 and config['fk_constraints'] == (9 if foreign_keys else 0)
            assert config['mixed_profile'] == read(plan['mixed_profile'])
            scratch = Path(plan['scratch'])
            assert not scratch.exists(), 'Scratch namespace already exists'
            assert shutil.disk_usage(scratch.parent).free >= plan['minimum_scratch_free_bytes'], 'Insufficient scratch space'
            scratch.mkdir()
            runtime_type = InnoDBRuntime if engine == 'innodb' else MyRocksRuntime
            resource_profile = plan['innodb_profile'] if engine == 'innodb' else plan['myrocks_profile']
            server = runtime_type(plan['myrocks_root'],scratch,environment,read(resource_profile))
            assert str(server.socket) == plan['myrocks_socket'], 'Socket profile drift'
            server.start() # verifies every mapped resource knob before workload tables exist
            server.sql('CREATE DATABASE orders_bench')
            events = run_child(packet,command,environment,group,'run',record)
            measured = next(r for r in events if r['event']=='phase' and r.get('phase')=='mixed-measurement')
            assert measured['seconds'] >= 1800 and measured['committed'] > 0
            assert measured['attempts'] == measured['committed']+measured['conflicts']
            assert all(r['attempts']>0 for r in measured['by_type'].values())
            save(packet/'totals.json',events[-1])
            begin=time.monotonic();server.stop();shutdown=time.monotonic()-begin
            begin=time.monotonic();server.start();restart=time.monotonic()-begin
            run_child(packet,command+['--verify',str(packet/'totals.json')],environment,group,'server-restart',record)
            begin=time.monotonic();server.stop()
            save(packet/'server-lifecycle.json',{'shutdown_seconds':shutdown,'restart_seconds':restart,
                'final_shutdown_seconds':time.monotonic()-begin,'verification':'PASS'})
            files=[path.stat() for path in server.data.rglob('*') if path.is_file()]
            save(packet/'storage.json',{'scope':'entire private MariaDB data directory after clean shutdown, including system files and WAL',
                'files':len(files),'logical_bytes':sum(s.st_size for s in files),'allocated_bytes':sum(s.st_blocks*512 for s in files)})
            save(packet/'summary.json',{'state':'PASS','engine':engine,'measurement':measured,'complete':events[-1],
                'resource_profile':resource_profile,'memory_policy':'existing unlimited service allowance',
                'claim_limit':'RUM tradeoff with measured memory/CPU/I/O; no equal total memory, worker-count or universal-ranking claim.',
                'storage_retained_for_review':True})
            record['state']='PASS'
        except BaseException as error:
            record.update(state='FAILED',error=repr(error))
            raise
        finally:
            if server:
                try:
                    server.stop()
                    for path in Path(plan['scratch']).iterdir():
                        if path.is_file():shutil.copy2(path,packet/path.name)
                except BaseException as error:
                    record.update(state='FAILED',cleanup_error=repr(error))
            save(packet/'cgroup-final.json',{name:(group/name).read_text() for name in
                ('memory.current','memory.peak','memory.stat','memory.events','cpu.stat','io.stat') if (group/name).exists()})
            record['finished_utc']=utc()
            save(packet/'run-status.json',record)
            with (packet/'tracked-service.status').open('a') as status:
                status.write(f'state={"EXITED" if record["state"]=="PASS" else "FAILED"}\nfinished_utc={record["finished_utc"]}\n')
        assert record['state']=='PASS',record


if __name__ == '__main__':
    def interrupted(signum, frame):
        raise InterruptedError(f'Tracked service received signal {signum}')
    signal.signal(signal.SIGTERM,interrupted)
    main()
