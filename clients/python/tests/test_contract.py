import threading
import unittest

from axiom_client.client import Client
from axiom_client.config import ClientLimits
from axiom_client.errors import EngineError, IncompleteScan, PendingWriteError, ProtocolError, RequestTooLarge, SessionBusy
from axiom_client.session import Session
from axiom_client.transaction import Transaction
from axiom_client._generated import axiom_pb2 as wire


class LostReply(Exception):
    pass


def outcome(code=wire.RESULT_OK, uncertain=False):
    return wire.Outcome(code=code, outcome_uncertain=uncertain)


def reply(code=wire.RESULT_OK, uncertain=False, replayed=False):
    return wire.WriteResponse(outcome=outcome(code, uncertain), replayed=replayed)


class Stream:
    def __init__(self, items):
        self.items = iter(items)
        self.cancelled = False

    def __iter__(self):
        return self

    def __next__(self):
        item = next(self.items)
        if isinstance(item, BaseException):
            raise item
        return item

    def cancel(self):
        self.cancelled = True


class Stub:
    def __init__(self):
        self.actions = []
        self.calls = []

    def __getattr__(self, method):
        def invoke(request, *, timeout):
            self.calls.append((method, request.SerializeToString(deterministic=True), timeout))
            action = self.actions.pop(0)
            if isinstance(action, BaseException):
                raise action
            return action(request) if callable(action) else action
        return invoke


class Contract(unittest.TestCase):
    def setUp(self):
        # Exercise the real Client request/outcome/stream paths with a scripted
        # transport boundary; separate daemon integration covers generated RPC.
        self.client = object.__new__(Client)
        self.client.limits = ClientLimits(timeout_seconds=2, max_request_bytes=4096, max_response_bytes=8192)
        self.stub = self.client._stub = Stub()
        self.session = Session(self.client, 'a' * 64, 100000)
        self.policy = wire.WritePolicy(durability=wire.DURABILITY_SYNC)

    def put(self, key=b'k\x00', value=b'v\xff'):
        return self.session.put(key, value, policy=self.policy)

    def transaction(self):
        return Transaction(self.session, 'b' * 32, 'records', self.policy)

    def test_transaction_identity_uses_server_transaction_format(self):
        self.transaction()
        for identity in ('b' * 64, 'b' * 31, 'G' * 32, ''):
            with self.assertRaises(ProtocolError):
                Transaction(self.session, identity, 'records', self.policy)

    def test_lost_reply_preserves_bytes_and_token(self):
        self.stub.actions = [LostReply(), reply(replayed=True)]
        with self.assertRaises(LostReply): self.put()
        with self.assertRaises(PendingWriteError): self.put(value=b'different')
        self.assertEqual(len(self.stub.calls), 1)
        self.assertTrue(self.session.retry_pending().replayed)
        self.assertEqual(self.stub.calls[0], self.stub.calls[1])
        self.assertEqual(self.session.state()['next_request_number'], 2)
        self.assertIsNone(self.session.state()['pending'])

    def test_first_definite_rejection_keeps_number(self):
        self.stub.actions = [reply(wire.RESULT_INVALID_ARGUMENT), reply()]
        with self.assertRaises(EngineError): self.put()
        self.assertIsNone(self.session.state()['pending'])
        self.put(value=b'corrected')
        requests = [wire.PutRequest.FromString(x[1]) for x in self.stub.calls]
        self.assertEqual([x.retry.request_number for x in requests], [1, 1])

    def test_later_rejection_cannot_resolve_prior_uncertainty(self):
        self.stub.actions = [LostReply(), reply(wire.RESULT_NOT_FOUND)]
        with self.assertRaises(LostReply): self.put()
        with self.assertRaises(EngineError): self.session.retry_pending()
        self.assertTrue(self.session.state()['pending']['uncertain'])
        with self.assertRaises(PendingWriteError): self.session.close()

    def test_uncertain_engine_and_missing_outcome_retain_request(self):
        for response, error in [(reply(wire.RESULT_IO_ERROR, uncertain=True), EngineError),
                                (wire.WriteResponse(), ProtocolError)]:
            with self.subTest(response=response):
                self.session = Session(self.client, 'a' * 64, 100000)
                self.stub.actions = [response, reply(replayed=True)]
                with self.assertRaises(error): self.put()
                self.session.retry_pending()
                self.assertEqual(self.stub.calls[-2], self.stub.calls[-1])

    def test_pending_copy_and_application_restart(self):
        request = wire.PutRequest(key=b'original', value=b'value', policy=self.policy)
        self.stub.actions = [LostReply(), reply(replayed=True)]
        with self.assertRaises(LostReply): self.session.execute('Put', request)
        request.key = b'mutated'
        restored = Session.from_state(self.client, self.session.state())
        restored.retry_pending()
        self.assertEqual(self.stub.calls[-2], self.stub.calls[-1])

    def test_oversize_rejected_before_pending_or_transport(self):
        with self.assertRaises(RequestTooLarge): self.put(value=b'x' * 8192)
        self.assertIsNone(self.session.state()['pending'])
        self.assertEqual(self.stub.calls, [])

    def test_durable_callback_failure_retains_exact_request(self):
        saved = []
        def save(state):
            saved.append(state)
            if state['pending'] is None: raise OSError('journal unavailable')
        self.session = Session(self.client, 'a' * 64, 100000, save_state=save)
        self.stub.actions = [reply(), reply(replayed=True)]
        with self.assertRaises(OSError): self.put()
        self.assertTrue(self.session.state()['pending']['uncertain'])
        self.session._save = saved.append
        self.session.retry_pending()
        self.assertEqual(self.stub.calls[-2], self.stub.calls[-1])
        self.assertEqual(saved[-1]['next_request_number'], 2)

    def test_staging_receipt_advances_even_when_recorded_result_is_error(self):
        tx = self.transaction()
        self.stub.actions = [LostReply(), wire.TransactionWriteResponse(
            outcome=outcome(wire.RESULT_BUSY), replayed=True, operation_recorded=True),
            wire.TransactionWriteResponse(outcome=outcome(), operation_recorded=True)]
        with self.assertRaises(LostReply): tx.write(wire.TRANSACTION_PUT, b'k', b'v')
        with self.assertRaises(PendingWriteError): tx.write(wire.TRANSACTION_PUT, b'k', b'changed')
        with self.assertRaises(PendingWriteError): tx.commit()
        with self.assertRaises(EngineError): tx.retry_pending()
        self.assertEqual(self.stub.calls[0], self.stub.calls[1])
        tx.write(wire.TRANSACTION_DELETE, b'k')
        self.assertEqual(wire.TransactionWriteRequest.FromString(self.stub.calls[-1][1]).operation_number, 2)
        self.assertEqual(self.session.state()['next_request_number'], 1)

    def test_commit_retry_freezes_transaction_and_never_restamps(self):
        tx = self.transaction()
        self.stub.actions = [LostReply(), reply(replayed=True), reply()]
        with self.assertRaises(LostReply): tx.commit()
        with self.assertRaises(PendingWriteError): tx.write(wire.TRANSACTION_PUT, b'k', b'v')
        with self.assertRaises(PendingWriteError): tx.abort()
        with self.assertRaises(PendingWriteError): self.put()
        result = tx.commit()
        self.assertTrue(result.replayed)
        self.assertEqual(self.stub.calls[0], self.stub.calls[1])
        result.replayed = False
        self.assertTrue(tx.commit().replayed)
        self.assertEqual(len(self.stub.calls), 2)
        self.put()
        self.assertEqual(wire.PutRequest.FromString(self.stub.calls[-1][1]).retry.request_number, 2)

    def test_commit_restores_session_receipt_without_recreating_transaction(self):
        self.stub.actions = [LostReply(), reply(replayed=True)]
        with self.assertRaises(LostReply): self.transaction().commit()
        restored = self.client.restore_session(self.session.state())
        restored.retry_pending()
        self.assertEqual([x[0] for x in self.stub.calls], ['CommitTransaction', 'CommitTransaction'])
        self.assertEqual(self.stub.calls[0], self.stub.calls[1])

    def test_local_commit_rejection_does_not_freeze_unsubmitted_transaction(self):
        tx = self.transaction()
        self.stub.actions = [LostReply(), wire.TransactionWriteResponse(outcome=outcome(), operation_recorded=True)]
        with self.assertRaises(LostReply): self.put()
        with self.assertRaises(PendingWriteError): tx.commit()
        tx.write(wire.TRANSACTION_PUT, b'k', b'v')
        self.assertEqual(self.stub.calls[-1][0], 'TransactionWrite')

    def test_settled_commit_number_cannot_be_reused_after_interruption(self):
        tx = self.transaction()
        self.stub.actions = [LostReply(), reply(replayed=True)]
        with self.assertRaises(LostReply): tx.commit()
        self.session.retry_pending()
        with self.assertRaises(PendingWriteError): tx.commit()
        self.assertEqual(len(self.stub.calls), 2)

    def test_abort_can_discard_uncertain_staging_but_never_reopen_it(self):
        tx = self.transaction()
        self.stub.actions = [LostReply(), LostReply(), wire.AbortTransactionResponse(outcome=outcome(wire.RESULT_NOT_FOUND))]
        with self.assertRaises(LostReply): tx.write(wire.TRANSACTION_MERGE, b'k', b'v')
        with self.assertRaises(LostReply): tx.abort()
        with self.assertRaises(PendingWriteError): tx.get(b'k')
        tx.abort()
        self.assertEqual(self.stub.calls[-2], self.stub.calls[-1])
        with self.assertRaises(PendingWriteError): tx.commit()

    def test_namespace_and_commit_share_session_sequence(self):
        self.stub.actions = [reply(), reply(), reply(), reply()]
        self.put()
        self.session.create_namespace('records')
        self.transaction().commit()
        self.session.drop_namespace('records', 7)
        types = [wire.PutRequest, wire.CreateNamespaceRequest, wire.CommitTransactionRequest, wire.DropNamespaceRequest]
        requests = [typ.FromString(call[1]) for typ, call in zip(types, self.stub.calls)]
        self.assertEqual([requests[0].retry.request_number, requests[1].retry.request_number,
            requests[2].request_number, requests[3].retry.request_number], [1, 2, 3, 4])

    def test_drop_retry_keeps_original_namespace_identity(self):
        self.stub.actions = [LostReply(), reply(replayed=True)]
        with self.assertRaises(LostReply): self.session.drop_namespace('records', 7)
        with self.assertRaises(PendingWriteError): self.session.drop_namespace('records', 8)
        self.session.retry_pending()
        self.assertEqual(self.stub.calls[0], self.stub.calls[1])
        self.assertEqual(wire.DropNamespaceRequest.FromString(self.stub.calls[-1][1]).expected_id, 7)

    def test_session_serialization_does_not_block_an_independent_session(self):
        entered, release = threading.Event(), threading.Event()
        failures = []
        def held(_):
            entered.set()
            if not release.wait(3): raise AssertionError('test release timed out')
            return reply()
        self.stub.actions = [held, reply()]
        def first():
            try: self.put()
            except BaseException as error: failures.append(error)
        worker = threading.Thread(target=first)
        worker.start()
        try:
            self.assertTrue(entered.wait(3))
            with self.assertRaises(SessionBusy): self.put()
            independent = Session(self.client, 'c' * 64, 100000)
            independent.put(b'independent', b'value', policy=self.policy)
            self.assertEqual(len(self.stub.calls), 2)
        finally:
            release.set()
            worker.join(3)
        self.assertFalse(worker.is_alive())
        self.assertEqual(failures, [])

    def test_scan_requires_summary_and_successful_transport(self):
        row = wire.ScanItem(record=wire.Record(key=b'k', value=b'v'))
        summary = wire.ScanItem(summary=wire.ScanSummary(outcome=outcome(), rows=1, limit_reached=True))
        good = Stream([row, summary])
        self.stub.actions = [good]
        scan = self.client.scan(limit=1, begin=b'')
        self.assertEqual([(x.key, x.value) for x in scan], [(b'k', b'v')])
        self.assertTrue(scan.complete)
        self.assertEqual(scan.summary.rows, 1)
        request = wire.ScanRequest.FromString(self.stub.calls[-1][1])
        self.assertTrue(request.HasField('begin'))
        self.assertFalse(request.HasField('end'))
        for items in ([row], [row, summary, LostReply()], [row, summary, row],
                      [row, wire.ScanItem(summary=wire.ScanSummary(outcome=outcome(), rows=0))],
                      [row, row, summary], [wire.ScanItem()]):
            with self.subTest(items=items):
                stream = Stream(items)
                self.stub.actions = [stream]
                scan = self.client.scan(limit=1)
                with self.assertRaises((IncompleteScan, LostReply)): list(scan)
                self.assertFalse(scan.complete)
                self.assertTrue(stream.cancelled)
                with self.assertRaises(IncompleteScan): _ = scan.summary

    def test_transaction_scan_retains_ownership_until_closed(self):
        tx = self.transaction()
        row = wire.ScanItem(record=wire.Record(key=b'k', value=b'v'))
        stream = Stream([row])
        self.stub.actions = [stream, wire.TransactionGetResponse(outcome=outcome(), value=b'v')]
        scan = tx.scan(limit=1)
        self.assertEqual(next(scan).key, b'k')
        with self.assertRaises(SessionBusy): tx.commit()
        scan.close()
        self.assertTrue(stream.cancelled)
        self.assertFalse(scan.complete)
        self.assertEqual(tx.get(b'k').value, b'v')

    def test_failed_scan_setup_releases_transaction(self):
        tx = self.transaction()
        with self.assertRaises(ValueError): tx.scan(limit=0)
        self.stub.actions = [wire.TransactionGetResponse(outcome=outcome(), value=b'v')]
        self.assertEqual(tx.get(b'k').value, b'v')

    def test_scan_cumulative_response_limit_is_enforced(self):
        self.client.limits = ClientLimits(timeout_seconds=2, max_request_bytes=4096, max_response_bytes=10)
        stream = Stream([wire.ScanItem(record=wire.Record(key=b'k', value=b'v' * 20))])
        self.stub.actions = [stream]
        scan = self.client.scan(limit=1)
        with self.assertRaises(IncompleteScan): next(scan)
        self.assertTrue(stream.cancelled)


if __name__ == '__main__':
    unittest.main()
