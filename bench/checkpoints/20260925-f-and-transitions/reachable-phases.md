# Fixed-build sharing-ON continuous sequence

User2026-09-25 requested: after the currently running fixed-build5B+1B mixed
regression, run the workload sequence with sharing ON. This adds one requested
arm ahead of the already queued Rocks/Splinter arms, not a new control campaign.

Use the qualified26bc2954...372e39e6 binary already running mixed; no rebuild or
engine changes. Hardlink the earlier qualified ON sequence runner and validators
unchanged. Fresh5B load16clients, then96clients continuously C300s -> A300s ->
E300s -> mixed300s -> C300s. Same seed20260925,608MiB pipeline,11960320B shard
memtable,64KiB obligatory floor+sharing,2.5% targetFPR,WALoff. No close/reopen,
flush/reset or background-work drain between phases. Compare with prior frozen
ON/OFF sequence with new-build/history/single-trial caveats; not a cache-only pair.

Current native mixed is3707501/ticks73516453, runner3707322/ticks73509479,
wrapper3707498; rootaxiom-reachable-mixed-5b.20260925.dm_94u80. No benchmark stop
is authorized or performed. Replace only its independent Python scheduler unit
axiom-ycsb-eval-static-reachable-queue-dm-94u80.service (PID3677512), after exact
command/PID/ticks/single-member-cgroup checks and a ready replacement scheduler.
The original comparison launcher3560768/ticks72763027 remains held. Native
benchmark and original launcher are separate scopes from the replaced scheduler.

The new detached scheduler validates and reports the completed mixed regression
with the existing frozen reporter before launching the new ON sequence. Sequence
completion must pass native count/error/phase/histogram/memory/manifest checks,
sharing activation and zero optional admissions after close. Only after its
report succeeds and raw permissions are restored does it release the original
Rocks/Splinter coordinator. Any failure is recorded HALTED without automatic
native stop, retry, permission bypass, manifest relaxation or launcher release.

Acceptance: complete both current mixed and requested ON sequence with measured
load and per-phase throughput/latency/resources/useful work, preserve reports on
root EBS, then allow original competitors to continue. Parent evaluation remains
open. The replacement scheduler/receipts/identities are durable in the new root.
