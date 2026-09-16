# Axiom underfill attribution, 2026-09-16

## Decision record

- Question: are low-I/O load periods caused by an empty producer pipeline, a
  serial convoy, or storage-saturated merge work?
- Target: the retained WAL-handoff-v2 binary, unchanged SHA-256
  `0ee9f83d4b5fac9ab4db707c04f25f6959d5e03a8049b08c4c344e856a7f6f54`, on
  the raw `nvme2n1` 5B-load + 1B-workload-A run.
- Method: an external observer classified sustained load intervals from
  process CPU, raw block counters, queue depth, and active merge count. It then
  attached 15-second all-thread state sampling, user+kernel off-CPU stacks,
  exact futex duration stacks, block issue/completion tracing, and `perf`.
- Competing explanations: foreground generation rotation; WAL ring starvation;
  memtable shard contention; write admission; merge I/O saturation.
- Result: merge-free empty-device intervals contain a foreground rotation
  convoy. Merge-active low intervals are admission-throttled while the device
  remains queued. They have different owners and must not be averaged together.
- Change selected: construct one hard-budgeted successor MemtableSet while the
  current set is writable, then assign its L0 ordinal only when rotation
  publishes it. Keep adaptive geometry, durability order, immutable admission,
  and the byte ceiling unchanged.
- Acceptance: the correctness/recovery gates pass; prepared memory appears in
  live accounting and never advances L0 order; representative load has lower
  `rotalloc_ns/rot_count` and `set_ns`, with true-gap write bandwidth above the
  retained run without shifting cost to cleanup, RSS, or workload A.

## Captures

The first merge-free trigger covered 4.05 seconds at 3.360B loaded records:

- active merges: 0
- reads: 0.202 GiB/s
- writes: 0.674 GiB/s
- combined: 0.876 GiB/s
- process CPU: 14.44 cores
- average device queue depth: 3.98; instantaneous in-flight: 0

During its attached interval, exact futex stacks charged 14.462 summed seconds
and 1,215 waits to loader clients acquiring `active_set_mutex_` in
`Database::Put` (`src/database.cpp:1969`). All of those waits were 2--64 ms:
90 at 2--4 ms, 420 at 4--8 ms, 464 at 8--16 ms, 178 at 16--32 ms, and 63 at
32--64 ms. The mean client wait was 11.90 ms. Independent owner-side counters
from the retained complete run measured 67.728 seconds across 5,571 rotations,
or 12.16 ms/rotation, of which successor allocation was 58.741 seconds, or
10.54 ms/rotation. The waiter duration and owner duration therefore close.

Long off-CPU loader time in that capture was:

| Owner/wait | Summed client time |
|---|---:|
| global active-set mutex | 14.270 s |
| WAL-ring polling sleep | 4.772 s |
| other | 2.016 s |
| mmap/mm lock | 1.659 s |
| write backpressure | 0.808 s |
| per-shard lock (over 500 us) | 0.427 s |
| successor reserve/allocation | 0.229 s |

The 1,215 client waits in 15 seconds are also consistent with roughly 16
loaders joining about five generation turnovers per second. This is a convoy:
one rotating loader initializes the fixed successor geometry while holding the
global publication mutex, and every other loader that finds the full set waits
for that same owner. The raw device is empty or shallow during the trigger, so
the foreground fails to feed storage even though neither a merge nor the
device requires the pause.

The merge-active trigger covered 4.06 seconds at 4.540B loaded records:

- active merges: 1
- reads: 1.144 GiB/s
- writes: 1.716 GiB/s
- combined: 2.861 GiB/s
- process CPU: 15.99 cores
- average device queue depth: 25.48

Its attached interval instead charged 88.701 summed client seconds to explicit
write backpressure, 8.704 seconds to WAL-ring waits, and 7.730 seconds to the
active-set mutex. CPU time was led by merge partitioning, route mutation,
flush sorting, and write backpressure. The queue remained populated. This is a
policy-controlled merge interval with storage work in flight, rather than the
empty-pipeline rotation failure.

A second merge-free trigger occurred at 4.974B records: 0.633 GiB/s reads,
1.391 GiB/s writes, 2.024 GiB/s combined, 9.48 CPU cores, and no active merge.
Its trigger independently confirms the low-feed state. The subsequent
15-second attachment crossed the load/workload-A phase boundary, so its mixed
stacks are retained as coverage evidence but are not used for owner ratios.

Raw artifacts are under
`/mnt/nvme1/axiom-raw-nvme2-5b-A1b.wal-v2-underfill-profile.Aba6cPV9`.
The observer and frozen profiler tools are under
`/mnt/nvme1/axiom-wal-v2-underfill-profile-queue.kx7iv9mY`.

## Prepared-successor candidate result

The bounded prepared-successor implementation was built as SHA-256
`ba053b1165d862a2dec69fb66593a99b5e3084949776e7aa0a7e4e16653856e0`.
Its frozen source, 37 serial correctness gates, preparation receipt, and launch
record are under `/mnt/nvme1/axiom-mtprep-5b-queue.dCeLtnYC`; the complete
result is `/mnt/nvme1/axiom-raw-nvme2-5b-A1b.mtprep.JFVzJ2hg`. It completed
with exit zero, validation PASS, and permission restoration PASS.

| Metric | WAL-handoff-v2 | Prepared successor | Change |
|---|---:|---:|---:|
| 5B load | 1,568.220 s | 1,479.870 s | -88.350 s (-5.63%) |
| Workload A | 651.209 s | 667.261 s | +16.052 s (+2.47%) |
| Cleanup | 9.512 s | 11.693 s | +2.181 s (+22.93%) |
| Total | 2,228.941 s | 2,158.824 s | -70.117 s (-3.15%) |
| Maximum RSS | 8,690,188 KiB | 8,493,292 KiB | -2.27% |
| Peak occupied storage | 1,393,866,833,920 B | 1,063,252,918,272 B | -23.72% |
| Settled routing BPE, fences excluded | 10.363 | 11.200 | +8.08% |
| Settled routing BPE, fences included | 11.253 | 12.109 | +7.60% |
| Negative-query FPR | 3.5683% | 3.5683% | unchanged |

The targeted dependency moved as predicted. Mean owner rotation time fell from
12.16 ms to 2.25 ms and mean successor allocation time from 10.54 ms to 0.18
ms. Summed foreground wait on `active_set_mutex_` fell from 1,495.29 seconds to
296.61 seconds (-80.2%). Severe ten-second foreground heartbeats also improved:
time below 100K inserts/s fell from 250 to 170 seconds and time below 1M/s from
420 to 270 seconds.

The candidate does not satisfy the full acceptance criterion. A ready successor
holds a normal reservation for the complete preceding generation. Although the
637,534,208-byte hard cap remained exact, this persistent third owner reduced
the adaptive grant available while an immutable set was live. Rotations rose
from 5,571 to 7,342; 7,348 of 7,349 candidate grants shrank versus 5,163 of
5,573 baseline grants; compaction range batches rose from 717 to 945. The
changed batching is the likely cause of the higher settled routing BPE and of
more background work overlapping workload A. The lower total and peak RSS are
real, but accepting them would trade workload-A and routing-memory quality for
the load win. Treat this implementation as proof that the rotation allocation
edge matters, not as the final retained design.

## Remaining convoy and general replacement dependency

Whole-load block telemetry changed little below the lowest bandwidth threshold:
combined bandwidth below 1 GiB/s occupied 21.86 seconds in v2 and 22.37 seconds
in the candidate; the longest such sequence changed from 4.09 to 3.58 seconds.
The candidate reduced time below 2 GiB/s from 88.43 to 78.64 seconds, but did
not remove low-I/O episodes because a second dependency remains.

During the largest candidate foreground stop, inserts advanced by only 15,968
between 880 and 930 seconds. Most of that interval was a storage-saturated
deep merge. Inside its retirement tail, however, combined I/O fell below 1.5
GiB/s for 3.79 seconds and reached zero in multiple 250 ms samples. The log
reported repeated tier-0 output-ID waits, and later a tier-1 output-ID wait.
`CompactRuns` currently acquires its final destination bucket value before it
reads or writes an input byte. A deeper merge therefore withholds the next
level's value through route transfer, publication, and source retirement; the
blocked shallower merge has no data work it is allowed to issue, and the same
dependency propagates toward L0.

A general two-stage compaction removes that serial edge without expanding the
routable ID space. Claim a stable source cohort, merge it into uniquely named
provisional objects, fsync the data and a bounded routing-hash sidecar, and keep
the old inputs published. Once the deeper retirement releases a destination
value, bind the provisional output, install its saved hashes under that value,
publish metadata, and retire the inputs. One byte-bounded staged successor per
tier lets the I/O scheduler fill tail slack while preserving publication order,
recovery, route visibility, and the physical run cap. Provisional compaction
outputs are disposable after a crash because their old source runs remain
authoritative. Applying the same idea to L0 flushes additionally requires a
bounded read-visible staged fallback before large memtable reservations can be
released; retaining the full memtable would fill disk slack but would not free
foreground memory admission.
