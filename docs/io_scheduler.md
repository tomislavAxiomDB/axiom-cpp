# IO scheduler: per-class admission for the read channel

## Why this and not another knob

The read channel is the only contended resource in the system, and nothing arbitrates
it. Measured 2026-07-30, per churn window, one run:

```
cmp-rd   get-rd   readTotal   per-Get pread
     0      154       154         39.6us      <- beats fio's 65us solo calibration
    26      113       126         64.2us
   194      108       289        272.1us
   335       37       372        438.2us
   379       37       416       1765.7us      <- 45x, and Gets starved 154 -> 37 MiB/s
```

Compaction drives its reads to 379 MiB/s with no regard for foreground latency, and
Gets degrade 45x while losing three quarters of their bandwidth. Meanwhile:

- **The write channel is finished.** 76-84% of ceiling in *every* phase, no variance.
  There is nothing left to win there.
- **Reads and writes barely interact.** A frontier sweep (`bench/iofrontier.sh`) shows
  reads lose 5.6% of bandwidth as writes ramp 0 -> 350 MiB/s, with read p50 unmoved at
  65us. The contention is read-vs-**read**, which is genuinely zero-sum.
- **The kernel cannot help.** `vda` uses the kyber elevator, which ignores `ioprio`, so
  `ioprio_set` on compaction threads is a no-op. BFQ would honour it and costs more on
  NVMe than it returns.
- **The static approximation already works.** Doubling the compaction read unit to
  2 MiB cut worst-window per-Get pread 15% (1765.7 -> 1496.0us) for 3% of churn
  throughput. That proves the trade is real and exploitable; it just hardcodes it at a
  compile-time constant instead of adapting.

This is the problem ScyllaDB built its userspace IO scheduler for. We should build the
scheduler rather than keep discovering static approximations of it.

## What already exists

Every device IO passes through an `IoScope` labelled with its class. Six call sites,
five classes, no exceptions:

| class | site | shape |
|---|---|---|
| `kGetRead` | `src/database.cpp` | 4 KiB random pread, foreground, latency-critical |
| `kCompactRead` | `src/sorted_run_reader.cpp` (refill + prefetch) | 1 MiB sequential pread |
| `kCompactWrite` | `src/compaction.cpp` | merge output pages |
| `kFlushWrite` | `include/async_page_writer.h` | flush output pages |
| `kWalWrite` | `src/wal.cpp` | WAL append |

So the scheduler needs no new plumbing and no reactor: `IoScope`'s constructor becomes
an admission gate and its destructor a release. That is the whole integration surface.

## Design

**Latency-targeted, not share-based.** We know the device's curve from calibration:
4 KiB reads at 65us p50 / 245us p99 solo, still 65us p50 / 481us p99 while absorbing
350 MiB/s of writes. So the target is expressible: hold `kGetRead` p99 under a budget
and give `kCompactRead` everything left over. Shares would require guessing a ratio;
a latency target is the property we actually care about.

**Mechanism: bounded concurrency per class, not rate limiting.** A counting semaphore
per class caps in-flight requests. `kGetRead` is admitted immediately and never
throttled (it is the SLA). `kCompactRead`'s permit count is adjusted by a controller
watching Get p99 from the segment counters already in the tree: over budget, shrink;
under budget with headroom, grow. Compaction is throttled by *waiting for a permit*,
which is the correct place to block — it is already refill-bound (82-97% of a merge
loop waits on input reads), so the wait costs nothing structurally new.

**NO SLEEP-BASED PACING.** Learned expensively tonight: `sleep_for` on this box adds a
constant ~53us regardless of the interval requested, so a token bucket asking for
2.86us per request delivered ~10% of its configured rate and pinned admission near
`num_writers / 54us`. See commit 12b9add. Use semaphores and condition variables. If a
rate limit is ever needed, carry sub-granularity debt on a clock rather than sleeping
it, and never sleep per request.

**Must not become a serialization point.** The mistake to avoid is the one that already
cost us: a synchronous cascade with no inter-tier slack. Per-class atomics plus a
semaphore, no global mutex on the IO path, and `kGetRead` must not take any lock a
compaction thread can hold. An uncontended admission must cost one atomic.

**Opt-in, default off.** `AXIOM_IO_SCHED=1`, so both arms of every A/B are the same
binary. That pattern is what made tonight's pacing work interpretable at all.

## How to measure it

This is a **reallocation**, so churn ops/s alone will look like a regression: slower
merges mean more tier pressure and more write pacing. Judge on, together:

1. `kGetRead` p99 and the per-window `gseg pread` — the thing being bought.
2. Combined ops/s (writes + reads), since the two genuinely compete.
3. Max tier occupancy and end-of-run space amp, to prove no deferred debt.
4. Both 20M sweeps and `FORENSIC` clean.

Protocol, non-negotiable given this box: `bench/bracketed_ab.sh`, adjacent arms, same
binary, calibration before and after each arm. Device state moves churn 7.5% between
identical configs (Rmax spans 265-386 across samples), so non-adjacent comparisons are
unresolvable. See `docs`/task #53 for the preconditioning still owed.

## The light windows: there IS read volume, and it is ours

An earlier draft of this doc claimed the light windows have "nothing to schedule"
because no tier is mergeable, so compaction's queue is empty. **That was wrong.** The
read channel is not idle for lack of demand — the demand is queued inside our own
software.

Same 8 reader threads, same binary: **92,715 Gets/s on a quiesced db** (essentially
fio's 92,124 IOPS at the same 8x4KiB qd8 shape) against **48,272/s in a light churn
window**. ~44,000 Gets/s of already-demanded read volume never reaches the device. At
the observed ~3.3 KB per Get that is ~140 MiB/s, which would move the light windows
from 154 to ~294 MiB/s of a ~370 ceiling — 34% to ~80%.

The readers are not idle and not throttled: 482,720 Gets x 166.041us = 80.14 of the 80
available thread-seconds in that window, i.e. 100% occupancy *inside* `db.Get()`. They
are stuck behind the memtable probe prefix — `memtable.h` documents 1.47-2.03M shared
lock acquisitions/s for 45-59k gets/s, ~30 locks per Get, against inserts at 1.9M
puts/s, with a profile putting 18.4% of CPU in locks and wakeups. `res` and `fd` are
1-2.5us per Get, so it is not TRLMap resolution or the fd cache.

**Consequence for ordering.** The memtable fix (lock-free reads; see the RocksDB
`InlineSkipList` precedent, and note the exclusive lock exists *solely* because
`absl::flat_hash_map` rehashes, which pre-sizing to the memtable's byte budget makes
impossible) is the item that CREATES the read volume. The scheduler is what makes that
volume safe: once Gets pull ~294 MiB/s instead of 154, they collide far harder with
compaction's 335-379 MiB/s, where per-Get pread is already 1765.7us. Doubling Get
demand without arbitration makes the merge windows worse. The two are complementary and
the scheduler matters MORE after the memtable work, not less.

What remains for the merge trigger — lower it, or build the incremental path that
consumes k-1 runs while the k-th is still flushing — is whatever headroom is left after
Gets can actually reach the device. Combined mean is 73% of frontier against a best
window of 93%.
