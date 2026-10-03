# v3 relief pacing — ul_6z5ic (PASS validation)

Root `/home/ubuntu/axiom-relief-run.20261003.ul_6z5ic`, qualification
`/home/ubuntu/axiom-relief-qual.20261003.gOk2HcPd` (34/34 gates in both modes), state
RELIEF_CANDIDATE_COMPLETE, exit 0, validation PASS, device restored root:disk 660.
Full table: `final_compare_relief.txt`.

| Get ms | 100k | 200k | 350k | 500k | r350k | r200k |
|---|---|---|---|---|---|---|
| v3 mean | 0.22 | 0.16 | 50.47 | 188.40 | 68.59 | 0.20 |
| C2 mean | 0.47 | 0.37 | 31.63 | 183.75 | 30.37 | 0.45 |
| v3 p99 | 0.73 | 0.44 | 213.89 | 223.74 | 223.87 | 0.44 |
| C2 p99 | 2.95 | 0.58 | 239.62 | 278.01 | 243.07 | 0.55 |
| v3 p999 | 6.32 | 1.97 | 230.66 | 238.34 | 237.95 | 4.96 |
| C2 p999 | 78.97 | 81.47 | 285.69 | 366.59 | 291.84 | 76.22 |
| v3 rejected % | 0 | 0 | 1.201 | 30.352 | 1.529 | 0 |
| C2 rejected % | 0 | 0 | 1.527 | 28.586 | 1.376 | 0 |

Load 2.658M/s, the best of any run (C2 2.539M/s). RSS 8.86 GiB, the lowest (C2 9.53 GiB).
Within-deadline throughput: 350k 345.8k/s (equal best), 500k 348.2k/s (C2 357.0k/s).

## Mechanics
- Grouped folds (tiers 1+2 into 3, 15-18 GB) took 123-163 s; in v2 the same fold took 1957 s and
  livelocked. Relief averaged 171 MB/s and peaked at 12-13 runs once L0 queued behind the fold;
  rate 175-500 MB/s. Starting slack is now counted from L0 alone: 2.04 GB.
- Each fold still caused about 2-2.5 min of full queue at 350k (Gets ~200 ms). C2 runs these
  folds at ~1 GB/s. Between folds v3 ran 1.5-10 ms Gets at 350k, against C2's 9-62 ms.
- r350k: 8.27 runs per scan against C2's 5.22. Pacing keeps run-reducing work in flight longer.
- 200k / r200k: a single 23-24 ms second each, from 1.2 GB merges at ~1.4 GB/s under s≈0.55-0.68.
- Measured: bytes per Get stay at 3.8-4.1 KB at any runs/scan (5.5 to 21), so Gets pay nothing per
  extra run. Scan startup pages are the only per-run device cost.

Next: v4 "payback" law (`bench/checkpoints/20261003-payback-pacing/`). A merge whose relief exceeds
the idle headroom runs unlimited; every other merge runs at deadline + headroom.
