# Completed: rolling-bottom plus 8x memtable/pipeline

## Final checkpoint, 2026-09-22 07:35:13 UTC

EXITED / exit 0 / validation PASS / raw permissions restored. Full 5B load
**4.69960M/s**, full 1B A **1.86484M/s**, cleanup **11.25760s**, whole-process
RSS HWM **12.18364GiB**. All input/manifest/completed-result hashes verified.
The requested full-load 4.4M/s target is met in this run. Versus the previous
8x singleton control: load +12.35%, A +0.49% (+0.039% including cleanup),
combined load/A/cleanup elapsed time -7.55%, peak RSS +0.34738GiB. Read p99
352.77 -> 370.69us, so this is not an across-all-latency improvement.

Result/FINAL-RESULTS.md records the full comparison, geometry, bounds and FPR
caveats; both primary/secondary comparison JSONs are saved beside it. Current
fanouts are 8/8/8/4/2; final occupied runs 0/7/6/1/1. Final routing BPE excludes
fences: 11.42064 vs control 9.87861; FPR 4.7296% vs 3.5683%, explained by the
remaining K36 witnesses in the 1.654B-entry deepest run (global/field K37).
131 complete transient profiles, no incomplete lines or violations; pipeline
reservations peak at the configured limit and finish at zero.

No benchmark remains active. Do not resume polling the historical RUNNING
checkpoint below. No stop request was issued, no engine source was modified
for this combined experiment, and no new control was launched. The remaining
full-L0 admission stall is documented in result/STALL-NOTE.md, not fixed. The
next authorized action is to hand off the verified result; further engine
changes are not implied by the current geometry/status question.

## Latest checkpoint, 2026-09-22 07:28 UTC

Full 5B load completed in 1063.92s at **4,699,600 inserts/s**: +12.35% vs
the prior 8x singleton control (4,183,150/s), +24.87% vs rolling/608MiB,
and above the requested 4.4M/s target. This is the completed load, not an early
window. Workload A started 07:26:05 UTC and is still running: at 130s,
223,496,714/1B operations, 1.719M/s cumulative, 1.520M/s recent minute.
Continue through A/cleanup before the end-to-end judgment. No stop request.

Current fanouts have reached **8 -> 8 -> 8 -> 4 -> 2** (five logical tiers,
four L0 generations, eight routing levels). L3 and L2 widened after their
old cohorts retired. The depth appends did not rewrite the whole tree.

Peak RSS observed so far 12.18364GiB (VmHWM), control whole-process 11.83626GiB.
Load-only enclosed resource samples: writes 3306.149 -> 2815.850GiB,
reads 2532.625 -> 2064.110GiB, CPU 25160.29 -> 23701.47s.
Do not use the helper's millisecond-derived device_weighted_queue metric;
its counter can wrap. Sector counts and process CPU counters above are used.
Load windows below 100K/s: 290 -> 170s; longest stretch 160 -> 110s.
The longest candidate stall was the existing full-L0 Put admission gate, while
memory headroom remained, followed by successive downstream merge dependencies.
Evidence is in result/STALL-NOTE.md. No configuration or engine fix was made
mid-run. Phase/resource, route-work and load-window JSON reports are in the
result directory; final A/FPR/routing/memory checks remain outstanding.

User requested layering rolling-bottom onto the prior 8x memory profile to test
roughly 4.4M inserts/s over 5B. Keep monitoring through the full load, 1B A and
cleanup. A high initial window is not the result. No new control or engine edit.

- Result: `/home/ubuntu/axiom-bottom-k2-memtable8x-A-5b.20260922.gonlbvju`
- Unit: `axiom-ycsb-postload-bottom-k2-memtable8x-axiom-a-5b-gonlbvju.service`
- Started: 2026-09-22T07:07:12Z.
- Service PID/start ticks: 451130 / 47123400.
- Load started 2026-09-22T07:08:21Z.
- Native PID/start ticks: 451366 / 47130366; wrapper PID 451363.
- Binary SHA256: `880ce22d36cd23f11d309c70ae9f3adfabaa4e33a202bfe490bb71381ad47360`.
- No stop request applies. No old stop request may be carried onto this run.

WAL off, 64KiB point cache, 16 load/96 A clients, 5B fresh load + 1B A,
95,682,560-byte per-shard memtable target, 5,100,273,664-byte pipeline,
rolling_bottom=1. Both memory settings exactly 8x original. All other properties
and environment unchanged. Existing tested binary/source/gate packet reused;
30 correctness/recovery/legacy gates passed. Validator self-tests and combined
rolling+8x exact-config mutation checks pass. Frozen input hashes and shell
syntax pass; do not change run inputs in flight.

Primary control: `/home/ubuntu/axiom-memtable8x-A-5b.20260922.iefgpbbm`:
4.18315M load/s, 1.85568M A/s, 11.83626GiB HWM. A 4.4M/s full load needs about
5.2% additional throughput. Secondary rolling/608MiB comparison is the exact
predecessor `/home/ubuntu/axiom-bottom-k2-A-5b.20260922.sch528h3`, finished
06:49:21Z, service 399357/46811615, native 399608/46818590, PASS/exit0.
No stop was issued. It measured 3.76364M load/s, 1.56891M A/s, 8.10564GiB HWM.

Only that completed predecessor's scratch payload was replaced: discard and
fresh format finished 07:07:21Z on raw NVMe2 serial AWS648C7147E0B6DA632,
2TiB Axiom arena. All root logs/results remain intact. Runner owns benchmark
lock and restores raw root:disk 0660 on exit. Standard 60s quiet period follows
format. Never use bare systemctl stop; exact tracked stop guard is mandatory.

Runtime AXIOM_CONFIG verified both exact memory values, rolling_bottom=1, WAL
off and the 64KiB/16-slot point cache. At 40s, 251,761,267 records / 6.294M/s.
This is early progress only, not a completed-load rate.

Next executable action: poll result/progress.py. Report each
40-50 seconds (never over 60), cumulative and recent rates separately. On
completion verify exit/validation/hashes, compare with both archived controls
using bench/compare_fold_policy.py, inspect cleanup/CPU/I/O/HWM/latency/routing
BPE/FPR and reservation bounds, and save final results on root.

Previous endpoint FPR difference was explained by regeneration-cycle timing:
old K36 witnesses vs a control already regenerated to K37. No speculative hash
headroom or forced fold was added. Record actual FPR; do not claim equal measured
accuracy just because the configured target is unchanged.
