# Remove foreground WAL notification mutexes

Parent objective remains open. User challenged retained shared serialization at
2026-10-30 ~02:45 UTC. The prior locked-list notification candidate qualified but
was superseded before benchmarking; its complete source/receipts are preserved
in axiom-relational-wal-notification.20261030. Completion-assistance and catalog
candidates remain isolated. No new control and no TRLMap changes.

Evidence: existing trace puts 9,419/10,107 sampled client futex observations on
the durable condition variable; client and publisher runnable delays are also
recorded. The trace does not quantify avoidable wakes or predict a speedup.
Source confirms two shared foreground locks: every waiting caller registers and
reacquires wal_sync_mutex, and takes wal_drain_mutex solely to notify one worker.
The rejected candidate still selected a shared waiter list under wal_sync_mutex.

Replacement: stable per-thread slots, reused across transactions and recycled
when threads exit. Registration occurs once per thread/domain through atomic
slot claiming/publication, with no registry mutex. A transaction stores only its
own target mark, advances the existing wanted prefix and signals the drainer.
No per-transaction allocation, reference-count operation, list insertion/removal
or scheduling-mutex acquisition. Publisher scans stable slots without a lock,
waking only covered targets (all pending targets on error). Wake does not confer
durability: every caller rechecks the authoritative prefix and sticky error.
Old delayed notifications are therefore harmless after the slot is reused.

Memory: published slot addresses remain stable until domain plus cached leases
die. Free slots are claimed by CAS. An additional slot can be reserved only when
allocated < observed live leases, so allocations never exceed historical peak
live leases, including registrations/releases in progress. A reserved slot has
an owner counted in live leases; a descheduled owner cannot consume another
caller's required capacity. Slot claiming can retry under competing progress;
it is not a spinlock whose owner must resume. Allocation occurs on first use
only and is not claimed to be allocator-lock-free. No capacity knob is added.

Missed-wake proof: target registration, durable/error publication and target
selection/recheck use SC atomic accesses. Either publication sees the target or
the registering caller sees the published predicate. New slot-head publication
is SC and precedes target registration. The single-waiter event has armed and
signaled bits. Arm exchanges both before predicate evaluation; Notify uses an
acquire/release fetch-or. A prior notification is acquired by Arm; a subsequent
notification changes the futex expected value. Only that waiter clears signal,
so there is no wrapping generation ABA. Every notifier that sees armed executes
wake even if another notifier already signaled; it never relies on the earlier
notifier reaching its syscall. Idle notifications avoid a wake syscall.

Drainer uses the same event and preserves its existing 50us maximum idle wait,
predicate and 5ms periodic policy. No worker/count, WAL grouping, capacity,
barrier, file-format or durability-policy change. Existing wal_sync_mutex remains
between the drainer and sync worker for the pending request; it is no longer a
foreground registration or durable-notification gate. WAL frame/rotation locks
are unchanged. Do not claim the entire WAL engine is lock-free.

Deterministic proof holds the scheduling mutex while callers register, sleep,
receive selective notification and return. Includes a permanently stalled caller,
real spurious wakes, publication races, delayed notification across next slot use,
thread churn bound, notification before arm/between predicate and futex wait,
and sticky-error release. Existing physical I/O, durability, replay, transaction
and shutdown tests remain required, then ASan/UBSan and exact performance binary.
Full unchanged representative lifecycle compares existing readable-memory;
include load, CPU, latency, memory, device bytes, routing and final cleanup.

Kernel protocol: https://man7.org/linux/man-pages/man2/FUTEX_WAIT.2const.html and
https://man7.org/linux/man-pages/man2/FUTEX_WAKE.2const.html.
