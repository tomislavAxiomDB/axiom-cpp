"""Streaming records with explicit, verified completion."""
from .errors import IncompleteScan, check_outcome


class Scan:
    def __init__(self, stream, *, limit, max_response_bytes, on_close=None):
        self._stream = stream
        self._limit = limit
        self._budget = max_response_bytes
        self._bytes = 0
        self._rows = 0
        self._summary = None
        self._complete = False
        self._cancelled = False
        self._on_close = on_close

    def _release(self):
        callback, self._on_close = self._on_close, None
        if callback is not None:
            callback()

    @property
    def complete(self):
        return self._complete

    @property
    def summary(self):
        if not self._complete:
            raise IncompleteScan("scan has not completed with a successful terminal status")
        result = type(self._summary)()
        result.CopyFrom(self._summary)
        return result

    def __iter__(self):
        return self

    def __next__(self):
        if self._complete:
            raise StopIteration
        if self._cancelled:
            raise IncompleteScan("scan was cancelled before completion")
        try:
            while True:
                try:
                    item = next(self._stream)
                except StopIteration:
                    if self._summary is None:
                        raise IncompleteScan("scan ended without a terminal summary") from None
                    self._complete = True
                    self._release()
                    raise
                self._bytes += item.ByteSize()
                if self._bytes > self._budget:
                    raise IncompleteScan("scan exceeds the cumulative client response-byte budget")
                if self._summary is not None:
                    raise IncompleteScan("scan returned data after its terminal summary")
                kind = item.WhichOneof("item")
                if kind == "record":
                    self._rows += 1
                    if self._rows > self._limit:
                        raise IncompleteScan("scan exceeded its requested row limit")
                    return item.record
                if kind != "summary":
                    raise IncompleteScan("scan item omitted its record or summary")
                check_outcome(item.summary)
                if item.summary.rows != self._rows:
                    raise IncompleteScan("terminal row count differs from delivered rows")
                self._summary = item.summary
                # Consume the transport terminator before declaring success.
        except StopIteration:
            raise
        except BaseException:
            self.close()
            raise

    def close(self):
        if not self._complete and not self._cancelled:
            self._cancelled = True
            try:
                self._stream.cancel()
            finally:
                self._release()

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.close()
