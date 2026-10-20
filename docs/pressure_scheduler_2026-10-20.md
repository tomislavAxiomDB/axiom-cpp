ACTIVE UPDATE 2026-10-20: v12 COMPLETED and USER ACCEPTED FOR COMMIT.
The user explicitly requested committing the current validated candidate after
full results, including memory/tail costs, were reported. No new engine changes,
benchmark launches or geometry redesign are part of that request.

TX finished normally 15:35:50Z, exit0, loaded/updated/reopened models PASS.
Full 600+1800s completed; measurement131,979,624 commits /1800.005234231s =
73,321.8001/s (+1.3323% vs same-image v10); warmup+measurement73,818.9429/s
(+0.3797%). KV156,532/s versus135,181 (+15.7944% observed), zero errors,
10,000-key reopen PASS. KV rolling mode is OFF: no causal fusion speedup claim.
Peak TX RSS5,665,712KiB (+4.31%); routing9.51544 bits/entry excluding fences
versus8.70875; p99.9 worsened7.02%. Close0.9894s/reopen73.8391s, both faster.
All248 release +42 pressure integration +140 ASan/UBSan gates passed, plus
focused macro-off/sanitizer checks and7 stop-guard tests. No allowlists.

The skipped resident was fused and retired in one job. Local admitted-payload
saving280.787GB became86.354GB over all completed merges after later topology
changes. Do not claim the local saving is the whole-run saving. The last slow
window is retained: mixed2320-2360s20,544/s,12.35 CPU cores,~2.97GiB/s device
traffic; no proven hard device ceiling or unavoidable tradeoff. Broad scheduler
objective remains open; user accepted this candidate as the committed baseline.

No benchmark remains active. Prior exact TX unit
axiom-ycsb-eval-relational-pressure-service-v12.service, main3956533/native3956579
(ticks291842810, native start14:53:46Z) is inactive. Coordinator3785221/exec14828
completed and was reaped0. No stop was issued; raw permissions restored.
Verified archive relational-v12-completed.tar.gz:7,705,886B,66 files,
SHAc7c6a482cd2e4cdb0446d1319b2e37a8a0ced069deaad945377e4cfd2faa4683.
Raw catalog6cbfcb2fac486450d058a6855c2e5a93fe881eb6e4e24af2bdc740519e32c51e.
Original whole-pool backup and all qualified/baseline evidence remain intact.

Reviewable record, exact profiles, gate/build commands, source hashes, actual
benchmark tooling and archive receipts are in
bench/checkpoints/20261020-pressure-service/. All22 changed engine/build/test/
guard files were checked byte-for-byte against the qualified source-v12.
The notification experiment remains deferred. This is a local commit request;
no push or further run was requested.

ACTIVE UPDATE 2026-10-20T15:19Z: User explicitly requested continued monitoring
and normal completion even through slow windows (15:09Z steering). No stop
permission exists. Same v12 TX service/main/native identity remains active:
axiom-ycsb-eval-relational-pressure-service-v12.service, main3956533,
native3956579 / ticks291842810, native start14:53:46Z. Coordinator3785221,
exec14828 still waits for full normal completion, models, summary and archive.
At mixed1518.858s (measurement918.858s):67,455,099 measured commits,73,411.91/s;
recent40s85,470/s. Equivalent v10 measurement73,603/s. No final verdict yet.

A later REQUIRED bottom merge did occur after a new L3 cohort arrived: output65
merged56+57, input-work245,252,628,480 bytes, admitted477,768,122,368 bytes,
117.367s. This caused a recent ~30k/s window; throughput recovered normally.
The original targeted fusion still eliminated its intermediate sibling and
retired resident57. Do not generalize the earlier local280.8GB reduction into a
whole-run I/O reduction without accounting for later geometry and all jobs.
Keep the whole-run and warmup costs in the final comparison.

Next: finish the remaining measurement, full updated/reopened model checks,
normal close and verified archive; assess BOTH full profiles and all resource
metrics. User's immediate scope remains the skipped resident, with broader size
balancing and notification changes deferred. Engine and benchmark config stay
frozen. Parent objective unresolved until the complete evidence is assessed.

ACTIVE UPDATE 2026-10-20T15:07Z: v12 TX still running normally with the same
tracked identity (unit axiom-ycsb-eval-relational-pressure-service-v12.service,
main 3956533, native 3956579 / ticks 291842810, native start 14:53:46Z).
At mixed 768.450s, measurement 168.450s: 13,940,338 measured commits, 82,756/s;
full mixed 59,126,900 commits, 76,943/s. These are provisional, not acceptance.

The targeted fusion is COMMITTED: resident57 (7,859,694 pages) plus four L3
inputs (34,486,355 pages) produced56 and retired all five. No intermediate
sibling. In THIS representative run the new full optional cost deferred the
job; the existing REQUIRED path eventually fused it (optional=0, runway=1).
Do not falsely claim the new optional=1 claim branch ran here; its behavior is
covered by the correctness fixtures. Exact evidence: fusion-v12-evidence.json.
Logged admitted payload for this lineage fell from 627,257,831,424 bytes across
v10's two passes to 346,470,346,752 bytes in v12; sum of job times 291.8977s
versus 215.46s. These are payload/job metrics, not saved foreground wall time.
During mixed640-680s, v12 83,299/s vs v10 33,139/s; physical traffic about
2.28 vs 5.50 GiB/s. Full warmup/measurement and lifecycle are still required.

Next: continue full 1800s measurement, updated and reopened model checks,
normal close, evidence archive, then assess throughput/latency/resources for
both arms. No source/build/configuration changes or added profiling while active.
No stop authorization. Coordinator 3785221 / exec14828 handles completion.
Parent objective remains open; broad balancing and notifications stay deferred.

ACTIVE UPDATE 2026-10-20T14:55Z: KV v12 completed normally, with all 30M
operations, zero errors and the full 10,000-key reopen check passing. Throughput
156,532 ops/s versus v10 135,181 (+15.79% observed); run plus cleanup 193.68228s
versus 223.77251s. Scan mean 629.67us, p99 3819.52us; 4.36 pages/scan,
10.56 memtable cursors/scan, two final runs. RSS 2,038,120 KiB; routing
9.844724735 bits/entry excluding fences; measured negative-query FPR 0.039502.
Rolling bottom is OFF in this KV profile: the fusion path is inactive. Do not
attribute the higher KV rate causally to it. Independent load/request streams
and compaction timing produced a different final geometry from v10's three runs.
KV archive /home/ubuntu/axiom-pressure-service-results.20261020/kv-v12-completed.tar.gz
SHA 4508236e8b7c5a2df5191321cb4450fc0899135916211147d08c0e4f34f9df4b;
40 files, 28,871,857 bytes. assessment-kv-v12.json records the limits.

The guarded whole original pool restore and full readback passed at 14:52:49Z.
TX v12 is ACTIVE: unit axiom-ycsb-eval-relational-pressure-service-v12.service,
main PID 3956533; native PID 3956579, start ticks 291842810, started 14:53:46Z.
Packet /mnt/nvme1/axiom-pressure-service.20261020/relational-v12/priced-fusion.
Loaded model PASS. Same series28 image and validated settings; warmup 600s,
measurement 1800s, then updated/reopened models. NO stop authorization.
Coordinator 3785221 / exec14828 tracks normal completion and preservation.
Next: confirm the optional oversized fusion actually includes resident57,
compare its transfer/compaction work and full TX outcome with unprofiled v10.
No engine edits, builds, added profiling, or configuration changes while active.
User's immediate scope remains the skipped resident; broader size balancing and
notification filtering are deferred. Parent performance objective remains open.

ACTIVE UPDATE 2026-10-20T14:39:04.564008+00:00: v12 build/workload
checks PASS; qualified archive232532297B/2587files, SHA
5d1df83b5872e4a962321a7c8b626d6bca0445ac1b3a766e9a2faceaf00fbaa8.
KV launched14:38:13Z, unitaxiom-ycsb-range-e-resident-fusion-v12-GdSOHE.service, main3947785,
packet/mnt/nvme1/axiom-pressure-service.20261020/kv/runs/resident-fusion-v12.GdSOHE.
Native not yet observed; startup checks exact config/original backup/preserved
completed diagnostic catalog before formatting, then unchanged1B load+30ME.
NO stop authorization. Monitor with monitor_kv.py v12 (argument is VERSION).
Coordinator3785221/exec14828 is VALIDATE_AND_REOPEN_KV, then preserve KV/full
original pool restore and same-series28 TX600+1800+models. Do not edit engine,
build, add profiling, change settings, or terminate this replacement benchmark.
Parent/immediate performance outcome pending; all248+42+140 correctness passed.

ACTIVE UPDATE 2026-10-20T14:36:09.638728+00:00: isolated v12 full
gates PASS:248 release,42 pressure integration,140 ASan/UBSan, focused macro-off
and sanitizer scheduler tests. Complete rolling_resident_fold passed all three
suites, including corrected crash lifecycle fixture and all existing cases.
Freeze exec89740 reaped0. Frozen engine remains exactly the four-file fusion-only
delta from v10; no notification change, configuration change, or gate exception.
Coordinator3785221/exec14828 now BUILD_AND_LAUNCH_KV; build PID3941409,
current workload-build. Builds exact two profiles and workload checks, archives
qualified evidence, then guarded KV1B+30ME/reopen followed by same-image TX
600+1800/models. Parent unresolved until representative results assessed; immediate
user scope remains skipped-resident fusion first. No active benchmark or stop
permission currently. Raw catalog still preserved diagnostic f2ef40399cec70ceb050baf9cbc026e7b25145c7bcde7086a101b42cbfe371b2.

ACTIVE UPDATE 2026-10-20T14:22:53.492336+00:00: diagnostic completed
normally14:21:11Z, exit0, full600+1800 and loaded/updated/reopened models PASS.
Measurement128067942/1800.00917148=71148.494/s (profiled, not acceptance).
Archive /home/ubuntu/axiom-pressure-service-results.20261020/relational-v10-diagnostic-completed.tar.gz,132files/78632739B,
SHA6e93550fb730a0d0a6f1684333e06617a5db9620c60aea11aa2e58d385d5680c; current raw catalog
f2ef40399cec70ceb050baf9cbc026e7b25145c7bcde7086a101b42cbfe371b2.
Resource helper18326 and completion20673 reaped0; schedstats restored0.

v12 frozen after normal completion,2107files+symlink; manifest
4b9e5e01ddd1024993bc011cd1ff8aa323780128f0a1bf77e9a731a4e9d7e247.
Exactly four code/test differences from v10: planner header, database.cpp,
scan-fold-policy tests, rolling-resident-fold tests. Deferred notification files
preserved in deferred-notification-v11 and proof-v12/deferred-notification.patch;
worktree io_account and scheduler test now exactly v10. No config deviations.
Full qualification active PID3787127 under freeze3784629/exec89740;
current release-build. Independent coordinator3785221/exec14828 awaits PASS,
then existing KV+reopen and TX+models profile workflows. Any failed gate halts it.
No v11 launch or hold removal. No stop authorization on any replacement.
Passed release-v10/sanitizer-v10 build caches reclaimed after archive/source/
benchmark binary verification and all build/test metadata preservation:
v10-build-cache-metadata.tar.gz SHA02a0b2e03a3dd98920bbf8ff09f6552f78fe20c6bd1e820a341159e548096373.
Baseline binaries, proof binaries, source, profiles, logs, results remain.
Next: complete v12 correctness, then measure skipped-resident fix in isolation
against UNPROFILED v10 (same series28/settings). S2/S3 remain historical targets
with different source/image; new monitor distinguishes them. Parent unresolved.

ACTIVE UPDATE 2026-10-20T14:15:37.195545+00:00: user explicitly
requests fixing the skipped resident first; some unevenness is permissible.
Defer broader balancing changes and isolate fusion from notification filtering.
Parent remains excellent KV AND TX performance, unchanged validated settings,
all correctness/recovery/memory gates. No performance acceptance yet.

Diagnostic unit axiom-ycsb-eval-relational-pressure-service-v10-diagnostic.service
main3769158/native3769225 ticks291394907 remains active, no stop authorization.
At mixed2121.057s, measurement1521.057/1800, measured110262502 commits/72490.69/s.
Completion helper20673 validates full normal lifecycle and archives results.
No engine edits or builds while it runs. Sampler18326 restores schedstats at exit.

Tracked follow-on: freeze_and_validate_v12.py PID3784629 exec89740 waits for the
exact diagnostic's VERIFIED archive. It then preserves the notification change,
restores only include/io_account.h and tests/test_io_scheduler_outstanding.cpp
to frozen v10, and freezes v12 with exactly four changed code/test files:
include/scan_fold_planner.h, src/database.cpp, tests/test_scan_fold_policy.cpp,
tests/test_rolling_resident_fold.cpp (including the proven fixture correction).
Full existing release/pressure/ASan+UBSan gates, no exclusions or config changes.
The passed v10 release/sanitizer build caches will be reclaimed only after their
source/benchmark/proof evidence and build/test metadata are verified/preserved.
No v11 launch; its original failed gate and launch hold stay preserved.
continue_v12.py PID3785221 exec14828 waits for full PASS, then exact profiles:
KV 1B+30M E, reopen, preserve, full original-pool restore/readback, TX series28
600+1800 plus loaded/updated/reopened models, then preserve results for assessment.
Every failure blocks progression; no benchmark stops or new OFF controls.

Geometry question resolved in v10-rolling-geometry-evidence.json: completed v10
L3 inputs48/49/51/50 were28.1698/56.6812/50.8831/5.5216 decimalGB, sum141.2559;
terminal57 was32.1933GB. Initial two L3 sizes from metadata and aggregate; later
two from sole publication deltas, identities confirmed by free-input logs.
Series28 load created terminal57 on depth growth, then regraded L3 2->4. Larger
later promotions and a small grouped optional arrival produced this unevenness.
Incoming/resident4.38774 meets existing >=4 threshold, but v10 !c.fold bypassed it.
User's immediate fix is that bypass, not a new strict size invariant.

Resource measurement correction: grouped offCPU20.020s captured103071 keys,
0 dropped events/intervals; missing user stack weight13.014/3647.959 thread-sec.
Earlier per-thread maps filled10240 and131072: cannot give complete proportions.
Blocked-at-switchout intervals include wake-to-run delay. Foreground IOring555.48,
pread272.10, admission266.00, write-backpressure166.75 summed thread-sec. CQE owner
poll17.686s, mutex~0.201s: harvester mutex is not dominant in that window.
Deep compaction raised block read service~150-180us to~510-606us and traffic up
to5.86GB/s; hard device capacity ceiling unproven. CPU24-28/32 logical busy with
~25-33 runnable threads queued. No saturation claim from diskstats timings.

ACTIVE UPDATE 2026-10-20T13:38Z: User explicitly resumed execution: measure which
resource is saturated; if none, fix serialization/pipelining. Parent objective
remains exceptional KV AND transactional performance with correctness/config
preserved. Launching diagnostic on qualified frozen v10 (not unqualified v11).
Preparation PID3768904 / exec89161; full original pool restore/readback PID3768910
replaces completed v10 catalog30cff3faf... after completed archive hash checked.
New unique unit axiom-ycsb-eval-relational-pressure-service-v10-diagnostic.service,
series /mnt/nvme1/axiom-pressure-service.20261020/relational-v10-diagnostic.
Will run unchanged series28 +600s warmup+1800s measurement+models/reopen normally.
NO stop authorization. v11 launch hold remains; no fresh OFF control launched.
Resources helper exec18326, stacks helper exec36039 wait for exact native identity.
Per-second per-core/per-thread CPU, schedstats runnable delay (kernel observability
enabled for diagnostic and restored afterward), 100Hz device inflight sampling,
BTF-verified blk_mq_start_request->end_request request-pointer lifetimes/bytes/
latency histograms, bounded cycles+offCPU stacks at mixed30s and180s.
Question: global/individual CPU saturation or runnable delay; device service
saturation; or serialized admission/completion starving useful concurrency.
Attribution must follow owner/credit release, not just label a waiting stack.
No engine edits/builds while measured run active. Profiled rates are diagnostic,
not acceptance. Next: analyze first useful window, identify consequential edge,
let run complete normally, then implement/qualify evidence-backed correction.

# Pressure scheduler reconciliation

Parent objective: one pressure scheduler that preserves excellent KV and
transactional throughput, with the established engine configuration. A passing
unit test or one successful workload does not complete this objective.

## Current evidence, 13:26 UTC

User discussion has held further benchmark launches. Device-transfer v10 remains
the best measured candidate; its remaining costs need direct attribution.
The retained KV and TX references are both from9e85dbd, but KV uses pressure with
flush exemption and TX S2/S3 uses scheduler-off. They are historical performance
targets, not matched controls for v10. TX also starts from different series27/28
images. See reference-provenance.json; do not attribute their full gap to I/O policy.

v10's first database lifetime records24,961.306 foreground admission thread-seconds
over2,409.629 sample seconds,91.95699% blocked by merge-read cohorts. That is10.359
waiting foreground threads on average. It includes validation and CV mutex
reacquisition; it is not device service or an estimate of removable elapsed time.
The missing evidence is a current-candidate CPU/off-CPU and request lifecycle
profile separating submission, actual I/O completion and completion processing.

v11 release248/248 and pressure42/42 passed. Sanitizers passed139/140; the new
optional crash fixture failed. A controlled test-only linker wrapper on the
unchanged engine proves the fixture's original predicate can see selection and
quiescence BEFORE output publication. The corrected fixture waits for this
operation's publication, preserving all exact crash exit codes and full reopened
models. The complete corrected test passes release and ASan/UBSan under pressure.
Original failure and corrected proof are archived, not overwritten or allowlisted.
No v11 representative benchmark has run. See v11-test-correction.json and
proof-v11-crash-lifetime. Engine source remains identical to frozen v11.

## Historical evidence, 13:01 UTC

Both v10 benchmark arms are complete, validated and archived. TX measurement
72,357.764 commits/s misses S2/S3 by8.72%/10.53%, with all five mean latencies
worse despite lower RSS and pages/scan. See assessment-relational-v10.json.
This closes only v10; the parent objective remains unresolved.

v11 implements the two corrections below. The notification regression holds
an ineligible caller's admission mutex and requires an unrelated WAL completion
to return before releasing it. Old v10 fails; new code passes. The real optional
fusion fixture has empty L0, a complete incoming cohort and one small bottom
resident. Old v10 creates an extra sibling and fails. New full-engine testing
will check direct replacement, concurrent reads while reclamation is held,
unchanged geometry, bounded memory, model reopen and three crash boundaries.
No performance claim follows from these dependency and correctness tests.

## Historical evidence, 12:23 UTC

v10 passed 248 release, 42 pressure-integration and 140 ASan/UBSan tests.
Its full KV arm completed normally: 135,181 ops/s versus 138,466 (-2.37%),
with zero errors and successful 10k-key reopen. Scan p99/p999 improved to
4.186/7.496ms from 5.702/16.728ms, RSS fell to 1,960,664KiB, and both ended
with three disk runs. Pages/scan remain 5.04 versus 4.73. Total optional fold
time is almost identical (~70s), despite different job sizes and durations.
The throughput gap remains unresolved.

The full TX arm is active; do not change the engine, build, profile, or stop
it. Exact identities are in ACTIVE.md. At 244 measurement seconds it has
14,772,834 commits / 60,432.11 per second. Partial rates are not acceptance.
Two discriminating observations now narrow the next work:

1. About 92% of early caller admission sleep is attributed directly to the
   merge-read cohort. `CompletePressure` then takes every waiting class's
   admission mutex and broadcasts even when that class still cannot enter.
   The shared compaction CQE harvester executes this path before publishing
   completion and before harvesting another CQE. This is an exposed software
   dependency, not yet a measured contribution. First consider avoiding
   notifications that cannot change eligibility, retaining the condition
   variable handshake and the exact pressure policy. Do not replace this
   evidence with an arbitrary read exemption or guessed device cap.
2. The candidate's 141.256GB optional tier-3 promotion at mixed second154.599
   excludes an existing bottom resident. Its 34,486,293 incoming pages and
   7,859,694 resident pages meet the already configured oversized-fusion
   ratio (incoming >=4*resident). `TryCompactOneTier` explicitly requires
   `!c.fold` for `SelectOversizedRollingResident`, so optional work bypasses
   that optimization. At second640.072 it starts a second 172.383GB merge
   after rolling bottom deepening; this merge takes88.03s. Each retained
   control instead directly fuses the incoming runs with its resident
   (~198.4GB input at second422). The earlier v5 candidate has the same
   optional-then-deepen pattern, so this is not introduced by grouped v6
   promotion. Different series27/28 images remain a comparison caveat.

Next after normal full TX completion and preservation: assess the full result,
then make optional oversized promotion use the existing resident-fusion
semantics with complete cost/benefit pricing and claim-side revalidation,
if the remaining evidence confirms this path. The current ordinary target
does not price that resident or the later rewrite. Required fusion's guards,
two-value destination window, recency, workspace, durability, and recovery
must all remain intact. This does not authorize changing geometry or any
configuration. Check eligibility before waking admission waiters as a separate
small correction only with a deterministic irrelevant-completion regression.
Neither mechanism is a demonstrated speedup until both representative modes
complete. No extra control run is authorized.

Implementation boundaries for the next correction:

- `ScanFoldLevel` can carry the existing oversized-resident legality fact.
  The rolling last edge should offer one fully priced resident plan when
  `ShouldFoldOversizedIncoming` and the existing two-value/recency/workspace
  guards hold. Its target includes twice source plus resident pages, removes
  `source.runs` runs, and identifies source pages for repeated-rewrite funding.
  Reuse `ScanFoldPlan::grow_resident`; do not add a new execution mechanism.
- Under the existing claim lock, optional last-edge growth must re-run
  `SelectOversizedRollingResident`, check reader workspace, set
  `destination_fold`/`oversized_bottom_fold`, and append the resident BEFORE
  actual-cost revalidation. Set the incoming/resident page counts used there.
  A stale or unfunded choice must resnapshot, never fall back to a cheaper
  ordinary promotion. The existing required/fused-carry path stays available.
- Extend the real rolling-resident fixture to drive optional scan pressure
  with no L0 capacity demand. Verify one fused bottom output, unchanged depth
  and value width, complete model/reopen, pinned-reader publication/reclamation,
  and existing crash boundaries. Preserve ordinary/comparable/disabled/carry
  cases. Planner tests must cover threshold, full cost, funding and stale
  ownership facts. Prove the old binary takes the extra-sibling path.
- For notification filtering, a test peer can hold one class's admission
  mutex after its waiter has registered. Complete an unrelated exempt WAL
  ticket on another thread: it must return while that mutex is still held,
  since the class remains ineligible. Release the mutex, then complete the
  real blocking cohort and require the waiter to finish. This proves the
  specific dependency without adding production hot-path diagnostic counters.
  The old implementation must fail the first assertion after safe release.
  The held-work attribution test should synchronize through that mutex
  instead of requiring an intentionally irrelevant broadcast.

## Previous decision, 11:34 UTC

v9 is rejected: complete 1B load / 30M E run ended normally at 47,829.8 ops/s
(reference 138,466), with zero operation errors and successful 10k-key reopen.
Higher-pressure bypass left caller admission essentially open while a 9.1GB
fold took 116s; observed device writes sometimes exceeded one second. Final
scan work rose to 10.57 pages/scan, with six runs remaining. The queued future
TX launch was held by stopping only its idle watcher; no benchmark was stopped.
Complete source/binaries/results/catalog evidence is preserved.

The v7 priority assumption is disproved: high caller fullness cannot remove
write protection when writes enable consolidation that reduces caller demand.
v5's symmetric bound retained protection but counted each 1MiB bulk operation
as one request, while this device reports a 128KiB maximum block transfer.
The byte-based v3 alternative counted 256 4KiB units for the same operation.
Neither is the device's unavoidable eight transfer units. This is an accounting
mismatch, not yet a demonstrated explanation for the entire performance gap.

v10 restores finite pressure-weighted replenishment for every positive-pressure
pipeline and uses the backing device's reported transfer limit to charge bulk
I/O. Each wave member rounds independently. This is a minimum transfer charge;
extent boundaries and lower-layer constraints can split further. Missing
capability retains logical-request accounting instead of inventing a limit.
No I/O size, buffer, queue capacity, worker or benchmark setting changes.
Closed-cohort lifetime and independent completion remain intact. Actual sleeps
now record the refusing cohort, rather than inferring the cause from periodic
snapshots. This diagnostic is cumulative sleep time, including CV reacquisition,
not device service time.

Focused tests cover protection at equal/higher pressure, small/bulk entitlement,
wave/error/short completion, exact generation retirement and wakeups. Full
frozen release, pressure integration and sanitizer gates precede the next full
KV arm. Performance remains unverified; a failed arm closes only this candidate.

## Evidence and failure mechanism

The 1B / 30M-operation E reference at `9e85dbd` completed at 138,466 ops/s;
its scheduler-off relational references S2/S3 completed at 79,527.13 and
80,605.83 commits/s over the full 2,400-second interval. Preserve the memtable
funding and search-paid consolidation fixes. The later destructor and
zero-length-copy fixes are also present in this branch.

The original pressure rule apportions *current occupancy*. One maintenance
request can restrict callers to a handful of requests even when the device has
spare capacity. Outstanding-count shares have the opposite failure: a large
caller population can continuously replenish reads while a fold write waits.
Get and scan requests also belong to the same caller pipeline.

Previous latency and overtaking controllers do not establish congestion from
their signals. Scan timing includes overlapped CPU work; compaction timing
starts before the shared submission queue. A small completed cached write and a
large outstanding read are not interchangeable service samples. Persistent
windows also retained restrictions after the request that caused them finished.

## Dependency and safety boundary

* Scan caller: pin immutable files -> acquire -> map/submit a wave -> overlap
  memory preparation -> harvest every completion -> release credit -> use data.
* Compaction range worker: optional permit -> bounded pipeline reservation ->
  acquire -> pending queue. Independent ring worker maps/submits, harvests,
  returns scheduler credit, then publishes completion to the range worker.
* Page writer: dequeue -> acquire -> pwrite/retry -> release -> completion
  callback -> buffer reuse. Route-journal transfers are also scheduled.
* WAL holds commit-path serialization and retains its existing admission
  exemption. Completion and buffer return must never wait for admission.

Admission does not own publication, route visibility, persistence ordering, RCU,
retry policy, or buffer lifetime. Preserve these contracts and all existing
memory, worker, cache, FPR, storage, and compaction settings.

## Selected next candidate

Replace occupancy shares and persistent learned limits with a bound on how much
one pipeline can replenish while another admitted cohort remains unfinished.
Use pressure for the relative entitlement, and the actual outstanding work at
the cohort boundary for the parallel-work allowance. This is an explicit
bounded-bypass policy, **not an inference of device congestion from overtaking**.
No configured queue depth, latency target, fixed batch, or calibration workload
is introduced.

An unfinished cohort is closed to new arrivals. Later requests cannot extend
its lifetime. Two generations of per-pipeline counters identify completion
despite out-of-order returns, without a fixed tracking ring, per-I/O allocation,
or a mutex shared by all pipelines. Caller Gets/scans share one pipeline.
When the protected cohort finishes, its restriction expires; when another
pipeline has no admitted work, it cannot reserve capacity. In-flight work always
has an independent completion path.

The next discriminating checks deliberately hold a maintenance request while
many independent callers reach admission, then replenish callers until the
bounded-bypass rule takes effect. Complete later cohort members out of order
and verify they cannot retire an older held member. Also exercise changing
pressure, mixed Get/scan callers, different request sizes, idle transitions,
error/short completion, WAL exemption, and balanced concurrent draining.

The candidate is implemented. The initial standalone concurrency/admission
test passes; full-engine gates and throughput validation are still pending.
Its actual throughput is unknown. If it fails, record the failure and continue
the parent task.

The first frozen full release gate exposed a test observation race: it inferred
an admission wait from outstanding minus admitted, which also includes the
interval before the first eligibility check. Report actual admission waiter
counts instead. The original frozen source and failed gate remain preserved;
this correction does not change admission decisions.

The frozen v1 release suite passed 245/246 tests; pressure integration passed
27/28. The only failure in each was that observation race. The corrected
focused test passes normally, with instrumentation disabled, and under
ASan/UBSan. The sanitizer suite passed 99/102; besides that same observation
failure, two complete tests exceeded their old outer timeouts. Both were then
allowed to finish without changing assertions or fixtures: range scans passed
in 137.61 seconds, and active-route fault recovery verified all 12,582,912 keys
and drained successfully in 324.87 seconds. Debug ASan timeouts are now 600 and
1,200 seconds respectively; internal fault/shutdown deadlines are unchanged.
The final corrected source must pass its own frozen gates.

Frozen v2 passed 246/246 release and 28/28 pressure-integration tests. Its
sanitizer suite passed 101/102, exposing a real routing-governor lifetime bug
in `trl_reachable_database`: `RetireTerminalRouting()` cleared the database's
`unique_ptr` before `TRLMap` destruction joined the governor. An in-progress
governor callback still called through `Database::trl_map_`, producing a null
dereference. Join that worker while its owner is still intact, both before
explicit routing retirement and before database member destruction. Preserve
routing observers and memory charges through `Shutdown()` as before. The
controlled regression holds the real callback in its worker until a stop is
requested and checks that its owner is still valid. This is a correctness fix,
not a performance result or an ignored sanitizer failure.

## Execution and acceptance

Inherited run identity:
`axiom-series28b-20261020.service`, runner PID 2554554, native F1 PID 2554621,
started 2026-10-20 06:17:07 UTC (native 06:18:01).
Plan: `/mnt/nvme1/axiom-postload-image.20261015/series28/series.json`,
arms F1 then F2, each 600-second warmup plus 1,800-second measurement, normal
close/reopen validation. Binary SHA256:
`e0ecf4043b089e7c73cf98380780674ef1bd4d301017ec1f09188b932ea33329`.
It excludes the last unbuilt Claude edit. The user subsequently authorized
stopping this inherited run if further profiling was unnecessary. That decision
and exact identity were recorded at 06:45:15 UTC in
`series28/authorized-stop-20261020T064515Z.json`. The guarded stop completed at
06:46:06 UTC; both PIDs are gone, the lock is free, and device permissions are
restored. F2 did not start. Logs and the saved image are preserved. This
authorization does not apply to any replacement run.

Build and test a frozen candidate under the benchmark lock. Require focused
concurrency tests, relevant release and
sanitizer/recovery gates without failure allowlists, then complete representative
E and transactional runs under recorded configuration checks and the serial
benchmark lock. Preserve the postload image and all evidence. Reuse controls;
identify the series27/28 image difference in comparisons.

Acceptance includes throughput, latency, normal cleanup/reopen correctness,
resource bounds and maintenance progress in both workloads. No early
performance stop, hidden failure, changed configuration, or displaced cleanup
cost counts as success. The earlier 5B A–F rerun remains unfinished; 1B E alone
does not establish its outcome.

Frozen v3 (manifest SHA256
`386da20393a9adc565bd2f929b5db2d565b702b36cd4504a5c41ed0a4d328247`)
passed 247 release tests, 29 pressure-integration tests and all 103 selected
ASan/UBSan tests, including the controlled shutdown regression and the original
routing-reachability reproducer. The final active-route recovery case passed
in 359.07 seconds. Benchmark builds/qualification are underway; no throughput
claim yet. Superseded build scratch was reclaimed only after verifying the
source/log/failure-binary archive on persistent root storage:
`/home/ubuntu/axiom-pressure-service-results.20261020/superseded-gates-v1-v2.tar.gz`.
The current raw pool needs 340,993,769,472 bytes for a complete allocated-unit
backup, including its metadata prefix; do not substitute the namespace image.

## Completed v3 result and next correction

The full allocated-pool backup was captured and verified before any formatting:
`/mnt/nvme1/axiom-pressure-service.20261020/whole-pool-before-kv/verified.json`.
It includes the foreign root files missing from the older namespace image.
The raw device now contains the completed KV candidate and remains retained.

The v3 KV arm finished normally, exit 0, at 08:00:12 UTC. Exact unit:
`axiom-ycsb-range-e-bounded-replenishment-v3-LSlNFo.service`, main PID 2922879,
native PID 2922993 (start ticks 289307671). No stop was requested or performed.
Its complete packet and hashes are archived at
`/home/ubuntu/axiom-pressure-service-results.20261020/kv-v3-completed.tar.gz`,
SHA256 `d2680fe8072f5789a6fbc5e52b7ce5624c09a46a2bc9b0c4f9db7807eb10f114`.

This candidate failed the performance objective. Same established KV profile:
1B load 3,814,910 records/s versus 3,830,920; 30M E 109,564 operations/s
versus 138,466, a 20.9% regression. Cleanup 2.044 seconds versus 1.787.
Zero scan/read/decode failures; scan p99 improved from 5.702 to 4.428 ms,
which does not compensate for the throughput failure. Peak RSS 2,049,820 KiB,
final routing FPR 0.057215 on 1M negative probes. No transactional performance
claim exists yet.

The large scan fold processed 198.660 GB in 74.617 seconds versus 187.670 GB
in 38.725 seconds. Its routing mutation CPU/lock work remained similar, but
summed routing read time rose from 54.52 to 118.16 seconds, routing scatter
execution from 37.79 to 165.77 seconds, and append-mutex waiting from 22.70
to 148.90 seconds. These are summed worker times, not additive elapsed time.
Scatter owns one domain's append mutex across synchronous journal writes;
those writes and bulk output share the compact-write scheduler pipeline.
This establishes an exposed dependency and a slower transfer path, not a
measurement of kernel queue depth or proof that all extra time is device service.

The byte-based replenishment bound has a specific policy weakness: a large
bulk request authorizes hundreds of small replacement reads while its cohort
is unfinished. The next candidate changes the bound's unit to submitted
requests, retaining the actual caller population's initial allowance and
counting all requests in a scan wave. Byte/service telemetry remains unchanged.
This is a bounded queue-replenishment policy, not a claim that all request
sizes cost equal device service. Deterministic checks hold a request, vary its
payload, and verify the same replacement bound; a three-request wave must
consume three requests even after short completion.

No optional-fold concurrency or topology change is selected. Its global
optional-job gate exists, but the current evidence does not establish that
removing it would resolve this regression. The final extra L1 run and changed
memtable population also affect post-fold comparisons. First qualify and
measure the request-bound correction under the unchanged profiles. A second
negative candidate still leaves the parent task active.

Frozen v4's request-bound engine passed all 247 release and 29 pressure tests.
The complete sanitizer gate passed 102/103, including active-route recovery in
335.73 seconds. The failure was the separate legacy latency-mode soak:
`fg=2328384 bg=0`, after every thread had joined. Its eight background workers
therefore never entered their loops before the main thread set the 200 ms stop
flag. No sanitizer memory/UB report occurred. The original gate remains FAILED,
and its source, failure binary and full logs are archived on root storage
(`v4-failed-gate.tar.gz`, SHA256
`82e4ee435203124a5e8b3eb05a46f7b6c156e54d52926b4fa83d376c38db5573`).

The corrected fixture starts all workers behind one barrier and requires exact
finite foreground/background work, preserving the budget and complete-drain
checks. Delaying every background worker's entry by 300 ms deterministically
reproduces the old `bg=0` failure and passes the corrected test with exactly
192,000 foreground and 1,600 background operations. This changes no engine code.
The next frozen snapshot must verify identical engine and all other test sources
before reusing the completed v4 gates and qualifying this corrected test in
release, uninstrumented and sanitizer builds. This is a repaired regression
fixture with preserved failure evidence, not an excluded failing test.

## Completed v5 and the remaining question

Frozen v5 is engine-identical to v4. Hash-checked unchanged tests retain their
completed results; the repaired latency fixture passed release, uninstrumented
and ASan/UBSan. Coverage is 247 release, 29 pressure, 103 sanitizer tests.
Source manifest SHA256:
`f07eb61a83390e16021cb977e6912a6b109ce3518e09202d25fd59092f3438de`.

The full KV arm finished normally at 08:50:46 UTC, exit 0, with no stop.
Unit `axiom-ycsb-range-e-request-replenishment-v5-SBCJo1.service`,
main PID 3057844, native PID 3057977/start ticks 289608365.
Load: 3,760,970 records/s for 1B; E: 101,156 operations/s for 30M,
versus 138,466 in the retained reference (27.0% slower). Cleanup: 2.258s.
Zero scan/read/decode errors, and a separate post-close reopen passed 10,000
known-loaded read/decode checks. Scan mean/p99/p99.9: 988.08/4292.61/7340.03us;
peak RSS 2,095,448 KiB, routing 10.2594 bits/physical route excluding fences,
FPR 0.039478 and 40,266 false candidates over 1M negative probes.
These correctness and tail results do not compensate for failed throughput.

The large fold processed 175.308GB in 54.059s; the reference processed
187.670GB in 38.725s. Summed routing fill-read/scatter/append-lock wait:
107.04/106.51/85.66s versus 54.52/37.79/22.70s. Routing mutation work was
similar. After this fold and the final L0 close, scan admission wait stayed
fixed at 561,480,719,476ns while the workload continued. Continued admission
sleeping therefore cannot explain the remaining steady gap. Five final runs
versus three in the reference, 7.11 pages/scan versus 4.73, and smaller device
requests establish extra physical work. They do not isolate CPU overhead or
device-state effects. The reference's `idle_folds=7` includes retried claims;
only three successful optional jobs appear in its merge completion log.

No planner/geometry change is selected. Trace why small upper cohorts remain
and whether useful independent maintenance can overlap under existing ownership
and routing-memory bounds. The synchronous journal append also retains its
domain mutex across transfer; any pipelining change must fund every retained
buffer and preserve prefix publication, retries, error drain and recovery.

The complete KV packet, reopen result and final catalog/non-payload metadata
are hash-verified in persistent `kv-v5-completed.tar.gz`, SHA256
`460d06012619879f2c328f6ec10f47976944ace32d7b54ada2029c2e5568c762`.
The original full-pool backup is being restored before its saved transactional
namespace image. Run this same frozen engine for the complete 600s warmup plus
1800s measurement to establish both modes before selecting the next correction.
This is a negative KV candidate, not a viable final implementation. No fresh
control, profile deviation, replacement stop authorization or performance
acceptance is implied. The parent objective remains active.

## Next implementation decision, while v5 TX runs unchanged

The KV regression has a topology-dependent cost that the present optional
planner cannot remove. After its tier-1 fold, v5 has one tier-2 run and three
tier-3 runs. The planner can merge tier 3, but rejects the lone tier-2 source
as a zero-benefit promotion. Grouping complete disk sources is implemented
only together with a destination-resident rewrite. Consequently the tier-2
run survives even though adding it to the already useful tier-3 fold would
remove another scan cursor without rewriting any destination resident.

There is a second, concrete ordering dependency. `NoteWriteActivity()` at
every successful merge commit resets the quiet guard used exclusively by
`PlanIdleL0CloseLocked()`. Completion of the tier-1 fold therefore postpones
the small L0 close; the large tier-3 fold starts first. Its completion resets
the guard again. The subsequent close creates another lone upper run after
the large consolidation has already finished. Upper merge completion does
not change the open L0 generation. Preserve the guard for initialization,
L0 publication/ingestion, L0-consuming merges and voluntary closes; remove
the unrelated upper-merge reset.

The selected next correction extends the existing complete-source grouping
path to ordinary promotion into a free destination slot above the bottom.
Price every input's full read/write work and every eliminated cursor in the
existing scan-pressure ranking. Require complete immutable cohorts, consistent
run recency, exclusive ownership of every intervening tier (including holes),
and a free existing destination value. Exclude L0 and bottom sources. Preserve
the nominal lower merge's reader allowance through the existing fused-reader
budget and keep the existing per-entry transient routing bound. No tier,
fanout, route width, worker, memory, cache, allocator or profile setting changes.
This extends optional cost-ranked grouping; it does not enable the separate
full-cohort fusion flag or change required-compaction triggers.

Implementation boundaries:
`scan_fold_planner.h` needs a separately validated plain-grouping capability;
`SnapshotScanFoldTopology()` supplies it. `TryCompactOneTier()` snapshots and
revalidates grouped sources independently of destination-resident ownership,
then reuses `CompactionSourceFusion`. `CompactRuns()` must accept a complete
group without a resident and require the bounded streaming path for it,
including small fixtures. The existing multi-source exact provenance, immutable
source recovery witnesses, per-level retirement and reader-generation drain
remain the execution contract.

Tests must reject missing/partial or busy intervening sources, reversed recency,
unavailable output capacity, L0/bottom inclusion and arithmetic overflow. A
controlled upper-merge test must prove that it cannot reset L0's quiet timer.
Exercise actual publication with held old-reader leases, exact latest-value
Get/Scan models, unchanged destination geometry, bounded memory, normal close/
reopen and crashes before/after output publication and route completion in both
rolling and nonrolling fixtures. Prove old-source failures before accepting
the correction, then qualify frozen source and complete both representative
profiles. A faster concurrency fixture alone is not a performance result.

The measured v5 arm remains immutable. Project protocol permits lightweight
monitoring/analysis only during measurement, so application of this engine
patch and builds wait for its normal completion. Journal write pipelining and
readiness-probe serialization remain observations, not additional selected
changes: v5's successful optional jobs total about 60s versus 70s for the
reference, despite its slower largest job. First remove the demonstrated
remaining scan work rather than attributing the whole regression to that job.

Implementation/test details retained for the post-run action:

- Append the new plain-group legality field to `ScanFoldLevel` so existing
  aggregate fixtures retain their meaning. In `PlanGroupedScanFolds`, enumerate
  plain and resident alternatives separately; plain cost is twice all source
  pages and benefit is source-run count minus one. Empty intervening tiers add
  neither benefit nor allowance. Reject `promotion_blocked`, incomplete sources,
  overflow and unavailable destination capacity. Keep the destination above
  the bottom.
- Snapshot grouped source cohorts before the resident-specific branch. Claim
  revalidation already checks every intervening owner, complete physical-ID
  set and monotone run-rank order. A plain group must pass those checks without
  pretending to own a destination resident. Its fused-reader check includes
  only real inputs; the ordinary allowance remains
  `min(c.k, lower_runs + 1)`. Recomputed full cost must equal the planned cost.
- `CompactRuns` currently rejects `grouped && !destination_fold` at entry.
  Relax that representation restriction while retaining nonzero lower-input
  count, complete-source validation, ordinary reader bounds and the multi-level
  conservation checks. Include source fusion explicitly in the external
  streaming-path requirement so small fixtures use the same safe protocol.
- `NoteWriteActivity` after commit should apply only to `t == 0` or an owned
  `fusion_l0_generation`. Flush publication, external L0 ingestion, voluntary
  close and construction retain their existing notifications.
- The existing `GroupedScanFoldTestPeer` can observe the real timer and force
  one upper merge with automatic coordinators disabled in the correctness
  fixture. Preserve its exact old value across that commit; the old engine
  must fail this assertion. Use the existing retirement gate for a held real
  source image, not a sleep-based publication guess.
- Nonrolling fixture geometry must follow `test_upper_cohort_fusion.cpp`:
  original levels name 4..7, 12..13 and stable bottom 20; append upper K=8
  levels at 23, 31, etc. Logical ranges order the appended front tiers newest
  first. Do not reuse rolling fixture geometry for a nonrolling test. Seed
  older bottom/nonparticipant records, then newer complete source cohorts with
  overlapping keys and long values. Verify every output tier interval, latest
  values, untouched nonparticipants, claims and memory drain, and crash reopen.

Two additional execution checks are required for the plain-group extension.
The existing resident branch revalidates the lower cohort; a plain group must
perform that same identity/count check independently, not only recheck upper
cohorts and cost. Also, grouped resident folds currently write their exact
`RunGeneration` supersession binding because `destination_fold` is non-null.
Retain that durable binding for grouped sources without a resident, including
the before-registration crash boundary. The existing upper-fusion seal hook
covers the after-registration boundary, and the streaming-route-finish hook
covers loss of volatile routing state before metadata commit. All source
witnesses must remain recoverable at each boundary.
For a plain group containing one upper run, actual input count equals the
ordinary allowance `min(K, lower_runs + 1)`. Permit that equality for grouped
sources; the older strict `ordinary < actual` check assumed an extra resident
or an expanded full upper cohort. Keep the ordinary allowance bounded by the
lower window and `lower_inputs + 1`, and reject an allowance greater than the
actual inputs. Equality must not require extra memory or reject the motivating
one-upper-run case.

The retained series27 namespace image still has its 174,121,287,680-byte
`units.bin`; its payload was not lost with the old live pool. However, its
catalog also names 168 allocated foreign/root units omitted from that image.
Those root file sizes and allocations differ from series28, including the
0058 route witness at unit 309 versus 310 and several SST/metadata sizes.
The complete pre-KV backup preserves series28's foreign files, not series27's.
Therefore a direct series27 prefix restore over the present whole-pool backup
would not restore a valid complete pool. This limits the existing-control
comparison; it does not authorize a fresh control or justify a performance win.

## Completed v5 transactional arm

Normal native exit 0 at 09:47:14 UTC; no stop. The full 600+1800s arm produced
175,850,139 commits at 73,270.46/s. Measurement produced 129,996,944 at
72,220.29/s, versus retained S2/S3 79,273.69/80,871.41/s (8.9–10.7% lower).
Committed mean latency for delivery/new-order/order-status/payment/stock-level:
4023.18/1232.44/2569.72/525.21/6903.79us; all are worse than both controls.
Aggregate p99/p99.9/max are 8388.61/15466.50/238562.94us. RSS 5,821,456 KiB;
routing bytes excluding fences 2,922,189,712, 9.9851 bits/physical route;
no duplicate/stale route entries, migration flips or reclamation errors.
The mixed arm does not perform a negative-probe FPR experiment; its false
probe count is not interchangeable with KV's standalone FPR measurement.

Loaded/updated/reopened checks passed, including exact counters and 10,000
sampled relations. Close/reopen/final-close: 1.578/74.563/.942s. Initial tier
runs were 1,4,6,2,1 versus controls' 4,8,7,2,1; final were 7,1,2,1,2,1.
Average scan pages/call 13.695 versus controls 14.052/14.127. Thus the KV
extra-pages explanation alone does not explain this transactional regression.
Sustained maintenance interference remains an unresolved part of the parent
objective, and the selected KV correction is not yet evidence of TX success.

After service exit, all 2107 frozen source files, symlink and benchmark binary
were verified unchanged. Complete logs, profiles, model checks, summary,
integrity record and final catalog/non-payload evidence are archived on root:
`relational-v5-completed.tar.gz`, 7,565,299 bytes/66 verified files, SHA256
`75368d864c06348a9246d6481c23a97e0d0d61b7d9292d91052543055d7da2d7`.
Final catalog SHA256:
`1de2a83e4190655be4756a791bb3faae840d8f6bb25ad657decbcda2fe48538e`.
Raw payload remains in place; the archive is not a complete database backup.

## Development of the ordinary grouped path

Implemented separate ordinary/grouped-resident candidates, complete-cohort and
immutable-image revalidation, existing fused-reader bounds (including equal
ordinary/actual input count), bounded streaming for every source fusion and
exact durable supersession for a group without a resident. Ordinary groups
also require the untouched destination cohort to precede their lower source.
Upper disk commits no longer reset L0's quiet timestamp.

The controlled old-engine timer test fails with the expected quiet-timer
assertion; the old-engine ordinary-group fixture fails because the candidate
is absent. Both binaries and receipts are retained under `proof-v6`.
The first development build passed six of seven selected tests. The new
promotion fixture failed because it assumed `num_compaction_threads=0`
disabled automatic coordinators; the documented meaning is AUTO, and a worker
raced explicit claims. Its exact source, failed binary and logs are retained
under `proof-v6/first-development-failure`. The corrected fixture pauses real
coordinators at the existing pthread-name entry boundary via a test-only linker
wrapper. It keeps execution, ownership, publication and reader retirement real,
and releases workers before database destruction on exceptions. No benchmark
configuration is changed. The next focused build is running before qualification.

The final ordinary-promotion fixture passes in both geometries. Two further
fixture corrections are preserved with their failed logs/binaries: an ID
reservation alone is not an incomplete physical run, so the negative case now
uses `RegisterCompactedRun(..., complete=false)` and verifies both counts; a
blocked group can leave another resident fold legal, so exclusion cases use
an empty destination. The resident case verifies actual group selection and
untouched files. Close/reopen holds the automatic entry barrier until normal
shutdown reaches worker join, preventing a later legal maintenance job from
being confused with the tested group's effects. Normal durability, model,
reader-generation drain and all three crash boundaries remain exercised.
The other six selected development tests passed. Final-source old-engine
reproductions and the frozen full gates are next; no performance acceptance.

Completed v5 TX process telemetry reports about 26,052 summed caller-admission
wait seconds, roughly 148us per full-run commit (counters include surrounding
validation/open/close activity, so this is not an exact measurement-phase
attribution). In the matched 1–2400s diagnostic window, CPU/commit is about
354us versus 335–337us, process reads/commit 37.4KB versus 34.3KB and writes
10.3KB versus 8.3–8.4KB. Get/scan I/O-scope means are close to S3. Admission
waiting is a concrete remaining suspect, not evidence of an unavoidable
resource tradeoff. No further gate redesign is selected from these aggregates
alone; scope timing includes software work and the initial images differ.

## Pressure ordering correction after v5

The completed TX samples show 26,028,378ms of foreground queue-time growth;
25,859,019ms is in intervals whose ending sample has foreground pressure at
least as high as every background class. These endpoints do not establish
pressure at each admission. The implementation does establish that `Fits`
can block the highest-pressure pipeline behind a less pressured unfinished
cohort, indefinitely if that operation is held. Pressure ratios change the
allowance but never remove this dependency.

The next gate correction protects only a strictly higher-pressure cohort.
Equal/higher-pressure replenishment stays runnable. The existing producer
populations still bound parallel work; this adds no queue-depth constant,
mode exemption, timer, allocator change or pressure normalization. All four
pipelines follow the same ordering. A pressure reversal immediately restores
the existing cohort bound, and actual completion still retires exact-generation
credits. Completion, buffers and route publication retain their ownership.
This removes the demonstrated inverted-pressure dependency; it does not assert
device capacity or prove a performance result or starvation freedom.

The new deterministic fixture covers every ordered pipeline pair with an
indefinitely held peer, 3,072 replenishments, equal/higher/lower/zero pressure,
pressure reversal, exact drain, and a real blocked caller released solely by
a pressure update. Old-engine reproduction and new-engine passes are required.
Existing bound tests now explicitly use a higher-pressure protected pipeline.
Request/byte distinction, multi-request scan accounting, out-of-order cohorts,
WAL exemption, error completion and concurrent generation tests remain.

Frozen v6 release: 247/248 pass; pressure integration: 39/39 pass. The rolling
sizing fixture expected local resident growth, while the new cheaper ordinary
group legally consumed both source tiers. The fixture now holds its downstream
reference tier while testing local growth, retaining its original model, run
count, routing, reader, nonparticipant and reopen assertions. The new grouped
promotion fixture separately tests the alternative. Frozen failed evidence is
unchanged. Expanded sanitizer coverage also exposed a 240s outer timeout in
the healthy-close 12M-key recovery test. Its shutdown completed in 0.07s;
the error-close version already has a 1200s sanitizer allowance. Apply that
same outer allowance to healthy-close without changing the internal 30s hook
or 5s shutdown deadlines, fixture scale, or recovered-key checks.

Frozen v7 passed all 248 release and 39 pressure integration tests. Expanded
ASan/UBSan passed 133/135, with two retained fixture failures. Healthy active
route close now completed its full 12M-key verification in 366.96s.
`idle_fold` actually closed generation 2 during test preparation; later writes
left one run in generation 3, correctly below its two-run voluntary-close
threshold. The fixture now pauses optional admission during setup under the
real active-set/claim locks, counts only the current open generation, and
requires an additional close after release. It deliberately spans the quiet
period while paused and retains all data/reopen assertions. Corrected Release
off/pressure and ASan/UBSan pressure cases pass. `rolling_sizing` was still
advancing through its large complete-model cases when its outer 180s sanitizer
timeout expired. Its outer sanitizer allowance is 600s; all individual wait
deadlines and assertions remain intact.

Frozen v8 changes only that idle fixture, the outer rolling sanitizer timeout
and documentation. Qualification verifies all engine/header/build-option
hashes against v7, retains the passing v7 coverage and explicitly resolves the
two failed cases on the same engine. The old failed gates remain archived,
including exact failed binaries and logs; no case is excluded. This avoids
rerunning unrelated passed tests after a fixture-only correction. Benchmark
builds use frozen v8 and still require full qualification and native effective
configuration checks.

The longer v8 rolling run exposed one later fixture timing assertion:
`CountFullBottomMerges` required both admission and the entire merge to finish
inside `Until`'s 20s deadline, then called any failure a mass hold. The log
showed a newly appended tier and active progressing merge. v9 separates its
claims: retain 20s to observe admission, continue concurrent model checks to
quiescence under the existing suite timeout, then full model/reopen. The
focused corrected fixture passes Release (.0011s admission, .06s completion)
and ASan/UBSan (.0022s admission, 23.97s completion). This is evidence of the
misattributed timeout, not an engine speedup. Full corrected rolling coverage
is required before qualification. Engine code remains identical to v7.
