"""Actual Python SDK RPCs, lost replies, durable receipts and daemon restart."""
import argparse
import json
import os
from pathlib import Path
import sys

from axiom_client import Client, ClientLimits, EngineError, PendingWriteError, protocol as w

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'tests'))
from daemon_fixture import DaemonFixture, save_json


class LostReply(Exception):
    pass


class LoseOneReply:
    """Deliver the real RPC, then discard one successful client-side reply."""
    def __init__(self, stub, method):
        self.stub, self.method, self.lost = stub, method, False

    def __getattr__(self, name):
        call = getattr(self.stub, name)
        if name != self.method:
            return call
        def invoke(*args, **kwargs):
            result = call(*args, **kwargs)
            if not self.lost:
                assert result.HasField('outcome') and result.outcome.code == w.RESULT_OK
                self.lost = True
                raise LostReply(name)
            return result
        return invoke


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--daemon', required=True)
    parser.add_argument('--initializer', required=True)
    parser.add_argument('--root', required=True)
    args = parser.parse_args()
    os.umask(0o077)
    fixture = DaemonFixture(args.root, args.daemon, args.initializer)
    clients = []
    def connect():
        client = Client.connect(fixture.address, root_certificates=fixture.ca.read_bytes(),
            certificate_chain=fixture.client_cert.read_bytes(), private_key=fixture.client_key.read_bytes(),
            limits=ClientLimits(timeout_seconds=1, max_request_bytes=16384, max_response_bytes=65536))
        clients.append(client)
        return client
    def lose(client, method, operation):
        original = client._stub
        client._stub = LoseOneReply(original, method)
        try:
            try:
                operation()
            except LostReply:
                return
            raise AssertionError('reply-loss boundary was not reached')
        finally:
            client._stub = original
    try:
        fixture.start()
        client = connect()
        assert client.health().ready
        policy = w.WritePolicy(durability=w.DURABILITY_SYNC)
        state_file = fixture.root / 'session.json'
        session = client.open_session(60000, save_state=lambda state: save_json(state_file, state))
        key, value = b'python\x00\xff', b'first\x00\xff'
        lose(client, 'Put', lambda: session.put(key, value, policy=policy))
        saved = json.loads(state_file.read_text())
        assert saved['pending']['uncertain'] and saved == session.state()
        assert client.get(key).value == value
        other = client.open_session(60000)
        other.put(b'independent', b'progress', policy=policy)
        fixture.stop(crash=True)
        fixture.start()
        client = connect()
        session = client.restore_session(saved, save_state=lambda state: save_json(state_file, state))
        assert session.retry_pending().replayed
        assert client.get(key).value == value
        assert session.state()['next_request_number'] == 2
        session.write([w.Mutation(put=w.PutMutation(key=b'batch-a', value=b'a')),
                       w.Mutation(put=w.PutMutation(key=b'batch-b', value=b'b'))], policy=policy)
        results = client.multi_get([key, b'absent', key])
        assert [r.outcome.code for r in results] == [w.RESULT_OK, w.RESULT_NOT_FOUND, w.RESULT_OK]
        assert results[0].value == results[2].value == value
        with client.scan(limit=16, begin=b'batch-', end=b'batch.') as scan:
            assert [(r.key, r.value) for r in scan] == [(b'batch-a', b'a'), (b'batch-b', b'b')]
            assert scan.complete and scan.summary.rows == 2
        with client.scan(limit=1, reverse=True) as scan:
            assert len(list(scan)) == 1 and scan.complete and scan.summary.limit_reached
        session.delete_range(b'batch-', b'batch.', policy=policy)
        assert all(r.outcome.code == w.RESULT_NOT_FOUND for r in client.multi_get([b'batch-a', b'batch-b']))
        transaction = session.begin_transaction(policy=policy, mode=w.TRANSACTION_OPTIMISTIC)
        transaction.write(w.TRANSACTION_PUT, b'committed', b'after-restart')
        assert transaction.get(b'committed').value == b'after-restart'
        with transaction.scan(limit=16, begin=b'committed', end=b'committef') as scan:
            assert [r.key for r in scan] == [b'committed'] and scan.complete
        lose(client, 'CommitTransaction', transaction.commit)
        saved = json.loads(state_file.read_text())
        assert saved['pending']['method'] == 'CommitTransaction'
        try:
            transaction.abort()
            raise AssertionError('uncertain commit was discarded')
        except PendingWriteError:
            pass
        fixture.stop(crash=True)
        fixture.start()
        client = connect()
        session = client.restore_session(saved, save_state=lambda state: save_json(state_file, state))
        assert session.retry_pending().replayed
        assert client.get(b'committed').value == b'after-restart'
        aborted = session.begin_transaction(policy=policy, mode=w.TRANSACTION_PESSIMISTIC)
        aborted.write(w.TRANSACTION_PUT, b'aborted', b'invisible')
        aborted.abort()
        assert client.multi_get([b'aborted'])[0].outcome.code == w.RESULT_NOT_FOUND
        lose(client, 'CreateNamespace', lambda: session.create_namespace('python-sdk'))
        saved = json.loads(state_file.read_text())
        fixture.stop()
        fixture.start()
        client = connect()
        session = client.restore_session(saved)
        assert session.retry_pending().replayed
        page = client.list_namespaces(limit=1)
        namespaces = list(page.namespaces)
        while page.HasField('next_after_id'):
            page = client.list_namespaces(limit=1, after_id=page.next_after_id)
            namespaces.extend(page.namespaces)
        identity = next(n.id for n in namespaces if n.name == 'python-sdk')
        lose(client, 'DropNamespace', lambda: session.drop_namespace('python-sdk', identity))
        replacement = client.open_session(60000)
        replacement.create_namespace('python-sdk')
        assert session.retry_pending().replayed
        new_id = next(n.id for n in client.list_namespaces(limit=16).namespaces if n.name == 'python-sdk')
        assert new_id > identity
        try:
            session.drop_namespace('python-sdk', identity)
            raise AssertionError('stale ID removed the replacement')
        except EngineError as error:
            assert not error.uncertain
        session.drop_namespace('python-sdk', new_id)
        session.delete(key, policy=policy)
        session.close()
        assert 'axiom_server_sessions' in client.metrics().prometheus_text
        fixture.stop()
        fixture.check_preserved()
        print('PASS Python SDK real RPC, binary data, bounded scans, transactions, namespace IDs, retained retries and crash restart')
    finally:
        for client in clients:
            client.close()
        fixture.close()


if __name__ == '__main__':
    main()
