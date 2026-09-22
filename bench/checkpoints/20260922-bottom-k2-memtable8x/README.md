# Rolling-bottom on top of 8x memory: requested 2026-09-22

Completed 07:35:13 UTC, exit0/PASS. Result directory:
`/home/ubuntu/axiom-bottom-k2-memtable8x-A-5b.20260922.gonlbvju`.
Full load **4.69960M/s**, A **1.86484M/s**, cleanup 11.25760s, HWM 12.18364GiB.
The requested 4.4M/s load target was exceeded: +12.35% vs the existing 8x
singleton-bottom control, with A essentially unchanged (+0.039% including
cleanup). Complete load/A/cleanup time improved 7.55%; HWM rose 0.34738GiB.
See result/FINAL-RESULTS.md and the two comparison JSONs for latency, CPU/I/O,
memory bounds and actual endpoint FPR, which is not identical to the control.
The original decision and reproduction details follow; they are historical,
not authorization to relaunch or discard the current database payload.

Question: can the graded ...8,4,2 rolling-bottom implementation layered onto the
previous 8x memtable/pipeline configuration reach about 4.4M inserts/s over a
fresh 5B load? Run the existing fresh-load + 1B A protocol; do not credit short
peaks or move cost into cleanup. This is a requested experiment, not a claim
that 4.4M/s is already measured.

Use the already tested rolling binary, SHA256
`880ce22d36cd23f11d309c70ae9f3adfabaa4e33a202bfe490bb71381ad47360`.
Memtable target 95,682,560 bytes per shard; pipeline 5,100,273,664 bytes;
WAL off, 64KiB point cache, 16 load / 96 A clients. No engine change, speculative
fingerprint reserve, shared-harness change or fresh control.

Primary control `/home/ubuntu/axiom-memtable8x-A-5b.20260922.iefgpbbm`:
4.18315M load/s, 1.85568M A/s, 11.83626GiB HWM, 8.82167s cleanup.
Raw predecessor `/home/ubuntu/axiom-bottom-k2-A-5b.20260922.sch528h3`:
completed/PASS 06:49:21Z, unit
`axiom-ycsb-postload-bottom-k2-axiom-a-5b-sch528h3.service`, service
399357/46811615, native 399608/46818590. No stop request was issued. Its
database payload alone is disposable; preserve all logs/results/source evidence.

prepare.py freezes a new detached-runner packet. The frozen predecessor source
and 30 passing gates accompany the same binary. Exact config/count/cache/WAL,
errors, telemetry and raw lifecycle guards remain enabled. Do not alter frozen
inputs after preparation. See ACTIVE-RUN.md once launched.

Compare completed results with bench/compare_fold_policy.py. Report full load,
A and cleanup, HWM, CPU/device I/O, routing BPE and actual negative FPR. The
previous rolling result's higher endpoint FPR reflected older K36 witnesses
while the singleton control had already regenerated to K37; neither assume
equal measured FPR nor add extra bits just to match one cycle endpoint.
