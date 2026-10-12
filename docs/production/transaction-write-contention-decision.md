# Transaction write contention at 96 callers

Parent objective ACTIVE: improve fresh ~1B mixed transactional total throughput
and all five latency classes against the completed matched 96-caller Rocks
control. Preserve the approved engine profiles and 600+1800-second protocol.

The completed 212852 pair measured Axiom 33,020.730426 commits/s versus Rocks
52,234.724766/s. NewOrder and Payment means trail; the three other classes lead.
The 16-caller read-wait profile does not describe this scaling bottleneck.

Diagnostic r92cpjya passed model/history/reopen and frozen-input verification.
Its complete 120.226616-second mixed CPU interval has 232,207 samples, of which
169,153 are callers. The middle 12.022662-second wait interval covers all 96
callers with no lost records or negative intervals, and 130 unmatched switch-ins.
The CPU decoder reports 1,445 out-of-order events. Off-CPU includes scheduling
delay; these summed thread times are not removable wall-time percentages.

Of 958.426997 summed caller off-CPU seconds, batch preparation/publication
accounts for 298.791872, exact-key ownership 289.974916 and read I/O 336.685368.
The actual sites distinguish the dependencies:

- LockBatchPreparation: 247.412023 seconds entering the exclusive preparation
  lock, before the short atomic publication boundary.
- TransactionLockManager Release and AcquireImpl mutex entry: 143.141381 and
  141.798243 seconds. Actual conflicting-key condition waits: 3.907009 seconds.
- Point-batch publication mutex: 24.771604 seconds; shard preparation:
  23.145943 seconds. Snapshot admission is only 3.098559 seconds overall.

Batch dependency: write pressure currently bypasses shared preparation. Every
pressured batch takes exclusive batch_write_mutex_, applies the common pacing
clock while holding it, copies records and publishes. A capacity/exclusive
waiter also closes shared admission for fairness. Pressure does not require
exclusive copying: the common atomic pacing clock, immutable-set limit and
charged pipeline reservations already enforce rate and memory bounds. Move
pressure waiting to entry with no preparation/shard/publication locks; then
allow the same fitting single-shard preparation at every pressure level. Keep
exclusive ownership for genuine capacity/rotation, multi-shard preparation and
snapshot fallback, including the existing starvation protection.

Key dependency: the global mutex atomically checks exact point/range conflicts,
installs ownership and maintains the wait graph. It also copies key bytes,
allocates owner/key/list nodes and destroys all released nodes. Those allocation
and reclamation operations do not require global ownership. Stage owned nodes
and temporary-owner descriptor capacity before locking; transfer nodes under
the mutex. Extract released nodes under the mutex and destroy them afterwards.
Keep exact full-key equality, active-ownership-only state, stable references
across rehash, all-or-none installation, persistent owners, ranges, deadlines,
deadlock detection and shutdown. Rehash and persistent-owner growth remain
explicit residual costs; no bucket/stripe count or resource capacity is added.

Qualification: deterministically pause one pressured batch's private preparation
and prove another fitting batch and a snapshot can complete. Pause allocation
and reclamation in the lock-manager fixture and prove independent acquisition
proceeds; retain allocation-failure rollback, collisions, ranges, deadlocks,
shutdown and reclamation checks. Run batch/snapshot/transaction/recovery and
finite I/O-failure gates, both relational models and unchanged production
preflights. Then run one fresh Axiom-only ~1B/96/600+1800 candidate versus retained
212852 Rocks and Axiom, reporting all five means/tails, CPU/RSS/I/O/routing and
close/reopen. Passing dependency tests alone is not a performance acceptance.

Qualification found an independent existing recovery defect: range bottom
reclamation fails on both the candidate and the prior qualified engine library.
The durable generation binds physical26 to stable route24; replay rejects it
because valueBits==0. Data reads pass through conservative fallback, but routing
recovery is incomplete. Validate the bound identity against the level's value
range regardless of its encoding width. Add empty/live zero-bit binding and
out-of-layout refusal regressions; require authoritative routing after bottom
reclamation. Preserve failed gate vh_sl55v and its old-library reproduction.
This changes recovery validation, not geometry, FPR, allocation or configuration.
