# v4 payback pacing — clr6tdyu (PASS validation)

Root `/home/ubuntu/axiom-payback-run.20261003.clr6tdyu`, qualification
`/home/ubuntu/axiom-payback-qual.20261003.I0tM56Rr` (34/34 gates in both modes, native checks PASS),
state PAYBACK_CANDIDATE_COMPLETE, exit 0, validation PASS, device restored root:disk 660.
Full table: `final_compare_payback.txt`.

Law (include/merge_pace.h): spare = s/(1-s) x foreground device read rate; relief = foreground
read bytes/s freed by the merge's completion. If relief > spare, the merge is unlimited; otherwise
it runs at deadline + spare. Range share, first-source slack and the relief measurement are as in v3.

| Get mean ms | 100k | 200k | 350k | 500k | r350k | r200k |
|---|---|---|---|---|---|---|
| v4 payback | 0.27 | **0.13** | **15.91** | **180.76** | **20.15** | **0.16** |
| v3 relief | 0.22 | 0.16 | 50.47 | 188.40 | 68.59 | 0.20 |
| pkljpskx | 0.42 | 0.36 | 27.68 | 181.44 | 34.27 | 0.50 |
| C2 | 0.47 | 0.37 | 31.63 | 183.75 | 30.37 | 0.45 |
| C2 repeat | 0.41 | 0.44 | 28.32 | 184.28 | 32.80 | 0.76 |

| | 100k | 200k | 350k | 500k | r350k | r200k |
|---|---|---|---|---|---|---|
| v4 p99 | 0.73 | 0.43 | 258.2 | 276.0 | 266.8 | 0.44 |
| v3 p99 | 0.73 | 0.44 | 213.9 | 223.7 | 223.9 | 0.44 |
| C2 p99 | 2.95 | 0.58 | 239.6 | 278.0 | 243.1 | 0.55 |
| v4 p999 | 19.1 | 1.46 | 309.5 | 330.2 | 312.3 | 3.06 |
| v3 p999 | 6.32 | 1.97 | 230.7 | 238.3 | 238.0 | 4.96 |
| C2 p999 | 79.0 | 81.5 | 285.7 | 366.6 | 291.8 | 76.2 |
| v4 rejected % | 0 | 0 | **0.954** | **27.41** | **1.127** | 0 |
| C2 rejected % | 0 | 0 | 1.527 | 28.59 | 1.376 | 0 |
| v4 within-deadline k/s | 100.0 | 200.0 | **346.7** | **362.9** | **346.1** | 200.0 |

Load 2.712M/s, the best of any run. RSS 8.99 GiB. Completed 1866.8M and rejected 173.2M: the most
completed and fewest rejected of any run (C2 1856.3M / 183.7M).

## Mechanics
- Grouped folds (tiers 1+2 into 3, 30-37 GB of work) ran in 15-31 s at ~1.7-2 GB/s; v3 took
  123-163 s and v2 1957 s. Each fold cost about one 40 s window of saturation, then Gets recovered
  to 2-6 ms.
- 200k: the worst second was 0.4 ms, the cleanest 200k of any run.
- The cost is heavy-phase tails. Short unlimited bursts give p99/p999 at 350k, 500k and r350k
  above v3's; they are in line with C2's at 500k but worse at 350k and r350k.
- Remaining refinement: the 200 ms idle-share sample swings between ~0 and 0.4 at 350k, so the
  relief > spare decision flips per sample. This produced the t=2404-2408 burst (up to 204 ms) and
  occasional 13-25 ms windows between folds.
