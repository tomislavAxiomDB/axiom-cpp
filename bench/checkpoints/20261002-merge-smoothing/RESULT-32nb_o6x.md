# Merge smoothing step 2 — 5B run 32nb_o6x (2026-10-02)

Build: perf/merge-smoothing 0fec5e4 (settled bottom hold + `[merge-smoothing]`
per-second sampler + caller-slack instrumentation), FPR 0.05, paced mode,
IO scheduler off. Qualified 34/34 (legacy and paced), offered hash
7023220731793515057 for qualification; run offered-stream hash
8670319918756205816 (same as all references).

Root: `/home/ubuntu/axiom-smooth2-run.20261002.32nb_o6x`, result dir
`growth.growth-32nb-o6x/runs/axiom-on-growth-32nb-o6x`. Coordinator state
`SMOOTH2_CANDIDATE_COMPLETE` at 09:12:53Z. Validation PASS; corrected
fold-policy checker PASS (8 claims, 1 commit, 7 preallocation retries).
Device restored root:disk 660.

## Headline numbers

| run | load/s | RSS GiB | completed | rejected |
|---|---|---|---|---|
| smooth2 32nb_o6x | 2.548M | 9.297 | 1734.0M | 306.0M |
| FPR5 44fm254c | 2.615M | 9.119 | 1827.2M | 212.8M |
| L0fix pkljpskx | 2.589M | 9.644 | 1861.5M | 178.5M |
| C2 g5uh29i0 | 2.539M | 9.532 | 1856.3M | 183.7M |
| C2 repeat 3t5nfqc0 | 2.595M | 9.638 | 1856.0M | 184.0M |
| original x0nnr9_k | 2.636M | 9.456 | 1839.7M | 200.4M |
| RocksDB | 0.959M | 11.975 | 1491.1M | 548.9M |
| SplinterDB | 3.449M | 9.373 | 1329.5M | 710.5M |

Get mean (ms) by phase:

| run | 100k | 200k | 350k | 500k | r350k | r200k |
|---|---|---|---|---|---|---|
| smooth2 | **0.18** | 0.88 | 53.10 | 214.73 | 150.30 | **0.31** |
| FPR5 | 0.70 | 70.38 | 68.06 | 182.56 | 31.01 | 0.46 |
| L0fix | 0.42 | 0.36 | 27.68 | 181.44 | 34.27 | 0.50 |
| C2 | 0.47 | 0.37 | 31.63 | 183.75 | 30.37 | 0.45 |
| C2 repeat | 0.41 | 0.44 | 28.32 | 184.28 | 32.80 | 0.76 |
| original | 0.98 | 4.67 | 17.01 | 184.52 | 24.24 | 11.83 |
| RocksDB | 12.21 | 8.33 | 264.20 | 266.56 | 263.26 | 7.37 |
| SplinterDB | 1.35 | 15.77 | 311.27 | 322.97 | 330.25 | 310.86 |

Get p99 (ms): smooth2 0.55 / 20.14 / 263.17 / 584.19 / 534.01 / 0.59;
FPR5 0.57 / 586.24 / 262.40 / 272.38 / 241.28 / 0.58; L0fix 3.15 / 0.68 /
235.65 / 268.54 / 244.22 / 1.12. Rejection %: smooth2 0 / 0 / 1.404 /
38.887 / 15.909 / 0; FPR5 0 / 7.266 / 4.980 / 28.132 / 1.354 / 0.
Full tables: `final_compare_smooth2.txt` (from `final_smooth2.py`);
sampler table `smoothdiag_smooth2.txt` (from `smoothdiag.py`); flush/merge
cycle extraction `flushcycle.py`.

## What step 1 fixed

The settled-tier check removed the race-timed deepen. 44fm254c deepened at
run t=1447 (200k) because `CanGrowYoungPreterminal` read a feeder run
between `MarkRunsRetiring` and `RemoveRun`; this run held through 200k and
350k with `hold_settled=1 needs_mass=1 can_grow=1`. 200k went from 70.38 ms
/ 14.5M rejected (44fm254c) to 0.88 ms / 0 rejected.

Every earlier run deepened at 267–1447 s, all via the race. This run is the
first that exercised the hold as designed.

## What it exposed

1. **The natural deepen lands in overload, unpaced.** The hold released
   only when the optional 67 GB preterminal fold (bucket-55, run t=4500–4616,
   132 GB I/O) supplied mass. Then:
   - t=4630–4874: required deepen merge 56+57 → bucket-65, 561.3 GB input,
     250 s, P=128, ~4.7 GB/s r+w. 500k served fell from ~345k to ~120k/s,
     Get 520–540 ms.
   - t=4883–5515: optional tier-3 idle-fold (4 inputs → bucket-57), 360.8 GB
     input, 636 s, ~1.15 GB/s r+w. r350k served ~260–290k/s, Get 230–250 ms.
   - After both: r350k Get exec 189–207 µs (vs ~240 µs before the deepen),
     Get 6–20 ms, idle callers 13–19; r200k best of all runs.
2. **Held bottom costs read amplification at 350k.** 2410–2830 s: device
   reads 456k/s vs 418k/s in pkljpskx, scan reads 387k/s vs 338k/s, device
   in-flight 101 vs 75, device read latency 221 vs 180 µs, Get exec 229 vs
   195 µs. Consistent with the device curve (~65 + 1.5 µs per in-flight).
3. **Optional pacing rises with load.** Optional rate = pressure × share,
   so optional folds ran at ~1.0–1.16 GB/s during 500k/r350k overload
   (idle callers 0.2–5.5) and the scan-fold policy claimed the big optional
   folds there because avoidable scan bytes are largest at high load.
4. **Tier-0 retirement stall (independent of smoothing).** Every
   tier-0 → tier-1 merge retirement blocks Gets for ~100–300 ms
   (`[tiering] merge … quiesce=0.10–0.33`, delete=0.00). In the stall
   second all ops wait ~48 ms; Get exec mean 238 µs vs 130 µs ⇒ ~96 threads
   × ~180 ms parked in one Get each. Present in every run (pkljpskx too:
   1.4–8 ms seconds early, 49–80 ms at 350k). FPR 5% makes tier-0 merges
   more frequent at 200k (every 40–60 s vs 116–200 s). Leading hypothesis
   (unconfirmed — counters `route_visibility_wait/hold_ns`,
   `retired_reader_wait_ns` exist but are not reported): the quiesce lambda
   (database.cpp ~7183–7268) holds `routed_resolver_lifetime_mutex_`
   exclusively, which Get takes shared at 4269, while it acquires
   `bucket_metadata_mutex_` exclusively and retires metadata
   (`page_cache_->DropIncarnation` walks every slot).

## Smoothing diagnostics (per phase, `[merge-smoothing]` sampler)

| phase | ingest MB/s | keep-up floor MB/s | bg mean MB/s | bg/floor | callers in | cpu-out | idle |
|---|---|---|---|---|---|---|---|
| load | 432.1 | 3166 | 3571 | 1.13 | 11.8 | 4.07 | 0.0 |
| 100k | 2.38 | 19.9 | 96.9 | 4.87 | 14.9 | 1.29 | 79.8 |
| 200k | 4.75 | 39.7 | 55.0 | 1.38 | 28.4 | 2.33 | 65.3 |
| 350k | 8.20 | 68.7 | 81.3 | 1.18 | 87.8 | 2.98 | 5.2 |
| 500k | 7.27 | 61.7 | 880.1 | 14.26 | 93.3 | 2.45 | 0.2 |
| r350k | 6.99 | 73.1 | 932.9 | 12.77 | 87.5 | 3.04 | 5.5 |
| r200k | 4.75 | 50.8 | 64.4 | 1.27 | 29.0 | 2.61 | 64.4 |

Floor = ingest × cumulative amp (8.4 → 10.7). Background ran at 12–14× the
floor exactly in the two phases with ~no spare callers, and near the floor
where 64–80 of 96 callers were idle. 9157 samples, 3 unparsable (sampler
line interleaving; fix with a single write).

## Costs of the instrumentation

Load 2.548M/s vs 2.615M/s (44fm254c), −2.6%; stall time comparable, so the
per-call `CLOCK_THREAD_CPUTIME_ID` reads in caller slack are the plausible
cause (not isolated). RSS +0.18 GiB vs 44fm254c (not attributed).
