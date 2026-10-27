# Transaction implementation contract

M6 builds on the public DB facade, shared snapshots, sequence-bearing reads and
atomic WriteBatch publication. It does not change the established engine or
benchmark configuration. WAL-backed commits serialize the complete transaction
as one checksummed frame. Synchronous commits release publication and key
ownership before waiting for their durable WAL prefix. A failed durability
barrier reports an error with an uncertain outcome, not a guaranteed rollback.
See [the WAL contract](../wal_design.md) for recovery and qualification limits.

Transactions retain one snapshot and private point writes. Commit validates
each written/GetForUpdate key against its snapshot boundary; serializable mode
also validates point reads. Latest deletion/range sequences count as conflicts.
An empty initial snapshot must retain later tombstones too, so insert/delete
cycles cannot disappear from conflict detection during compaction.

Validation and publication acquire per-DB locks on the actual accessed keys.
Hash collisions do not give ownership of unrelated keys. Range writes acquire
interval locks through the same manager. The first transaction activation drains
earlier writers under exclusive family ownership; later transactions use shared
family ownership. Ordinary writes keep participating after activation, including
intervals with no live transactions. Reads do not acquire validation locks.
The manager retains active owners and their point/range requests, without a
database-sized persistent key index.

Serializable iterators conservatively validate the DB mutation epoch while
holding a lock covering the public key space. This rejects unrelated concurrent writes too,
but prevents phantoms without retaining an unbounded write journal. Point-only
serializable transactions use key-specific validation. This initial predicate
policy is explicit; it is not a claim of scalable serializable range workloads.

Iterators merge a fixed copy of pending writes with the transaction snapshot,
including empty/binary keys, deletes, bounds, prefixes and both directions.
They see the transaction's writes as of iterator creation. Savepoints restore
pending writes; observed read dependencies remain until commit or rollback.
Commit/rollback ends the transaction; failed commits retain private state for
inspection/rollback. Transactions may be destroyed after DB close; operations
on a closed DB return ShutdownInProgress. Iterators retain their owned view.

Acceptance includes conflicting point/range writes and deletes, missing keys,
initial-empty snapshots, concurrent conditional increments, atomic cross-family
publication, savepoints, overlay ordering/bounds/direction changes, close and
snapshot lifetime. A deterministic paused-commit gate must prove that a read
and an unrelated-key write can still finish while a same-key write waits.
Pessimistic mode holds point locks on writes/GetForUpdate until the transaction
ends, including across savepoint rollback. Ordinary writes and optimistic
commits acquire temporary conflicting locks; ranges acquire interval locks.
Lock waits release the family registry lock, then revalidate after waking, so
drop/close cannot deadlock with a waiter. Timeout leaves earlier held locks in
place; a detected deadlock aborts the requesting transaction and releases all
its locks and private writes. Close wakes waiters with ShutdownInProgress.
The default lock timeout is1000ms; TransactionOptions controls transactional
acquisition and WriteOptions controls ordinary writes. no_slowdown refuses a
wait with Busy. These have no effect on the existing no-transaction engine
or benchmark profile. Locks/owners/wait edges exist only for active requests.

Gate91 passes optimistic models and independent read/write progress during a
paused commit on both routing paths, plus snapshot/compaction/history tests
(6/6,26.43s). Gate92 passes standalone point/range locking, no-wait/timeout,
deadlock, shutdown and complete release. Gate93 passes integrated pessimistic
timeouts, ordinary point/batch/range exclusion, savepoint lock retention,
optimistic-versus-pessimistic conflict validation, automatic deadlock victim
rollback and close with a blocked writer on both routing paths (5/5,4.19s).
Transaction Merge and compaction-filter snapshot protection now pass their
focused gates; see merge.md and ACTIVE.md. Representative transaction
performance remains unfinished.
