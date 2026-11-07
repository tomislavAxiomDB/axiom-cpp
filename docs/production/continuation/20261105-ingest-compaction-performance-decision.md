# Import and compaction performance

The user authorized performance improvement across scales on 2026-11-05,
preserving TRLMap behavior and memory efficiency. The parent objective is a
verified improvement to the import/flush dependency, not completion of one
experiment. All validated engine and benchmark settings remain fixed.

The saved 100M pair identifies final Flush waiting for L0 slots occupied by
the imported generation. Its 13.90-second compaction has about 5.88 seconds
without route consumers, followed by a mostly serial route drain: summed
read 2.36 seconds, sort 3.37 seconds, insert 1.42 seconds. The historical
baseline leaves the equivalent maintenance unfinished until reopen, so its
26.21-second import+flush is not an equal-work performance baseline. Evidence:
`/mnt/nvme1/axiom-production-continuation-20261104/ingest-flush-investigation-v1`.

Producer-buffer retention was rejected: FinalizeBottomEpochRouteCohort joins
the direct writes, destroys their buffers, and returns their credits before
consumer admission. Consumer serialization follows the complete-domain memory
footprint. The existing opt-in parallelism environment is not being changed.

Candidate 1 removes redundant radix work inside the existing route sorter.
The 100M transfer has 128 hash domains, so seven high bits are already known.
The sorter only skips whole bytes and therefore partitions the entire domain
on one unknown bit before its normal eight-bit passes. Start at the first
eight unknown bits instead; finish any remaining low bits without shift
underflow. No new buffer, worker, capacity, route representation, or memory
allowance is introduced. Preserve each exact hash/provenance pair, numeric
order, duplicate multiplicity, and the existing unspecified ordering of ties.
Persistence, publication, retirement, re-witnessing, and recovery are untouched.

Next discriminating check: compare the identical current and candidate kernels
at the observed domain size/prefix, plus byte-aligned and other partial-prefix
cases. A lack of useful work/time reduction rejects this candidate and selects
the read-to-route serial dependency next. A passing kernel check is not an
end-to-end speedup claim.

Acceptance requires the complete prefix/provenance correctness fixture,
sanitizers, affected relocation/recovery tests, and representative equal-work
end-to-end measurements at 100M and a larger scale with common completion and
cleanup endpoints. Record throughput, phase times, RSS, routing memory, and
maintenance completed; reject gains moved into later cleanup. The existing
directory benchmark needs 150GB free, while its artifact volume currently has
11GB. Recover space through verified retention of completed artifacts before
launch; do not lower the guard or change storage. Raw A/E lifecycles, when
required, still require full device resets with evidence kept elsewhere.

Candidate 1 rejected: Release and ASan/UBSan passed 38,122 cases each, but the
same-binary kernel comparison improved prefix 7 and regressed prefix 11 by
about 12%. Both modified source files were restored byte-for-byte; the isolated
candidate and receipts remain in `ingest-compaction-performance-v1` under the
artifact root. No representative run was spent on this candidate.

Candidate 2 targets blocking scratch reads. Independent extent reads can run on
the existing route executor, with their output regions disjoint and every read
joined before sorting or route mutation. Derive the number of read lanes from
existing workers, record/block sizes, and available reservation; do not change
settings or enlarge the transfer's already-observed peak memory reservation.
Reserve every additional buffer/task before dispatch and release buffers before
credits on success and failure. A held-read fixture must show a second actual
read reaches execution while publication waits for the first; include partial
reads, corruption/error/drain, exact hash/mask pairing, and recovery gates.

Candidate 2 is implemented and qualified in source-read-v2: Release and
ASan/UBSan each passed nine affected gates, including held actual read progress,
error/join, extent/provenance, memory bounds, ingest, retirement, and recovery.
A deliberately serialized negative control fails the independent-read assertion.

The first small fixed-work fixture failed in the unchanged control because
public manual CompactRange rejects an underfilled non-bottom cohort. The common
measurement endpoint is now natural compaction quiescence, after joined writers
and completed Flush; no forced geometry or deferred work is treated as a win.
The read-only property and corrected harness are qualified separately in
source-common-v1 and linked identically into both arms. Representative equal-work
100M and 1B measurements remain required; no speedup is claimed.

The complete100M v4 pair passed models/reopens/cleanup. Fixed import/write/maintenance
44.8171->41.8030s (-6.73%), but full verified lifecycle426.749->434.093s (+1.72%).
RSS1774320->1760572KiB (-0.77%). Imported100M read2.62218->0.485564s; both observed
10074112B transfer peak under12500000B cap, same route/scratch/map-debt counts.
The candidate reached23 simultaneous issued reads. Longer load/export/verification
and more reopened scan device calls offset its local gain. No overall performance
acceptance; larger1B matched check remains required. Preserve this mixed result.

The subsequent raw-device correction supersedes the earlier directory benchmark
plan: all representative database lifecycles, including the import bundle, use
raw nvme2. The completed 1B pair has identical 500M foreground writes, natural
maintenance, complete destination models before and after an actual raw-pool
reopen, and full physical resets before and after each arm. Import through
maintenance changed 1144.549 to 1153.243 seconds (+0.76%); the complete native
lifecycle changed 5288.218 to 5251.686 seconds (-0.69%); peak RSS increased 0.33%.
These mixed small differences do not establish an overall improvement. Evidence
is in `ingest-compaction-performance-v1/assessment-raw-1b-v2.json`.

Candidate 3 removes serial copying of independent import files. During a saved
360-second interval after the fixed foreground writes finished, the previous
candidate averaged about185MiB/s read and write with at most one sampled request
in flight. The copy implementation alternated64KiB reads, checksum updates and
writes for one file at a time. Independent files do not require that serial edge.
The replacement uses the existing validation concurrency bound, finishes and
joins every copy before metadata loading or validation, and retains every byte,
checksum, fsync and publication check. Copy and validation workspaces do not
overlap. No allocator, worker setting, memory budget or TRLMap representation
changes are included.

Frozen source-copy-v2 passed seven focused tests each in Release, ASan/UBSan and
TSan. The same overlap fixture rejects the unchanged serial implementation.
The failed metadata-first candidate and the initial TSan invocation that omitted
the established fork option remain recorded; corrected ordering and the existing
TSan environment passed. These are focused gates, not a new full native suite.
The requested 1B E then A checks precede import measurement. After they finish,
run the raw8M correctness/reopen fixture, then the1B copy candidate against the
completed, unchanged measure-raw-1b-v2 candidate as an explicitly sealed
historical control. Keep the performance objective open until representative
improvement and unchanged correctness/resource contracts are established.

2026-11-06: Copy-v2 failed foreground latency acceptance. Its 1B import took
478.741 s versus 1105.83 s and fixed import/write/maintenance work took 796.412 s
versus 1153.243 s, but a 1000-write batch stalled for 380.955 s versus 50.528 ms.
The active run is completing full model/reopen/reset checks; correctness and
final RSS are not yet established. The saved partial report and stall observation
retain this rejection. Faster copying reached the reserved import generation
while foreground writes remained, exposing prolonged routing preparation and
generation-retirement backpressure. Exact per-function elapsed cost is not yet
instrumented. The separate long ordered-scan I/O limitation remains open.

The next bounded change groups full-width import hashes by leading hash bits
using temporary database storage and the existing import workspace allowance.
This addresses repeated reconstruction of the same routing chunks across nearly
one thousand arrival-order batches. Prepare the first partition pass before
reserving the L0 generation; recursively subdivide only oversized partitions.
Consume bounded leaves through the existing TRLMap insertion implementation.
Preserve distinct-cardinality and duplication observations in original witness
order in a separate bounded pass, with no double observation on insertion.
Keep single-sequence visibility, snapshot and TTL rules, crash authority,
generation isolation, exact route multiplicity, configured workers and memory
bounds. Small imports retain the existing direct path. Do not claim this removes
all generation pressure: representative writer latency must verify the result.

The user suggested ordinary batched insertion. Reusing the existing insertion
kernel is appropriate; simply replaying public Write batches would change the
atomic import and TTL contracts and rewrite already-native SST payloads. No
such semantic change is authorized. Private whole-map construction was also
considered, but its geometry adoption and observer/accounting changes are more
invasive than the bounded grouping correction and are not implemented.

Source preparation may proceed in the live worktree: the active plan has no
live-worktree inputs, and every executed source/binary/tool remains frozen.
Native builds, tests and additional database work remain deferred until the
active lifecycle releases the benchmark lock. Qualify route conservation,
skew/duplicates, corruption/error cleanup, memory bounds, atomic snapshots,
recovery and independent write progress, then preserve the requested 1B A/E
priority before the next raw import measurement. Reuse the sealed valid control;
reject any throughput improvement that retains unacceptable foreground stalls.


2026-11-06T07:17:23.295699+00:00: Grouped raw1B v2 has a confirmed157.695070027s completed1000-write batch (valid control50.527731ms); all500M writes completed, import317.141386176s. Candidate FAILS foreground-latency acceptance despite aggregate improvement. Partial evidence assessment-group-raw-1b-v2-partial-v1.json; full1.5B model/reopen/secondmodel still ACTIVE, not yet a correctness PASS. Same unit axiom-ycsb-eval-relational-ingest-group-raw-1b-v2-20261106.service, MainPID1398416/ticks435779943, invocationf531529dbba94d4c847b48a28080ec45, native1398479/ticks435782240, watcher48653. No stop request applies. Prior v1 unexplained SIGABRT remains unresolved.

Next implementation: fixed modulo L0 allocation ties next writer generation to imported level1 even when other ranges have retired; logs show flush-ID waits until imported bucket15 is promoted/retired. Keep preferred modulo assignment but allow another ENTIRELY free configured physical range, preserving one logical generation per physical level, current four levels/eight IDs per level, logical sequence/slot chronology, whole-level retirement and TRLMap representation/observers. Route callers must use actual allocated/claimed bucket range; .l0gen already persists logical identity separately. Recovery must reject both mixed ages in one physical range and split generations across ranges. Add allocator/recovery cases plus public held-import multi-wrap progress, rollback and reopen models.

Measurement-plan input seals were checked: ZERO live-worktree inputs. This supersedes the earlier blanket no-edits note ONLY for light live-source/test/document preparation; executing source-group-v1, binaries, plan, runner and reports remain frozen. No builds/tests/archives or other heavy work until benchmark lock is free. Monitor40-50s, finish full lifecycle and final raw reset, then final comparison/assessment; qualify next source and perform1B E/A before further import benchmarks. Parent write stalls, slow scans, abort incident, production/evaluation OPEN.
