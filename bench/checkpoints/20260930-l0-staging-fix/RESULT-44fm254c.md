# 5B run 44fm254c — pkljpskx engine/protocol with TRL governor FPR 0.05

- Launcher run_fpr5.py; root /home/ubuntu/axiom-fpr5-run.20261001.44fm254c; build TP9ziR9n (same as pkljpskx).
  Only change: `axiom.trlmap_governor_fpr=0.05` (packet validator requires 0.05; corrected fold checker bound).
- 2026-10-01 18:33:29Z -> 21:06:42Z. EXITED 0, validation=PASS (fold-policy PASS, bucket-36 attributed),
  permission_restore=PASS, state FPR5_CANDIDATE_COMPLETE. No fiocal bracket. Controls not rerun.

## Memory and routing (the purpose of the run)

| | FPR 0.05 (44fm254c) | FPR 0.025 (pkljpskx) |
|---|---|---|
| Process peak RSS (GiB) | **9.119** | 9.644 |
| Ledger peak: rinne (route slabs) RSS | 5.30 GiB | 5.85 GiB |
| Ledger peak: TRL topology | 1.333 GiB | 1.331 GiB |
| Final K, all levels | 37 | 38 |
| Measured query FPR (1M absent probes) | 3.685% | 1.858% |
| Mean false candidates / absent key | 0.0378 | 0.0189 |

Saving 0.525 GiB (predicted ~0.6). FPR predicted ~3.7%.

## Get response mean / p99 (ms), rejected %

| phase | FPR 0.05 | FPR 0.025 | Rocks | Splinter |
|---|---|---|---|---|
| 100k | 0.71 / 0.6, 0% | 0.43 / 3.2, 0% | 12.2 / 728 | 1.35 / 1.4 |
| 200k | **70.38 / 586, 7.27%** | 0.36 / 0.7, 0% | 8.33 / 270 | 15.8 / 365 |
| 350k | **68.06 / 262, 4.98%** | 27.68 / 236, 1.20% | 264.2 / 390 | 311.3 / 365 |
| 500k | 182.6 / 272, 28.13% | 181.4 / 269, 27.68% | 266.6 / 373 | 323.0 / 382 |
| r350k | 31.01 / 241, 1.35% | 34.27 / 244, 1.76% | 263.3 / 369 | 330.3 / 405 |
| r200k | 0.46 / 0.6, 0% | 0.50 / 1.1, 0% | 7.37 / 246 | 310.9 / 411 |

Load 1911.8 s / 2.615M/s (FPR 0.025: 1931.5 s). Completed 1,827.2M (FPR 0.025: 1,861.5M; Rocks 1,491.1M;
Splinter 1,329.5M). Cleanup 7.78 s.

## Where 200k and 350k went wrong

Both runs performed the same two large merges; the FPR 0.05 run performed them ~540 s later, inside loaded phases:
- rolling-bottom-deepen tier 4 -> 5 (merge bucket-65, 243 s, P=128): pkljpskx t=910 (100k phase, Get ~1-4 ms
  lift); here t=1447-1690 (200k), a 239 s full-queue overload = all 14.5M of the phase's Get rejections.
- tier-3 optional fold, 684.7 GB (bucket-57): pkljpskx t~1135-2004, inside 200k with 0 rejections; here
  t~1690-2614, overlapping 350k's first 248 s (full-queue episode 2401-2649).
- Outside those windows: 200k t=1700-2400 0.18 ms (pkljpskx 0.47); 350k t=2650-3600 33.7 ms (pkljpskx 27.3,
  C2 31.3/31.6); 100k excluding the first 20 s 0.16 ms (pkljpskx 0.43; a 65 ms spike in the first 10 s, cause
  not established).
- Device reads/s: 200k 259.1k vs 266.9k, 350k 422.0k vs 419.2k. Cause of the ~540 s shift in the deepen trigger
  is not established; one trial cannot separate FPR effect from run-to-run timing.

## Investigation (2026-10-02)

Same tree in every C2-era run: after load, tier 4 (bottom) holds buckets 56+57, tier 3 holds 48/49/51/50.
Two big jobs always follow, in this order:
1. bottom deepen -> REQUIRED merge 56+57 -> bucket-65 (cooperative-plan input-work-bytes 561.7 GB, 225-244 s,
   P=128, no [optional-compaction-io] line = unpaced). Measured 2.3-2.5 GB/s compaction read + same write.
2. OPTIONAL tier-3 fold 48/49/51/50 -> bucket-57 (684.5-684.7 GB, 869-924 s, paced ~390 MB/s read + write).

Deepen time per run (s into run phase): original 267, h7pi3mmj 686, C2 repeat 809, pkljpskx 910, first C2 928,
44fm254c 1447. In all six it fires within the retirement of a tier-1->2 upper-resident fold (between that fold's
route-flip sweep and its finalize) - on the 1st, 2nd or 3rd such fold depending on the run. Code path consistent
with this: TierWantsMerge(bottom) is held by RollingPreterminalNeedsMass() && CanGrowYoungPreterminal(feeder);
CanGrowYoungResident returns false whenever GetPhysicalRunCountInTier != complete count, which is true between
MarkRunsRetiring and RemoveRun (compaction.cpp ~11245-11310). A scheduler pass landing in that ~0.03-0.17 s window
sees the hold lifted and AppendRollingBottom proceeds. Not verified: the hold predicate's values outside the
window (needs a diagnostic). One run (C2 repeat) prints the deepen just after the fold's commit line.

Effect by phase (per-second data):
- deepen merge at 100k (pkljpskx 910-1135): Get 1.55 ms, 0 rejected. At 200k (44fm254c 1447-1690): Get 497 ms,
  59.6k rejected/s, queue full the whole merge.
- 685 GB fold inside 200k: 0.21 / 0.87 ms, 0 rejected. Inside 350k (44fm254c 2400-2614): 229 ms, 53.5k rej/s;
  pkljpskx same window without it: 23.9 ms, 2.7k rej/s.
- First 3 s of 44fm254c: a 6.8 GB catch-up merge (bucket-45, started 1.1 s before run start) at ~5 GB/s:
  Get 131-327 ms for 3 s; this alone raises the 100k mean from 0.16 to 0.71 ms.

Direct FPR cost in quiet windows (same seconds both runs): Get execution 141/139, 160/145, 203/198, 203/202,
130/130 us; small device reads/s +1 to +5%. Overloaded steady state swaps order between phases
(350k 2650-3600: 33.6 vs 27.3 ms; r350k 4830-6000: 31.2 vs 34.2 ms) - within run-to-run variance.
