# Scan-merge-admission removal — 5B run d91kon_7 (2026-10-02)

Build: perf/merge-smoothing 0fec5e4 + uncommitted removal of ScanMergeAdmission
(scan waves no longer sleep on a 25–100k req/s virtual clock while any merge
is in flight), retired-run fd/page-cache drops after the resolver locks, fence
walk outside the metadata lock. FPR 0.05, paced mode. Qualified
(`/home/ubuntu/axiom-noadm-qual.20261002.XsuaVWvI`). Root
`/home/ubuntu/axiom-noadm-run.20261002.d91kon_7`; coordinator state
`NOADM_CANDIDATE_COMPLETE` 20:40:29Z; validation PASS; offered-stream hash
8670319918756205816; device restored root:disk 660. Full tables:
`final_compare_noadm.txt` (`final_noadm.py`).

| run | load/s | RSS GiB | completed | rejected |
|---|---|---|---|---|
| noadm d91kon_7 | 2.495M | 9.190 | 1727.1M | 312.9M |
| smooth2 32nb_o6x | 2.548M | 9.297 | 1734.0M | 306.0M |
| FPR5 44fm254c | 2.615M | 9.119 | 1827.2M | 212.8M |
| L0fix pkljpskx | 2.589M | 9.644 | 1861.5M | 178.5M |

Get mean (ms): noadm 0.20 / 0.64 / 88.98 / 216.85 / 151.49 / **0.23**;
32nb_o6x 0.18 / 0.88 / 53.10 / 214.73 / 150.30 / 0.31. p99 200k 0.55 vs
20.14 ms; p999 200k 116 vs 120 ms. Rejection % 0 / 0 / 1.660 / 39.500 /
16.412 / 0 (32nb_o6x 0 / 0 / 1.404 / 38.887 / 15.909 / 0).

## What it showed

1. **200k/r200k improved** (0.64 vs 0.88 ms; r200k best of all runs). The
   remaining 200k stall seconds are purely size-proportional tier-0 merge
   bursts: 202/402/594/782/966 MB inputs → 3/10/21/37/51 ms worst second
   (~50 µs mean-Get per MB), P=8 unpaced, every ~41 s. Paced 1.7–8 GB merges
   cause none.
2. **350k worse** (89 vs 53 ms). Per-merge stall is similar (80–270 vs
   140–290 ms) but L0 generations were 209 MB (90+90+29 MB flushes) vs
   300 MB (181+90+29) in 32nb_o6x → 7 vs 4 tier-0 merges per young-run cycle.
   32nb_o6x is the outlier (44fm254c also flushed 90 MB sets); memtable grant
   dynamics, not the removal (cache_pipeline_reserved 259 vs 258 MB).
3. **500k/r350k unchanged** — the same unpaced sequence as 32nb_o6x:
   optional preterminal fold 66.8 GB at ~1.14 GB/s, deepen 560.9 GB at
   ~4.7 GB/s (500k served ~125k/s), optional tier-3 idle fold 359.8 GB at
   ~1.14 GB/s through most of r350k with 0.2–0.4 idle callers.

Conclusion: the remaining loss in every phase is unpaced merge I/O → merge
range pacing (`../20261002-merge-pacing/`).
