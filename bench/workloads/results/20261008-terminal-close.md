# Active-compaction Close and latency evaluation — 2026-10-08

The native 1B comparison and recovery checks passed. Steady mixed throughput was
**19,531.1 commits/s**, 2.023× the retained
RocksDB control, and +0.342% against the accepted latency candidate.
**Healthy fast-close cancellation is not accepted as a net performance improvement:**
it stops active maintenance but discards unfinished output. On 2026-10-08 the user requested committing the current tested implementation
with this measured cost disclosed, then continuing principled investigation.
This commits the behavior without claiming a net performance win. The measured
baseline was 7b391e8. M3–M8 is not complete.

## Comparison and scope

Packet: `/mnt/nvme1/axiom-relational-terminal-close.20261008.013003`. Reused completed RocksDB packet
`axiom-relational-mixed-progress.20261007.194650`; no new control run.
Accepted Axiom latency candidate: `axiom-relational-mixed-latency.20261007.224243`.
Original Axiom comparison: `axiom-relational-mixed-progress.20261007.194650`.

Fresh 999,561,142 entries: 941,901,142 table/queue and 57,660,000 secondary entries.
1,922 warehouses × 10 districts; 3,000 customers/orders per district, 100,000 items
per warehouse, 10 order lines; 128-byte nonempty values and empty index values.
Sixteen mixed callers, 45/43/4/4/4 NewOrder/Payment/OrderStatus/Delivery/StockLevel,
seed 20261007, 600-second recorded warmup plus 1,800-second measurement, one-second
samples. Delivery covers one district; this is TPC-C-style, not a compliant score.
All warmup and slow windows are retained.

The validated configuration stayed unchanged. Profile SHA256
`bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234`.
Axiom uses glibc, direct raw `/dev/nvme2n1` first 2 TiB, adaptive 32 shards,
608 MiB pipeline, flush/sort 8, compaction coordinators 4/partitions 2,
K=8, FPR target 0.05, routing 24/lookahead 8/fill .785, paced maintenance,
64 KiB cache floor with pipeline sharing ON, WAL OFF. RocksDB uses its existing
9.11.2 jemalloc/filesystem-NVMe1 profile, 128 MiB×8 write buffers, background 16/
subcompactions 4, 64 KiB cache, no compression and WAL OFF. Different established
storage/allocator/memory profiles remain a comparability limitation; this is
aggregate system throughput, not an isolated algorithm or per-core comparison.

| Engine/source | Warmup commits/s | Measurement commits/s | All 40-minute commits | Close s | Reopen s |
|---|---:|---:|---:|---:|---:|
| Axiom current draft | 17,929.7 | 19,531.1 | 45,913,993 | 0.868886 | 42.474980 |
| Axiom accepted 224243 | 20,560.3 | 19,464.7 | 47,372,762 | 0.601174 | 43.839964 |
| RocksDB retained 194650 | 10,725.2 | 9,654.1 | 23,812,856 | 0.151472 | 0.540538 |

Measurement completed 35,156,138 commits and 26,814 conflicts in 1,800.004558 s.
Warmup completed 10,757,855 commits in 600.003583 s. All-interval throughput was
19,130.8/s: **-3.079%** against the accepted candidate's 47,372,762 total
commits. The slower warmup is a regression, even though measured throughput is
nearly unchanged. Load took 377.698 s at 2,646,455.8 inserts/s, versus the accepted
candidate's 356.959 s; load duration increased 5.81%.

## Latency and slow intervals

All-attempt mean / histogram p99 upper bound, milliseconds:

| Type | Axiom current | Axiom accepted | RocksDB retained |
|---|---:|---:|---:|
| new-order | 0.662 / 1.868 | 0.662 / 1.999 | 2.523 / 7.340 |
| payment | 0.239 / 0.868 | 0.243 / 0.967 | 0.295 / 1.049 |
| order-status | 1.517 / 4.456 | 1.528 / 4.588 | 1.770 / 4.981 |
| delivery | 1.554 / 4.456 | 1.589 / 4.588 | 1.940 / 5.243 |
| stock-level | 7.367 / 18.874 | 7.349 / 18.874 | 6.117 / 29.884 |
| All | 0.818 / 8.389 | 0.821 / 8.389 | 1.656 / 7.733 |

The earlier StockLevel tail gain remains: p99 18.874 ms versus original 33.030 ms,
with overall p99 8.389 ms versus original 9.175 ms. StockLevel mean remains worse
than RocksDB (7.367 versus 6.117 ms), and overall p99 remains worse (8.389 versus
7.733 ms). Current maxima, ms: NewOrder 49.131, Payment 47.298, OrderStatus 27.047,
Delivery 53.562, StockLevel 63.457. Several maxima still exceed the original Axiom
and RocksDB values; do not describe a uniform latency win.

Minimum one-second throughput was 5,908.8/s, with zero
zero-throughput intervals. Minimum measured rolling 60 seconds was
8,744.0/s, median
19,940.4/s.
The large early measurement dip overlapped compaction: a 40-second telemetry
window used 13.18 CPU cores, read 5.579 GB/s and wrote 2.890 GB/s. It is distinct
from the earlier near-idle ~21/s dependency failure. All intervals remain in
`mixed-timeline.csv`.

## Close: real bounded response, discarded progress

Main Close took **0.868886 s with an active producer**. Bucket-49 started at
monotonic 1836201759756000 ns. The stop receipt at 1836219963462647 ns reports
`compactions=1 active-work=1 io-errno=0`; joined receipt 1836220066657819 ns reports
`routing-requires-reopen=1`. Stop-to-join was 0.103195 s; total raw Shutdown to
joined was 0.149600 s. Timed public Close includes database/routing destruction.
This is an active-maintenance observation, unlike the previous 0.601 s quiet
Close. It must not be presented as a paired 22.732→0.869 s speedup.

Reopen took **42.474980 s**, rebuilding 1,360,379,465 hashes from 3,556 files.
It skipped 419 uncommitted SSTs and reclaimed **841 orphan files / 26,708,790,659
bytes**. These are completed portions of the abandoned output, not deleted user
records. The source runs remain authoritative. The same unfinished merge work
can be repeated after reopen; a short Close alone does not establish less total
work.

Final Close took **0.858640 s**, again with `compactions=1 active-work=1` and a
0.131045 s stop-to-join interval. The read-only final catalog still contains
**635 bucket-50 files / 20,392,200,545 bytes**, with no committed
bucket-50 metadata. These files await ordinary recovery cleanup. They are
retained as evidence, not silently excluded from storage cost. Raw free space is
606,031,839,232 bytes. No production data or original root was deleted.

The existing durable-fragment handler explicitly excludes inline route transfer
(`src/compaction.cpp`, `progressive_fragments`). Streaming whole-level transfer
mutates routes under a different ownership protocol and keeps full sources as
its recovery witness. Simply enabling the other handler or publishing unfinished
output would violate that contract. Preserving and continuing streaming progress
needs a durable partition/source resume protocol; it is additional implementation
work, not a configuration switch. The measured alternatives remain:

1. Accept bounded healthy Close with the measured discarded/repeated work.
2. Keep draining admitted merges, and implement durable streaming resume before
   accepting fast healthy Close.

The repository's `AGENTS.md` requires rejecting an apparent win that moves cost
into cleanup, recovery or another phase. This candidate is therefore **functionality
PASS, repeated-maintenance cost unresolved**, rather than an accepted net win.
The terminal handling of actual persistent I/O errors remains separately qualified.

## Resources and full cost

Current peak RSS 3.547390 GiB versus accepted
3.483540 and RocksDB 5.603531; sampled mixed CPU
8.600 versus 8.706/3.654 cores.
Mixed read/write bytes 1,531,260,964,864 /
472,036,110,336. Full process through final Close read
2,615,858,053,120 bytes and wrote 1,183,384,211,456 bytes. These include validation,
reopen and discarded output, but not future repeated compaction; lower observed
I/O is not evidence of lower maintenance cost.

End-of-mixed physical routes 1,360,182,606, routing bytes
1,565,867,888, BPE 9.209751
excluding fences (accepted 9.023576). Duplicate route entries, stale probes,
snapshots, obsolete-file bytes and reclamation errors were zero at that observation.
Observed false probes 36,436,707; independent negative-query FPR was
not measured. Shared raw-pool peak 1,685,179,072,512 bytes
includes retained databases, not only this arm. No allocator, capacity, worker,
cache, FPR, geometry or storage tuning was performed.

## Qualification, operational limits and lifecycle

Core vsjpx0u1 passed 61/62, including full scan; its sole obsolete final-tier-layout
assertion was replaced with final memory flush, zero memory owners/reservations,
joined workers and the unchanged full reopen model. Final delta52iej0dg passed
20/20, including both 12,582,912-key active-route error/healthy cases, plus four
finite metadata and four finite data I/O failures that recovered. This is combined
evidence, not a relabeling of the original 61/62 gate. Workload gate_dzi5hhh passed
both engines' counted/timed models, histories/reopen, production preflights,
diagnostic continuation and runner/stop safeguards.

Persistent I/O-refusal tests prove per-owner retry wakeup, sticky Close error,
other-database independence, draining submitted work before credits/buffers free,
retained unpublished WAL bytes, and full bounded tombstone/empty-value recovery.
WAL coverage is checksummed and captured before sealing from completed sequences;
startup refuses uncovered/truncated logs read-only. General WAL entry replay,
WAL-own error hardening and general background error/resume APIs remain deferred.
This is not a complete M7 or crash/power-loss qualification.

Representative loaded/updated/reopened checks passed exact aggregate counters plus
10,000 relation samples. It was not a full billion-entry scan or complete History
check; bounded fixtures provide full model/history coverage. Native exit0,
tracked service inactive/dead/MainPID0, sampler/supervisor/watch drained, and raw
permissions restored to root:disk660. Completion integrity verified all465 packet
manifest files,395 qualified source files and14 dynamic libraries. No stop request,
new control, pool format, root replacement during this run. The subsequent commit was requested by the user.

Separate authorized reclamation completed earlier: 676,740,464,640 raw-pool bytes
plus 162,440,600,924 filesystem bytes = **839,181,065,564 bytes**. Other catalog
nodes, original data, result logs and provenance were retained. The earlier
accepted latency/global-free result remains documented in `20261007-latency-close.md`.
