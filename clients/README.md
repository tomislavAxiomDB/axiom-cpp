# Native Axiom SDKs

The Python and Go clients use the single-node API in `server/axiom.proto`.
Both require API version 3, explicit call deadlines and byte budgets. Both
preserve native engine result codes separately from transport failures.
Connections use the deployment's CA and client certificate. The clients do not
change database configuration or select another database after a failure.

## Install and connect

Install the Python package with `python -m pip install ./clients/python`, or use
the built `axiom_native_client` wheel. Python 3.10 or newer is required.

```python
from axiom_client import Client, ClientLimits, protocol as wire

limits = ClientLimits(timeout_seconds=settings.rpc_timeout,
                     max_request_bytes=settings.request_bytes,
                     max_response_bytes=settings.response_bytes)
client = Client.connect(settings.address, root_certificates=ca_pem,
                        certificate_chain=client_cert_pem, private_key=client_key_pem,
                        limits=limits)
session = client.open_session(settings.session_lifetime_ms, save_state=save_receipt)
policy = wire.WritePolicy(durability=wire.DURABILITY_SYNC)
session.put(b"key\x00", b"value\xff", policy=policy)
value = client.get(b"key\x00").value
```

`save_receipt` is an application callback that durably stores the supplied JSON
compatible state before returning. Without it, the client retains receipts in
memory; `session.state()` can explicitly export them. Close the client channel
when finished. Close a session explicitly when its retained request is resolved.

The Go module is `github.com/Virtue-innovations/axiom-cpp/clients/go`; its generated
types are in `protocol`. The source module can be used through a local `replace`
directive before a version is published. Go 1.26 or newer is required.

```go
client, err := axiom.Dial(address, caPEM, clientCertPEM, clientKeyPEM, limits)
// Check err after each call; defer client.Close() after successful Dial.
session, err := client.OpenSession(ctx, lifetimeMS, saveReceipt)
result, err := session.Execute(ctx, &protocol.PutRequest{
    Key: []byte("key\x00"), Value: []byte("value\xff"),
    Policy: &protocol.WritePolicy{Durability: protocol.Durability_DURABILITY_SYNC},
})
```

`axiom.Limits` requires `Timeout`, `MaxRequestBytes` and `MaxResponseBytes`.
The call deadline is bounded by both the supplied context and `Timeout`.
`SaveState` receives an owned `SessionState` and returns an error if persistence
fails. `Session.State` and `Client.RestoreSession` support explicit persistence.
`Client.New` accepts an application-owned gRPC connection; the caller configures
and closes that connection.

## Writes, retries and transactions

Each session has one ordered write sequence. Put, Delete, DeleteRange, Write,
CreateNamespace, DropNamespace and transaction Commit share that sequence.
Durability is explicit for data writes: SYNC waits for WAL durability; ASYNC
acknowledges visibility and can lose unsynced changes after a crash. Namespace
changes acknowledge synchronous durability.

After a transport failure, lost reply or uncertain engine result, retain the
same session and request. `retry_pending()` in Python and `RetryPending(ctx)` in
Go transmit the retained request once with the original token. The application
controls retry count, deadline and pacing. A different write is refused while
that request is unresolved. A later rejection does not erase an earlier
uncertain outcome. Never resolve uncertainty by opening another session or
restoring an older receipt snapshot.

Persisted session state includes the original request. Restore it into exactly
one logical writer. An expired session with an unresolved result requires
application reconciliation; the client does not silently replace it. A save
callback runs under session ownership and must not call back into that session.
Concurrent calls on the same session fail immediately; separate sessions can
progress independently through the same client.

BeginTransaction creates ephemeral server staging state. Use its Get, Write
and Scan operations, then Commit or Abort. Python uses
`session.begin_transaction(policy=..., mode=...)`; Go uses
`session.BeginTransaction(ctx, request)`. Staging receipts have their own
sequence, including recorded failures. A lost Begin reply is not automatically
repeated; unreachable private staging expires on the server.

Commit freezes the transaction and uses the parent session's durable receipt.
Retry the same Commit or restore and retry the pending session receipt after
restart. Abort cannot resolve a started commit. Uncommitted private staging is
discarded on server restart. Automatic transaction restarts, replica discovery
and failover are not implemented in these single-node clients.

## Reads, scans and administration

Get returns the native value and sequence on success. MultiGet preserves input
order and duplicates; inspect every entry's outcome, including NOT_FOUND.
The returned entries share one server snapshot.

Python scans are context managers and iterators:

```python
with client.scan(limit=row_limit, begin=begin_key, end=end_key) as scan:
    for record in scan:
        consume(record.key, record.value)
    assert scan.complete
    summary = scan.summary
```

In Go, defer `scan.Close()`, loop over `scan.Next()`, consume `scan.Record()`,
then check `scan.Err()` and `scan.Complete()`. Scan objects have one owner;
cancel the supplied context to interrupt a blocked Go scan from another
goroutine. A transaction scan owns that transaction until completed or closed.

Scans require a matching terminal summary and successful transport completion.
Records received before a stream failure are partial results. The response
budget is cumulative across the stream, and the row limit is explicit. Absent
bounds are unbounded; present empty bounds represent the empty key. New scans
create new snapshots, so separate requests are not a resumable snapshot.

Namespace administration requires the server's `namespace_admin` grant. List
uses bounded pages and optional `next_after_id`. Separate pages can observe
catalog changes. Drop requires the observed namespace ID as well as its name;
retries keep that ID so a recreated namespace is preserved. Creating a namespace
does not grant data access to it.

## Verification

Python contract tests run with `python -m unittest discover -s clients/python/tests`.
Go contract and race tests run from `clients/go` with `go test -race ./...`.
The Go daemon test is skipped unless its fixture environment is supplied.
Real-daemon tests use the existing native test initializer and small directory
fixtures, separate from representative raw-device benchmarks:

```sh
python clients/python/tests/integration.py --daemon "$AXIOMD" \
  --initializer "$TEST_SERVER" --root "$FRESH_PYTHON_FIXTURE"
cd clients/go
go test -c -race -o "$GO_TEST_BINARY" .
cd ../..
python clients/tests/go_integration.py --daemon "$AXIOMD" \
  --initializer "$TEST_SERVER" --test-binary "$GO_TEST_BINARY" \
  --root "$FRESH_GO_FIXTURE"
```

Fixture roots must be new paths on the artifact filesystem. The scripts retain
logs and check that daemon restart preserves recorded engine options and data
identity. Their crash cases verify process restart and durable retry behavior;
they do not establish host power-loss or replication guarantees.

## Shell

Installing the Python package also installs `axiomsh`. It reads one JSON object
per line from stdin or `--file`; a terminal gets an interactive prompt on stderr.
Results are JSON lines on stdout. Supply the connection credentials and explicit
limits with `--target`, `--ca`, `--cert`, `--key`, `--timeout-seconds`,
`--max-request-bytes`, `--max-response-bytes` and `--max-command-bytes`.
Use the deployment's call and message limits. `axiomsh --help` lists the flags.

Writes also require `--session-state /path/to/receipt.json`. Its parent directory
must already exist. When the file is new, supply `--session-lifetime-ms`; later
invocations restore that session. The shell exclusively locks the receipt file,
binds it to the target address, and syncs replacements before submitting a write
or reporting its completed state. Keep the receipt on application storage,
outside the database device. Closing the shell leaves the session available for
the next invocation. `session-close` closes it explicitly; subsequent writes
require an explicitly chosen new receipt file.

```json
{"op":"put","key":"hello","value":"world","durability":"sync"}
{"op":"get","key":"hello"}
{"op":"scan","begin":"h","end":"i","limit":10}
{"op":"begin","mode":"optimistic","durability":"sync"}
{"op":"tx-write","kind":"put","key":"hello","value":"updated"}
{"op":"commit"}
```

Input keys and values may be UTF-8 text or an object such as
`{"base64":"AP8="}`. Output protobuf byte fields are base64 strings; 64-bit
integers follow protobuf JSON's string representation. The example's row limit
is an application choice, bounded by the configured server limit.

| Commands | Required fields besides `op` |
| --- | --- |
| `get`, `multi-get` | `key`, or `keys` array |
| `put`, `delete`, `delete-range` | `key`/`value`, `key`, or `begin`/`end`; plus `durability` |
| `batch` | `mutations` array of put/delete/delete-range commands, `durability` |
| `scan`, `tx-scan` | `limit`; optional `begin`, `end`, `reverse` |
| `begin` | `mode` optimistic/pessimistic, `durability` |
| `tx-get`, `tx-write` | `key`; writes also require `kind` and a value except for delete |
| `commit`, `abort`, `tx-retry` | none |
| `namespaces` | `limit`; optional `after_id` |
| `create-namespace`, `drop-namespace` | `name`; drop also requires `expected_id` |
| `retry`, `session-state`, `session-close`, `health`, `metrics` | none |

Ordinary data commands and `begin` accept an optional `namespace`. Data writes
accept `no_slowdown`; `begin` also accepts `serializable` and `lock_wait_ms`.
Create accepts optional `ttl_seconds`. Transactions remain inside one shell
process, except their pending commit receipt can be restored and resolved with
`retry`. Exiting does not commit or reopen private transaction state.

A script stops at its first error and exits nonzero. `--continue-on-error`
explicitly continues reading while preserving the nonzero result. Interactive
errors leave the prompt available. No command automatically retries a write.
After an uncertain result, issue `retry` to resolve the retained request.
Scans emit `record` events followed by a successful completion result; preceding
records remain partial if a later error occurs.
