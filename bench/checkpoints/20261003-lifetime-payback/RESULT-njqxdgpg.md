# v5 lifetime payback — njqxdgpg (PASS validation, no-ship vs v4)

Root `/home/ubuntu/axiom-lifetime-run.20261003.njqxdgpg`, state LIFETIME_CANDIDATE_COMPLETE,
unit Result=success / exit 0, validation PASS, device restored root:disk 660.
Full table: `final_compare_lifetime.txt`.

Change vs v4 (include/merge_pace.h, src/database.cpp): the relief > spare decision uses idle share
and read rate averaged over the merge's lifetime (from the 200 ms sample boundary before it started)
instead of the latest 200 ms sample. The paced rate still uses the instantaneous spare.

| Get mean ms | 100k | 200k | 350k | 500k | r350k | r200k |
|---|---|---|---|---|---|---|
| v5 lifetime | **0.23** | 0.16 | 17.50 | 181.58 | 27.88 | 0.19 |
| v4 payback | 0.27 | **0.13** | **15.91** | **180.76** | **20.15** | **0.16** |
| C2 | 0.47 | 0.37 | 31.63 | 183.75 | 30.37 | 0.45 |

| | 100k | 200k | 350k | 500k | r350k | r200k |
|---|---|---|---|---|---|---|
| v5 p99 | 0.71 | 0.43 | 258.1 | 269.6 | 278.5 | 0.43 |
| v4 p99 | 0.73 | 0.43 | 258.2 | 276.0 | 266.8 | 0.44 |
| v5 p999 | 7.11 | 2.28 | 306.2 | 325.6 | 326.1 | 2.93 |
| v4 p999 | 19.09 | 1.46 | 309.5 | 330.2 | 312.3 | 3.06 |
| v5 rejected % | 0 | 0 | 0.879 | 27.735 | 1.654 | 0 |
| v4 rejected % | 0 | 0 | 0.954 | 27.411 | 1.127 | 0 |

Load 2.712M/s (same as v4), RSS 8.96 GiB. Completed 1863.0M / rejected 177.0M (v4 1866.8M / 173.2M).

## Findings
- At 350k / 500k / r350k the true idle share is ~0 (merge lifetime idle 0.002-0.009), so the
  lifetime average equals the instantaneous one: the decision is unchanged and grouped folds after
  the first two still run fully unlimited at ~2 GB/s, exactly as in v4. The refinement cannot act
  where the heavy-phase tails come from.
- Where it does act (short merges at 200k / r200k), the lifetime window is only 1-3 samples: v5 had
  single seconds of 20.5 ms (t=1507), 15 ms (t=6139) and 36 ms (t=6710); v4's worst 200k second was
  0.4 ms. One r200k L0 merge logged lifetime idle 0.0012 against ~0.5 for its neighbours.
- Heavy-phase differences are fold timing. Both runs fold tiers 1+2 -> 3 in the same geometric
  sequence, but each v5 fold was 5-8% smaller (18.2/22.2/27.7/33.7/41.2/48.1/54.8/63.0 GB vs
  19.5/24.8/30.5/37.1/44.9/53.6/63.3/72.2 GB), so v5 fitted one extra fold into r350k (two, the first
  at the phase start while the 500k backlog drained) -> r350k 27.88 vs 20.15 ms. Why the folds are
  smaller is unknown (trigger geometry, not the pace law).
- Runs per scan: 350k 5.99 (v4 5.74), r350k 6.14 (v4 5.77).

Verdict: no improvement over v4 (better at 100k, equal-ish at 350k/500k, worse at 200k, r350k, r200k).
v4 (commit 2d89c63) stays the candidate; v5 is uncommitted in the worktree.
