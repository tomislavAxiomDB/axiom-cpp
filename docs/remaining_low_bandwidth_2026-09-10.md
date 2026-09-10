# V31: reduce remaining low-bandwidth work

Status: V31 regression/gate validation passed; the completed 2B run is diagnostic,
not an accepted performance baseline. Results and the V32 decision are below.
Baseline is committed V30, `e5666d5d5beb51d72e232b8a03c9f9121fc16bf4`.
Reuse its completed representative run; no new control is planned. The parent
objective remains better end-to-end throughput within the existing memory,
routing-quality, concurrency, and durability constraints.

## Retained V30 evidence

Run: `/mnt/nvme1/axiom-streaming-v30-parallel-flush-2b.20260910T161139Z.b7hMR4`.
Profile: `/home/ubuntu/axiom-profiles/axiom-streaming-v30-parallel-flush-2b.csMVGCDn`.
Full tracked EXIT0 at 2026-09-10 16:25:55 UTC, including post-calibration.
Parameters: 2B keys, 16 clients, zero cache, 608 MiB memtable pipeline, unchanged
geometry/governor settings. Native flushes use two lanes and four total writer
buffers, with one shared 8N-byte hash array.

| Metric | V30 |
|---|---:|
| Load | 666.880 s; 2.99904M inserts/s |
| Cleanup / load including cleanup | 6.31650 s / 673.19650 s |
| Worst INSERT | 21.96137574 s |
| User + system CPU | 10,745.50 s |
| Peak RSS | 3,654,696 KiB (3.48539 GiB) |
| Raw routing / routing plus fences | 9.791188416 / 10.729774548 bits/entry |
| Negative-query FPR / mean false candidates | 0.062394 / 0.064439 |
| Sampled below 1 / 1–3 / at least 3 GiB/s | 66.586119 / 250.727323 / 348.528038 s |

V30 improved load throughput by 11.83% and inclusive throughput by 11.86%
against retained V28b, with 5.01% more process CPU. It did not eliminate the
longest admission pause. All 2,457 successful flushes used two native lanes;
their emitted count reconciled to 2B. All 315 compaction profiles respected
their caps; settled routing debts were zero. The preceding 100M-load/1M-E gate
and 35 regression tests passed, with no scan/database/decode errors. These are
V30 results, not V31 validation.

### Corrected residual attribution

The analyzer now recognizes complete phase records prefixed by another
concurrent diagnostic. This corrects attribution, not performance: total low
time remains 66.586119 s. Disjoint, clipped intervals use the existing precedence
of merge production, routing drain, metadata, retirement, TRL relayout, then
flush phases and unclassified time. A selected label is not exclusive ownership
of all CPU or I/O within that interval.

| Category below 1 GiB/s | Seconds |
|---|---:|
| Flush production | 14.591200 |
| Flush routing | 14.463995 |
| Compaction routing drain | 12.759218 |
| Source retirement | 7.209048 |
| Unclassified | 6.824218 |
| Metadata | 3.241469 |
| Flush sorting | 3.175567 |
| TRL relayout | 2.340445 |
| Compaction production | 1.250509 |
| Other flush phases | 0.730449 |

The remaining flush-production lows have mixed causes. For 77 jobs spending at
least half their wall time in those lows, producer CPU consumed 67.6% of the
two-lane wall-time budget, page acquisition 20.2%, and witness waiting 5.8%.
These are whole-job, summed lane measurements, not exclusive interval CPU or
whole-process CPU. Representative snapshots show both CPU-active production
and writer-blocked counterexamples; central witness coordination is not the
dominant measured wait. Eliminating only 14.59 low seconds cannot yield a 5%
load gain: useful coverage must also extend into medium/high-bandwidth phases.

## Three bounded changes

### 1. Same-page native flush serialization

`src/flush_range_writer.cpp` bypasses the generic slice/rollover loop only when
padding is zero and the encoded record is **strictly smaller** than remaining
page space. It calls the unchanged record-start logic once, copies the two
canonical varints and borrowed key/value spans with guarded copies, then updates
the page position once. Exact boundaries, padding, spills, and SST rollover
retain the original path. Empty key/value spans remain valid.

Hashes, fences, page headers, witness attribution, ordering, and durability are
unchanged. There is no additional per-record storage, allocation, buffer, or
route operation. Benchmark records are 8-byte keys plus 134-byte framed values,
145 encoded bytes: about 27 of each 28 same-page records are geometrically
eligible. That is predicted branch coverage, not a measured throughput gain.

### 2. Integer, scratch-funded journal read parallelism

`include/streaming_route_batch_reader.h` considers every lane count from 2 to 8,
rather than only powers of two through 4. Physical block ranges do not require
power-of-two fanout. The greatest eligible count must fit the existing admitted
mutation scratch and available blocks. Lane zero borrows the journal's existing
read buffer; required scratch is
`(lanes - 1) * 65536 + (lanes + 1) * 4096` bytes.

Thus 7 lanes require 425,984 B and fit the typical 480,576 B allowance; 8 require
495,616 B and do not. Live destination arrays, map overlap, and duplicate debt
are not borrowable. Private read buffers die before mutation workspace is
allocated, so the reservation covers the maximum of the phases, not their sum.
The existing executor and exclusive journal extent remain: disjoint output
spans, all children joined, then one successful cursor commit; failure leaves
the cursor unadvanced. No extra workers, full-array copy, or cap increase.

### 3. Batch the shared HLL observation counter

`src/trl_map.cpp` retains identical per-register rank computation and atomic CAS
updates, but avoids one shared observation-counter `fetch_add` per key. The first
record still publishes its register and first observation through the scalar
path; remaining register updates are followed by one counter addition for the
rest of the batch. Empty-sketch detection therefore becomes nonzero as before,
and final observation counts, including duplicates, are exact. Intermediate
nonzero counter values are coarser; cardinality still comes from the registers.

Scalar/truncated-prefix recovery behavior, register representation, memory,
locks, and routing-transient bounds remain unchanged. For V30's 2B records in
2,457 flush batches, the corresponding batch-path counter operations would fall
from 2B to 4,914. This is a mechanical operation count, not a timing result.

## Validation and decision gates

Release build passed. All 35 selected regression/recovery tests passed in
8.76 s with AXIOM_TRLMAP_VALIDATE=1, including the extended page, funded-reader,
and HLL oracles. Logs: `/tmp/axiom-v31-low-bandwidth-build.log` and
`/tmp/axiom-v31-low-bandwidth-tests.log`. Analyzer self-test and shell syntax
check passed. Completed gate and diagnostic 2B observations are recorded below.

The old V30 2B database directory (286 GiB) was removed after checking tracked
EXIT0, user-manager inactive/MainPID0, and absence of runner/YCSB PIDs. Logs,
profiles and frozen engine are retained; the deleted database is not recoverable.

- Focused tests: `test_flush_range_writer` (independent physical-page oracle,
  alignment, boundaries/spills, witnesses, errors), `test_parallel_flush`
  (serial/parallel parity), `test_streaming_route_batch_reader` (integer funding
  thresholds, actual block/provenance round trips, tails, joins and failure), and
  `test_trl_flush_packed` (independent HLL register/count oracle, scalar/batch and
  truncated-prefix equivalence, concurrent observation, existing route bytes).
- Root-coordinated combined regression/recovery tests, then the existing 100M
  load plus 1M workload-E correctness gate. No agent-local benchmark or control.
- If the gate passes, one V31 representative 2B candidate with the same clients,
  cache, pipeline, geometry, and limits, including cleanup and full calibration.
  Compare with the existing V30 run, using the corrected analyzer for both.

Acceptance requires end-to-end improvement without shifting work into cleanup,
errors, quality loss, or memory/debt inflation. Record throughput, CPU, worst
INSERT, RSS, routing/fence bits per entry, FPR/false candidates, ledger/cap checks,
and the same phase-clipped bandwidth bins. A combined V31 result will not isolate
the contribution of each change. Neither local operation counts nor reduced
low-bandwidth time alone establish a win or resolve the disk-busy carry pause.

## V31 completed validation and diagnostic result

The correctness gate completed EXIT0 at 16:47:55 UTC:
`/mnt/nvme1/axiom-streaming-v31-low-bandwidth-gate.20260910T164703Z.3BaekC`.
Its 100M load took 25.9683 s (3.85085M inserts/s), and 1M workload-E operations
took 24.8684 s (40,211.7 ops/s). The 949,875 scans returned 47,942,557 items;
scan/database/decode errors were zero. This gate was slower than V30's gate.

The 2B **load-only** run is
`/mnt/nvme1/axiom-streaming-v31-low-bandwidth-2b.20260910T164838Z.xafbbO`;
profile directory:
`/home/ubuntu/axiom-profiles/axiom-streaming-v31-low-bandwidth-2b.K53xwNRg`.
Frozen binary SHA256:
`b1652b998b5e7e8a21532c4bf01a4cb8993d990cdfd343f64ec02e35f7aef1fd`.
Full tracked EXIT0 at 17:02:49 UTC, including post-calibration; the root agent
confirmed the user-manager service inactive with MainPID0.

At 16:57:05 UTC this run was explicitly marked `PROFILED_RUN_NOT_A_BASELINE`
before a 30-second CPU capture. Retain its observations and correctness checks,
but **do not accept the final throughput as a clean V30 comparison or a V31
core-performance win**. No redundant control was run.

| Metric | V31 diagnostic observation |
|---|---:|
| Load | 660.559 s; 3.02774M inserts/s |
| Cleanup / load including cleanup | 6.26908 s / 666.82808 s |
| Final reported INSERT p99 / maximum | 15.55 microseconds / 23.48810240 s |
| User / system / combined CPU | 8,080.06 / 2,234.59 / 10,314.65 s |
| Peak RSS | 3,563,352 KiB (3.39828 GiB) |
| Raw routing bytes / bits per entry | 2,435,404,064 / 9.741616256 |
| Raw fence bytes / bits per entry | 234,726,476 / 0.938905904 |
| Raw routing plus fences / bits per entry | 2,670,130,540 / 10.680522160 |
| Physical routing / fences / combined bits per entry | 10.475612032 / 0.960205504 / 11.435817536 |
| Negative-query FPR / mean false candidates | 0.062612 / 0.064670 |
| Sampled below 1 / 1–3 / at least 3 GiB/s | 61.743529 / 247.977026 / 349.800609 s |

Latency values are the final reported HDR summary, not independently recovered
request timestamps. The FPR probe used one million negatives. Physical routing
is 2,618,903,008 B; adding physical fence/metadata accounting gives 2,858,954,384 B.
Raw and physical numerators are deliberately separate, and all BPE figures above
mean **bits** per entry. Geometry and scheduling cadence can change final quality;
there is no isolated quality-identical performance comparison here.

The existing analyzer covers 659.521164 s, missing about the first 1.04 s.
Average sampled read/write bandwidth is 1.326813/2.211668 GiB/s, with 15.589
process cores and 72.806% device busy. Low time is 61.743529 s versus V30's
66.586119 s; its components include flush production 13.010315 s, flush routing
12.573527 s, drain 12.399594 s, retirement 7.496985 s, and unclassified 6.414937 s.
These remain diagnostic measurements. Pre/post mixed fio calibration was
3,394.1/3,380.5 MiB/s (read/write 135.3/3,258.8 and 122.4/3,258.1 MiB/s).
Do not interpret that mixed calibration as the sequential merge ceiling.

### Final integrity and native-producer comparison

All 1,469 memory-ledger rows have 305 fields. There are zero memtable-cap
violations, zero physical RSS/VA reconciliation gaps, and exact
allocation-minus-deallocation balances in all six recorded heap families.
Peak memtable reservation is exactly its 637,534,208 B cap. All 315 complete
route-profile records respect their individual transient limits; maximum route
peak is 154,905,139 B. Four records contain interleaved diagnostics and were
read through their complete terminal field, not discarded as malformed lines.
Read-fill maximum fanout is 7 for 274 profiles, 8 for 40, and 4 for one.

At settlement, logical and physical route counts are exactly 2B. Duplicate,
staging, retirement, migration, route-scratch, map-debt, map-transient, total
route-gate, memtable-reservation, and compaction-workspace/pending debt are all
zero; all seven accounting stability flags are one. All 2,444 successful flushes
have valid two-lane native summaries, reconciling to exactly 2B snapshotted and
emitted records. Recorded WAL/read/decode error counters are zero. The load-only
run does not substitute for the gate's actual scan correctness coverage.

| Native producer measurement | V30 | V31 diagnostic |
|---|---:|---:|
| CPU nanoseconds per emitted record | 375.7597 | 359.7764 |
| Sum of producer-job wall seconds | 657.2987 | 643.8434 |
| Summed page-acquisition seconds | 438.3971 | 446.5049 |
| Summed witness-wait seconds | 69.1307 | 69.7153 |

Full-run native producer CPU per record is 4.25% lower, unlike the short gate's
5.10% increase. Matching 653,504-record jobs gives 351.5884 versus 336.7838 CPU
ns/record; matching 1,310,256-record jobs gives 409.3539 versus 395.7791.
Equal size does not guarantee equal shard fan-in or concurrent work. Producer
CPU excludes the caller's witness work, and summed job wall/waits are not
exclusive process elapsed time. These results do not isolate the copy fast path
from the other V31 changes or profiling disturbance; it remains an unproven
individual optimization, not an independently measured win or regression.

### Captured migration fallback and V32 decision

Capture: `/home/ubuntu/axiom-profiles/axiom-v31-routing-cpu.u9Ek8Gbn/perf-stacks.txt`;
20,808 `cycles:u` samples at 49 Hz, weighted by each recorded event period.
Monotonic-to-Unix alignment uses the existing sampler's paired clocks. Disjoint
phase precedence and 250 ms bandwidth averages are the same as above.

Only 0.244681 s of low-I/O flush routing is captured: 171 samples overall,
including 41 flush-thread samples. Clients account for 63.39% of sampled cycles;
this is not the earlier uncaptured one-second stalled-client window. Average
process CPU is 14.02 cores, bandwidth 0.844 GiB/s, and device busy 27.73%.
Within flush-thread cycles, `PutHashBatchSection` is 89.29% inclusive and
`InsertFromHash` is **80.53% inclusive** (65.24% self). Direct-function work
without Section is only 3.59%, including any inline flush radix work.

The decisive stack at artifact line 219448 is TID 1326277, monotonic
2058398.621813, period 21,005,838:
`InsertFromHash -> PutHashBatchSection -> PutHashBatchDirect -> PutHashBatch ->
FlushSortedRanges`. Runtime caller IP `0x582e457f8b20`, ELF address `0xdbb20`
(load bias `0x582e4571d000`), resolves to `src/trl_map.cpp:9822` in frozen V31.
Disassembly at `0xdbb1b` calls `InsertFromHash` and returns at `0xdbb20`.
This proves the **post-RCU migration-deferred replay**, not the separate
allocation-failure fallback. The representative piece is Unix
1789059472.064872–1789059472.250603 inside bucket-8's 321.402 ms route phase;
dominant mutation TIDs are 1326277 and 1343684/1343685/1343686.

Low compaction drain is different: 1.486305 captured seconds, 1,352 samples,
17.46 process cores, and 24 balanced route TIDs owning 95.34% of cycles.
Within those route cycles, destination insertion is 39.51%, source mutation
30.70%, sorting 21.82%, and partitioning 4.06%. It is not a single serial worker.

Address-level follow-up identifies additional scalar waste: nine of the 21
`InsertFromHash` self samples land in the unconditional `contBefore` loop at
frozen V31 lines 13774–13782. Their period sum, 636,368,852, is 43.21% of that
function's self cycles, 35.00% of its inclusive cycles, and 28.19% of captured
low-window flush-thread cycles. Representative ELF IPs are `0xd8505` and
`0xd8507` (line 13780); the remaining self samples are at lines 13694–13728.
V32 also makes this pre-reallocation check conditional on `willRealloc`, retaining
it for actual reallocations. These percentages describe the small captured
window, not an extrapolated whole-load saving.

V32 therefore targets chunk-batched insertion for migration-redirected flush
routes rather than merely increasing flush fanout. Its implementation and tests
are in progress under root coordination. Required invariants remain bounded RCU
grace periods, authority revalidation, lock order, exact route order/counts,
source visibility, and unchanged TRL representation and transient limits.
V32 correctness, gate, and representative performance acceptance remain pending;
V30 remains the clean performance reference.
