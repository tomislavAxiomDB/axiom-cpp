# Transaction latency and Close investigation

UPDATE 2026-10-08T04:55Z: user requested committing the current tested
implementation and continuing principled latency investigation. This authorizes
the current Close behavior with its reported discarded-output cost; it does not
establish a net performance win. Candidate013003 remains native/recovery PASS,
and the slower warmup/load, repeated compaction work and tail gaps remain open.
No benchmark is running, no configuration changed, and no control rerun is
planned. Next use the retained mixed CPU/wait attribution to identify repeated
work or avoidable dependencies in the common read-I/O path, qualify the specific
fix, then measure a representative candidate including maintenance and lifecycle.
The parent M3-M8 objective remains unfinished. Earlier entries are historical.

Parent objective: complete M3–M8 functionality and representative comparisons.
Current request (2026-10-07): reclaim obsolete databases, improve transaction
latency and investigate Close. Reopen reconstruction is an accepted cost and
is outside this pass. Preserve the validated configuration byte for byte.

Baseline: committed implementation 7b391e8, completed sustained mixed packet
`/mnt/nvme1/axiom-relational-mixed-progress.20261007.194650`. Axiom/RocksDB
measurement throughput 18,419/9,654 commits/s, StockLevel mean 8.455/6.117 ms,
overall p99 upper bound 9.175/7.733 ms, Close 22.732/0.151 s.

Cleanup completed: `/mnt/nvme1/axiom-obsolete-reclamation.20261007.b6nnid8u`.
Four superseded relational SST populations reclaimed 676,740,464,640 bytes;
raw free is now 1,100,699,664,384 bytes. Each receipt verifies every other
catalog node and extent unchanged. Logs/results/source remain; retired payloads
are explicitly marked non-reopenable. Latest mixed, snapshot, graph and original
root populations remain available.

Existing trace answers the first Close question: estimated bounds from mixed
completion plus separately reported updated-state validation show about 20.86 s
of its 22.73 s overlapping the producer body of bucket-49, a tier2→3 optional
preterminal fold already in flight. That entire merge lasted 35.038 s and
processed 85,074,345,984 payload bytes. The sampled Close interval used 4.84 CPU
cores, read 51.19 GB and wrote 27.52 GB; route drain was 0.152 s, metadata
publication 0.295 s and retirement 0.712 s. Bounds are estimated because the
maintenance receipt has duration but no explicit start timestamp. Nested phase
sums are not elapsed critical-path totals. This is not evidence of a slow fsync.

BeginShutdown already excludes new optional claims. The claimed merge must
finish or use a supported rollback boundary: inline route mutation cannot simply
be abandoned. Investigate useful parallel work and safe publication boundaries;
never return success with unpublished accepted writes or skip authoritative
route cleanup. No arbitrary cancellation timeout or resource-capacity change.

Latency question: in the same 16-caller mixed traffic, is the shared cost in
point-read I/O, iterator preparation/merge CPU, runnable delay, key locks, or
maintenance interference? StockLevel scans up to 200 order lines, then reads
unique stock rows. Collect a bounded continuation on the completed mixed DB,
with exact prior counters/configuration bound before Open and fresh unique
History IDs. Capture on-CPU and scheduler waits across all five types, plus
Close; preserve model/reopen checks and resource coverage. This diagnostic is
not a fresh-load performance acceptance result. Reuse the completed Rocks
control. Once a dependency or repeated-work cause is established, implement
and run focused semantic/concurrency gates, then a representative Axiom
candidate including slow windows, resources and lifecycle.

The continuation packet
`/mnt/nvme1/axiom-mixed-latency-profile.20261007.aa4xwboc` completed PASS at
22:04:07Z: 2,357,502 mixed commits in 120.093 s, state checks before/after and
after reopen. Close was 0.646 s, final close 0.641 s; reopen 41.668 s.
This diagnostic continued the existing population and is not representative
acceptance. Both engine configuration and transaction mix remained unchanged.

CPU attribution covers the complete mixed interval: 110,498 samples overall,
107,546 in the 16 transaction callers. StockLevel accounts for 57,992 caller
samples. Ordered-index construction/probing accounts for 18,821 samples;
the largest additional scan stacks are bounded-tail heap selection, including
6,156 heap-adjust samples and 4,089 comparison samples within that heap.
The middle 12.009 s scheduler window has 94.263 summed caller seconds off CPU:
72.733 in point reads, 19.995 in scan I/O, only 0.033 runnable/preempted.
All five transaction types have read waits; transaction locking is not the
dominant measured dependency. There are no reported lost records or negative
intervals; 11 unmatched caller switch-ins touch window boundaries. Perf warns
of 38 out-of-order CPU events; sort/filter and attribution receipts are retained.

First candidate: apply the iterator's exclusive upper bound (forward) or
inclusive lower bound (reverse) before selecting unindexed memtable tail heaps,
including their bounded refills. The previous path selected and sorted unrelated
keys and applied the bound only in the final merge. Snapshot publication,
source leases, duplicate/tombstone resolution and existing capacities are
unchanged. A counter separates visited tail records from eligible heap
candidates. The new fixture deliberately holds index-builder locks in another
thread and checks bounds, snapshots, deletes and duplicate-induced refills.
Its initial failure exposed a fresh legacy-layout Open bug: native
is_regular_file reports ENOENT for the absent tiered layout marker. The gate
now treats that ordinary absence correctly while preserving all other errors
and incompatible-layout rejection. The fixture explicitly covers fresh legacy
Open and uses tiered mode for its bounded-tail model. The earlier scan-only
gate passed its other ten checks.

Close evidence: the short Close has 55 main-thread CPU samples, 19 in
PoolAllocator::Deallocate and 9 copying within that free path. The first
candidate sorted handles within each retiring segment. This was rejected:
`axiom-close-latency-candidate.20261007.wwy55r57` passed its models and reopen,
but Close/final Close were 0.687/0.671 s against 0.646/0.641 s. Segment-local
ordering still pulls donors from other segments and adds sorting work. The
preceding `2ipw15k5` launch failed the positive-duration guard before Open;
it is not a measured result. The replacement used one second of mixed traffic.

The revised candidate orders all exclusively owned routing entry buffers at
terminal destruction by allocation class, slab and stripe. Freeing the oldest
slab first avoids pulling its dying buffers into later holes. The runtime API
only snapshots keys and sorts caller-owned items. Each owning chunk reference
is cleared immediately before ordinary hfree, preventing later double frees
after handle recycling. It preserves unrelated allocations, pins, grace periods,
unfinished-migration fallback and ordinary segment retirement. Concurrent
relocation can reduce ordering effectiveness but cannot change the comparator
or the ordinary free contract. Workspace contains one item per actual handle;
page-rounded allocation must fit the existing one-bit-per-entry transient
allowance, otherwise teardown falls back unchanged. No pipeline loan, resident
per-key state, allocator policy or resource setting changes. The allocator
fixture covers unrelated owners, live pins, concurrent traffic, multiple
classes, large allocations and accounting. Accept only after focused gates,
a measured lifecycle improvement and fresh representative Axiom evaluation
against the retained completed Rocks control. The active-compaction Close cost
remains separate and unresolved.

Core qualification: `axiom-latency-core-gate.20261007.v117grce` passed 26
checks, including the full disk/compaction scan model, snapshots, transactions,
range deletion, Rinne concurrency and routing migration/memory accounting.
Only the fresh legacy Open fixture failed. The follow-up
`axiom-latency-core-resume.20261007.bsih9bna` binds those sources and changes
only the ENOENT guard and fixture; both options-file policy and the completed
bounds/legacy fixture pass. Full source hashes and inherited receipt identity
are retained. Workload qualification and representative acceptance remain open.

Workload qualification `axiom-latency-workload-gate.20261007.6qh9f4g7` now
passes: uninstrumented mixed models/histories/reopens for both engines, native
production preflights, runner/stop/validator checks and a repeated Axiom
continuation. Close-only diagnostics above do not establish representative
acceptance. The latest completed continuation is `wwy55r57/diagnostic.jsonl`;
bind subsequent continuations to its counters and unique History ordinal base.
Next qualify the global terminal ordering, measure it on this existing ~1B
population, then evaluate bounded scan selection in the full sustained workload.

Global-order qualification: `axiom-latency-core-gate.20261007.190saeyj`
passes all 27 checks, including the complete disk/compaction scan model in
91.36 s. `axiom-latency-workload-gate.20261007.fednf14m` passes both mixed
models/histories/reopens, native production preflights, runner/stop/validator
checks and Axiom continuation. Close diagnostic `8dzamn0d` is running under
`axiom-ycsb-eval-close-latency-candidate-224040.service`, main17131/native17155
(startticks182324626), prior wwy55r57. Sources are frozen during the job; no
stop request applies. Follow its immutable receipt for terminal status.

Global-order lifecycle diagnostic `8dzamn0d` completed PASS at22:42:35Z:
Close0.472477597/finalClose0.424744074s, baseline0.646019240/0.641273852s.
All three model checks and reopen passed; reopen41.96348296s. Terminal scratch
32,440,320B for1,351,680handles fits168,936,575B existing transient allowance.
Main/native/sampler and watcher drained; raw permissions restored. Proceed to
representative acceptance in fresh packet `axiom-relational-mixed-latency.20261007.224243`
with unchanged profile and completed Rocks194650 control provenance. This
quiet-lifecycle improvement does not resolve the active-compaction close tail.

Active-fold follow-up, read-only while representative sources are frozen:
inline producers publish readable output ranges before retiring source routes
(`relocate_inline_frontier`); progressive fragment commits durably save output
images/manifests before saving source suffixes and physically retiring covered
source SSTs (`durable_seal_handler`). The existing exact-transfer cancellation
requires no progressive source commit. A terminal pause for streaming folds
would therefore have to preserve/validate a recoverable partial run, drain every
producer/write/route owner, retain all uncovered source suffixes, and adapt the
allocator/scheduler finalization. Treating an interrupted producer as ordinary
success or removing its output is unsafe: its sources may already be retired.
No such change is bundled with the bounded scan/quiet-teardown candidate.
The fresh run will show the actual active fold at its close boundary; reuse its
existing phase/resource trace rather than starting another capture campaign.

Representative candidate224243 completed PASS at23:30Z. Exact full result and
limitations are in bench/workloads/results/20261007-latency-close.md. Throughput
19,464.659/s (+5.675% prior,2.0162× Rocks), StockLevel mean/p99 -13.08%/-42.86%,
overall p99 -8.57%. Other four p99 bounds unchanged, Delivery mean +1.91%,
OrderStatus +0.11%, rare maxima for four types increased to52–66ms. Mixed I/O
per commit rose7.78%/8.50%; CPU fell8.933→8.706cores, nativeRSS3.491→3.484GiB.
Close0.601/reopen43.840/finalClose0.534s, all models and drain/restore passed.
Bucket49 completed~30.33s before close, so22.73→0.60s is not a causal cleanup
claim. Keep the global-order quiet diagnostic as its direct comparison. The
active-fold and persistent-error protocols remain separate unresolved parent
work. All qualified engine/harness sources stayed unchanged during the run.

Healthy active-compaction Close, selected design (2026-10-08T00:58Z):
The final forced flush already accounts fused memory inputs through
in_flight_flushes until their durable publication. Therefore, after that flush
succeeds, remaining producers have only durable disk inputs; finishing their
entire optional/required cascade is not a user-visible durability dependency.
Request a distinct terminal compaction stop then, check it at reader refills,
new output-buffer admission and streaming journal transfers, join every
submitted producer/consumer, and preserve durable source/committed fragments.
A real I/O error always takes priority and still reports failed Close.

A healthy stop must never masquerade as ECANCELED I/O success. Use a separate
internal exception/state; the error-close ownership guards admit either explicit
terminal outcome. Retain partial routing and its actual workspace/debt charges
until Database destruction, as healthy Close already retains routing. This also
preserves raw memory-sampler pointer lifetimes through Shutdown. Destruction
physically frees routing before returning its retained charges; benchmark Close
already includes DB destruction, so this does not move work out of the measured
tail. Closed iterators reject access. Wake only admission waits after the forced
flush, never release existing charges early or cancel submitted buffers globally.

Acceptance: deterministically hold a real background producer after frontier or
live route mutation; Shutdown must request the stop, drain/join, return success
without an I/O error, preserve full ordered tombstone/empty-value recovery and
renewed writes; cover streaming and durable fragments, active consumers, resource
charges and concurrent memory observation. Normal recovery/error gates then a
production-scale candidate including Close, reopen, cleanup and all slow windows.

Gate5bevovit passed all three healthy cases01:03:41Z, including12,582,912
records, concurrent memory observation, full ordered reopen model and renewed
writes. Expanded coreyyzja4il later found the durable-fragment hook could land
on the final seal: the current merge finished, then a subsequent unclaimed
merge observed stop, correctly leaving no partial-routing flag. The fixture
requires an actual post-publication partial stop. Add the production stop check
at that durable fragment boundary rather than weakening its assertion. Other
normal/failure cases continue under the frozen source gate.

Final lifetime correction selected: retained routing and its actual accounting
must outlive raw Shutdown observers on error as well as success. Physical
routing retirement belongs in Database destruction, after observers leave;
benchmark Close includes destruction. Error-close admission already cancels
preparer waits, so that join does not require prematurely freeing routing debt.
The focused error fixture will sample routing through failed Shutdown, then
stop its observer and exercise the same final routing/debt release helper used
by destruction. Record the distinction between joined I/O owners and physical
routing retirement explicitly. Also emit cold Close boundary timestamps and
retained workspace counts to distinguish an active stop from a quiet close.

Final native qualification, 2026-10-08T01:31Z: core vsjpx0u1 passed61/62;
focused final delta52iej0dg passed20/20 and finite metadata/data retries. Its
combined receipt explicitly retains the original failure and repaired assertion.
Both engine workload/model/history/reopen/preflight gate_dzi5hhh passed. Fresh
representative candidate013003 launched01:30:12Z, unchanged profile and retained
Rocks194650 control. New performance is pending; compare to224243 as well.
Raw free861.535GB exceeded the existing649.422GB admission estimate. No
configuration change, new control, stop request or commit. The full warmup and
measurement, Close/reopen, active-work receipts and I/O remain acceptance inputs.

2026-10-08T02:29Z decision point: representative013003 completed PASS with
19531.138 commits/s, +.342% versus accepted224243 and2.023× retainedRocks.
All40-minute commits regressed3.080% because warmup was slower; load took377.698s
versus356.959s. Latency gains largely persist. ActiveClose.868886s and final
activeClose.858640s are verified bounded-response observations, but NOT accepted
as a net performance improvement: reopen reclaimed26,708,790,659B abandoned
output, and finalcatalog retains20,392,200,545B uncommitted bucket50 output.
Reopen42.475s/modelPASS does not include future repeated compaction. The current
streaming whole-level protocol excludes the separate durable-fragment handler;
preserving producer/route progress needs a durable resume protocol. User must
choose whether the measured discard/rework cost is acceptable before this healthy
policy is accepted; otherwise preserve draining semantics while implementing
resume separately. No configuration change or new control. See the full report
20261008-terminal-close.md. Error-close foundation remains separately qualified.
All processes drained; sources/profiles/libs verified, rawroot:disk660 restored.
