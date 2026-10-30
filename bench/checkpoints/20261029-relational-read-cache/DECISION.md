# Cache only transaction reads

The user corrected the scope: newly inserted rows must not be admitted to the
relational observation cache. Reuse rows actually read within the same transaction.
Prior representative load was 654.106 s versus 646.293 s; CPU was lower and the
late I/O/maintenance timing differs, so the elapsed difference is not attributed
to bookkeeping. The unnecessary per-insert map admission is established in code.

Change: only point/batch reads and actual FK parent reads admit observations.
Mutations refresh existing observations in place, never add speculative entries.
Unobserved own writes remain available from native private writes. Keep strict
insertion, snapshots, conflict ownership, index/FK correctness, savepoints, WAL,
and all resource/build/benchmark profiles unchanged. Refresh before parent checks
so a cached negative cannot hide a newly written self-referencing parent.

Acceptance: focused mutation/read/savepoint/FK regressions and sanitizer gates;
paired boundary fixture must preserve read reuse and logical writes while reducing
bookkeeping; same representative load and mixed workload, with full lifecycle and
resource reporting. No blanket speedup or no-regression claim from small fixtures.
Reclaim only identified completed disposable database namespaces if needed for
the unchanged headroom guard; retain source, logs, catalog manifests and results.

Parent objective remains reducing relational overhead without sacrificing
correctness or moving costs into memory, storage, cleanup or recovery. Broader
product/evaluation matrix remains open. No commit/push/stop request.
