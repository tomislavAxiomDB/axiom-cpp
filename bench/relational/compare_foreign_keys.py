#!/usr/bin/env python3
"""Bounded FK semantic comparison; uses the established correctness profiles.

This is not a performance workload. PostgreSQL and SQLite use real immediate
MATCH SIMPLE / RESTRICT foreign keys and native secondary indexes.
"""
import argparse
import datetime
import fcntl
import json
import os
from pathlib import Path
import sqlite3

from compare_semantics import Axiom, SqlError, ident
from postgres_runtime import PostgresRuntime


class SQL:
    def __init__(self, name, connect):
        self.name, self.connect = name, connect
        self.connection = connect()
        self.schemas = {}

    def execute(self, query, parameters=()):
        result = self.connection.execute(query, parameters)
        return result if self.name == 'postgresql' else result.fetchall()

    def step(self, command):
        pg = self.name == 'postgresql'
        op = command['op']
        parameters = []

        def parameter(value):
            parameters.append(bytes.fromhex(value['bytes']) if isinstance(value, dict) else value)
            return '$' + str(len(parameters)) if pg else '?'

        try:
            if op == 'begin':
                self.execute('BEGIN ISOLATION LEVEL REPEATABLE READ' if pg else 'BEGIN')
            elif op in ('commit', 'rollback'):
                self.execute(op.upper())
            elif op == 'savepoint':
                self.execute('SAVEPOINT comparison_savepoint')
            elif op == 'rollback_savepoint':
                self.execute('ROLLBACK TO comparison_savepoint')
                self.execute('RELEASE comparison_savepoint')
            elif op == 'reopen':
                self.connection.close()
                self.connection = self.connect()
            elif op == 'create':
                schema = command['schema']
                self.schemas[schema['name']] = schema
                columns = schema['columns']
                names = [ident(c['name']) for c in columns]
                types = ['BIGINT', 'BIGINT', 'DOUBLE PRECISION', 'BOOLEAN', 'TEXT', 'BYTEA'] if pg else [
                    'INTEGER', 'INTEGER', 'REAL', 'INTEGER', 'TEXT', 'BLOB']
                fields = [names[n] + ' ' + types[c['type']] + ('' if c.get('nullable') else ' NOT NULL')
                          for n, c in enumerate(columns)]
                fields.append('PRIMARY KEY (' + ','.join(names[n] for n in schema['primary']) + ')')
                for key in schema.get('foreign_keys', []):
                    parent = self.schemas[key['references_name']]
                    referenced = key.get('referenced_columns') or parent['primary']
                    fields.append('FOREIGN KEY (' + ','.join(names[n] for n in key['columns']) + ') REFERENCES ' +
                                  ident(parent['name']) + ' (' + ','.join(ident(parent['columns'][n]['name']) for n in referenced) +
                                  ') MATCH SIMPLE ON DELETE RESTRICT ON UPDATE RESTRICT')
                self.execute('CREATE TABLE ' + ident(schema['name']) + ' (' + ','.join(fields) + ')' +
                             ('' if pg else ' STRICT, WITHOUT ROWID'))
                for index in schema.get('indexes', []):
                    self.execute('CREATE ' + ('UNIQUE ' if index.get('unique') else '') + 'INDEX ' +
                                 ident(schema['name'] + '__' + index['name']) + ' ON ' + ident(schema['name']) +
                                 ' (' + ','.join(names[n] for n in index['columns']) + ')')
            else:
                schema = self.schemas[command['table']]
                table = ident(schema['name'])
                names = [ident(c['name']) for c in schema['columns']]
                if op == 'insert':
                    values = ','.join(parameter(x) for x in command['row'])
                    self.execute('INSERT INTO ' + table + ' VALUES (' + values + ')', parameters)
                elif op in ('update', 'delete'):
                    assignments = ''
                    if op == 'update':
                        assignments = ','.join(names[n] + '=' + parameter(x) for n, x in enumerate(command['row']))
                    where = ' AND '.join(names[n] + '=' + parameter(x) for n, x in zip(schema['primary'], command['key']))
                    query = 'UPDATE ' + table + ' SET ' + assignments if op == 'update' else 'DELETE FROM ' + table
                    self.execute(query + ' WHERE ' + where, parameters)
                elif op == 'scan':
                    # Check identical row sets through every native Axiom index;
                    # the SQL engine chooses its own plan for the equivalent query.
                    rows = self.execute('SELECT * FROM ' + table + ' ORDER BY ' + ','.join(names[n] for n in schema['primary']))
                    normalized = []
                    for row in rows:
                        normalized.append([None if x is None else
                                           {'bytes': x[2:] if isinstance(x, str) else bytes(x).hex()} if c['type'] == 5 else
                                           int(x) if c['type'] in (0, 1) else x
                                           for x, c in zip(row, schema['columns'])])
                    return {'ok': True, 'rows': normalized}
                else:
                    raise ValueError(op)
            return {'ok': True}
        except (SqlError, sqlite3.Error) as error:
            return {'ok': False, 'status': str(error)}


def exercise(engines, trace):
    count = 0

    def step(command, expected=True):
        nonlocal count
        replies = {name: engine.step(command) for name, engine in engines.items()}
        trace.write(json.dumps({'step': count, 'command': command, 'replies': replies}) + '\n')
        trace.flush()
        count += 1
        assert all(x['ok'] == expected for x in replies.values()), (command, replies)
        if command['op'] == 'scan':
            # All fixtures have an integer first primary field; index traversal
            # order is intentionally separate from the compared row contents.
            rows = [sorted(x['rows'], key=lambda row: row[0]) for x in replies.values()]
            assert all(row == rows[0] for row in rows), (command, replies)
        return replies['axiom']

    def op(name, **values):
        return step({'op': name, **values})

    def column(name, kind, nullable=False):
        return {'name': name, 'type': kind, 'nullable': nullable}

    p = {'name': 'parents', 'columns': [column('id', 1), column('code', 5, True)], 'primary': [0],
         'indexes': [{'name': 'code', 'columns': [1], 'unique': True}]}
    parent = op('create', schema=p)['id']
    c = {'name': 'children', 'columns': [column('id', 1), column('parent', 1, True), column('code', 5, True)],
         'primary': [0], 'indexes': [{'name': 'parent', 'columns': [1]}, {'name': 'code', 'columns': [2]}],
         'foreign_keys': [{'name': 'parent', 'columns': [1], 'referenced_table': parent, 'references_name': 'parents', 'referenced_columns': [0]},
                          {'name': 'code', 'columns': [2], 'referenced_table': parent, 'references_name': 'parents', 'referenced_columns': [1]}]}
    op('create', schema=c)
    code, away = {'bytes': '6100ff'}, {'bytes': '62ff00'}
    op('begin'); op('insert', table='parents', row=[1, code]); op('commit')
    for row in ([1, 999, None], [1, None, away]):
        op('begin'); step({'op': 'insert', 'table': 'children', 'row': row}, False); op('rollback')
    op('begin'); op('delete', table='parents', key=[1]); op('savepoint')
    op('insert', table='parents', row=[1, away]); op('rollback_savepoint')
    op('insert', table='parents', row=[1, code]); op('insert', table='children', row=[1, 1, code]); op('commit')
    op('begin'); step({'op': 'delete', 'table': 'parents', 'key': [1]}, False); op('rollback')
    op('begin'); step({'op': 'update', 'table': 'parents', 'key': [1], 'row': [1, away]}, False); op('rollback')
    op('begin'); op('delete', table='children', key=[1]); op('delete', table='parents', key=[1])
    op('insert', table='parents', row=[2, code]); op('insert', table='children', row=[2, None, code]); op('commit')
    op('begin'); op('delete', table='children', key=[2]); op('update', table='parents', key=[2], row=[2, away])
    op('update', table='parents', key=[2], row=[2, code]); op('insert', table='children', row=[3, 2, code]); op('commit')
    op('begin'); op('savepoint'); step({'op': 'insert', 'table': 'children', 'row': [4, 999, code]}, False)
    op('rollback_savepoint'); op('insert', table='children', row=[4, None, None]); op('commit')
    # Composite MATCH SIMPLE skips checking when either component is NULL.
    composite = {'name': 'composite_parent', 'columns': [column('part', 0), column('key', 5)], 'primary': [0, 1]}
    parent = op('create', schema=composite)['id']
    composite_child = {'name': 'composite_child', 'columns': [column('id', 1), column('part', 0, True), column('key', 5, True)],
                       'primary': [0], 'indexes': [{'name': 'parent', 'columns': [1, 2]}],
                       'foreign_keys': [{'name': 'parent', 'columns': [1, 2], 'referenced_table': parent,
                                         'references_name': 'composite_parent', 'referenced_columns': [0, 1]}]}
    op('create', schema=composite_child)
    long_key = {'bytes': ('00ff41' * 2731)}
    op('begin'); op('insert', table='composite_parent', row=[-7, long_key])
    for row in ([1, -7, long_key], [2, None, away], [3, 999, None]):
        op('insert', table='composite_child', row=row)
    op('commit')
    op('begin'); step({'op': 'delete', 'table': 'composite_parent', 'key': [-7, long_key]}, False); op('rollback')
    for repeat in range(2):
        if repeat:
            op('reopen')
        op('begin')
        for schema in (p, c, composite, composite_child):
            op('scan', table=schema['name'])
            for index in schema.get('indexes', []):
                op('scan', table=schema['name'], index=index['name'])
        op('rollback')
    op('begin'); step({'op': 'insert', 'table': 'children', 'row': [5, 999, None]}, False); op('rollback')
    return {'steps': count, 'state': 'PASS', 'scope': 'Immediate FK semantics, restored primary/unique keys, binary/composite/NULL keys, savepoints, indexes and clean reopen. Native deterministic races/crash tests are separate; this fixture is not throughput evidence.'}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--packet', type=Path, required=True)
    parser.add_argument('--axiom', type=Path, required=True)
    parser.add_argument('--postgres-root', type=Path, required=True)
    args = parser.parse_args()
    assert os.environ.get('MALLOC_ARENA_MAX') == '16'
    lock = open('/mnt/nvme1/.axiom-benchmark.lock', 'a')
    fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
    packet = args.packet.resolve(); packet.mkdir(parents=True, exist_ok=False)
    runtime = PostgresRuntime(args.postgres_root, packet)
    engines = {}; result = {'state': 'RUNNING'}
    try:
        runtime.start()

        def sqlite_connect():
            connection = sqlite3.connect(packet / 'sqlite.db', isolation_level=None)
            connection.execute('PRAGMA foreign_keys=ON')
            connection.execute('PRAGMA journal_mode=WAL'); connection.execute('PRAGMA synchronous=FULL')
            assert connection.execute('PRAGMA foreign_keys').fetchone() == (1,)
            return connection

        engines = {'axiom': Axiom(args.axiom.resolve(), packet), 'postgresql': SQL('postgresql', runtime.connect),
                   'sqlite': SQL('sqlite', sqlite_connect)}
        result['versions'] = {'postgresql': engines['postgresql'].execute('SELECT version()')[0][0], 'sqlite': sqlite3.sqlite_version}
        result['isolation'] = {'axiom': 'snapshot with exact FK point/range conflict validation',
                               'postgresql': 'REPEATABLE READ', 'sqlite': 'WAL snapshots with serialized writers'}
        with (packet / 'trace.jsonl').open('w') as trace:
            result.update(exercise(engines, trace))
    except BaseException as error:
        result.update(state='FAIL', error=repr(error)); raise
    finally:
        errors = []
        for name, engine in engines.items():
            try:
                engine.close() if name == 'axiom' else engine.connection.close()
            except BaseException as error:
                errors.append(name + ': ' + repr(error))
        try:
            runtime.stop()
        except BaseException as error:
            errors.append('postgres shutdown: ' + repr(error))
        if errors:
            result.update(state='FAIL', cleanup_errors=errors)
        result['utc'] = datetime.datetime.now(datetime.timezone.utc).isoformat()
        (packet / 'result.json').write_text(json.dumps(result, indent=2) + '\n')
    assert result['state'] == 'PASS', result
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
