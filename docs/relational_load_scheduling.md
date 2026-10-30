# Shared chunk scheduling for relational loads

The load harness now assigns disjoint ranges from a shared queue. A worker
claims one range, processes it locally, and claims another until the dataset is
exhausted. One relaxed atomic compare/exchange reserves an entire range; there
is no queue mutex or shared per-row dequeue. Progress counters remain local to
each worker where the existing driver supports them.

Each range is capped by an existing native load budget. Axiom divides its
64 KiB encoded transaction envelope by the maximum encoded row/index charge;
the representative load claims 232 ordinals at once. PostgreSQL derives its
statement size from existing `work_mem` and logical row/index width. MyRocks
and InnoDB retain their existing native transaction byte and lock limits.
Small datasets additionally limit ranges to `ceil(ceil(records/callers)/callers)`.
There are no new row buffers or engine resource settings. Mutable Axiom worker
state is aligned to separate 64-byte cache lines.

Axiom keeps the existing 64 KiB encoded transaction envelope across scheduling
ranges. Every worker explicitly commits its last transaction before its finish
time is recorded. The hand-managed reference and common semantic workload
loaders use the same scheduling helper. Timed query streams retain their
existing deterministic ordinal assignments.

PostgreSQL, MyRocks and InnoDB use the same range-claim primitive per table and
retain native server-side INSERT SELECT. PostgreSQL retains one transaction
per loader; MyRocks/InnoDB retain their established transaction byte and lock
limits, which also cap each claimed SQL range. All automatic indexes, duplicate
checks and durability settings remain enabled.

The queue tests cover independent progress while one worker holds a chunk,
exact-once coverage, native batch limits, ordinal overflow, final worker hooks
and error propagation. Exhaustive fixture comparison passed for Axiom,
PostgreSQL, the hand-managed reference, MyRocks and InnoDB, including all nine
tables, 1,000 deterministic operations, concurrent operation checks, and restart.
Receipts are in
`/mnt/ebs-archive/axiom-relational-shared-load-v2.20261029/qualification`.

The earlier diagnostic demonstrated the fixed-assignment tail: balanced loader
assignments finished between 523 and 699 seconds. That run was instrumented and
is not an uninstrumented throughput control. Historical results retain their
original harness identity. The completed representative control uses the
unchanged native engine with this shared scheduler; the metadata-lock candidate
will use the same scheduler.

The first shared-queue revision was rejected: its Axiom worker state shared
cache lines, and its 3.9-million-ordinal chunks left a 27-second finish spread.
It loaded in 734.378 seconds and was stopped during warmup. Its logs remain
archived, but it is not an accepted performance control. Version 2 corrects
both issues and has passed the queue and all five engine fixture comparisons.
Its full representative control completed with the unchanged native engine;
all initial, updated and reopened validation, retained-catalog checks and device
permission restoration passed.

The full-scale v2 load completed in **554.704 s**, versus **664.987 s** for the
fixed-assignment read-cache control, with exactly **999,561,142 ordinals** and
initial validation passing. The 16 worker finish times span **1.994 ms**.
That is 16.58% less elapsed time and 19.88% higher throughput with unchanged
native engine code. Sampled startup/load/initial-validation CPU time increased
from 9,817.86 to 11,151.11 seconds (13.58%); average utilized cores increased
from 14.72 to 20.02. Device reads decreased from 606.32 to 571.67 GB, writes
were approximately 890 GB in both, and sampled peak process RSS was 2.48 GiB.
The completed mixed measurement reached **49,726.285 commits/s**, versus
**53,993.155** for the fixed-loader control, a **7.90% decrease**. CPU time per
commit rose from 433.741 to 482.505 microseconds (11.24%). Read and write bytes
per commit increased 2.21% and 3.76%; point and scan device-operation counts
per commit were nearly unchanged. All five operation mean latencies rose
approximately 7–10%. This establishes a load improvement, not an overall
performance win. The CPU measurement includes foreground and background work;
its attribution and the effect of changed load order remain unresolved.

Whole-process peak RSS was 4.601 GiB; reopen took 69.662 seconds and final close
0.794 seconds. Aggregate p99 remained 8.651 ms; p99.9 was 17.826 ms versus
18.350 ms. The native lock-removal candidate is next, on this exact harness.
Complete raw comparisons are in the v2 campaign's `load-comparison.json`,
`comparison-analysis.json` and `mixed-regression-breakdown.json`.
