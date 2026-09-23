# V39 all-around memory sweep — completed 2026-09-22

Each configuration loaded 5B records, then ran 1B workload A operations.
Multipliers apply to BOTH per-shard memtables and the total pipeline budget.
All used the same V39 engine binary, WAL disabled, a 64KiB micro-cache, raw direct
I/O, 16 load clients and 96 workload clients. The existing completed 2x run is
reused; it was not rerun. No engine, harness or host tuning changed during this
sweep. These are individual measurements, not repeated-run confidence intervals.

Implementation: e27b36054ff116625be8439878b0e88d2f77d7bb.
Binary SHA256: 3d1b151679abe9ce436c44e9112275d87b868891b82e231d8287280d4148fc74.
V39 is an implementation checkpoint, not a storage-format version.

## Main results

| Memory | Load, M inserts/s | A, M ops/s | RSS HWM, GiB | Measured FPR | Live fingerprint K | Routing BPE, excl. fences |
|---|---:|---:|---:|---:|---|---:|
| 1x | 3.47983 | 1.59075 | 7.8914 | 3.5683% | All 37 | 11.1315 |
| 2x, existing | 4.10724 | 1.64993 | 8.2667 | 3.5683% | All 37 | 10.5465 |
| 4x | 4.60981 | 1.78080 | 9.4162 | 5.8357% | 36–37 | 10.7525 |
| 8x | 4.60337 | 1.83905 | 12.2138 | 3.5683% | All 37 | 11.2364 |

RSS is the WHOLE-PROCESS HIGH-WATER MARK, not final RSS. FPR is measured with
1M disjoint negative probes after quiescence. K means each LIVE run's effective
TRLMap fingerprint width, not tier fanout or the width of retired/empty IDs.
K_GLOBAL=37 in all four configurations. Native L0 widths also match37.

4x and8x load throughput differs by only0.14%; treat that as an effective tie,
not a repeatable advantage. Against2x,4x improves load12.2% andA7.9%;8x improves
load12.1% andA11.5%. Against4x,8x provides3.27% moreA throughput at an additional
2.798GiB HWM (29.7%), plus better final fingerprint quality.

## Timing and work

| Memory | Load s | A s | Cleanup s | Total s | Whole CPU s | Device read GiB | Device write GiB |
|---|---:|---:|---:|---:|---:|---:|---:|
| 1x | 1436.850 | 628.633 | 7.50786 | 2072.99086 | 36692.10 | 4327.155 | 4014.202 |
| 2x | 1217.360 | 606.085 | 8.60617 | 1832.05117 | 35342.25 | 3693.458 | 3466.502 |
| 4x | 1084.640 | 561.547 | 8.06460 | 1654.25160 | 33924.63 | 3210.886 | 3023.714 |
| 8x | 1086.160 | 543.759 | 8.04063 | 1637.95963 | 34596.85 | 3101.600 | 2981.994 |

4x and8x reduce total elapsed time9.7% and10.6% versus2x, including cleanup.
Whole-process writes fall12.8% and14.0%; CPU time falls4.0% and2.1%.
These are actual exclusive-device byte counters, not estimates from merge plans.
CPU time is summed on-CPU time, not wall time or inferred lock waiting.

| Memory | Load read GiB | Load write GiB | Load CPU s | Load seconds below4GiB/s | Below3GiB/s |
|---|---:|---:|---:|---:|---:|
| 1x | 3142.730 | 3874.508 | 26588.66 | 236.970 | 20.039 |
| 2x | 2551.129 | 3308.694 | 25273.08 | 170.362 | 30.022 |
| 4x | 2183.517 | 2927.315 | 24093.35 | 324.453 | 33.848 |
| 8x | 2106.860 | 2860.764 | 24207.83 | 289.501 | 119.749 |

Bandwidth thresholds refer to combined reads+writes in approximately10s windows;
they do NOT prove device underutilization, CPU contention or a wait root cause.
Faster configurations can spend more time below a bandwidth threshold while
doing less total work. Load sampling coverage exceeds99.9% in these comparisons.

| Memory | Read mean / p99, us | Update mean / p99, us |
|---|---:|---:|
| 1x | 117.65 / 406.27 | 1.56 / 10.89 |
| 2x | 111.82 / 413.44 | 2.95 / 23.77 |
| 4x | 104.02 / 368.64 | 2.26 / 17.98 |
| 8x | 99.33 / 378.88 | 3.46 / 28.89 |

## What the policy did, and did not, establish

1x performed one oversized fold:192,852,208 resident records plus1,192,764,896
incoming records. 2x performed one:457,780,560 plus2,458,491,968. 4x and8x
performed ZERO oversized folds. The policy was enabled in both; no admitted
claim occurred. Their higher throughput is not evidence of an active oversized-
fold speedup. Memory budgets also change run populations and merge timing.

4x finishes with three live K36 runs:806,015,136 and1,530,909,600 records in the
penultimate tier, and913,128,880 records in the bottom. Together3,250,053,616
physical entries lag globalK by one bit. The other penultimate run contains
1,360,822,784 records atK37. There are only three completed penultimate runs,
not its full four-run ordinary merge cohort. This policy only piggybacks on an
otherwise admitted incoming merge; it does not independently refresh every old
run or eliminate all possible K lag. The measured5.8357% FPR exceeds the nominal
5% target. That limitation remains visible; no extra compaction was forced to
improve the reported final state.

8x finishes with1,774,090,512 records in the bottom and1,481,293,632 immediately
above, all atK37. Final populations and native uniform-width diagnostics agree.

## Validation, reproducibility and evidence limits

All native benchmarks exited0 and completed normal cleanup. All ordinary
validators passed. 4x/8x also passed their corrected policy checks directly.
Their emitted routing-memory bound checks contain no violations (242/124
complete profiles respectively). Final duplicates, route scratch reservations
and pipeline reservations are zero. All tracked units are inactive, original
processes absent, and the raw device is closed and restored to root:disk0660.

1x's FROZEN extra checker incorrectly counted seven identical pre-allocation
claim retries as missing commits. Its original service exit1/validationFAIL,
logs and manifests remain unchanged. A separately checksummed revalidation
proves native exit0, ordinary summaryPASS, the exact checker error, identical
untouched retries before ONE allocation/commit, and all original hashes. The
continuation ran ONLY the still-authorized4x/8x arms; no1x rerun or engine change.

The historical8x merge-work ledger has incomplete flush-event lineage: it
cannot reconcile one old per-input population with the emitted source count.
No aggregate per-input route-work claim is made for that arm. This does not
affect independent measured CPU/device counters, throughput, HWM, FPR, or final
live-run K: final reconstructed populations match native routing counts, and
all final live width bounds are uniformly37. Missing history is not zero work.

Results, raw logs and immutable packets are all on the root filesystem:

- 1x: /home/ubuntu/axiom-v39-pipeline-sweep.20260922.i_0w_yek/runs/1x
- 2x: /home/ubuntu/axiom-oversized-incoming-A-5b.20260922.qg94hep9
- 4x/8x: /home/ubuntu/axiom-v39-sweep-continuation.xx2oxkev/runs/{4x,8x}
- Current completed campaign: /home/ubuntu/axiom-v39-sweep-continuation.xx2oxkev/campaign-status.json
- 1x correction: continuation root / predecessor-revalidation.json
- Per arm: comparison-vs-2x.json (2x uses comparison-vs-control.json),
  geometry.json, live-run-effective-k.json, load-device-bandwidth.json.

Full frozen commands and environment are in each run packet. The code/runner
commits preserve tests and tooling; final comparison.json records all four
resource reports and per-run effective-K results in machine-readable form.
