"""Interactive and JSON-lines native shell; commands never retry implicitly."""
import argparse
import base64
import contextlib
import json
from pathlib import Path
import sys

import grpc
from google.protobuf.json_format import MessageToDict

from . import Client, ClientLimits, EngineError, PendingWriteError, protocol as wire
from .shell_state import ReceiptFile


def binary(value):
    if isinstance(value, str):
        return value.encode('utf-8')
    if isinstance(value, dict) and set(value) == {'base64'} and isinstance(value['base64'], str):
        return base64.b64decode(value['base64'], validate=True)
    raise ValueError('bytes must be UTF-8 text or {"base64":"..."}')


def fields(command, required=(), optional=()):
    if not isinstance(command, dict) or not set(required) <= set(command) or set(command) - {'op', *required, *optional}:
        raise ValueError('missing or unknown command fields')
    for name in ('limit', 'after_id', 'expected_id', 'ttl_seconds', 'lock_wait_ms'):
        if name in command:
            value = command[name]
            maximum = (1 << (32 if name in ('after_id', 'expected_id') else 64)) - 1
            minimum = 1 if name in ('limit', 'expected_id') else 0
            if type(value) is not int or not minimum <= value <= maximum:
                raise ValueError(name + ' is outside its integer range')


def policy(command):
    names = {'sync': wire.DURABILITY_SYNC, 'async': wire.DURABILITY_ASYNC}
    if command.get('durability') not in names:
        raise ValueError('durability must be sync or async')
    if 'no_slowdown' in command and not isinstance(command['no_slowdown'], bool):
        raise ValueError('no_slowdown must be boolean')
    return wire.WritePolicy(durability=names[command['durability']], no_slowdown=command.get('no_slowdown', False))


class Shell:
    def __init__(self, client, receipt, lifetime_ms, emit):
        self.client, self.receipt, self.lifetime_ms, self.emit = client, receipt, lifetime_ms, emit
        self.session = self.transaction = None
        if receipt is not None:
            saved = receipt.load()
            if saved is not None:
                self.session = client.restore_session(saved, save_state=receipt.save)

    def writer(self):
        if self.receipt is None:
            raise ValueError('writes require --session-state')
        if self.session is None:
            if self.lifetime_ms is None:
                raise ValueError('opening a session requires --session-lifetime-ms')
            self.session = self.client.open_session(self.lifetime_ms, save_state=self.receipt.save)
        return self.session

    def tx(self):
        if self.transaction is None:
            raise ValueError('no transaction is active')
        return self.transaction

    def execute(self, command):
        if not isinstance(command, dict) or not isinstance(command.get('op'), str):
            raise ValueError('each command must be an object with an op')
        op = command['op']
        namespace = command.get('namespace', '')
        if op == 'get':
            fields(command, ('key',), ('namespace',))
            return self.client.get(binary(command['key']), namespace=namespace)
        if op == 'multi-get':
            fields(command, ('keys',), ('namespace',))
            if not isinstance(command['keys'], list): raise ValueError('keys must be an array')
            return {'results': [MessageToDict(r, preserving_proto_field_name=True) for r in self.client.multi_get(
                [binary(key) for key in command['keys']], namespace=namespace)]}
        if op in ('health', 'metrics'):
            fields(command)
            return getattr(self.client, op)()
        if op == 'namespaces':
            fields(command, ('limit',), ('after_id',))
            return self.client.list_namespaces(limit=command['limit'], after_id=command.get('after_id'))
        if op == 'create-namespace':
            fields(command, ('name',), ('ttl_seconds',))
            return self.writer().create_namespace(command['name'], ttl_seconds=command.get('ttl_seconds', 0))
        if op == 'drop-namespace':
            fields(command, ('name', 'expected_id'))
            return self.writer().drop_namespace(command['name'], command['expected_id'])
        if op in ('put', 'delete', 'delete-range'):
            keys = ('key', 'value') if op == 'put' else ('key',) if op == 'delete' else ('begin', 'end')
            fields(command, (*keys, 'durability'), ('namespace', 'no_slowdown'))
            writes = policy(command)
            values = [binary(command[k]) for k in keys]
            return getattr(self.writer(), op.replace('-', '_'))(*values, policy=writes, namespace=namespace)
        if op == 'batch':
            fields(command, ('mutations', 'durability'), ('namespace', 'no_slowdown'))
            writes = policy(command)
            if not isinstance(command['mutations'], list): raise ValueError('mutations must be an array')
            mutations = []
            for item in command['mutations']:
                kind = item.get('op') if isinstance(item, dict) else None
                if kind == 'put':
                    fields(item, ('key', 'value')); mutations.append(wire.Mutation(put=wire.PutMutation(key=binary(item['key']), value=binary(item['value']))))
                elif kind == 'delete':
                    fields(item, ('key',)); mutations.append(wire.Mutation(delete=wire.DeleteMutation(key=binary(item['key']))))
                elif kind == 'delete-range':
                    fields(item, ('begin', 'end')); mutations.append(wire.Mutation(delete_range=wire.DeleteRangeMutation(begin=binary(item['begin']), end=binary(item['end']))))
                else:
                    raise ValueError('batch mutation must be put, delete or delete-range')
            return self.writer().write(mutations, policy=writes, namespace=namespace)
        if op in ('retry', 'session-state', 'session-close'):
            fields(command)
            if self.session is None: raise ValueError('no session is registered')
            return {'retry': self.session.retry_pending, 'session-state': self.session.state, 'session-close': self.session.close}[op]()
        if op == 'begin':
            fields(command, ('mode', 'durability'), ('namespace', 'no_slowdown', 'serializable', 'lock_wait_ms'))
            if self.transaction is not None: raise ValueError('finish the existing transaction first')
            modes = {'optimistic': wire.TRANSACTION_OPTIMISTIC, 'pessimistic': wire.TRANSACTION_PESSIMISTIC}
            if command['mode'] not in modes: raise ValueError('mode must be optimistic or pessimistic')
            if 'serializable' in command and not isinstance(command['serializable'], bool): raise ValueError('serializable must be boolean')
            writes = policy(command)
            self.transaction = self.writer().begin_transaction(policy=writes, mode=modes[command['mode']], namespace=namespace,
                serializable=command.get('serializable', False), lock_wait_ms=command.get('lock_wait_ms', 0))
            return {'transaction': 'active'}
        if op == 'tx-get':
            fields(command, ('key',), ('for_update',))
            if 'for_update' in command and not isinstance(command['for_update'], bool): raise ValueError('for_update must be boolean')
            return self.tx().get(binary(command['key']), for_update=command.get('for_update', False))
        if op == 'tx-write':
            fields(command, ('kind', 'key'), ('value',))
            kinds = {'put': wire.TRANSACTION_PUT, 'delete': wire.TRANSACTION_DELETE, 'insert': wire.TRANSACTION_INSERT, 'merge': wire.TRANSACTION_MERGE}
            if command['kind'] not in kinds: raise ValueError('unknown transaction mutation kind')
            if command['kind'] == 'delete' and 'value' in command: raise ValueError('delete has no value')
            if command['kind'] != 'delete' and 'value' not in command: raise ValueError('mutation requires a value')
            return self.tx().write(kinds[command['kind']], binary(command['key']), binary(command.get('value', '')))
        if op in ('commit', 'abort', 'tx-retry'):
            fields(command)
            tx = self.tx()
            response = {'commit': tx.commit, 'abort': tx.abort, 'tx-retry': tx.retry_pending}[op]()
            if op != 'tx-retry': self.transaction = None
            return response
        if op in ('scan', 'tx-scan'):
            fields(command, ('limit',), ('begin', 'end', 'reverse', *(() if op == 'tx-scan' else ('namespace',))))
            options = {k: binary(command[k]) for k in ('begin', 'end') if k in command}
            if 'reverse' in command and not isinstance(command['reverse'], bool): raise ValueError('reverse must be boolean')
            options.update(limit=command['limit'], reverse=command.get('reverse', False))
            if op == 'scan': options['namespace'] = namespace
            with (self.client if op == 'scan' else self.tx()).scan(**options) as scan:
                for record in scan:
                    self.emit({'event': 'record', 'record': MessageToDict(record, preserving_proto_field_name=True)})
                return {'complete': scan.complete, 'summary': MessageToDict(scan.summary, preserving_proto_field_name=True)}
        raise ValueError('unknown op: ' + op)


def unique_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError('duplicate JSON field: ' + key)
        result[key] = value
    return result


def emit_json(output, value):
    output.write(json.dumps(value, ensure_ascii=True, separators=(',', ':')) + '\n')
    output.flush()


def error_result(error):
    result = {'type': type(error).__name__, 'message': str(error)}
    if isinstance(error, EngineError):
        result.update(code=error.code, outcome_uncertain=error.uncertain)
    if isinstance(error, grpc.RpcError):
        result['transport_code'] = error.code().name
    return {'ok': False, 'error': result}


def run_commands(shell, source, output, diagnostics, max_command_bytes, *, interactive=False, continue_on_error=False):
    failed = False
    while True:
        if interactive:
            diagnostics.write('axiom> '); diagnostics.flush()
        line = source.readline(max_command_bytes + 1)
        if not line:
            return int(failed)
        if len(line) > max_command_bytes:
            emit_json(output, error_result(ValueError('command exceeds --max-command-bytes')))
            return 1
        if not line.strip():
            continue
        try:
            command = json.loads(line, object_pairs_hook=unique_object)
            result = shell.execute(command)
            if not isinstance(result, dict):
                result = MessageToDict(result, preserving_proto_field_name=True)
            emit_json(output, {'ok': True, 'result': result})
        except Exception as error:
            failed = True
            emit_json(output, error_result(error))
            if not interactive and not continue_on_error:
                return 1


def main(argv=None):
    parser = argparse.ArgumentParser(description='Axiom native JSON-lines shell. Bytes are text or {"base64":"..."}; writes require explicit durability.')
    for name in ('target', 'ca', 'cert', 'key'):
        parser.add_argument('--' + name, required=True)
    parser.add_argument('--timeout-seconds', type=float, required=True)
    for name in ('max-request-bytes', 'max-response-bytes', 'max-command-bytes'):
        parser.add_argument('--' + name, type=int, required=True)
    parser.add_argument('--session-state', help='durable receipt file; required for mutations')
    parser.add_argument('--session-lifetime-ms', type=int, help='required only when opening a new session')
    parser.add_argument('--file', help='read JSON-lines commands from this file instead of stdin')
    parser.add_argument('--continue-on-error', action='store_true', help='keep reading script commands after errors; exit status remains nonzero')
    args = parser.parse_args(argv)
    if args.max_command_bytes <= 0:
        parser.error('--max-command-bytes must be positive')
    if args.session_lifetime_ms is not None and not 0 < args.session_lifetime_ms <= (1 << 64) - 1:
        parser.error('--session-lifetime-ms must be a positive uint64')
    try:
        limits = ClientLimits(args.timeout_seconds, args.max_request_bytes, args.max_response_bytes)
        with contextlib.ExitStack() as stack:
            receipt = stack.enter_context(ReceiptFile(args.session_state, args.target)) if args.session_state else None
            client = stack.enter_context(Client.connect(args.target, root_certificates=Path(args.ca).read_bytes(),
                certificate_chain=Path(args.cert).read_bytes(), private_key=Path(args.key).read_bytes(), limits=limits))
            shell = Shell(client, receipt, args.session_lifetime_ms, lambda item: emit_json(sys.stdout, item))
            source = stack.enter_context(open(args.file, 'rb')) if args.file else sys.stdin.buffer
            return run_commands(shell, source, sys.stdout, sys.stderr, args.max_command_bytes,
                interactive=not args.file and sys.stdin.isatty(), continue_on_error=args.continue_on_error)
    except KeyboardInterrupt:
        return 130
    except Exception as error:
        emit_json(sys.stdout, error_result(error))
        return 1


if __name__ == '__main__':
    raise SystemExit(main())
