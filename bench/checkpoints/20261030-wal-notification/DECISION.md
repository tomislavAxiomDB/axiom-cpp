# Notify only completed WAL prefixes

Parent performance objective remains open. TRLMap synchronization and validated
resource/workload settings remain unchanged; no new controls. Catalog-frame was
not accepted. Completion assistance improved mixed throughput3.65% andCPU/commit
4.00%, but load/RSS/final-close worsened; its source and results remain isolated
in the frozen campaign. The worktree is restored to readable-memory for this
independent candidate.

Observed dependency:9,419/10,107 sampled client futex observations used the
wal_durable_cv signal pair. Clients and the sync worker accumulated substantial
runnable delay in the corrected metadata-view trace. Source broadcasts after
every durable prefix while newer pending requests already exist. Every awakened
client must reacquire wal_sync_mutex, also used by barrier scheduling/publication,
before checking its own prefix. A completed client can therefore wait behind
unrelated registrations/scheduling; an ineligible client can wake and repeat its
predicate/lock work. The trace does NOT quantify the rate of unnecessary wakeups;
do not invent its contribution or assume a speedup.

Replacement: a caller-specific atomic event, cached per calling thread. Register
once under the existing sync mutex, rechecking durable prefix and sticky error
there. Publication detaches only covered waiters (all on error); notification
publishes ready and wakes that event outside the mutex. The caller reacquires
no completion mutex. Shared ownership retains the event through the wake syscall
if the caller already returned, and prevents cache reuse until notification
releases it. A stalled caller cannot block notification or subsequent groups.

The initial private-mutex/condition design was rejected during ownership review,
before any build or measurement: a descheduled caller holding its private mutex
could block the sync worker. It is not the candidate. The final design uses
Linux FUTEX_WAIT_PRIVATE's atomic compare-and-sleep, rechecking the event after
EINTR/EAGAIN/spurious wakes, and FUTEX_WAKE_PRIVATE for one event. Protocol sources:
[FUTEX_WAIT](https://man7.org/linux/man-pages/man2/FUTEX_WAIT.2const.html) and
[FUTEX_WAKE](https://man7.org/linux/man-pages/man2/FUTEX_WAKE.2const.html).

No spin loop, new worker, capacity, batching/padding/fsync policy or format change.
One cached node per live calling thread; extra nodes exist only while an earlier
notification still owns one. No registry owns historical threads. This replaces
stack storage with small cached allocations/refcounts; representative CPU/RSS
measurement must include their cost rather than assuming it is free.

Required races: publication before/after registration; error before/during wait;
late registration against an already published prefix; subsequent sync while a
previous notification list is in flight; shutdown's final prefix. Preserve the
atomic fast path and monotonic durable state. Notification MUST neither acquire
a caller-owned mutex nor wait for caller acknowledgement. Drainer wakeups remain
unchanged. Reset a cached event only when its thread has exclusive ownership.

Deterministic proof: register several distinct marks, detach one covered prefix,
hold the shared sync mutex, notify and require its caller to finish while the
later callers remain registered. Then advance another prefix and release the
remainder on sticky error. Include a registered caller that never resumes, and
hold a notifier's owner through two consecutive waits to reject premature event
reuse. Race registration/publication repeatedly and check late/error fast paths
and empty waiter ownership. Existing physical-I/O,
durability, replay, transaction and shutdown gates remain required. Then run the
unchanged full representative lifecycle against existing readable-memory.
