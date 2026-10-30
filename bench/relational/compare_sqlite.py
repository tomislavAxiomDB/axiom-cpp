#!/usr/bin/env python3
"""Bounded SQLite business parity, constraints, restart and WAL recovery checks."""
import argparse
import ctypes
import datetime
import fcntl
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys


class NativeSql:
    def __init__(self, library, path):
        self.lib = ctypes.CDLL(str(library))
        self.lib.sqlite3_open.argtypes = [ctypes.c_char_p, ctypes.POINTER(ctypes.c_void_p)]
        self.lib.sqlite3_close.argtypes = [ctypes.c_void_p]
        self.lib.sqlite3_exec.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(ctypes.c_char_p)]
        self.lib.sqlite3_free.argtypes = [ctypes.c_void_p]
        self.db = ctypes.c_void_p()
        assert self.lib.sqlite3_open(os.fsencode(path), ctypes.byref(self.db)) == 0
        self.sql('PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON; PRAGMA busy_timeout=5000')

    def sql(self, text, constraint=False):
        rows = []
        callback_type = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_int, ctypes.POINTER(ctypes.c_char_p), ctypes.POINTER(ctypes.c_char_p))
        def receive(_, count, values, names):
            rows.append([values[n].decode() if values[n] is not None else None for n in range(count)])
            return 0
        callback = callback_type(receive)
        message = ctypes.c_char_p()
        rc = self.lib.sqlite3_exec(self.db, text.encode(), callback, None, ctypes.byref(message))
        error = message.value.decode() if message.value else ''
        self.lib.sqlite3_free(message)
        expected = 19 if constraint is True else int(constraint)
        assert (rc & 255) == expected, (text, rc, error)
        return rows

    def close(self):
        if self.db:
            assert self.lib.sqlite3_close(self.db) == 0
            self.db = None


def read(path):
    return json.loads(Path(path).read_text())


def events(path):
    return [json.loads(line) for line in Path(path).read_text().splitlines()]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('packet', 'binary', 'sqlite-library', 'sqlite-profile', 'oracle-packet'):
        parser.add_argument('--' + name, required=True, type=Path)
    args = parser.parse_args()
    with open('/mnt/nvme1/.axiom-benchmark.lock', 'a') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        args.packet.mkdir(parents=True, exist_ok=False)
        packet = args.packet.resolve()
        result = {'state': 'RUNNING', 'scope': 'Small correctness fixture only; not performance evidence', 'steps': []}
        env = dict(os.environ, MALLOC_ARENA_MAX='16', TMPDIR=str(packet))
        env['LD_LIBRARY_PATH'] = str(args.sqlite_library.resolve().parent) + (
            ':' + env['LD_LIBRARY_PATH'] if env.get('LD_LIBRARY_PATH') else '')
        def save(name, value):
            (packet / name).write_text(json.dumps(value, indent=2) + '\n')
        def run(name, plan, expected=0, verify=False):
            path = packet / (name + '-plan.json'); save(path.name, plan)
            argv = [str(args.binary.resolve()), str(path), 'sqlite']
            if verify:
                argv += ['--verify', str(packet / 'totals.json')]
            with (packet / (name + '.jsonl')).open('w') as out, (packet / (name + '.stderr')).open('w') as err:
                p = subprocess.run(argv, stdout=out, stderr=err, env=env)
            rows = events(packet / (name + '.jsonl'))
            result['steps'].append({'name': name, 'argv': argv, 'returncode': p.returncode})
            assert p.returncode == expected, (name, rows[-1] if rows else None)
            return rows
        try:
            plan = read(args.oracle_packet / 'axiom-plan.json')
            assert plan['profile'] == 'correctness-fixture'
            plan.update(engine='sqlite', foreign_keys=True, extra_indexes=False,
                        sqlite_path=str(packet / 'sqlite.db'), sqlite_profile=str(args.sqlite_profile.resolve()),
                        axiom_path=str(packet / 'unused-axiom'))
            rows = run('business', plan)
            assert rows[-1]['event'] == 'complete' and rows[-1]['status'] == 'PASS'
            comparable = [r for r in rows if r['event'] in ('fixture-state', 'fixture-outcomes')]
            oracle = [r for r in events(args.oracle_packet / 'axiom.jsonl') if r['event'] in ('fixture-state', 'fixture-outcomes')]
            assert comparable == oracle, 'SQLite operation outcomes or full typed table contents differ'
            trace = hashlib.sha256(json.dumps(comparable, sort_keys=True).encode()).hexdigest()
            assert trace == read(args.oracle_packet / 'result.json')['trace_sha256']
            save('totals.json', rows[-1])
            restart = run('process-restart', plan, verify=True)
            assert restart[-1]['status'] == 'PASS'

            db = NativeSql(args.sqlite_library, plan['sqlite_path'])
            try:
                assert db.sql('PRAGMA integrity_check') == [['ok']]
                assert db.sql('PRAGMA foreign_key_check') == []
                db.sql('BEGIN IMMEDIATE')
                db.sql('INSERT INTO warehouses VALUES(777,0,zeroblob(119))')
                db.sql('INSERT INTO warehouses VALUES(777,0,zeroblob(119))', constraint=True)
                db.sql('INSERT INTO districts VALUES(777,1,21,0,zeroblob(111))')
                db.sql('DELETE FROM warehouses WHERE w=777', constraint=True)
                for statement in (
                    'INSERT INTO districts VALUES(778,1,21,0,zeroblob(111))',
                    'INSERT INTO customers VALUES(777,2,1,0,0,0,zeroblob(103))',
                    'INSERT INTO stocks VALUES(777,999999,100,0,0,zeroblob(103))',
                    'INSERT INTO stocks VALUES(778,1,100,0,0,zeroblob(103))',
                    'INSERT INTO orders VALUES(777,1,1,1,0,5,zeroblob(103))',
                    'INSERT INTO order_lines VALUES(777,1,1,1,1,5,505,0,0,zeroblob(87))',
                    'INSERT INTO new_orders VALUES(777,1,1)',
                    'INSERT INTO histories VALUES(9999999,777,1,1,5,zeroblob(95))',
                ):
                    db.sql(statement, constraint=True)
                db.sql("INSERT INTO warehouses VALUES('nonnumeric',0,zeroblob(119))", constraint=20)
                db.sql('ROLLBACK')
                assert db.sql('SELECT count(*) FROM warehouses WHERE w=777') == [['0']]
                plans = {name: db.sql(sql) for name, sql in {
                    'latest-order': 'EXPLAIN QUERY PLAN SELECT o FROM orders WHERE w=1 AND d=1 AND c=1 ORDER BY o DESC LIMIT 1',
                    'stock-level': 'EXPLAIN QUERY PLAN SELECT count(DISTINCT l.i) FROM order_lines l JOIN stocks s ON s.w=l.w AND s.i=l.i WHERE l.w=1 AND l.d=1 AND l.o>=1 AND l.o<21 AND s.quantity<20',
                }.items()}
                assert any('orders_by_customer' in r[-1] for r in plans['latest-order'])
                assert not any('SCAN l' in r[-1] or 'SCAN s' in r[-1] for r in plans['stock-level'])
                save('query-plans.json', plans)
                db.sql('DROP INDEX stocks_by_item')
            finally:
                db.close()
            rejected = run('reject-missing-index', plan, expected=1, verify=True)
            assert 'schema drift' in rejected[-1]['message']
            db = NativeSql(args.sqlite_library, plan['sqlite_path'])
            try:
                db.sql('CREATE INDEX stocks_by_item ON stocks(i,w)')
            finally:
                db.close()
            wrong = dict(plan, foreign_keys=False)
            assert 'native foreign keys' in run('reject-fk-mode', wrong, expected=1, verify=True)[-1]['message']
            bad_profile = read(args.sqlite_profile); bad_profile['pragmas']['cache_size'] -= 1
            save('bad-profile.json', bad_profile)
            wrong = dict(plan, sqlite_profile=str(packet / 'bad-profile.json'))
            assert 'pragma drift' in run('reject-resource-drift', wrong, expected=1, verify=True)[-1]['message']
            assert run('restored-schema', plan, verify=True)[-1]['status'] == 'PASS'

            crash = packet / 'crash.db'
            child = subprocess.run([sys.executable, '-B', str(Path(__file__).resolve()), '--crash-probe',
                                    str(args.sqlite_library.resolve()), str(crash)], env=env)
            assert child.returncode == 0 and Path(str(crash) + '-wal').exists()
            db = NativeSql(args.sqlite_library, crash)
            try:
                assert db.sql('SELECT p.id,c.parent FROM p JOIN c ON c.parent=p.id') == [['1', '1']]
                assert db.sql('PRAGMA integrity_check') == [['ok']]
            finally:
                db.close()
            result.update(state='PASS', trace_sha256=trace, operations=1000, tables=9,
                          concurrent_attempts=2000, concurrent_callers=4, native_fk_checks='PASS',
                          index_contents='PASS', resource_and_schema_drift_rejection='PASS',
                          process_restart='PASS', committed_wal_process_crash='PASS')
        except BaseException as error:
            result.update(state='FAILED', error=repr(error))
            raise
        finally:
            result['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
            save('result.json', result)
        print(json.dumps(result, indent=2))


if __name__ == '__main__':
    if len(sys.argv) == 4 and sys.argv[1] == '--crash-probe':
        db = NativeSql(Path(sys.argv[2]), Path(sys.argv[3]))
        db.sql('CREATE TABLE p(id INTEGER PRIMARY KEY); CREATE TABLE c(parent INTEGER REFERENCES p(id))')
        db.sql('BEGIN IMMEDIATE; INSERT INTO p VALUES(1); INSERT INTO c VALUES(1); COMMIT')
        os._exit(0)  # Deliberately skip sqlite3_close: recover acknowledged WAL.
    main()
