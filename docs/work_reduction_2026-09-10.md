# Work-reduction candidates after V16

Parent objective: a credible roughly 5% or greater representative load gain,
without changing TRLMap representation, memory class, transient bounds, FPR
quality, read/scan correctness, or durability. The requested checkpoint is
862ef70549510b43aab1c353b65b68ba6fc3c612. Later candidates remain uncommitted.

## Why private preparation is not the current performance direction

V16 finished all 2B inserts in 1000.02 seconds, cleanup 6.67166 seconds:
1006.69166 seconds inclusive, 2.407% lower throughput than V14's 982.45967.
CPU was 11538.15 seconds versus 11270.54, RSS 3.49863 GiB, routing FPR
0.064107, mean false candidates 0.066289. Raw routing was 2392485232 bytes;
routing plus logical fences was 2626879070 bytes. Final route cardinality
was exactly 2B with no duplicate/staging/retiring/migration entries or live
route/workspace/memtable reservations. Post-calibration mixed bandwidth was
3387.4 MiB/s versus pre-calibration 3383.8. The final tail was additionally
sampled at 49Hz; this short sample is mostly cleanup, not a whole-load profile.

Run: `/mnt/nvme1/axiom-streaming-v16-2b.20260910T032205Z.4ZvCKl`.
Tracked EXITED/exit 0 at 2026-09-10 03:41:55 UTC; runner 722277 and YCSB 722732
are gone. All five preparations reached READY under the unchanged cap, four
activated. One 53.582M-key private output was discarded and remerged normally.
The exact refusal was not logged; a documented transient ResizeEmptyLevel
try-lock refusal is the strongest supported explanation, not a proven predicate.

First successful preparation used P121/D16/cap93210 versus V14's comparable
P30/D32/cap65259. Measured insert and remove chunk-lock counts were 2488703
each versus 1703936: 41.3% more per key. Preparation overlapped an already
busy disk producer interval and left a 3.442-second route-only tail rather
than V14's 0.66-second tail. More overlap is not necessarily less critical work.

Isolated V17 source `/home/ubuntu/axiom-prepared-v17-source.QKLR9lZW` preserves
two follow-up drafts: retry transient resize refusal without discarding READY,
and physically release dead producer/journal write buffers before routing.
These drafts are unbuilt/unverified and are not queued for another 2B attempt
merely to recover the preparation regression.

## CPU candidate: exact byte ordering with less repeated work

This source starts from the exact V14 source, without private preparation.
The existing V7 full-load profile has 800K samples and attributes 7.19% of
cycles to memcmp: 2.87% under flush-sort workers, 2.18% under compaction
workers, and 2.14% under flush workers. SnapshotSorted accounts for 2.36%
inside the first group. These are historical profile fractions, not a fresh
measurement of V14; the relevant dynamic comparisons still exist in V14.

- In-place bounded MSD distribution sorts the existing pointer-sized snapshot;
  it does not allocate another per-record prefix/index/gather array.
- Four byte levels maximum and a comparison-sort fallback bound stack usage
  independently of key length. End-of-key is distinct from byte zero.
- Byte-prefix comparisons use safe unaligned eight-byte loads, unsigned
  lexicographic order, and exact suffix/length fallback on prefix ties.
- Merge/flush cursor prefixes are cached once per current head, not per key
  in the database. Every advance must refresh the cache; duplicate recency
  and partition boundaries remain authoritative.

Differential tests and a same-process old/new microbenchmark screen the CPU
candidate before any representative performance claim. No client generation,
latency accounting, benchmark semantics, or DB format is changed.

### CPU validation and frozen V18 candidate

The final sorter takes an eight-point sample at each radix level. If it sees
no separating byte it selects exact comparison sort, never assumes equality.
This avoids useless histogram passes on long shared prefixes. The radix
control arrays have bounded depth (up to 16448 bytes of live arrays on 64-bit
hosts); std::sort retains its existing logarithmic stack bound. Cursor caches
add eight bytes per cursor, plus two eight-byte partition-bound prefixes per
merge range, outside the TRL packed/transient arena. This is fixed control
growth, not zero process-memory growth or a new per-record array.

The final 262144-pointer, seven-trial rotated-order screen measured:

| Keys | Old sort ms | Candidate ms | Speedup |
| --- | ---: | ---: | ---: |
| Random 8-byte | 48.010 | 17.364 | 2.765x |
| Shared 64-byte prefix | 65.288 | 64.436 | 1.013x |
| Duplicate-heavy | 20.584 | 15.226 | 1.352x |
| Already sorted 8-byte | 25.683 | 5.471 | 4.695x |
| Reverse sorted 8-byte | 19.028 | 19.461 | 0.978x |
| Variable length 0..31 | 52.550 | 22.445 | 2.341x |

These are helper results, not end-to-end speedups. The reverse-order case
still has a small local regression. Earlier shared-prefix regressions were
the reason for the bounded sampling fallback, not omitted evidence.

Fifteen initial focused tests passed. The final broader suite passed 44 of 45;
the sole failure asserted nonzero diagnostic timers despite AXIOM_INSTRUMENT=0.
The test now checks zero counters in that mode and retains the existing
actual-flush, absent-WAL, and adaptive-shard lifecycle assertions; it then
passed separately. All 45 checks are therefore covered on the final source.
The standalone helper additionally passed ASan, UBSan and leak checking with
541482 differential comparisons, 176 pointer sorts, guard pages and zero
dynamic allocations inside the sorting helper. Real flush/merge fixtures
cover duplicate recency, short/long binary keys, memory/disk cursors, oversized
records, and one/eight ranges; existing scan and recovery tests also passed.

Engine: `/mnt/nvme1/axiom-streaming-v18-engine.Ppfeg5Ph/ycsb`.
SHA-256: `934b21e7e5d890768d8cd7adbd175d433fd06ff51bb934af57dfb16ee760f6b6`.
The candidate gate/full-load run must keep private preparation and old fusion
off. Exact-K carry is a separate candidate, not part of this CPU binary.

The 100M-load/1M-operation E gate completed at 2026-09-10 04:06:15 UTC,
tracked exit 0. Load 39.5066 seconds / 2.53122M inserts/s; E 23.676 seconds /
42236.9 ops/s; cleanup 1.50306 seconds. Against the existing V14 gate those
are +8.551% load and +7.193% E throughput. All 950043 scans / 47902864 items
completed with zero scan/database/decode errors. Whole CPU 580.10 seconds,
RSS 849496 KiB (0.81014 GiB). This remains gate evidence, not a 2B claim.
Gate: `/mnt/nvme1/axiom-streaming-v18-cpu-gate.20260910T040511Z.LaDFyo`;
runner 790028 and YCSB 790034 are gone.

### Representative V18 result: modest gain, below the parent target

V18 is now the accepted **primary baseline for subsequent candidates**:
947.069 seconds load, 954.87735 seconds inclusive, 2.11178M inserts/s.
The V14 comparisons in this section establish attribution for the V18 CPU
patch; they do not make V14 the performance target for future work. Future
weighted-reader candidates must retain the verified V18 sorting/cursor-prefix
improvements rather than silently dropping them to compare against V14.

The representative run completed successfully. It launched at 2026-09-10
04:06:53 UTC and recorded tracked `state=EXITED`, `exit=0` at 04:25:52 UTC.
Runner 791693 and YCSB 792166 are gone; the user service was then collected.

- Run: `/mnt/nvme1/axiom-streaming-v18-cpu-2b.20260910T040653Z.Ao4ilD`
- Unit: `axiom-ycsb-range-e-streaming-v18-cpu-2b-20260910T040653Z.service`
- Runner: 791693; YCSB 792166; load began 04:08:25 UTC. Profile directory:
  `/home/ubuntu/axiom-profiles/axiom-streaming-v18-cpu-2b.R4qjeIxq`.
- 2B load-only, 16 clients, cache zero, unchanged 608MiB pipeline, old fusion
  off, no private-preparation code, 250ms light sampling, 90s pre/post-calibration.
- Binary/source remained frozen through load, cleanup, and post-calibration;
  no builds, tests, or additional perf recording alongside this run.
- Primary comparison is the existing V14 run, not rejected V16:
  `/mnt/nvme1/axiom-streaming-v14-2b.20260910T021016Z.ngf4Um`.

Authoritative totals come from each run's `run.log`, `time.log` and final
settled `memory-samples.tsv` row. Throughput changes below use unrounded
reported elapsed times, with the same two-billion-insert numerator.

| Metric | V14 | V18 |
| --- | ---: | ---: |
| Load seconds | 975.953 | 947.069 |
| Reported inserts/s | 2,049,280 | 2,111,780 |
| Cleanup seconds | 6.50667 | 7.80835 |
| Load plus cleanup seconds | 982.45967 | 954.87735 |
| User CPU seconds | 8,975.79 | 8,676.79 |
| System CPU seconds | 2,294.75 | 2,382.95 |
| Total CPU seconds | 11,270.54 | 11,059.74 |
| RSS HWM, KiB | 3,754,064 | 3,762,920 |
| RSS HWM, GiB | 3.580154 | 3.588600 |
| Raw routing bytes | 2,396,018,704 | 2,394,361,232 |
| Raw routing BPE | 9.584074816 | 9.577444928 |
| Raw routing plus logical fences, bytes | 2,630,363,682 | 2,628,778,616 |
| Raw routing plus logical fences, BPE | 10.521454728 | 10.515114464 |
| Negative-query FPR, 1M probes | 0.063982 | 0.064022 |
| Mean false candidates | 0.066157 | 0.066200 |

V18 improves load throughput by **3.049831%** and inclusive throughput by
**2.888572%**. CPU time falls **1.870363%**; cleanup is 1.30168 seconds longer.
RSS grows by only 8,856 KiB, with the same routing-memory class and comparable
FPR, but neither the helper speedups nor the faster gate justify a >=5% claim.
This is a modest measured improvement, not completion of the parent target.

Final routing cardinality is exactly 2,000,000,000. Duplicate, staging,
retiring and migrating entries are zero. Live route scratch, map debt,
map transient and gate reservations are zero, as are memtable reservation
bytes/live counts and compaction-workspace reserved/live/pending values.
The physical RSS and VA classification reconciliation gaps are zero; the
route/fence/bucket-metadata/run-metadata stability flags are one. These raw
routing BPE values deliberately use `routing_bytes`, not the separately
reported allocator-accounted physical map numerator.

The maximum reported insert latency is 23.756538 seconds (V14: 30.752637).
The 2B run is load-only: its zero scan errors accompany zero actual scans,
not another scan correctness test. The preceding 100M/1M E gate supplies
the real scan coverage. No fatal/database error was logged, and the profile
wrapper and process both exited zero.

Early matched-time progress was not predictive of the final result: V18 was
10.55% behind at 40 seconds, nearly level at 260 seconds, and 3.00% ahead at
840 seconds. The late admission stall briefly reduced its lead to 0.68% at
920 seconds. These checkpoints are not independent throughput experiments.

### Calibration and retained 250 ms disk evidence

The same pre/post-calibration procedure shows stable mixed bandwidth; no
extra late perf recording was added to V18. Calibration is a device-health
comparison, not a universal bandwidth ceiling for compaction's access mix.

| Calibration | Solo read MiB/s | Solo write MiB/s | Mixed read MiB/s | Mixed write MiB/s | Mixed total MiB/s | Read p99 solo/mixed, us |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| V14 pre | 340.5 | 3,339.1 | 126.6 | 3,258.7 | 3,385.3 | 334 / 561 |
| V14 post | 330.1 | 3,302.3 | 135.9 | 3,258.9 | 3,394.8 | 367 / 553 |
| V18 pre | 353.4 | 3,358.6 | 131.7 | 3,258.9 | 3,390.6 | 334 / 561 |
| V18 post | 358.3 | 3,320.9 | 126.7 | 3,258.5 | 3,385.2 | 334 / 553 |

The retained `io-cpu-subsecond.tsv` is joined to load UTC timestamps with
`bench/analyze_axiom_profile.py RUN --subsecond`. Only valid intervals wholly
inside load are included; averages are weighted by interval duration.

| Load-window metric | V14 | V18 |
| --- | ---: | ---: |
| Valid intervals | 3,896 | 3,783 |
| Sampled seconds | 974.000017 | 945.750013 |
| Mean read MiB/s | 1,007.081 | 1,039.755 |
| Mean write MiB/s | 1,619.195 | 1,670.817 |
| Mean device utilization, % | 62.098 | 63.221 |
| Mean queue depth | 9.690 | 10.101 |
| Mean process cores | 11.544 | 11.675 |
| Near-idle seconds | 1.000 | 2.250 |
| Low-I/O seconds | 61.749 | 58.749 |
| Low-I/O share | 6.3% | 6.2% |

Near-idle means read+write below 64 MiB/s, queue below one and utilization
below 20%; low-I/O means read+write below 512 MiB/s, queue below four and
utilization below 80%. These thresholds are screening labels, not proof that
the CPU was idle or that all labeled time can be removed from the critical path.
The longest V18 low-I/O window lasted 6.250 seconds at load elapsed
904.975..911.225 seconds, in final bucket-32 routing drain: mean read/write
222/8 MiB/s and 9.8 process cores. V14's corresponding longest window was
6.750 seconds, 250/8 MiB/s and 10.0 cores. The light profiles have no hardware
cache-counter measurements; absent counters do not mean zero misses.

### Matched later folds: the large routing tail remains

Match both output population and already-resident destination routing
population, not just a bucket name or output count. **Resident below means
existing TRLMap entries involved in routing mutation/widening. It does not
mean those resident key/value records are reread from SSTs in this fold.**
It is computed as `involved-entries - output-routes` and agrees with the
`split-fused-resident` field for these two later widening folds.

| Fold | Version | Output routes | Resident TRL entries | Producers, s | Drain, s | Total fold, s |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Penultimate, bucket-33 | V14 | 439,058,096 | 492,627,088 | 23.818689 | 4.023395 | 30.29 |
| Penultimate, bucket-33 | V18 | 440,520,976 | 494,349,824 | 23.161613 | 4.262349 | 29.46 |
| Final, bucket-32 | V14 | 440,299,776 | 931,685,184 | 26.791960 | 8.302850 | 37.81 |
| Final, bucket-32 | V18 | 437,272,816 | 934,870,800 | 26.501482 | 8.834060 | 37.79 |

Both folds use 128 producer ranges and 64 routing domains. The penultimate
fold is 0.83 seconds shorter overall despite a 0.239-second longer drain.
The final fold is essentially unchanged overall, with a 0.531-second longer
drain. Do not claim that the CPU candidate removed the large routing tail.

Penultimate insert/remove worker-wall totals are 68.99/24.48 seconds in V18
versus 66.36/23.24 in V14; lock counts stay 2,097,152/1,572,864. Final totals
are 102.13/22.07 versus 96.77/21.25; lock counts stay 2,097,152/1,048,576.
These are sums of worker wall time, **not process CPU seconds**. Final V18
route peak is 167,570,979 bytes under its 171,517,952-byte limit (V14:
167,908,433 / 171,498,120). Final drain-start journal bytes are 2,523,753,324
versus 2,553,381,576. Neither aggregate worker timings nor one shorter
producer phase proves less total routing work.

For completeness, the earlier bucket-34 fold had only 52,984,912 resident
TRL entries in V18 (56,029,152 in V14). Its output was 441,364,912 versus
436,597,936 routes; total time 28.01 versus 26.80 seconds, producer time
23.585699 versus 23.155915 and drain 1.707780 versus 1.515586. It must not
be compared against the final roughly 935M-resident fold as a claimed speedup.

The parent objective remains a representative roughly 5% or greater win.
V18 does not meet it. The separately tested exact-K candidate below remains
the next implementation direction; no fresh control is justified merely to
recover a rejected preparation result or convert a modest gain into a claim.

## Separate structural candidate: exact-K carry

Source: `/home/ubuntu/axiom-exact-carry-source.yaATgGdG`, also V14-based.
The already-launched V19 run below isolates exact-K carry on that V14 base;
it does **not** contain the V18 CPU patch and is not a cumulative successor
to the current winner. Its performance target is nevertheless accepted V18;
V14 remains an attribution-only comparison for the isolated carry change.

V19 identity: `/mnt/nvme1/axiom-streaming-v19-exact-2b.20260910T043132Z.HK5SSI`,
user unit `axiom-ycsb-range-e-streaming-v19-exact-2b-20260910T043132Z.service`,
launched 2026-09-10 04:31:32 UTC; runner 821224, YCSB 821865, load start
04:33:03 UTC. Profile:
`/home/ubuntu/axiom-profiles/axiom-streaming-v19-exact-2b.q9a2p3QV`.
No active-run binary/source replacement is permitted to change this attribution.

When the lower tier has K-1 runs and the next full upstream cohort would
provide run K, merge directly into the following level. This can omit the
intermediate SST write/read and route birth while preserving nominal K-run
output size, unlike the earlier full-plus-full fusion's K+1-sized output.

The existing V14 ledger gives an opportunity ceiling of 527633232 omitted
intermediate records across 43 eligible-shaped non-bottom cohorts, 8.332%
of 6332456300 merged output records. It is not achieved availability or a
throughput prediction: downstream room, source/cohort ownership, geometry,
recency, memory, and I/O-buffer guards still determine actual claims.

The exact-K draft passed all 11 focused tests, including actual exact carry
(2.32 seconds), unchanged old fusion, geometric deepening, concurrent scans,
and both existing bottom/streaming recovery suites. It is not yet a measured
throughput improvement. Its budget counts the unique exclusively owned
source/destination physical levels under the existing one-bit-per-entry rule;
on unique-key load this restores the ordinary downstream job's allowance.
