#!/usr/bin/env python3
"""Exhaustive bounded comparison of the five frozen order-processing operations.

This is a correctness fixture, never representative performance evidence.
"""
import argparse
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import subprocess

from postgres_runtime import PostgresRuntime


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packet', type=Path, required=True)
    parser.add_argument('--binary', type=Path, required=True)
    parser.add_argument('--postgres-root', type=Path, required=True)
    parser.add_argument('--engine-profile', type=Path, required=True)
    parser.add_argument('--postgres-resource-profile', type=Path)
    parser.add_argument('--foreign-keys', action='store_true')
    parser.add_argument('--extra-indexes', action='store_true', help='Axiom four-index/no-FK enforcement comparison')
    parser.add_argument('--index-build', action='store_true',
                        help='Also build order_lines(i) idle after load and online during the concurrent phase (Axiom, PostgreSQL)')
    args = parser.parse_args()
    assert not (args.foreign_keys and args.extra_indexes), 'Select enforcement or its index-only ablation'
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        args.packet.mkdir(parents=True, exist_ok=False)
        packet = args.packet.resolve()
        mixed = {'profile': 'relational-mixed-v1', 'warmup_seconds': 0, 'measurement_seconds': 0,
                 'sample_seconds': 1, 'seed': 20261007, 'transaction_callers': 4,
                 'weights': {'new-order': 45, 'payment': 43, 'order-status': 4, 'delivery': 4, 'stock-level': 4}}
        (packet / 'mixed.json').write_text(json.dumps(mixed, indent=2) + '\n')
        resources = json.loads(args.postgres_resource_profile.read_text()) if args.postgres_resource_profile else None
        postgres = PostgresRuntime(args.postgres_root, packet, resources)
        result = {'state': 'RUNNING', 'scope': 'Exhaustive bounded business-operation parity; no throughput comparison.'}
        try:
            postgres.start()
            expected = None
            summaries = {}
            for engine in ('axiom', 'postgresql', 'legacy'):
                plan = {'profile': 'correctness-fixture', 'foreign_keys': args.foreign_keys and engine != 'legacy',
                        'extra_indexes': args.extra_indexes and engine == 'axiom', 'shape': {'warehouses': 2, 'districts': 2, 'customers': 20,
                        'items': 40, 'initial_orders': 20, 'lines': 5, 'stock_window': 20, 'stock_threshold': 20, 'value_bytes': 128},
                        'loaders': 2, 'queries': 1000, 'validation_keys': 100,
                        'mixed_profile': str(packet / 'mixed.json'), 'engine_profile': str(args.engine_profile.resolve()),
                        'axiom_path': str(packet / (engine + '-db')), 'postgres_connection': postgres.connection,
                        'postgres_schema': str(Path(__file__).resolve().with_name('postgres_order.sql'))}
                if args.index_build and engine != 'legacy':
                    plan['index_build'] = {'table': 'order_lines', 'name': 'lines_by_item', 'columns': ['i'], 'samples': 40}
                path = packet / (engine + '-plan.json')
                path.write_text(json.dumps(plan, indent=2) + '\n')
                env = dict(postgres.environment, TMPDIR=str(packet))
                with (packet / (engine + '.jsonl')).open('w') as output, (packet / (engine + '.stderr')).open('w') as errors:
                    run = subprocess.run([str(args.binary.resolve()), str(path), engine], stdout=output, stderr=errors, env=env)
                events = [json.loads(line) for line in (packet / (engine + '.jsonl')).read_text().splitlines()]
                if run.returncode or not events or events[-1].get('event') != 'complete':
                    raise RuntimeError(f'{engine} failed: ' + json.dumps(events[-1] if events else {}))
                comparable = [event for event in events if event['event'] in ('fixture-state', 'fixture-outcomes')]
                if expected is None:
                    expected = comparable
                elif expected != comparable:
                    raise AssertionError(f'{engine} operations or complete table contents disagree with Axiom')
                summaries[engine] = events[-1]
                (packet / (engine + '-totals.json')).write_text(json.dumps(events[-1], indent=2) + '\n')
                print(json.dumps({'engine': engine, 'state': 'PASS', 'operations': plan['queries']}), flush=True)
                if engine == 'postgresql':
                    postgres.stop()
                    postgres.start()
                    with (packet / 'postgresql-restart.jsonl').open('w') as output, (packet / 'postgresql-restart.stderr').open('w') as errors:
                        verified = subprocess.run([str(args.binary.resolve()), str(path), engine, '--verify',
                                                   str(packet / (engine + '-totals.json'))], stdout=output, stderr=errors, env=env)
                    if verified.returncode:
                        raise RuntimeError('PostgreSQL server-restart verification failed')
            if args.index_build:
                for engine in ('axiom', 'postgresql'):
                    events = [json.loads(line) for line in (packet / (engine + '.jsonl')).read_text().splitlines()]
                    stages = {event['stage'] for event in events if event['event'] == 'validation' and event['stage'].startswith('index-')}
                    assert stages == {'index-idle', 'index-online'}, (engine, stages)
                    online = next(event for event in events if event.get('phase') == 'index-build-online')
                    assert online['concurrent_with_mixed'], f'{engine} online build did not overlap the mixed phase'
            result.update(state='PASS', foreign_keys=args.foreign_keys, extra_indexes=args.extra_indexes, index_build=args.index_build,
                          operations_per_engine=1000, summaries=summaries,
                          concurrent_attempts_per_engine=2000, concurrent_callers=4, postgres_server_restart='PASS',
                          compared_tables=9, state_checks=['initial', 'updated', 'reopened'],
                          trace_sha256=hashlib.sha256(json.dumps(expected, sort_keys=True).encode()).hexdigest())
        except BaseException as error:
            result.update(state='FAILED', error=repr(error))
            raise
        finally:
            try:
                postgres.stop()
            except BaseException as error:
                result.update(state='FAILED', cleanup_error=repr(error))
            result['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
            (packet / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
        if result['state'] != 'PASS':
            raise RuntimeError('Comparison cleanup failed; inspect result.json')
        print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
