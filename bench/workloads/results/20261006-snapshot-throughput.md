# Aggregate snapshot throughput comparison

Status: PASS for both engines, including model/lifecycle checks and final
calibration. Comparison completed2026-10-06T19:09:01Z.

Axiom completed/PASS at13:49:20Z:16 measured phases and all five sampled model
checks, including reopen. RocksDB also passed all16 measured phases and five
sampled model checks; its final device calibration passed at19:09:01Z.
This is snapshot-pinned churn (WL-4), not the relational workload (WL-2).

## Workload

Fresh1B records,16-byte keys and128-byte values,16 writers, three retained
snapshots, two100M point update/delete rounds and a middle100M-key range delete.
Each read phase uses96 concurrent callers for at least60seconds. Caller-local
deterministic query prefixes share a generator/distribution across engines;
completed request sets differ because measurement is time based. Aggregate
operations/s use shared wall time through the final completion. Every returned
key/value and expected absence is model checked; separate sampled validation
checks200K points and1K scan windows per view. MultiGet batches contain64 keys;
scans seek and return up to16 key/value records. Scan latency includes model
checking; phase wall time includes all inline model checks. These are closed-loop
throughput measurements, not an offered-load latency curve.

## Completed throughput measurements

| Operation | Original snapshot | After first churn | After second churn/range delete |
|---|---:|---:|---:|
| Get queries/s | 467,633.6 | 464,339.5 | 530,579.0 |
| MultiGet keys/s | 595,687.9 | 591,783.9 | 675,159.4 |
| Forward scans/s | 70,284.7 | 75,791.4 | 80,921.8 |
| Reverse scans/s | 20,733.2 | 42,128.4 | 42,200.8 |

Load: 4,617,494.8 inserts/s in 216.568s.
Restore190M records: 5,790,429.0 writes/s in 32.813s.

Completed RocksDB read phases:

| Operation | Original snapshot | After first churn | After second churn/range delete |
|---|---:|---:|---:|
| Get queries/s | 366,358.3 | 450,765.1 | 467,538.6 |
| MultiGet keys/s | 375,014.5 | 452,523.0 | 469,042.4 |
| Forward scans/s | 157,674.8 | 157,546.3 | 1.4643 |
| Reverse scans/s | 80,410.1 | 93,152.7 | 1.3192 |

RocksDB load:1,792,176.7 inserts/s in557.981s. First/second100M churn rounds:
1,753,998.4/1,744,421.2 operations/s, versus Axiom2,867,835.4/5,920,452.6.
RocksDB restored190M records at1,702,550.9 writes/s in111.597s; Axiom was3.40x
faster for that phase. Axiom's load advantage is2.58x, Get advantage3.0–27.6%
across views, and MultiGet advantage30.8–58.8%. RocksDB was2.08–2.24x faster
for historical forward scans and2.21–3.88x faster for historical reverse scans.

RocksDB latest-view forward completed1340 scans/21440 returned records in
915.127497928s. Mean request time32.040869s; p99 upper bound566.935683s;
maximum607.873782s. Process read delta1,059,537,423,360bytes. Inline results
passed the model. The aggregate phase rate includes the long drain and required
minimum work after the60-second deadline; it is not a claim that all96 callers
remained continuously active for915seconds. Axiom completed this same workload
definition at80,921.8 scans/s with a7.102ms maximum. Request counts differ under
the common time-based protocol; this is not an identical completed-request set.

Latest-view RocksDB reverse completed1360 scans/21760 records in1030.912487417s,
mean30.641376s, p99 upper532.575945s, maximum601.050241s; process reads increased
1,059,039,907,840bytes. Axiom measured42,200.8 scans/s, maximum8.515ms.

Reconstructing the completed request ordinals from `caller_calls` and the shared
`Mix` generator finds132 forward and135 reverse starts inside the deleted range.
Their distances to the respective range boundary sum to6,639,320,494 and
6,698,693,320 deleted keys. Measured reads divided by those distances are159.585
and158.096bytes/key. This strongly supports linear traversal of the deleted
physical records as the large cost, rather than ordinary per-request seek setup.
This is an inference from exact request accounting and process I/O, not a CPU
profile; I/O counters include any background work. The separate latest-view
validation passed at approximately19:04:54Z:200K point checks and15,985 returned
scan records,15,587.369seconds (4hours20minutes),799,178,792,448 additional read
bytes. This correctness pass uses one serial iterator and is not a throughput
measurement. RocksDB subsequently released its snapshots, restored190M keys,
and passed both final model checks and final calibration.

Forward/reverse asymmetry is present in the implementation: per-page record
boundary decoding, repeated forward traversal to select historical versions,
and forward-only prefetch. Their individual contribution is not profiled. The
oldest-view scan phases overlapped substantial background writes; their ratio
must not be presented as a universal reverse-scan penalty.

## Configuration and evidence

### Snapshot retention and proactive compaction

All three snapshots remain registered through every timed read phase. Axiom's
proactive compaction remains active: engine.log records four completed optional
folds. Merges retain the versions required by the snapshot boundaries, cap
tombstone reclamation at the oldest boundary, and disable whole-run deletion
when their inputs still need history. Merging can consolidate runs while keeping
multiple versions within a run; fewer routing entries do not prove that those
versions were reclaimed. Both engines use the same snapshot schedule.

This driver does not measure read throughput after snapshot release. It proves
performance with retained history, not fully reclaimed/unpinned performance.
Retention can affect scan work and compaction benefit, but its share of the
measured difference has not been isolated. The timed read measurements preceded
the separate serial latest-view validation, which passed at approximately19:04:54Z.

### Scan path differences from historical YCSB

The historical frozen YCSB Axiom binding calls `Database::Scan(start, count)`
with the requested result count and reuses its thread-local result buffer. This
snapshot driver reuses one native iterator per caller, calls `Seek`, and consumes
up to16 records with `Next` (or the reverse equivalents). In the tested Axiom
implementation, `Seek` calls `ScanOnce` for one record; the first `Next` calls it
again and fills a16KiB result buffer, potentially decoding/copying more records
than the caller consumes. The repeated scan setup and unused results are concrete
additional work; their share of the measured gap has not been profiled.

The frozen YCSB RocksDB binding constructs and destroys a native iterator for
each scan. Here RocksDB reuses the caller's iterator across requests, as Axiom
does, and `Next` advances that native cursor. This removes per-request iterator
construction for RocksDB. Retained historical snapshots, churn, range deletion,
record encoding and scan lengths also differ from historical YCSB; these runs
cannot establish a regression in the historical bulk-Scan path.

RocksDB completed forward scans at157674.8/s forv0 and157546.3/s forv1,
versus Axiom70284.7/s and75791.4/s. Reverse rates were80410.1/s and93152.7/s,
versus20733.2/s and42128.4/s. These are view-specific results. The latest-view
RocksDB forward phase completed with the severe elapsed-time/latency cost
reported above after the100M-key range deletion. A three-second process-counter
sample during that phase measured4.426GB of reads and15.68 CPU-seconds;
the process was doing substantial work. No profile or engine change was made.

### Preserved profiles

Both engines retain the established production profiles. Axiom uses glibc and
raw first2TiB of/dev/nvme2n1; RocksDB uses its existing jemalloc build and
filesystem/mnt/nvme1. Memory settings remain native to each established profile;
no matched-device or matched-total-memory claim is made. No allocator, background
worker, FPR, cache, compaction geometry, storage or process-limit change.

RocksDB filesystem calibration passed the runner's internal checks before and
after the arm, but the device did not return identical rates:

| Calibration (throughput in MiB/s) | Before | After |
|---|---:|---:|
| Read only | 382.6 | 347.2 |
| Write only | 3267.4 | 2913.5 |
| Combined read/write | 3312.7 | 2107.5 |
| Read p99, read only | 293us | 342us |
| Read p99, concurrent writes | 831us | 913us |

The combined rate fell36.4%; this limits claims about stationary device
performance across the five-hour RocksDB arm. Its contribution to individual
phase differences is not isolated. No replacement control or retry was run.
Axiom preserves its established raw-device protocol without filesystem fiocal;
these calibrations are not a matched-device comparison.

The tested engine source is the qualified scan-fix packet4xkuuvno. Later M6/M7
feature code is excluded from this frozen snapshot comparison. Only the shared
workload and lifecycle tooling changed. The old single-reader measurements do
not establish aggregate capacity and are superseded for this purpose.

Run root: `/mnt/nvme1/axiom-snapshot-throughput.20261006.ide_rx2y`.
Unit: `axiom-ycsb-eval-static-snapshot-throughput-ide-rx2y.service`.
Main PID3002904, started2026-10-06T13:08:55Z. Axiom native3003039/ticks170260388.
The service completed PASS and is inactive with MainPID0. Axiom's raw device
permissions were restored to root:disk0660. No stop request applied to this run.
The12:56:30 stop belonged only tox9w92995.

All six native/model qualification cases and seven configuration tests per
engine passed. A deterministic concurrency test proved96 simultaneous entries
and checked exact accounting, duration extension and error propagation.

Parent M3-M8 functionality/performance proof remains unfinished. After this
pair, relational and graph workload coverage is still required; do not return
an aggregate KV result as proof of either workload.

Axiom reopen:1320.087s (22minutes), with reopened model validation PASS in3.197s.
HWM2.593GiB; SST213,983,977,472bytes; allocated/raw-file total225,314,865,152bytes.
Physical routes1,310,651,421 before close and after reopen. Reopened routing9.162
bits per physical entry excluding fences. No reclamation errors; no live snapshots.
This does not establish complete history reclamation after snapshot release.

The user challenged reopen time. One targeted5-second99Hz CPU sample during
reopen (1093 samples, zero lost; three short-lived thread attachment races)
shows repeated packed-entry copy/store (~40%) and chunk-storage deallocation
(26.5%) dominating. Replay inserts small batches into the general mutation path,
rebuilding existing chunks repeatedly. The raw-read-bandwidth explanation is
rejected. Configuration was unchanged; an initial unprivileged perf attempt
failed before samples and a target-only privileged capture succeeded. Reopen time
includes this brief capture; all measured throughput phases predate it. This is
cause evidence, not a delivered recovery fix.

Recovery candidate jgwvtpg4 started isolated qualification after this comparison
completed. Its retained-database reopen result is separate evidence; it does not
replace or rewrite the original1320.087s measurement in this table.

RocksDB reopen completed in0.488852361s, followed by17.962557220s of sampled
validation, both PASS. Its earlier multi-hour delay was the deleted-range scan
validation, not reopen. Restored-data validation before close took22.903735736s.
Final close took0.065153057s. Peak RSS was5,176,004KiB (4.936GiB); SST bytes
170,605,848,407 and total directory bytes170,631,469,327. Final resources report
zero snapshots, zero background errors and zero pending compaction bytes.

Axiom used47.5% less peak process RSS in this pair, while its final measured
storage was larger. These are established native profiles on different storage
backends/devices, with different time spent in validation and different amounts
of work completed by the time-based read phases. The pair does not establish
equal-budget performance, steady-state space amplification, or a general
performance ranking. The unusually slow deleted-range case is kept separate
from historical scans and ordinary point operations.

Separate recovery candidate yr084pba completed PASS: reopen528.757004584s,
validation3.933668587s,1,310,651,421 physical routes, routing1,501,035,056B
(9.162070292 bits/physical entry), HWM1,930,556KiB. This is2.4966x faster
than the original reopen, but wrote/read47,183,451,156B of temporary partitions
(three12-byte passes per route). It is rejected as the recovery solution; the
next candidate uses CPU batches and no disk scratch. No original result is
replaced. Evidence: /mnt/nvme1/axiom-snapshot-recovery.20261006.yr084pba.

RocksDB's0.488852361s Open included eager index/Bloom metadata loading:
max_open_files=-1, cache_index_and_filter_blocks=false, default16 file-opening
threads in the local9.11.2 source. Its reopen process-read delta was2,684,906,496B
(~5.49GB/s), and that metadata resides outside the64KiB data block cache.

CPU-batch candidate i_1io25k completed PASS: reopen336.683736078s (3.92085x
original;1.57048x rejected scratch candidate), validation3.095778025s,
zero scratch I/O. All1,310,651,421 routes and routing bytes/BPE preserved.
Whole candidate read18,747,973,632B, wrote4,702,208B, HWM2,022,196KiB.
A5-second99Hz CPU sample during reopen captured1915 samples/0 lost and
found allocation plus packed chunk merge/copy dominant. It still made483M
chunk merges. This is an intermediate result; the next authorized startup
workspace borrows the608MiB pipeline plus one bit per physical route.
Evidence: /mnt/nvme1/axiom-snapshot-recovery.20261006.i_1io25k.

Larger CPU-batch candidate9m0ad6rm completed PASS: reopen80.700377505s,
validation3.407389993s, close0.599247887s. This is16.3579x faster than the
original1320.086586768s, and4.171x faster than i_1io25k. The user authorized
startup staging equal to the608MiB memtable pipeline plus one bit per physical
route:801,365,636B here. Compact8-byte records yield45,524,597 records/batch,
29 batches and25,985,024 chunk merges (159,245 allocation reuses).
All1,310,651,421 physical routes,1,501,035,056 routing bytes and9.162070292
bits/entry are preserved. ZERO scratch I/O. Whole candidate read18,736,078,848B,
wrote4,706,304B, HWM2,470,908KiB (2.356GiB), user180.704847s/system13.397984s.
No CPU profiler ran during this measurement. Required recovery/model/profile
qualifications passed; separate cross-batch allocation-reuse regression passed.
The original comparison is unchanged. Evidence:
/mnt/nvme1/axiom-snapshot-recovery.20261006.9m0ad6rm and
/mnt/nvme1/axiom-replay-reuse-regression.20261006.yxln46w2.

Capacity-credit candidate _2pkr_6g completed correctness PASS but is rejected
for performance:149.823307113s reopen versus80.700377505s for9m0ad6rm.
Workspace stayed801,365,636B but reserving163,831,428B for anticipatory capacity
reduced staging to637,534,208B and batches to35,285,133 records:38 batches,
32,833,536 chunk merges,18,357,094 allocations,17,013,606 growths and
16,406,176 capacity denials. It trimmed579,555 chunks and returned all credits.
Exact1,310,651,421 routes and1,501,035,056 routing bytes remained unchanged;
model validation3.312730194s, final close0.562369532s. ZERO scratch I/O.
No CPU profiling was performed; this does not isolate the cost of extra batches
from the credit-accounting overhead. Source and evidence are preserved at
/mnt/nvme1/axiom-snapshot-recovery.20261006._2pkr_6g. The successor restores the
original staging implementation and applies per-level average sizing directly.

Average-presizing candidate92jt4ru2 completed PASS: reopen77.917262192s versus
80.700377505s for9m0ad6rm, a3.45% improvement in this single candidate run.
No repeated-trial speedup claim is made. Relative to original1320.086586768s,
this is16.9422x faster. The configured profile and complete batch workspace
implementation match9m0ad6rm; capacity remains data/configuration derived.
Twenty-nine batches performed25,985,024 merges. Entry allocations dropped from
25,825,779 to2,001,434;657,946 were growth allocations (2.532% of merges).
Presizing occurred1,325,687 times; final trimming shrank579,555 allocations by
19,245,152B. All1,310,651,421 routes and1,501,035,056 routing bytes remain exact.
Model validation2.959314859s and close0.55520059s passed. HWM2,421,040KiB
(2.309GiB), below9m0ad6rm's2,470,908KiB. CPU user172.407314s/system7.863931s.
Whole process read18,736,443,392B/wrote4,706,304B; ZERO scratch I/O. No CPU
sampling during this measurement. This verifies average sizing, reuse, growth
and final trim; it does not complete the remaining M3–M8 functionality matrix.
Evidence: /mnt/nvme1/axiom-snapshot-recovery.20261006.92jt4ru2.

## Follow-up recovery improvements after commit4784b24

The committed77.917262192s source remains preserved. Two further candidates
passed the same retained1B model/configuration/routing-byte checks and ten
recovery gates, with no configuration change or disk scratch:

| Candidate | Reopen seconds | Sampled validation seconds | Final close seconds | Peak RSS KiB | User/system CPU seconds |
| --- | ---: | ---: | ---: | ---: | ---: |
| bjyf2qei | 63.834417128 | 3.812615099 | 0.674372882 | 2,420,004 | 133.697481/4.182834 |
| _guwq41i | 52.040142051 | 3.204531930 | 0.676692209 | 2,420,472 | 132.326237/3.577122 |

bjyf2qei materializes compact numeric slots once, streams fresh packed output,
keeps radix reduction values local until the lane barrier, and coalesces the
unpublished map's cardinality observation counter. Exact register/count equality
is checked against a separate bit-by-bit oracle.

_guwq41i additionally validates independent witness files on the existing four
workers. Decoder storage is derived from its actual bounded requirements within
the configured608MiB startup pipeline loan; it is released before construction
staging. Validation took4.41719s. The held-reader test proves other files can
still decode and failure drains readers before workspace reuse.

Both preserve all1,310,651,421 routes,1,501,035,056 routing bytes,29 batches,
45,524,597 records/batch (derived, not a source constant),25,985,024 merges,
2,001,434 entry allocations,657,946 growths and579,555 final trims. Temporary
presizing again releases19,245,152B. Each process reads about18.74GB and writes
about4.70MB of existing catalog/metadata work, with zero recovery scratch I/O.
These are individual end-to-end measurements, not repeated-trial estimates.
The RocksDB comparison remains0.488852361s Open plus17.962557220s sampled
validation; no new competitor/control run was launched.

A prior numeric-slot/streaming candidate yd69gnhq is rejected:147.321372659s,
despite matching correctness and routing size. Before profiling it had already
exceeded the accepted77.9s. A subsequent5s/99Hz capture found65.30% of samples in
a radix setup loop repeatedly publishing adjacent per-lane accumulators. Its
final time includes that capture. The corrected loop publishes once after a
register-local reduction; compiled code confirms no stores in the principal loop.
This identifies the defect; the short capture does not isolate the independent
streaming-copy benefit. Evidence is retained under that candidate's regression-cpu.

Evidence roots:

- /mnt/nvme1/axiom-snapshot-recovery.20261006.bjyf2qei
- /mnt/nvme1/axiom-snapshot-recovery.20261006._guwq41i
- /mnt/nvme1/axiom-snapshot-recovery.20261006.yd69gnhq

Reopen improvement remains active;52.0s is not declared comparable to RocksDB's
Open. The parent M3–M8 functionality/performance objective remains unfinished.

Further candidate f_jh61hy passed at50.950624256s, a2.09% single-run reduction
from52.040142051s. It replaces file-ordinal radix passes with one group reversal,
then stable-sorts slots. Ten recovery gates and the same retained-data checks
passed; all routes/routing bytes,29 batches and allocation/trim counts are exact.
Peak RSS2,419,812KiB, CPU128.396794user/3.886333system seconds; read18,735,808,512B,
write4,702,208B. No CPU sampling or scratch I/O. Coarse phase wall times:
validation4.42324s, construction input16.8528s, sort7.62111s, merge18.5121s,
trim0.384742s. These phases identify serial construction input as the next target.
Evidence: /mnt/nvme1/axiom-snapshot-recovery.20261006.f_jh61hy.

## Parallel construction input: verified37.028754411s

Candidate wh_lfr18 completed PASS2026-10-06T22:37:25Z on the same retained1B
post-v3 database. Open37.028754411s, sampled validation3.391374269s and final
close0.522509904s. This is27.32% below the prior50.950624256s and52.48% below
the committed77.917262192s, in individual runs without CPU sampling. It does not
establish RocksDB-equivalent open latency or complete the M3–M8 matrix.

Construction input fell16.8528s ->4.57242s. Existing four workers decoded3450
whole witness files (1,299,050,857 records) into fixed, disjoint durable-order
intervals. Twenty-eight crossing files retained the original decoder and exact
full-batch boundaries. Extra decoder state borrowed idle radix scratch and
drained before sort/merge reuse; no new thread, allocation loan or disk scratch.
Other phases: validation4.40905s, sort6.66014s, merge17.9984s, trim0.353208s.

All1,310,651,421 physical routes,1,501,035,056 routing bytes and9.162070292
bits/entry are exact. The unchanged801,365,636B derived workspace still stages
45,524,597 eight-byte records per batch across29 batches. All25,985,024 merges,
23,983,590 allocation reuses,2,001,434 entry allocations,657,946 growths,
1,325,687 mean presizes and579,555 final trims remain identical. Final trims
release19,245,152B. Peak RSS2,420,596KiB; CPU121.917434user/3.492828system seconds;
process read18,736,246,784B/write4,702,208B. The writes are existing metadata
work; recovery scratch remains zero. Effective configuration/profile unchanged.

Eleven recovery gates passed, including held-reader progress/failure drain,
scratch exclusion, both radix orientations/record widths and bulk parallel input
across boundaries for slot/hash compact and wide representations. Both engines'
shared model/configuration checks and96-reader overlap passed. The new combined
fixture needed a timeout covering its three exhaustive representation oracles;
its boundary-only wide case also needed a corrected growth-coverage expectation:
mean presizing covered the last14records without growth. Dedicated original
wide/skew growth checks are unchanged. Every new boundary case retains all-key
lookups, exact counts/HLL/recency and trim checks. Strict source/compile/archive
receipts verify identical engine binaries and reuse of the ten prior passing
gates; only the corrected test translation unit was rebuilt. Failed qualification
packets6xnztm1j and jvo_bcyq remain recorded; neither opened retained1B data.

Evidence: /mnt/nvme1/axiom-snapshot-recovery.20261006.wh_lfr18.
Binary SHA256:2b652bd1674de42712e291fb30e5805a98f67e245fedb642a5c3591ef354813c.
Main3201712 and native3206858/startticks173660597 exited; service inactive and
raw-device permissions restored. No new competitor/control performance run.

## Optional packed-boundary follow-up: not adopted

After committing the37.028754411s checkpoint as9390f79, candidate yrxj4mcd
replaced a packed-boundary integer division with exact bitmap rank. All11recovery
gates (including an additional dense-boundary oracle), both model/profile suites
and retained-data validation passed. Open37.036144476s is effectively unchanged
from37.028754411s; this single comparison establishes no useful end-to-end gain.
Merge17.7071s versus17.9984s is a small phase difference, offset elsewhere;
no isolated or repeated-trial speedup is claimed. Keep9390f79's implementation.

All routes, routing bytes, batches, capacity and allocation/trim totals remained
identical. Sampled validation3.162665125s, close0.523422102s; HWM2,420,816KiB;
CPU121.087969user/3.387311system; read18,736,369,664B/write4,702,208B, no scratch.
The measured arm had no CPU sampling. Diagnostic profile jo1xpb0d used the accepted
binary beforehand:13,700samples, zero lost, merge45.83% of sampledCPU. Its40.625s
Open includes profiling and is not an unprofiled performance result.

The experimental header, additional test and qualification-port changes were
restored to9390f79 after verification; the complete candidate and disposition
remain at /mnt/nvme1/axiom-snapshot-recovery.20261006.yrxj4mcd. No configuration
change, data reload or new competitor/control run. The accepted37.03s checkpoint
remains committed, and later M6/M7/M8 working files remain intact.


## 2026-10-07 iterator-demand attempt: incomplete after deleted-range regression

Packet `/mnt/nvme1/axiom-snapshot-iteratordemand.20261007._ikzbq95` used the unchanged production profile and workload loops in a fresh child of the retained raw pool. It was stopped at13:39:03Z after latest forward scans dropped to roughly1–3 requests/s. The exact tracked stop, profile, source, logs and partial results are retained; cleanup restored raw permissions. This attempt is not accepted full-workload performance evidence. Historical forward v0/v1 reached166089/189139 requests/s and reverse97943/149977, but those partial gains do not excuse the latest-view failure.

A bounded4096-record reproduction isolates the cause: after compaction combines a range marker with its older points, the complete run sequence maximum includes the marker. Requiring a visible marker to be newer than that envelope then prevents every jump over its deleted interval. The unfixed test decoded112pages, exceeding the existing32-page guard. The correction records a point-only sequence upper bound per run, keeps the complete envelope for transaction validation, and preserves strict marker>point ordering. Older metadata falls back conservatively.

Core gate1698eno4v0i passes39 checks, including compacted-range forward/reverse work, snapshot history, newer points in the same compacted run, equal-sequence points after recovery, versioned metadata/fragments/trimming, ingestion, transactions, publication failures and memory accounting. This is correctness qualification, not representative speedup acceptance. Next: complete benchmark qualification, rerun all snapshot phases/reopen with the existing Rocks control, and retain relational phases as guards.


## 2026-10-07 completed point-bound and iterator-demand snapshot comparison
Packet `/mnt/nvme1/axiom-snapshot-pointbound.20261007.btcza323` passed all16phases, five model validations, close/reopen and permission restoration. Frozen580files, nativeSHA28967eaee34887f7858b109b1546b925d089886aaea6c58fd636c800cd70d6a3; core gate169(39tests), semantic gate170 and snapshot gate171 PASS. Retained Rocks ide_rx2y reused without a new control. Source and workload settings unchanged during measurement.
| Phase | Candidate requests/s (MultiGet: keys/s) | / prior Axiom | / Rocks |
|---|---:|---:|---:|
| write-v0 | 4,416,397.0 | 0.956x | 2.464x |
| write-v1 | 2,963,829.0 | 1.033x | 1.690x |
| write-v2 | 5,773,733.3 | 0.975x | 3.310x |
| get-v0 | 471,576.2 | 1.008x | 1.287x |
| multiget-v0 | 599,833.2 | 1.007x | 1.599x |
| forward16-v0 | 182,077.6 | 2.591x | 1.155x |
| reverse16-v0 | 93,149.2 | 4.493x | 1.158x |
| get-v1 | 468,047.7 | 1.008x | 1.038x |
| multiget-v1 | 594,959.4 | 1.005x | 1.315x |
| forward16-v1 | 189,538.1 | 2.501x | 1.203x |
| reverse16-v1 | 153,773.7 | 3.650x | 1.651x |
| get-v2 | 530,317.7 | 1.000x | 1.134x |
| multiget-v2 | 675,352.7 | 1.000x | 1.440x |
| forward16-v2 | 197,782.3 | 2.444x | deleted-range collapse; see caveat |
| reverse16-v2 | 187,458.5 | 4.442x | deleted-range collapse; see caveat |
| write-v3 | 5,668,646.4 | 0.979x | 3.330x |

The stopped predecessor _ikzbq95 is still an invalid full-workload attempt. Its latest forward scan collapsed to1–3requests/s; the corrected forward/reverse phases finish at197782/187458requests/s. Strict tombstone ordering and newer/equal-point preservation passed both bounded tests and this full history. Rocks also collapses on the deleted interval (1.464/1.319requests/s); do not generalize the resulting extreme ratios to ordinary scans. All four historical scan phases now exceed Rocks.

Initial load is4.36% below the older Axiom reference; v1write is3.35% higher, v2write2.48% lower and restoration2.10% lower. Point throughput differs by−0.05% to+0.84%. Whole-process reads3,202,871,869,440B versus3,739,423,617,024B (−14.35%); writes1,038,355,881,984B versus1,039,513,112,576B. PeakRSS3,075,124KiB versus2,719,388KiB (+13.08%;2.933 versus2.593GiB); Rocks5,176,004KiB. Candidate own SSTbytes213,964,152,832 versus213,983,977,472 prior. Candidate disk_bytes reports the entire shared pool and is not a per-database space comparison.

Close0.692851s, reopen39.040157s, reopened validation3.131056s, finalclose0.703905s. Do not attribute the reference’s old1320.086587s reopen to this candidate: the separately accepted reopen implementation intervened. Rocks reopen0.488852s. Reopened routing1,502,620,128B/1,311,530,268physicalroutes =9.1656bits/entry excluding fences; metadataheap234,134,504B. Zero duplicate/stale routes, obsolete bytes or reclamation errors at every sampled resource boundary.

Comparability: identical logical workload loops, key/value format, production configuration and96readcallers; current Axiom has intervening semantic/reopen changes and uses a child within a retained multi-database raw pool, while the older reference used the original root. Extra shared-catalog state contributes to memory/accounting differences, but its exact RSS contribution was not isolated. Graph has a closer source baseline and measured ScanOnce reduction. Treat the cross-snapshot ratios as current-system results, not an isolated iterator-only ablation. Representative relational guard is next; Payment and graph adjacency10 deficits and remainingM7/M8 work stay open.
