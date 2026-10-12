# Relational baseline, 2026-10-07

The latest accepted sustained result is in the
[mixed comparison report](20261007-relational-mixed.md): Axiom 18,419 versus
RocksDB 9,654 committed transactions/s over 30 measured minutes after 10 minutes
of retained warmup. Both models and clean reopen passed. The entries below
preserve the earlier prototype and short single-type diagnostics, including
rejected designs; they do not describe the final implementation or mixed rates.

Both engines passed native completion, exact committed order/payment aggregates, sampled relation checks and clean reopen validation. The completed continuation also passed post-calibration. Transaction performance is not accepted: Axiom uses a sealed memtable generation per modifying batch. Replacing that design is the immediate next implementation task.

Evidence: `/mnt/nvme1/axiom-relational-prepared.20261007.l52_2832`. Original `comparison.json` remains FAILED because the first RocksDB process could not create its missing filesystem parent. It loaded zero records. `comparison-resumed.json` is PASS and binds the successful Axiom and pre-calibration hashes. The continuation created only the missing parent and executed the first actual RocksDB measurement; Axiom was not repeated.

## Workload and settings

The shared driver populated 999,561,142 physical records: 941,901,142 table/queue rows plus 57,660,000 secondary-index entries. Dimensions: 1,922 warehouses, 10 districts, 3,000 customers and initial orders per district, 100,000 items, 10 lines per order, stock window 20 and threshold 20. Nonempty values have 128-byte payloads; secondary-index and new-order queue entries have empty values. Five separate transactional phases are TPC-C-style, not a compliant TPC-C run.

Load has 16 callers; modifying phases have 16, read phases 96. Reported rates are aggregate system throughput. Each timed phase runs until both 60 seconds and 10,000 attempts have completed. Successful commits exclude conflicts. The initial population and operations match, but the faster engine commits more work; later read phases therefore examine different resulting histories. These are throughput comparisons, not identical post-update database states.

The frozen validated-production-v1 profile is unchanged (SHA256 bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234). Axiom uses glibc, retained raw-pool child namespace, 608 MiB pipeline, adaptive shards, flush8/sortauto, compaction4/partition2, K8, FPR0.05, paced policy, 64 KiB cache floor plus sharing, WAL off. RocksDB9.11.2 retains its existing jemalloc build, filesystem/direct-I/O configuration, 128 MiB ×8 buffers, background16/subcomp4, 64 KiB cache, no compression, WAL off, and OptimisticTransactionDB. No tuning or live profiling occurred. Settings and memory footprints are not identical between engines.

## Aggregate results

| Phase | Axiom committed/s | RocksDB committed/s | Axiom/RocksDB |
|---|---:|---:|---:|
| load | 3,288,338.145 | 1,874,755.408 | 1.7540 |
| new-order | 59.834 | 13,914.032 | 0.0043 |
| payment | 154.008 | 78,449.967 | 0.0020 |
| order-status | 1,687.838 | 18,015.424 | 0.0937 |
| delivery | 134.762 | 9,067.966 | 0.0149 |
| stock-level | 1,872.094 | 2,524.532 | 0.7416 |

Load rates count physical records; other rows count transactions.

| Engine / phase | Seconds | Commits | Conflicts | Mean commit latency (ms) | p99 upper bound (ms) | Max (ms) |
|---|---:|---:|---:|---:|---:|---:|
| Axiom / new-order | 167.112606 | 9,999 | 1 | 267.220617 | 197.132287 | 65012.638101 |
| Axiom / payment | 64.925401 | 9,999 | 1 | 103.722646 | 176.160767 | 199.598354 |
| Axiom / order-status | 60.025913 | 101,314 | 0 | 56.867131 | 180.355071 | 406.307296 |
| Axiom / delivery | 74.197205 | 9,999 | 1 | 118.404469 | 167.772159 | 209.647216 |
| Axiom / stock-level | 60.028505 | 112,379 | 0 | 51.269447 | 127.926271 | 280.376324 |
| RocksDB / new-order | 60.001875 | 834,868 | 1,079 | 1.147765 | 8.650751 | 20.435356 |
| RocksDB / payment | 60.000611 | 4,707,046 | 35,386 | 0.201602 | 0.770047 | 6.534799 |
| RocksDB / order-status | 60.004693 | 1,081,010 | 0 | 5.328137 | 18.874367 | 41.871070 |
| RocksDB / delivery | 60.002321 | 544,099 | 429 | 1.762366 | 5.242879 | 13.056096 |
| RocksDB / stock-level | 60.018638 | 151,519 | 0 | 38.022168 | 66.060287 | 97.107827 |

No empty Delivery commits were reported. Axiom NewOrder includes a 65.013-second maximum transaction. The uninstrumented measurement does not divide that tail among flush, compaction and publication admission. Source establishes the unnecessary per-batch generation dependency, not a precise attribution of every elapsed second.

## Maintenance and resources

| Phase (seconds) | Axiom | RocksDB |
|---|---:|---:|
| open | 0.039448570 | 0.023361899 |
| load-flush | 0.155103773 | 0.048628516 |
| new-order-flush | 0.000007794 | 0.058829553 |
| payment-flush | 0.000006698 | 0.020375823 |
| order-status-flush | 0.000006255 | 0.000018288 |
| delivery-flush | 0.000005685 | 0.140194775 |
| stock-level-flush | 0.000007030 | 0.000016937 |
| close | 0.593443698 | 0.102612144 |
| reopen | 35.293163542 | 0.456272433 |
| final-close | 0.463636919 | 0.098738357 |

| Metric | Axiom | RocksDB |
|---|---:|---:|
| Whole-process peak RSS (KiB) | 2,822,852 | 5,240,680 |
| Cumulative process reads through final close (bytes) | 1,407,799,525,376 | 807,199,932,416 |
| Cumulative process writes through final close (bytes) | 897,015,910,400 | 688,349,837,824 |

Reopen is timed separately from validation: reopened relation/aggregate validation took 5.928 seconds for Axiom and 5.735 seconds for RocksDB. Close and explicit Flush timings do not establish complete background compaction quiescence. Process I/O includes load and background work, not just transactional logical payload.

Final Axiom resource sample: 1,029,676,190 routing bytes excluding fences; 999,885,344 physical routes; 8.238354 routing bits/entry; zero duplicate or stale routes; 24,873,800 Gets, 24,741,518 probes and 6,278 false probes. This workload does not estimate absent-query FPR. Combined point/scan page reads 6,656,769; scan pages read/decoded 6,011,021/4,766,615, consulted runs 3,733,124, waves 938,294. Runs per tier [3,0,0,1,1], zero snapshots, obsolete bytes and reclamation errors. Shared raw-pool allocation 398,009,040,896 bytes, peak 581,041,127,424 of 2 TiB; these pool figures include the retained reference namespace.

Final RocksDB sample: background errors0, estimated pending compaction bytes0, table-reader memory3,061,706,312 bytes, all memtables1,188,556,480 bytes, live SSTs141,726,485,442 bytes and snapshots0. The transaction wrapper reports its unchanged default validation policy and 1,048,576 lock buckets.

## Calibration and continuation

Filesystem pre-calibration: solo read338.0/write3210.6 MiB/s; mixed read80.0/write2728.2 MiB/s; frontier factor1.086; read p99 solo362/mixed905 µs. It finished03:45:12Z, with an approximately125-second setup-repair gap before the real RocksDB arm began03:47:17Z. Post-calibration: solo read394.1/write2992.7 MiB/s; mixed read80.9/write2429.5 MiB/s; factor1.017; read p99 solo226/mixed872 µs. Both calibrations passed their existing checks. The setup gap is a comparability limitation, not erased from the evidence.

Axiom native03:30:39–03:43:38Z; actual RocksDB native03:47:17–04:01:26Z; complete continuation04:02:57Z. Raw permissions restored to root:disk0660. Both databases, frozen sources, binaries and failed/successful execution receipts are retained.

The next candidate must retain atomicity, history, memory bounds and established settings, eliminate per-transaction generations, then complete this representative Axiom workload against the retained RocksDB baseline. Graph evaluation remains pending; no new competitor control is needed.


## Shared-generation candidate

Candidate `/mnt/nvme1/axiom-relational-shared.20261007.2c27aqfs` PASS,
04:20:48–04:31:49Z. Point/Merge batches append to shared active memtables;
capacity rotates generations. Gates133/134/136 passed concurrency, rollback,
memory, capacity, relational fixture and configuration checks. The measured
arm had no instrumentation or configuration changes and reused the completed
RocksDB baseline above. Atomicity, aggregate totals and reopened relations pass.

| Phase | Aggregate rate/s | Commits | Conflicts |
|---|---:|---:|---:|
| load | 3,296,246.678 | — | — |
| new-order | 1,342.169 | 80544 | 11 |
| payment | 2,512.932 | 150790 | 71 |
| order-status | 2,306.026 | 138454 | 0 |
| delivery | 786.719 | 47265 | 12 |
| stock-level | 1,926.562 | 115647 | 0 |

NewOrder improves22.43× over the original Axiom prototype but remains10.37×
slower than RocksDB. Payment remains31.22× slower. These results do not resolve
the transaction performance objective. Candidate peak RSS2,864,356KiB;
reopen29.452102401s. Final totals80,544 new orders,150,790 payments,
37,677,897,818 payment cents and47,265 delivered orders. No empty deliveries.

Next decision: measure NewOrder CPU and blocked time on the retained candidate
namespace. Competing explanations are full-key validation reads under256
validation stripes, duplicate validation of tracked/written keys, and global
batch/snapshot publication dependencies. Source comparison establishes RocksDB's
memory-only optimistic validation and1,048,576 default buckets; it does not
establish a measured time fraction. No lock-count/configuration change authorized.
A diagnostic continuation is separate from performance acceptance and must
validate prior/final totals, preserve original reports, and record the mutation.


## Per-key candidate

`/mnt/nvme1/axiom-relational-perkey.20261007.2eogyqw9` PASS,
05:01:48–05:13:20Z. Gates137/138 passed. Replaced validation stripes with
exact-key/range ownership, enabled shared transaction starts after a once-only
writer drain, deduplicated validation keys and skipped runs entirely before the
retained snapshot. No resource settings changed; no live instrumentation. The
retained Rocks baseline was reused with bound output/receipt hashes.

| Phase | Aggregate rate/s | Commits | Conflicts |
|---|---:|---:|---:|
| load | 2,894,816.244 | — | — |
| new-order | 6,809.727 | 416607 | 189 |
| payment | 9,616.840 | 577113 | 1247 |
| order-status | 79,321.307 | 4759371 | 0 |
| delivery | 698.936 | 41982 | 33 |
| stock-level | 9,850.819 | 591116 | 0 |

Load345.293s regressed versus303.242s for shared-generation candidate.
NewOrder improves5.07×, Payment3.83×, OrderStatus34.40× and StockLevel5.11×.
Delivery regresses11.2% (786.719→698.936/s); do not suppress this result.
Against Rocks: Axiom NewOrder0.489×, Payment0.123×, OrderStatus4.403×,
Delivery0.077× and StockLevel3.902×. The remaining modifying-transaction gap
is unresolved. Different committed counts create different later histories.

PeakRSS2,797,588KiB; reopen28.776494s; final-close0.505460s. Total process I/O
through final-close1,144,800,186,368 read bytes /681,751,986,176 write bytes.
Final committed totals416,607 new orders,577,113 payments,144,106,219,814 cents,
41,982 deliveries. Exact order/payment aggregates and sampled relations pass
before close and after reopen. Zero empty deliveries.

Delivery scan-page reads3,508,831 /42,015 attempts =83.51 per attempt versus
1,380,404 /47,277 =29.20 previously. Both database history/fanout and retries
can contribute. Source shows all point batches change the epoch used to retry
fixed-snapshot point reads and iterator refreshes. This is broader than their
visibility requirement. Next focused Delivery continuation will expose existing
scan invocation/tail/index counters and capture CPU/scheduler dependencies;
then isolate snapshot reads from unrelated point publication and compare again.

## Fixed-snapshot reads and bounded ordered memtable views

Candidate `/mnt/nvme1/axiom-relational-snapshot.20261007.zfe_qq7p` PASS,
05:43:31–05:55:17Z. Gates139/140 passed core visibility/transaction tests,
existing scan and memory regressions, both engines' relational fixtures and
unchanged production preflight. Reuses the same retained Rocks output above.

Fixed snapshots no longer retry unrelated logical publication. Existing ordered
memtable views can be built within the same resident budget; all arrays, index
metadata, temporary merge/sort storage and reader-retained views are charged
before allocation and released with ownership. Bounded Scan passes the actual
result limit directly to the storage cursor. No resource configuration changes.

| Phase | Previous Axiom/s | Candidate/s | Rocks/s | Candidate/Rocks |
|---|---:|---:|---:|---:|
| load | 2,894,816.244 | 2,794,752.955 | 1,874,755.408 | 1.491 |
| new-order | 6,809.727 | 9,137.660 | 13,914.032 | 0.657 |
| payment | 9,616.840 | 34,017.921 | 78,449.967 | 0.434 |
| order-status | 79,321.307 | 69,669.905 | 18,015.424 | 3.867 |
| delivery | 698.936 | 15,621.636 | 9,067.966 | 1.723 |
| stock-level | 9,850.819 | 8,222.464 | 2,524.532 | 3.257 |

All timed rates are aggregate. NewOrder and Payment remain below Rocks;
Delivery improves22.35x versus the previous candidate and1.72x versus Rocks.
OrderStatus/StockLevel remain faster than Rocks, but declined12.2%/16.5% versus
prior Axiom; load declined3.5%. Different committed counts leave different later
datasets. This is a comparison limitation, not a reason to restart snapshot
reads after unrelated writes or a demonstrated cause of any regression.

| Phase | Attempts | Commits | Conflicts | Mean successful latency ms | p99 upper ms | Maximum ms |
|---|---:|---:|---:|---:|---:|---:|
| new-order | 558,496 | 558,230 | 266 | 1.727188 | 1.474559 | 60628.489096 |
| payment | 2,054,483 | 2,041,099 | 13,384 | 0.466706 | 2.031615 | 31.719755 |
| order-status | 4,180,300 | 4,180,300 | 0 | 1.377634 | 2.424831 | 21.652083 |
| delivery | 938,039 | 937,317 | 722 | 1.023315 | 2.883583 | 8.059324 |
| stock-level | 493,413 | 493,413 | 0 | 11.674221 | 16.252927 | 32.723390 |

Final committed totals: 558,230 NewOrders, 2,041,099 Payments,
510,014,465,454 payment cents, 937,317 delivered orders.
Exact aggregates, sampled relations before close and after reopen PASS.
Reopen 29.466673s, final close 0.584620s; peak RSS 2,923,228KiB.
Cumulative reads/writes through final close: 1,163,987,816,448/681,270,054,912 bytes.

Delivery work counters: `{"scan_calls": 938039, "scan_memtable_index_builds": 56887, "scan_memtable_tail_records": 6764756650, "scan_pages_read": 13714760, "scan_runs_consulted": 13294829}`.

Next: CPU/scheduler attribution for NewOrder and Payment on the retained
candidate, using separate measured intervals and fresh Payment history IDs.
Profile packet `/mnt/nvme1/axiom-relational-modifying-profile.20261007.zprayimt`
mutates this candidate database after the completed representative result; its
original measured output remains unchanged. No additional control is authorized.
Parent modifying-transaction performance and graph/M3–M8 evaluation remain open.


## Measured wakeup and validation costs, 2026-10-07 06:30 UTC

Candidate `/mnt/nvme1/axiom-relational-measured.20261007.pq0oqwpm` completed PASS at06:30:00Z. Same999,561,142-record load, callers, durations and frozen configuration; retained Rocks output/receipt unchanged. Core26tests and10scan/memory regressions plus both-engine fixtures/preflight PASS. No new control.

| Phase | Candidate operations/s | Previous candidate | RocksDB |
|---|---:|---:|---:|
| load | 3506840.417 | 2794752.955 | 1874755.000 |
| new-order | 11493.275 | 9137.660 | 13914.032 |
| payment | 55528.726 | 34017.921 | 78449.967 |
| order-status | 69489.225 | 69669.905 | 18015.424 |
| delivery | 14476.274 | 15621.636 | 9067.966 |
| stock-level | 9741.308 | 8222.464 | 2524.532 |

Load285.031830s; NewOrder60.565505s; other transaction phases60.0005–60.0072s. Payment+63.23%, NewOrder+25.78%; both still below Rocks. Delivery−7.33% versus previous candidate but1.596x Rocks; OrderStatus−0.26%; StockLevel+18.47%. These are single trials with different successful transaction histories; do not attribute every phase/load difference to the candidate. All rates are aggregate caller throughput.

Load/new-order/payment/delivery flushes0.213992/0.181487/0.040035/0.028806s. Reopen29.777047s; final close0.498855s. Peak RSS2,910,396KiB. Final cumulative process reads1,142,288,830,464bytes and writes674,882,859,008bytes; no canceled writes. Native exact aggregate/sampled relationship checks before and after reopen plus Python validator PASS. Final totals696096NewOrders,3331753Payments,832516135801payment cents and868598Deliveries.

new-order: 696096commits/376conflicts; committed mean 1379.800us, p99 upper 1507.327us, max 60298197.569us.

payment: 3331753commits/23362conflicts; committed mean 284.527us, p99 upper 966.655us, max 26082.325us.

order-status: 4169439commits/0conflicts; committed mean 1381.236us, p99 upper 2490.367us, max 31490.811us.

delivery: 868598commits/701conflicts; committed mean 1104.225us, p99 upper 3080.191us, max 13195.985us.

stock-level: 584548commits/0conflicts; committed mean 9854.154us, p99 upper 13107.199us, max 25116.833us.

NewOrder per-caller attempts expose startup starvation: nine callers complete only625 attempts each (their configured minimum); seven complete~87k–102k. The maximum is60.298s. Earlier snapshot/per-key fresh-load candidates show the same pattern, while reopened profiling does not. Multiple simultaneous BeginTransaction calls can all observe key_access_enabled=false and queue for exclusive family ownership; only one activation is required. Once the first completes, continuous shared readers can starve the redundant exclusive requests. The continuation diagnostic validates through transactions before measurement, hiding this initial activation race.

Next candidate uses one shared completion via call_once for concurrent first callers, retaining the single required pre-existing-writer drain. A deterministic barrier makes all test callers observe the inactive state and requires exactly one exclusive activation, retained initial data and all independent commits. Payment's remaining steady-state deficit is separate and needs updated CPU/wait attribution after removing broadcasts and old-disk routing; do not claim it resolved by the startup fix.


## Snapshot overlap, memory routing and first activation, 2026-10-07 07:13 UTC

Candidate `/mnt/nvme1/axiom-relational-overlap.20261007.qff75n8m` PASS07:12:58Z. Core gate144 and gate145 passed36core/scan/memory tests plus both-engine fixtures, model/reopen and unchanged configuration preflights. Same999,561,142-record shape, durations, callers and retained Rocks control. All aggregate and sampled relationship checks before and after reopen pass; raw permissions restored.

| Phase | Candidate/s | Prior Axiom/s | Rocks/s | Candidate/Rocks |
|---|---:|---:|---:|---:|
| load | 2,703,324.979 | 3,506,840.417 | 1,874,755.408 | 1.442 |
| new-order | 23,623.552 | 11,493.275 | 13,914.032 | 1.698 |
| payment | 62,645.958 | 55,528.726 | 78,449.967 | 0.799 |
| order-status | 69,450.537 | 69,489.225 | 18,015.424 | 3.855 |
| delivery | 8,934.207 | 14,476.274 | 9,067.966 | 0.985 |
| stock-level | 9,010.840 | 9,741.308 | 2,524.532 | 3.569 |

NewOrder rises2.055x and every caller progresses (87,580–90,385 attempts); maximum operation22.696ms versus60.298s. Payment rises12.8% but remains20.1% below Rocks. Delivery declines38.28%; p99upper10.224ms versus3.080ms and maximum43.980ms versus13.196ms. This regression remains unresolved and the combined candidate is not accepted as an across-phase improvement. Load declines22.91%, OrderStatus is effectively unchanged, StockLevel declines7.50%; different committed histories and background work remain explicit comparison limitations.

Delivery has a transient3–6k/s interval, then recovers to15–16k/s. All callers have32,150–34,540 attempts. Scan pages/attempt fall from18.53 to16.97; memtable tail records/attempt fall from~7029 to~6362. A233.5M-route optional tier2→3 compaction, bucket51, lasts35.19s during that slow interval and admits77,484,318,720payload bytes. Simultaneously162,704 L0 compaction attempts admit no I/O; logs show output-ID retries. Payment has zero such rejected attempts and two paced L0 jobs, so the retry storm is not a demonstrated common cause. The AXIOM_INSTRUMENT=0 smoothing I/O columns remain zero and cannot establish absence of I/O.

new-order: 1417536commits/1647conflicts; latency{"count": 1417536, "max_us": 22695.901, "mean_us": 671.3755945104745, "p99_upper_us": 2031.615}.

payment: 3758815commits/27579conflicts; latency{"count": 3758815, "max_us": 6303.765, "mean_us": 251.7451401912571, "p99_upper_us": 819.199}.

order-status: 4167134commits/0conflicts; latency{"count": 4167134, "max_us": 25837.798, "mean_us": 1381.996078236505, "p99_upper_us": 2752.511}.

delivery: 536066commits/404conflicts; latency{"count": 536066, "max_us": 43980.31, "mean_us": 1789.3979958624498, "p99_upper_us": 10223.615}.

stock-level: 540710commits/0conflicts; latency{"count": 540710, "max_us": 64341.993, "mean_us": 10652.888258639567, "p99_upper_us": 36700.159}.

Final totals1417536NewOrders/3758815Payments/939339329291cents/536066Deliveries; peak RSS2804296KiB. Reopen30.119440s, finalclose0.610169s. Final cumulative reads1,256,689,418,240B/writes733,472,489,472B; zero canceled writes.

Next evidence is one fresh1B profiling run with the exact same workload order and engine, capturing both Payment and Delivery CPU/scheduler intervals. Analyze all phases below Rocks for shared read, publication, lock and background dependencies; distinguish Delivery-specific transient effects. A reopened continuation could miss the observed interval, so it is not the selected diagnostic. No engine/resource settings changed and no Rocks rerun. Parent objective remains open.

## Common bottleneck profile and candidate, 2026-10-07 08:07 UTC

The fresh common profile `axiom-relational-common-profile.20261007.zm6fp3df`
finished PASS at07:37:09Z, with model/reopen validation and raw permissions
restored. Engine hashes match qff75n8m; all resources and workload operations
are unchanged. Payment and Delivery were captured in the same complete fresh
1B sequence. CPU99Hz plus scheduler tracing reports zero lost samples and63
out-of-order events. Both attribution JSONs, CPU reports, exact monotonic
windows and resource samples are preserved in that packet.

Summed caller off-CPU seconds (not wall-clock phase durations):

| Dependency | Payment | Delivery |
|---|---:|---:|
| Point reads |601.452|361.697|
| Scans |0|143.991|
| Key ownership bookkeeping/conflicts |49.999|3.904|
| Atomic batch writing |41.030|1.961|
| Snapshot start |0.886|0.084|
| Conflict lookup |0.172|0.076|

Shared on-CPU costs are memory point lookup, disk routing, comparison and
version validation. Payment validation has3536CPU samples,1075in memtable
lookup; Delivery1931/506. Snapshot starts are no longer a dominant restriction.
Payment bookkeeping wait owners are Register18.990s, Acquire11.008s and
Release19.606s; true key-conflict sleeping is only0.321s. Preparation's global
batch mutex still contributes40.201s and remains a measured restriction.

Raw-device resource averages: Payment5.303process CPU cores,64.3kread IOPS,
277.2MiB/sread,42.0MiB/swrite,0.149msmean read completion; Delivery8.308cores,
87.0kIOPS,445.3MiB/sread,138.7MiB/swrite,0.132msread. These do not establish
bandwidth saturation or a hardware throughput ceiling.

Diagnostic rates were63025.959Payment/s and16245.917Delivery/s. The bad Delivery
transient did not recur: this sequence did not encounter qff75n8m's38.05GB
input tier2-to3 fold. That difference does not clear the regression. qff75n8m
logs explicitly pair L0 refusals with incoming-growth waits on another merge's
staging owner. Releasing each unsuccessful claim broadcasts compaction_cv_,
causing other idle coordinators to retry without the dependency changing.
There were162704zero-admission attempts during the35.19s merge. Payment had no
such storm; it is a separate contributor, not an invented common explanation.


## Common-cost candidate result, 2026-10-07 08:24 UTC

Packet `/mnt/nvme1/axiom-relational-common.20261007.c_erqzj5` completed PASS
at08:23:55Z; main3554139/native3554172 exited and raw permissions restored.
Gate148nfn0vgkl passed34core/fold/admission tests; gate149c_erqzj5 passed10
scan/memory tests, both-engine relational fixtures, model/reopen checks and
unchanged production preflights. Frozen403files. Retained Rocks l52_2832 receipt
and output hashes unchanged; no new control. Full numeric comparison is in
`phase-comparison.json` in the packet.

| Phase | Candidate/s | Previous qff75n8m/s | Rocks/s |
|---|---:|---:|---:|
| Load |2770128.548|2703324.979|1874755.408|
| NewOrder |23066.199|23623.552|13914.032|
| Payment |60650.472|62645.958|78449.967|
| OrderStatus |78943.951|69450.537|18015.424|
| Delivery |12152.375|8934.207|9067.966|
| StockLevel |9357.029|9010.840|2524.532|

Payment did not improve (-3.19%) and remains22.69%below Rocks. NewOrder-2.36%,
OrderStatus+13.67%, Delivery+36.02%, StockLevel+3.84%, load+2.47%. Separate
fresh sequences have different successful write histories and background
geometry; these are combined-candidate results, not isolated effect estimates.
Do not declare Payment solved or the parent objective complete.

Delivery again encountered a large optional tier2-to3 fold:75,114,078,208work
bytes,76,560,834,560admitted bytes,36.2673seconds. It did not exhibit the prior
162704-attempt feedback storm: the entire new run logged only event0 (logs
sample every200attempts). The comparable transition is stronger evidence than
the prior healthy diagnostic which lacked this merge. Delivery committed p99
upper3.932ms vs10.224ms; max41.197ms. Still below earlier14476.274/s, with a
substantially different compaction transition, so retain that distinction.

All16NewOrder callers85,322–87,872attempts; Payment222,894–235,669; Delivery
45,039–46,731. Final totals1,383,989NewOrders/3,639,053Payments/909,495,217,541
payment cents/729,170Deliveries. Aggregate and relational checks pass before
and after reopen. Reopen30.841911s; finalclose0.508462s; peakRSS2,817,584KiB.
Final cumulative reads1,278,853,099,520B/writes734,291,365,888B/canceled0.
Final route memory1,281,333,920B for1,036,012,371physical routes,9.89435BPE
excluding fences; zero duplicates/stale probes/reclamation errors. Shared raw
pool1,643,618,762,752Ballocated, peak1,684,999,766,016B, of2,199,023,255,552B.

Next measured restriction: Payment's prior exact-phase profile attributes
40.201summed caller-seconds to the batch preparation mutex; independent writer
shards nevertheless cannot prepare concurrently. Remove that unnecessary edge
while preserving shared-reader/atomic-publication ordering and the existing
pipeline budget. Continue all-phase comparisons, with Delivery transitions as
regression coverage. Graph and wider M3-M8 remain open.

## Parallel point-batch preparation, 2026-10-07 09:02 UTC

Fresh representative packet `/mnt/nvme1/axiom-relational-parallel.20261007.6tl_fc0q`
completed PASS at08:53:03Z, including final model, aggregate, reopen and raw
permission restoration. Gate150302hku19 passed26core cases; gate1516tl_fc0q
passed14batch/scan/memory cases and both-engine fixtures/preflights. Configuration
and retained Rocks l52_2832 receipts remain unchanged.

| Phase | Parallel/s | Previous common/s | Rocks/s |
|---|---:|---:|---:|
| Load |2978521.343|2770128.548|1874755.408|
| NewOrder |23853.538|23066.199|13914.032|
| Payment |63212.838|60650.472|78449.967|
| OrderStatus |71685.344|78943.951|18015.424|
| Delivery |12044.869|12152.375|9067.966|
| StockLevel |10180.028|9357.029|2524.532|

Payment+4.22% but remains19.43%below Rocks. OrderStatus-9.20%, Delivery-0.88%,
StockLevel+8.80%, NewOrder+3.41%. Different successful histories and geometry
prevent attributing every change to preparation alone; not an across-phase win.
Delivery encountered another optional tier2-to3 fold:85,868,437,504work bytes,
87,402,446,848admitted,35.256seconds, without the earlier admission retry storm.
All16modifying callers progressed: NewOrder88,109–91,212attempts,
Payment234,251–242,668, Delivery43,638–46,646. Committed mean/p99upper(us):
NewOrder664.515/1933.311; Payment249.456/835.583; Delivery1327.162/3997.695.

Final totals1,431,233NewOrders/3,792,846Payments/947,891,193,684payment cents/
722,714Deliveries. Reopen29.880313s, finalclose0.556166s, peakRSS2,796,976KiB.
Cumulative reads1,268,014,579,712B/writes735,464,091,648B/canceled0; route memory
1,265,828,848B/1,035,772,391routes=9.776888bits/entry excluding fences; zero
stale/duplicate routes or reclamation errors. Final tiers[2,2,0,3,1]. Shared
pool allocated1,823,099,322,368B,peak1,870,261,125,120B/2,199,023,255,552B.

Focused Payment continuation on that database completed PASS08:58:12Z:
`/mnt/nvme1/axiom-relational-payment-after-parallel.20261007.2qrq9cci`,
main3616762/native3616788, unitaxiom-ycsb-eval-payment-after-parallel-2qrq9cci.service.
All source hashes match; before/after/reopen validation and restoration PASS.
4,619,245commits/33,398conflicts in60.000693s=76,986.527commits/s. This continued
a reopened database with changed Payment history/topology, so it is diagnostic,
not representative acceptance or a new matched performance result. Final totals
1,431,233NewOrders/8,412,091Payments/2,102,370,883,064cents/722,714Deliveries.
CPU/scheduler decode in progress, exact CLOCK_MONOTONIC Payment bounds and native
PID. Question remains key/publication bookkeeping versus shared record-read and
validation cost. Use this alongside the prior Payment AND Delivery profile;
implement measured causes, preserve all-phase and compaction-transition checks.
Parent modifying performance, graph and remaining M3–M8 are unfinished.

## Shared validation and lock-node candidate result, 2026-10-07 09:34 UTC

Packet `/mnt/nvme1/axiom-relational-validation.20261007.rdcsuel5` PASS09:33:20Z,
main3659129/native3659166 exited; raw permissions restored. All model/aggregate/
reopen checks PASS. Gate1541xes45xc PASS26core; gate153rdcsuel5 PASS14scan/memory,
both-engine fixtures/preflights and separate alternate-key-shard transaction
fixture. Production configuration unchanged;405files frozen. Retained Rocks
l52_2832 receipt/output unchanged; no new control. Derived phase-comparison.json
records every phase, latency, resource and maintenance event with input hashes.

| Phase | Candidate/s | Previous parallel/s | Rocks/s |
|---|---:|---:|---:|
| Load |3008647.331|2978521.343|1874755.408|
| NewOrder |26641.319|23853.538|13914.032|
| Payment |65176.573|63212.838|78449.967|
| OrderStatus |76442.839|71685.344|18015.424|
| Delivery |12365.805|12044.869|9067.966|
| StockLevel |10243.689|10180.028|2524.532|

All rates higher than preceding parallel run:load+1.01%,NewOrder+11.69%,Payment
+3.11%,OrderStatus+6.64%,Delivery+2.66%,StockLevel+0.63%. Payment remains16.92%
below Rocks. These are single fresh runs with different successful histories
and compaction geometry; not isolated estimates for either implementation change.
Do not equate small changes with demonstrated repeatable gains or parent completion.
Committed mean/p99upper(us):NewOrder593.799/1671.167,Payment241.709/802.815,
OrderStatus1255.552/2359.295,Delivery1292.673/4063.231,StockLevel9370.833/12058.623.
Delivery p99 rose1.64% versus3997.695us. Modifying callers all progressed:
NewOrder98,040–102,134attempts;Payment239,451–253,608;Delivery45,438–47,784.

Delivery optional tier2-to3 fold:85,540,143,104work bytes,87,161,905,152admitted,
34.2225s. Admission events0..1000(sampled every200), far below the earlier
162704-attempt storm but above the immediately preceding two runs. Existing
polling remains; no claim that all retries vanished. Payment foreground pages
1.024/attempt versus1.013, false probes0.047 versus0.035; zero stale probes.

Final totals1,598,491NewOrders/3,910,618Payments/977,335,381,974cents/741,982Deliveries.
Reopen30.260948s,finalclose0.551553s,peakRSS2,810,088KiB. Final cumulative reads
1,269,899,272,192B/writes735,555,899,392B/canceled0. Route memory1,271,026,080B
for1,038,826,178routes=9.788171bits/entry excluding fences; zero duplicate/stale
routes or reclamation errors, snapshots0. Finaltiers[1,3,0,3,1]. Shared raw pool
allocated2,005,674,229,760B,peak2,051,670,016,000B/2,199,023,255,552B. Only193.35GB
raw capacity remains; another fresh1B namespace needs authorized inactive-scratch
reclamation first. Preserve the original snapshot root and all run evidence.

Shared causes investigated across Payment AND Delivery:record-read I/O and
memory/version-check CPU. Measured validation overhead has been reduced with a
representative modifying-phase gain and deterministic ownership/flush checks.
Payment additionally had global lock-index bookkeeping; Delivery's severe
regression additionally had no-progress compaction wake feedback, now verified
through three comparable large folds. No invented single cause for all costs.
Payment's remaining gap and common read costs remain open. Next use a focused
same-configuration continuation capture on this completed DB to distinguish
remaining key-index contention from read-path cost after these changes. A large
benchmark alone cannot establish whether the former75.5caller-seconds of index
wait actually fell; measure that specific unresolved dependency before another
implementation. Do not treat continuation throughput as representative acceptance.
Graph and remaining M3–M8 follow; parent is not complete.

## 2026-10-07: grouped-validation attribution and next exact-key index candidate

Follow-up `/mnt/nvme1/axiom-relational-payment-after-validation.20261007.shumztb4`
completed PASS with model/reopen validation and raw ownership restored. This is
an instrumented continuation of `rdcsuel5`, not a fresh representative acceptance:
4,985,739 commits,35,354 conflicts,60.000270921s,83,095.275 commits/s.
CPU/scheduler decode covers the exact native PID and Payment interval, including
`HasWritesSinceLocked` in validation;29,620 CPU samples,8,124,731 scheduler events,
zero lost records,48 out-of-order warnings. Full59.031s resource coverage:
5.295 cores,66,685 read IOPS,281.116MiB/s reads,47.074MiB/s writes,
0.142080ms mean read service,9.537 weighted queue. Diagnostic throughput cannot
replace the fresh all-phase comparison, where Payment remains16.92%below Rocks.

| Caller attribution | Earlier2qrq | After grouped validation/staging |
|---|---:|---:|
| Validation CPU samples |3,631|1,215|
| Key-manager CPU samples |3,096|3,760|
| Record-read off-CPU seconds |589.879|595.479|
| Key-manager off-CPU seconds |75.528|79.781|
| Batch off-CPU seconds |14.925|14.928|
| Snapshot off-CPU seconds |1.950|2.475|

Validation sample reduction survives the~8%higher attempt count. Key-manager
waits remain near-flat per attempt and CPU cost rises. Rejected only lock-node
preparation/retirement staging as a contention fix; its frozen source/tests and
results remain in rdcsuel5. Restored pre-staging lock manager and its tests,
retaining grouped validation and prior qualified concurrency work.

The next candidate replaces the ordered active-key tree with an exact-key hash
index: borrowed allocation-free probes, owned full-byte identities, stable node
pointers across rehash, and range checks against currently owned keys. Hash
collisions never imply transactional conflicts. Storage/allocator/workers/cache/
routing/compaction settings are unchanged, with no persistent item-scaled index
or fixed resource capacity. It reduces tree comparisons/rebalancing inside the
shared bookkeeping mutex; it does not claim that mutex is eliminated. Qualified
by gate155vxc1ljbl(26core), gate156vz7aq23r(14batch/scan/memory, separate key-selected
transaction fixture, both-engine relational fixtures/reopens/preflights).
Full representative all-phase comparison still required; candidate not accepted.

Common-cost scope remains record reads, version visibility/validation, and
transaction bookkeeping. Delivery's compaction refusal wake storm was a distinct
confirmed regression, now fixed across three comparable large-fold runs. Payment
is the remaining below-Rocks phase in the latest full relational result. Preserve
all other phases, tails, memory and maintenance as acceptance guards; no single
phase or healthy continuation proves the parent task complete.

## 2026-10-07: exact-key index full representative comparison
Packet `/mnt/nvme1/axiom-relational-keyindex.20261007.vz7aq23r` completed PASS with all model, aggregate and reopen checks.
Unchanged production configuration, 999,561,142 records and retained Rocks
`l52_2832`; source/binary/harness frozen. Candidate contains grouped validation
and exact-key hash indexing, replacing the rejected lock-node staging subset.
Separate successful write histories and compaction geometry; single trials,
not isolated or repeated-trial effect estimates.
| Phase | Candidate/s | Previous validation/s | Change | Rocks/s | vs Rocks |
|---|---:|---:|---:|---:|---:|
| load | 3017580.042 | 3008647.331 | +0.30% | 1874755.408 | 1.610x |
| new-order | 26099.450 | 26641.319 | -2.03% | 13914.032 | 1.876x |
| payment | 67835.092 | 65176.573 | +4.08% | 78449.967 | 0.865x |
| order-status | 80807.695 | 76442.839 | +5.71% | 18015.424 | 4.485x |
| delivery | 12677.233 | 12365.805 | +2.52% | 9067.966 | 1.398x |
| stock-level | 10259.059 | 10243.689 | +0.15% | 2524.532 | 4.064x |

Payment remains13.53%below Rocks. The4.08%gain does not finish the task.
NewOrder regressed2.03%,OrderStatus+5.71%,Delivery+2.52%,StockLevel+0.15%;
this is not an all-phase win. Mean/p99-upper committed latency(us):
- new-order: 606.730/1769.471.
- payment: 232.311/753.663.
- order-status: 1187.727/2162.687.
- delivery: 1260.969/3997.695.
- stock-level: 9356.730/12845.055.

NewOrder p99+5.88% and StockLevel p99+6.52% versus previous; those tails remain
explicit guards, not hidden by the Payment result. Reopen30.635022s,finalclose
0.547963s,peakRSS2,816,740KiB. Final process reads1,292,398,276,608B,
writes736,188,272,640B,cancelled0. Routes1,274,949,680B/1,039,233,316entries=
9.814540bits/entry excluding fences; zero duplicate/stale routes,reclamation
errors,obsolete bytes and remaining snapshots. Final tiers[7,3,0,3,1]. Shared
pool allocated2,016,979,976,192B,peak2,064,011,755,520B/cap2,199,023,255,552B.
Delivery encountered another comparable tier2 optional fold:42,878,328,832B
SSTinput(~85.76GB read+write work),33.668569s producer time. Admission log events
0,200,400,600; old162,704-attempt wake storm absent. Totals1,565,986NewOrder,
4,070,117Payment/1,017,175,961,066cents,760,652Delivery all model-checked.

Before launch, safely reclaimed169,679,519,744B/2,563SSTs from completed
diagnostic child zm6fp3df only. Root and all other60,026catalog entries/extents/
validity bits identical; fixed geometry and raw permissions unchanged. All
source/logs/traces/results retained; retired DB explicitly marked non-reopenable.
Receipt `/mnt/nvme1/axiom-pool-retirement.20261007.gc3uliqi/receipt.json`.

Next discriminating check: focused Payment capture after exact-key indexing.
If key-manager wait remains material, remove its measured dependency; if it
falls, pursue the already observed shared read CPU/I/O cost. Existing joint
Payment/Delivery profile and all-phase representative guards remain the scope;
no fresh broad audit or new control. Parent graph/M3–M8 still pending.

## 2026-10-07: key-index attribution and common record dependency

Focused continuation `/mnt/nvme1/axiom-relational-payment-after-keyindex.20261007.5pankj30`
PASS10:17:56Z; all three validations/reopen passed, native/perf exited and raw
restored.5,334,029commits at88,899.932/s is diagnostic-only.30,592CPU samples,
8,330,392scheduler events,zero lost,45out-of-order warnings. Full59.031sresource
coverage:5.474cores,69,192readIOPS,293.204MiB/sreads,50.484MiB/swrites,
0.139620msmeanread,weightedqueue9.728. Shared costs remain, no device ceiling
inferred from this one workload.

Key-manager wait79.781->51.138caller-seconds and CPU3,760->3,291samples despite
more attempts: the exact-key hash index reduced this restriction. Release26.180s,
Acquire24.619s,actual conflicting-key CV~0.253s. Reads606.436s(596.831customer
pread,8.534district); batch23.364s(17.653publicationmutex,2.299exclusiveprep,
1.706shard,1.671sequence fence); snapshots2.851s; validation0.204s. CPU reads
16,114,validation1,229,key3,291,batch2,150,snapshot923,commit1,613,other4,061.

Next common read-path candidate removes an obsolete record-directory dependent
load. Existing profiles locate substantial cycles at Memtable::GetWithSeq's
slot/record loads; Delivery additionally pays RecordForId through ordered scans.
All records already occupy one generation-stable contiguous extent. Every caller
acquires a published slot/log boundary, an immutable ordered view built from it,
or owns the writer lock. Extent initialization precedes publication; reset and
reclamation require quiescence. Therefore direct base+ID addressing preserves
visibility without a separate block-directory acquire. Remove that directory
and its actual memory charge; keep published-slot/log fences,32-byte records,
configured slot geometry and hard memory bounds. No fixed resource capacity added.
New fixture pauses first private mmap, requires independent absent lookup, then
checks concurrent reads/log visibility across three allocation blocks and reset.
Gate1572r4t2ebf running. Not performance accepted; qualify then full all-phase1B
against keyindexvz7aq23r and retained Rocks, including tail and compaction guards.

## 2026-10-07: direct-record candidate rejected; shared lookup overlap next

`directrecordv9si_nko` completed PASS(all model/reopen/raw restoration), but fails
performance acceptance. Compared to retained keyindexvz7aq23r:

| Phase | Direct-record/s | Change |
|---|---:|---:|
| load | 2864481.195 | -5.07% |
| new-order | 27034.981 | +3.58% |
| payment | 66765.579 | -1.58% |
| order-status | 63007.858 | -22.03% |
| delivery | 14434.066 | +13.86% |
| stock-level | 8490.240 | -17.24% |

Reopen30.781802s,finalclose0.644108s,peakRSS2,992,468KiB. Final reads
1,268,808,531,968B,writes736,514,981,888B,cancelled0. Routing1,295,403,408B/
1,041,842,017entries=9.947024bits/entry excluding fences; zero duplicate/stale
routes,reclamation errors,obsolete bytes,snapshots. Poolallocated2,069,637,365,760B,
peak2,071,860,346,880B/cap2,199,023,255,552B. Finaltiers[7,2,0,3,1]. Alltotals
validated:1,622,122NewOrder,4,005,988Payment/1,001,223,271,494cents,866,070Delivery.

Observed common read-amplification contribution: OrderStatus21.109scanpages/
attempt vs13.106,21.081runs vs13.105; zero memtable tail work in both. Its
starttiers[14,6,5,2,1]vs[10,1,6,2,1]. Delivery14.193scanpagesvs14.856 and
falseprobes0.234vs1.690. The optional tier2 fold shifted into StockLevel, which
changedtiers[7,2,5,2,1]->[7,2,0,3,1]; prior StockLevel had no such transition.
This establishes different background geometry/work placement, not isolated
proof that removing one pointer load causes22%slower reads. It nevertheless
fails whole-workload acceptance; no selective Delivery/NewOrder win claim.

Restored ONLY four candidate files from preserved4yt6zv89 after verifying they
matched the frozen failed candidate. Prior grouped validation, exact-key index
and other qualified semantic work remain. Full candidate source/tests/logs are
preserved. No new profile or control to rescue this candidate.

Next measured shared read dependency: serial cache misses while probing all
writer-owned memtable shards. Frozen5pankj30 and shumztb4 CPU stacks locate
GetWithSeq at acquired slot and record loads; disassembly confirms the dependent
slot->directory->record chain. Issue slot prefetches across the configured
eligible shards, then acquire/prefetch their immutable records, then perform the
unchanged real probes. Exact owned-key validation uses the same hints. No new
arrays,queues,batch capacities,record layout/accounting changes or writer
placement changes. Generation pins enclose every hint. Sequence-bound pruning,
full-key comparisons,range tombstones and snapshot resolution remain authoritative.
New fixture exercises absent lookup/prefetch while first mmap is paused, then
concurrent publication across blocks and reset. Gate1597maqcx4z running; full
representative all-phase acceptance required. Parent shared costs/Payment gap,
graph and M3–M8 remain open.

## 2026-10-07: prefetch candidate rejected; shared release dependency next

Packet `/mnt/nvme1/axiom-relational-memprefetch.20261007.tgxehm2n` completed PASS
with model, aggregate, reopen and raw restoration checks. Same production
configuration and retained Rocks control. Source and evidence preserved.

| Phase | Prefetch/s | Change vs keyindex | Rocks/s |
|---|---:|---:|---:|
| load | 2889879.107 | -4.23% | 1874755.408 |
| new-order | 26567.716 | +1.79% | 13914.032 |
| payment | 68448.880 | +0.90% | 78449.967 |
| order-status | 77972.999 | -3.51% | 18015.424 |
| delivery | 12561.282 | -0.91% | 9067.966 |
| stock-level | 9947.418 | -3.04% | 2524.532 |

Payment remains 12.75% below Rocks. The small single-trial gain does not justify
slower load and both read-only phases. Different successful histories/geometry
are a comparability limit, not a reason to repeat a failed candidate indefinitely.
Restored only its three changed files from frozen keyindex after matching
current bytes to the failed packet. No extra profile or new control.
Reopen 30.688809s, final close 0.507720s, peak RSS 2,885,196 KiB. Final reads
1,271,461,462,016 B, writes 736,767,102,976 B, cancelled 0. Routing
1,272,106,144 B / 1,039,306,040 entries = 9.791966 bits/entry excluding fences.
Zero duplicate/stale routes, reclamation errors, obsolete bytes or snapshots.
Pool allocated 2,038,853,271,552 B, peak 2,086,080,086,016 B / 2 TiB capacity.
All totals validated: 1,594,092 NewOrder; 4,108,276 Payment / 1,026,714,444,094
cents; 753,699 Delivery. Final tiers [1,3,0,3,1].

Next measured restriction is shared transaction key bookkeeping: profile5pankj30
attributed 26.180 caller-seconds to Release mutex waits, 24.619 to Acquire,
but only 0.253 to actual conflicting-key waits. Every modifying phase uses
this path. Proposed temporary-owner release queues existing owner nodes for
retirement under the next bookkeeping acquisition, removing the second mutex
wait when no conflicting-key waiter exists. Actual waiters register before a
second retirement drain/conflict check; releasing callers that observe waiters
still take the mutex and notify, preventing a missed condition-variable wake.
No fixed queue capacity, background worker or item-scaled persistent state.
Exact key/range ownership persists through validation and publication; persistent
owners retain their lifecycle. Deterministic wake/lifetime/shutdown/allocation
checks precede a fresh all-phase 1B comparison and latency/memory/cleanup guards.
This addresses one common cost; shared record reads and scan/compaction work
remain explicit contributors. Parent graph and M3–M8 remain unfinished.

## 2026-10-07: queued release qualified for representative evaluation

Temporary owners now enqueue their existing owner nodes on release. The next
bookkeeping acquisition drains retired owners before examining conflicts. An
actual conflicting-key waiter registers before rechecking retired owners and
conflicts; a concurrent releaser which sees a registered waiter takes the mutex
and drains/notifies. Sequentially consistent retirement/registration operations
close the otherwise possible notification-before-wait race. Index destruction
remains under the manager mutex. Close retains nodes referenced by live tokens
until release; every new acquisition and stats/close drain completed owners.
State scales only with concurrent operations and their requested keys/ranges.
No resource constant, worker, persistent key index or configuration change.

Deterministic header-only tests hold the bookkeeping mutex while concurrent
releases finish, and hold both pre-registration and pre-sleep boundaries while
a conflicting range owner releases. Also cover duplicate tokens, forced index
rehash, final drain, release after Close, allocation failures and existing
deadlock/timeouts. Test hooks are absent from production builds. Core gate
161tpgmw06a PASS28; final162xw23p4zb PASS14scan/memory/batch plus key-selected
transaction fixture and both-engine relational models/reopens/preflights.
Standalone ASan+UBSan and TSan both PASS in
`/mnt/nvme1/axiom-queued-release-sanitizers.20261007.9s1f3x7g`. These establish
correctness/dependency behavior, not a throughput gain. All-phase 1B acceptance
against keyindex and retained Rocks remains pending.

## 2026-10-07: queued release rejected; shared routing kernel next

`queuedreleasexw23p4zb` completed PASS, including final model/reopen/raw restore.
Same production configuration and retained Rocks. Rejected: removing the
Release-side mutex wait merely transfers destruction into acquisition's shared
critical section; the all-phase result does not support a system gain. This
experiment does not prove that the global bookkeeping mutex is necessary.
Three candidate files restored from y1k9iic1 after frozen-source identity checks.
Source/tests/sanitizer receipts/full results remain preserved. No new profile
or control to rescue the failed candidate.

| Phase | Candidate/s | vs keyindex | Mean / p99 upper (us) |
|---|---:|---:|---:|
| load | 2846541.535 | -5.67% | n/a |
| new-order | 26572.747 | +1.81% | 595.663 / 1703.935 |
| payment | 64204.936 | -5.35% | 245.374 / 851.967 |
| order-status | 62773.065 | -22.32% | 1529.011 / 3080.191 |
| delivery | 14128.340 | +11.45% | 1131.350 / 3211.263 |
| stock-level | 7980.851 | -22.21% | 12027.659 / 22544.383 |

Payment remains18.16%below Rocks. OrderStatus21.0327scanpages/attempt vs13.1064,
starttiers[15,5,5,2,1]vs[10,1,6,2,1], with zero memtable tail records in both.
StockLevel again carried the optional tier2 fold: [5,2,5,2,1]->[5,2,0,3,1],
whereas keyindex's fold occurred in Delivery. These are observed shared costs
from geometry/compaction placement; separate histories prevent an isolated
causal claim that queued release itself slows read-only code by22%.
Reopen31.195368s, finalclose0.518470s, peakRSS2,964,248KiB. Finalreads
1,256,645,353,472B,writes735,822,041,088B,cancelled0. Routing1,291,616,080B/
1,040,937,175entries=9.926563bits/entry excluding fences; zero duplicate/stale
routes,reclamation errors,obsolete bytes,snapshots. Poolallocated
2,088,416,313,344B,peak2,090,642,440,192B/cap2TiB. Totals1,594,447NewOrder,
3,852,327Payment/962,778,736,698cents,847,742Delivery all validated.

Next shared CPU restriction: packed routing run lookup. Existing Payment
5pankj30 and joint Delivery zm6fp3df profiles attribute about7.6%/8.4%CPU self
to GetByHashInLayout. Retained per-IP samples and exact-binary disassembly
identify its byte-assembly loop(+0x545,497caller samples) and per-word mask
division/load(+0x568/+0x56d,268samples). The routine then recounts earlier
continuation bits before finding the target run. Replace these with bounded
word loads and a single rank/select pass over the same packed bytes and existing
mask vector. No new allocation, representation, memory budget, FPR, configuration,
locking, RCU, migration or route-publication changes. The enclosing chunk lock
and allocator pin continue to cover the entire lookup. Independent scalar
model across widths/partial words/run lengths plus protected-tail pages and
routing integration fixtures precede another full all-phase comparison.
Parent shared bottlenecks/Payment gap, graph and M3–M8 remain open.

## 2026-10-07: packed routing selection qualified and launched

The candidate replaces only GetByHashInLayout's run-location kernel with
FindPackedRouteRunStart. The enclosing RCU/old-or-staging chunk lock and entry
pin, bitmap rank, exact fingerprint matching, candidate order and final atomic
visibility filter remain. Each packed word is read once using the established
bounded loader; mask iteration wraps without division; selection occurs only
in the final word. No allocations, new capacity, representation/FPR/budget or
configuration changes. The scalar model covers every width1..81, varied run
lengths, all ranks/underruns, nonzero tail padding, and protected read-only tails.

Gate163nw8jhsn3 PASS49core+routing; ASan+UBSan7obh_0qqPASS; final1641k41tuiw
PASS14batch/scan/memory plus separate key-selected transaction fixture and
both-engine relational models/reopens/productionpreflights. Only three engine/
test files differ from frozen keyindex; queued release is fully reverted.
Fresh1B packet `/mnt/nvme1/axiom-relational-routesel.20261007.1k41tuiw` launched
11:39:40Z with retained Rocks l52_2832. All-phase acceptance remains pending.
Before launch, scoped retirement fjnnkojm reclaimed only rejected queuedrelease
child's2812SSTs/170700832768B; all71691othercatalog nodes/extents/validity bits
identical. Evidence preserved, old child marked non-reopenable.

## 2026-10-07: routing candidate rejected; common scan dependency remains

`routesel1k41tuiw` passed all model/reopen checks and raw restoration, but did
not pass whole-workload performance acceptance. Three changed files restored
from7sx38aus after frozen-source verification. All engine/test/harness bytes
now match qualified keyindexvz7aq23r. Evidence remains preserved; no new
profile/control/repeat to rescue this candidate.

| Phase | Candidate/s | vs keyindex | Mean / p99 upper (us) |
|---|---:|---:|---:|
| load | 3109097.676 | +3.03% | n/a |
| new-order | 27055.462 | +3.66% | 584.693 / 1835.007 |
| payment | 66613.052 | -1.80% | 236.560 / 753.663 |
| order-status | 84996.966 | +5.18% | 1129.151 / 2064.383 |
| delivery | 12571.143 | -0.84% | 1271.626 / 3866.623 |
| stock-level | 7348.820 | -28.37% | 13062.193 / 17301.503 |

Payment15.09%below Rocks; faster load/NewOrder/OrderStatus do not justify
StockLevel's28.37%loss. Reopen30.999732s,finalclose0.582648s,peakRSS2,852,336KiB.
Finalreads1,267,077,021,696B,writes731,814,834,176B,cancelled0. Routing
1,282,644,176B/1,041,011,632entries=9.856906bits/entry excluding fences; zero
duplicate/stale routes,reclamation errors,obsolete bytes,snapshots. Poolallocated
2,058,193,207,296B,peak2,104,883,150,848B/cap2TiB. Finaltiers[6,5,0,3,1].
Totals1,623,342NewOrder;3,996,797Payment/998,893,229,653cents;754,291Delivery
validated.

Cross-phase observation (candidate vs keyindex): OrderStatus scanpages14.1423
vs13.1064/waves1.0098vs1.0013 per attempt. Delivery scanpages17.3285vs14.8558/
waves2.3686vs1.3678. StockLevel scanpages138.1073vs127.7380/waves19.8756vs8.7421
per attempt, with five Scan calls in both. Its physical reads89,464.94B/attempt
vs91,255.98B/attempt and only28,672Bprocesswrites; no ongoing fold in its steady
interval. Thus extra disk bytes or concurrent compaction cannot explain the
full StockLevel loss. More successive scan waves are an observed shared
Delivery/StockLevel dependency; attribution to their exact planning trigger
remains open. Distinct histories/geometries limit isolated causal inference.

No candidate accepted from a selective phase win. The prior confirmed fixes
remain (validation/pruning, exact-key index, batch preparation, compaction
refusal notifications). Common remaining costs: synchronous record reads;
key-manager bookkeeping for modifying operations; scan run fan-out and wave
dependencies. The pending first graph1B pair will extend equivalent-functionality
coverage to point Gets, adjacency10/100 and traversal10/100 on the restored
qualified engine. This first pair is already authorized by M8; it does not
close the Payment gap or the scan-wave issue. Prepared gate165 will requalify
current binaries/models/preflights before freezing/launching. Parent M3–M8
functional and operational acceptance remains unfinished.


## 2026-10-07 iterator-demand and point-bound relational guard
Packet `/mnt/nvme1/axiom-relational-scanproof.20261007.2osq_fdr`: full functional PASS, complete close/reopen and raw restoration. Same production settings/build flags as keyindex; only configuration-record difference is fresh namespace. Retained Rocks preparedl52_2832 reused. The combined performance candidate remains provisional because every relational phase regressed against keyindex.
| Phase | Candidate/s | / keyindex | / Rocks |
|---|---:|---:|---:|
| load | 2,696,014.9 | 0.893x | 1.438x |
| new-order | 25,456.3 | 0.975x | 1.830x |
| payment | 62,967.9 | 0.928x | 0.803x |
| order-status | 68,279.6 | 0.845x | 3.790x |
| delivery | 12,100.4 | 0.954x | 1.334x |
| stock-level | 9,408.1 | 0.917x | 3.727x |

All five transaction phases count committed transactions; load counts inserted records. Close0.739675s, reopen31.567971s, finalclose0.573793s; peakRSS2,879,816KiB. All model checks pass. Load processreads961,431,420,928B/writes665,740,746,752B versus keyindex963,090,882,560B/666,567,946,240B: nearly identical volume with longer elapsed time, so extra bytes do not explain the load slowdown. Resource sampler covers only the later load interval; do not claim its CPU sum is complete.

OrderStatus consults18.067runs and reads18.087logical scanpages/attempt versus13.105/13.106, with one ScanOnce in both. Delivery consults16.170versus14.628runs and reads16.326versus14.856pages; rounds1.366versus1.368. StockLevel settles at7runs versus14 and uses5ScanOnce calls in both,35versus70run consultations,94.974versus127.738pages,44.673versus81.051decoded pages, but9.239versus8.742rounds. Rounds include cache-served work and are not equal to device waits. This supports the existing local-concentration/refill hypothesis across layouts, while run fan-out and maintenance placement also matter.

Payment false probes fall125114versus231645; pointpages3,849,916versus4,186,503 across fewer completed requests. Point-read/transaction code is unchanged by the nine changed engine files, but changed history/layout, metadata/compaction paths and indirect effects remain possible; do not infer no regression merely from unchanged code. Payment and graphadjacency10 remain below Rocks. Next bounded check: a small run holding the requested forward range should not remain limited by its global database share after results reveal its actual contribution. Preserve initial-wave policy, fixed existing slabs/limits, reverse behavior and all semantics. Point-read dependency and unexplained load/Payment slowdown stay open; a refill fix alone will not close them.

### Local forward contribution estimator: not retained

UPDATE 2026-10-07T15:29Z: NO LIVE BENCHMARK. Local estimator zo4kkz9_ completed functional PASS15:13:37Z, raw restoration PASS, inactive/MainPID0/exit0; sampler10429 reaped. Rates/s: load2734273.865, NewOrder24167.383, Payment62673.327, OrderStatus76546.059, Delivery14309.041, StockLevel7756.043. Relative to keyindex .906/.926/.924/.947/1.129/.756; relative to Rocks1.458/1.737/.799/4.249/1.578/3.072. Close.645315s/reopen31.660408s/finalclose.550450s, HWM3024148KiB. StockLevel overlapped maintenance (116434325504B reads/38219337728B writes), unlike prior steady phases; this does not isolate an estimator defect. Overall guard failed, candidate not retained. Analysis/source/output preserved in packet. Exactly database_scan.cpp, test_database_scan.cpp, root CMakeLists restored15:19:45 from scanproof2osq_fdr frozen source after verifying candidate bytes. Existing build binaries still contain rejected estimator until rebuild.

The bounded concentration fixture reduced rounds from5 to3, but the full relational guard did not establish a net improvement. StockLevel maintenance overlap prevents isolating causality from rates alone. Source was restored to the iterator-demand/point-bound candidate; all failed-candidate evidence remains in `/mnt/nvme1/axiom-relational-localread.20261007.zo4kkz9_`, including `relational-analysis.json`.


## Shared read candidate: completed 2026-10-07T17:59Z

Evidence: `/mnt/nvme1/axiom-relational-sharedread.20261007.38566a24`; functional comparison PASS, permission restoration PASS, no new Rocks control. Combined candidate fails performance acceptance. Same production profile, 999,561,142 loaded records,16 modifying and96 read-only callers,60seconds per phase.

| Phase | Axiom/s | /Rocks | /keyindex | /scanproof |
|---|---:|---:|---:|---:|
| load |2654457.273|1.4159|0.8797|0.9846|
| new-order |25963.372|1.8660|0.9948|1.0199|
| payment |62102.916|0.7916|0.9155|0.9863|
| order-status |79897.700|4.4350|0.9887|1.1702|
| delivery |6767.285|0.7463|0.5338|0.5593|
| stock-level |8784.204|3.4795|0.8562|0.9337|

Close0.702721s, reopen31.640812s, final close0.643398s; peak RSS3,050,100KiB. Final process reads1,378,222,043,136B/writes799,466,364,928B. Payment1.02166 physical point pages per commit (3,806,915/3,726,203),mean commit253.814us versus retained Rocks201.602us. Three point reads/four writes,no scans; low extra routed probes do not explain the remaining latency gap.

Delivery has35.371probes/15.020false probes/21.698total pages per attempt, versus keyindex15.085/1.690/18.228. Point page difference after subtracting scans is5.469 versus3.372. Delivery overlaps226.721GB process reads/114.278GB writes; snapshots/routing candidates and background maintenance are confounded. Do not label the broad false-probe counter an absent-key FPR estimate. Scan fanout16.928versus14.628; actual run geometry changes from[1,6,5,2,1]to[7,0,0,2,1].

Next selected correction: policy service feedback is incorrectly conditional on diagnostic instrumentation and process-global. Production compiles AXIOM_INSTRUMENT=0, so scan/get latency observations are all zero. Extend real-SST accounting regression to both compile modes, demonstrate baseline failure, then wire per-database actual physical I/O service completions without changing diagnostics flags, policy thresholds, production settings or memory capacities. This establishes missing feedback, not yet its performance contribution. Payment point-read latency and other remaining parent requirements stay open.
