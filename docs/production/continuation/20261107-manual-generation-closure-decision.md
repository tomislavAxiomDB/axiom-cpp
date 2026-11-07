# Manual generation closure

The 32-caller, 30-minute correctness run `mixed-stress-v3` stopped making
progress at 195,765 model steps and 104 maintenance cycles. Its preserved
database and debugger captures are under
`/mnt/nvme1/axiom-production-continuation-20261104/mixed-stress-v3`.

Both flush workers were waiting for a physical L0 generation; both compaction
workers were idle. The oldest generation, 15990, contained only slot 0 with
span 1 (fixture K=2). Generations 15991–15993 occupied the other ranges, and
generation 15994 was waiting. Manual compaction had closed before 15991, but
`sealed_l0_before_` was still zero. Automatic compaction was enabled, so the
manual scheduler exclusion was not the cause.

`ForceFlushImpl(true)` advanced past an empty or absent active buffer without
publishing the sealed boundary. Unlike a nonempty flush, the skipped tail
cannot produce a run carrying its remaining logical span. The oldest cohort
therefore never became complete, blocking chronological compaction and later
flushes. Newer writes eventually exhausted their existing memory budget.

The fix publishes the seal while holding active ownership and uses the existing
sealed-cohort normalization before allocating a successor. The closure census
uses the existing reader hazard and flush-queue mutex, so it does not wait for
a writer holding active ownership while waiting for memory. Rotation transfers
ownership under that queue mutex. After the seal, no new owner can acquire an
older generation; incomplete runs and still-discoverable buffers continue to
prevent normalization. Recovery still derives closure from durable identities;
this change does not rewrite them.

The directed test covers empty and absent active buffers, WAL enabled and
disabled, writer-admission independence, memory bounds, retained values and
reopen. The prior core fails with “manual flush left a closed generation waiting
for absent slots.” Existing ingestion closure and manual compaction tests also
exercise incomplete-run rejection and publication recovery. Artifacts:
`manual-generation-closure-v1/{negative,fix-status,qualification-status}`.

The corrected `mixed-stress-v4` run passed the full 30 minutes with 1,195,654
checked steps, 642 maintenance cycles, all twelve operation classes per caller,
and final model/reopen verification. No worker or maintenance errors were
reported. The failed v3 run remains preserved as failure evidence.
All three directed concurrency regressions then passed whole-engine TSan on the
final core, without suppressions (`tsan-final-v2`). The earlier full-suite
lock-order warning remains recorded separately; this does not relabel that run.
Configuration, TRLMap behavior and memory budgets are unchanged. This is a
correctness/progress repair; no throughput improvement is claimed. The separate
remote production campaign uses its earlier sealed binary and does not measure
this fix.
