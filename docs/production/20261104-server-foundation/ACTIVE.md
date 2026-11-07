# Delivered: engine operability and single-node service foundation

Authorized 2026-11-04: continue the production plan without waiting for GitHub CI.
The completed benchmark repair remains a separate completed task. Graph and the
index-heavy relational comparison remain deferred. No engine/benchmark tuning
or raw-device run is part of this implementation.

Current deliverable: a coherent authenticated single-node KV service, preserving
recorded database options, exact engine statuses and uncertain-write semantics;
a binary-safe C ABI; stable cold statistics with Prometheus exposition; local
contract, recovery, ownership, security and shutdown validation. Server resource
limits must be explicit configuration, separate from engine options. Test-only
small directory databases are correctness fixtures, never benchmark profiles.

Invariants: deny unauthenticated/unauthorized calls; bound admitted requests and
wire sizes; require explicit durability; never imply cancellation rolls a write
back; stop and join service handlers before closing DB; retain C child handles
safely across close; do not mix system gRPC Abseil headers with engine Abseil.

Active ownership: root integrates daemon/config/security/build/tests;
server_contract implements protobuf handlers; c_api implements C ABI and tests;
engine_operability implements statistics and tests. All builds/tests serialized
by /mnt/nvme1/.axiom-benchmark.lock. Artifacts reside on /mnt/nvme1, never raw NVMe.

Acceptance: pure-C consumer and metrics tests; real authenticated gRPC calls,
namespace denial, malformed/overlimit requests, binary data/batches/scans,
synchronous-write reopen, lifecycle shutdown; relevant existing regressions;
sanitizer checks of new ownership/concurrency paths. Record actual outcomes here.

Still separate from this deliverable and not declared complete: full production
qualification (fuzz/crash/upgrade/24h soak), ingest concurrency, deployment kernel
matrix, transaction sessions and persistent retry deduplication, SCRAM/OIDC,
client SDKs/packaging and wider server API, replication/sharding/cloud operations.
GitHub runner registration is not required for local work.

State: VERIFIED for this deliverable. The larger production plan remains OPEN.
No production daemon or benchmark is running. All daemons used by integration
are temporary correctness fixtures and are stopped/removed by their owner.

Initial build passed. Initial tests exposed two mistaken fixture expectations:
no_slowdown may legitimately return Busy, and the public directory facade does
not expose an external Mount's pool counters. Both tests now preserve those
contracts. A stalled-stream fixture was split into individual setup writes to
respect the existing one-generation atomic batch limit; it now checks server
slot release before draining client-buffered messages and reading final status.
Final focused C API, statistics, config, refused-I/O close and server integration
checks passed. The integration completed in 2.77 seconds including mTLS/RBAC,
request/response limits, admission, unread-stream cancellation, shutdown, sync
restart, and sync SIGKILL recovery. This is correctness evidence, not performance.

Review found a real shutdown dependency: a native call retrying refused I/O
needs terminal intent before the service can join it. New DB::BeginShutdown()
publishes the same two rejection/wakeup operations previously private to Close;
it does not retire resources. Daemon order is stop admission, BeginShutdown,
gRPC shutdown/wait, then DB::Close. The deterministic split-close regression
proves refused Flush and a pressure-blocked Put finish before Close begins.

Build/test records and source fingerprints:
/mnt/nvme1/axiom-server-20261104/. The release, ASan/UBSan and native TSan gates
are serialized. System gRPC is not TSan-instrumented; do not claim a network
TSan gate from the native C API/statistics/shutdown checks. No engine hot-path
instrumentation, allocator, memory budget, workers or compaction tuning changed.

Release gate PASSED: 293/293 tests, zero failures, 195.69 seconds.
The source fingerprint did not change during the gate. Logs/status/JUnit:
/mnt/nvme1/axiom-server-20261104/release-qualification/.
ASan/UBSan gate PASSED: 5/5 interface/lifecycle checks, zero reports, 10.71
seconds. Evidence: /mnt/nvme1/axiom-server-20261104/asan-qualification/.
Native TSan gate PASSED: 3/3 C API/statistics/shutdown checks, zero reports,
7.76 seconds, with the existing repository suppressions. Evidence:
/mnt/nvme1/axiom-server-20261104/tsan-qualification/.
All three gates verified unchanged source fingerprints. Final machine-readable
results, executable/archive hashes and scope limits:
/mnt/nvme1/axiom-server-20261104/final-verification.json.
Dependency isolation evidence: dependency-isolation.json alongside that file.

The implementation and local acceptance criteria for this deliverable are met.
No production deployment, commit/push, new raw-device run, or GitHub registration
was performed. The raw device remains unused and root:disk 0660. Original repair
changes are preserved. Larger production acceptance remains unfinished as listed
above; these results do not claim a completed production platform.
