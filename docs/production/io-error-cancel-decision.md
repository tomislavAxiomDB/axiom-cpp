# Storage-error shutdown decision

UPDATE 2026-10-08T04:55Z: user requested committing the current tested
implementation and continuing principled latency investigation. This authorizes
the current Close behavior with its reported discarded-output cost; it does not
establish a net performance win. Candidate013003 remains native/recovery PASS,
and the slower warmup/load, repeated compaction work and tail gaps remain open.
No benchmark is running, no configuration changed, and no control rerun is
planned. Next use the retained mixed CPU/wait attribution to identify repeated
work or avoidable dependencies in the common read-I/O path, qualify the specific
fix, then measure a representative candidate including maintenance and lifecycle.
The parent M3-M8 objective remains unfinished. Earlier entries are historical.

Status: M7 implementation in progress, 2026-10-08T00:52Z. The sustained mixed comparison completed PASS at
2026-10-07T21:27:38Z; its exact-owner pacing correction is separately verified.
No storage-error cancellation implementation is included in that correction.

The subsequent latency candidate224243 completed PASS separately at23:29:55Z;
its performance evidence predates the draft error-close changes below.

## Current implementation and discriminating gates

Per-database retry ownership now travels through positional write requests,
sequential writers, flush-sort batches, merge partitions and route batches.
Only explicit terminal close interrupts an environmental retry. It preserves
the first error, drains all submitted buffers and permits, joins borrowed
workers, retires unusable routing before returning its retained workspace,
and reports the original storage error. Ordinary transient retry behavior and
all production resource settings remain unchanged.

`axiom-io-close-retention.20261008.r4n1ez37` PASS00:14:30Z covers actual/dev/full
ENOSPC in both async writer modes, another independent owner, a persistent
background flush refusal, sticky failed Close, surviving-iterator shutdown,
every accepted unpublished WAL record retained byte-for-byte, and the
independent database's full reopen model. Earlierc910d62_/fsbsrmwh failures
exposed iterator reuse after close and the already documented absence of WAL
entry replay; neither is accepted recovery evidence.

WAL replay remains deferred M0-M2, as production_readiness_plan.md section2.2
states. Startup now refuses uncovered nonempty retained WALs before recovery
cleanup or new WAL creation, including when opening WAL-off. Successful forced
flushes persist an exclusive coverage proof; see the correction below. It does not claim automatic
recovery of unpublished records. The WAL rotation/retention hazard and general
WAL I/O error handling remain deferred; this change does not implement them.

The first fragment fixture m5omwyjr did not inject: streaming rewrites keep
full durable source files until final commit. Subsequent small fixture failures
resolved publication-hook placement, startup-maintenance ownership and manual
error propagation; none is accepted performance evidence. Complete gate
`axiom-io-close-complete.20261008.w331yb4k` PASS00:32:19Z,9/9 covers both streaming
publication failures and a durable-fragment failure, each with a full2,097,152-key
reopen scan (deletes and empty values included), zero retained route/workspace
debt, and renewed writes. The independent WAL-backed DB fully reopens too.

Public Close now rejects new calls and requests terminal I/O wake-up BEFORE
waiting for existing family leases. Physical retirement still waits for those
leases. Cancellation-aware memtable admission preserves all existing charges
and wakes the preparer before acquiring its mutex. The deterministic admission
fixture and held foreground Flush/Put case pass. An admitted Flush reports the
original I/O error; a subsequent writer-loop call may correctly be rejected as
ShutdownInProgress. Repeated Close preserves its first error.

Final missing coverage is active streaming mutation overlap: the small cases
publish live frontiers but do not prove that a route batch has modified the map
while producers remain active. `axiom-io-close-active-routes.20261008.y2ygo60k`
completed PASS00:37:57Z at the existing~12M-record crash-fixture scale (derived24SST payloads).
Its hook must observe an applied route batch with active producers BEFORE it
arms journal ENOSPC; full durable recovery and debt drain remain mandatory.
That larger active-overlap gate passed, including full recovery and debt drain.
Normal semantic/recovery/workload and representative lifecycle qualification
remain required. Healthy active-fold stop is now a separate draft under test;
see latency-close-decision.md. General WAL I/O failure handling, entry replay and rotation retention
are separate deferred foundations; this is not full M7/M0-M2 completion.

## Observed failure and dependency

The graph attempt in
`/mnt/nvme1/axiom-graph-iteratordemand.20261007.5b9e88ad` completed its workload
phases but could not close after its output exhausted the shared raw pool.
`axiom.log:47214` begins repeated `async-pwrite` ENOSPC retries, followed by
`stream-route-write` retries. The exact tracked attempt was stopped at
2026-10-07T12:47:33Z and is not accepted performance evidence.

The failed write retains its buffer and retries inside `IoRetryBackoff` callers.
`Database::Shutdown` waits for active compaction before setting the terminal
shutdown flag. These I/O retry loops have no database cancellation condition.
The later compaction-level error handler cannot report an error that an inner
write loop never returns. Changing that handler alone cannot resolve this hang.

This differs from the required-staging pacing dependency fixed and exercised in
the mixed-progress194650 run: an I/O refusal requires storage recovery or an
explicitly reported failure/cancellation, rather than priority inheritance.

## Constraints and next implementation

Preserve the existing retry ordering at each idempotent step. Never publish
partial output, retire authoritative inputs early, return NotFound for failed
reads, or report a successful close while accepted writes remain unpublished.
WAL-off memory cannot become durable on a full device merely because shutdown
has been requested. No arbitrary retry timeout, new capacity or configuration
change is a solution to this constraint.

The existing `CompactRuns` cancellation callback is deliberately narrower:
only exact route transfer at an alias-closed boundary, before progressive source
commit, has its documented terminal rollback. Inline/seal-frontier compactions
can already have changed authoritative routes inside the body. Returning early
from their retry loops is not a valid cancellation implementation. Positional
page-write workers are shared, so cancellation must belong to each request/DB
rather than stopping the process-wide pool. Every submitted buffer and optional
I/O permit must still complete/drain before its owner can retire.

The next focused work is a per-database cancellation/error path through the
actual I/O owners and their joins, with a deterministic held-error fixture.
Before editing, follow the async writer and route writer ownership through
completion, unpublished-output cleanup and caller error propagation. Verify
normal transient retry/recovery, cancellation/drain, retained input visibility,
correct error status, and isolation from another database. Keep explicit
cancellation separate from a successful durability boundary. General M7
read-only error-state and safe resume handling remain part of that work.

## Normal recovery regression and selected correction

The core gate2_yjjwb9 passed46/48 checks, including full scans. Both pool
recovery tests failed after a successful ForceFlush followed by `_exit`: a
surviving WAL can already be fully covered by durable SSTs. Rejecting every
nonempty WAL therefore rejects a previously supported recovery case.

Selected correction: persist a checksummed exclusive sequence coverage bound
after a successful forced flush. Capture CompletedBefore BEFORE sealing memory;
its SC writer registry proves every earlier sequence has finished publication.
The existing forced-flush drain then durably publishes all those memory owners,
including fused inputs. Concurrent later writers do not extend the proof.
Atomically write/fsync/rename/fsync-directory only after that drain succeeds,
and serialize monotonic coverage updates. No marker on a failed flush.

Before startup cleanup, validate every retained log record against that bound
with a bounded streaming reader derived from the configured WAL buffer size.
Do not infer coverage from an unframed footer or the largest SST sequence.
Unknown, truncated or uncovered logs still reject Open without changing bytes;
only completely proven-covered logs may retire after the other recovery checks.
Recover the operation clock at least to the exclusive bound to prevent sequence
reuse after complete deletion. This is a minimal required retention proof, not
WAL entry replay or general rotation/crash hardening. WAL-off benchmark paths
perform no new coverage I/O; all established resource settings remain intact.

Acceptance: pool flush/unclean-exit/full model recovery; sequence zero, shuffled
records, typed deletes/empty values, corruption/truncation and uncovered-tail
refusal without mutation; failed-close WAL preservation; existing normal,
transient retry and workload gates. Then qualify the new implementation at
production scale against the retained valid control.

Coverage correction gateo5wm7t8s PASS00:56:37Z,12/12 including both previously
failed pool unclean-exit recoveries and the failed-close WAL retention cases.
Healthy-stop draft gate5bevovit is now in progress; no performance claim yet.

Final proof-publication retry requirement (2026-10-08T01:18Z): the coverage
component returns its precise metadata I/O error, just as other low-level
metadata writers do. ForceFlush must bind its database retry context and retry
that complete idempotent publication with the existing IoRetryBackoff policy.
Explicit Close must wake a foreground Flush held at this phase before waiting
for its family lease. Add the targeted coverage fault hook after the monotonic
no-op check, actual failed-fsync preservation stays in the component fixture,
and finite retry plus held-publication/Close tests qualify the caller protocol.
Clamp coverage to the record format's maximum exclusive bound so unsuccessful
sequence-exhausted reservations cannot manufacture an invalid proof. WAL-off
has no coverage I/O or resource changes. Apply only after the active frozen gate.

Final qualification update, 2026-10-08T01:24Z: core vsjpx0u1 passed 61/62;
the sole failure required a final tier layout rather than durability. The final
fixture now requires no remaining memory owners/reservations and all admitted
workers joined, with the complete reopen model unchanged. The final delta also
binds foreground forced-flush metadata publication to its owner's ordinary retry
and explicit-close wakeup. A held publication must return the original I/O error
from both Flush and Close; finite metadata/data refusals must still recover.
Final-delta packet 52iej0dg is running; source frozen and no performance claim.

2026-10-08T02:29Z qualification: finaldelta52iej0dg passed20/20 and both finite
retry injections; workload_dzi5hhh passed both models/history/reopen and production
preflights. Representative013003 passed native updated/reopened validation with
unchanged profile. Actual I/O-error terminal handling is separately qualified.
Healthy cancellation policy is pending a user decision: its sub-second active
Close discarded26.7GB of partial output on first reopen, plus20.4GB remains after
finalClose. This must not be promoted as a net performance win. General WAL entry
replay/error hardening and M7 resume APIs remain deferred. No new commit.
