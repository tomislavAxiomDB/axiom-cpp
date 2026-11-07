"""Explicit client limits, independent of recorded database configuration."""
from dataclasses import dataclass
import math


@dataclass(frozen=True)
class ClientLimits:
    timeout_seconds: float
    max_request_bytes: int
    max_response_bytes: int

    def __post_init__(self):
        if not math.isfinite(self.timeout_seconds) or self.timeout_seconds <= 0:
            raise ValueError("timeout_seconds must be finite and positive")
        for name in ("max_request_bytes", "max_response_bytes"):
            value = getattr(self, name)
            if isinstance(value, bool) or not isinstance(value, int) or not 0 < value <= (1 << 31) - 1:
                raise ValueError(f"{name} must be a positive gRPC signed-32-bit byte limit")
