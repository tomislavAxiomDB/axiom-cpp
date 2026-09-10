# V30: parallel production inside a funded flush

Parent objective remains the152s below1GiB/s in V28b, especially its100.8s of
flush production. V29 reduced low time to138.4s but load improved only0.9% with
higher CPU/RSS and a changed final FPR. It is retained as evidence, not declared
the solution. V30 is unverified until the existing gate and a candidate2B load.
No new control run is authorized or required.

## Dependency change

The existing shared flush-sort pool first collects/sorts each immutable shard.
Maximum key length is reduced during that original collection loop, without a
second record pass, copied snapshot, additional barrier or new sorting thread.
The largest shard's median determines a lexicographic split; lower_bound on
each snapshot assigns every copy of an equal key to the same lane. Refuse
imbalanced splits (either side below one quarter of input count).

Two tasks then use that same bounded pool to merge borrowed snapshot slices
and serialize their independent SST streams. Each owns two page-writer buffers:
total4*pages_before_flush*4096 remains unchanged. There are two asynchronous
writer threads rather than one per funded flush; actual thread RSS/CPU must be
measured, not represented as a guaranteed zero-cost addition. No global drain
or compaction-pool dependency is introduced. Each lane drains only its writer.

The original flush caller becomes the sole witness consumer. Two fixed slots
hold borrowed hash spans, not copied batches or an unbounded queue. At a sealed
SST each producer waits for its own witness ACK. Cancellation cannot release a
span still being read by that callback. One raw/compressed SST witness exists
per flush, as before; the other lane may keep producing pages meanwhile.

After both lanes finish, the caller stitches their private metadata in key
order, compacts any dedup gap within the ONE8N hash allocation, and makes ONE
PutHashBatch call. Thus the routing batch count, TRLMap representation, K/FPR
policy, source-read fencing and routing transient gate do not change.

## Memory accounting and fallback

Native selection requires a nonnull TRLMap and at least65536 snapshot entries;
otherwise the original serial path remains. Hash storage default-initializes
without zero-faulting discarded duplicate capacity. There is no new N-pointer
snapshot, second N-hash array or per-SST staging hash vector.

The deleted512KiB segment-hash staging funds additional per-lane codec/cursor
controls. Preflight bounds vector growth, parsed restart slices, offsets,
payload/output overlap and the temporary SharedFence copy using actual maximum
key length, chunk size and shard count. Unusual cases exceeding the allowance
fall back **before any output/state change**. A separate conservative bound
covers output-vector assembly backing overlap after producer workspaces die.
Final arrays reserve exact combined sizes; moved source capacities are freed
promptly. Compressed fence payloads move/share without rebuilding or copying.

The shared authoritative metadata writer has a1MiB streaming buffer. Release
the entire8N hash allocation before invoking it; at minimumN, that allocation
plus the removed512KiB staging funds the buffer. Producer buffers/workspaces
have already been destroyed. This is phase-bounded funding, not a larger cap.
Permanent metadata/SST seam changes and measured peak RSS remain acceptance
metrics; these implementation bounds do not promise identical sampled HWM.

## Format, publication and failure invariants

- Lanes emit the existing page/varint/padding/restart-fence format. Physical
  SST IDs occupy disjoint bounded blocks; logical chunk/bitmap page addresses
  use actual SST ordinals, not those sparse IDs. Short nonfinal SSTs gain only
  invalid bitmap bits, never64MiB of physical zero padding.
- Dedup chooses the highest sequence across all shards; equal keys cannot
  cross the range boundary. Borrowed arenas outlive tasks, witnesses and routes.
- A hash belongs to the SST where its record **starts**. This also corrects
  the old edge case where alignment padding rolled to the next SST after the
  hash had already been assigned to the preceding SST. Spill continuations do
  not change ownership; empty SSTs get valid empty witness frames.
  The strict rollover oracle reproduced the old serial error at its SST
  boundary. The serial fallback now defers only the per-SST append to the
  existing post-padding begin_record callback; whole-flush hashing is unchanged.
- Every SST write drains and fsyncs before its witness ACK. Only then can the
  shared existing metadata writer publish the complete authoritative image.
  Pending-flush fencing, live metadata publication, WAL retirement, reader
  drainage and reservation release remain with Database.
- Queue admission is transactional. Callbacks cancel peers on every exception,
  including std::function construction before entering the witness consumer.
  All tasks join before caller state disappears. Writer destruction precedes
  fd closure, including error paths; O_EXCL never truncates another lane's file.
- An unsuccessful Database flush now fails closed with WALs retained, rather
  than silently recycling the unpublished input image as the old error path
  did. A public low-level flush still reports its error to its caller.

## Verification

New fixtures cover bounded executor concurrency/rollback, fixed witness-slot
lifetime under cancellation, serial/parallel duplicate/order/scan equivalence,
page and64MiB boundaries, sparse physical IDs, exact witnesses and real routing
replay/restart reads. Existing scan, routing-memory and crash-recovery tests
remain required. End-to-end gate/run results and frozen identity follow after
validation. Compare V30 against both retained V28b and completed V29, including
load+cleanup, stalls, phase bins, CPU/RSS, routing/fence memory and FPR.

The first focused run passed6/7 fixtures; the new database-restart fixture
aborted because its test setup omitted layout.meta. It now boots and shuts down
a real empty database before writing the direct flush fixture, then reopens
with identical geometry. This repairs the fixture rather than fabricating a
layout or allowing recency fallback to conceal failed routing replay. The
resulting exact witness check then exposed the serial boundary bug above.

Final Release build succeeded; all35 selected tests passed in9.27s with
AXIOM_TRLMAP_VALIDATE=1, including strict serial/native rollover witness checks.
Logs: `/tmp/axiom-v30-parallel-flush-final-build.log` and
`/tmp/axiom-v30-parallel-flush-tests.log`.
Frozen engine packet: `/mnt/nvme1/axiom-streaming-v30-parallel-flush-engine.o3aEGg2C`.
Binary SHA256: `54f03a1cba42a9ce8dcef802162f79c0cb52ae9f4128de1e75ee52f4d1614423`.
Base commit remains8519859; the packet captures all modified/new source and
test files without committing the unverified performance candidate.

## Completed gate and representative result

The gate completed EXIT0 at2026-09-10T16:09:59Z:
`/mnt/nvme1/axiom-streaming-v30-parallel-flush-gate.20260910T160909Z.uE2aJd`.
100M load24.4196s/4.09507M inserts/s;1M workloadE24.2907s/41168ops/s;
949858scans/47962853items, all scan/database/decode errors0. Peak RSS888264KiB.
All183 ledger rows have305 fields; no cap or reconciliation breaches; settled
100050142 routes reconcile exactly with125 successful flushes (124 native plus
one small serial fallback). All18 merge profiles respect their transient caps.

2B run: `/mnt/nvme1/axiom-streaming-v30-parallel-flush-2b.20260910T161139Z.b7hMR4`.
Profile: `/home/ubuntu/axiom-profiles/axiom-streaming-v30-parallel-flush-2b.csMVGCDn`.
Unit: `axiom-ycsb-range-e-streaming-v30-parallel-flush-2b-20260910T161139Z.service`
in the **user** systemd manager. Launched16:11:39UTC, runner1277369/YCSB1277656.
Full tracked EXIT0 at16:25:55UTC; independently inactive/MainPID0 under
`systemctl --user`. No builds, tests or executable changes during either run.

Same16clients, zero cache,608MiB pipeline and all existing geometry/governor
settings. Pre/post mixed calibration3394.8/3392.2MiB/s, comparable with retained
V28b3395.5/3375.8 and V293391.6/3378.8. Solo-read calibration varied more;
do not present the mixed calibration as the sequential compaction ceiling.

| Metric | V28b | V29 | V30 |
|---|---:|---:|---:|
| 2B load seconds | 745.795 | 738.981 | 666.880 |
| Load M inserts/s | 2.6817 | 2.70643 | 2.99904 |
| Cleanup seconds | 7.23054 | 8.58619 | 6.31650 |
| Load plus cleanup seconds | 753.02554 | 747.56719 | 673.19650 |
| Worst INSERT seconds | 23.20288973 | 21.77682637 | 21.96137574 |
| User + system CPU seconds | 10232.44 | 10637.16 | 10745.50 |
| Peak RSS KiB | 3645604 | 3727140 | 3654696 |
| Sampled seconds below1GiB/s | 152.259429 | 138.433093 | 66.586119 |
| Sampled seconds at1–3GiB/s | 261.988116 | 267.230122 | 250.727323 |
| Sampled seconds at least3GiB/s | 330.513557 | 332.280274 | 348.528038 |
| Flush-production seconds below1GiB/s | 100.817408 | 88.543261 | 14.591200 |
| Negative-query FPR | 0.061115 | 0.066098 | 0.062394 |
| Mean false candidates | 0.063080 | 0.068403 | 0.064439 |

Versus V28b: load throughput+11.8335%, inclusive+11.8582%, CPU+5.0141%.
Peak RSS3.4853897GiB is8.8789MiB higher (+0.2494%), not literally identical;
the configured memory cap and TRLMap representation/transient bounds did not
change. V30 is10.8117% faster than V29 on load and11.0474% inclusive.
Final layout/FPR varies with concurrent cadence; there is no FPR-policy change
and this should not be labeled a bit-for-bit quality-identical comparison.

Total low-I/O time fell85.673310s (56.27%); the selected flush-production
component fell86.226208s (85.53%). Medium time also decreased while high time
increased. This is a measured throughput improvement, not merely low-to-medium
redistribution or unfinished work shifted into cleanup.

### Why the longest pause remains

The final21.96137574s maximum first appears at320s, after an unchanged key count
at300/310s. It closely matches bucket34's420.398M-key exact carry (15 inputs,
source tier2 plus upstream tier1). Its producer lasts20.510s at6.177GiB/s,
97.21% device busy, mean queue26.06 and12.21 process cores; none of that producer
interval is sampled below1GiB/s. Drain0.459s, metadata/publication0.517s and
retirement0.751s follow. Flush production pauses22.406s across the held tier
claims. Individual request timestamps are not logged, so this is strong phase
correlation rather than exact request-level attribution.

This separates the resolved frequent CPU-bound flush windows from the still
long disk-busy carry admission pause. More flush producers cannot admit work
through a tier claim or eliminate that carry's physical I/O. The remaining
tail/admission mechanism is not claimed solved by V30.

### Final accounting and remaining work

All315/315 compaction profiles parse and respect their own transient caps;
largest observed route peak152014382B. All1410 memory-ledger rows have305 fields,
no memtable-cap or RSS/VA reconciliation violations, and exact heap allocation
balances. Settled logical/physical routes are exactly2B, all live duplicate,
staging, retirement, migration and workspace debts are zero, and all seven
stability flags are1. Every one of2457 successful flushes used two native lanes;
their summaries reconcile to exactly2B snapshotted/emitted records.

Settled raw routing2447797104B =9.791188416 bits/entry; raw routing plus fences
2682443637B =10.729774548 bits/entry. Physical routing10.5182592 bits/entry and
physical fences0.959891648 bits/entry. These are **bits**, not bytes, per entry.
The field-name abbreviations BPE in the tables likewise mean bits per entry.
The full-load sampler covers665.84148s, missing about the first1.04s. Average
combined bandwidth3.495086GiB/s,16.101 process cores and71.987% device busy.
Sampled traffic2327.173GiB is about1.3% more than V28b; the gain comes from faster
execution rather than less total sampled I/O.

| Remaining disjoint category below1GiB/s | Seconds |
|---|---:|
| Flush production | 14.591200 |
| Flush routing | 14.463995 |
| Compaction routing drain | 12.759218 |
| Unclassified | 6.824218 |
| Source retirement | 7.209048 |
| Metadata | 3.241469 |
| Flush sorting | 3.175567 |
| TRL relayout | 2.340445 |
| Compaction production | 1.250509 |
| Other flush phases | 0.730449 |

Post-checkpoint parser correction: complete phase records may be prefixed by
another concurrent diagnostic. Matching complete records anywhere in the log
recovers nine selected records and yields the category values above. The total
66.586119 low seconds and the load/CPU/RSS/bandwidth results are unchanged;
this is corrected attribution, not an additional performance improvement.

At the user's request, checkpoint V30 before changing these remaining regions.
The next parent objective is to reduce the residual low-bandwidth time, using
the existing complete V30 run as the new baseline, never a redundant control.
