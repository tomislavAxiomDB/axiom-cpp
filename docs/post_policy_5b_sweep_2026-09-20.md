# Final-policy 5B A/B/C/D/F verification

All five arms completed and validated; detached controller finished
2026-09-20T09:47:31Z. Root bundle:
`/home/ubuntu/axiom-post-policy-abcdf-5b.20260920.oMo21NqI`.
Each arm used a fresh 5B database, 16 load/96 workload threads, 64KiB cache,
the original properties/environment/harness, and exactly the E-tested binary
`52ef27aac6134816ad9bab58a547c0afc8c42307cfcd62532ce32f5577dfadfd`.
A/B/D/F ran 1B transactions each; C ran 500M. F counts a read-modify-write as
one transaction, not two calls. No engine edits, builds or profilers overlapped.

## Throughput and total cost

References are the existing completed uncapped-FD 5B Axiom controls under
`/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm/runs/`, not RocksDB or
new control runs. Per-arm `comparison-vs-original.json` contains full telemetry.
These are individual completed arms, not repeated-run confidence intervals.

| Workload | Original txn/s | Latest txn/s | Change | Workload CPU/txn | Load + run + cleanup time |
| --- | ---: | ---: | ---: | ---: | ---: |
| A | 1,534,770 | 1,541,060 | +0.41% | -3.42% | +3.58% |
| B | 657,236 | 871,670 | +32.63% | -24.06% | -11.18% |
| C | 424,786 | 484,718 | +14.11% | -18.31% | -2.33% |
| D | 786,743 | 1,130,570 | +43.70% | -33.45% | -11.76% |
| F | 757,168 | 803,087 | +6.06% | -9.46% | -0.01% |

B additionally compared to the earlier young-run candidate: 871,670 vs 873,122
txn/s (-0.17%), CPU/txn -0.91%, total time -0.49%. D: 1,130,570 vs 1,129,360
(+0.11%), CPU/txn -3.34%, total time -0.80%. Thus those earlier gains were
retained in this latest binary; do not attribute their entire original-control
delta to the final scan-policy change alone.

| Workload | Load seconds | Workload seconds | Cleanup seconds | CPU microseconds/transaction |
| --- | ---: | ---: | ---: | ---: |
| A | 1580.26 | 648.904 | 9.25120 | 10.93582 |
| B | 1556.00 | 1147.220 | 8.59458 | 16.26922 |
| C | 1556.36 | 1031.530 | 8.64496 | 23.03488 |
| D | 1561.37 | 884.506 | 8.60712 | 12.06414 |
| F | 1588.93 | 1245.200 | 8.46588 | 19.56450 |

A is workload-throughput flat but total-time worse; F's workload gain is offset
by load time. Those are not end-to-end speedups. Low foreground loading windows
with substantial device read/write traffic occurred and remain in the totals.

## Latency and memory

Pairs below are original -> latest. Routing BPE explicitly excludes fences.

| Workload | Read p99, microseconds | Peak RSS, GiB | Routing bits/entry | Final disk runs |
| --- | ---: | ---: | ---: | ---: |
| A | 448.00 -> 451.07 | 7.740 -> 7.287 | 10.792 -> 9.919 | 20 -> 16 |
| B | 1010.17 -> 363.52 | 7.758 -> 7.314 | 7.950 -> 9.989 | 4 -> 20 |
| C | 972.80 -> 450.30 | 7.821 -> 7.282 | 9.689 -> 9.964 | 3 -> 11 |
| D | 1013.76 -> 337.92 | 7.768 -> 7.354 | 7.991 -> 9.948 | 5 -> 17 |
| F | 577.53 -> 378.11 | 7.796 -> 7.374 | 10.276 -> 9.910 | 17 -> 20 |

Read p99.9 pairs, microseconds: A 1562.62 -> 1585.15; B 1854.46 -> 502.53;
C 1750.02 -> 616.45; D 1840.13 -> 498.94; F 1586.17 -> 1073.15.
The retained-run density tradeoff in B/D remains visible and was explicitly
accepted by the user earlier; lower peak RSS does not erase greater final routing
bytes. C routing grew modestly too. No FPR/namespace/transient limit was relaxed.

## Resource and validation details

Changes versus the original controls; whole-process values include load and cleanup.

| Workload | Workload reads | Workload writes | Whole CPU | Whole reads | Whole writes |
| --- | ---: | ---: | ---: | ---: | ---: |
| A | +0.11% | -0.72% | +1.37% | +7.16% | +6.61% |
| B | -38.65% | -98.13% | -11.64% | -15.99% | -17.84% |
| C | -22.58% | -99.89% | -3.88% | -4.60% | -5.24% |
| D | -45.24% | -97.71% | -13.34% | -17.26% | -17.72% |
| F | -10.08% | -53.66% | -2.34% | +1.10% | +1.30% |

Query FPR exactly matched each control: A/B/C/F 0.035683; D 0.036062, using
one million negative probes per run. Mean false candidates original -> latest:
A 0.037726 -> 0.037673; B 0.036427 -> 0.036522; C 0.036329 -> 0.036329;
D 0.036721 -> 0.036721; F 0.037677 -> 0.037614.

All arms passed the unchanged benchmark validator, including read/scan/decode,
WAL completion/errors, telemetry coverage, cache construction and operation mix.
All zero-scan arms recorded zero optional scan-fold claims and zero scan-admission
requests/waits. Required write-progress compaction was not disabled. No production
stable-young-generation claim was recorded: this sweep verifies scheduling/work
elimination, not production speed of that separately regression-tested kernel.

4,551 complete emitted memory-profile checks had no bound violations; nine
interleaved lines were incomplete (A/B/C/D/F: 1/1/2/2/3). This covers emitted
profiles, not unobserved peaks. Final immutable/queued sets, pipeline reservations
and routing scratch reservations drained to zero in every arm.

The controller and all five child services are inactive, all tracked processes
absent. Campaign/input/result/comparison hashes reverified after completion;
raw permissions restored to root:disk 0660, no device users. All evidence remains
on root. The last F raw database remains disposable NVMe data; it was not removed.
No commit or push was performed. No new workload is running or queued.

The earlier E result remains 130,950 vs 112,381 txn/s (+16.52%) with total time
-4.74%, but CPU/txn +4.57%, workload writes +56.11%, and p99 +8.60%. This sweep
does not erase those scan coalescing tradeoffs or establish true mixed point-read /
write / scan behavior. See `young_run_scan_policy_2026-09-19.md` for that evidence.
