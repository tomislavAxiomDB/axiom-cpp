# Moving popularity: completed Axiom pair

Campaign `/home/ubuntu/axiom-moving-locality.20260925.0kljrx8r`.
Both native validation and original/analysis/locality checksums PASS.
This closes the pair, not the queued Rocks/Splinter comparisons or parent plan.
See LOCALITY.md for published basis, semantics and predeclared windows.

| Metric | Sharing ON | Sharing OFF |
|---|---:|---:|
| Fresh5B load inserts/s |3,601,213.688|3,563,594.968|
| Original300s Gets/s, full phase |455,994.593|473,257.737|
| Reversed300s Gets/s, full phase |540,111.923|585,064.923|
| Return300s Gets/s, full phase |499,420.847|473,141.070|
| Original final60s Gets/s |499,627|473,306|
| Reversed final60s Gets/s |540,107|585,217|
| Return final60s Gets/s |499,497|473,090|
| Whole-process RSS HWM GiB |8.070477|7.913174|
| Cleanup seconds |7.093830|8.963240|
| Original p99/p99.9 microseconds |785/1581|439/586|
| Reversed p99/p99.9 microseconds |419/536|417/537|
| Return p99/p99.9 microseconds |437/583|439/586|
| Measured global negative-query FPR |2.2976%|2.2987%|

Both modes return to their original settled rates. All actual locality changes
meet the declared recovery criterion starting with the first10s window and
confirmed after30s. This establishes no sustained dip at this window resolution,
NOT an exact instantaneous recovery or absence of subsecond latency transients.

Sharing is NOT a uniform win: ON is~5.6%faster on original/return settled windows,
but~7.7%slower on reversed. Full-phase originalON is also slower: its first
phase overlaps97,627,217,920Bcompactionreads and95,905,394,688Bwrites, whileOFF
has0compactionI/O throughout allthree read phases. Do not omit this difference
or substitute settled windows for the full averages. ONlaterphases0compactionI/O.
Allphasesbotharms0cachecapacityreclaims;0optionaladmissionsbefore/afterclose.

## Evidence for directional asymmetry

Reversal maps rank r to logicalID N-1-r BEFORE the normal hashed key encoding;
it consequently favors recently loaded IDs. Physical keys remain scattered.
For all sampled memory-ledger rows inside the reversed phase:

| Mode | Samples | Active memtable bytes min/max | Cache loan bytes min/max |
|---|---:|---:|---:|
| ON |373|0 /0|636,518,400 /636,518,400|
| OFF |401|266,664,768 /266,664,768|0 /0|

OFF keeps~254.31MiB of active memtables whileON has drained them and lent
607.03125MiB to its page cache. This supports the recent-ID residency explanation
for OFF's bigger reversed-phase advantage, but is not a per-Get hit-source
measurement. Do not claim exact causal attribution to memtables orcache sharing
alone. Different load histories/topologies remain; one trial perarm.

Both reversed and return phases drive roughlythe same device-read volume within
eacharm despite different operation counts: ON548.793/549.189GiB and
OFF547.203/546.935GiB per300s. This is consistentwith differing fractions served
without device I/O; it does not identify the precise in-memory hit source.

No corrective engine policy change or extra control was made mid-campaign.
Next: complete identical new-locality profiles on Rocks andSplinter.

## Code attribution and design question (2026-09-25)

`src/database_cache.cpp:TryReleaseIdleWritePipeline` does more than release
unused reservations: on idle writes it seals a populated active memtable,
queues it for flush, and clears the active pointer. `PageCacheThreadMain`
invokes this on `decision.idle_writes`. This confirms a policy-driven loss of
record-level residency, not simply addition of page-cache capacity. Normal
reader lifetime, flush and WAL ordering still apply; this is not data loss.
`Database::Get` probes memtables before disk routing; `ReadBucketPage` caches
4096-byte pages by immutable file incarnation, file ID and page offset.

User questions now concern avoiding populated-memtable draining merely to
create cache space, and a possible whole-key/value cache. A record cache is
an established design (RocksDB has an optional table-level row cache), but
the questions do not authorize changing this measured campaign. Candidate
design: preserve populated memtables absent a separate flush requirement,
borrow genuinely unused capacity, and evaluate point-record caching separately
from page caching under the same total budget and obligatory cache floor.
Concurrent write/read-fill ordering, deletes, visibility, exact memory charges,
and scan behavior require explicit treatment before implementation.

The observed reverse-phase regression remains consistent with recent-key
memtable residency plus page-granularity amplification, not a quantified causal
split: no per-phase Get-source counters isolate those contributions. No new
implementation, additional control, or benchmark restart was performed.

User clarification: preserving populated memtables must NOT permanently pin
the pipeline, including when writes filled it or stopped in a partial batching
generation. `FlushWorkerThread` uses `cache_idle_write_drain_` to unblock both
fused-L0 holds and incomplete co-flush cohorts; the same idle path also seals
the active tail. A future change must separate draining already-sealed work
from prematurely sealing the partial active tail. Merely disabling idle drain
would be incorrect. Full/sealed work remains flushable, physical memory stays
charged through retirement, and cache loans become available only after real
release. Empty prepared storage and unused growth reservations are distinct
from live records (reservation shrink would require safe writer re-admission).
Possible KV-cache extension: flush for persistence, retain selected hot records
as clean evictable entries rather than pinning whole memtable allocations.
User agrees with the design direction; latest messages remain design questions,
not an instruction to interrupt competitors or launch an implementation arm.
