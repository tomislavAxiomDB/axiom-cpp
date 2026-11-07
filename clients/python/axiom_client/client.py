"""Single-node native client; deadlines and byte budgets are explicit."""
import grpc

from ._generated import axiom_pb2 as wire, axiom_pb2_grpc
from .config import ClientLimits
from .errors import ProtocolError, RequestTooLarge, check_outcome
from .scan import Scan
from .session import Session


class Client:
    def __init__(self, channel, limits: ClientLimits):
        self.limits = limits
        self._channel = channel
        self._stub = axiom_pb2_grpc.AxiomStub(channel)

    @classmethod
    def connect(cls, target, *, root_certificates, certificate_chain, private_key, limits):
        if not all(isinstance(value, bytes) and value for value in (root_certificates, certificate_chain, private_key)):
            raise ValueError("root certificates, client certificate chain and private key must be nonempty PEM bytes")
        credentials = grpc.ssl_channel_credentials(root_certificates=root_certificates,
            private_key=private_key, certificate_chain=certificate_chain)
        channel = grpc.secure_channel(target, credentials, options=(
            ("grpc.max_send_message_length", limits.max_request_bytes),
            ("grpc.max_receive_message_length", limits.max_response_bytes)))
        return cls(channel, limits)

    def close(self):
        """Close the channel. Registered session lifetimes are server-owned."""
        self._channel.close()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()

    def _request(self, request):
        if request.ByteSize() > self.limits.max_request_bytes:
            raise RequestTooLarge("request exceeds the configured client byte budget")

    def _rpc(self, method, request):
        self._request(request)
        response = getattr(self._stub, method)(request, timeout=self.limits.timeout_seconds)
        if response.ByteSize() > self.limits.max_response_bytes:
            raise ProtocolError("response exceeds the configured client byte budget")
        return response

    def open_session(self, lifetime_ms, *, save_state=None):
        response = check_outcome(self._rpc("OpenSession", wire.OpenSessionRequest(lifetime_ms=lifetime_ms)))
        if response.server_api_version < 3:
            raise ProtocolError("this client requires server API version 3 or newer")
        session = Session(self, response.session_id, response.expires_unix_ms, save_state=save_state)
        session._persist(session.state())
        return session

    def restore_session(self, state, *, save_state=None):
        return Session.from_state(self, state, save_state=save_state)

    def get(self, key, *, namespace=""):
        return check_outcome(self._rpc("Get", wire.GetRequest(namespace_name=namespace, key=key)))

    def multi_get(self, keys, *, namespace=""):
        request = wire.MultiGetRequest(namespace_name=namespace, keys=keys)
        response = check_outcome(self._rpc("MultiGet", request))
        if len(response.results) != len(request.keys):
            raise ProtocolError("MultiGet returned a different result count")
        for result in response.results:
            if not result.HasField("outcome"):
                raise ProtocolError("MultiGet result omitted its outcome")
        return response.results

    def _scan(self, method, request, *, on_close=None):
        self._request(request)
        if not request.limit:
            raise ValueError("scan limit must be positive")
        stream = getattr(self._stub, method)(request, timeout=self.limits.timeout_seconds)
        return Scan(stream, limit=request.limit, max_response_bytes=self.limits.max_response_bytes, on_close=on_close)

    def scan(self, *, limit, namespace="", begin=None, end=None, reverse=False):
        request = wire.ScanRequest(namespace_name=namespace, limit=limit, reverse=reverse)
        if begin is not None:
            request.begin = begin
        if end is not None:
            request.end = end
        return self._scan("Scan", request)

    def list_namespaces(self, *, limit, after_id=None):
        request = wire.ListNamespacesRequest(limit=limit)
        if after_id is not None:
            request.after_id = after_id
        return check_outcome(self._rpc("ListNamespaces", request))

    def health(self):
        return check_outcome(self._rpc("Health", wire.HealthRequest()))

    def metrics(self):
        return check_outcome(self._rpc("Metrics", wire.MetricsRequest()))
