"""Ephemeral transaction state with independent staging and commit receipts."""
import threading

from ._generated import axiom_pb2 as wire
from .errors import EngineError, PendingWriteError, ProtocolError, SessionBusy, check_outcome


class Transaction:
    def __init__(self, session, identity, namespace, policy):
        if not isinstance(identity, str) or len(identity) != 32 or any(c not in "0123456789abcdef" for c in identity):
            raise ProtocolError("invalid transaction identity")
        self._session = session
        self._client = session._client
        self._ref = wire.TransactionRef(session_id=session.id, transaction_id=identity, namespace_name=namespace)
        self._policy = wire.WritePolicy(); self._policy.CopyFrom(policy)
        self._next = 1
        self._pending = None
        self._uncertain = False
        self._ended = False
        self._commit_started = False
        self._commit_number = None
        self._committed = None
        self._lock = threading.Lock()

    def _enter(self, *, allow_ended=False):
        if not self._lock.acquire(blocking=False):
            raise SessionBusy("another call owns this transaction")
        if self._ended and not allow_ended:
            self._lock.release()
            raise PendingWriteError("transaction has ended")

    def _ready(self):
        if self._commit_started:
            raise PendingWriteError("commit has started; retry its original receipt instead of changing the transaction")
        if self._pending is not None:
            raise PendingWriteError("retry or abort the pending staging operation first")

    def get(self, key, *, for_update=False):
        self._enter()
        try:
            self._ready()
            return check_outcome(self._client._rpc("TransactionGet",
                wire.TransactionGetRequest(transaction=self._ref, key=key, for_update=for_update)))
        finally:
            self._lock.release()

    def write(self, kind, key, value=b""):
        self._enter()
        try:
            if self._commit_started:
                raise PendingWriteError("commit has started; transaction staging is frozen")
            if self._next > (1 << 64) - 1:
                raise PendingWriteError("transaction operation numbers are exhausted")
            request = wire.TransactionWriteRequest(transaction=self._ref, operation_number=self._next,
                kind=kind, key=key, value=value)
            self._client._request(request)
            payload = request.SerializeToString(deterministic=True)
            if self._pending is not None and self._pending != payload:
                raise PendingWriteError("retry the retained staging operation before changing it")
            if self._pending is None:
                self._pending, self._uncertain = payload, False
            return self._send_staged()
        finally:
            self._lock.release()

    def retry_pending(self):
        self._enter()
        try:
            if self._pending is None:
                raise PendingWriteError("transaction has no pending staging operation")
            return self._send_staged()
        finally:
            self._lock.release()

    def _send_staged(self):
        was_uncertain = self._uncertain
        self._uncertain = True
        request = wire.TransactionWriteRequest.FromString(self._pending)
        response = self._client._rpc("TransactionWrite", request)
        if not response.HasField("outcome"):
            raise ProtocolError("staging response omitted its outcome")
        if response.operation_recorded:
            self._next += 1
            self._pending, self._uncertain = None, False
        elif not response.outcome.code:
            raise ProtocolError("successful staging response did not record its operation")
        elif not was_uncertain and not response.outcome.outcome_uncertain:
            self._pending, self._uncertain = None, False
        check_outcome(response)
        return response

    def scan(self, *, limit, begin=None, end=None, reverse=False):
        """Own the transaction until iteration completes or the scan is closed."""
        self._enter()
        try:
            self._ready()
            request = wire.TransactionScanRequest(transaction=self._ref, limit=limit, reverse=reverse)
            if begin is not None:
                request.begin = begin
            if end is not None:
                request.end = end
            return self._client._scan("TransactionScan", request, on_close=self._lock.release)
        except BaseException:
            self._lock.release()
            raise

    def commit(self):
        """Commit once, or resolve the exact original session receipt after loss."""
        self._enter(allow_ended=True)
        try:
            if self._committed is not None:
                response = wire.WriteResponse()
                response.CopyFrom(self._committed)
                return response
            if self._ended:
                raise PendingWriteError("transaction was aborted")
            if self._pending is not None:
                raise PendingWriteError("resolve the pending staging operation before committing")
            request = wire.CommitTransactionRequest(transaction=self._ref, policy=self._policy)
            def started(number):
                self._commit_number = number
                self._commit_started = True
            response = self._session._execute("CommitTransaction", request,
                expected_number=self._commit_number, before_send=started)
            # Cache before allocating the caller's copy. A failed copy/repeated
            # call cannot stamp a second commit at the session's next number.
            self._committed = response
            self._ended = True
            result = wire.WriteResponse()
            result.CopyFrom(response)
            return result
        finally:
            self._lock.release()

    def abort(self):
        """Discard private staging; never use abort to resolve uncertain commit."""
        self._enter(allow_ended=True)
        try:
            if self._commit_started:
                raise PendingWriteError("a started commit must be resolved with its original session receipt")
            # A lost abort response can be retried, but cannot reopen staging.
            self._ended = True
            response = self._client._rpc("AbortTransaction", wire.AbortTransactionRequest(transaction=self._ref))
            try:
                check_outcome(response)
            except EngineError as error:
                if error.code != wire.RESULT_NOT_FOUND or error.uncertain:
                    raise
            self._pending, self._uncertain = None, False
            return response
        finally:
            self._lock.release()
