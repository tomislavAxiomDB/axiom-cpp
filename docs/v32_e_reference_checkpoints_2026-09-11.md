# V32 E reference checkpoints for the V35 comparison

Read-only extraction of the completed existing baseline; no new control,
benchmark, profiler or database traversal. Prepared 2026-09-11 while the V35
candidate was in its fresh load. Candidate results are deliberately not
predicted or filled in here.

- Baseline: `/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-E.20260910T232109Z.JaXRJR`.
- Completed status: `/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj/E.completed.status`.
- Candidate: `/mnt/nvme1/axiom-v35-seal-scan-e-2b-t96-E.20260911T052326Z.4UJnjS`.
- Source for every checkpoint and phase below: baseline `run.log`.

Both are intended as 2B-key, 200M-transaction E runs, load 16 / workload 96
clients. Baseline completed with exit 0, 200,000,000 transactions,
189,998,890 scans, 10,001,110 inserts and zero reported scan/DB/decode errors.
Its load was 641.297s at 3.11868M inserts/s; E was 4414.24s at
45,307.9 transactions/s, followed by **77.8058s cleanup**.

## Clock mapping and checkpoints

`Run threads: 96` is at log line 87427. The first workload heartbeat at line
87428 is **2026-09-10T23:31:51Z, elapsed 0s**. This distinguishes workload
checkpoints from the earlier load heartbeats having the same elapsed numbers.

Heartbeat UTC is printed only to whole seconds, and elapsed seconds are
integer counters. The E offsets of phase events below use the nominal anchor
`1789083111000000` Unix microseconds. They have approximately one-second
anchor uncertainty; the engine phase durations themselves use their explicit
`elapsed_us` values and do not share that rounding uncertainty. Do not infer
an exact subsecond workload start from the displayed zero-second heartbeat.

All rates in this section are top-level E transactions/s, not scanned rows/s.
The recent rate is the count difference from the preceding 10s heartbeat.

| E elapsed, s | UTC on September 10 | Total transactions | Completed scans | Cumulative txn/s | Last 10s txn/s | Log line |
| ---: | --- | ---: | ---: | ---: | ---: | ---: |
| 60 | 23:32:51 | 1,435,907 | 1,364,028 | 23,931.8 | 17,217.5 | 87578 |
| 120 | 23:33:51 | 2,340,847 | 2,223,668 | 19,507.1 | 15,850.0 | 87591 |
| 300 | 23:36:51 | 5,529,634 | 5,252,662 | 18,432.1 | 20,953.6 | 87617 |
| 600 | 23:41:51 | 11,548,932 | 10,971,750 | 19,248.2 | 20,909.2 | 87650 |
| 900 | 23:46:51 | 17,924,359 | 17,028,840 | 19,916.0 | 17,789.4 | 87699 |
| 1200 | 23:51:51 | 23,964,820 | 22,767,743 | 19,970.7 | 20,421.3 | 87776 |

## Every merge overlapping E

There are 19 merge operations with production/retirement overlapping the
workload or its cleanup: one load carryover, nine explicit `idle-fold`
starts, eight other upper merges, and one bottom live-stream merge. Bucket
IDs are reused; the row sequence and production-complete log line identify
the operation, not the bucket ID alone.

Input bytes are the exact declared `cooperative-plan input-work-bytes`, not
physical device traffic, output bytes, or memory. `I/P` means input count /
range-task count; all these cooperative plans use eight active workers.
`idle Tn` is the logged input-tier idle-fold selection. `upper` is not a
claim that the merge was itself selected by the idle-fold policy.

Phase durations are seconds from `merge.producers.complete`,
`route.drain.complete`, and `merge-retire-delete`. Retirement includes the
logged retire/delete phase; do not equate it to pure unlink time. The rounded
`total` is the separate `merge ... phases` report, which includes setup and
other work not represented by the three selected duration columns.

| # | Output / selection | Input bytes | I/P | Production, s | Route drain, s | Retirement, s | Total, s | Production-complete line |
| ---: | --- | ---: | --- | ---: | ---: | ---: | ---: | ---: |
| 1 | 53 / load carryover | 7,917,363,200 | 15/30 | 3.491573 | 0.256428 | 0.608375 | 4.70 | 87442 |
| 2 | 62 / upper | 965,144,576 | 8/8 | 0.685088 | 0.106267 | 0.423486 | 1.26 | 87531 |
| 3 | 40 / idle T3 | 190,362,128,384 | 4/128 | 1970.223608 | 2.146245 | 4.565859 | 1982.99 | 88157 |
| 4 | 61 / upper | 314,826,752 | 2/8 | 0.205100 | 0.093435 | 0.015268 | 0.39 | 88232 |
| 5 | 35 / idle T2 | 30,681,583,616 | 4/115 | 348.641925 | 0.303237 | 0.072601 | 350.34 | 88420 |
| 6 | 53 / idle T1 | 1,279,967,232 | 2/8 | 0.658185 | 0.169358 | 0.017606 | 0.96 | 88467 |
| 7 | 61 / upper | 180,486,144 | 2/8 | 0.146982 | 0.116051 | 0.013667 | 0.40 | 88562 |
| 8 | 62 / upper | 180,277,248 | 2/8 | 0.115166 | 0.027218 | 0.017097 | 0.18 | 88668 |
| 9 | 52 / idle T1 | 360,783,872 | 2/8 | 0.312641 | 0.258492 | 0.014902 | 0.62 | 88716 |
| 10 | 32 / idle T2 | 1,640,706,048 | 2/8 | 0.727389 | 0.244306 | 0.022186 | 1.21 | 88764 |
| 11 | 41 / idle T3 | 32,322,301,952 | 2/121 | 564.999614 | 4.739083 | 0.317319 | 571.17 | 88980 |
| 12 | 62 / upper | 180,908,032 | 2/8 | 0.106702 | 0.022963 | 0.014781 | 0.17 | 89069 |
| 13 | 61 / upper | 180,637,696 | 2/8 | 0.113044 | 0.024980 | 0.015997 | 0.18 | 89172 |
| 14 | 52 / idle T1 | 361,562,112 | 2/8 | 0.250234 | 0.161201 | 0.013836 | 0.52 | 89218 |
| 15 | 61 / upper | 180,498,432 | 2/8 | 0.108820 | 0.022343 | 0.014367 | 0.17 | 89320 |
| 16 | 62 / upper | 180,207,616 | 2/8 | 0.117922 | 0.022492 | 0.017712 | 0.18 | 89425 |
| 17 | 53 / idle T1 | 360,726,528 | 2/8 | 0.208345 | 0.104610 | 0.015704 | 0.40 | 89474 |
| 18 | 32 / idle T2 | 722,259,968 | 2/8 | 1.114305 | 0.060049 | 0.190057 | 1.43 | 89522 |
| 19 | 49 / bottom live-stream | 293,248,868,352 | 3/128 | 452.170031 | 2.046984 | 4.693053 | 470.27 | 89786 |

Approximate E offsets identify all phase intervals without repeating a full
UTC timestamp for each small operation. The first operation began during
load, and the last completed after the foreground endpoint.

| # | Producer begins at E s | Producer completes at E s | Retirement completes at E s |
| ---: | ---: | ---: | ---: |
| 1 | -2.195 | 1.297 | 2.214 |
| 2 | 5.544 | 6.229 | 6.774 |
| 3 | 15.467 | 1985.691 | 1992.870 |
| 4 | 1996.960 | 1997.166 | 1997.336 |
| 5 | 2001.360 | 2350.002 | 2350.677 |
| 6 | 2353.732 | 2354.391 | 2354.652 |
| 7 | 2488.343 | 2488.490 | 2488.736 |
| 8 | 2722.287 | 2722.402 | 2722.462 |
| 9 | 2725.486 | 2725.798 | 2726.087 |
| 10 | 2729.214 | 2729.941 | 2730.298 |
| 11 | 2734.315 | 3299.314 | 3304.475 |
| 12 | 3367.975 | 3368.082 | 3368.134 |
| 13 | 3570.649 | 3570.762 | 3570.818 |
| 14 | 3573.840 | 3574.091 | 3574.340 |
| 15 | 3774.233 | 3774.342 | 3774.392 |
| 16 | 4010.006 | 4010.124 | 4010.180 |
| 17 | 4013.239 | 4013.448 | 4013.583 |
| 18 | 4016.615 | 4017.729 | 4018.016 |
| 19 | 4029.385 | 4481.555 | 4488.906 |

## Major-merge completion anchors

Precise producer/retirement UTC timestamps copied from the engine phase
fields, with September 10–11 dates explicit:

| Output | Producer begin | Producer complete | Retirement complete |
| --- | --- | --- | --- |
| 40 | Sep 10 23:32:06.467290Z | Sep 11 00:04:56.690898Z | Sep 11 00:05:03.869573Z |
| 35 | Sep 11 00:05:12.360493Z | Sep 11 00:11:01.002418Z | Sep 11 00:11:01.677218Z |
| 41 | Sep 11 00:17:25.314736Z | Sep 11 00:26:50.314350Z | Sep 11 00:26:55.475080Z |
| 49 | Sep 11 00:39:00.385073Z | Sep 11 00:46:32.555104Z | Sep 11 00:46:39.905845Z |

The producer interval begins a few microseconds after its zero-length
`merge.producers.begin` marker. These table starts use the matching complete
phase's `begin_unix_us`, so they agree with its recorded duration.

Use actual surrounding heartbeats to bracket transaction progress at an
event; do not invent an interpolated exact count. The 2350s heartbeat is
printed between bucket 35's producer-complete and route-drain-complete
markers, despite sharing their whole-second UTC.

| E elapsed, s | UTC on September 11 | Transactions | Context |
| ---: | --- | ---: | --- |
| 1980 | 00:04:51 | 42,494,103 | Before bucket 40 production completes |
| 1990 | 00:05:01 | 42,785,399 | After its production, before retirement completes |
| 2000 | 00:05:11 | 43,503,116 | After its retirement |
| 2340 | 00:10:51 | 50,988,523 | Before bucket 35 production completes |
| 2350 | 00:11:01 | 51,224,830 | After its producer-complete marker, during route drain |
| 2360 | 00:11:11 | 52,291,212 | After its retirement |
| 3290 | 00:26:41 | 108,025,687 | Before bucket 41 production completes |
| 3300 | 00:26:51 | 108,370,899 | After its production, during route drain |
| 3310 | 00:27:01 | 109,520,276 | After its retirement |
| 4410 | 00:45:21 | 199,998,529 | Bottom production still active |
| 4414 | 00:45:25 | 200,000,000 | Foreground endpoint; bottom production still active |

Bucket 49 includes a bottom live-stream/geometry transition and a preceding
lazy-widen drain; it is not comparable to bucket 40's ordinary upper fold.
Its producer and retirement endpoints are in cleanup, so the candidate must
not receive credit for merely moving analogous work beyond its foreground
timer.

## Comparison boundary for V35

At V35's first major completion, report both the production/drain/retirement
durations and the transaction count at the matching elapsed checkpoint.
Check actual input bytes, input count, task count and upper-versus-bottom
mode: matching a bucket number alone is not a geometry match. The same-time
count comparison captures scan/merge coexistence, while the phase comparison
reveals whether write progress improved; neither alone establishes the full
200M-run result.

Later layouts can diverge because faster foreground execution generates
inserts sooner. Keep final throughput, scan correctness, RSS/routing bounds
and cleanup cost visible. The temporary scheduler/trace/affinity V34 run is
diagnostic evidence, not a substitute clean baseline.
