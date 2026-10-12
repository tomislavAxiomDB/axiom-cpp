# Atomic batch publication prototype

2026-10-07 replacement in progress: the 999,561,142-record relational comparison
passed both engines' native/model/reopen validation, but Axiom modifying commits
were59.83/154.01/134.76 per second versus Rocks13914.03/78449.97/9067.97
(NewOrder/Payment/Delivery). Axiom load was3.288M records/s. No transaction
performance acceptance is established. User explicitly rejected one sealed
generation per transaction; this is an implementation artifact, not atomicity.

Dependency: each Transaction::Commit builds a WriteBatch; WriteBatchImpl takes a
whole prepared set, seals its active predecessor, queues its own sealed image,
then subsequent transactions need another generation and immutable capacity.
The replacement prepares unpublished records in ordinary active shard arenas,
with their shard writer locks and active-set lifetime held. No per-record side
array or additional generation is needed. Allocation/copy/admission precede the
sequence publication fence. The final nonthrowing record/head publication uses
the existing reader retry epoch; later writers remain sequence-fenced, older
writers on other shards can complete. Failure rewinds private record/arena
cursors; any retained committed pages remain charged. Rotation occurs only when
capacity cannot admit the batch. Range-marker batches retain their separate
immutable index publication until that representation supports safe append.

Acceptance: deterministic shared-generation/no-flush, failed-preparation absence,
reader atomicity, older-writer progress, snapshot and Merge retention, no_slowdown,
multi-shard capacity, flush/compaction/reopen tests; unchanged representative
configuration and full 1B-scale relational candidate with all validation/cleanup.
Reuse the just-completed Rocks baseline; report history-size differences caused
by different committed counts. A passing test or candidate closes no parent goal.

M3 implementation decision, 2026-10-06. The atomic Database::Write prototype
passed focused functional gates in tests-31, including ordinary/coalesced/fused
configurations, sequence offsets through serial/parallel flush, model checks,
concurrency, rejected batches and clean reopen. Its performance is not accepted
yet. The separate batch workload passed three fixed qualification cases; the
uninstrumented candidate packet is
`/mnt/nvme1/axiom-batch-qual.20261006.6vsfa77j`.

The representative native run and all four model/reopen checks passed, at
262.820 batches/s and 8410.239 record operations/s. Mean Write was 12.433 ms,
maximum 4.930 s. The complete bracket wrapper FAILED its post-run calibration;
performance remains unresolved. Full evidence and limitations are recorded in
`../../bench/workloads/results/20261006-batch-replace.md`.

## Required ordering

An unfinished batch cannot reserve an ordinary sequence range, allow later
point writes to become readable, and publish itself arbitrarily later. For
example, a batch writes x/y, a later-sequence Put writes x, and a Scan returns
new x/old y before the batch publishes. Keeping the later x after publication
does not admit a serial ordering of these observations. Waiting for every old
writer on each point acknowledgement is already rejected by measurement.

The prototype prepares a batch privately in a normal, budgeted MemtableSet.
Relative operation sequences retain batch order without assigning a global
commit order during copying. A per-shard sequence base is fixed before exposing
the set. Flush snapshots keep that base once per shard; their record views stay
pointer-sized and memtable slots stay 32 bytes.

Publication reserves the global range and exposes the complete set under the
existing flush-queue lock. A bit in the sequence clock marks only this final
publication interval. Later reservations wait for that publication before
installing data; earlier point reservations can finish independently. The
interval contains no copying, I/O, allocation, budget wait or old-writer wait.
No completed-prefix scan, condition-variable broadcast or new ordinary-reader
lock is added. The clock bit is masked when collecting GC coverage.

## Pipeline and ownership

Use the existing prepared-set owner and its reservation; a separate allocation
could deadlock behind an idle prepared successor consuming the remaining
budget. Taking a prepared set and requesting its replacement remains serialized
with ordinary rotations. Account the private owner explicitly until publication
or failure. At most one batch is being prepared per database.

Before publication, seal and enqueue any current active set in normal generation
order, draining only its already-admitted memtable stores. Wait for immutable
capacity before entering the publication interval. A future-generation batch
must not occupy the sole flush worker ahead of its still-active predecessor.
The batch is sealed and goes through the existing whole-run flush publication;
no partial flush output can expose only some of its operations. The next active
set receives the following L0 ordinal. Coalesced/fused paths must preserve that
ordering and all source sequence bases.

Existing Get/Scan register a whole queued or flushing set, then capture disk
metadata. A batch is present as a whole set or a whole published run. Flush keeps
its memory image readable through run publication and does not make that run
compaction-eligible until the memory readers drain. This establishes batch
visibility; it does not provide the point-in-time snapshot semantics due in M4.

Validate operation support and capacity before publication. Initially support
default-family Put/Delete; reject range/Merge/nondefault-family operations until
their own implementations land. WAL-enabled batches must return NotSupported
before any effect until an unambiguous batch frame exists. Do not log a batch as
independent Puts. An oversized batch fails atomically within the configured
memtable budget. Recovery atomicity and synchronous durability remain M1 work.

## Qualification and costs

Deterministically pause batch preparation and prove ordinary point writes and
reads finish. Hold an older reservation and prove the batch can publish; pause
only the final publication and prove later reservations cannot expose a later
value first. Test complete batch visibility in Scan/Get, same-key operation
order, failed-batch absence, concurrent conflicting writes, rotation, budget
exhaustion, coalesced/fused flush, compaction and clean reopen.

A batch consumes a sealed generation, so small multi-operation batches may
incur substantial flush and run overhead. Report that cost in a separate batch
workload before accepting the design; successful atomicity tests alone are not
performance acceptance. Keep the ordinary point-write benchmark path and its
existing controls unchanged. This prototype does not settle M4 snapshot
publication or version retention.


## Transaction access model, 2026-10-07

The shared-generation fix passes the1B comparison but NewOrder remains1342/s
versus Rocks13914/s. A focused continuation of that candidate, with unchanged
resources and16callers, attributes866.05 of ~961 available caller-seconds to
exclusive family-registry locking in BeginTransaction; validation-stripe waits
sum12.10seconds. Source connects the wait to shared ownership held throughout
existing reads/commits. The initial activation fence was repeated on every start.
Evidence: /mnt/nvme1/axiom-relational-profile.20261007.glgtf_hc/decision.json.

User requested per-key/row conflict ownership. Remove the256-stripe scheme.
Reuse the exact-key/range lock manager: lock membership is by full canonical
family/key bytes, entries exist only for live owners, and the manager mutex
protects bookkeeping only. No DB operation or blocking wait retains that mutex.
After one writer-draining activation, all writers participate permanently for
this DB lifetime, allowing subsequent transaction starts to share family access.
Serializable predicate epoch must be captured before the snapshot now that
writes can overlap snapshot construction; conservative retries remain allowed.
Snapshots/sequence boundaries and atomic shared-memtable publication are retained.

Commit validates each distinct key once. Immutable run sequence upper bounds
exclude runs entirely before the retained snapshot. Recent/mixed runs retain
normal routed lookup and file leases; range-only markers are checked separately.
The retained snapshot prevents insert/delete conflict history from disappearing.
No recent-version side index or fixed resource capacity is added. Existing
lock timeout/no-wait/shutdown behavior applies to genuine per-key/range conflicts.

Acceptance: same-key exclusion, old-stripe collisions and independent transaction
starts make progress with another commit held; no leaked key locks; old-run
validation does no SST probes; flushed point/range deletion conflicts retained;
existing snapshot/batch/Merge/import/checkpoint/backup suites pass; both relational
fixture models/reopens and exact production preflight pass; then same representative
Axiom arm against the retained Rocks baseline, including maintenance/resources.

## Snapshot publication independence, 2026-10-07

Delivery continuation8dyid15z records301999scan passes for43386attempts, with
104.298B tail records examined and no ordered-index builds.98.74%of caller CPU
samples are in scans; the batch gate accounts only0.335caller-seconds waiting.
Snapshots already fence all earlier sequence reservations and retain visible
versions. Later point/range/import publication cannot change this result. Remove
publication retries from all fixed-snapshot read paths; retain latest-read epoch
and physical source leases. Test progress while a later logical publication is
held, with newer puts/deletes/ranges and memory/flush storage. Separate remaining
unindexed-tail CPU work from commit serialization; do not attribute Delivery to
a gate whose measured wait is negligible. Budget/configuration remains fixed.

The profile also proves an independent tail-scan cost: typed snapshot scans
passed allow_build=false to the existing lazy order index. Every scan therefore
filtered the whole growing memtable log. Allow bounded index construction; fund
all arrays, control owners, run vectors, sort/merge scratch and reader-retained
versions through an allocator charged under the shard writer lock before each
allocation. Keep the existing flush-history allowance funded. Free charges only
when their allocations die; failed/private builds roll back automatically and
read through the old index plus tail. Use complete existing index blocks for
bounded active views, preserving the existing block geometry and memory limit.
No eager write-side index, new worker, configured capacity or format change.
The set-wide merged index remains disabled for typed snapshots.

Acceptance adds retained-index readers overlapping growth, capacity-refused
build cleanup, ordered contents, record admission under index charges, and
reset returning charges. Small fixture allocation-accounting tests are separate
from unchanged representative settings. Initial core compilation found C++17
array allocate_shared incompatibility; use the allocator-aware shared_ptr array
constructor instead. Gate139 rxp7phhe preserves the compile failure; revised
gate139 pe9j46xi is running. No benchmark was launched with unqualified code.

Gate139 pe9j46xi passed26core tests. Additional scan/memory gate140 5jar2r79
passed8/10; limit and coverage fixtures exposed bounded Scan routing through
iterator Seek(1) then a slab-sized refill, exceeding the actual result limit.
This behavior is independent of concurrent publication. Restore direct bounded
ScanOnce under an owned snapshot, with bound/prefix validation and the existing
32-bit output-offset guard. The original I/O-count/corruption tests are retained
unchanged. Gate139 uf19cvcd passed26core tests after this bounded Scan change;
gate140 zfe_qq7p runs final scan/memory and workload/configuration qualification.


## Modifying transaction attribution and candidate, 2026-10-07 06:15 UTC

Profile packet `/mnt/nvme1/axiom-relational-modifying-profile.20261007.zprayimt`
completed native/model/reopen validation and restored raw-device permissions.
Both 60-second intervals used the retained snapshot/index candidate and unchanged
production resources. Payment reproduced the deficit at 32443.952 commits/s;
NewOrder reached 18117.273/s after reopen and therefore does not attribute the
fresh-load 9137.660/s deficit. The diagnostic is not representative acceptance.

Payment's 16 callers accumulated 667.401 off-CPU seconds: batch write 381.693,
snapshot begin 160.531, point reads 111.063, key access 8.281, validation 5.826.
The largest batch/snapshot stacks wait for batch_write_mutex_. Complete CPU
stacks show 1547 condition-broadcast samples out of 3505 batch-path samples,
including 1180 in mutex wait paths: broadcasts are about two thirds of the
remaining samples. Flush workers consumed 10847 of 42191 total CPU samples.
There were 24271025 scheduler switch samples in Payment. Validation accounted
for 13194 of 30438 caller CPU samples in the original offset-bearing decode;
TRLMap routing dominates its top stacks. NewOrder likewise spends 30385 of
69060 caller CPU samples in validation. No scan path occurs in either phase.

The capture reports zero lost samples, with 1392 out-of-order events warned by
perf. Off-CPU intervals include wake-to-running delay; these are summed thread
seconds, not elapsed critical-path time. Main-thread joins are excluded. Full
attribution JSON, native CPU report and CPU-only stack extraction remain in the
packet; the latter excludes tracepoint formatting, not a new recording.

Owner chain: every point batch held the global batch mutex while broadcasting
flush_backlog_cv_ at entry and exit, waking idle flush workers that compete for
the flush queue mutex used by point reads. Existing-capacity appends produce no
flush work. Change the capacity-drain flag and notifications only when pressure,
missing active capacity or a failed capacity admission requires draining.
Existing range/private-generation batches retain their drain protocol.

Conflict validation pruned old SST pages only after routing all tree levels.
Maintain one conservative maximum sequence over published metadata, including
source bounds, range-only runs and retired runs. After active/immutable owners
are pinned and searched, a snapshot newer than this bound cannot conflict with
disk data and skips routing. Metadata raises the bound before publication;
flush removes its memory owner later under the queue mutex already captured by
the reader. Import retains the logical publication fence. Retirement never
lowers the bound. No per-key side index, recency walk or resource setting changes.

Acceptance: deterministic validation progress with disk routing held, including
memory mutations, subsequent flushed deletion/range conflicts and reopen;
fitting batches do not force a flush boundary; existing capacity/rollback,
coalesced/fused draining, snapshot/Merge/import/backup gates; fresh 1B relational
candidate against the retained Rocks run. Global preparation/snapshot locking
still exists and is not declared resolved by shortening its owner work. If it
remains limiting, use the resulting attribution to remove that dependency safely.
Parent modifying performance and the wider M3-M8 evaluation remain unfinished.

## Remaining costs and next candidate, 2026-10-07 06:57 UTC

The fresh1B measured-cost candidate pq0oqwpm passed full model, aggregate and
reopen validation. NewOrder rose from9137.660 to11493.275 commits/s and Payment
from34017.921 to55528.726, versus retained Rocks13914.032 and78449.967.
Nine of16NewOrder callers completed only the625attempt minimum, with a60.298s
maximum operation. Racing first transactions each queued for an exclusive
family lock to enable sticky key ownership. Later shared readers starved the
redundant exclusive waiters. Continuation validation had already activated it,
so earlier profiles missed this startup-only dependency. call_once now admits
one exclusive activation and shares completion; a barrier regression requires
all first callers to observe disabled and exactly one exclusive drain. Gate143
53mhwwf0 passed26core tests; representative acceptance is still pending.

Payment profile bs070_v0 completed06:38:58Z with unchanged16callers/resources,
3725248commits/26132conflicts in60.00035s (62087.107/s). All before/after/reopen
checks passed. CPU99Hz plus scheduler switches recorded zero lost samples and
70out-of-order warnings. Complete attribution has33396CPU and8667336scheduler
samples. Summed caller off-CPU time is653.705s: reads494.151, batch64.421,
snapshot63.748, key access31.252, validation0.126. Customer-record pread accounts
for484.990s, district8.220s, warehouse0.089s. Actual key-conflict waits are0.395s;
the remainder of key waits is manager bookkeeping. Caller CPU samples: reads
17336, validation3536, batch2422, snapshot2005, key2717, othercommit1489,
other3124. This is attribution, not a matched fresh-run performance claim.

Next changes remove two demonstrated avoidable dependencies. A memory point
or tombstone at/above the conservative published sequence maximum already wins
over every disk point/range; after pinning/probing all memory owners, return it
without routing. Merge operands still enter the existing full merge resolver.
The bound never decreases; publication raises it before memory-owner retirement.
Tests hold routing exclusively and require both latest and snapshot memory
values/deletions to complete, followed by flushed point/range conflict checks.

Snapshot registration holds only the short publication fence when each active
table already protects history or has no record below the captured boundary.
An atomic flag publishes completed history marking, reset only with table
ownership. Hazard-to-reader-refcount pinning keeps the active owner alive;
private appends have no sequence and cannot publish until registration ends.
Sealed predecessors need only their heads at this newest boundary. If an older
ordinary reservation is unfinished, release the attempted fence immediately:
that writer might need a shard held by a batch which itself needs publication.
Only then enter the existing batch-lock/drain/history-mark path. Deterministic
tests pause private preparation, prove independent snapshot registration, then
prove the fallback cannot fence publication behind an older writer. Check the
captured values before and after flush, in normal/coalesced/fused modes.

Core gate144 and scan/memory/workload gate145 precede a frozen fresh1B candidate
using the retained Rocks control. Engine and benchmark configuration remain
unchanged. Acceptance requires all first callers progress, correct snapshots,
model/reopen checks and end-to-end comparison including cleanup/memory. No
performance gain is claimed for this candidate before that measurement.

## Common bottleneck profile and candidate, 2026-10-07 08:07 UTC

The fresh common profile `axiom-relational-common-profile.20261007.zm6fp3df`
finished PASS at07:37:09Z, with model/reopen validation and raw permissions
restored. Engine hashes match qff75n8m; all resources and workload operations
are unchanged. Payment and Delivery were captured in the same complete fresh
1B sequence. CPU99Hz plus scheduler tracing reports zero lost samples and63
out-of-order events. Both attribution JSONs, CPU reports, exact monotonic
windows and resource samples are preserved in that packet.

Summed caller off-CPU seconds (not wall-clock phase durations):

| Dependency | Payment | Delivery |
|---|---:|---:|
| Point reads |601.452|361.697|
| Scans |0|143.991|
| Key ownership bookkeeping/conflicts |49.999|3.904|
| Atomic batch writing |41.030|1.961|
| Snapshot start |0.886|0.084|
| Conflict lookup |0.172|0.076|

Shared on-CPU costs are memory point lookup, disk routing, comparison and
version validation. Payment validation has3536CPU samples,1075in memtable
lookup; Delivery1931/506. Snapshot starts are no longer a dominant restriction.
Payment bookkeeping wait owners are Register18.990s, Acquire11.008s and
Release19.606s; true key-conflict sleeping is only0.321s. Preparation's global
batch mutex still contributes40.201s and remains a measured restriction.

Raw-device resource averages: Payment5.303process CPU cores,64.3kread IOPS,
277.2MiB/sread,42.0MiB/swrite,0.149msmean read completion; Delivery8.308cores,
87.0kIOPS,445.3MiB/sread,138.7MiB/swrite,0.132msread. These do not establish
bandwidth saturation or a hardware throughput ceiling.

Diagnostic rates were63025.959Payment/s and16245.917Delivery/s. The bad Delivery
transient did not recur: this sequence did not encounter qff75n8m's38.05GB
input tier2-to3 fold. That difference does not clear the regression. qff75n8m
logs explicitly pair L0 refusals with incoming-growth waits on another merge's
staging owner. Releasing each unsuccessful claim broadcasts compaction_cv_,
causing other idle coordinators to retry without the dependency changing.
There were162704zero-admission attempts during the35.19s merge. Payment had no
such storm; it is a separate contributor, not an invented common explanation.

Selected changes: (1) use existing min/max sequence bounds to skip memory
owners that cannot affect the read/validation; (2) register and acquire a
short-lived exact-key owner under one bookkeeping lock, using borrowed bytes
for key comparison; (3) release no-progress compaction claims without waking
other coordinators, while retaining actual-progress notifications and the
existing configured polling fallback. No resource constants or configuration
changes. The shared read fix preserves memory-owner pins, range tombstones,
merge resolution and publication fences. Optimistic commits still validate;
pessimistic owner lifetimes are unchanged.

Gate147pie8eski passed26core tests. Gate148nfn0vgkl is qualifying the added
admission fix plus existing fold/retirement/core tests. The new admission test
holds the real output allocator dependency, observes the real coordinator wake
boundary, verifies released claims/no wake on failure, then successful progress,
notification, model equality and reopen after releasing that dependency.
After gates, freeze and execute the fresh1B full relational comparison against
retained Rocks l52_2832. Accept only complete phase/latency/resource/cleanup
results; Payment's gap, Delivery's regression, batch preparation serialization,
graph and the wider M3-M8 objective remain open.

## Common-cost candidate result, 2026-10-07 08:24 UTC

Packet `/mnt/nvme1/axiom-relational-common.20261007.c_erqzj5` completed PASS
at08:23:55Z; main3554139/native3554172 exited and raw permissions restored.
Gate148nfn0vgkl passed34core/fold/admission tests; gate149c_erqzj5 passed10
scan/memory tests, both-engine relational fixtures, model/reopen checks and
unchanged production preflights. Frozen403files. Retained Rocks l52_2832 receipt
and output hashes unchanged; no new control. Full numeric comparison is in
`phase-comparison.json` in the packet.

| Phase | Candidate/s | Previous qff75n8m/s | Rocks/s |
|---|---:|---:|---:|
| Load |2770128.548|2703324.979|1874755.408|
| NewOrder |23066.199|23623.552|13914.032|
| Payment |60650.472|62645.958|78449.967|
| OrderStatus |78943.951|69450.537|18015.424|
| Delivery |12152.375|8934.207|9067.966|
| StockLevel |9357.029|9010.840|2524.532|

Payment did not improve (-3.19%) and remains22.69%below Rocks. NewOrder-2.36%,
OrderStatus+13.67%, Delivery+36.02%, StockLevel+3.84%, load+2.47%. Separate
fresh sequences have different successful write histories and background
geometry; these are combined-candidate results, not isolated effect estimates.
Do not declare Payment solved or the parent objective complete.

Delivery again encountered a large optional tier2-to3 fold:75,114,078,208work
bytes,76,560,834,560admitted bytes,36.2673seconds. It did not exhibit the prior
162704-attempt feedback storm: the entire new run logged only event0 (logs
sample every200attempts). The comparable transition is stronger evidence than
the prior healthy diagnostic which lacked this merge. Delivery committed p99
upper3.932ms vs10.224ms; max41.197ms. Still below earlier14476.274/s, with a
substantially different compaction transition, so retain that distinction.

All16NewOrder callers85,322–87,872attempts; Payment222,894–235,669; Delivery
45,039–46,731. Final totals1,383,989NewOrders/3,639,053Payments/909,495,217,541
payment cents/729,170Deliveries. Aggregate and relational checks pass before
and after reopen. Reopen30.841911s; finalclose0.508462s; peakRSS2,817,584KiB.
Final cumulative reads1,278,853,099,520B/writes734,291,365,888B/canceled0.
Final route memory1,281,333,920B for1,036,012,371physical routes,9.89435BPE
excluding fences; zero duplicates/stale probes/reclamation errors. Shared raw
pool1,643,618,762,752Ballocated, peak1,684,999,766,016B, of2,199,023,255,552B.

Next measured restriction: Payment's prior exact-phase profile attributes
40.201summed caller-seconds to the batch preparation mutex; independent writer
shards nevertheless cannot prepare concurrently. Remove that unnecessary edge
while preserving shared-reader/atomic-publication ordering and the existing
pipeline budget. Continue all-phase comparisons, with Delivery transitions as
regression coverage. Graph and wider M3-M8 remain open.

Concurrent preparation candidate: fitting point batches share an admission gate
and own only their existing writer shard. Pin the active generation through the
ordinary writer hazard protocol, so rotation can seal it but must drain the
append before flush/retirement. BatchAppend already bounds/copies/rolls back
within the shard's existing reservation. Never take a second shard lock under
shared admission; a spanning/capacity-refused batch rolls back and clears its
hazard before entering the existing exclusive path. Publication still owns
range_publication_mutex_ and the sequence fence, with no copying/allocation
inside the fence. There is no new queue, worker, capacity or per-record index.

Snapshot fallback and ingestion take exclusive admission before their existing
fence/active-owner steps. Exclusive waiters close new shared admission so fitting
traffic cannot extend their wait indefinitely. Initial protection, old ordinary
reservations, range batches and no-wait behavior retain the previous protocol.
A deterministic regression pauses one append, requires another to publish and
a snapshot to register, then queues exclusive admission and verifies a new
no-wait append refuses. A real ForceFlush must seal but not retire the held
writer; releasing it must publish safely, finish flush and preserve the earlier
snapshot plus model/reopen contents. Gate1505u6snm75 is running qualification.

Qualification update08:40Z: gate1505u6snm75 compiled and passed23of26tests;
three old no-wait fixtures required rejection merely because active_set_mutex_
was held. The new writer-token path intentionally has no such dependency while
the owner is writable. Revised fixtures require success with a writable owner
and rejection after sealing when rotation really is required. Gate150302hku19
then passed all26core tests, including independent batch/snapshot publication
and writer-retirement in normal/coalesced/fused modes.

Final gate151r5pmm_5b passed13of14; the new alternate key-shard fixture paused
shard0, so ForceFlush correctly blocked in its initial GetSize() before reaching
seal. It was a fixture-boundary mismatch, not premature retirement. Place the
paused key in shard1 and an already-published key in shard0 so the real flush
reaches the writer-token drain. Keep history protected before pausing; verify
spanning-batch rollback/fallback plus earlier snapshot contents and reopen.
Gate1516tl_fc0q now passes all14batch/scan/memory cases and is building the
representative binaries for both-engine fixtures and unchanged preflights.
No performance claim yet for concurrent preparation. No resource configuration
changes or benchmark currently active. Next freeze a fresh1B candidate against
retained Rocks l52_2832; Payment remains the unresolved phase.

## Parallel point-batch preparation, 2026-10-07 09:02 UTC

Fresh representative packet `/mnt/nvme1/axiom-relational-parallel.20261007.6tl_fc0q`
completed PASS at08:53:03Z, including final model, aggregate, reopen and raw
permission restoration. Gate150302hku19 passed26core cases; gate1516tl_fc0q
passed14batch/scan/memory cases and both-engine fixtures/preflights. Configuration
and retained Rocks l52_2832 receipts remain unchanged.

| Phase | Parallel/s | Previous common/s | Rocks/s |
|---|---:|---:|---:|
| Load |2978521.343|2770128.548|1874755.408|
| NewOrder |23853.538|23066.199|13914.032|
| Payment |63212.838|60650.472|78449.967|
| OrderStatus |71685.344|78943.951|18015.424|
| Delivery |12044.869|12152.375|9067.966|
| StockLevel |10180.028|9357.029|2524.532|

Payment+4.22% but remains19.43%below Rocks. OrderStatus-9.20%, Delivery-0.88%,
StockLevel+8.80%, NewOrder+3.41%. Different successful histories and geometry
prevent attributing every change to preparation alone; not an across-phase win.
Delivery encountered another optional tier2-to3 fold:85,868,437,504work bytes,
87,402,446,848admitted,35.256seconds, without the earlier admission retry storm.
All16modifying callers progressed: NewOrder88,109–91,212attempts,
Payment234,251–242,668, Delivery43,638–46,646. Committed mean/p99upper(us):
NewOrder664.515/1933.311; Payment249.456/835.583; Delivery1327.162/3997.695.

Final totals1,431,233NewOrders/3,792,846Payments/947,891,193,684payment cents/
722,714Deliveries. Reopen29.880313s, finalclose0.556166s, peakRSS2,796,976KiB.
Cumulative reads1,268,014,579,712B/writes735,464,091,648B/canceled0; route memory
1,265,828,848B/1,035,772,391routes=9.776888bits/entry excluding fences; zero
stale/duplicate routes or reclamation errors. Final tiers[2,2,0,3,1]. Shared
pool allocated1,823,099,322,368B,peak1,870,261,125,120B/2,199,023,255,552B.

Focused Payment continuation on that database completed PASS08:58:12Z:
`/mnt/nvme1/axiom-relational-payment-after-parallel.20261007.2qrq9cci`,
main3616762/native3616788, unitaxiom-ycsb-eval-payment-after-parallel-2qrq9cci.service.
All source hashes match; before/after/reopen validation and restoration PASS.
4,619,245commits/33,398conflicts in60.000693s=76,986.527commits/s. This continued
a reopened database with changed Payment history/topology, so it is diagnostic,
not representative acceptance or a new matched performance result. Final totals
1,431,233NewOrders/8,412,091Payments/2,102,370,883,064cents/722,714Deliveries.
CPU/scheduler decode in progress, exact CLOCK_MONOTONIC Payment bounds and native
PID. Question remains key/publication bookkeeping versus shared record-read and
validation cost. Use this alongside the prior Payment AND Delivery profile;
implement measured causes, preserve all-phase and compaction-transition checks.
Parent modifying performance, graph and remaining M3–M8 are unfinished.

## Remaining shared validation and lock ownership costs, 2026-10-07 09:18 UTC

Payment profile2qrq9cci decode completed:30,504CPU samples,7,728,633scheduler
samples,zero lost records,52out-of-order event warnings. Summed caller off-CPU:
record reads589.879s,key access75.528s,batch write14.925s,snapshot1.950s,
validation0.239s,runnable/preempted0.063s. Customer pread580.904s,district8.016s.
Key-manager mutex waits:Release38.078s,Acquire37.032s; actual conflicting-key
condition wait0.296s. Publication mutex10.887s,exclusive preparation1.892s,
sequence fence1.266s,shard preparation0.846s. Thus the former global preparation
restriction is reduced; key-index bookkeeping and common read/validation work
remain. Continuation versus earlier fresh capture is not an isolated effect
estimate: different history, topology and completed operation count.

Caller CPU samples:reads14,882,validation3,631,key access3,096,batch1,824,
snapshot777,commit1,885,other3,466. Validation includes1,221clock_gettime samples,
816memtable probes; it repeatedly enters caller accounting, pins the same owners
and copies values that the conflict check does not need. Earlier same-run
Payment AND Delivery evidence established validation and record lookup as shared
costs; Delivery had1,931validation samples but only3.904caller-seconds of key
waits. Key bookkeeping is an additional modifying-path cost, not the explanation
for Delivery's earlier compaction storm. Read I/O remains the largest common wait.
Resource coverage is partial:the last46.024s of Payment,5.490process CPU cores,
65,828read IOPS,281.255MiB/sread,49.193MiB/swrite,0.141893msmean read completion,
weighted queue9.407. This does not establish disk saturation or a hard ceiling.

Candidate: validate the actual transaction key set in one engine operation,
using its existing exact-key/range ownership and retained snapshot. Pin active
and immutable owners once, hash each key once across shards, inspect immutable
latest sequences without copying values. Point deletes and Merge operands count
as writes; range coverage remains separate. Do not gate this owned-key check on
unrelated logical-publication epochs. Keep per-key read-traffic counters and
measure caller activity across the whole validation. A conservative disk bound
is checked before and after memory: recent publications retain the existing
routed lookup and leases; flush must raise that bound before removing its owner.
Transient descriptors scale only with this transaction and configured live sets.
No resource settings, routing representation, caches or retained histories change.

Gate1526x66wja6 PASS26core at09:13:29Z, including held unrelated publication/old
routing with independent owned-key validation, active/flushed point and range
conflicts, binary/empty keys, out-of-order sequences, reopen and prior recovery.

Second measured correction: copy/allocate exact lock map/list nodes before the
index mutex, transfer nodes under it, and detach nodes before freeing outside it.
Temporary-owner descriptor capacity derives from the actual unique key/range
requests. Persistent pessimistic owners retain growth and wait-cycle handling.
No hash stripes or resource capacity added. Conflict checks and ownership changes
remain atomic under the manager mutex; allocation/cleanup no longer serializes
unrelated keys. Directed allocator-pause tests require unrelated acquisition to
finish while allocation or destruction is stopped; fail each preparation
allocation in turn and require no escaped owner/partial locks. Gate1541xes45xc
currently runs combined core qualification. Next final scan/memory/workload gates
and fresh1B all-phase comparison, retained Rocks l52_2832, unchanged settings.
Read waits, Payment's gap, other-phase regression guardrails, graph and remaining
M3–M8 remain open; no performance acceptance for these unmeasured changes yet.

## Shared validation and lock-node candidate result, 2026-10-07 09:34 UTC

Packet `/mnt/nvme1/axiom-relational-validation.20261007.rdcsuel5` PASS09:33:20Z,
main3659129/native3659166 exited; raw permissions restored. All model/aggregate/
reopen checks PASS. Gate1541xes45xc PASS26core; gate153rdcsuel5 PASS14scan/memory,
both-engine fixtures/preflights and separate alternate-key-shard transaction
fixture. Production configuration unchanged;405files frozen. Retained Rocks
l52_2832 receipt/output unchanged; no new control. Derived phase-comparison.json
records every phase, latency, resource and maintenance event with input hashes.

| Phase | Candidate/s | Previous parallel/s | Rocks/s |
|---|---:|---:|---:|
| Load |3008647.331|2978521.343|1874755.408|
| NewOrder |26641.319|23853.538|13914.032|
| Payment |65176.573|63212.838|78449.967|
| OrderStatus |76442.839|71685.344|18015.424|
| Delivery |12365.805|12044.869|9067.966|
| StockLevel |10243.689|10180.028|2524.532|

All rates higher than preceding parallel run:load+1.01%,NewOrder+11.69%,Payment
+3.11%,OrderStatus+6.64%,Delivery+2.66%,StockLevel+0.63%. Payment remains16.92%
below Rocks. These are single fresh runs with different successful histories
and compaction geometry; not isolated estimates for either implementation change.
Do not equate small changes with demonstrated repeatable gains or parent completion.
Committed mean/p99upper(us):NewOrder593.799/1671.167,Payment241.709/802.815,
OrderStatus1255.552/2359.295,Delivery1292.673/4063.231,StockLevel9370.833/12058.623.
Delivery p99 rose1.64% versus3997.695us. Modifying callers all progressed:
NewOrder98,040–102,134attempts;Payment239,451–253,608;Delivery45,438–47,784.

Delivery optional tier2-to3 fold:85,540,143,104work bytes,87,161,905,152admitted,
34.2225s. Admission events0..1000(sampled every200), far below the earlier
162704-attempt storm but above the immediately preceding two runs. Existing
polling remains; no claim that all retries vanished. Payment foreground pages
1.024/attempt versus1.013, false probes0.047 versus0.035; zero stale probes.

Final totals1,598,491NewOrders/3,910,618Payments/977,335,381,974cents/741,982Deliveries.
Reopen30.260948s,finalclose0.551553s,peakRSS2,810,088KiB. Final cumulative reads
1,269,899,272,192B/writes735,555,899,392B/canceled0. Route memory1,271,026,080B
for1,038,826,178routes=9.788171bits/entry excluding fences; zero duplicate/stale
routes or reclamation errors, snapshots0. Finaltiers[1,3,0,3,1]. Shared raw pool
allocated2,005,674,229,760B,peak2,051,670,016,000B/2,199,023,255,552B. Only193.35GB
raw capacity remains; another fresh1B namespace needs authorized inactive-scratch
reclamation first. Preserve the original snapshot root and all run evidence.

Shared causes investigated across Payment AND Delivery:record-read I/O and
memory/version-check CPU. Measured validation overhead has been reduced with a
representative modifying-phase gain and deterministic ownership/flush checks.
Payment additionally had global lock-index bookkeeping; Delivery's severe
regression additionally had no-progress compaction wake feedback, now verified
through three comparable large folds. No invented single cause for all costs.
Payment's remaining gap and common read costs remain open. Next use a focused
same-configuration continuation capture on this completed DB to distinguish
remaining key-index contention from read-path cost after these changes. A large
benchmark alone cannot establish whether the former75.5caller-seconds of index
wait actually fell; measure that specific unresolved dependency before another
implementation. Do not treat continuation throughput as representative acceptance.
Graph and remaining M3–M8 follow; parent is not complete.

## 2026-10-07: grouped-validation attribution and next exact-key index candidate

Follow-up `/mnt/nvme1/axiom-relational-payment-after-validation.20261007.shumztb4`
completed PASS with model/reopen validation and raw ownership restored. This is
an instrumented continuation of `rdcsuel5`, not a fresh representative acceptance:
4,985,739 commits,35,354 conflicts,60.000270921s,83,095.275 commits/s.
CPU/scheduler decode covers the exact native PID and Payment interval, including
`HasWritesSinceLocked` in validation;29,620 CPU samples,8,124,731 scheduler events,
zero lost records,48 out-of-order warnings. Full59.031s resource coverage:
5.295 cores,66,685 read IOPS,281.116MiB/s reads,47.074MiB/s writes,
0.142080ms mean read service,9.537 weighted queue. Diagnostic throughput cannot
replace the fresh all-phase comparison, where Payment remains16.92%below Rocks.

| Caller attribution | Earlier2qrq | After grouped validation/staging |
|---|---:|---:|
| Validation CPU samples |3,631|1,215|
| Key-manager CPU samples |3,096|3,760|
| Record-read off-CPU seconds |589.879|595.479|
| Key-manager off-CPU seconds |75.528|79.781|
| Batch off-CPU seconds |14.925|14.928|
| Snapshot off-CPU seconds |1.950|2.475|

Validation sample reduction survives the~8%higher attempt count. Key-manager
waits remain near-flat per attempt and CPU cost rises. Rejected only lock-node
preparation/retirement staging as a contention fix; its frozen source/tests and
results remain in rdcsuel5. Restored pre-staging lock manager and its tests,
retaining grouped validation and prior qualified concurrency work.

The next candidate replaces the ordered active-key tree with an exact-key hash
index: borrowed allocation-free probes, owned full-byte identities, stable node
pointers across rehash, and range checks against currently owned keys. Hash
collisions never imply transactional conflicts. Storage/allocator/workers/cache/
routing/compaction settings are unchanged, with no persistent item-scaled index
or fixed resource capacity. It reduces tree comparisons/rebalancing inside the
shared bookkeeping mutex; it does not claim that mutex is eliminated. Qualified
by gate155vxc1ljbl(26core), gate156vz7aq23r(14batch/scan/memory, separate key-selected
transaction fixture, both-engine relational fixtures/reopens/preflights).
Full representative all-phase comparison still required; candidate not accepted.

Common-cost scope remains record reads, version visibility/validation, and
transaction bookkeeping. Delivery's compaction refusal wake storm was a distinct
confirmed regression, now fixed across three comparable large-fold runs. Payment
is the remaining below-Rocks phase in the latest full relational result. Preserve
all other phases, tails, memory and maintenance as acceptance guards; no single
phase or healthy continuation proves the parent task complete.

## 2026-10-07: exact-key index full representative comparison
Packet `/mnt/nvme1/axiom-relational-keyindex.20261007.vz7aq23r` completed PASS with all model, aggregate and reopen checks.
Unchanged production configuration, 999,561,142 records and retained Rocks
`l52_2832`; source/binary/harness frozen. Candidate contains grouped validation
and exact-key hash indexing, replacing the rejected lock-node staging subset.
Separate successful write histories and compaction geometry; single trials,
not isolated or repeated-trial effect estimates.
| Phase | Candidate/s | Previous validation/s | Change | Rocks/s | vs Rocks |
|---|---:|---:|---:|---:|---:|
| load | 3017580.042 | 3008647.331 | +0.30% | 1874755.408 | 1.610x |
| new-order | 26099.450 | 26641.319 | -2.03% | 13914.032 | 1.876x |
| payment | 67835.092 | 65176.573 | +4.08% | 78449.967 | 0.865x |
| order-status | 80807.695 | 76442.839 | +5.71% | 18015.424 | 4.485x |
| delivery | 12677.233 | 12365.805 | +2.52% | 9067.966 | 1.398x |
| stock-level | 10259.059 | 10243.689 | +0.15% | 2524.532 | 4.064x |

Payment remains13.53%below Rocks. The4.08%gain does not finish the task.
NewOrder regressed2.03%,OrderStatus+5.71%,Delivery+2.52%,StockLevel+0.15%;
this is not an all-phase win. Mean/p99-upper committed latency(us):
- new-order: 606.730/1769.471.
- payment: 232.311/753.663.
- order-status: 1187.727/2162.687.
- delivery: 1260.969/3997.695.
- stock-level: 9356.730/12845.055.

NewOrder p99+5.88% and StockLevel p99+6.52% versus previous; those tails remain
explicit guards, not hidden by the Payment result. Reopen30.635022s,finalclose
0.547963s,peakRSS2,816,740KiB. Final process reads1,292,398,276,608B,
writes736,188,272,640B,cancelled0. Routes1,274,949,680B/1,039,233,316entries=
9.814540bits/entry excluding fences; zero duplicate/stale routes,reclamation
errors,obsolete bytes and remaining snapshots. Final tiers[7,3,0,3,1]. Shared
pool allocated2,016,979,976,192B,peak2,064,011,755,520B/cap2,199,023,255,552B.
Delivery encountered another comparable tier2 optional fold:42,878,328,832B
SSTinput(~85.76GB read+write work),33.668569s producer time. Admission log events
0,200,400,600; old162,704-attempt wake storm absent. Totals1,565,986NewOrder,
4,070,117Payment/1,017,175,961,066cents,760,652Delivery all model-checked.

Before launch, safely reclaimed169,679,519,744B/2,563SSTs from completed
diagnostic child zm6fp3df only. Root and all other60,026catalog entries/extents/
validity bits identical; fixed geometry and raw permissions unchanged. All
source/logs/traces/results retained; retired DB explicitly marked non-reopenable.
Receipt `/mnt/nvme1/axiom-pool-retirement.20261007.gc3uliqi/receipt.json`.

Next discriminating check: focused Payment capture after exact-key indexing.
If key-manager wait remains material, remove its measured dependency; if it
falls, pursue the already observed shared read CPU/I/O cost. Existing joint
Payment/Delivery profile and all-phase representative guards remain the scope;
no fresh broad audit or new control. Parent graph/M3–M8 still pending.

## 2026-10-07: key-index attribution and common record dependency

Focused continuation `/mnt/nvme1/axiom-relational-payment-after-keyindex.20261007.5pankj30`
PASS10:17:56Z; all three validations/reopen passed, native/perf exited and raw
restored.5,334,029commits at88,899.932/s is diagnostic-only.30,592CPU samples,
8,330,392scheduler events,zero lost,45out-of-order warnings. Full59.031sresource
coverage:5.474cores,69,192readIOPS,293.204MiB/sreads,50.484MiB/swrites,
0.139620msmeanread,weightedqueue9.728. Shared costs remain, no device ceiling
inferred from this one workload.

Key-manager wait79.781->51.138caller-seconds and CPU3,760->3,291samples despite
more attempts: the exact-key hash index reduced this restriction. Release26.180s,
Acquire24.619s,actual conflicting-key CV~0.253s. Reads606.436s(596.831customer
pread,8.534district); batch23.364s(17.653publicationmutex,2.299exclusiveprep,
1.706shard,1.671sequence fence); snapshots2.851s; validation0.204s. CPU reads
16,114,validation1,229,key3,291,batch2,150,snapshot923,commit1,613,other4,061.

Next common read-path candidate removes an obsolete record-directory dependent
load. Existing profiles locate substantial cycles at Memtable::GetWithSeq's
slot/record loads; Delivery additionally pays RecordForId through ordered scans.
All records already occupy one generation-stable contiguous extent. Every caller
acquires a published slot/log boundary, an immutable ordered view built from it,
or owns the writer lock. Extent initialization precedes publication; reset and
reclamation require quiescence. Therefore direct base+ID addressing preserves
visibility without a separate block-directory acquire. Remove that directory
and its actual memory charge; keep published-slot/log fences,32-byte records,
configured slot geometry and hard memory bounds. No fixed resource capacity added.
New fixture pauses first private mmap, requires independent absent lookup, then
checks concurrent reads/log visibility across three allocation blocks and reset.
Gate1572r4t2ebf running. Not performance accepted; qualify then full all-phase1B
against keyindexvz7aq23r and retained Rocks, including tail and compaction guards.

## 2026-10-07: direct-record candidate rejected; shared lookup overlap next

`directrecordv9si_nko` completed PASS(all model/reopen/raw restoration), but fails
performance acceptance. Compared to retained keyindexvz7aq23r:

| Phase | Direct-record/s | Change |
|---|---:|---:|
| load | 2864481.195 | -5.07% |
| new-order | 27034.981 | +3.58% |
| payment | 66765.579 | -1.58% |
| order-status | 63007.858 | -22.03% |
| delivery | 14434.066 | +13.86% |
| stock-level | 8490.240 | -17.24% |

Reopen30.781802s,finalclose0.644108s,peakRSS2,992,468KiB. Final reads
1,268,808,531,968B,writes736,514,981,888B,cancelled0. Routing1,295,403,408B/
1,041,842,017entries=9.947024bits/entry excluding fences; zero duplicate/stale
routes,reclamation errors,obsolete bytes,snapshots. Poolallocated2,069,637,365,760B,
peak2,071,860,346,880B/cap2,199,023,255,552B. Finaltiers[7,2,0,3,1]. Alltotals
validated:1,622,122NewOrder,4,005,988Payment/1,001,223,271,494cents,866,070Delivery.

Observed common read-amplification contribution: OrderStatus21.109scanpages/
attempt vs13.106,21.081runs vs13.105; zero memtable tail work in both. Its
starttiers[14,6,5,2,1]vs[10,1,6,2,1]. Delivery14.193scanpagesvs14.856 and
falseprobes0.234vs1.690. The optional tier2 fold shifted into StockLevel, which
changedtiers[7,2,5,2,1]->[7,2,0,3,1]; prior StockLevel had no such transition.
This establishes different background geometry/work placement, not isolated
proof that removing one pointer load causes22%slower reads. It nevertheless
fails whole-workload acceptance; no selective Delivery/NewOrder win claim.

Restored ONLY four candidate files from preserved4yt6zv89 after verifying they
matched the frozen failed candidate. Prior grouped validation, exact-key index
and other qualified semantic work remain. Full candidate source/tests/logs are
preserved. No new profile or control to rescue this candidate.

Next measured shared read dependency: serial cache misses while probing all
writer-owned memtable shards. Frozen5pankj30 and shumztb4 CPU stacks locate
GetWithSeq at acquired slot and record loads; disassembly confirms the dependent
slot->directory->record chain. Issue slot prefetches across the configured
eligible shards, then acquire/prefetch their immutable records, then perform the
unchanged real probes. Exact owned-key validation uses the same hints. No new
arrays,queues,batch capacities,record layout/accounting changes or writer
placement changes. Generation pins enclose every hint. Sequence-bound pruning,
full-key comparisons,range tombstones and snapshot resolution remain authoritative.
New fixture exercises absent lookup/prefetch while first mmap is paused, then
concurrent publication across blocks and reset. Gate1597maqcx4z running; full
representative all-phase acceptance required. Parent shared costs/Payment gap,
graph and M3–M8 remain open.

## 2026-10-07: prefetch candidate rejected; shared release dependency next

Packet `/mnt/nvme1/axiom-relational-memprefetch.20261007.tgxehm2n` completed PASS
with model, aggregate, reopen and raw restoration checks. Same production
configuration and retained Rocks control. Source and evidence preserved.

| Phase | Prefetch/s | Change vs keyindex | Rocks/s |
|---|---:|---:|---:|
| load | 2889879.107 | -4.23% | 1874755.408 |
| new-order | 26567.716 | +1.79% | 13914.032 |
| payment | 68448.880 | +0.90% | 78449.967 |
| order-status | 77972.999 | -3.51% | 18015.424 |
| delivery | 12561.282 | -0.91% | 9067.966 |
| stock-level | 9947.418 | -3.04% | 2524.532 |

Payment remains 12.75% below Rocks. The small single-trial gain does not justify
slower load and both read-only phases. Different successful histories/geometry
are a comparability limit, not a reason to repeat a failed candidate indefinitely.
Restored only its three changed files from frozen keyindex after matching
current bytes to the failed packet. No extra profile or new control.
Reopen 30.688809s, final close 0.507720s, peak RSS 2,885,196 KiB. Final reads
1,271,461,462,016 B, writes 736,767,102,976 B, cancelled 0. Routing
1,272,106,144 B / 1,039,306,040 entries = 9.791966 bits/entry excluding fences.
Zero duplicate/stale routes, reclamation errors, obsolete bytes or snapshots.
Pool allocated 2,038,853,271,552 B, peak 2,086,080,086,016 B / 2 TiB capacity.
All totals validated: 1,594,092 NewOrder; 4,108,276 Payment / 1,026,714,444,094
cents; 753,699 Delivery. Final tiers [1,3,0,3,1].

Next measured restriction is shared transaction key bookkeeping: profile5pankj30
attributed 26.180 caller-seconds to Release mutex waits, 24.619 to Acquire,
but only 0.253 to actual conflicting-key waits. Every modifying phase uses
this path. Proposed temporary-owner release queues existing owner nodes for
retirement under the next bookkeeping acquisition, removing the second mutex
wait when no conflicting-key waiter exists. Actual waiters register before a
second retirement drain/conflict check; releasing callers that observe waiters
still take the mutex and notify, preventing a missed condition-variable wake.
No fixed queue capacity, background worker or item-scaled persistent state.
Exact key/range ownership persists through validation and publication; persistent
owners retain their lifecycle. Deterministic wake/lifetime/shutdown/allocation
checks precede a fresh all-phase 1B comparison and latency/memory/cleanup guards.
This addresses one common cost; shared record reads and scan/compaction work
remain explicit contributors. Parent graph and M3–M8 remain unfinished.

## 2026-10-07: queued release qualified for representative evaluation

Temporary owners now enqueue their existing owner nodes on release. The next
bookkeeping acquisition drains retired owners before examining conflicts. An
actual conflicting-key waiter registers before rechecking retired owners and
conflicts; a concurrent releaser which sees a registered waiter takes the mutex
and drains/notifies. Sequentially consistent retirement/registration operations
close the otherwise possible notification-before-wait race. Index destruction
remains under the manager mutex. Close retains nodes referenced by live tokens
until release; every new acquisition and stats/close drain completed owners.
State scales only with concurrent operations and their requested keys/ranges.
No resource constant, worker, persistent key index or configuration change.

Deterministic header-only tests hold the bookkeeping mutex while concurrent
releases finish, and hold both pre-registration and pre-sleep boundaries while
a conflicting range owner releases. Also cover duplicate tokens, forced index
rehash, final drain, release after Close, allocation failures and existing
deadlock/timeouts. Test hooks are absent from production builds. Core gate
161tpgmw06a PASS28; final162xw23p4zb PASS14scan/memory/batch plus key-selected
transaction fixture and both-engine relational models/reopens/preflights.
Standalone ASan+UBSan and TSan both PASS in
`/mnt/nvme1/axiom-queued-release-sanitizers.20261007.9s1f3x7g`. These establish
correctness/dependency behavior, not a throughput gain. All-phase 1B acceptance
against keyindex and retained Rocks remains pending.

## 2026-10-07: queued release rejected; shared routing kernel next

`queuedreleasexw23p4zb` completed PASS, including final model/reopen/raw restore.
Same production configuration and retained Rocks. Rejected: removing the
Release-side mutex wait merely transfers destruction into acquisition's shared
critical section; the all-phase result does not support a system gain. This
experiment does not prove that the global bookkeeping mutex is necessary.
Three candidate files restored from y1k9iic1 after frozen-source identity checks.
Source/tests/sanitizer receipts/full results remain preserved. No new profile
or control to rescue the failed candidate.

| Phase | Candidate/s | vs keyindex | Mean / p99 upper (us) |
|---|---:|---:|---:|
| load | 2846541.535 | -5.67% | n/a |
| new-order | 26572.747 | +1.81% | 595.663 / 1703.935 |
| payment | 64204.936 | -5.35% | 245.374 / 851.967 |
| order-status | 62773.065 | -22.32% | 1529.011 / 3080.191 |
| delivery | 14128.340 | +11.45% | 1131.350 / 3211.263 |
| stock-level | 7980.851 | -22.21% | 12027.659 / 22544.383 |

Payment remains18.16%below Rocks. OrderStatus21.0327scanpages/attempt vs13.1064,
starttiers[15,5,5,2,1]vs[10,1,6,2,1], with zero memtable tail records in both.
StockLevel again carried the optional tier2 fold: [5,2,5,2,1]->[5,2,0,3,1],
whereas keyindex's fold occurred in Delivery. These are observed shared costs
from geometry/compaction placement; separate histories prevent an isolated
causal claim that queued release itself slows read-only code by22%.
Reopen31.195368s, finalclose0.518470s, peakRSS2,964,248KiB. Finalreads
1,256,645,353,472B,writes735,822,041,088B,cancelled0. Routing1,291,616,080B/
1,040,937,175entries=9.926563bits/entry excluding fences; zero duplicate/stale
routes,reclamation errors,obsolete bytes,snapshots. Poolallocated
2,088,416,313,344B,peak2,090,642,440,192B/cap2TiB. Totals1,594,447NewOrder,
3,852,327Payment/962,778,736,698cents,847,742Delivery all validated.

Next shared CPU restriction: packed routing run lookup. Existing Payment
5pankj30 and joint Delivery zm6fp3df profiles attribute about7.6%/8.4%CPU self
to GetByHashInLayout. Retained per-IP samples and exact-binary disassembly
identify its byte-assembly loop(+0x545,497caller samples) and per-word mask
division/load(+0x568/+0x56d,268samples). The routine then recounts earlier
continuation bits before finding the target run. Replace these with bounded
word loads and a single rank/select pass over the same packed bytes and existing
mask vector. No new allocation, representation, memory budget, FPR, configuration,
locking, RCU, migration or route-publication changes. The enclosing chunk lock
and allocator pin continue to cover the entire lookup. Independent scalar
model across widths/partial words/run lengths plus protected-tail pages and
routing integration fixtures precede another full all-phase comparison.
Parent shared bottlenecks/Payment gap, graph and M3–M8 remain open.

## 2026-10-07: packed routing selection qualified and launched

The candidate replaces only GetByHashInLayout's run-location kernel with
FindPackedRouteRunStart. The enclosing RCU/old-or-staging chunk lock and entry
pin, bitmap rank, exact fingerprint matching, candidate order and final atomic
visibility filter remain. Each packed word is read once using the established
bounded loader; mask iteration wraps without division; selection occurs only
in the final word. No allocations, new capacity, representation/FPR/budget or
configuration changes. The scalar model covers every width1..81, varied run
lengths, all ranks/underruns, nonzero tail padding, and protected read-only tails.

Gate163nw8jhsn3 PASS49core+routing; ASan+UBSan7obh_0qqPASS; final1641k41tuiw
PASS14batch/scan/memory plus separate key-selected transaction fixture and
both-engine relational models/reopens/productionpreflights. Only three engine/
test files differ from frozen keyindex; queued release is fully reverted.
Fresh1B packet `/mnt/nvme1/axiom-relational-routesel.20261007.1k41tuiw` launched
11:39:40Z with retained Rocks l52_2832. All-phase acceptance remains pending.
Before launch, scoped retirement fjnnkojm reclaimed only rejected queuedrelease
child's2812SSTs/170700832768B; all71691othercatalog nodes/extents/validity bits
identical. Evidence preserved, old child marked non-reopenable.

## 2026-10-07: routing candidate rejected; common scan dependency remains

`routesel1k41tuiw` passed all model/reopen checks and raw restoration, but did
not pass whole-workload performance acceptance. Three changed files restored
from7sx38aus after frozen-source verification. All engine/test/harness bytes
now match qualified keyindexvz7aq23r. Evidence remains preserved; no new
profile/control/repeat to rescue this candidate.

| Phase | Candidate/s | vs keyindex | Mean / p99 upper (us) |
|---|---:|---:|---:|
| load | 3109097.676 | +3.03% | n/a |
| new-order | 27055.462 | +3.66% | 584.693 / 1835.007 |
| payment | 66613.052 | -1.80% | 236.560 / 753.663 |
| order-status | 84996.966 | +5.18% | 1129.151 / 2064.383 |
| delivery | 12571.143 | -0.84% | 1271.626 / 3866.623 |
| stock-level | 7348.820 | -28.37% | 13062.193 / 17301.503 |

Payment15.09%below Rocks; faster load/NewOrder/OrderStatus do not justify
StockLevel's28.37%loss. Reopen30.999732s,finalclose0.582648s,peakRSS2,852,336KiB.
Finalreads1,267,077,021,696B,writes731,814,834,176B,cancelled0. Routing
1,282,644,176B/1,041,011,632entries=9.856906bits/entry excluding fences; zero
duplicate/stale routes,reclamation errors,obsolete bytes,snapshots. Poolallocated
2,058,193,207,296B,peak2,104,883,150,848B/cap2TiB. Finaltiers[6,5,0,3,1].
Totals1,623,342NewOrder;3,996,797Payment/998,893,229,653cents;754,291Delivery
validated.

Cross-phase observation (candidate vs keyindex): OrderStatus scanpages14.1423
vs13.1064/waves1.0098vs1.0013 per attempt. Delivery scanpages17.3285vs14.8558/
waves2.3686vs1.3678. StockLevel scanpages138.1073vs127.7380/waves19.8756vs8.7421
per attempt, with five Scan calls in both. Its physical reads89,464.94B/attempt
vs91,255.98B/attempt and only28,672Bprocesswrites; no ongoing fold in its steady
interval. Thus extra disk bytes or concurrent compaction cannot explain the
full StockLevel loss. More successive scan waves are an observed shared
Delivery/StockLevel dependency; attribution to their exact planning trigger
remains open. Distinct histories/geometries limit isolated causal inference.

No candidate accepted from a selective phase win. The prior confirmed fixes
remain (validation/pruning, exact-key index, batch preparation, compaction
refusal notifications). Common remaining costs: synchronous record reads;
key-manager bookkeeping for modifying operations; scan run fan-out and wave
dependencies. The pending first graph1B pair will extend equivalent-functionality
coverage to point Gets, adjacency10/100 and traversal10/100 on the restored
qualified engine. This first pair is already authorized by M8; it does not
close the Payment gap or the scan-wave issue. Prepared gate165 will requalify
current binaries/models/preflights before freezing/launching. Parent M3–M8
functional and operational acceptance remains unfinished.

Scan-wave interpretation: ReadScanPages increments scan_stat_waves_ even when
all groups are served from cache. Thus the measured rise establishes additional
setup/processing rounds, not an equal number of physical I/O waits. Its
pages_for estimate uses each run's share of total database pages, while recent
OrderLine windows can be concentrated in small young runs. This is a candidate
explanation for serialized underfetch, not yet an attributed cause. Preserve
configured slabs/pages/cache and measure before changing the estimator. The
first graph pair remains next, with common scan/point paths exercised together.

## 2026-10-07: graph evidence extends the common scan investigation

First graph arm tefj7 passed all six measured phases, loaded/reopened checks,
and raw restoration. RocksDB is still running; no pair result or engine change
is claimed. Current engine is the qualified keyindex implementation.

The earlier snapshot results remain part of the below-Rocks ledger: historical
forward scans were 2.08–2.24x slower, reverse 2.21–3.88x slower. Payment remains
13.53% below its retained relational control. Graph outcomes are pending. These
are different histories and binaries, not one interchangeable baseline.

Graph scan counters establish the iterator dependency on the current engine:
adjacency10 uses exactly two ScanOnce calls/request; adjacency100 uses three.
Settled adjacency100 and traversal100 each use 36.32 scan pages and 4.88 rounds
per request over four runs, with no background writes. Adjacency100 reads about
3.9 GiB/s from the raw device. Earlier ten-edge phases overlap optional folds,
so their rates also include changing fan-out and compaction I/O. Waves include
cache hits. This supports removing repeated iterator setup/unused results;
it does not identify every round as a physical wait or explain Payment's gap.

Candidate design, not yet implemented: derive a reused iterator's next seek
lookahead from its preceding monotonic walk length, capped by its existing
slab/entry budget. Seek-only users retain one-record demand; arbitrary longer
walks continue through the existing bounded refill path. No added batch/resource
constant, configured budget, persistent item-scaled state, or longer run lease.
Preserve snapshot/prefix/bounds and direction changes. If speculative work fails
after a verified result prefix, retain that prefix and defer the error until
advancing beyond it; a fresh seek clears the deferred error. Failure while
establishing the first result remains immediate. Test model equivalence, exact
scan-call reduction for repeated short walks, direction reversals, varying
lengths/record sizes, and corruption inside/outside requested prefixes before
representative comparison. Engine/harness remain frozen until both graph arms
and post-calibration finish. This targets the shared iterator cost; synchronous
point reads, modifying-key bookkeeping and relational refill variability remain
separate measured contributors, not silently closed by this candidate.

## 2026-10-07: common scan candidate qualified; capacity-invalid run replaced

The iterator-demand design above is implemented. Gate166y5ir5lm1 passes29 core
checks; gate167fmtnqvvg passes both-engine graph/relational models, adapters,
clean reopens and exact production preflights. Work-count, changed walk length,
direction, memory/disk, retained snapshot and deferred corruption checks pass.
No resource setting or new fixed lookahead capacity was introduced.

The first candidate5b9e88ad is invalid for acceptance: all six graph phases
finished, but an optional bottom fold exhausted the shared raw pool and Close
remained in ENOSPC retry. Its309345648640B starting headroom was insufficient.
Exact tracked stop12:47:32Z terminated only this experiment; STOPPED12:47:33Z,
raw ownership/mode restored. All source, logs and partial results are preserved;
none is used as a completed performance win. The ENOSPC shutdown failure remains
an M7 error/shutdown issue, not silently resolved by space reclamation.

Replacement0mchdqte started12:56:51Z with the same qualified engine and workload,
616100265984B raw free and a481130708992B measured-headroom admission check.
Scoped retirement receipts1kh0b5zi,3m1yzism,6v278j0d preserve all unrelated catalog
nodes/extents/validity and the original snapshot root. Rocks tefj7 is reused;
no new control. Current exact identities and next actions are in ACTIVE.md.

The common-cause ledger covers every below-Rocks phase: Payment; historical
snapshot forward/reverse v0/v1; graph adjacency10/100. It also keeps NewOrder,
OrderStatus, Delivery, StockLevel, point Gets and graph traversals as guards.
The evidence supports overlapping causes, not a universal diagnosis:

| Shared cost | Evidence and affected phases | Remaining discriminating work |
|---|---|---|
| Iterator restart and unused output | Two ScanOnce calls for graph10; three for graph100; same iterator used by snapshot forward/reverse | Finish graph candidate; then representative snapshot and relational guards |
| Run fan-out and sequential refill planning | StockLevel rounds19.88 vs8.74 despite lower physical bytes; Delivery rounds also rise; planner uses global page share | Attribute local concentration/physical waits before changing the estimator |
| Compaction placement and geometry | Graph10 overlaps optional folds; relational candidates shift folds across Delivery/StockLevel | Compare complete phase work/resources and cleanup; do not isolate causality from separate histories |
| Synchronous point reads | Payment after-keyindex606.44 caller off-CPU seconds in reads over60.07s,596.83 in customer pread; Delivery profile also read dominated; graph traversal performs property Gets | Preserve read correctness/configuration; avoid another CPU-only microcandidate without reducing the measured dependency |
| Exact-key bookkeeping | Payment51.14 off-CPU seconds and3291 CPU samples; actual conflict CV only0.253s | Queued release failed and is reverted; global mutex necessity remains unproved |

Payment uses16 modifying callers; the read-only phases use96, as specified by
the common driver. Summed off-CPU time is not wall time. Diagnostic continuation
rates are not fresh-load acceptance rates. Scan waves include cache-served rounds.
Old snapshot source differs from the current relational/graph source. These
limits must accompany cross-workload interpretation. Parent work remains open.


UPDATE 2026-10-07T13:55Z: snapshot iterator-demand _ikzbq95 STOPPED at13:39:03Z after latest deleted-range forward scans collapsed to about1-3 requests/s. This is a failed full-workload acceptance attempt; historical scan gains are provisional. Exact agent stop request binds unit axiom-ycsb-eval-snapshot-iteratordemand-ikzbq95.service/main3897597/native3897649/startticks178972380. Guard returned0, native/main exited, tracked EXITED, comparison STOPPED, raw permissions restored. Resource sampler89897 reaped. No live benchmark or pending stop against any replacement. Payload and all evidence retained.

Bounded reproduction added to RangeSeekWork: retain old snapshot, compact range marker together with4096older point records, then seek both directions. Unfixed decoded112pages and failed existing32-page bound. New point-only sequence maximum per run passes this reproduction and the complete snapshot model test (build/test session21376 exit0, /tmp/axiom-range-point-bound-{build,test}.log). Root cause: range marker contributes to record_max_seq, so after compaction a marker cannot prove it is strictly newer than every point using that combined envelope. New point_max_seq tracks actual point emissions through flush, compaction, fragments, trimming and ingestion; metadata v7 persists it. Older metadata conservatively falls back to full envelope. Strict marker>point rule is preserved; no resource/configuration change. Serialization, reopened/equal/newer-point tests and broader targeted qualification remain pending.

Diagnostic packet _ikzbq95/deleted-range-diagnostic retains12second CPU profile (644samples,0lost) and scope. It supports repeated Seek/ScanOnce/page decoding, not a claim that mutex waits are the primary cause. Partial historical forward v0/v1=166089/189139 requests/s and reverse=97943/149977, all above retained Rocks; latest point reads stable. No full snapshot win accepted while deleted-range phase fails. Graph0mchdqte remains complete PASS; snapshot and representative relational guard remain required. Reuse existing Rocks controls; do not rerun them. Original snapshot root remains untouched. Next finish focused correctness/metadata qualification, provide safe raw headroom, freeze and rerun full snapshot once, then relational guard. Common-cause ledger still includes point I/O (Payment/Delivery/graph properties), scan restart/refill work and compaction geometry; remaining M7/M8 and ENOSPC shutdown are open. Prior entries below are historical.



Additional cross-phase attribution from retained fresh-load keyindex evidence: Payment committed4,070,117 transactions, with4,186,503 charged point-page reads (17,147,916,288B), while process reads increased31,452,020,736B across its measured boundary. Thus point reads account for4,213B/commit and other process I/O for3,514B/commit; the residual is not automatically all compaction. Runs changed[13,6,5,2,1] to[9,1,6,2,1] during the phase, establishing concurrent maintenance. The later continuation profile isolates point-read waiting but has a different history and rate; do not transfer its wall-time percentages to the fresh-load comparison. Compaction placement/interference remains a shared hypothesis across Payment and early graph scans, alongside directly measured scan setup/refill costs. Use the pending representative relational guard to compare complete phase I/O and geometry, not just its headline Payment rate.


UPDATE 2026-10-07T14:57Z: NO LIVE BENCHMARK. Relational scanproof2osq_fdr completed PASS14:45:08Z, raw restorationPASS; sampler1610 reaped. All model checks/reopen pass, but combined performance is PROVISIONAL: load2696014.905/s(-10.66%keyindex), NewOrder25456.335(-2.46%),Payment62967.854(-7.18%),OrderStatus68279.594(-15.50%),Delivery12100.372(-4.55%),StockLevel9408.099(-8.29%). /Rocks respectively1.438,1.830,.803,3.790,1.334,3.727. Close.739675s,reopen31.567971s,finalclose.573793s,HWM2879816KiB. relational-analysis.json and report appended; source/control/output retained. Source differences from keyindex are exactly nine engine files (iterator + point-bound work); settings/build flags identical except namespace. Do not infer absence of regression from unchanged point-call code.

Shared measurements: OrderStatus fanout18.067vs13.105; one ScanOnce both. Delivery fanout16.170vs14.628, rounds1.366vs1.368. StockLevel7vs14settled runs,5ScanOnce both,35vs70consultations,94.974vs127.738pages,44.673vs81.051decoded, but9.239vs8.742rounds. Rounds include cache work, not equal physical I/O waits. Payment false probes125114vs231645; increased false probes do not explain its slower rate. Load read/write volume961.43/665.74GB versus963.09/666.57GB nearly identical, slower elapsed unexplained. Sampler misses early load; its CPU total is not whole-phase. Existing point-read/key-lock/maintenance evidence remains relevant; no new profiler/control run launched.

Next implementation active: local forward scan contribution estimate. Before source backup /mnt/nvme1/axiom-local-scan-before.20261007.w9m9j082 (source plus newly added regression test/CMake); /tmp/axiom-local-scan-before-path. Focused two-real-run test has4096older records and512in a small young range; requesting200 fromyoung needs5rounds/8pages with unchanged planner (FAILexisting4round upper guard),3rounds/9pages afterfix(PASS), with model checks across changing starts/lengths. Evidence /tmp/axiom-scan-concentrated-{before,after}-test.log. A test config field typo was corrected before the meaningful baseline run; v2build log retains that trail. Runtime source adds one returned_records counter per RunCursor; initial-wave global estimate preserved, subsequent forward page grouping/prefetch uses observed returned fraction. Existing page slabs/file/readable bounds remain caps; reverse uses prior estimate. No new resource knob/constant or production config change. Merge chains can conservatively under-credit contributions; this sizing heuristic never alters visibility.

Core gate172667yaas5 RUNNING under global flock, session57271. Scripts /tmp/axiom-semantic-gate172.py (42targetedchecks), gate173 (both-engine graph/relational models/preflights), gate174 (snapshot/namespace cases) prepared. No measured run active. Next pollgate172, resolve only actual failures, qualify benchmark binaries and test representative effect without new Rocks controls. The bounded round reduction is not a performance acceptance. Snapshotpointbound btcza323 remains fullPASS with six scan improvements; graph0mchdqte proof positive, but relational guards prevent declaring combined performance accepted. Parent ALL-sub-Rocks/common-cause objective, Payment/graphadj10 gaps, load regression, M7shutdown and remainingM7/M8 still open. Prior entries below are historical.
