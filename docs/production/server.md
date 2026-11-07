# Single-node native service

`axiomd` serves an existing public-API directory database over gRPC with mutual
TLS and explicit per-namespace authorization. It exposes registered durable
retry sessions, Get, Put, Delete, DeleteRange, atomic single-namespace Write,
snapshot-consistent MultiGet, bounded streaming Scan and single-namespace
transactions, plus Health, Metrics and namespace administration RPCs. The wire contract
is `server/axiom.proto`, package `axiom.rpc.v1`; `OpenSession` reports
`server_api_version=3`. The protobuf package name is unchanged. Existing version-2
data and transaction requests keep their wire format.

This is the first single-node service implementation. Full production and
replication qualification remains open. Namespace administration passed 20
focused checks in each of Release, ASan/UBSan and TSan, including RPC restart
coverage. The Python and Go SDKs provide retained write receipts, transactions
and bounded scans; their contract and real-daemon restart checks passed. See
[`clients/README.md`](../../clients/README.md) for usage and
`continuation/ACTIVE.md` for current evidence. SCRAM/OIDC, replication, sharding
and online certificate rotation remain unimplemented.

## Build and run

The server is optional. Its current dependency stack is pinned in
`server/deps/grpc-runtime.lock.json`: Ubuntu's gRPC `1.51.1-8ubuntu1`, matching
gRPC++ headers, protobuf, system Abseil and provider libraries. The builder checks
the exact development-package and compiler versions in that lock. A different
distribution or dependency upgrade needs a new qualified lock. Server builds
require CMake 3.24+; building this gRPC source requires CMake 3.25+, Python 3.11+,
GCC 15, Make, `patch`, `dpkg-source` and the locked development packages.

An unmodified gRPC 1.51 runtime releases its initialization reference before a
Subchannel's TLS-owning members finish destruction. That permits process cleanup
to race `SSL_CTX_free`. The repository patch keeps the reference alive through
member destruction. Build the corrected C runtime in a private prefix before
configuring the server. The builder accepts the three exact source archives in
the lock; `--download` explicitly permits fetching missing archives. Their hashes
come from authenticated Ubuntu source indexes. It applies the distro patches and
then the repository lifetime patch, retaining installed public headers and the
system gRPC++/Abseil ABI. It stages only `libgrpc.so`, its pkg-config override and
a build receipt. It performs no host package installation or server tests.
The distro runtime uses optimized code without `NDEBUG`; that macro changes
internal symbols imported by its gRPC++ library. The builder preserves this ABI
and checks those imported symbols before publishing its runtime receipt.

The engine's pinned dependencies, allocator flags and benchmark settings remain
unchanged. Server compilation isolates system gRPC/Abseil headers from the
engine's vendored Abseil. Do not replace the engine's dependency version to build
gRPC. The dependency builder uses the qualified x86-64-v3 compiler profile; its
build and prefix directories must be fresh and separate.

```
python3 server/deps/build_grpc_runtime.py \
  --archive-dir /path/to/grpc-source-archives --download \
  --build-dir /path/to/grpc-build --prefix /path/to/grpc-runtime \
  --jobs "$BUILD_JOBS"
cmake -S . -B /path/to/build -DAXIOM_BUILD_SERVER=ON -DBUILD_TESTING=ON \
  -DAXIOM_GRPC_RUNTIME_ROOT=/path/to/grpc-runtime
cmake --build /path/to/build --target axiomd
/path/to/build/server/axiomd --check-config /etc/axiom/axiomd.json
/path/to/build/server/axiomd --config /etc/axiom/axiomd.json
```

Set `BUILD_JOBS` to the intended build parallelism. Omit `--download` for an
offline build with the locked archives already present. CMake links against the
selected library to require `axiom_grpc_subchannel_lifetime_v1`; there is no
boolean override for an unpatched runtime. The daemon also checks the capability
at startup. `AXIOM_BUILD_SERVER=OFF` does not require this dependency.

Installing `axiomd` also installs the corrected `libgrpc.so.29` under
`lib/axiom`, with a relative runtime search path from the daemon. Keep the locked
system gRPC++, Abseil and provider packages with that deployment. Do not override
its library search path with an unqualified runtime. The prefix's `grpc.pc` may
also be used through `PKG_CONFIG_PATH` by external build tools; the server's CMake
configuration selects the runtime through `AXIOM_GRPC_RUNTIME_ROOT` explicitly.
The build receipt records source, patch, compiler and binary identity; deployment
qualification additionally requires the lifecycle/RPC and sanitizer gates.

Use the project's existing dependency mirrors and validated build flags where
applicable. On the shared benchmark host all build/test invocations hold
`/mnt/nvme1/.axiom-benchmark.lock`. Never run builds or tests beside measurements.

Initialize databases through the embedded API using the intended recorded
configuration; the daemon has no implicit database-creation or tuning mode.
It loads `CURRENT_OPTIONS`, uses existing-only open, and fails on missing or
corrupt records or unavailable merge/filter implementations. The public facade
can persist changed *open-mode flags* (`create_if_missing=false`,
`error_if_exists=false`); memory, routing, compaction, worker, WAL and other engine
settings are loaded unchanged. Engine environment controls retain their existing
meaning: use the same validated environment, not an unreviewed tuning profile.
Custom callback-bound databases need an embedding that supplies those callbacks.
The daemon currently uses directory storage; the raw benchmark pool is not its
deployment path.

## Configuration contract

Configuration is strict JSON, version 2. Version 1 is rejected; adding session
and transaction limits requires an explicit configuration update. Every field
below is required; unknown
fields, duplicate keys, invalid types, zero capacities and out-of-range numbers
are rejected. There are no built-in deployment capacity defaults. Paths must be
absolute. Choose service limits from the deployment's workload and resource
budget; they do not change engine Options.

| Field | Meaning |
|---|---|
| `version` | Integer `2` |
| `database` | Existing public-API database directory |
| `listen` | One TCP `host:port` or `[IPv6]:port`, nonzero port |
| `tls.certificate` | PEM server certificate chain |
| `tls.private_key` | PEM private key, accessible only to the service identity |
| `tls.client_ca` | PEM trust roots for client certificates |
| `principals` | Array of identity/permission objects described below |
| `limits.max_active_calls` | Concurrent admitted RPC handlers |
| `limits.max_request_bytes` | Maximum serialized protobuf request bytes, also gRPC receive cap |
| `limits.max_response_bytes` | Unary serialized response / cumulative serialized Scan item bytes, also gRPC send cap |
| `limits.max_batch_operations` | Write mutations or MultiGet keys per request |
| `limits.max_scan_rows` | Maximum requested Scan row limit |
| `limits.max_rpc_duration_ms` | Server-side RPC transport duration cap |
| `limits.max_lock_wait_ms` | Engine point/range lock wait cap; may be zero, cannot exceed RPC duration |
| `limits.grpc_threads` | gRPC worker quota and maximum synchronous pollers |
| `limits.grpc_memory_bytes` | gRPC resource quota; not a whole-process RSS bound |
| `limits.shutdown_grace_ms` | Grace before outstanding RPC transports are cancelled |
| `sessions.max_sessions` | Maximum registered session slots across the database |
| `sessions.max_sessions_per_principal` | Per-certificate-principal registered session slots; no greater than the global cap |
| `sessions.max_lifetime_ms` | Maximum requested absolute session lifetime; retries do not extend it |
| `sessions.max_request_bytes` | Maximum canonical retry-request bytes and principal bytes; only a SHA-256 request fingerprint is retained |
| `transactions.max_transactions` | Maximum retained native transaction slots |
| `transactions.max_transactions_per_principal` | Per-principal transaction slots; no greater than the global cap |
| `transactions.max_transactions_per_session` | Per-session transaction slots; no greater than the per-principal cap |
| `transactions.max_bytes` | Per-transaction cumulative identity, namespace and operation-input byte budget |
| `transactions.max_operations` | Per-transaction operation budget, including reads and scans |
| `transactions.max_idle_ms` | Transaction inactivity lifetime, no greater than its absolute lifetime |
| `transactions.max_lifetime_ms` | Transaction absolute lifetime measured by a monotonic clock |
| `transactions.max_lock_wait_ms` | Maximum native transaction lock wait; may be zero, cannot exceed `limits.max_lock_wait_ms` |

Session and RPC byte caps are separate: the canonical encoding includes method,
normalized namespace, write policy and explicit lengths, so it need not have
the same byte count as the incoming protobuf. Session limits must also fit the
live metadata already stored in the database. Startup rejects incompatible
reduced counts, lifetime or record-size limits instead of dropping live sessions.

Each principal requires `identity` (one certificate SAN value), `admin`
(boolean), and `namespaces` (object mapping exact family names to `read` or
`read_write`). An empty RPC namespace means `default`; configure its grant as
`default`. Admin grants Health and Metrics only, never implicit data access.
The optional boolean `namespace_admin` defaults to false and separately grants
ListNamespaces, CreateNamespace and DropNamespace. Existing configurations gain
no new administration rights. Neither administration grant gives permission to
read or write a family's records; those still require an explicit name grant.
There are no wildcard grants, header-based identities, CN fallback or union of
permissions from certificates containing several SAN identities. Clients must
present exactly one SAN identity, trusted by `client_ca`, matching a configured
principal. Any configured principal may open its own session; a session grants
no namespace permissions. Unknown clients and namespaces without a grant are denied before
database lookup. A granted family name that does not exist returns the engine
NotFound status on a new operation. Retry receipt lookup precedes that family
lookup. Names beginning `__axiom_server_` are reserved, cannot appear in grants,
and remain inaccessible through user RPCs, including administrator calls.

The executable always requires and verifies client certificates. It has no
insecure network mode. The `--check-config` command validates the schema, reads
credential files and recorded options without opening the DB or binding a port;
actual credential/key matching, port binding and engine open are startup checks.
Configuration, trust roots and grants are loaded at startup; rotate by a planned
restart. There is no live revocation service. Keep private keys outside the DB
and use OS access controls for the database and configuration.

For a planned replacement, prepare the new certificate/key and client CA files,
update their paths in the configuration, stop the old daemon gracefully, and
start the replacement against the same database. Keep principal identities
unchanged to retain access to their durable sessions and receipts. Validate
the new configuration with `--check-config` before the restart. Existing clients
must trust the replacement server's issuer and present a certificate accepted by
the replacement client CA. The integration test covers replacing the server
certificate/key and client CA together, retaining data, namespace state,
transaction receipts and retry receipts, and refusing the removed client issuer.
This workflow requires a restart; SIGHUP changes only logging settings.

`tests/test_server_integration.py` constructs a complete **small correctness
fixture** configuration and temporary certificates. Its capacity values are not
production recommendations or benchmark settings.

## Outcomes, deadlines and retries

Every data write explicitly selects `DURABILITY_SYNC` or `DURABILITY_ASYNC`.
Namespace creation and deletion always use synchronous durability.
Synchronous success waits for that write's complete WAL image to become durable.
The daemon requires WAL even for asynchronous user writes because session
registration and metadata initialization must be durable. Startup rejects a
WAL-disabled database before creating server metadata and never enables WAL by
changing recorded engine options. Async success means visibility, with the
engine's existing crash-loss window; its receipt shares that same atomic WAL
record and crash-loss window.

Check both the gRPC status and protobuf `Outcome`. gRPC reports authentication,
authorization, validation, admission and transport failures. Protobuf preserves
all public engine status codes and messages, including NotFound, Busy,
Incomplete, corruption and I/O errors. A gRPC OK status alone is not success.

Open a session with a positive `lifetime_ms` within the configured maximum.
Success returns a server-issued opaque ID and `expires_unix_ms`; registration is
synced before acknowledgement. Every Put, Delete, DeleteRange and Write requires
that ID and a `request_number`, starting at 1. Transaction commits and namespace
commands use this same sequence. Serialize different writes within a session, advance after confirmed
success, and retry a lost response with exactly the same number, namespace,
operation bytes and policy. A successful replay sets `replayed=true` and does
not invoke the mutation again. `no_slowdown` remains an engine-admission policy,
not an execution deadline, and is part of request identity.

The server retains one latest receipt per session. Data mutations publish it
atomically in one cross-family batch or native transaction; namespace commands
use the durable intent protocol described below. Earlier numbers,
gaps, and reuse of a number with changed content or durability are rejected.
Replay remains recognizable after the named namespace is dropped or recreated;
it never applies an old mutation to the replacement family. Authorization is
checked again on every call, including replay. Another principal cannot use,
inspect or close the session. Concurrent calls on one session return Busy;
independent sessions can progress concurrently.

`outcome_uncertain=true` means the server cannot establish whether the write
committed with its requested durability. A cancelled, timed-out or lost
transport response may also have committed, regardless of whether a protobuf
outcome or trailing metadata arrived. Retry the identical request while its
session is live. Never substitute a fresh session or request number to resolve
an uncertain write: that can apply it again. Cancellation is not rollback.
Receipt visibility alone cannot acknowledge a SYNC retry; it first passes a
native WAL barrier. A sticky WAL error remains an error until database reopen.
An indeterminate write without a readable receipt also requires recovery rather
than blind reapplication.

Session expiry uses persisted absolute wall-clock time and is not extended by
activity or restart. Keep host clocks synchronized. Unknown, expired and closed
IDs are never implicitly recreated. Expired slots are durably deleted during
startup and admission cleanup. `CloseSession` durably removes its metadata;
after close or expiry there is no receipt guarantee for that ID. Keep sessions
live until all outcomes are reconciled. A request admitted before expiry may
finish after it because native execution cannot be forcibly interrupted.

## Namespace administration

These namespaces are column families inside the served database. They share
that database's engine and TRLMap. Independent database instances, including
multiple embedded instances in one process, each own their own TRLMap and
routing state. The current daemon serves one database per process.

`ListNamespaces` requires a positive `limit` no greater than `max_scan_rows`.
It returns live names and their non-recycled numeric IDs, including `default`
with ID zero and excluding private server metadata. A response stays within
`max_response_bytes`; if more entries remain, pass its optional `next_after_id`
as the next request's `after_id`. Each page reads one catalog snapshot; changes
between pages can appear in later pages. There is no retained cross-page
snapshot. The native catalog is materialized before pagination, so response
limits are not a hard catalog-memory bound.

`CreateNamespace` takes a nonempty name, `ttl_seconds` (zero disables TTL), and
a retry token. Empty names, `default`, names containing NUL, and names beginning
`__axiom_server_` cannot be created. It uses the engine's default merge/filter
settings. A new request for an existing name fails; replay of the same accepted
request succeeds without recreating a family that was later dropped.

`DropNamespace` takes the name, its `expected_id` from listing, and a retry
token. The ID must be nonzero and match the live family. A stale ID fails without
dropping a replacement family that has the same name. Retry preserves the
original successful outcome after recreation. Both commands return the normal
write outcome and `replayed` flag and consume one session request number only
on success. Use listing to obtain the current identity after a create.

The server allows one namespace command at a time per database; a competing
command returns Busy. It synchronously records a bounded intent in its owned
session family, applies the exact-ID catalog change with its durability barrier,
then atomically publishes the receipt and removes the intent in a synchronous
WAL batch. Independent sessions can continue ordinary data operations. Catalog
operations retain the engine's existing administrative locking and drop rules.

Startup resolves a pending intent before pruning expired sessions or admitting
requests. Thus a command durably admitted before expiry can finish during
recovery even if its session has since expired. A failed command after durable
intent reports an uncertain outcome and requires reopen; it cannot be discarded
by closing or expiring its session. Further namespace commands are refused
until recovery, Health reports Incomplete, and the
`axiom_server_namespace_recovery_required` metric is one. Other data work remains
subject to normal engine readiness. Restore checkpoints with the private
metadata intact; recovery also finishes an intent captured in a checkpoint.

Namespace administration is implemented in the staged continuation; its
focused durability, concurrency, configuration and real-RPC qualification is
pending. See the active production checkpoint for acceptance evidence.

## Transactions

`BeginTransaction` binds a native transaction to one authenticated principal,
live session and namespace. Choose optimistic or pessimistic mode, an explicit
write policy, optional serializable validation and a lock wait within server
limits. TransactionGet supports ordinary or for-update reads. TransactionWrite
supports Put, Delete, Insert and Merge; TransactionScan supports bounded forward
and reverse scans over the native snapshot and staged writes. There is no
network transaction DeleteRange or cross-namespace transaction.

Staged writes are private. Each TransactionWrite has its own `operation_number`,
starting at 1, independent of the parent session's commit sequence. Only the
latest identical staged operation can replay. Advance when the response says
`operation_recorded=true`, including a recorded failure; retry a lost response
with the same operation number and bytes. Replay does not stage a second Merge
or consume another operation budget. These staging receipts and native private
state are ephemeral and vanish on restart.

CommitTransaction uses the next parent-session request number and the same
durability/no-slowdown policy as BeginTransaction. The commit appends its durable
session receipt inside the same native transaction as the user's mutations.
Once native commit is attempted the transaction ends, including on conflict or
error. A later identical CommitTransaction can replay the session receipt
before looking up the now-absent transaction, including after restart. If no
commit receipt exists and the transaction has ended, the private program cannot
be resumed. AbortTransaction discards private state; it cannot undo a published
commit.

Counts, cumulative input bytes, operation counts, idle time and absolute lifetime
bound retained transaction work. Same-transaction concurrency returns Busy.
Expiry and parent-session closure release idle native locks and snapshots;
active calls observe retirement at their next boundary. Shutdown stops
admission and retires transactions before database close. A native lock wait
uses the bounded policy selected at Begin; later cancellation or expiry does
not interrupt that call. These logical budgets do not bound allocations made
while reading an existing value or evaluating a merge operator.

## Transport and resource limits

RPC timers cancel stalled transport writes, and handlers check deadlines at
operation boundaries and between scan records. An in-flight native operation
cannot be forcibly interrupted. Neither the RPC cap nor shutdown grace is a
hard bound on engine execution or process termination.

A Scan has half-open bounds `[begin,end)`, an explicit positive row limit and
one snapshot for its stream. It completes only with an OK terminal summary and
gRPC OK. A cancelled or exhausted stream can contain partial records without a
summary and must be treated as incomplete. A later Scan uses a new snapshot;
there is no cross-request cursor for ordinary Scan. TransactionScan retains the
transaction's native snapshot but creates no cursor spanning RPCs.
`limit_reached` means the requested row cap was reached, not proof that another
row exists.

Admission and protobuf caps bound service work and output. The native read API
can allocate an existing stored value before the service checks its wire size;
MultiGet can materialize its selected values. These limits are not a hard heap
or RSS bound. Metrics collection walks existing routing structures and should
be polled periodically, not per operation. Its Prometheus text reports routing
capacity separately from RSS, cumulative device service time separately from
request latency, and storage-pool metrics separately from DB-owned metrics.
The current public directory facade does not expose counters from an externally
mounted pool; collection leaves these absent rather than manufacturing zeros.

An optional `metrics_http` object enables `GET /metrics` over HTTPS. It uses the
daemon's certificate/key/client CA and accepts only a trusted certificate with
exactly one SAN matching a configured administrator. Omitting the object keeps
the listener disabled. All enabled endpoint limits are required; for example,
the small integration fixture uses:

```json
"metrics_http": {
  "listen": "127.0.0.1:9443",
  "worker_threads": 2,
  "max_connections": 4,
  "max_header_bytes": 4096,
  "max_response_bytes": 65536,
  "request_duration_ms": 1000
}
```

These are test capacities, not deployment defaults. The listener requires a
numeric IPv4 address or bracketed IPv6 address and a nonzero port. The connection
cap includes queued handshakes; the deadline includes queue, TLS and request
time. Workers and header/response body bytes are bounded explicitly. Each
connection serves one bodyless request, rejects ambiguous framing and closes.
Native statistics collection finishes at its own boundary; a network deadline
does not interrupt a routing walk. Collection failure returns HTTP 503.
Both exporters include existing engine metrics and fixed server admission,
session and transaction counts. Fixed per-command histograms report gRPC handler
duration, including authorization, admission and stream backpressure. Separate
counters report non-OK transport status and delivered non-OK engine outcomes
(including NotFound). Histogram buckets and counts use the same sample; other
counters are sampled independently. These are server handling measurements,
not native per-Get instrumentation or a complete background-error assessment.

## Lifecycle and operations

The daemon's shared engine/service logger emits JSON lines with timestamp,
level and component. The default is INFO to stderr. An optional `logging`
object selects a level and a slow-operation threshold; file output additionally
requires an absolute path outside the database directory and explicit retention:

```json
"logging": {
  "sink": "file",
  "level": "INFO",
  "path": "/var/log/axiom/server.jsonl",
  "max_file_bytes": 16777216,
  "max_files": 4,
  "slow_operation_ms": 100
}
```

These are example operator choices, not engine settings. Create the parent
directory with suitable ownership first. For `sink: "stderr"`, omit `path`,
`max_file_bytes` and `max_files`. Levels are ERROR, WARN, INFO, DEBUG and TRACE.
`slow_operation_ms: null` disables slow records; zero records every completed
request. Omitting the whole object uses default stderr without slow records.
Slow records contain the command, handler duration and transport/engine outcome
flags; they do not copy request keys, values or authentication material.
They include failed authorization/admission and stream backpressure. Their time
ends before writing the diagnostic itself; a slow sink can delay handler return.

File records rotate at the explicit byte limit; an oversized record is rejected
intact. The active file plus numbered rotations never exceed `max_files`.
A separate `.lock` file protects sink ownership. Writes/rotation are not a
transactional audit trail; graceful shutdown flushes the sink. Diagnostic failures
do not change a mutation's outcome and are counted by
`axiom_server_logger_errors_total`; engine emissions also contribute to the
database's `axiom_logger_errors_total`. `--check-config` validates the schema
and path placement without creating a log file or acquiring its ownership lock.

To change verbosity or the slow-operation threshold while the daemon runs,
replace its JSON configuration file atomically, then send `SIGHUP` to that
daemon process. Only `logging.level` and `logging.slow_operation_ms` can change
this way. The complete candidate file must still validate; changing any other
configuration, including the log sink, path or retention, requires a restart.
Rejected updates emit `logging_reload_rejected` and preserve the active settings.
Accepted updates emit `logging_reloaded` when the new level permits INFO records.
Requests already in flight may finish under the previous logging settings.
Reload retains the existing sink and its ownership lock; it does not recreate a
sink after a write failure or change persisted database options.

Embedded default diagnostics retain the existing INFO message bytes for frozen
benchmark parsers. The daemon's explicit JSON adapter does not alter embedded
benchmark configuration or write any logs through the raw storage backend.

Startup takes an advisory lock on the database directory before opening it. A
second `axiomd` using that directory fails. This lock does not retrofit locking
into embedded clients: never open a served directory concurrently through the
C/C++ API or administrative tools. Stop the daemon for offline administration.

First startup creates immutable `SERVER_IDENTITY` database metadata bound to
the existing `IDENTITY` and a random owner. It syncs that initialization intent
before creating `__axiom_server_sessions_v1`, then syncs its ownership marker.
Restart can resume interrupted initialization for that exact identity. An
existing private family without its ownership file, a nonempty unmarked family,
a mismatched marker, or a corrupt/foreign sidecar causes startup to fail; none
is silently adopted or overwritten. Do not remove or edit this metadata.

Checkpoint and backup inventories include `SERVER_IDENTITY` with `IDENTITY`;
restores preserve both and the private session family so live receipts remain
valid. Treat these as database files. Logs, reports and certificates belong
elsewhere. The daemon owns initialization under its exclusive directory lock;
parallel embedded access or bootstrap is unsupported.

SIGTERM/SIGINT stop admission, publish DB shutdown intent to wake refused
storage I/O, drain/cancel gRPC and HTTPS transports, wait for handlers and
metrics collectors, then close the DB.
Close failure is reported and exits nonzero. Grace expiry
never destroys a database still in use by a handler. Process lifecycle events
are JSON lines on stderr; existing engine diagnostics also use stderr. Collect
logs outside database storage (for example via the service manager journal).
Do not put logs, binaries or reports on the raw database NVMe device.

Build all test targets before the full local release gate:

```
cmake --build /path/to/build
ctest --test-dir /path/to/build --output-on-failure -j8 \
  -E '^(database_nowal_rotation|fuzzer|zstreamtest)$'
```

Never execute `database_nowal_rotation`. For the new interface checks only,
select the relevant C API, statistics, server configuration/integration,
session, transaction, SyncWAL, metadata-checkpoint and database-close tests.
The existing `ci/run_suite.py` accepts `--cmake-arg=-DAXIOM_BUILD_SERVER=ON`
when the host has the extra dependencies. GitHub registration is not required.

The previously completed foundation verification covers real TLS clients, namespace restrictions, binary data,
atomic batches, scans and limits, graceful SIGTERM/SIGINT, competing-daemon
rejection, acknowledged synchronous write recovery after SIGKILL, and preserved
engine settings. See `20261104-server-foundation/ACTIVE.md` for actual validation
results. New session and transaction coverage includes bounded ownership and
expiry, concurrent admission, atomic receipt publication, lost-response replay,
restart/bootstrap fault boundaries and failed SYNC replay. The isolated session
gate and four C API tests passed together on 2026-11-04 (5/5, 4.23 seconds), with
evidence in `/mnt/nvme1/axiom-production-continuation-20261104/sessions-c-api-tests.log`.
The transaction/config/network gate passed 3/3, followed by 12/12 ASan/UBSan
and 10/10 native TSan checks on the frozen component source. Evidence is in
`/mnt/nvme1/axiom-production-continuation-20261104/qualification-sessions.json`.
Those checks precede the new HTTPS/logger/compatibility/ingest changes. Full
crash/power-loss, upgrade, soak and deployment qualification remain separate.
