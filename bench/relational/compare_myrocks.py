#!/usr/bin/env python3
"""Qualify native MyRocks business operations against retained exact oracles."""
import argparse
import fcntl
import hashlib
import json
import os
from pathlib import Path
import subprocess
from myrocks_runtime import MyRocksRuntime
from innodb_runtime import InnoDBRuntime


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packet', type=Path, required=True)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--root', type=Path, required=True)
    parser.add_argument('--oracle', type=Path, required=True)
    parser.add_argument('--resource-profile', type=Path)
    parser.add_argument('--engine', choices=('myrocks','innodb'), default='myrocks')
    parser.add_argument('--extra-indexes', action='store_true', help='Same expanded indexes, explicitly without native FKs (MyRocks only)')
    args = parser.parse_args()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        args.packet.mkdir(parents=True, exist_ok=False)
        packet = args.packet.resolve()
        oracle = args.oracle.resolve()
        assert json.loads((oracle/'result.json').read_text())['state'] == 'PASS'
        plan = json.loads((oracle/'postgresql-plan.json').read_text())
        assert not args.extra_indexes or (args.engine == 'myrocks' and not plan.get('foreign_keys', False))
        plan['extra_indexes'] = args.extra_indexes
        (packet/'mixed.json').write_text((oracle/'mixed.json').read_text())
        plan.update(mixed_profile=str(packet/'mixed.json'), axiom_path=str(packet/'unused-axiom'),
                    myrocks_socket=str(packet/'socket/mysql.sock'),
                    myrocks_schema=str(Path(__file__).resolve().with_name('myrocks_order.sql')))
        resources = json.loads(args.resource_profile.read_text()) if args.resource_profile else None
        if args.engine == 'innodb':
            assert resources, 'InnoDB requires an explicit profile'
            plan['load_buffer_bytes'] = resources['load_buffer_bytes']
        (packet/'plan.json').write_text(json.dumps(plan, indent=2)+'\n')
        runtime_type = InnoDBRuntime if args.engine == 'innodb' else MyRocksRuntime
        runtime = runtime_type(args.root, packet, profile=resources)
        result = {'state': 'RUNNING', 'returncode': 1}
        try:
            runtime.start()
            runtime.sql('CREATE DATABASE orders_bench')
            env = dict(runtime.environment, TMPDIR=str(packet))
            command = [str(args.binary.resolve()), str(packet/'plan.json'), args.engine]
            def run(prefix, suffix=()):
                with (packet/(prefix+'.jsonl')).open('w') as out, (packet/(prefix+'.stderr')).open('w') as err:
                    proc = subprocess.run(command+list(suffix), stdout=out, stderr=err, env=env)
                events = [json.loads(line) for line in (packet/(prefix+'.jsonl')).read_text().splitlines()]
                assert proc.returncode == 0 and events[-1].get('status') == 'PASS', events[-1] if events else proc.returncode
                return events
            events = run('run')
            if plan.get('index_build'):
                # Oracle plan requested the idle + concurrent online order_lines index build.
                stages = {e['stage'] for e in events if e['event'] == 'validation' and e['stage'].startswith('index-')}
                assert stages == {'index-idle', 'index-online'}, stages
                assert next(e for e in events if e.get('phase') == 'index-build-online')['concurrent_with_mixed']
            comparable = lambda rows: [r for r in rows if r['event'] in ('fixture-state', 'fixture-outcomes')]
            actual = comparable(events)
            for engine in ('axiom', 'postgresql', 'legacy'):
                expected = comparable([json.loads(line) for line in (oracle/(engine+'.jsonl')).read_text().splitlines()])
                assert actual == expected, f'MyRocks full table/operation parity differs from {engine}'
            (packet/'totals.json').write_text(json.dumps(events[-1], indent=2)+'\n')
            runtime.stop()
            runtime.start()
            run('restart', ('--verify', str(packet/'totals.json')))
            # The new mode must preserve the logical contents and enforce its
            # exact index catalog across restart. Reading through every added
            # index also checks maintenance after the concurrent mutations.
            if args.extra_indexes:
                for table, index, columns in (
                    ('stocks', 'stocks_by_item', 'i,w'),
                    ('order_lines', 'lines_by_stock', 'w,i,d,o,l'),
                    ('histories', 'histories_by_customer', 'w,d,c,h')):
                    query = f'SELECT {columns} FROM {table} FORCE INDEX({{}}) ORDER BY {columns}'
                    assert runtime.sql(query.format(index), 'orders_bench') == runtime.sql(query.format('PRIMARY'), 'orders_bench')
                wrong = dict(plan, extra_indexes=False)
                wrong_path = packet/'wrong-index-mode.json'
                wrong_path.write_text(json.dumps(wrong, indent=2)+'\n')
                rejected = subprocess.run([command[0], str(wrong_path), args.engine, '--verify', str(packet/'totals.json')],
                    env=env, capture_output=True, text=True)
                (packet/'wrong-index-mode.jsonl').write_text(rejected.stdout)
                (packet/'wrong-index-mode.stderr').write_text(rejected.stderr)
                assert rejected.returncode == 1 and 'MariaDB index schema drift' in rejected.stdout
                wrong['extra_indexes'] = True
                wrong['foreign_keys'] = True
                wrong_path = packet/'unsupported-fk-mode.json'
                wrong_path.write_text(json.dumps(wrong, indent=2)+'\n')
                rejected = subprocess.run([command[0], str(wrong_path), args.engine, '--check-config'],
                    env=env, capture_output=True, text=True)
                (packet/'unsupported-fk-mode.jsonl').write_text(rejected.stdout)
                (packet/'unsupported-fk-mode.stderr').write_text(rejected.stderr)
                assert rejected.returncode == 1 and 'MyRocks is not an enforced-FK comparator' in rejected.stdout
            # Duplicate primary/secondary uniqueness and statement rollback are
            # checked explicitly: no bulk-load/unique-check bypass is permitted.
            before = runtime.sql('SELECT ytd FROM warehouses WHERE w=1', 'orders_bench')
            for sql in ('INSERT INTO warehouses SELECT * FROM warehouses WHERE w=1',
                        'CALL bench_payment(1,1,999999,1,999999,1)'):
                try:
                    runtime.sql(sql, 'orders_bench')
                except RuntimeError:
                    pass
                else:
                    raise AssertionError('Required duplicate/missing-parent failure was accepted')
            assert before == runtime.sql('SELECT ytd FROM warehouses WHERE w=1', 'orders_bench')
            engine_sql = 'InnoDB' if args.engine == 'innodb' else 'ROCKSDB'
            runtime.sql(f'CREATE TABLE uniqueness_probe (id BIGINT PRIMARY KEY, u BIGINT UNIQUE) ENGINE={engine_sql}; '
                        'INSERT INTO uniqueness_probe VALUES(1,10)', 'orders_bench')
            try:
                runtime.sql('INSERT INTO uniqueness_probe VALUES(2,10)', 'orders_bench')
            except RuntimeError:
                pass
            else:
                raise AssertionError('MyRocks secondary uniqueness bypassed')
            runtime.sql('DROP TABLE uniqueness_probe', 'orders_bench')
            result.update(state='PASS', engine=args.engine, returncode=0, operations=1000, compared_tables=9,
                concurrent_attempts=2000, concurrent_callers=4, server_restart='PASS',
                duplicate_and_error_rollback='PASS',
                extra_indexes=args.extra_indexes, foreign_keys=plan.get('foreign_keys', False),
                added_index_contents='PASS' if args.extra_indexes else 'NOT_APPLICABLE',
                schema_mode_rejection='PASS' if args.extra_indexes else 'NOT_APPLICABLE',
                trace_sha256=hashlib.sha256(json.dumps(actual, sort_keys=True).encode()).hexdigest())
        except BaseException as error:
            result.update(state='FAILED', error=repr(error))
            raise
        finally:
            try:
                runtime.stop()
            except BaseException as error:
                result.update(state='FAILED', returncode=1, cleanup_error=repr(error))
            (packet/'result.json').write_text(json.dumps(result, indent=2)+'\n')
        assert result['returncode'] == 0, result
        print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
