# Authorized opt-in graded K=2 ultimate tier

Parent objective (user authorized implementation 2026-09-22): remove singleton
bottom rewrites while preserving Axiom's routing algorithm, fingerprint quality,
memory discipline and recovery correctness. Implement the graded ...8,4,2 mode
first; uniform K=8 remains a separate, unimplemented proposal.

First representative run completed/PASS 2026-09-22T06:49:21Z. Load +7.43%,
A -1.24%, total load/A/cleanup time -4.36%, HWM 7.39883 -> 8.10564GiB.
The memory trade is intentional. Final measured FPR 3.5683% -> 5.9643% reflects
different regeneration states (candidate old K36 witnesses versus control K37),
not an established permanent regression or equal-accuracy result. No speculative
extra hash bits or forced folds were added. See completed notice in ACTIVE-RUN.md
and the run root's FINAL-RESULTS.md for full evidence and explicit limitations.
The historical plan/status paragraphs below describe the implementation phase.

## Decision and invariants

Observed work: current 608 MiB control loaded 5B at 3.50345M/s and approximately
5.90x device WA. Six bottom-resident rewrites processed 2.326B existing records.
The 8x-memory experiment improved load to 4.18315M/s / 5.00x device WA, but still
had large bottom merge windows. A read-only cohort replay predicts lower work
for a two-run ultimate tier; it is not a measured speedup.

The new mode gives the deepest tier two ordinary routable run identities. Once
a full deepest cohort needs promotion, publish an empty deeper K=2 tier and
merge that exact cohort into it. Empty ancestors can widen their routable
windows from 2 to 4 to 8 inside permanently reserved ID ranges. No whole-tree
rewrite, no resident-run fold at each bottom arrival, no weakening fingerprints.

Persistence order: durable routable layout before allocator admission; run data
and recovery witnesses before visible routes; visibility/reader lifetime before
input reclamation. Recovery must reconcile a layout-log/depth-metadata crash
boundary, preserve distinct bottom runs, reject incompatible mode opens, and
retain newest-version semantics through merge, interruption and reopen.
All allocated physical runs must remain within current per-tier routing windows;
mode changes must not silently reinterpret existing singleton-format databases.

Acceptance: focused grading/routing/reopen/crash tests plus existing singleton
regressions; fresh 5B load + 1B A with the original 608 MiB pipeline, 64 KiB
microcache and WAL off, reusing the existing valid baseline. Measure full load,
workload, cleanup, peak RSS, routing BPE, FPR, CPU/I/O and compaction work.
No performance claim before representative completion. A failed candidate
requires a specific next action rather than ending the parent objective.

## Prior benchmark / next action

Splinter candidate completed with exit 0 and validation PASS at 06:05:59Z:
`/home/ubuntu/axiom-splinter-matched-A-5b.20260922.way3xcfk`, unit
`axiom-ycsb-postload-splinter-matched-a-5b-20260922-way3xcfk.service`,
service PID/ticks 365354/46517150, native PID/ticks 365595/46523658,
started 05:26:09Z. No stop request was issued. Final load 3,747,630/s; A
1,015,190/s; HWM 13.3839 GiB. Results/analysis are preserved in that run root.
Builds/tests began only after completion. The Splinter
candidate overshoots the RSS target, so it is not an exact memory-match result.
The user's newest priority is implementing Axiom's bottom elimination; do not
automatically launch another Splinter tuning arm ahead of that work.

Current implementation state: opt-in engine mode, append/recovery, ordinary
routing and scan-planner integration implemented and compiled.
The regression covers live 2->4->8 regrading, two deepest run identities,
concurrent point/scan visibility, newest versions, reopen, incompatible formats,
and a production scheduler crash after durable TRL append but before scalar
depth publication. 16 routing/tiering/legacy gates, 11 storage/scan gates and
two real streaming-compaction crash/reopen gates pass. An additional live run
without exact-cohort carry also passes: 30 total focused checks. Build is
`/mnt/nvme1/axiom-bottom-k2-build.EAIeZ5`; logs are beside this document.
The isolated 608 MiB performance candidate is now detached and active; see
`ACTIVE-RUN.md` for exact identities and next action. Its input packet includes
the binary, HEAD/diff/new-source archive and the four passing gate logs.
Reuse the completed original control; performance acceptance remains open.

Replacement dependency chain: claim the full old-bottom cohort against upstream
producers; append only empty routing storage and fsync its layout log; expose the
reserved allocator tier; publish scalar depth; release scheduler claim. Existing
tiers and stores never move. Normal source/destination claims then merge the
cohort, retire its route entries, and widen only the now-empty source. No shared
whole-tree migration or all-merges-drained gate is introduced. Existing held-
migration append/empty-reshape regression passes; the small database live test
also checks reads/scans throughout publication but is not a speedup measurement.
