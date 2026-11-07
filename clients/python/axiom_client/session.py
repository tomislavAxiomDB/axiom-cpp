"""One owned pending request per registered session."""
import base64
import threading

from ._generated import axiom_pb2 as wire
from .errors import EngineError, PendingWriteError, ProtocolError, RequestTooLarge, SessionBusy, check_outcome

_MAX_NUMBER = (1 << 64) - 1
_REQUESTS = {name: getattr(wire, name + "Request") for name in (
    "Put", "Delete", "DeleteRange", "Write", "CreateNamespace", "DropNamespace", "CommitTransaction")}


class Session:
    """Serialize writes; keep unknown outcomes until an identical retry succeeds.

    ``save_state``, when supplied, must durably replace the application's stored
    state before returning. It runs before transmission and before accepting a
    completed state transition, and must not reenter this Session. Without it,
    pending state is in-memory only; export it with ``state()`` after an error.
    """

    def __init__(self, client, session_id, expires_unix_ms, *, save_state=None):
        if not isinstance(session_id, str) or len(session_id) != 64 or any(c not in "0123456789abcdef" for c in session_id):
            raise ValueError("invalid registered session id")
        if isinstance(expires_unix_ms, bool) or not isinstance(expires_unix_ms, int) or not 0 < expires_unix_ms <= _MAX_NUMBER:
            raise ValueError("invalid session expiry")
        self._client = client
        self._id = session_id
        self._expires = expires_unix_ms
        self._next = 1
        self._pending = None
        self._uncertain = False
        self._closed = False
        self._lock = threading.Lock()
        self._save = save_state

    @property
    def id(self):
        return self._id

    @property
    def expires_unix_ms(self):
        return self._expires

    @classmethod
    def from_state(cls, client, state, *, save_state=None):
        """Restore application-owned state without opening a replacement session."""
        fields = {"version", "session_id", "expires_unix_ms", "next_request_number", "closed", "pending"}
        if not isinstance(state, dict) or set(state) != fields or state["version"] != 1:
            raise ValueError("invalid session state format")
        result = cls(client, state["session_id"], state["expires_unix_ms"], save_state=save_state)
        number = state["next_request_number"]
        if isinstance(number, bool) or not isinstance(number, int) or not 1 <= number <= _MAX_NUMBER + 1:
            raise ValueError("invalid saved request number")
        if not isinstance(state["closed"], bool):
            raise ValueError("invalid saved session lifecycle")
        result._next, result._closed = number, state["closed"]
        pending = state["pending"]
        if pending is not None:
            if result._closed or number > _MAX_NUMBER or not isinstance(pending, dict) or set(pending) != {"method", "request", "uncertain"}:
                raise ValueError("invalid pending session state")
            method, encoded = pending["method"], pending["request"]
            if method not in _REQUESTS or not isinstance(encoded, str) or not isinstance(pending["uncertain"], bool):
                raise ValueError("invalid pending request fields")
            if len(encoded) > 4 * ((client.limits.max_request_bytes + 2) // 3):
                raise RequestTooLarge("saved pending request exceeds the client byte budget")
            payload = base64.b64decode(encoded, validate=True)
            if len(payload) > client.limits.max_request_bytes:
                raise RequestTooLarge("saved pending request exceeds the client byte budget")
            request = _REQUESTS[method].FromString(payload)
            if method == "CommitTransaction":
                identity, saved_number = request.transaction.session_id, request.request_number
            else:
                identity, saved_number = request.retry.session_id, request.retry.request_number
            if identity != result.id or saved_number != number:
                raise ValueError("saved request token differs from its session")
            # Retain original bytes, including any protobuf unknown fields.
            result._pending = (method, payload)
            result._uncertain = pending["uncertain"]
        return result

    def _snapshot(self):
        pending = None
        if self._pending is not None:
            method, payload = self._pending
            pending = {"method": method, "request": base64.b64encode(payload).decode("ascii"),
                       "uncertain": self._uncertain}
        return {"version": 1, "session_id": self.id, "expires_unix_ms": self.expires_unix_ms,
                "next_request_number": self._next, "closed": self._closed, "pending": pending}

    def state(self):
        self._enter()
        try:
            return self._snapshot()
        finally:
            self._lock.release()

    def _enter(self):
        if not self._lock.acquire(blocking=False):
            raise SessionBusy("another call owns this session")

    def _persist(self, state):
        if self._save is not None:
            self._save(state)

    def _stamp(self, method, request):
        if method not in _REQUESTS or not isinstance(request, _REQUESTS[method]):
            raise ValueError("unsupported mutation method or request type")
        if self._closed or self._next > _MAX_NUMBER:
            raise PendingWriteError("session is closed or its request numbers are exhausted")
        owned = _REQUESTS[method]()
        owned.CopyFrom(request)
        if method == "CommitTransaction":
            if owned.transaction.session_id != self.id:
                raise ValueError("transaction belongs to another session")
            owned.request_number = self._next
        else:
            owned.retry.session_id = self.id
            owned.retry.request_number = self._next
        if owned.ByteSize() > self._client.limits.max_request_bytes:
            raise RequestTooLarge("mutation exceeds the configured request-byte budget")
        return owned.SerializeToString(deterministic=True)

    def execute(self, method, request):
        """Submit once, or retry an identical pending request; never changes its token."""
        return self._execute(method, request)

    def _execute(self, method, request, *, expected_number=None, before_send=None):
        self._enter()
        try:
            if expected_number is not None and expected_number != self._next:
                raise PendingWriteError("the original request number has already been settled; do not create a new token")
            payload = self._stamp(method, request)
            if self._pending is not None and self._pending != (method, payload):
                raise PendingWriteError("retry or reconcile the retained request before another write")
            if self._pending is None:
                self._pending = (method, payload)
                self._uncertain = False
            if before_send is not None:
                before_send(self._next)
            return self._send()
        finally:
            self._lock.release()

    def retry_pending(self):
        """Transmit the retained request once; caller controls retry count and pacing."""
        self._enter()
        try:
            if self._pending is None:
                raise PendingWriteError("session has no pending request")
            return self._send()
        finally:
            self._lock.release()

    def close(self):
        """Close explicitly; refuse to discard an unresolved mutation."""
        self._enter()
        try:
            if self._pending is not None:
                raise PendingWriteError("resolve the pending request before closing its session")
            self._closed = True
            self._persist(self._snapshot())
            response = self._client._rpc("CloseSession", wire.CloseSessionRequest(session_id=self.id))
            try:
                check_outcome(response)
            except EngineError as error:
                if error.code != wire.RESULT_NOT_FOUND or error.uncertain:
                    raise
            return response
        finally:
            self._lock.release()

    def _complete(self, advance):
        next_number = self._next + int(advance)
        completed = self._snapshot()
        completed.update(next_request_number=next_number, pending=None)
        self._persist(completed)
        self._next = next_number
        self._pending = None
        self._uncertain = False

    def put(self, key, value, *, policy, namespace=""):
        return self.execute("Put", wire.PutRequest(namespace_name=namespace, key=key, value=value, policy=policy))

    def delete(self, key, *, policy, namespace=""):
        return self.execute("Delete", wire.DeleteRequest(namespace_name=namespace, key=key, policy=policy))

    def delete_range(self, begin, end, *, policy, namespace=""):
        return self.execute("DeleteRange", wire.DeleteRangeRequest(namespace_name=namespace, begin=begin, end=end, policy=policy))

    def write(self, mutations, *, policy, namespace=""):
        return self.execute("Write", wire.WriteRequest(namespace_name=namespace, mutations=mutations, policy=policy))

    def create_namespace(self, name, *, ttl_seconds=0):
        return self.execute("CreateNamespace", wire.CreateNamespaceRequest(namespace_name=name, ttl_seconds=ttl_seconds))

    def drop_namespace(self, name, expected_id):
        return self.execute("DropNamespace", wire.DropNamespaceRequest(namespace_name=name, expected_id=expected_id))

    def begin_transaction(self, *, policy, mode, namespace="", serializable=False, lock_wait_ms=0):
        """Create private server state once; a lost begin reply is not retried."""
        from .transaction import Transaction
        self._enter()
        try:
            if self._closed or self._pending is not None:
                raise PendingWriteError("resolve the session's pending write before beginning a transaction")
            request = wire.BeginTransactionRequest(session_id=self.id, namespace_name=namespace,
                policy=policy, mode=mode, serializable=serializable, lock_wait_ms=lock_wait_ms)
            response = check_outcome(self._client._rpc("BeginTransaction", request))
            return Transaction(self, response.transaction_id, namespace, request.policy)
        finally:
            self._lock.release()

    def _send(self):
        method, payload = self._pending
        was_uncertain = self._uncertain
        self._uncertain = True
        # Persist possible submission before crossing the transport boundary.
        # Any exception after this point leaves the exact pending request owned.
        self._persist(self._snapshot())
        request = _REQUESTS[method].FromString(payload)
        response = self._client._rpc(method, request)
        try:
            check_outcome(response)
        except EngineError as error:
            if not was_uncertain and not error.uncertain:
                self._complete(advance=False)
            raise
        self._complete(advance=True)
        return response
