# Oversized incoming rolling-bottom fold

User authorized a separate fork of the pre-balancing implementation on
2026-09-22. Branch perf/rolling-oversized-incoming, worktree
/home/ubuntu/axiom-rolling-oversized. Base a1f9b4a plus the exact fresh-output K
fix from axiom-fresh-incoming-k-A-5b.20260922.ee8xjrgd. Main is untouched;
cohort rotation and the rejected later CPU/replay changes are not included.
The previously proposed restored-control rerun was never launched and is
superseded by this implementation request. The candidate benchmark is tracked
in ACTIVE-RUN.md; the frozen launch packet preserves the earlier preparation
state and is not the authority for current service state.

Observed problem: a 432,956,512-record old bottom run remained next to a new
2,386,654,816-record run, retaining three bits of fingerprint age. Instead of
changing rollover placement, absorb the small resident directly into the
incoming merge when incoming readable data pages >= 4 * resident data pages.
Use a lone complete resident and the already free second route value. Never
materialize the incoming sibling first, widen the ID window, read persistence
witness files at runtime, or recreate permanent singleton-bottom folding.

Dependency: ordinary demand admits a source cohort (including a legal exact
carry); under its existing claim lock, validate the sole resident, recency,
complete metadata and bounded reader allowance; include it in that same
merge; publish durable output and alias-closed route transfer before retiring
inputs and reclaiming IDs. Only participating source/destination tiers are
reserved. Disjoint work remains runnable; no global drain or new wait owner.
Output uses the existing full-hash fresh-K path. Source levels reset only
after empty-route proof; the destination level never resets. Normal recovery
and file/reader retirement ordering are unchanged. In steady state the bottom
still has at most two run values and one routing value bit.

The 4:1 threshold bounds added resident payload read/write work to <=25% of
incoming payload per admitted fold. It does not bound metadata/CPU overhead,
post-dedup output size, global fingerprint age or end-to-end write amplification.
Expected next sibling balance assumes similar subsequent incoming mass.

Acceptance: deterministic ordinary/carry folds, threshold rejection, variable
values and newest-wins overlap, live Get/Scan and pinned-reader progress,
current output K, ordinary two-run continuation, reopen and partial/complete
publication crashes, unchanged memory bounds and existing focused gates.
Then fresh 5B + 1B workload A, BOTH2x, WAL off, 64KiB cache, 16/96 clients,
standard telemetry only. Reuse ee8xjrgd and xjw4hb10 controls; no new control.
Compare load/A/cleanup, CPU, actual device bytes/windows, HWM, routing BPE
excluding fences, FPR and actual merge/run masses. No performance claim from
unit tests; record negative results honestly. No commit/push requested.

Pre-scale gate caught a real combined carry/fold crash interaction: when a
complete output and its absorbed resident both survived registration, their
equal min_seq envelopes let a subsequent ordinary merge select an old version.
Fresh-value absorption now writes the existing exact RunGeneration supersession
record after complete output metadata is durable, with route_value=output ID.
Recovery retires only matching committed input incarnations before replay.
This is the existing recovery protocol, not a new format or runtime witness
read. The new crash test must pass before any representative benchmark.

Gate result 2026-09-22 ~20:50 UTC: 22/22 focused gates PASS (34.49 seconds),
including six new ordinary/carry recovery boundaries (RAM terminal routes,
complete output before marker, and registered output), pinned-reader progress,
old-width replenishment and ordinary next-sibling continuation. Initial test
logs preserve the failing recovery example and the test-only correction from
logical complete-run count to physical-run count at the retirement barrier.
Qualified executable SHA256:
3d1b151679abe9ce436c44e9112275d87b868891b82e231d8287280d4148fc74.
Build: /mnt/nvme1/axiom-oversized-build.XTR07bkE. Source, gates and frozen
benchmark packets are on root. Two unused historical static-library builds
were losslessly gzip-compressed for root log headroom; no results removed.

Completed-scale result: qg94hep9 validated 5B load + 1B A, normal cleanup, exit 0.
Load 4.10724M/s (+2.03%), A 1.64993M/s (-2.23%), combined time -0.58% versus
the pre-balancing fresh-K control. Negative-query FPR improved 5.6711% -> 3.5683%.
All live runs finish effective fingerprint K=37 against global TRLMap K=37,
removing the control's three-bit live-run deficit. Routing BPE excluding fences
10.62593 -> 10.54648; HWM 8.17768 -> 8.26667GiB. Device writes increased 3.76%.
The requested quality/performance trade is verified at this scale, not a future
zero-lag guarantee or WAMP-reduction claim. See ACTIVE-RUN.md and the root result's
FINAL-RESULTS.md. All 22 gates passed; no commit or push, main untouched.
