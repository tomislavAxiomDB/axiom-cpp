# Storage-error shutdown decision

Status: unresolved M7 work. The sustained mixed comparison completed PASS at
2026-10-07T21:27:38Z; its exact-owner pacing correction is separately verified.
No storage-error cancellation implementation is included in that correction.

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
