# V22/V23: reduced routing work and funded inner parallelism

V23 was committed as `82ca236`. V24 subsequently became the verified working
baseline; see `elastic_routing_handoff_2026-09-10.md` for its completed 2B result.
The historical comparisons and V23 evidence below remain unchanged.

## Accepted baseline and authorization

The user requested a safe commit of V21, then implementation of the measured
routing work reductions. Commit `e45c02b` on `perf/v21-verified-2b` preserves
the complete tested source, tests and benchmark tooling. Its 40 non-document
diff sections exactly matched the frozen V21 source packet before commit.
V22 changes were carried into `perf/v23-funded-route-lanes`. The user requested
a safe commit of the completed V23 result before further optimization.

V21 was the committed performance reference: 2B inserts in 887.172 seconds,
2.25435M inserts/s, 7.86621 seconds cleanup, 3.472019 GiB peak RSS. See
`exact_carry_lookahead_2026-09-10.md` for full quality and configuration.
The completed V21 database alone was removed after confirming EXITED/0,
PIDs 882502/883115 absent, service inactive/unloaded, and the exact directory
identity. All source, binaries, logs and profile samples remain retained.

## Measured question

The last V21 carry (`bucket-32`) processes 428,988,576 output records from
15 runs and 62,755,454,976 SST input bytes. Producers take 24.414110 seconds;
remaining routing takes 10.365708 seconds. Overlap-weighted 250 ms samples
show producer R/W 2569.5/2806.0 MiB/s and 10.87 process CPU cores; routing tail
R/W 260.4/7.2 MiB/s and 8.54 cores. These are device-wide I/O counters, not
per-job counters or a claimed hardware maximum.

The source classifier scans 15 provenance positions per output record even
without any stable or deferred source. Producer scattering reports 27.30
aggregate worker-seconds plus 27.83 worker-seconds of append-lock wait.
These are non-additive wall timings across workers, not extra elapsed time.

## Candidate and invariants

1. The ordinary no-stable/no-deferred path counts provenance population rather
   than individually inspecting every source position. Common one/two-byte
   masks use one popcount per record. Arbitrary widths, aliases, exact source
   multiplicity, ignored padding during classification, downstream malformed
   padding validation and checked totals remain supported. Stable/deferred
   classification is unchanged. No per-record allocation is added.
2. Bulk journal append copies the already complete provenance directly, groups
   invariant checks, and updates each physical block's cumulative producer
   maximum once per append portion. Physical block boundaries, automatic seal
   timing, record order, direct-I/O buffers and output frontier dependencies
   are identical to scalar append. The bulk API is restricted to unordered,
   producer-aware journals, its actual production caller.
3. A producer tries other hash domains when a domain is busy, then completes
   missed domains with blocking acquisition. Every domain is visited once
   successfully; there is no spin loop, new queue, thread or I/O buffer.
   A 32-byte pending bitmap fits the existing 4 KiB producer control allowance.
   Cross-producer interleaving may change, but per-producer/domain order does
   not. Append mutexes are released before taking the route admission mutex.

Journal writes still occur under their own domain's append ownership. This
candidate hides some such waits behind useful independent appends and reduces
lock-held CPU work; it does not claim to remove all domain serialization.
Route visibility, recovery from durable sources, RCU lifetimes, TRL geometry,
FPR policy and the global transient routing-memory gate remain unchanged.

## Repeated destination passes: bounded decision

The first 64 domain batches insert 228,620,288 routes while widening all
1,048,576 destination parents containing 915,729,456 resident routes. The
remaining 200,368,288 newcomers produce 2,097,152 ordinary child replacements,
strongly indicating a second broad pass over approximately 1.144B resident
entries. That resident-visit count is inferred, not directly logged.

Simply using 128 whole hash domains would avoid much repeated replacement,
but each domain receives keys from nearly every lexicographic producer range.
Its target batch would become ready near producer completion, losing the
42 batches that overlapped production in V21. This is a real completion
dependency, not free coalescing. A hypothetical 3-buffer/8-inner-lane policy
could preserve worker parallelism under the exact gate, but cannot preserve
early availability of complete hash domains. V22 deliberately retains the
existing batching and overlap while reducing work on that schedule.

## Validation and performance

New tests exhaust all 65,536 two-byte masks, random widths up to 129 inputs,
unaligned buffers, read-only input and mixed-multiplicity 15-source relocation.
Journal tests compare scalar/bulk bytes, block accounting and exact cumulative
frontier behavior at interior thresholds; test manual partial seals, wide
masks, mixed concurrent scalar/bulk appenders and exactly-once ready-first
traversal when one or every domain is busy.

Coordinated build/test logs are `/tmp/axiom-v22-routing-{build,final-build,
final-tests}.log`. The first build invocation named the CTest-only streaming
crash variant as a build target, so it stopped after building the other named
targets. Its actual shared executable and scan executable were then explicitly
rebuilt before the final correctness suite. Only the final suite is used for
the complete candidate gate.

The existing V21 run is reused, not rerun. Representative results follow;
source inspection and focused tests alone are not performance evidence.

### Correctness gate and representative run completed

Final 11-test suite passed in 9.79 seconds, including rebuilt ordinary/streaming
crash recovery and scan executables. The frozen V22 packet is
`/mnt/nvme1/axiom-streaming-v22-routing-engine.y9XETZTM`; engine SHA-256:
`0d8cf8f8145d174b202632d19df611ee49afe51cc6e4b8458a599d5260255bdc`.

Gate `/mnt/nvme1/axiom-streaming-v22-routing-gate.20260910T060932Z.kOMNqH`
finished EXITED/0 at 06:10:34 UTC. Runner 926962 and YCSB 926968 were gone.
100M load: 36.3726 seconds, 2.74932M inserts/s. Workload E: 1M operations in
24.7011 seconds, 40,484.1 ops/s; 950,112 scans and 47,986,522 returned items,
with zero scan/database/decode errors. Cleanup 1.33171 seconds; peak RSS
843,196 KiB; CPU 452.09 user +116.93 system seconds. Negative-probe FPR
0.045258, mean false candidates 0.046331. This short gate is not the
representative performance comparison.

Representative run launched at 06:11:17 UTC:
`/mnt/nvme1/axiom-streaming-v22-routing-2b.20260910T061117Z.0RHUPR`, unit
`axiom-ycsb-range-e-streaming-v22-routing-2b-20260910T061117Z.service`.
Configuration matches V21: 2B load-only, 16 clients, cache 0, 608 MiB memtable
pipeline, exact-K on, full-plus-full off, light 250 ms sampling, 90 s pre/post
calibration. No builds, tests or production edits run during measurement.

The full tracked service finished EXITED/0 at 06:29:06 UTC, including cleanup,
profiling and post-calibration. Runner 928219 and YCSB 928417 were gone. Profile:
`/home/ubuntu/axiom-profiles/axiom-streaming-v22-routing-2b.CsVxUn4y`.

| Metric | V21 committed reference | V22 |
|---|---:|---:|
| Load seconds | 887.172 | 878.685 |
| Load inserts/s | 2.25435M | 2.27613M |
| Cleanup seconds | 7.86621 | 7.89973 |
| Load + cleanup seconds | 895.03821 | 886.58473 |
| User / system CPU seconds | 8775.89 / 2269.05 | 8138.67 / 2280.89 |
| Total CPU seconds | 11044.94 | 10419.56 |
| HWM KiB / GiB | 3640676 / 3.472019 | 3627552 / 3.459503 |
| Raw routing bytes / BPE | 2408825744 / 9.635302976 | 2419114640 / 9.676458560 |
| Raw routing + logical fences bytes / BPE | 2643436461 / 10.573745844 | 2653508665 / 10.614034660 |
| Negative-probe FPR | 0.063518 | 0.063470 |
| Mean false candidates | 0.065651 | 0.065599 |
| Maximum insert latency seconds | 28.82325709 | 28.16894566 |

Measured load throughput is +0.97%; cleanup-inclusive throughput +0.95%.
CPU work is -5.66%, HWM -0.36%, raw routing bytes +0.43% in the same memory
class. The small end-to-end difference is not claimed as a large/noise-free
speedup. The targeted work reductions are retained as the foundation for V23;
V21 remains the committed reference and V22 an additional immediate comparison.

All 1,975 memory rows have the expected 305 fields. Final logical/physical
routes are exactly 2B. Duplicate/staging/retiring/migrating counts, live memtable
and compaction reservations, route scratch/debt/transient/gate and RSS/VA
reconciliation gaps are zero. Stability flags hold. The peak live route gate
is 164,439,849 bytes, below the last large merge's 166,451,148-byte limit.
This is a load-only run: scan behavior was exercised in the gate and tests.
Pre/post mixed fio: 3388.9 / 3393.9 MiB/s, stable for that calibration mix.

### Last large merge: local work really falls, tail remains

| Measure | V21 | V22 |
|---|---:|---:|
| Output records | 428988576 | 424004448 |
| Destination resident routes at widening | 915729456 | 907604736 |
| Total merge seconds | 37.31 | 35.10 |
| Producer seconds | 24.414110 | 22.901944 |
| Routing drain seconds | 10.365708 | 9.424528 |
| Grouping/classification worker-seconds | 38.23 | 24.11 |
| Append-mutex wait worker-seconds | 27.83 | 16.19 |
| Other scatter worker-seconds | 27.30 | 25.88 |
| Destination insertion worker-seconds | 103.39 | 97.93 |

V22 input count is 1.16% lower and resident routing 0.89% lower, so total
timings are not perfectly matched. Grouping still falls 36.19% per output key;
append waits fall 41.83% in aggregate. The two-pass shape is unchanged:
128 batches/64 domains, 1,048,576 parent splits, then 2,097,152 ordinary child
replacements. The remaining drain is not declared solved.

## V23: funded inner parallelism, without changing batch readiness

After the full V22 service/calibration exit, work continued on
`perf/v23-funded-route-lanes`. V22's completed database alone was removed after
EXITED/0, absent PIDs, inactive/unloaded service and exact-directory validation;
all evidence remains. Free space after cleanup was 698 GiB.

The runtime share `24 / 4 = 6` was rounded down by the power-of-two child
partitioner to four lanes per admitted buffer. Three buffers thus expose only
twelve child tasks. V23 rounds that share up to eight only when the existing
gate can fund it while preserving all currently fundable equal-cost buffers:

```
ordinary_total = base_workspace + ordinary_child_scratch + ordinary_map_overlap
slots          = floor(available / ordinary_total)       # deliberately uncapped
slot_allowance = floor(available / slots)
expanded_plan  = existing_checked_planner(base_workspace, slot_allowance, ...)
```

The candidate falls back to the ordinary plan if expansion cannot fit. Since
each expanded allocation is at most `available / slots`, room for the other
`slots - 1` ordinary equal-cost allocations remains; induction preserves their
admission count. Heterogeneous future batches still receive the normal exact
runtime checks, not a guarantee based on guessed equal costs.

Four-to-eight lanes adds 238,432 bytes of fixed child scratch/task allowance
plus four additional measured map-overlap bounds, not another record array.
All of it is charged to the unchanged global cap before dispatch. There are
still 24 physical routing workers; 32 queued child tasks are not 32 threads.
Parents execute their own children cooperatively and retain the shared array,
width freeze and reservation until all children join, including on exceptions.

`PlanStreamingRouteDomains` is unchanged: same hash-domain count, batch record
capacity and full-publication readiness rule. No new end-of-production barrier,
journal buffer or per-record metadata is introduced. Executed telemetry after
the actual prefix clamp reports `inner-expanded-batches` and `inner-max-lanes`.

The V22 subsecond analyzer still found a 7.5-second low-I/O stretch during the
final drain (load 800.469-807.969 seconds): approximately 250/7 MiB/s reads/writes
and 7.8 process CPU cores. This motivates the candidate; it does not prove how
much of that time is recoverable by wider execution. Completed results follow.

### V23 validation and completed representative run

Nine regression tests passed in 8.66 seconds. New planner tests cover the
measured large 3-buffer/8-lane case, exact funding thresholds and fallbacks,
prefix/count limits, zero/overflow inputs, uncapped 6/12/64-slot cases, and
3x8/4x8 cooperative execution with 24 physical workers and exception joins.
Logs: `/tmp/axiom-v23-funded-{build,test-build,tests}.log`.

Frozen packet: `/mnt/nvme1/axiom-streaming-v23-funded-engine.EqvMClCq`, based on
commit e45c02b plus V22/V23 diff, engine SHA-256:
`624ac1c188a5341a7d735eed4d043768e1073fd6648f0d7f2634aac35dfb9578`.

Gate `/mnt/nvme1/axiom-streaming-v23-funded-gate.20260910T063948Z.yHtjwd`
finished EXITED/0 at 06:40:52 UTC. Load 100M/36.6997s = 2.72482M inserts/s;
workload E 1M/25.2344s = 39,628.5 ops/s; cleanup 1.39963s; CPU
455.65+118.63 = 574.28 seconds; HWM 783,632 KiB. There were 950,250 scans,
48,021,226 returned items and zero scan/database/decode errors. FPR 0.045258,
mean false candidates 0.046331. All17 completed route profiles obey the old
gate, with 1,449 actually expanded batches out of 2,120 inner batches and
maximum executed lanes eight. This is the requested actual production witness,
not just a planner assertion. All source-route conservation checks hold.

Representative 2B run launched 06:42:17 UTC:
`/mnt/nvme1/axiom-streaming-v23-funded-2b.20260910T064217Z.o0u9T2`, unit
`axiom-ycsb-range-e-streaming-v23-funded-2b-20260910T064217Z.service`.
Same16 clients/cache0/608MiB pipeline/exact-K/profile250ms/calibration as V21
and V22. No builds, tests or production edits during measurement. This run is
a candidate, not a replacement control.

The full service finished EXITED/0 at 06:59:57 UTC, including cleanup and
post-calibration; runner 962338 and YCSB 962521 were confirmed absent. Profile:
`/home/ubuntu/axiom-profiles/axiom-streaming-v23-funded-2b.osZGdEvu`.

| Metric | V21 | V22 | V23 |
|---|---:|---:|---:|
| Load seconds | 887.172 | 878.685 | 870.493 |
| Inserts/s | 2.25435M | 2.27613M | 2.29755M |
| Cleanup seconds | 7.86621 | 7.89973 | 6.61356 |
| Load + cleanup seconds | 895.03821 | 886.58473 | 877.10656 |
| Total CPU seconds | 11044.94 | 10419.56 | 10895.40 |
| HWM KiB | 3640676 | 3627552 | 3616032 |
| Maximum insert latency seconds | 28.82325709 | 28.16894566 | 27.59852032 |

V23 improves load throughput 1.92% and cleanup-inclusive throughput 2.04%
against V21; against V22, 0.94% and 1.08%. Peak RSS is 3.448517 GiB, below
both references. CPU time rises 4.57% against V22 but remains 1.35% below V21.
This is a concurrency/critical-path improvement, not a claim that more lanes
reduce the number of instructions or packed-chunk passes.

All 1,975 memory rows have 305 fields. Settled logical and physical routes are
exactly 2B, with zero duplicates, staging, retiring or migrating routes. Live
memtable, workspace, route scratch/debt/transient/gate reservations and RSS/VA
reconciliation gaps are zero; stability flags hold. Raw routing is 2,418,793,424
bytes (9.675173696 BPE), with logical fences 2,653,141,511 bytes (10.612566044
BPE). FPR is 0.063325, mean false candidates 0.065443. All 307 merge profiles
obey their own transient caps; 18,747 batches actually expand, at most eight
lanes. Pre/post mixed calibration is 3385.2/3394.5 MiB/s. That random-read plus
sequential-write mix is not a ceiling for sequential compaction bandwidth.

### V23 final large merge and remaining limitation

The final bucket-32 merge produces 425,484,272 records with 911,364,688 resident
destination routes: 0.35% and 0.41% more than V22, respectively.

| Last merge measure | V21 | V22 | V23 |
|---|---:|---:|---:|
| Producer seconds | 24.414110 | 22.901944 | 22.368336 |
| Routing tail seconds | 10.365708 | 9.424528 | 4.927042 |
| Whole merge seconds | 37.31 | 35.10 | 30.10 |
| Tail process CPU cores | 8.54 | 8.09 | 11.78 |
| Tail disk reads MiB/s | 260.4 | 289.4 | 442.2 |
| Tail disk writes MiB/s | 7.19 | 8.17 | 7.21 |
| Tail disk busy percent | 42.1 | 55.6 | 68.2 |

These are overlap-weighted 250 ms process/device samples, not isolated routing
worker counters. V23's producer uses 12.21 cores and 5819 MiB/s combined R/W,
against V22's 10.80 cores and 5646 MiB/s. Overlapped batches increase 41 to 55;
pending journal bytes fall 2,756,553,120 to 2,247,580,320 (18.46%). All 128
batches execute eight lanes, with unchanged 64 domains and two packed passes.
Peak route reservation is 166,122,904 bytes under the 167,106,120-byte cap.
Producer-plus-tail process CPU time rises 323.62 to 331.06 core-seconds (2.30%),
while wall time falls 15.56%; some work moves earlier into production.

No overlap-weighted sample time in this producer-plus-tail interval combines
CPU below two cores with total disk below 100 MiB/s. This does not mean all
disk underutilization or insert stalls are eliminated: the worst insert still
waits 27.60 seconds. Faster consumers reduce outstanding journal backlog, not
total scratch writes: the current journal always writes full blocks to disk.

V23 is the verified working foundation for subsequent candidates. Preserve its
frozen binary and completed evidence; reuse this run rather than launching a
replacement control. Next authorized work is wider funded execution and a
bounded memory handoff retaining disk spill, with unchanged TRLMap structure,
memory class, transient bounds, output publication and batch coalescing.
