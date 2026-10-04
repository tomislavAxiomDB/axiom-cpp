# Merge pacing: payback law (v4, kept) and lifetime-averaged decision (v5, rejected)

Scope: the fresh-5B two-hour growth protocol (load, then 100k/200k/350k/500k/r350k/r200k offered
phases) on the raw first 2 TiB of nvme2n1. v4 is commit `2d89c63`. v5 was a refinement on top of it;
it is not merged, and its diff is kept at
`bench/checkpoints/20261003-lifetime-payback/v5-lifetime-payback.patch`.

## v4 (kept)

`include/merge_pace.h`: spare = s/(1-s) x foreground read rate, where s is the idle share. If the
merge's relief exceeds spare, the merge runs unlimited; otherwise it runs at deadline + spare. Range
concurrency follows the rate's share of device reads. Slack and relief are keyed off a grouped claim's
first source tier.

## v5 (rejected)

Change: take the relief > spare decision on the idle share and read rate averaged over the merge's
lifetime, measured from the 200 ms sample boundary before the merge starts, instead of on the latest
200 ms sample. The paced rate still used the instantaneous spare. The aim was to stop noisy samples
flipping heavy-phase merges between paced and unlimited.

Two runs of each binary, interleaved v4, v5, v4, v5 (clr6tdyu, njqxdgpg, vdpeyybi, vh0o81n9). All
four pass validation.

| Get mean ms | 100k | 200k | 350k | 500k | r350k | r200k |
|---|---|---|---|---|---|---|
| v4 / v4 repeat | 0.27 / 0.23 | 0.13 / 0.13 | 15.91 / 15.36 | 180.76 / 181.20 | 20.15 / 21.27 | 0.16 / 0.17 |
| v5 / v5 repeat | 0.23 / 0.23 | 0.16 / 0.14 | 17.50 / 17.92 | 181.58 / 181.42 | 27.88 / 24.60 | 0.19 / 0.18 |
| C2 / C2 repeat | 0.47 / 0.41 | 0.37 / 0.44 | 31.63 / 28.32 | 183.75 / 184.28 | 30.37 / 32.80 | 0.45 / 0.76 |

| | 350k Gets >16 ms | r350k Gets >16 ms | total rejected |
|---|---|---|---|
| v4 / v4 repeat | 13.0% / 12.1% | 17.4% / 17.8% | 173.2M / 174.2M |
| v5 / v5 repeat | 15.1% / 15.1% | 24.0% / 21.5% | 177.0M / 174.6M |

Why v5 failed:
- **No gain where it was aimed.** At 350k, 500k and r350k the true idle share is about 0 (merge-lifetime
  values 0.002-0.009). The lifetime average therefore equals the instantaneous value, and the decision
  does not change.
- **Slightly worse in the heavy phases.** Both v5 runs are worse than both v4 runs at 350k (+2.1 ms
  mean) and r350k (+5.5 ms), with more Gets over 16 ms. The v4-to-v4 spread is 0.55 ms at 350k and
  1.1 ms at r350k.
- **Spikes and folds.** Both v5 runs show a 36-43 ms second in r200k near t~6710; neither v4 run does.
  From the fourth grouped fold on (tiers 1+2 into 3), both v5 runs' folds are progressively smaller than
  v4's. The seventh fold is 54.8/58.0 GB against 62.3/63.3 GB, so the folds land earlier. The mechanism
  was not measured.
- **Single-run differences that did not survive repeats.** v5's better 100k p999 (v4 itself moved
  19.1 -> 6.0 ms) and the 200k 20 ms spike in the first v5 run (absent in the repeat).

## v4 reproducibility

The v4 repeat used the identical qualified binary; its engine sources were verified against a clean
`2d89c63` checkout. Per-phase means are within 0.04-1.1 ms of the first run, and rejections are within
1M of 2,040M offered. v4's ~2x advantage over C2 at 350k holds.

Records: `bench/checkpoints/20261003-payback-pacing/RESULT-clr6tdyu.md`,
`bench/checkpoints/20261003-lifetime-payback/RESULT-njqxdgpg.md`,
`bench/checkpoints/20261004-lifetime-repeat/RESULT-repeats.md` and `final_compare_repeats.txt`.
