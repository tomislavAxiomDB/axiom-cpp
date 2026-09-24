# Authorized cache policy repair, 2026-09-23

Parent outcome: implement both measured restrictions and RUN representative 5B
workloads; a build, smoke test, or launch alone does not complete this task.

Evidence: original A double-counted already-reserved allocation growth (40% zero
loan); completed C lent only106MiB because active+prepared reservations retained
486.5MiB plus forecast headroom despite zero writes. Existing completed A/B/C/D
sharing results are the controls; no new unchanged controls are authorized.

Change: hard admission alone reclaims exact needed capacity. Forecast remains
diagnostic, not extra headroom. Four seconds without new operation sequence or
allocation growth initiates an idle drain: release prepared storage, seal dirty
active through the ordinary queue/WAL/publication protocol, retain its charge
through reader retirement, and leave active null. Empty sets return their unused
L0 ordinal. Returning writers use the existing null-active admission path and
restart preparation. Partial co-flush/fused waits drain on this idle boundary.

Dependency review: maintenance uses try-locks (active then prepare), never waits
for allocation/immutable capacity. Prepared destruction returns physical storage
before budget. Flush executes outside these locks. Empty-set reader drain is
outside active lock, allowing independent writers/reads; its charge persists.
Exact reserve invokes cache reclaim outside the budget lock as before. No new
per-Put counter, clock, cache lookup, or admission mutex. Fold partition and
separate64KiB obligatory floor unchanged. No routing representation/on-disk change.

Acceptance: deterministic tests for no false shedding, full idle lending,
dirty-tail visibility, empty ordinal reuse, reader lifetime and writer resume;
WAL on/off, partial batching, reopen/crash, hard joint bound and floor. Native
smoke then fresh5B C500M and A/B/D1B at original608MiB/.025/WAL-off settings,
including throughput, cleanup, RSS HWM, cache duty/hits/reclaims, CPU/I/O and
routing/FPR. Preserve all original evidence. Root EBS headroom must be resolved
before campaign; never remove logs/results/preservation archives.
