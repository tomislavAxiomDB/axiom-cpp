# v4 vs v5 repeats — vdpeyybi (v4 repeat), vh0o81n9 (v5 repeat); both PASS validation

Order v4 (clr6tdyu), v5 (njqxdgpg), v4 repeat (vdpeyybi), v5 repeat (vh0o81n9); each repeat used the
first run's qualified binary unchanged (v4: axiom-payback-qual I0tM56Rr, sources from a clean
2d89c63 worktree; v5: axiom-lifetime-qual JPN3CyEm). Both repeats exit 0, validation PASS, device
restored root:disk 660. Full table: `final_compare_repeats.txt`.

| Get mean ms | 100k | 200k | 350k | 500k | r350k | r200k |
|---|---|---|---|---|---|---|
| v4 clr6tdyu | 0.27 | 0.13 | 15.91 | 180.76 | 20.15 | 0.16 |
| v4 repeat | 0.23 | 0.13 | 15.36 | 181.20 | 21.27 | 0.17 |
| v5 njqxdgpg | 0.23 | 0.16 | 17.50 | 181.58 | 27.88 | 0.19 |
| v5 repeat | 0.23 | 0.14 | 17.92 | 181.42 | 24.60 | 0.18 |
| C2 / C2 repeat | 0.47/0.41 | 0.37/0.44 | 31.63/28.32 | 183.75/184.28 | 30.37/32.80 | 0.45/0.76 |

| | 350k | r350k | total rejected |
|---|---|---|---|
| v4 / v4 repeat rejected % | 0.954 / 0.937 | 1.127 / 1.126 | 173.2M / 174.2M |
| v5 / v5 repeat rejected % | 0.879 / 0.950 | 1.654 / 1.086 | 177.0M / 174.6M |
| v4 / v4 repeat Gets >16 ms | 13.0% / 12.1% | 17.4% / 17.8% | |
| v5 / v5 repeat Gets >16 ms | 15.1% / 15.1% | 24.0% / 21.5% | |

## Findings
- v4 reproduces: same-binary spread 0.55 ms at 350k, 1.1 ms at r350k, rejections within 1M overall.
  v4's ~2x advantage over C2 at 350k (15.4-15.9 vs 28.3-31.6 ms) is solid.
- v5 is never better than v4 by more than the v4 pair spread, and is consistently worse in the heavy
  phases: 350k mean +2.1 ms (both v5 runs above both v4 runs), r350k +5.5 ms, and a larger share of
  Gets above 16 ms (15% vs 12-13% at 350k; 21-24% vs 17-18% at r350k). Far tail (>262 ms) and
  rejection totals are within noise.
- Both v5 runs show a short r200k spike near t~6710 (36 ms, 43 ms); neither v4 run does. The first v5
  run's 200k spike (20.5 ms at t=1507) did not recur.
- Both v5 runs' grouped folds become progressively smaller than v4's from the 4th fold on (7th fold
  54.8/58.0 GB vs 62.3/63.3 GB), so they land earlier; mechanism not measured.

Verdict: v5 (lifetime-averaged payback decision) is a no-ship; v4 (commit 2d89c63) stands.
