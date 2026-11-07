"""Native engine outcomes stay distinct from gRPC transport failures."""


class AxiomError(Exception):
    """Base class for client contract and native engine errors."""


class EngineError(AxiomError):
    def __init__(self, outcome):
        self.code = int(outcome.code)
        self.uncertain = bool(outcome.outcome_uncertain)
        super().__init__(outcome.message or f"Axiom result {self.code}")


class ProtocolError(AxiomError):
    """A response does not establish a valid protocol outcome."""


class PendingWriteError(AxiomError):
    """The session has an unresolved request; retry its retained bytes."""


class SessionBusy(AxiomError):
    """Another caller owns this session's current request."""


class RequestTooLarge(AxiomError):
    """The serialized request exceeds the explicit client byte budget."""


class IncompleteScan(ProtocolError):
    """The scan did not finish with a matching summary and successful transport."""


def check_outcome(response):
    if not response.HasField("outcome"):
        raise ProtocolError("response omitted its outcome")
    if response.outcome.code:
        raise EngineError(response.outcome)
    if response.outcome.outcome_uncertain:
        raise ProtocolError("success response carries an uncertain outcome")
    return response
