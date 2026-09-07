# Covered-source scan deferral with a 512 MiB page cache — 2026-09-07

Requested follow-up to `scan_coverage_defer_2026-09-07.md`. The completed
scan/metadata fixes, tests, and reproducibility tooling were committed as
`b051f12d66f6f928d82f0ee83ac005a9cead7c52` before this run. Pre-existing
scratch-prewrite experiments and unrelated artifacts were left uncommitted
and untouched. The benchmark binary includes that same pre-existing work
as the preceding cache-off comparison; no rebuild or source changes intervene.

## Run identity and parameters

- Launch: 2026-09-07 10:53:55 UTC.
- Service PID 3225224; YCSB PID 3225435; load began 10:55:26 UTC,
  scan phase began 11:05:36 UTC. The captured command confirms
  `axiom.page_cache_bytes=536870912`.
- Unit: `axiom-ycsb-range-e-coverage-noinst-cache512-20260907T105355Z.service`.
- Directory: `/mnt/nvme1/axiom-coverage-noinst-cache512.20260907T105355Z.Fvp2Bq`.
- Binary: `third_party/YCSB-cpp/build-axiom-noinst-scanstall/ycsb`.
- SHA-256: `2c4555ea2b6f28187aa82d25c70540164dbfdba95fff33a2d3f89921c3d39e31`.
- Uninstrumented; 1B load, 100M Workload E operations, 96 clients,
  95% scans / 5% inserts, Zipfian keys, uniform scan lengths 1–100,
  120-byte values, WAL enabled.
- Only workload-setting change from the preceding optimized arm:
  `RANGE_E_AXIOM_PAGE_CACHE_MB=512`, mapped to `axiom.page_cache_bytes=536870912`.
- Covered-source deferral enabled; scheduler off; phase tracing off;
  `AXIOM_RUNMETA_PRUNE_SYNC=0`; `AXIOM_SCAN_PROGRESS=1`; idle fold 3000 ms;
  `axiom.fold_l0_min_runs=1`. TRLMap and tiering settings unchanged.
- Previous optimized cache-off run:
  `/mnt/nvme1/axiom-coverage-noinst-on.20260907T101546Z.R9hirF`.
  It completed all 100M operations in 841.248 s (118,871 ops/s), scan p99
  4530.18 us, cleanup 3.80565 s, maximum RSS 2,102,372 KiB, errors zero.

The prior run and both fio brackets exited successfully before launch;
read-only process checks found no YCSB/axiom-cpp/fio, and the launcher repeated
its serial-run guard. 906 GiB was available. No stop request applies to this
run. Both arms retain their stores, raw logs, timestamps, and launch settings.
The wrapper brackets this run with pre/post fio; no builds or additional
probes overlap its measurement. There was about ten minutes of idle/setup
between runs, so use the new brackets and do not assume an unchanged device
ceiling or claim that all differences are caused by caching.

## Results

Pre-fio: Rmax/Wmax 363.6/3377.3 MiB/s; combined read/write 119.5/3258.5
MiB/s; read p99 solo/mixed 301/700 us. Solo read calibration is 7.5% higher
than the preceding cache-off arm's 338.2 MiB/s post-fio, while solo write
and mixed bandwidth are similar.

All 100M operations completed at 11:15:07 UTC; database exit 0. Post-fio
and the tracked wrapper completed at 11:16:43 UTC, exit 0. Final checks
confirmed the unit inactive, no YCSB/axiom-cpp/fio processes, and the original
binary SHA-256 unchanged. No benchmark was stopped and no store was deleted.

Post-fio: Rmax/Wmax 312.8/3342.8 MiB/s; combined read/write 125.9/3258.0
MiB/s; read p99 solo/mixed 367/561 us. The solo read ceiling moved from
363.6 to 312.8 MiB/s within this arm (about -14%). The prior cache-off arm
bracketed 338.0 to 338.2 MiB/s. Neither a constant device ceiling nor a simple
uniform hardware advantage should be assumed across the cached workload.

| Metric | Optimized, cache off | Optimized, 512 MiB cache |
| --- | ---: | ---: |
| Load seconds | 624.213 | 609.671 |
| Load ops/s | 1,602,020 | 1,640,230 |
| Run seconds | 841.248 | 571.095 |
| Run ops/s | 118,871 | 175,102 |
| Scan mean, us | 835.16 | 536.71 |
| Scan p99, us | 4530.18 | 2678.78 |
| Scan p99.9, us | 7901.18 | 7475.20 |
| Scan p99.99, us | 12902.40 | 13721.60 |
| Insert mean / p99, us | 3.44 / 10.38 | 3.29 / 11.32 |
| Total page demand / decoded pages per scan | 5.97 / 5.72 | 5.80 / 5.54 |
| Pages served from cache per scan | 0 | 2.026916 |
| Approximate device-read pages per scan | 5.97 | 3.771966 |
| Waves per scan, including cache-only batches | 1.44 | 1.45 |
| Published physical runs per scan | 4.02 | 3.87 |
| Deferred / resumed source cursors | 17,246,277 / 7 | 21,533,413 / 0 |
| Maximum RSS, KiB | 2,102,372 | 2,682,448 |
| Routing bytes, excluding fences | 1,150,085,056 | 1,136,576,448 |
| Physical routes | 1,004,999,724 | 1,004,998,372 |
| Routing bits per physical route, excluding fences | 9.154908 | 9.047389 |
| Negative query FPR | 4.3598% | 4.3779% |
| False candidates per negative probe | 0.044588 | 0.044777 |
| Cleanup seconds | 3.80565 | 4.59627 |
| Load + run + cleanup seconds | 1469.26665 | 1185.36227 |
| Foreground-end runs / idle folds / idle L0 closes | 4 / 6 / 5 | 3 / 5 / 3 |
| Scan / database / decode errors | 0 / 0 / 0 | 0 / 0 / 0 |

Cache-on counts: 95,001,628 scans, 4,998,372 inserts, 4,797,696,381 returned
items. FPR in both arms uses 1M negative probes. The observed throughput gain
is **47.30%**, saving 270.153 s of scan-workload time (32.11%). Scan mean/p99
fell 35.74%/40.87%; p99.99 increased from 12.90 to 13.72 ms, so the result
does not improve every latency percentile. Cleanup increased by 0.79062 s,
far less than the saved run time. Peak process RSS rose 566.48 MiB; that
process-wide delta is not an exact cache-bookkeeping measurement.

This is a single same-binary adjacent measurement with a different storage
read calibration and load/layout timing. Same elapsed seconds need not have
the same physical run count; do not attribute the full 47.30% causally to
caching alone. No TRLMap, tiering, WAL/durability, or concurrency setting changed.

## Actual utilization and cache policy

Foreground-end `[axiom-cache]` reports:

- Budget 536,870,912 bytes; 131,072 slots; **131,072 resident pages**.
  All **512 MiB of page capacity was occupied (100%)** at that snapshot.
- Hits 192,560,308; misses 250,708,607; exact lookup hit rate **43.440968%**.
- Inserts 357,787,050; reported CLOCK replacement counter 357,655,978;
  pages invalidated on retirement 31,426. The replacement counter increments
  on selecting a CLOCK victim even when retirement previously cleared it.
- Cache hits correspond to 2.026916 pages/scan and about **34.9536% of total
  scan-page demand** across the entire run. Remaining demand is approximately
  3.771966 device-read pages/scan. The latter ratios use the rounded
  `bytes_per_scan=23752.22` field; occupancy and hit/miss counts are exact.

`pages_per_scan` and `bytes_per_scan` include both cache-served pages and disk
pages. They must not be labeled physical device traffic in a cached arm.
Lookup hit rate differs from the page-demand fraction: Scan probes the cached
prefix, then reads the whole remaining suffix after the first miss. Suffix
pages are not each separate cache lookups. This workload has scans/inserts,
not foreground Get operations; compaction bypasses the cache.

The implementation in `include/page_cache.h` is a **64-shard CLOCK/second-
chance cache**, with a per-shard mutex and a reference bit per slot. Hits set
the reference bit; eviction sweeps clear set bits and replace an unreferenced
slot. It holds 4 KiB SST pages keyed by file incarnation, SST id, and offset;
retired incarnations are invalidated eagerly. Misses still use direct I/O.
The configured 512 MiB covers page storage, not the additional slot/hash-map
bookkeeping. Page buffers are allocated up front but touched as they fill.

Occupancy is printed at foreground end, not in the live scan sampler. The
earlier live estimate of roughly 37% cache-served page demand came from a
settled window (about 4.38 GiB/s application demand versus 2.78 GiB/s device
reads); it was not a measurement of resident-slot occupancy or the whole-run
lookup hit rate. The final counters above supersede that estimate for totals.

## Folding and thirty-second intervals

The first large fold body/finalization/total were 43.73/0.16/46.95 s; the
second was 43.19/0.16/45.44 s. Their completion followed the 60 s and 100 s
progress ticks (tick bounds, not exact phase timestamps). Both arms have
covered-source deferral enabled.

Thousands of completed scan/insert workload operations per second, excluding
load. Last intervals include workers draining their assigned operations.

| Run seconds | Cache off Kops/s | 512 MiB Kops/s |
| --- | ---: | ---: |
| 0–30 | 28.6 | 44.9 |
| 30–60 | 28.8 | 92.8 |
| 60–90 | 61.0 | 83.2 |
| 90–120 | 62.3 | 164.3 |
| 120–150 | 40.8 | 211.6 |
| 150–180 | 36.1 | 209.6 |
| 180–210 | 135.7 | 209.4 |
| 210–240 | 160.7 | 210.3 |
| 240–270 | 160.8 | 195.6 |
| 270–300 | 149.6 | 194.4 |
| 300–330 | 130.5 | 196.8 |
| 330–360 | 130.6 | 190.6 |
| 360–390 | 130.6 | 193.0 |
| 390–420 | 130.4 | 195.2 |
| 420–450 | 130.7 | 190.0 |
| 450–480 | 130.0 | 214.3 |
| 480–510 | 140.6 | 214.4 |
| 510–540 | 160.4 | 209.0 |
| 540–570 | 160.4 | 113.4 |

The cache run completed its remaining 16,429 operations after the 570 s tick,
finishing in 571.095 s. Cache-off continued to 841.248 s; its remaining
intervals are recorded in `scan_coverage_defer_2026-09-07.md`.
