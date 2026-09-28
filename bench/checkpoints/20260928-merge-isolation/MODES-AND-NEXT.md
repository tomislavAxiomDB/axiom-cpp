# Selectable modes and the remaining mean-latency target

User authorization, 2026-09-28: finish candidate2, preserve original and candidate
as selectable operating modes, qualify and commit; then continue improving mean
latency without losing the tail, useful-work, memory or correctness properties.
No push or new baseline run requested. This checkpoint is not parent completion.

## Mode checkpoint (implemented and qualified)

Both modes passed all 27 engine tests plus unchanged native content/reopen and
10M-load/offered-accounting qualifications. Evidence and rebuilt binaries:
`/home/ubuntu/axiom-merge-modes.20260928.PxwcOcXn`. Reproduction and selection
are documented in `../20260928-merge-modes/README.md`. Engine gates took
143.57s for legacy and 144.98s for paced. No new full control was run.

- `legacy`: original pressure-funding equations and geometry exceptions,
  concurrency-only optional I/O, original least-active range fairness and global
  concurrent-maintenance/backlog escapes. Default for compatibility.
- `paced`: candidate2 equations, all-resident recurring-cost pricing, mixed-read
  issued-byte pacing, bounded optional range ownership and narrow real dependency
  escapes. Same worker and memory budgets as legacy.
- Explicit per-database configuration and strict environment override; log the
  selected mode. Reject an invalid selection before storage initialization.
- Runtime policy only: no file-format, routing, tier-capacity, durability, lease
  or close-admission change. Reopen across modes must preserve all content.
- Preserve mode through ScanFoldPolicy counter/clock resets and copied snapshots.
- Both modes retain the gate's first-feedback initialization synchronization;
  do not deliberately reintroduce the old first-sample admission race.
- Adding DatabaseConfig/policy members changes C++ object layout. Rebuild both
  frozen Axiom adapter objects against current headers, not just the library.
  Common generator/driver sources and objects remain unchanged. Original adapter
  compile recipes are in axiom-offered-build.20260926.1aGG7Hcx/build/commands.json;
  original objects are axiom-phase-build.ur3cy6fe/{axiom-axiom_db,axiom-memory_ledger}.o.

Qualified policy equations/selection/reset, worker isolation and legacy full lane
availability, actual claim/close/dependency paths, recovery across modes, existing
26 existing engine gates plus the new mode gate and native variable-content/offered accounting. A mode wrapper
does not justify spending another full control run.

## Next optimization (hypothesis; not yet implemented or accepted)

User clarification after qualification: do NOT recover Get performance by
progressively withholding coalescing and worsening scans. Treat useful scan
throughput, execution/response latency, pages per returned work and run fan-out
as joint acceptance criteria, alongside Gets, writes, tails, memory and cleanup.
The current paced mode is an explicit optional checkpoint; original remains
the default. Its extra scan work is a documented cost, not an accepted direction
for further regressions. The next candidate must improve execution efficiency
without simply reducing optional byte rate, deferring more compaction, or moving
work to close. Compare against both the original and measured paced checkpoint.

Question: can smaller issued optional I/O units reduce foreground interference
at the same byte rate, improving consolidation time and mean response rather
than simply lowering the rate and extending the merge?

Evidence: existing exact-identity non-stopping IoAccount capture 06:52:19.594Z
to06:53:35.879Z, during the large paced optional merge:

| Class | Operations | Mean bytes/request | Mean observed I/O us |
|---|---:|---:|---:|
| Get | 12,141,023 | 4,096 | 147.898 |
| Compaction read | 31,419 | 1,030,667 | 534.592 |
| Compaction write | 30,667 | 1,048,167 | 266.376 |
| Flush write | 5,648 | 65,508 | 91.741 |

Get mean conditioned on issue-time overlap: no compaction reads/background
writes124.903us; no compaction reads/one background write254.213us. This is
association, not randomized isolation. Current compaction output uses 1MiB
sequential AsyncPageWriter buffers. Admission charges the entire buffer before
publication to the private writer queue; reads also charge whole cursor chunks
before the shared read queue. A2ms byte burst can still admit a full1MiB request.
No CPU dominance is established; mean regression coincides with sustained I/O
interference and extra scan pages while consolidation is delayed.

Any replacement must keep admission outside shared completion/queue locks,
retain bounded existing buffers and worker counts, settle each byte exactly
once, preserve retry/drain/fsync/publication order, and not block a shared
completion worker in policy. First checkpoint the selectable measured mode;
then choose and qualify the smallest I/O-shape change supported by this evidence.
Do not silently change legacy/paced claims, driver queue size, operation mix,
memory budgets or durability, or claim this hypothesis is already a speedup.
