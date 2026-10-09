# Concurrent publication under exact-key ownership

Parent ACTIVE. Best completed Axiom47144.641597/s is committed as4cafbd4;
latest direct-completion45317.679034/s was rejected, versus retained
Rocks52234.724766/s. Current all96 profile attributes219.060 summed seconds
to batch work, including103.145 at shard preparation and91.155 at the global
range publication gate; read I/O417.013s remains a separate common cost.

The DB facade already owns every mutation's exact keys/ranges after sticky
transaction activation, including ordinary Put/Delete/Write and ingestion.
Activation takes exclusive family ownership, draining pre-activation calls.
The engine is private to the facade. Conflicting same-key writers therefore
cannot reserve/publish out of order. Independent keys need no common payload
publication gate. Direct Database users lack that ownership proof and keep the
existing fenced path. Merely replacing BeginPublication with Reserve for all
callers would be unsafe: a later same-key write could acknowledge before an
older batch's other keys become visible. Ownership is the required difference.

Add a private friend-only WriteKeyOwned entry used only while the facade's
KeyAccessGuard is held. Reserve a contiguous ordinary write-sequence interval,
install the already prepared image on its owner, then complete that reservation
before releasing key ownership. No sequence/fence is held across preparation,
allocation, budget waits or I/O. Existing snapshot fences drain all earlier
reservations and register retained history before allowing later writers.
Snapshot fallback retains its exclusive preparation admission order, preventing
wait cycles with prepared shards. Preserve no_slowdown using TryReserve with
an actual batch count and no waiting on an active snapshot/publication fence.

Latest reads must also tolerate multiple disjoint publishers. Replace the
single-writer odd/even epoch with monotonically counted starts/completions.
A latest read accepts a view only if both counters match before and after its
read. Each image starts before changing any head and completes afterwards;
fixed snapshots continue to use their protected sequence bound. These are
fixed control words, not per-key resident metadata or a tunable capacity.
Range/ingestion and direct-engine publications use the same epoch protocol.
Keep the old short publication mutex/fence for direct-engine/unowned calls.

Before representative execution: baseline failure and deterministic independent
publication, rollback, complete snapshot, old-history, same-key exclusion,
latest-read multiwriter crossing, no_slowdown, sequence exhaustion, lifecycle
and budget checks; full relevant core/fallback/error and both bounded workload
models/reopen/preflight. Then fresh unchanged1B/96/600+1800 Axiom-only proof
with retained Rocks and committed47k best. No configuration/harness tuning or
new Rocks control. The separately qualified published-narrowing fix is retained
and its severe-stall behavior remains part of representative validation.

Fresh candidate axiom-relational-owned-publication.20261009.074711 completed semantic/reopen/integrity checks: 40080.529943/s versus 47144.641597 strongest preceding Axiom and 52234.724766 retained Rocks. Classification REJECTED_AS_PERFORMANCE_CANDIDATE_PARENT_ACTIVE. Parent ACTIVE pending acceptance review; see bench/workloads/results/20261009-transaction-owned-publication.md.
