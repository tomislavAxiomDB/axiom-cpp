# v2 foreground-load pacing — fh20szte (PASS validation, no-ship)

Root `/home/ubuntu/axiom-fgpace-run.20261002.fh20szte`, tracked unit
`axiom-ycsb-eval-static-phases-growth-fh20szte-…`, state FGPACE_CANDIDATE_COMPLETE,
exit 0, validation PASS, device restored root:disk 660. Table: `final_compare_fgpace.txt`.

| Get mean ms | 100k | 200k | 350k | 500k | r350k | r200k |
|---|---|---|---|---|---|---|
| v2 fh20szte | 0.22 | 0.14 | 189.87 | 2066.30 | 212.33 | 0.25 |
| v1 744t252t | 0.16 | 0.14 | 94.81 | 230.88 | 174.37 | 0.24 |
| C2 g5uh29i0 | 0.47 | 0.37 | 31.63 | 183.75 | 30.37 | 0.45 |
| C2 repeat | 0.41 | 0.44 | 28.32 | 184.28 | 32.80 | 0.76 |

Load 2.625M/s, RSS 8.85 GiB. Before the failure, 350k t=2400-2730: Get mean 5.41 ms, 0 rejected
(C2 30.4, C2 repeat 18.8, pkljpskx 26.5, v1 74.8): the best 350k window of any run.

## Failure
t~2730: optional grouped upper-resident fold, first-source-tier=1, source-tier=2 -> 3, 15 GB input,
57 ranges (out=bucket-51). It ran 1957 s on one range at a time (peak-running=1). first-slack 3.86 GB,
min-rate 320 KB/s, mean idle share 0.00095.
- The claim consumes tier 1, so no tier-0 merge can run. L0 rose to 16 runs and runs/scan went from
  5.5 to 21. Writes then stalled (ingest 0.3 MB/s), and the rate law collapsed: its deadline term
  tracks ingest and its spare term tracks idle callers, so both fell toward zero. 13k/s served,
  Gets ~5 s, from t~3400 to t~4740.
- Bug 1: slack and upstream were keyed off t (the deepest source tier). The tier-1 room therefore
  counted toward slack although the claim itself held tier 1, so the slack never reached 0.
- Bug 2: the law has no benefit term. Idle share stays ~0.004 under backlog, so required tier-0
  merges were paced to their deadline (106 s, 1 range) and then burst unlimited on 7 ranges once
  their slack reached 0.
C2 ran the same folds at ~1 GB/s (scan-fold OptionalIoByteRate, terminal-share ~0.44).

Fix: v3 relief pacing, `bench/checkpoints/20261003-relief-pacing/`.
