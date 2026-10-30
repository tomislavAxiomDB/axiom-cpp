#!/usr/bin/env python3
"""Compare bounded relational semantics with native PostgreSQL and SQLite SQL.

These small correctness fixtures are explicitly not throughput measurements.
Owns only processes and data created beneath a fresh --packet directory.
"""
import argparse
import ctypes as c
import datetime
import json
import os
from pathlib import Path
import random
import signal
import sqlite3
import subprocess
import time

SCHEMA = {
    'name': 'accounts', 'primary': [0, 1],
    'columns': [{'name': name, 'type': kind, 'nullable': nullable} for name, kind, nullable in
                [('tenant', 1, False), ('id', 1, False), ('grp', 0, False),
                 ('email', 4, True), ('amount', 2, False), ('active', 3, False), ('payload', 5, False)]],
    'indexes': [{'name': 'email', 'columns': [0, 3], 'unique': True},
                {'name': 'covering', 'columns': [0, 2, 1], 'include': [4, 5]}]}
NAMES = [x['name'] for x in SCHEMA['columns']]
KINDS = [x['type'] for x in SCHEMA['columns']]


class SqlError(Exception):
    pass


class PostgresConnection:
    def __init__(self, library, connection):
        self.lib = library
        self.connection = library.PQconnectdb(connection.encode())
        if not self.connection or library.PQstatus(self.connection):
            raise SqlError('PostgreSQL connection failed')

    def execute(self, query, parameters=()):
        encoded = [None if x is None else (bytes(x).hex() if isinstance(x, bytes) else
                   'true' if x is True else 'false' if x is False else str(x)).encode()
                   for x in parameters]
        for n, value in enumerate(parameters):
            if isinstance(value, bytes):
                encoded[n] = b'\\x' + encoded[n]
        arguments = (c.c_char_p * len(encoded))(*encoded)
        result = self.lib.PQexecParams(self.connection, query.encode(), len(encoded), None,
                                       arguments, None, None, 0)
        if not result:
            raise SqlError('PostgreSQL returned no result')
        try:
            if self.lib.PQresultStatus(result) not in (1, 2):
                error = self.lib.PQresultErrorMessage(result).decode(errors='replace')
                raise SqlError(error)
            return [[None if self.lib.PQgetisnull(result, row, col) else
                     self.lib.PQgetvalue(result, row, col).decode()
                     for col in range(self.lib.PQnfields(result))]
                    for row in range(self.lib.PQntuples(result))]
        finally:
            self.lib.PQclear(result)

    def close(self):
        if self.connection:
            self.lib.PQfinish(self.connection)
            self.connection = None


def pq_library(root):
    lib = c.CDLL(str(root / 'usr/lib/x86_64-linux-gnu/libpq.so.5'))
    functions = {
        'PQconnectdb': (c.c_void_p, [c.c_char_p]), 'PQstatus': (c.c_int, [c.c_void_p]),
        'PQfinish': (None, [c.c_void_p]),
        'PQexecParams': (c.c_void_p, [c.c_void_p, c.c_char_p, c.c_int, c.c_void_p,
                                     c.POINTER(c.c_char_p), c.c_void_p, c.c_void_p, c.c_int]),
        'PQresultStatus': (c.c_int, [c.c_void_p]), 'PQclear': (None, [c.c_void_p]),
        'PQresultErrorMessage': (c.c_char_p, [c.c_void_p]),
        'PQntuples': (c.c_int, [c.c_void_p]), 'PQnfields': (c.c_int, [c.c_void_p]),
        'PQgetisnull': (c.c_int, [c.c_void_p, c.c_int, c.c_int]),
        'PQgetvalue': (c.c_char_p, [c.c_void_p, c.c_int, c.c_int])}
    for name, (result, arguments) in functions.items():
        fn = getattr(lib, name); fn.restype = result; fn.argtypes = arguments
    return lib


def ident(name):
    return '"' + name.replace('"', '""') + '"'


class SqlEngine:
    def __init__(self, name, connect):
        self.name, self.connect = name, connect
        self.connection = connect()
        self.indexes = {x['name']: x for x in SCHEMA['indexes']}
        self.pg = name == 'postgresql'

    def execute(self, query, parameters=()):
        if self.pg:
            return self.connection.execute(query, parameters)
        return self.connection.execute(query, parameters).fetchall()

    def step(self, command):
        op = command['op']; parameters = []

        def parameter(value):
            if isinstance(value, dict):
                value = bytes.fromhex(value['bytes'])
            parameters.append(value)
            return '$' + str(len(parameters)) if self.pg else '?'

        def where_primary():
            return ' AND '.join(ident(NAMES[n]) + '=' + parameter(value)
                                for n, value in zip(SCHEMA['primary'], command['key']))

        def bound(columns, values, lower, inclusive):
            terms = []
            for at, value in enumerate(values):
                same = []
                for earlier, previous in zip(columns[:at], values[:at]):
                    field = ident(NAMES[earlier])
                    same.append(field + ' IS NULL' if previous is None else field + '=' + parameter(previous))
                field = ident(NAMES[columns[at]])
                if value is None:
                    comparison = field + ' IS NOT NULL' if lower else 'FALSE'
                elif lower:
                    comparison = field + '>' + parameter(value)
                else:
                    comparison = '(' + field + ' IS NULL OR ' + field + '<' + parameter(value) + ')'
                terms.append('(' + ' AND '.join(same + [comparison]) + ')')
            if inclusive:
                same = [ident(NAMES[n]) + ' IS NULL' if v is None else ident(NAMES[n]) + '=' + parameter(v)
                        for n, v in zip(columns, values)]
                terms.append('(' + (' AND '.join(same) or 'TRUE') + ')')
            return '(' + (' OR '.join(terms) or 'FALSE') + ')'

        try:
            if op == 'create':
                columns = []
                for column in SCHEMA['columns']:
                    types = ['BIGINT', 'BIGINT', 'DOUBLE PRECISION', 'BOOLEAN', 'TEXT', 'BYTEA'] if self.pg else ['INTEGER', 'INTEGER', 'REAL', 'INTEGER', 'TEXT', 'BLOB']
                    definition = ident(column['name']) + ' ' + types[column['type']]
                    if not column['nullable']:
                        definition += ' NOT NULL'
                    columns.append(definition)
                columns.append('PRIMARY KEY (' + ','.join(ident(NAMES[n]) for n in SCHEMA['primary']) + ')')
                self.execute('CREATE TABLE accounts (' + ','.join(columns) + ')' + ('' if self.pg else ' STRICT, WITHOUT ROWID'))
                for index in SCHEMA['indexes']:
                    self.create_index(index)
            elif op == 'begin':
                self.execute('BEGIN ISOLATION LEVEL REPEATABLE READ' if self.pg else 'BEGIN')
            elif op in ('commit', 'rollback'):
                self.execute(op.upper())
            elif op == 'savepoint':
                self.execute('SAVEPOINT comparison_savepoint')
            elif op == 'rollback_savepoint':
                self.execute('ROLLBACK TO comparison_savepoint'); self.execute('RELEASE comparison_savepoint')
            elif op in ('insert', 'upsert'):
                values = ','.join(parameter(value) for value in command['row'])
                query = 'INSERT INTO accounts VALUES (' + values + ')'
                if op == 'upsert':
                    query += ' ON CONFLICT (tenant,id) DO UPDATE SET ' + ','.join(
                        ident(name) + '=excluded.' + ident(name) for name in NAMES[2:])
                self.execute(query, parameters)
            elif op == 'update':
                values = ','.join(ident(name) + '=' + parameter(value)
                                  for name, value in zip(NAMES[2:], command['row'][2:]))
                where = where_primary()
                self.execute('UPDATE accounts SET ' + values + ' WHERE ' + where, parameters)
            elif op == 'delete':
                self.execute('DELETE FROM accounts WHERE ' + where_primary(), parameters)
            elif op in ('get', 'get_for_update'):
                query = 'SELECT * FROM accounts WHERE ' + where_primary()
                if op == 'get_for_update' and self.pg:
                    query += ' FOR UPDATE'
                rows = self.execute(query, parameters)
                return {'ok': bool(rows), 'code': 0 if rows else 1,
                        **({'row': self.normalize(rows[0], list(range(len(NAMES))))} if rows else {})}
            elif op == 'scan':
                columns = self.indexes[command['index']]['columns'] if command.get('index') else SCHEMA['primary']
                projection = command.get('projection') or list(range(len(NAMES)))
                where = []
                if 'lower' in command:
                    where.append(bound(columns, command['lower'], True, command.get('lower_inclusive', True)))
                if 'upper' in command:
                    where.append(bound(columns, command['upper'], False, command.get('upper_inclusive', False)))
                order = columns + [n for n in SCHEMA['primary'] if n not in columns]
                direction = ' DESC NULLS LAST' if command.get('reverse') else ' ASC NULLS FIRST'
                query = 'SELECT ' + ','.join(ident(NAMES[n]) for n in projection) + ' FROM accounts'
                if where:
                    query += ' WHERE ' + ' AND '.join(where)
                query += ' ORDER BY ' + ','.join(ident(NAMES[n]) + direction for n in order)
                rows = self.execute(query, parameters)
                return {'ok': True, 'code': 0, 'rows': [self.normalize(row, projection) for row in rows]}
            elif op == 'create_index':
                self.create_index(command['index'])
            elif op == 'drop_index':
                self.execute('DROP INDEX ' + ident('accounts__' + command['index']))
                del self.indexes[command['index']]
            elif op == 'flush':
                self.execute('CHECKPOINT' if self.pg else 'PRAGMA wal_checkpoint(TRUNCATE)')
            elif op == 'reopen':
                self.connection.close(); self.connection = self.connect()
            else:
                raise ValueError(op)
            return {'ok': True, 'code': 0}
        except (SqlError, sqlite3.Error) as error:
            return {'ok': False, 'code': 4, 'status': str(error)}

    def create_index(self, index):
        columns = list(index['columns'])
        if not self.pg and not index.get('unique'):
            columns += index.get('include', [])
        query = 'CREATE ' + ('UNIQUE ' if index.get('unique') else '') + 'INDEX ' + ident('accounts__' + index['name'])
        query += ' ON accounts (' + ','.join(ident(NAMES[n]) for n in columns) + ')'
        if self.pg and index.get('include'):
            query += ' INCLUDE (' + ','.join(ident(NAMES[n]) for n in index['include']) + ')'
        self.execute(query); self.indexes[index['name']] = index

    def normalize(self, values, projection):
        row = []
        for value, ordinal in zip(values, projection):
            kind = KINDS[ordinal]
            if value is None:
                row.append(None)
            elif kind in (0, 1):
                row.append(int(value))
            elif kind == 2:
                row.append(float(value))
            elif kind == 3:
                row.append(value in ('t', True, 1))
            elif kind == 5:
                row.append({'bytes': value[2:] if isinstance(value, str) else bytes(value).hex()})
            else:
                row.append(value)
        return row


class Axiom:
    def __init__(self, binary, packet):
        self.log = (packet / 'axiom.stderr.log').open('w')
        self.process = subprocess.Popen([str(binary), str(packet / 'axiom-db')], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=self.log, text=True)

    def step(self, command):
        self.process.stdin.write(json.dumps(command) + '\n'); self.process.stdin.flush()
        line = self.process.stdout.readline()
        if not line:
            raise RuntimeError('Axiom protocol stopped; inspect its preserved stderr log')
        return json.loads(line)

    def close(self):
        self.process.stdin.close()
        if self.process.wait(timeout=30):
            raise RuntimeError('Axiom protocol failed to close')
        self.log.close()


def exercise(engines, trace):
    steps = 0

    def run(command, fail=False):
        nonlocal steps
        if 'table' not in command and command['op'] not in ('begin', 'commit', 'rollback', 'savepoint', 'rollback_savepoint', 'reopen', 'flush', 'create'):
            command['table'] = 'accounts'
        results = {name: engine.step(command) for name, engine in engines.items()}
        trace.write(json.dumps({'command': command, 'results': results}) + '\n'); trace.flush(); steps += 1
        for name, result in results.items():
            if result['ok'] == fail:
                raise AssertionError((steps, command, name, result))
        if not fail:
            for field in ('row', 'rows'):
                if field in results['axiom']:
                    expected = results['axiom'][field]
                    for name, result in results.items():
                        if result.get(field) != expected:
                            raise AssertionError((steps, command, name, result.get(field), expected))
        return results

    def account(tenant, ident_value, group, amount):
        return [tenant, ident_value, group, None if ident_value % 11 == 0 else 'mail-' + str(ident_value),
                amount, ident_value % 2 == 0, {'bytes': bytes([0, ident_value % 256, 255]).hex()}]

    run({'op': 'create', 'schema': SCHEMA})
    run({'op': 'begin'})
    for n in range(48):
        run({'op': 'insert', 'row': account(n % 3, n, n % 7 - 3, n / 4)})
    run({'op': 'scan', 'index': 'covering'})
    run({'op': 'commit'})
    for row in [account(1, 1000, 0, 1.0), account(2, 1001, 0, 1.0)]:
        row[3] = 'mail-1' if row[0] == 1 else None
        run({'op': 'begin'})
        if row[0] == 1:
            run({'op': 'insert', 'row': row}, fail=True); run({'op': 'rollback'})
        else:
            run({'op': 'insert', 'row': row}); run({'op': 'commit'})
    run({'op': 'begin'}); run({'op': 'savepoint'})
    run({'op': 'insert', 'row': account(1, 2000, -4, -5.0)})
    run({'op': 'rollback_savepoint'}); run({'op': 'scan'}); run({'op': 'commit'})
    randomizer = random.Random(20261027)
    for transaction in range(240):
        run({'op': 'begin'})
        for _ in range(1 + transaction % 4):
            key = randomizer.randrange(96); tenant = key % 3
            if randomizer.randrange(4) == 0:
                run({'op': 'delete', 'key': [tenant, key]})
            else:
                run({'op': 'upsert', 'row': account(tenant, key, randomizer.randrange(9) - 4, randomizer.randrange(-400, 400) / 4)})
        run({'op': 'rollback' if transaction % 7 == 0 else 'commit'})
        if transaction % 20 == 0:
            run({'op': 'begin'})
            for index in ('', 'email', 'covering'):
                run({'op': 'scan', 'index': index, 'reverse': transaction % 40 == 0})
            run({'op': 'scan', 'index': 'covering', 'lower': [1, -2], 'upper': [2], 'projection': [0, 1, 4, 5]})
            run({'op': 'scan', 'index': 'email', 'lower': [1, None], 'upper': [1, None], 'upper_inclusive': True})
            run({'op': 'commit'}); run({'op': 'flush'}); run({'op': 'reopen'})
    run({'op': 'create_index', 'index': {'name': 'amount', 'columns': [4, 0], 'include': [5]}})
    run({'op': 'begin'})
    final = run({'op': 'scan'})
    run({'op': 'scan', 'index': 'amount', 'lower': [-20.0], 'upper': [20.0], 'reverse': True})
    run({'op': 'commit'}); run({'op': 'drop_index', 'index': 'amount'}); run({'op': 'reopen'})
    run({'op': 'begin'}); reopened = run({'op': 'scan'}); run({'op': 'commit'})
    assert final['axiom']['rows'] == reopened['axiom']['rows']
    return {'commands_per_engine': steps, 'final_rows': len(final['axiom']['rows']),
            'final_state': final['axiom']['rows'], 'seed': 20261027}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packet', type=Path, required=True)
    parser.add_argument('--axiom', type=Path, required=True)
    parser.add_argument('--postgres-root', type=Path, required=True)
    args = parser.parse_args(); args.packet.mkdir(parents=True, exist_ok=False)
    packet, root = args.packet.resolve(), args.postgres_root.resolve()
    env = dict(os.environ, LD_LIBRARY_PATH=str(root / 'usr/lib/x86_64-linux-gnu'))
    binary = root / 'usr/lib/postgresql/18/bin'
    socket = packet / 'socket'; socket.mkdir(mode=0o700)
    with (packet / 'initdb.log').open('w') as log:
        subprocess.run([str(binary / 'initdb'), '-D', str(packet / 'postgres-db'), '-L', str(root / 'usr/share/postgresql/18'),
                        '--no-locale', '--encoding=UTF8', '--auth-local=trust', '--auth-host=reject'], env=env, stdout=log, stderr=subprocess.STDOUT, check=True)
    log = (packet / 'postgres.log').open('w')
    server = subprocess.Popen([str(binary / 'postgres'), '-D', str(packet / 'postgres-db'), '-k', str(socket), '-h', '', '-p', '5432'],
                              env=env, stdout=log, stderr=subprocess.STDOUT)
    (packet / 'processes.json').write_text(json.dumps({'postgres_pid': server.pid, 'postgres_data': str(packet / 'postgres-db'),
        'postgres_start_ticks': int(Path('/proc', str(server.pid), 'stat').read_text().rsplit(')', 1)[1].split()[19])}, indent=2) + '\n')
    engines = {}; result = {'state': 'RUNNING', 'scope': 'Bounded semantic conformance only; no comparative performance claim.'}
    try:
        for _ in range(100):
            if (socket / '.s.PGSQL.5432').exists():
                break
            if server.poll() is not None:
                raise RuntimeError('PostgreSQL startup failed; inspect postgres.log')
            time.sleep(0.1)
        library = pq_library(root)
        connect = lambda: PostgresConnection(library, 'host=' + str(socket) + ' port=5432 dbname=postgres user=' + os.environ.get('USER', 'ubuntu'))
        postgres = SqlEngine('postgresql', connect)

        def sqlite_connect():
            connection = sqlite3.connect(packet / 'sqlite.db', isolation_level=None)
            connection.execute('PRAGMA journal_mode=WAL'); connection.execute('PRAGMA synchronous=FULL')
            return connection

        engines = {'axiom': Axiom(args.axiom.resolve(), packet), 'postgresql': postgres,
                   'sqlite': SqlEngine('sqlite', sqlite_connect)}
        result['versions'] = {'postgresql': postgres.execute('SELECT version()')[0][0], 'sqlite': sqlite3.sqlite_version}
        result['postgresql_configuration'] = {name: postgres.execute('SHOW ' + name)[0][0] for name in
            ('fsync', 'synchronous_commit', 'full_page_writes', 'shared_buffers', 'max_connections', 'default_transaction_isolation')}
        result['isolation'] = {'axiom': 'snapshot with tracked write conflicts', 'postgresql': 'explicit REPEATABLE READ',
                               'sqlite': 'WAL snapshots and a serialized writer'}
        with (packet / 'trace.jsonl').open('w') as trace:
            result.update(exercise(engines, trace))
        result['state'] = 'PASS'
    except BaseException as error:
        result.update(state='FAILED', error=repr(error))
        raise
    finally:
        cleanup_errors = []
        for name, engine in engines.items():
            try:
                if name == 'axiom':
                    engine.close()
                else:
                    engine.connection.close()
            except BaseException as error:
                cleanup_errors.append(name + ': ' + repr(error))
        try:
            if server.poll() is None:
                server.send_signal(signal.SIGINT); server.wait(timeout=30)
        except BaseException as error:
            cleanup_errors.append('postgres shutdown: ' + repr(error))
        log.close()
        if cleanup_errors:
            result.update(state='FAILED', cleanup_errors=cleanup_errors)
        result['postgres_exit_code'] = server.returncode
        result['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
        (packet / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    if result['state'] != 'PASS':
        raise RuntimeError('Comparison cleanup failed; inspect result.json')
    print(json.dumps({key: value for key, value in result.items() if key != 'final_state'}, indent=2))


if __name__ == '__main__':
    main()
