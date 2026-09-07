# Deferred reads for durably covered scan sources — 2026-09-07

Follow-up implementation to `scan_stall_investigation_2026-09-07.md`, resumed
at 09:30 UTC. The earlier uninstrumented cleanup-sync comparison delivered
almost equal scan-page bandwidth (2530.74/2517.65 MiB/s) but different pages
per transaction (6.03/5.77). This change removes redundant source reads while
their contents are already covered by a durable compaction destination.

## Implementation and invariants

- Scan still leases **every** published physical run under the existing
  resolver-lifetime and metadata locks; all locks are released before I/O.
- A source is deferred only when an explicit source range redirect, or the
  existing bottom transition, covers the scan's start key. Its destination
  must exist in the same snapshot and publish a covering interval no wider
  than the source redirect. Recency and failed fence lookup are not proof.
- Boundary spans point into the immutable destination metadata owned by the
  leased snapshot, never into the mutable redirect map. No boundary strings
  are copied per source; no item-count-scaled memory or on-disk format changes.
- A deferred source contributes an inclusive boundary marker to the merge
  heap. Real records at that boundary sort first. If the result limit is met
  inside coverage, the source does no fence resolution or disk read.
- At the first boundary crossing, all deferred sources are positioned and
  submitted in one initial-read batch. Each resumes strictly after its covered
  endpoint. Stale heap markers are ignored. Required read errors still fail
  the scan; none are suppressed.
- Self, missing-target, and chained redirects retain ordinary source reads.
- TRLMap, tiers, source retirement, file leases, direct-I/O alignment, caches,
  and durable metadata publication are unchanged. The previous post-limit
  cursor-advance fix remains in both comparison arms.

`AXIOM_SCAN_DEFER_COVERED=0` restores the previous eager source reads on the
same binary; default/unset/1 enables deferral. Two database-sized counters
report deferred/resumed cursors. Their atomics are touched only when nonzero.
`AXIOM_SCAN_PROGRESS=1` enables counter sampling on the existing routing sampler
without enabling phase traces or hot-path instrumentation. It adds no thread.

## Focused regression

Real flushed SSTs: two source versions and a destination containing two
disjoint covered intervals. Test-only friendship follows existing test-peer
practice and publishes the same immutable metadata/redirect snapshot as the
fragment callback; no production timing hooks or fake I/O.

| Case | Pages | Waves | Deferred / resumed |
| --- | ---: | ---: | ---: |
| No redirect control | 3 | 1 | 0 / 0 |
| Inside coverage | 1 | 1 | 2 / 0 |
| Exactly the inclusive last key | 1 | 1 | 2 / 0 |
| Cross the boundary | 3 | 2 | 2 / 2 |
| Destination absent | 2 | 1 | 0 / 0 |
| Self or chained redirects | 3 | 1 | 0 / 0 |
| Bottom transition | 1 | 1 | 2 / 0 |

The same executable with `AXIOM_SCAN_DEFER_COVERED=0` fails the optimized
expectation with three pages instead of one. Enabled, the test passes in
0.21 s. It also checks range gaps/suffixes, newest values from an unrelated
run and a memtable, empty starts, restart, 2,000 concurrent model-checked
scans during 500 metadata replacements, and release of every run lease.

Ten uninstrumented gates passed in **18.83 s**: database_scan,
database_scan_feedback, database_scan_limit, database_scan_coverage,
runmeta_streaming, runmeta_fragments, compaction_reader_lifetime,
bottom_epoch_crash_recovery, uring_eintr, io_scheduler_latency. The expanded
missing/self/chained guard regression also passed separately in 0.21 s.

Benchmark binary: `third_party/YCSB-cpp/build-axiom-noinst-scanstall/ycsb`.
SHA-256 `2c4555ea2b6f28187aa82d25c70540164dbfdba95fff33a2d3f89921c3d39e31`.
Both adapter and core use `AXIOM_INSTRUMENT=0`. The table above is a focused
work/correctness regression; representative workload results follow below.

Logs: `/tmp/axiom-scan-coverage-gates.log`,
`/tmp/axiom-scan-coverage-guard-test.log`,
`/tmp/axiom-scan-coverage-legacy-test.log`.

Seven normal/instrumented gates passed in **12.60 s** (all four database scan
tests, runmeta_fragments, bottom_epoch_crash_recovery, and
compaction_reader_lifetime). Three diagnostic-tool tests passed in 4.229 s.
Whitespace checks passed. No commits made.

## Representative same-binary comparison

1B load / 100M Workload E operations / 96 clients, 120-byte payload,
scan lengths 1–100, page cache 0, idle fold 3000 ms, L0 minimum 1. Both arms
use the binary hash above, scheduler off, phase tracing off, optimized
fragment cleanup unchanged, and `AXIOM_SCAN_PROGRESS=1` on the existing
sampler. No builds, BPF, or additional fio probes overlap the timed arms.

Control (`AXIOM_SCAN_DEFER_COVERED=0`) launched **09:46:17 UTC**:

- Unit `axiom-ycsb-range-e-coverage-noinst-off-20260907T094617Z.service`.
- Directory `/mnt/nvme1/axiom-coverage-noinst-off.20260907T094617Z.Kn027K`.
- Service PID 3193748; YCSB PID 3193918; scan samples
  `routing-samples.tsv.scans.tsv` inside that directory.
- Pre-fio Rmax/Wmax 322.8/3367.7 MiB/s; combined read/write
  123.6/3258.9 MiB/s; read p99 solo/mixed 367/578 us.
- Load completed in 648.968 s (1,540,910 ops/s); scan phase began
  09:58:37 UTC. The 20–40 s control windows reproduced the fold slowdown:
  21.3–28.0 K transactions/s, 14.31–14.32 pages/scan, 12 runs/scan,
  2.39–2.40 waves/scan. These are ongoing windows, not final results.

The second arm changes only `AXIOM_SCAN_DEFER_COVERED` to 1. No benchmark stop
has been requested; the user's request to stop ending turns is not a request
to stop a benchmark. The two earlier cleanup-comparison services were both
confirmed exited before this pair was launched, and their stores are retained.

### Completed control foreground

The control completed all 100M operations at 10:13:47 UTC. Database exit 0;
post-fio and wrapper completed at 10:15:23 UTC, exit 0.

- Run 910.239 s, 109,861 transactions/s; load 648.968 s.
- 95,001,476 scans, 4,998,524 inserts, 4,797,648,089 returned items.
- Scan mean / p99 / p99.9 / p99.99: 904.17 / 5500.93 / 9502.72 /
  13942.78 us. Insert mean / p99: 3.39 / 10.21 us.
- 6.05 pages, 5.76 decoded pages, 1.43 waves, 3.89 physical runs per scan;
  24,772.33 application read bytes per scan. Deferred/resumed both zero.
- Four physical runs at foreground end; six idle folds and five idle L0 closes.
- Maximum RSS 2,112,884 KiB; routing 1,156,188,064 bytes / 1,004,998,524
  physical routes = 9.203500593400 bits/entry, excluding fences.
- Negative-probe FPR 4.2296%; 0.043224 false candidates per negative probe.
- Cleanup 5.01101 s; scan/database/decode errors all zero.
- Large fold finalization times included 13.23 s and 16.23 s. The later
  fold retired after the 250 s progress tick; throughput rose from 21.8K
  at 250 s to 107.3K at 260 s and about 161K afterward. Timing is bounded
  by progress ticks, not an exact phase-trace timestamp.
- Post-fio Rmax/Wmax 324.7/3364.8 MiB/s; combined read/write
  121.9/3258.3 MiB/s; read p99 solo/mixed 354/561 us. Calibration stayed
  close to pre-fio (322.8/3367.7 MiB/s solo).

### Optimized arm launched

Launched 10:15:46 UTC, after the control wrapper exited and read-only checks
confirmed the unit inactive and no YCSB/axiom-cpp/fio processes. Rechecked
the binary SHA-256 immediately before launch: unchanged. Same parameters,
only `AXIOM_SCAN_DEFER_COVERED=1`.

- Unit `axiom-ycsb-range-e-coverage-noinst-on-20260907T101546Z.service`.
- Directory `/mnt/nvme1/axiom-coverage-noinst-on.20260907T101546Z.R9hirF`.
- Service started 10:15:47 UTC, PID 3208224; YCSB PID 3208444; load began
  10:17:18 UTC. Pre-fio Rmax/Wmax 338.0/3377.4 MiB/s; combined read/write
  131.2/3258.2 MiB/s; read p99 solo/mixed 342/610 us. Solo read calibration
  is 4.1% above the control's post-fio (not an equal-device-ceiling claim).
- Load 624.213 s (1,602,020 ops/s); scans began 10:27:42 UTC. The first
  30 seconds confirmed real deferrals (36,414 deferred / 0 resumed at the
  sampled point), but these early counters are not an end-to-end result.
- During the first large fold, actual ten-second scan-counter deltas showed
  13.00 published runs/scan, 7.000 deferred sources/scan, 8.19 pages/scan,
  and 79,962 scans/s in the window ending about 10:29:10 UTC; resumed/scan
  rounded to zero and errors were zero. Source leases and accounting still
  include the deferred runs. This directly confirms work removal before
  physical source retirement, not a cache hit or reduced read concurrency.
- That fold's body/finalization/total were 79.21/0.15/84.67 s versus the
  control's 74.98/13.23/93.35 s. This is an observed adjacent-run difference,
  not proof that all filesystem finalization stalls are eliminated.

### Completed optimized foreground and comparison

Optimized completed all 100M operations at 10:41:43 UTC; database exit 0.
Post-fio and wrapper completed at 10:43:18 UTC, exit 0. Final checks at
10:44:15 UTC confirmed the service inactive, no YCSB/axiom-cpp/fio processes,
and a clean `git diff --check`. Both database stores and all logs are retained;
no benchmark was stopped and no data was deleted.

Optimized post-fio Rmax/Wmax 338.2/3344.0 MiB/s; combined read/write
129.9/3258.8 MiB/s; read p99 solo/mixed 326/553 us. Solo read calibration was
stable within this arm (338.0 to 338.2 MiB/s) but about 4–5% higher than the
control arm (322.8 to 324.7 MiB/s). Writes and mixed bandwidth were similar.

| Metric | Control: eager sources | Optimized: covered sources deferred |
| --- | ---: | ---: |
| Load seconds | 648.968 | 624.213 |
| Load ops/s | 1,540,910 | 1,602,020 |
| Run seconds | 910.239 | 841.248 |
| Run ops/s | 109,861 | 118,871 |
| Scan mean, us | 904.17 | 835.16 |
| Scan p99, us | 5500.93 | 4530.18 |
| Scan p99.9, us | 9502.72 | 7901.18 |
| Scan p99.99, us | 13942.78 | 12902.40 |
| Insert mean / p99, us | 3.39 / 10.21 | 3.44 / 10.38 |
| Pages / decoded pages per scan | 6.05 / 5.76 | 5.97 / 5.72 |
| Waves per scan | 1.43 | 1.44 |
| Published physical runs per scan | 3.89 | 4.02 |
| Deferred / resumed source cursors | 0 / 0 | 17,246,277 / 7 |
| Application read bytes per scan | 24,772.33 | 24,463.28 |
| Application scan-page MiB/s | 2465.71 | 2634.61 |
| Maximum RSS, KiB | 2,112,884 | 2,102,372 |
| Routing bytes, excluding fences | 1,156,188,064 | 1,150,085,056 |
| Physical routes | 1,004,998,524 | 1,004,999,724 |
| Routing bits per physical route, excluding fences | 9.203501 | 9.154908 |
| Negative query FPR | 4.2296% | 4.3598% |
| False candidates per negative probe | 0.043224 | 0.044588 |
| Cleanup seconds | 5.01101 | 3.80565 |
| Load + run + cleanup seconds | 1564.21801 | 1469.26665 |
| Foreground-end runs / idle folds / idle L0 closes | 4 / 6 / 5 | 4 / 6 / 5 |
| Scan / database / decode errors | 0 / 0 / 0 | 0 / 0 / 0 |

Optimized counts: 95,000,276 scans, 4,999,724 inserts, 4,797,626,395 returned
items. Both arms use 1M negative probes for FPR. The optimization changes no
TRLMap/FPR policy; the observed FPR is slightly higher but remains below the
unchanged 5% governor target. No durability barrier, read concurrency, or
item-count-scaled memory/cache was traded for speed.

Observed adjacent-pair result: **8.20% higher throughput**, 68.991 s less run
time (7.58%), 17.65% lower scan p99, and 24.05% less cleanup time. Load does
not exercise the changed Scan path, so its 24.755 s difference is run-to-run
variation, not a scan-optimization win. The binary was unchanged between
arms, but this is one adjacent pair, not a replicated causal confidence
interval: initial load/layout timing and the read calibration differ.

The second large fold body/finalization/total was 99.45/0.17/103.69 s, versus
128.72/16.23/146.71 s in control. Its completion followed the optimized
190 s progress tick versus control 250 s. Finalization encompasses more than
fsync; phase tracing was intentionally disabled. These two observed short
finalizations do not establish that every possible XFS journal stall is fixed.

Whole-run application read bytes fell only 1.25%, while throughput rose
8.20%: do not interpret cumulative page averages as a matched-layout replay
or attribute the entire gain to fewer bytes. The direct evidence of work
removal is the same-snapshot 13-run / 7-deferred / 8.19-pages window above,
together with the deterministic eager-versus-deferred regression. Application
MiB/s counts submitted scan pages, not device request bandwidth or fio Rmax.

### Thirty-second progress intervals

Thousands of completed workload operations/s; elapsed time starts at the
scan/insert phase, excluding load. These are interval rates, not cumulative
averages. Different insert progress shifts flush/fold timing, so equal elapsed
times do not always have equal physical run counts. At 360 s, optimized had
completed 33.765M operations versus control 25.010M (+35.0%). Both eventually
completed all 100M; shorter terminal intervals are reported separately.

| Run seconds | Control Kops/s | Optimized Kops/s |
| --- | ---: | ---: |
| 0–30 | 28.6 | 28.6 |
| 30–60 | 24.7 | 28.8 |
| 60–90 | 25.0 | 61.0 |
| 90–120 | 50.5 | 62.3 |
| 120–150 | 21.7 | 40.8 |
| 150–180 | 45.6 | 36.1 |
| 180–210 | 36.7 | 135.7 |
| 210–240 | 24.3 | 160.7 |
| 240–270 | 96.8 | 160.8 |
| 270–300 | 160.8 | 149.6 |
| 300–330 | 161.2 | 130.5 |
| 330–360 | 157.8 | 130.6 |
| 360–390 | 130.1 | 130.6 |
| 390–420 | 130.5 | 130.4 |
| 420–450 | 130.4 | 130.7 |
| 450–480 | 130.4 | 130.0 |
| 480–510 | 130.6 | 140.6 |
| 510–540 | 130.2 | 160.4 |
| 540–570 | 129.2 | 160.4 |
| 570–600 | 160.5 | 160.3 |
| 600–630 | 160.3 | 160.1 |
| 630–660 | 160.1 | 137.2 |
| 660–690 | 160.3 | 130.2 |
| 690–720 | 146.6 | 129.8 |
| 720–750 | 129.8 | 130.0 |
| 750–780 | 129.8 | 130.1 |
| 780–810 | 129.9 | 129.9 |
| 810–840 | 129.5 | 116.5 |
| 840–870 | 129.8 | finished at 841.248 s |
| 870–900 | 128.2 | finished |

Final partial intervals: optimized completed the remaining 15,939 operations
after its 840 s tick; control completed 702,090 after its 900 s tick. They
include worker drain and are not full thirty-second intervals.

The final progress ticks are rounded seconds (optimized 841, control 910);
the precise total durations are 841.248 and 910.239 s. Use those totals for
whole-run throughput, not rounded final tick times.
