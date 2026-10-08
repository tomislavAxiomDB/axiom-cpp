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

UPDATE 2026-10-08T02:29Z: current latency/reclamation implementation is
reviewable; native candidate013003 COMPLETE PASS02:18:01Z. No live benchmark,
stop request, native, sampler, supervisor or watch. Unitinactive/dead/MainPID0;
main159230/native159266/sampler159405 gone; supervisor80891/watch46224 reaped0.
Rawroot:disk660 restored.465manifestfiles/395qualifiedsources/14libs match.
999561142-entry load377.698s; warm10757855commits/17929.651s^-1;
measurement35156138commits/19531.138s^-1, +0.3415%accepted224243/2.0231xRocks.
All40min45913993commits/19130.792s^-1, -3.0793%prior47372762; slowerwarm/load
must remain in conclusions. Current StockLevelp99=18.874ms/overallp99=8.389ms;
Paymentp99=.868ms; StockLevelmean7.367ms stilltrailsRocks6.117. EndBPE9.209751
exclfences/RSS3.54739GiB/CPU8.59985cores; FPRtarget.05, independentnegativeFPR
notmeasured. Native loaded/updated/reopened aggregate+10000relation samplesPASS.
ActiveClose.868886s, stop->join.103195s, reopen42.474980s/finalClose.858640s
(alsoactive). HOWEVER fasthealthyClose discards partial compaction progress:
reopen reclaimed841files/26708790659B, and read-only finalcatalog proves635
bucket50files/20392200545B uncommitted remain afterfinalClose. Rawfree606031839232B.
Do NOT call this a net performance win or accept the healthy-close policy yet.
Actual I/O-error cancellation/retention foundation and prior224243 scan/free
latency result remain separately qualified. Finaldelta52iej0dg20/20+finiteIO and
workload_dzi5hhhPASS; priorcorevsjpx0u1 remains61/62 with its final-layout failure
repaired/passed in delta. No repeated control/config tuning/commits.
Behavior decision pending: accept fasthealthyClose with measured discarded/repeated
work, or keep draining admitted merges and build durable streaming resume before
accepting fastClose. Existing progressive_fragments explicitly excludes inline
whole-level streaming; toggling it is unsafe and configuration remains unchanged.
A new durable producer/route/source resume protocol is distinct additional work.
AGENTS.md148-149 rejects gains moved into cleanup/recovery; ask before accepting
this measured tradeoff. Report bench/workloads/results/20261008-terminal-close.md
and packetREPORT.md include full method/costs/limits. Earlier pre-M7 latency report
remainsqualified. ParentM3-M8 incomplete; allnewchangesuncommitted,7b391e8 intact.
Earlier entries historical.

UPDATE 2026-10-08T01:57Z: representative candidate013003 still RUNNING,
same unit/main159230/native159266/sampler159405; supervisor80891/watch46224
active. Source frozen, no stop request. Load999561142 entries PASS377.698s,
2646455.843/s (5.81% slower than accepted224243 load). Loaded model sampled
10000 keys PASS. Warmup10757855commits/600s (~17929.76/s), below previous
20560.29/s; do not hide it. Measurement now616.33s/12051729commits=19553.94/s,
provisional. Heavy compaction window around measurement4min fell~7.4-8.7k/s;
recorded40s resource window13.18cores/5.579GB/sread/2.890GB/swrite. Recovered
20-21k/s; all windows retained. This is not the former near-idle stall. Final
performance, Close/reopen/actual active work, routing/memory/I/O, native model
validation and permission restoration still pending. Next keep monitoring every
40-50s through full1800smeasurement, then analyze with /tmp/axiom-compare-terminal-close.py
against224243 and retainedRocks194650. ParentM3-M8 unfinished, changesuncommitted.
Earlier entries historical.

UPDATE 2026-10-08T01:31Z: final-delta 52iej0dg PASS01:28:08Z,20/20 plus
four finite coverage and four finite data I/O retries. Prior core vsjpx0u1 remains
explicit61/62; its sole final-layout assertion repaired and passed in this delta.
Equivalent-engine workload _dzi5hhh PASS01:29:46Z: counted/timed full fixture
models/history/reopen, both production preflights, diagnostic continuation,
runner/stop safeguards. Native sources now frozen for representative candidate
/mnt/nvme1/axiom-relational-terminal-close.20261008.013003, RUNNING since01:30:12Z.
Tracked unit axiom-ycsb-eval-relational-terminal-close-013003.service;
main159230/native159266(startticks183341934)/sampler159405. Resource supervisor
session80891 and progress watch46224 must be reaped after completion. No stop
request. Raw pool unchanged, direct first2TiB nvme2n1, unique child namespace;
raw admission861535207424Bfree>=649422319505Brequired, FS547586269184Bfree.
Profile SHA bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234,
all allocator/workers/cache/FPR/geometry/memory/storage settings preserved.
999561142-entry fresh load then600swarm+1800smeasure, all windows retained,
Rocks194650 control reused without rerun. Source/headers/tests/bench/rinne frozen;
docs may update. Next monitor every40-50s, verify updated/reopened model, Close
stop/join receipts, resources/full I/O/reopen/rework and actual routing scratch;
compare against acceptedpre-M7 candidate224243 AND retainedRocks194650. Use
/tmp/axiom-compare-terminal-close.py plus analyze_relational_mixed.py; do not
claim a quiet Close proves the active-fold improvement. Qualifying logic passed,
new representative performance still pending. Changes uncommitted/7b391e8
intact, parentM3-M8 unfinished. Earlier entries historical.

UPDATE 2026-10-08T01:24Z: core vsjpx0u1 completed 61/62 PASS (full scan
112.62s). Sole failure was the known optional-close fixture requiring final
L0->L1 promotion. Replaced that layout assertion with zero memory owners and
pipeline reservations, joined compaction owners, and unchanged full reopen model.
WAL coverage publication now uses existing per-owner retry/backoff; explicit
Close wakes a foreground Flush held in its metadata publication retry. Coverage
bound clamps at the record-format exclusive maximum after rejected exhausted
reservations. Added persistent metadata-refusal test and finite retry checks.
Focused final-delta 52iej0dg RUNNING/session38893; native source frozen. Combined
qualification will retain the prior 61/62 result explicitly, not relabel it PASS.
Next finish final delta, bounded equivalent-engine workload/reopen and production
preflights, then prepare/execute a fresh 1B candidate against retained Rocks194650.
No configuration changes, production run, stop request or new commit. Measured
224243 result remains pre-M7. Parent M3-M8 remains unfinished. Earlier entries
historical.

UPDATE 2026-10-08T01:15Z: final terminal-close gatevsjpx0u1 RUNNING/session19560,
source frozen. Previous expanded coreyyzja4il completed57/59PASS; fullscan PASS,
failed durable-fragment stop boundary and physical-reader fixture's obsolete
whole-cascade assertion. Fragment boundary now observes explicit healthy stop;
error and healthy raw routing observers both retain map+actual charges until
Database destruction (included in benchmark Close). Memory observers now span
failed Shutdown too; final destruction helper proves zero route/workspace debt
after observers leave. Physical-reader/fused/concurrent-reader tests require
joined owners while retaining byte/reclaim/reopen checks. Cold Shutdown receipts
record actual stop/join timestamps, active work and retained workspace bytes.
New gate includes normal59 plus fused/reader/optional-close cases (62total).
Known next small corrections before workload qualification: older optional-close
fixture still assumes forced final L0->L1 promotion; change that implementation
assumption to zero memory owners/full reopen model. New WAL coverage publication
must use existing per-owner ordinary retry/backoff and explicit-close error wake
rather than a bare metadata I/O exception; add its held-refusal test. These are
scoped contract corrections, not resource/configuration changes. Do not edit
native sources during the active frozen gate. New performance remains unaccepted;
prior224243 latency/throughput PASS is pre-M7. No production run/stoprequest.
Next finish native gate, apply the targeted corrections, focused final lifetime/
WAL retry + workload gates, then production-scale candidate against retainedRocks.
Changes uncommitted;7b391e8 intact. ParentM3-M8 remains unfinished. Earlier entries
historical.

UPDATE 2026-10-08T01:02Z: latency/Close request remains active; no pause or stop.
Active-route failure recovery y2ygo60k PASS00:37:57Z, full12,582,912-key model,
actual route mutations before journal refusal. Core2_yjjwb9 passed46/48; only
pool + small-cache recovery failed after successful ForceFlush/_exit because
new nonempty-WAL guard was too broad (fullscan PASSED92.85s).
Correction adds durable checksummed exclusive flush coverage captured before
memory sealing from CompletedBefore; read-only bounded record validation refuses
uncovered/truncated logs and retires only fully proven logs. Gateo5wm7t8s
PASS00:56:37Z,12/12: both pool recovery regressions fixed, coverage corruption,
sequence zero/out-of-order/empty/deletes, failed sync, unfinished writer and all
small failed-close compaction/independence/memory cases pass. Replay still deferred.
Healthy active-fold stop now implemented separately from real I/O errors:
request only after final forced flush, drain submitted work/owners, preserve
sources and durable fragments, retain routing observer lifetime and actual
charges until destruction (timed Close includes destruction). Current gate
5bevovit RUNNING/session4219, streaming/durable/active-mutation held-worker tests,
including concurrent memory observation and full recovery. Not yet accepted.
Production settings unchanged. Next finish this gate, normal core/workload
regression, then representative lifecycle/performance using retained Rocks control;
measure reopen/rework costs, not merely short Close. Earlier candidate224243
PASS performance remains separately qualified pre-M7. All changes uncommitted;
7b391e8 intact. No production benchmark or stoprequest. Earlier entries historical.

UPDATE 2026-10-08T00:36Z: complete bounded M7-close gatew331yb4k PASS00:32:19Z,
9/9 including foreground Flush/Put lease drain, immutable/memory admission wake,
sticky error, WAL byte preservation/safe Open refusal, independent DB, full2.1M
key streaming data/journal + durable-fragment recovery and route/workspace debt.
Manual compaction now preserves original downstream error after terminal wake.
All production settings unchanged. Full M7/M0-M2 NOT complete; WAL entry replay,
rotation retention and WAL-own error handling remain explicit deferred gaps.
Active-overlap fixture y2ygo60k RUNNING/session92758: existing~12M crash-fixture
scale, must observe applied route mutation while producers remain active BEFORE
journal refusal. This is required lifetime coverage, not a performance run.
Next finish overlap gate then normal core/workload regression and production
scale healthy lifecycle/performance check. Prior candidate224243 performance
PASS remains pre-M7 and separately qualified. New changes uncommitted;7b391e8
baseline intact. No production benchmark/stoprequest; raw root:disk660.
Earlier entries historical.

UPDATE 2026-10-08T00:17Z: latency request remains active; user status request
was answered without stopping work. Measured candidate224243 still PASS, see
23:34Z below. Subsequent M7 error-close draft is UNCOMMITTED and not part of
that performance result. Per-DB/request retry contexts, terminal drain/error
propagation and retained partial-workspace ownership implemented. Owner gate
oydskndl PASS23:46:54; integrationc910d62_/fsbsrmwh FAIL exposed iterator reuse
and pre-existing absent WAL entry replay, not a validated recovery result.
Retention gate r4n1ez37 PASS00:14:30: /dev/full both writer modes, background
flush refusal, sticky error Close, iterator shutdown, every unpublished point
record retained in WAL, safe Open refusal without changing WAL bytes, independent
DB full model/reopen. WAL replay is explicitly deferred by plan2.2; startup now
refuses nonempty surviving logs before cleanup/new WAL, even with WAL-off.
No automatic unpublished-record recovery claim; rotation/retention and WAL-own
failure hardening remain M0-M2. Production configuration unchanged.
Current core build/fault gate m5omwyjr RUNNING, session1097; bounded correctness
fixture injects after real source-prefix retirement, separately async-pwrite and
stream-route-write, then full durable tombstone/empty-value scan recovery and
route/workspace debt drain. Candidate is not accepted until this passes.
Next verify that fragment gate, fix only evidence-backed failures, then foreground
Flush/Close error wakeup and normal core/workload regressions. Healthy active-fold
pause remains separate and unchanged; no general M7 completion claim. No live
production benchmark, no stoprequest; raw root:disk660. Commit7b391e8 intact.
Earlier entries historical.

UPDATE 2026-10-07T23:34Z: candidate224243 COMPLETE PASS, native/updated/reopened
validatorsPASS, rawroot:disk660 restored. Unitinactive/dead/MainPID0/exit0;
main17703/native17765/sampler17850 gone; resourcesupervisor73168 and watch49932
reaped0. No active benchmark or stoprequest. All frozen manifest files and
qualified engine/harness source hashes verified unchanged through completion.
~1B fresh load356.959s/2800215.155/s; warm600.004s/12336257commits=20560.295/s;
measurement1800.006s/35036505commits=19464.659/s, +5.675% priorAxiom194650,
2.0162x retainedRocks194650. All2400s47372762commits. StockLevel mean8.455->7.349ms,
p99upper33.030->18.874ms (-13.08%/-42.86%); allp99upper9.175->8.389ms (-8.57%).
Fourotherp99boundsunchanged; Deliverymean+1.91%, OrderStatus+.11%; raremaxima
forfourtypes worsened52-66ms. These remain limitations, not auniformlatencywin.
RSS3.48354GiB vs3.49072prior; mixedCPU8.70577vs8.93305cores. MixedI/O1.70355TB
reads/.535768TBwrites, increasedpercommit~7.78%/8.50%; reportincludesfullprocess
cost and differingmaintenanceoverlap. Min1s5443.91/s, nozero; min60s8722.12/s.
Close.601174275s/reopen43.839964034s/finalClose.534456200s; no producerbody
atmainclose (lastbucket49ended~30.33sbefore); do notclaim22.73->.60causally.
Global-orderquietdiagnostic8dzamn0d previouslyPASS.472/.425s vs.646/.641s.
Candidateclose scratch38.83MB fits170.17MB allowance; configfixedthroughout.
Finalroutes1360904529/1535028176B/9.02358BPEexcl fences; zero snapshots/duplicates/
stale/obsolete/reclaimerrors. NegativeFPRnotmeasured; target5%unchanged.
Report bench/workloads/results/20261007-latency-close.md and SVG; packetREPORT.md,
latency-comparison.json/mixed-analysis.json/timeline/telemetry withanalysismanifest.
Current improvements uncommitted; committedbaseline7b391e8 remainsintact.
Currentrequest's measured bounded-scan/quiet-teardown improvements and scoped
reclamation verified; M3-M8 parent NOTcomplete. Remainingactive-fold terminal
pause and M7persistentENOSPC/cancellation need a durablepartial-publication,
perDB/requestdrain/error protocol, notnaiveearlyreturn. Reopenoutsidepass.
Next parentwork is that protocol and unfinishedM8CAPI/shim/micro matrix; consult
io-error-cancel-decision.md and latestlatency-close-decision.md before edits.
Earlierentries historical.

UPDATE 2026-10-07T23:18Z: candidate224243 RUNNING unchangedidentities/config.
Measurement1116.46s/22105732commits=19799.92/s, recent19641.81/s; warmup
12336257commits. Fullmeasurement1800s and updated/reopen checks stillpending.
Progress49932/resource73168 active, main17703/native17765/startticks182337518.
No stoprequest applies. Analysis-only helper /tmp/axiom-compare-latency.py is
ready to derive allfive-type/all-attempt latencies, nativeRSS and sampledCPU,
I/O/route stats and minima from the completed candidate/baseline/control.
Run only after comparisonPASS; frozen analyzer also needs to run with60swindow.
Next complete remaining~11.5minmeasurement plus lifecycle, drain/restore,
fill reviewable report bench/workloads/results/20261007-latency-close.md.
Quietteardown27-34%better remains diagnostic; no claim activecompactioncostgone.
New implementation uncommitted, baseline7b391e8 intact. ParentM3-M8/M7unresolved.
Earlierentries historical.

UPDATE 2026-10-07T23:09Z: candidate224243 RUNNING healthy. Mixedwarmup
completed12336257commits/600s~20560.4/s. At595.32smeasurement11486448commits,
19294.52/s cumulative, recent19843.09/s. Early32smeasurement7891.9/s overlaps
bucket56producer (45s active atcheck), nearbyI/O5.81GB/sread3.01GB/swrite;
rate recovered~20-21k/s. Minimumone-second5443.91/s, nozerointervals through
1005samples; finalslowwindowanalysispending. Exactidentitiesunchanged
main17703/native17765/startticks182337518/sampler17850. No stoprequest applies.
Sources/config frozen, progress49932/resource73168 active. Next finish remaining
~20minmeasurement, exactmodel/reopen/drain and resource/performance comparison.
Reviewable report bench/workloads/results/20261007-latency-close.md has completed
diagnostic/test facts and explicitlypending representative acceptance. Main
active-compaction Close and M7error/cancel remain separate unresolved work.
Earlierentries historical.

UPDATE 2026-10-07T22:57Z: candidate224243 stillRUNNING, exactidentitiesunchanged.
Fresh999561142-entry load356.958693041s=2800215.155/s, loadflush.185887741s,
initialstatevalidationPASS. Mixedwarmup476.13s/9824802commits=20634.8/s,
recent40s20839.4/s, provisional. Slowwindow~430s16.1k/s overlapped33.59s
bucket51 producer plus smaller completedcompactions; recordedI/O1.35GB/sread,
.563GB/swrite over nearby40s. Keep allwarmup/slowwindows. No nativefailure.
Full600s+1800s acceptance stillpending; no engine/harness/config changes.
Progresswatch49932/resourcesupervisor73168 remaintracked; originalPID17765,
startticks182337518. No stoprequest applies. Next complete measurement,
model/reopen/drain/permissions, compare latency and total system throughput to
baseline Axiom194650 and retainedRocks194650. Earlierentries historical.

UPDATE 2026-10-07T22:43Z: global-order Close diagnostic8dzamn0d PASS,
Close .472477597s/final .424744074s versus baseline .646019240/.641273852s;
reopen41.96348296s, all3state checksPASS, permissionrestorePASS. Main17131/
native17155/sampler17459 gone; unitinactive/dead/MainPID0/exit0; watch77212reaped0.
Scratch32440320B fits168936575B allowance for1351492607entries/1351680handles.
This diagnostic improvement does not remove active-compaction close cost.
Fresh representative candidate RUNNING:
/mnt/nvme1/axiom-relational-mixed-latency.20261007.224243
unit axiom-ycsb-eval-relational-latency-candidate-224243.service,
started2026-10-07T22:42:49Z; main17703/native17765/startticks182337518;
sampler17850, resource supervisor execsession73168, progresswatch49932.
No stop request applies. Exactly999561142entries,16mixedcallers,
600swarm+1800smeasurement, profilebcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234.
Raw /dev/nvme2n1 first2TiB; original logical root preserved, unique childnamespace.
Reuses PASS Rocks194650 control with explicit provenance; no Rocks run launched.
Engine/harness sources frozen until native/samplers drain. Next monitor fullrun,
validate/report latency/throughput/slowwindows/resources/lifecycle, then continue
unresolved active-compaction Close and M7operational work. New changes uncommitted;
7b391e8 committed baseline. Earlier entries historical.

UPDATE 2026-10-07T22:41Z: workload gatefednf14m PASS both engine mixed
models/histories/reopen, production preflights, runner/stop/validation checks,
Axiom continuation. Global terminal ordering diagnostic RUNNING:
/mnt/nvme1/axiom-close-latency-candidate.20261007.8dzamn0d
unit axiom-ycsb-eval-close-latency-candidate-224040.service; exact main/native
PID/startticks in tracked-service.status/profile-status.json. Watchsession77212.
No stop request applies. Existing ~1B DB only, latest wwy55r57 counters bound,
one-second diagnostic traffic; no resource setting changes. Engine/harness
sources frozen until native and samplers drain. Next compare close/finalClose
with .646/.641s baseline, then representative fresh Axiom600s+1800s arm using
retained Rocks194650 control. Rejected segment-local candidate remains rejected.
Baseline7b391e8 committed; new changes uncommitted. Earlier entries historical.

UPDATE 2026-10-07T22:39Z: core gate190saeyj PASS all27checks in121.64s;
full database_scan91.36s passed. Workload gate RUNNING
/mnt/nvme1/axiom-latency-workload-gate.20261007.fednf14m, execsession8801.
No native representative benchmark active. Next global terminal-free Close
diagnostic uses wwy55r57 as prior (exact counters/history); then representative
~1B Axiom sustained mixed arm with the retained completed Rocks194650 control.
All engine and benchmark resource settings preserved. Current changes uncommitted;
7b391e8 remains the committed baseline. Earlier entries below are historical.

UPDATE 2026-10-07T22:36Z: no live native benchmark. The segment-local Close
candidate is REJECTED: wwy55r57 PASS models/reopen, Close .687/final .671s
versus .646/.641s profile baseline. Earlier 2ipw15k5 failed duration preflight
before Open; no measured result. Last continuation wwy55r57 has new_orders
21273948, payments20319772, payment_cents5079621474814, delivered_orders1889961;
ordinal_base47799792. Bind further continuation to its diagnostic.jsonl.
Revised candidate orders all exclusively owned routing buffers at terminal
teardown; snapshots physical keys once, clears owning chunk before ordinary
hfree, preserves shared stores/unfinished migrations and pin/grace semantics.
Page-rounded scratch must fit existing one-bit-per-entry transient allowance;
otherwise unchanged fallback. No configuration changes. New code uncommitted.
Core qualification RUNNING /mnt/nvme1/axiom-latency-core-gate.20261007.190saeyj,
exec session33044. Next workload qualification, one ~1B Close diagnostic, then
fresh full Axiom sustained comparison using retained Rocks194650 control.
Bounded scan-before-heap/refill correction remains; previous correctness gates
passed, representative performance unverified. Active-compaction Close cost and
M7 ENOSPC/cancellation protocol still unresolved; M3-M8 parent remains active.
Old entries below are historical.

UPDATE 2026-10-07T22:25Z: latency work active; baseline commit 7b391e8 intact,
new work uncommitted. Reclaimed 676740464640B raw plus 162440600924B completed
Rocks SSTs, evidence retained and packets explicitly marked nonreopenable.
Generated perf cache moved intact to NVME1, original path symlink preserved;
root free restored from86MB to3.58GB. No engine configuration changes.
Continuation profile aa4xwboc PASS:16 callers,2357502 commits/120s diagnostic,
state/reopen PASS. CPU107546 caller samples: StockLevel57992, order-index18821,
large additional bounded-tail heap/comparison work. Middle12s offCPU94.263
caller-seconds:point reads72.733,scan reads19.995,runnable.033; no lostrecords,
11 boundary unmatched switchins. Full decision docs/production/latency-close-decision.md.
Close baseline22.732s mainly already-claimed85GB optional fold (20.86s overlap);
idle diagnosticClose.646/final.641s, mostly routing frees/copy/decommit. Reopen
accepted/outside pass. Implemented bounds before tail heap selection AND refills,
plus physical-allocation-order frees within retired chunk segments (existing
hfree/pin/grace/accounting preserved; stackworkspace derived from segment).
New fixture exposed fresh legacy Open ENOENT layout-marker bug; guard corrected,
othererrors and incompatible-layout rejection remain. Corev117grce26checksPASS;
resumebsih9bnaPASS bounds/defaultOpen/options, binds prior sourcehashes. Workload
6qh9f4g7PASS both mixedmodels/histories/reopen/preflights plus continuation.
Close candidate diagnostic RUNNING, packet
/mnt/nvme1/axiom-close-latency-candidate.20261007.2ipw15k5
unit axiom-ycsb-eval-close-latency-candidate-222441.service;
read tracked-service.status for exact main/native identity.
No stop request applies. Minimal counted traffic on latest mixed DB; prior totals
bound to aa4xwboc/diagnostic.jsonl, freshHistory ordinals. Keep teardown only if
measured improved; otherwise reject only that candidate. Next finish lifecycle/
raw restoration; prepare and launch fresh~1B Axiom600s warm+1800smeasurement,
using existing completed Rocks194650 control, no rerun. Preparer script
/tmp/axiom-prepare-latency-candidate.py. Parent M3-M8 and M7 ENOSPC/cancel/M8
bindings still unfinished. No engine/harness edits during live native jobs.
Earlier entries historical.

UPDATE 2026-10-07T22:01Z: current user request is reclaim more space and measure/
improve transaction latency and Close. Reopen reconstruction accepted/outside pass.
Committed baseline7b391e8 remains intact; current diagnostic changes uncommitted.
Raw reclamation b6nnid8u PASS:4superseded relational SST populations,
676740464640B reclaimed; free1100699664384B. Allothercatalog nodes/extents
identical; evidence preserved; retired packets markednonreopenable. Additional
Rocks mixed control SST retirement7g1hj_n4 PASS162440600924B, allotherfiles/
evidence unchanged; its completed performance control remains valid.
Existing baseline Close trace: about20.86of22.73s in already-claimed optional
bucket49 producer body, tier2->3,85GBpayload, total35.04s. About51GBreads/
27.5GBwrites during Close; no evidence slowfsync. Do not abandon inline route
mutation. Decision record docs/production/latency-close-decision.md.
Mixed continuation diagnostic RUNNING:
/mnt/nvme1/axiom-mixed-latency-profile.20261007.aa4xwboc
user unit axiom-ycsb-eval-relational-latency-215941.service,
main4175316/native4175343/startticks182078376, sampler4175373,
watch execsession65586. No stop request applies. Same16callers/weights/seed,
allengine production settings unchanged; explicit120sdiagnostic only, not
performance acceptance. Reuses latest mixed DB and exact prior counters;
ordinalbase45384880 avoids History overwrite. Open41.483s/pre-modelPASS.
Qualification i53j9stb/status-resumed.json PASS: repeatedcontinuations/full
histories/models/reopen and prior/configurationguards; perfCPU/sched capture.
Initial decode ownership/event-name assertion failure resolved fromsamecapture;
no recapture. Engine/harness frozen while live. Next finish capture/models/
reopen/drain/permissions, decode all CPU plus middle10% scheduler interval,
identify common costs and implement evidence-backed correction; qualify and
representative Axiom comparison against retained Rocks control. Parent M3-M8,
M7error/cancel and M8bindings still unfinished. Oldentries historical.

UPDATE 2026-10-07T21:33Z: sustained mixed comparison COMPLETE PASS at21:27:38Z.
Packet /mnt/nvme1/axiom-relational-mixed-progress.20261007.194650.
Axiom measurement33,154,844commits/1800.007s=18,419.281/s; Rocks
17,377,688/1800.027s=9,654.128/s; ratio1.907918. Warmup retained:
19,561.540vs10,725.184/s. All2400s44,891,878vs23,812,856commits.
Both native/model/updated/reopened validators, calibrations and raw restore PASS.
Unit axiom-ycsb-eval-relational-mixed-progress-194650.service inactive/dead,
MainPID0/exit0, tracked-serviceEXITED; runner4157642, native4157678/4170206,
supervisor4158017 and samplers4158018/4170255 all gone. Watch69466 reaped0.
No active run, no pending stop request. Old185142 stop never applies elsewhere.
Profile SHA bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234
unchanged. Full report bench/workloads/results/20261007-relational-mixed.md;
read-only reproduction bench/workloads/analyze_relational_mixed.py.
Specific staging dependency fixed: real owner77 drained285GB in59.4525s;
slowest full sampled second5594.936/s, rolling minute8367.548/s, nozero sample.
Remaining measured gaps: StockLevel mean8.455vs6.117ms, overall p99upper
9.175vs7.733ms, close22.732vs0.151s, reopen43.537vs0.541s. Peak RSS
3.491vs5.604GiB; mixed CPU8.933vs3.654cores. Different end histories.
Current user request: commit the current implementation and explain measured
latency/lifecycle gaps. No new representative run or configuration change.
Parent M3-M8 remains unfinished: common causes across below-Rocks phases,
M7 persistent-ENOSPC Close and operability, M8 C API/shim/micro suite. The
storage cancellation boundary/ownership record is io-error-cancel-decision.md;
never implement naive early return across already-authoritative route mutation.
Earlier entries are historical. Retain all evidence and original raw root.

UPDATE 2026-10-07T21:10Z: mixed-progress194650 pair still RUNNING, Rocks
measurement 14min complete:14,712,175 total commits/recent9,980/s. Same exact
unit/main/native identities and unchanged profile as20:51 entry. Axiom remains
complete PASS (44,891,878 total; measurement18,419.281/s; specific engine-level
staging dependency exercised/resolved). Watch69466; adaptive polling records
last commentary in functions store mixedLastCommentMs. No stop request applies.
Next finish Rocks full2400s window (approximately21:25:47Z), models, reopen,
calibration-after and lifecycle drain, then full aggregate/resource report.
No engine/harness edits or builds while pair is live.
Documentation added: docs/user_guide.md and docs/operations.md; current-key lock
contract corrected in docs/production/transactions.md. M7 next-action record
is docs/production/io-error-cancel-decision.md: old graph ENOSPC hangs inside
async-pwrite/stream-route-write retry loops; changing outer compaction handler
alone cannot help. Existing cancellation only supports exact-transfer alias-
closed rollback, not inline/seal-frontier route mutation. Shared writer pool
must not be stopped to cancel one DB. Preserve route authority, durability and
buffer/permit drain; no naive early-return or retry-timeout workaround.
Parent M3-M8/common below-Rocks causes/M7-M8 still unfinished. Earlier entries
historical; old185142 stop request never applies to this replacement.

UPDATE 2026-10-07T20:51Z: matching Rocks mixed control RUNNING in packet
/mnt/nvme1/axiom-relational-mixed-progress.20261007.194650.
User unit axiom-ycsb-eval-relational-mixed-progress-194650.service,
runner4157642; Rocks native4170206/startticks181580805, sampler4170255,
supervisor4158017, watch session69466. No stop request applies.
Calibration-before PASS; Rocks load 999,561,142 records in538.273008s
(1,856,978.016/s), loaded model PASS. Mixed begin1816349142143721ns,
warm end1816949142143721ns, measurement end1818749142143721ns
(approximately21:25:47Z). At320s:3,597,339 commits/recent10,623/s.
Axiom arm complete PASS as below. Both production profile hashes unchanged.
No engine/harness edits or builds during pair. Planned user_guide.md and
operations.md now describe implemented APIs and explicit unimplemented/error
limits; transaction contract corrected to current actual-key locks.
Next finish full Rocks warmup/measurement, models/reopen/calibration-after,
compare total throughput, all intervals, per-type latency/resources/lifecycle,
and update reports. Parent M3-M8/common below-Rocks causes/M7-M8 remain open.
Earlier entries are historical.

UPDATE 2026-10-07T20:36Z: Axiom sustained mixed 1B arm PASS at 20:35:13Z,
including updated-state and reopened relation/counter validation. All 2400s
retained: warmup 11,737,034 commits at 19,561.540/s; measurement 33,154,844
commits at 18,419.281/s; total 44,891,878 at 18,704.888/s. Slowest rolling
minute 8,367.548/s; slowest full sampled second 5,594.936/s; no zero-commit
sample interval. Max attempted transaction latency 218.572ms warmup / 92.335ms
measurement. Specific engine-level staging ownership fix exercised in the live
owner77 merge (59.4525s), with exact-owner regression gate186 already PASS.
Close 22.731852s; reopen 43.537071s; final close 0.705051s; peak RSS 3,660,288KiB.
Raw permission restoration PASS. Evidence in staging-progress-proof.json,
stall-progress-analysis.json and mixed-analysis.json in packet
/mnt/nvme1/axiom-relational-mixed-progress.20261007.194650.
Pair still RUNNING: calibration-before now active; matching Rocks load/mixed/
models/reopen/calibration-after pending. Unit remains
axiom-ycsb-eval-relational-mixed-progress-194650.service, main4157642.
Axiom native4157678 has exited; supervisor4158017 will sample Rocks automatically.
Watch session69466. No stop request applies. Production configuration unchanged;
no engine/harness edits or builds during pair. Next finish matching control,
compare total throughput first, warmup and all rolling windows, per-type latency,
resources and lifecycle; update report. Parent M3-M8, common causes across all
below-Rocks phases, M7 ENOSPC Close and remaining M7/M8 remain unfinished.
Earlier entries are historical.

UPDATE 2026-10-07T20:14Z: mixed-progress194650 still RUNNING, Axiom halfway
through2400s mixed window; ~22.47Mcommits/recent19.03k/s. Production required
staging path EXERCISED: required tier1 incoming growth waited on owner77;
optional source-tier3->4 merge processed285217181696payload bytes in59.4525s,
233staging-dependency-samples,101required-staging-admits, terminalshare1/rate
unlimited. CPU~13.4cores/read~5.9GB/s/write~3.0GB/s during overlap, not old
near-idle21tx/s condition. Latest40s rate recovered19.5k then19.0k. Preserve
staging-progress-proof.json/logs, warmup/measurement lows and cleanup. This is
live progress evidence, not a final Rocks comparison/performance acceptance.
Exactidentity unitaxiom-ycsb-eval-relational-mixed-progress-194650.service,
main4157642/native4157678/startticks181285601, supervisor4158017/sampler4158018,
watchsession69466. No stop request applies; old19:34:58 request onlymixed185142.
Next finish full pair, models/reopen/rawrestore and Rocks calibrations/run,
compare total/per-type/rolling/latency/resources/cleanup. Noengine/harness edits
or builds during the pair. ParentM3-M8/common ALL-sub-Rocks causes/ENOSPC Close
and remainingM7/M8 unfinished. Earlier entries historical.

UPDATE 2026-10-07T19:47:29Z: replacement sustained mixed1B pair RUNNING,
/mnt/nvme1/axiom-relational-mixed-progress.20261007.194650, user unit
axiom-ycsb-eval-relational-mixed-progress-194650.service, main4157642; fresh namespace and423frozenfiles.
No stop request against this replacement. Old19:34:58Z stop applies ONLY to
mixed185142, which is STOPPED/nativegone/rawrestorePASS/diagnostic-only.
Gate186q0atj5ye PASS55 including real staging-owner progress/isolation/expiry;
187lqa730mr PASSboth graph/relational models/reopens/preflights;
18847zacrth PASSboth mixedcounted/timedmodels/history/reopen/preflights,
20runner+6stop+5validatorchecks. Source and binaries frozen after qualification.
Production profile SHA bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234 unchanged.
Same16continuous callers, attemptedweights45/43/4/4/4,600swarm+1800smeasurement;
64KiB cache floor/pipeline sharingON. TPC-C-style, not compliant.
Fix: only live routing migration owner which refused required work inherits
byte/concurrency/range progress; exact epoch+modified level, no extra capacity
or item state, unchanged publication/reclamation. New logs report
required-staging-admits and staging-dependency-samples. Stop handler now forwards
guarded signal to owned Popen native and drains before restoring permissions.
Rawretiremento8vq97ku PASS4658stopped-child SSTs/287937921024B, allothercatalog
entries/extents identical, permissions unchanged, originalroot/evidence intact.
Rawfree654553645056B>649422319505Badmission; filesystem570739216384B>400GiB.
Next monitor load/warmup/measurement, including poor windows, both models,
close/reopen/rawrestoration and matchingRocks calibration/run. Noengine/harness
edits/builds while measured. ParentM3-M8/common ALL-sub-Rocks causes/M7ENOSPC
Close/remainingM7-M8 unfinished; a passed subtask does not finish it.

UPDATE 2026-10-07T19:35:19Z: mixed185142 STOPPED by exact guarded request
19:34:58Z, unit/main/native/startticks matched. KillMode=mixed initially
signaled only runner; pidfd-bound native SIGTERM drained its exact child.
Guardexit0, unitfailed/MainPID0, both native/runner and telemetry exited,
raw permissions restored root:disk660 PASS. Retain all evidence; not a valid
completed comparison, no matching Rocks mixed result yet. Do not apply this
stop request to any replacement. Prior19:29 decision to finish was superseded.

Owner-specific required-progress correction now implemented: record only an
actual required staging refusal, compare exact monotonic ownership epoch and
modified routing level, bypass both byte/concurrency and range admission for
that owner until it releases staging. No route authority, publication,
retirement, resource capacity or production settings changed. New real-owned
migration test holds zero-rate producers, proves owner-only overlapping I/O
permits, drain, expiry on same-level reincarnation and route conservation.
Gate186q0atj5ye currently running focused55checks; new regression PASS. Stop
handler also forwards guarded signal to its owned Popen child before permission
restoration, with mocked lifecycle regression in next native/runner gate.
Next finish gates186/187/188, retire only stopped diagnostic child's SST
payload via qualified catalog-preserving helper, freeze a fresh mixed pair and
execute both engines unchanged. Do not broaden into unrelated audits. Parent
M3-M8/common ALL-sub-Rocks causes/M7-M8 and ENOSPC Close remain unfinished.

UPDATE 2026-10-07T19:29Z: mixed185142 still RUNNING with severe owner-progress
throttling, not normal steady performance. Around790s Axiom falls to~21tx/s;
CPU~.07cores and ~13MB/s reads/~7MB/s writes reject ordinary saturation.
Required tier1 incoming-growth waits on staging owner74; deeper optional merge
share0/rate~25.8MB/s, writepressure200 with flushqueue0/immutables0. Fifteen
callers wait batch preparation. Dependency is outside tier-feeder slack model.
Read-only GDB captures retained in packet and diagnostic-receipt.json; Axiom
performance is contaminated and must be labeled diagnostic. No live settings
or state overridden. Exact unit/main/native/startticks unchanged below.
Decision: finish full fixed-duration pair and retain all poor intervals, then
implement owner-epoch/routing-level scoped progress inheritance with real
staging/concurrency regression coverage. No edits/builds while either arm is
live. Matching Rocks control still pending, automatically follows Axiom.
Parent M3-M8/common ALL-sub-Rocks causes/M7-M8 unfinished; not complete.

UPDATE 2026-10-07T18:52:14Z: sustained relational mixed1B pair RUNNING,
/mnt/nvme1/axiom-relational-mixed.20261007.185142, user unit
axiom-ycsb-eval-relational-mixed-185142.service, main4114370/native4114404/
startticks180954224. No stop request.415files frozen from gate1853lbnnnzb.
User requested sustained mixed traffic with warmup fully recorded. New protocol:
same five transaction definitions,16continuous callers, weights45/43/4/4/4,
600s warmup +1800s measurement,1s per-type cumulative counters/latency/physical I/O.
No flush/restart at boundary. Existing engine profile SHA
bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234 unchanged;
Axiom cache floor64KiB with pipeline sharing ON. Fresh matching Rocks mixed
control authorized by new workload request; old60s single-type controls do not
represent it. TPC-C-style, not compliant; existing single-district Delivery.
No engine/harness edits/builds until both arms, model/reopen and permissions drain.
Read-only telemetry supervisor binds each native PID/startticks independently.

Service feedback correction implemented and gated: perDB actual point/scan
physical-I/O ns/ops are always recorded, including production instrumentationOFF;
cache hits excluded, admission waits excluded. ScanFoldPolicy observes these
instead of instrumentation-gated process-global counters. No thresholds/settings
changed. Baseline deterministic FAIL in both compile modes; coregate181PASS51,
semantic179PASSboth models/reopens/preflights, snapshot180PASSnamespace+6cases.
No representative performance acceptance yet. Light read-service property adds
constant-time sampling without full routing-memory walks.

Mixed qualification: normal mix counted fixtures and read-heavy timed fixtures
PASSboth engines, exact stored totals/history/reopen;185PASS19runner+6stop+
5validator guards, reuses unchanged184nativePASS with hashed provenance.182
history checker failed because it used a terminated empty tuple as prefix; fixed
to true table prefix.183normal countedPASSboth; tiny timed Rocks fixture reached
its existing8MiB WBM stall (production WBMoff), timed fixture now read-heavy.
184wrapper failed only by invoking argparse-based test_snapshot_profile as a
unittest module; native evidence retained, corrected185does not rerun it.

Rawretirement6j7f63ny PASS18:48:33: only completed superseded relationalsharedread
38566a24's2734SSTs/169111191552allocated bytes; every other catalog node/extent
identical, permissions unchanged. Filesystem retirementm77ybcxi PASS18:48:48:
completed preparedl52_2832 Rocks1087SSTs/141726485442bytes only; both original
failed and resumedPASScontrol receipts/results/source remain byte-identical.
Both DBpayloads non-reopenable; original snapshot root always intact. Rawfree
675831349248B exceeds649422319505B admission (prior observed high-water +extra
entry-growth estimate using both prior peak single-type rates over2400s;
conservative experiment estimate, not general bound). Filesystemfree571GB>400GiB.

Prior short Delivery phase overlaps49.171s optional tier2->3 bucket51 merge
(205470793728workbytes),~82%of its60s;5s rates fall from15.3k to3.0k then recover
12.8k. This supports compaction timing sensitivity; does not explain every
Payment gap. All short candidate sources/results/analyses retained. Parent
M3-M8 semantic proof/comparisons, COMMON causes across ALL sub-Rocks phases,
Payment/graphadj10 gaps, regression guards, ENOSPC Close hang and remainingM7/M8
remain unfinished. Next monitor full mixed pair through load/warmup/measurement,
model/reopen/raw restoration and both calibrations; compare total/per-type and
rolling rates/latencies, maintenance/cache/memory/cleanup. Do not infer steady
state solely from elapsed time. Previous entries below are historical.

UPDATE 2026-10-07T17:59Z: NO LIVE BENCHMARK. Relational sharedread38566a24 functionalPASS, permissionrestorePASS, unitinactive/MainPID0/exit0; sampler22039reaped. Combined performance FAILED: load2.654M,new-order25.963k,Payment62.103k,OrderStatus79.898k,Delivery6.767k,StockLevel8.784k; /Rocks1.416/1.866/.792/4.435/.746/3.480. Fullanalysis/report retained. Delivery regresses44.1% versus scanproof and overlaps114.278GB writes; broadfalse-probes15.020/attempt versus1.263prior, actualpointpages5.469versus3.275. Graphsharedreadca20d3fc also failed long-scan/load guards. Neither accepted.

Decision: production policy service feedback is compiled away and process-global when enabled. Next reproduce in existing real-SST accounting fixture with AXIOM_INSTRUMENT=0, then wire perDB actualpoint/scanservicecompletions with unchanged profile, instrumentation flags and policy thresholds. Baseline backup path recorded in /tmp/axiom-policy-service-before-path. No new profiler/control. Parent common causes across ALL below-Rocks phases, Delivery regression, Payment latency/adj10 gap, M7/M8 remain unfinished. Prior entries historical.

# Active semantics implementation

UPDATE 2026-10-07T17:46:51Z: relational shared-read1B RUNNING, /mnt/nvme1/axiom-relational-sharedread.20261007.38566a24, unit axiom-ycsb-eval-relational-sharedread-38566a24.service, main4067446/native4067479/startticks180561318.421 files frozen from gate1764fl3ivf0; unchanged production settings,16modifying/96read-only callers and retained preparedl52_2832 Rocks, no new control. No stop request. No engine/harness edits/builds during measured run. Read-only sampler binds native. Permissions resumption: ordinary sandbox startup fails RTM_NEWADDR; approved escalated execution works. Cleanupjiuzd_7o resumed only after current catalog proved byte-identical to before interruption and helper log absent. receipt-resumed.json PASS17:46:33Z,2822 completed scanproof SST payloads/170270916608B retired, all other catalog nodes/extents identical, raw permissions unchanged, all evidence preserved. Rawfree521931849728B exceeds prior481130708992B admission; filesystem430269911040B exceeds400GiB gate. Original snapshot root preserved.

Graph sharedreadca20d3fc completed functional PASS16:35:14Z/rawrestorePASS/unitinactive/MainPID0/exit0; sampler67510 reaped. Rates/s load2765024.477,vertex796243.689,adj10 214289.452,trav10 142765.778,adj100 59498.214,trav100 16868.523. /iterator .890/.993/1.429/.994/.405/.755; /Rocks1.403/1.804/.877/3.552/.633/3.725. Close2.279220s/reopen32.040898s/finalclose1.475241s,HWM2933808KiB. All model checks pass; overall performance guard FAILED and candidate remains unaccepted. Longscan slowdown overlaps sustained compaction (~4.34GB/s reads+1.36GB/s writes in observed interior). Full graph-shared-read-analysis.json and frozen source/config/output preserved.

Next finish all relational phases/models/reopen/resources, compare against both keyindex and scanproof plus Rocks. Select correction across shared read-I/O, maintenance/fanout and scheduling dependencies from existing graph/Payment/Delivery profiles; no further broad capture. Read-only review identified existing exact immutable_memtable_sets_ zero-list guard (not implemented), and instrumentation-gated ScanFoldPolicy service observations (causal effect on paced jobs not established). Do not turn either into an accepted claim without tests/representative evidence. Parent ALL-sub-Rocks/common causes, regression guards, Payment/adj10, M7/M8 remain unfinished. Previous entries historical.

UPDATE 2026-10-07T16:23:32Z: graph shared-read1B RUNNING, /mnt/nvme1/axiom-graph-sharedread.20261007.ca20d3fc, unit axiom-ycsb-eval-graph-sharedread-ca20d3fc.service, main4055744/native4055779/startticks180061485.421 files frozen from gate1764fl3ivf0; unchanged production settings and retained Rocks graphtefj7, no new control. No stop request. No engine/harness edits/builds during measured run. Read-only resource sampler binds native identity. Scoped retirement5_68psax PASS16:22:43Z: rejected localreadzo4kkz9_2827 SST payloads/170269868032B only; all other catalog nodes/extents identical, raw permissions unchanged, original root/evidence preserved. Raw free523456479232B exceeds prior481130708992B admission; filesystem430566457344B exceeds unchanged400GiB gate. Next monitor all five reads/load/validation/reopen/resources, compare all phases to retained graph0mchdqte and Rocks, then relational guard. Parent common causes, below-Rocks gaps, regression and M7/M8 remain open. Previous entries historical.

UPDATE 2026-10-07T16:23Z: NO LIVE BENCHMARK. Graph all-phase decoder completed PASS16:04:29Z (session47433 reaped): 627161 CPU samples, scheduler waits from middle10% of each phase, 0 lost records, 0 negative paired waits; trace reported3327 out-of-order events. Read I/O dominates off-CPU time in vertex/adj10/trav10/adj100 (99.46/98.87/82.41/96.30%); trav10033.86% plus metadata/allocator locks. Thread-time aggregates are not critical-path seconds. Settled four-run diagnostic geometry explains a major comparability difference from maintenance-heavy original scans, not a universally isolated cause. Payment recent slower result has fewer read/write bytes, so maintenance alone does not explain all regressions. Full reports/evidence retained.

Shared-path candidate now implemented: ReadScanPages serves fully cached pages before FD shard acquisition; ResolveReadCandidates uses published_max_seq from pinned metadata instead of allocator scheduling state and avoids compacting_mutex for already resolved candidates. No capacities/configuration changes. Deterministic before/after tests hold each irrelevant lock and prove independent reads complete; byte/sequence correctness retained. Baseline tests failed on all three waits; after tests pass. Backups ebzmd2zi (scan) and r_t5c93n (resolver), exact incremental evidence in /tmp/axiom-{cache-first,resolve}-{before,after}-*.log. Gate175s0n84rif PASS47 focused tests16:18:30Z; gate1764fl3ivf0 PASS both-engine graph/relational models/reopens/exact production preflights16:19:39Z; gate177eda0puhk PASS namespace isolation/six snapshot models/separate reopens/production preflight16:20:36Z. Session11924 reaped. No performance acceptance claimed yet.

Next executable action: retire only completed rejected localreadzo4kkz9_ direct-child SST payloads with existing qualified helper/catalog preservation receipt, freeze gate176 candidate, run graph and relational1B against retained controls with all-phase/cleanup/resource regression guards. Raw free353456095232B currently below prior conservative481130708992B admission estimate; filesystem430766841856B narrowly above unchanged400GiB gate. Preserve original snapshot root, all traces/source/logs/results, existing controls; no new control/config changes. No stop request. Parent ALL-sub-Rocks/common-causes investigation, Payment/adj10 gaps, relational regression and M7/M8 remain open. Previous entries historical.

UPDATE 2026-10-07T15:49Z: graph common-profile aqo5jjbi full PASS15:48:56Z including raw restoration; native completed all five reads/three validations/reopen by15:39Z, perf finalized its66.03GB scheduler trace afterward. Unitinactive/MainPID0/exit0; sampler1329 reaped. No live benchmark/stop. CPU/wait decoding now running under global flock (script /tmp/axiom-decode-graph-profile.py): all-phase CPU samples, middle10% of each phase for scheduler attribution; full trace retained. Question remains shared I/O vs scan/run processing vs transaction-only bookkeeping. No new control/config changes.

Graph diagnostic rates/s: vertex791594.986,adj10 337370.210,trav10 158627.176,adj100 150935.059,trav100 21359.792. All phases stable4runs [0,1,1,0,2]. Short adjacency4.000run consultations/4.408decodedpages/1.408rounds perrequest versus original14.175/13.678/1.406; originalphase120387743744B writes and276702814208B reads, continuation36864B writes and117858062336Breads while2.25xmorequeries. Continuation is diagnostic, not fresh-load acceptance; geometry and later point-bound source differ. Shortscan interior~14CPUcores,480kphysicalreads/s; longscan~22.48cores/3.10GB/s. Resource-comparison.json preserves allphase quantities; diskstats timing invalidated on any decreasing counter. Payment recent guard still slower despite fewer bytes, so compaction traffic alone is not universal explanation. Existing Payment/Delivery read and key bookkeeping profiles retained; parent bottleneck/regression/M7/M8 work remains unfinished. Previous entries historical.


UPDATE 2026-10-07T15:34Z: graph ALL-read CPU/scheduler diagnostic RUNNING, /mnt/nvme1/axiom-graph-common-profile.20261007.aqo5jjbi, unit axiom-ycsb-eval-graph-common-profile-aqo5jjbi.service/main4018234/native4018266/startticks179758640, started15:33:04Z. No stop request. Reuses completed graph0mchdqte1B child, exact five workload loops/96callers/60seconds/production profile; diagnostic rates are not fresh-load acceptance.405frozen files. Small fixture gate5s350s0l native/model/reopen and incomplete-prior/dimension/config/missing-DB rejection checks PASS; decode ownership/event-name issues corrected without workload rerun, status-resumed.json binds original FAIL receipt.123CPU/53131scheduler events,0lost, ReadWorkload stacks verified. Production preflight exact equality. Read-only sampler bound to native. No engine/harness edits/builds during capture. Next finish all five phases, validate/reopen/restore, attribute CPU/offCPU and geometry against existing Payment/Delivery evidence. Parent shared causes and relational regression guards remain unfinished. Prior entries historical.


UPDATE 2026-10-07T15:29Z: NO LIVE BENCHMARK. Local estimator zo4kkz9_ completed functional PASS15:13:37Z, raw restoration PASS, inactive/MainPID0/exit0; sampler10429 reaped. Rates/s: load2734273.865, NewOrder24167.383, Payment62673.327, OrderStatus76546.059, Delivery14309.041, StockLevel7756.043. Relative to keyindex .906/.926/.924/.947/1.129/.756; relative to Rocks1.458/1.737/.799/4.249/1.578/3.072. Close.645315s/reopen31.660408s/finalclose.550450s, HWM3024148KiB. StockLevel overlapped maintenance (116434325504B reads/38219337728B writes), unlike prior steady phases; this does not isolate an estimator defect. Overall guard failed, candidate not retained. Analysis/source/output preserved in packet. Exactly database_scan.cpp, test_database_scan.cpp, root CMakeLists restored15:19:45 from scanproof2osq_fdr frozen source after verifying candidate bytes. Existing build binaries still contain rejected estimator until rebuild.

Next: graph continuation CPU/scheduler diagnostic across ALL five read phases using unchanged graph ReadWorkload, retained graph0mchdqte completed1B child, same production settings and no reload/control. New wrapper graph_diagnostic.cpp adds only phase markers/profiler control/existing-db and prior-config guards. Qualification pending. Question: separate scan preparation/merge CPU from I/O waits and maintenance fanout; combine with existing Payment/Delivery profiles before choosing shared-path implementation. Settled continuation geometry means diagnostic rates are not fresh-load acceptance. No graph payload retirement; original snapshot root untouched. Parent ALL-sub-Rocks/common-causes plus relational regression guard and M7/M8 remain open. Prior entries below historical.


UPDATE 2026-10-07T15:02Z: local forward-read estimator relational1B RUNNING, /mnt/nvme1/axiom-relational-localread.20261007.zo4kkz9_, unit axiom-ycsb-eval-relational-localread-zo4kkz9.service, main4008403/native4008439/startticks179570429, started15:01:42Z. No stop request.420files frozen; same production settings/16modifying/96read-only callers and retained Rocks preparedl52_2832; no new control. Original snapshot root preserved. No engine/harness edits/builds until full validation/reopen/raw restore. Read-only sampler attached by native identity. Rawfree533042561024B>481130708992B prior observed-admission estimate; filesystemfree497520844800B>429496729600B; no new cleanup.

Candidate changes exactly src/database_scan.cpp plus regression test/CMake relative to completed scanproof2osq_fdr. One returned_records scalar per run cursor supplies observed forward contribution after first results; initial wave and reverse estimator unchanged, existing slabs/readable/file bounds retained. Core172667yaas5 PASS42tests; semantic173y93agplm PASS both-engine models/reopens/preflights; snapshot174y305vc5l PASS namespace+six cases/separate reopens/preflight. All build/test sessions57271/68353 reaped. Snapshot nativeSHA b6f5e2648e572a9796da4b8b4f1c07b36c6ab3946b1bf504742ff624e62700ea. Source backupw9m9j082. Focused reduction5rounds/8pages to3rounds/9pages is mechanism evidence only; representative acceptance pending.

Next monitor all phases of zo4kkz9_, compare every rate/resource/cleanup result to both immediate scanproof2osq_fdr and keyindexvz7aq23r plus Rocks. Do not call higher StockLevel alone a complete win. Scanproof fully functionalPASS but all phases regressed; combined iterator/point-bound performance remains provisional. Snapshotbtcza323 fullPASS and graph0mchdqte positive proof remain, historical controls/comparability explicit. After a retained local-planner candidate, representative graph/snapshot guards remain needed; no new controls. Parent ALL-sub-Rocks/common causes, Payment/graphadj10, unexplained load/Payment slowdown, M7ENOSPCshutdown and remainingM7/M8 still open. Prior entries below historical.

UPDATE 2026-10-07T14:57Z: NO LIVE BENCHMARK. Relational scanproof2osq_fdr completed PASS14:45:08Z, raw restorationPASS; sampler1610 reaped. All model checks/reopen pass, but combined performance is PROVISIONAL: load2696014.905/s(-10.66%keyindex), NewOrder25456.335(-2.46%),Payment62967.854(-7.18%),OrderStatus68279.594(-15.50%),Delivery12100.372(-4.55%),StockLevel9408.099(-8.29%). /Rocks respectively1.438,1.830,.803,3.790,1.334,3.727. Close.739675s,reopen31.567971s,finalclose.573793s,HWM2879816KiB. relational-analysis.json and report appended; source/control/output retained. Source differences from keyindex are exactly nine engine files (iterator + point-bound work); settings/build flags identical except namespace. Do not infer absence of regression from unchanged point-call code.

Shared measurements: OrderStatus fanout18.067vs13.105; one ScanOnce both. Delivery fanout16.170vs14.628, rounds1.366vs1.368. StockLevel7vs14settled runs,5ScanOnce both,35vs70consultations,94.974vs127.738pages,44.673vs81.051decoded, but9.239vs8.742rounds. Rounds include cache work, not equal physical I/O waits. Payment false probes125114vs231645; increased false probes do not explain its slower rate. Load read/write volume961.43/665.74GB versus963.09/666.57GB nearly identical, slower elapsed unexplained. Sampler misses early load; its CPU total is not whole-phase. Existing point-read/key-lock/maintenance evidence remains relevant; no new profiler/control run launched.

Next implementation active: local forward scan contribution estimate. Before source backup /mnt/nvme1/axiom-local-scan-before.20261007.w9m9j082 (source plus newly added regression test/CMake); /tmp/axiom-local-scan-before-path. Focused two-real-run test has4096older records and512in a small young range; requesting200 fromyoung needs5rounds/8pages with unchanged planner (FAILexisting4round upper guard),3rounds/9pages afterfix(PASS), with model checks across changing starts/lengths. Evidence /tmp/axiom-scan-concentrated-{before,after}-test.log. A test config field typo was corrected before the meaningful baseline run; v2build log retains that trail. Runtime source adds one returned_records counter per RunCursor; initial-wave global estimate preserved, subsequent forward page grouping/prefetch uses observed returned fraction. Existing page slabs/file/readable bounds remain caps; reverse uses prior estimate. No new resource knob/constant or production config change. Merge chains can conservatively under-credit contributions; this sizing heuristic never alters visibility.

Core gate172667yaas5 RUNNING under global flock, session57271. Scripts /tmp/axiom-semantic-gate172.py (42targetedchecks), gate173 (both-engine graph/relational models/preflights), gate174 (snapshot/namespace cases) prepared. No measured run active. Next pollgate172, resolve only actual failures, qualify benchmark binaries and test representative effect without new Rocks controls. The bounded round reduction is not a performance acceptance. Snapshotpointbound btcza323 remains fullPASS with six scan improvements; graph0mchdqte proof positive, but relational guards prevent declaring combined performance accepted. Parent ALL-sub-Rocks/common-cause objective, Payment/graphadj10 gaps, load regression, M7shutdown and remainingM7/M8 still open. Prior entries below are historical.

UPDATE 2026-10-07T14:33Z: relational1B scanproof guard RUNNING, /mnt/nvme1/axiom-relational-scanproof.20261007.2osq_fdr, unit axiom-ycsb-eval-relational-scanproof-2osq-fdr.service, main3969480/native3969515/startticks179399011, started14:33:08Z. No stop request.420files frozen from qualified gate170xbwrtb7j. No engine/harness changes/builds until all phases/model/reopen/raw restore finish. Unchanged production settings,16modifying/96read-only callers and retained Rocks preparedl52_2832 (no new control); baseline current Axiom keyindexvz7aq23r. Read-only resource sampler binds this native identity. Parent is common bottlenecks across ALL sub-Rocks phases, not Payment only.

Snapshot pointbound btcza323 fully PASS14:28:23Z, sampler82831 reaped, unitinactive/MainPID0/exit0, raw permissions restored. All16phases/five model checks passed, fixing prior latest-range collapse. Rates: forwardv0/v1/v2=182077.607/189538.123/197782.291; reverse=93149.215/153773.725/187458.497. Historical/Rocks ratios1.155/1.203 and1.158/1.651; prior-Axiom factors2.591/2.501 and4.493/3.650. Getv0/v1/v2=471576.207/468047.686/530317.727; MultiGetkeys599833.193/594959.371/675352.688. Writev0=4416396.993(-4.36% prior),v1=2963829.021(+3.35%),v2=5773733.344(-2.48%),v3=5668646.351(-2.10%). All compared to appropriate retained controls; Rocks latest-range collapse not an ordinary-scan headline.

Snapshot close.692851s,reopen39.040157s,reopenvalidate3.131056s,finalclose.703905s. PeakRSS3075124KiB vsolder2719388KiB(+13.08%); shared-pool catalog and intervening semantic/reopen changes confound isolation. Metadataheap~234.13MB essentiallysame; no claim of exact RSS attribution. Reads3.203TB vs3.739TB; writes1.03836TB vs1.03951TB. OwnSST213964152832B; disk_bytes1.804TB includes other retained DBs. Routing1,502,620,128B/1,311,530,268routes=9.16560bits/entry exfences. Zero duplicate/stale/obsolete/reclamation errors at sampled boundaries. Full snapshot-analysis.json and report bench/workloads/results/20261006-snapshot-throughput.md preserved. A commentary estimate of completed reversev0 near78500 was corrected to final93149; the lower number was in-progress before a late surge.

Cleanup57ac7y4c PASS14:31:40Z: stopped _ikzbq95 only5139SSTs/317270786048B retired after corrected full workload PASS; every other catalog node/extent/validity and permissions unchanged. Its original STOPPED receipt, metadata, TRL, traces/source/results remain, but child is non-reopenable. Diagnostic completion.json closes stale CAPTURING note,644CPU samples/0lost. Original snapshot root preserved. New relational raw-headroom.json read-only check712892219392Bfree vs481130708992B inherited admission estimate; filesystemfree497790910464B>429496729600B.

Next finish full relational guard and compare ALL phases, geometry, cleanup, resource costs against keyindex/Rocks; retain graph0mchdqte proof. Common-cause ledger now has removed iterator restart/unused work and corrected range/point envelope, plus remaining point I/O (Payment/Delivery/property Gets), scan local refill planning, maintenance placement and modifying-key bookkeeping. Existing Payment boundary has17.15GB charged point reads of31.45GB totalprocessreads, with run changes; residual not automatically all compaction. Do not transfer later continuation profile fractions/rates to fresh-load acceptance. Graphadj10 gap, Payment gap, ENOSPC shutdown and remainingM7/M8 are open. All previous active identities below are historical.

UPDATE 2026-10-07T14:10Z: point-bound + iterator-demand snapshot1B replacement RUNNING, /mnt/nvme1/axiom-snapshot-pointbound.20261007.btcza323, unit axiom-ycsb-eval-snapshot-pointbound-btcza323.service, main3950848/native3950900/startticks179261692, runner started14:10:06Z/native14:10:15Z. No stop request.580 files frozen; nativeSHA28967eaee34887f7858b109b1546b925d089886aaea6c58fd636c800cd70d6a3. No engine/harness changes or builds while measured. Same production profile/workload and retained Rocks ide_rx2y; no new control. Root snapshot database unchanged; fresh child namespace. Resource sampler binds native identity; starts after initial load seconds.

Gate1698eno4v0i PASS39 core checks, gate170xbwrtb7j PASS both-engine graph/relational models/reopens/preflights, gate171ouc_l946 PASS namespace isolation +6snapshot cases/separate reopens/exact production preflight. Unchanged runner qualification reused from168 with every runner hash checked. Point-only sequence bound is persisted in v7; strict marker>point deletion and complete-envelope conflict validation preserved. New tests cover compacted old points, same-run newer points, equal-sequence points on recovery, invalid bounds, old metadata, fragment maximum/unknown propagation and prefix trimming. Production configuration unchanged. Docs format updated. Failed _ikzbq95 remains STOPPED; its run-specific stop never applies to this replacement, and its payload/evidence remains retained.

Space receipts e6ay23ef and d9mhgrve PASS: only superseded parallel6tl_fc0q2852SSTs/171448467456B and validationrdcsuel52864SSTs/172018892800B retired. Every other catalog node/extent/validity and permissions preserved. Raw free620333367296B exceeds450629730304B admission; filesystemfree497984233472B exceeds429496729600B. Admission estimate is unchanged, not an engine configuration. No original-root deletion/format/reload.

Next monitor ALL16snapshot phases, five model checks, cleanup/reopen and raw restoration; compare retained Axiom/Rocks with shared-pool accounting caveat. Then representative relational guard using already-qualified gate170 and retained keyindex/Rocks. Graph0mchdqte complete PASS remains evidence; historical snapshot partial gains are NOT full acceptance. Common causes still include iterator restart/refill work, compaction geometry, point I/O in Payment/Delivery/property Gets, and modifying-key bookkeeping. ENOSPC shutdown and remainingM7/M8 open. Prior entries below historical.

UPDATE 2026-10-07T13:55Z: snapshot iterator-demand _ikzbq95 STOPPED at13:39:03Z after latest deleted-range forward scans collapsed to about1-3 requests/s. This is a failed full-workload acceptance attempt; historical scan gains are provisional. Exact agent stop request binds unit axiom-ycsb-eval-snapshot-iteratordemand-ikzbq95.service/main3897597/native3897649/startticks178972380. Guard returned0, native/main exited, tracked EXITED, comparison STOPPED, raw permissions restored. Resource sampler89897 reaped. No live benchmark or pending stop against any replacement. Payload and all evidence retained.

Bounded reproduction added to RangeSeekWork: retain old snapshot, compact range marker together with4096older point records, then seek both directions. Unfixed decoded112pages and failed existing32-page bound. New point-only sequence maximum per run passes this reproduction and the complete snapshot model test (build/test session21376 exit0, /tmp/axiom-range-point-bound-{build,test}.log). Root cause: range marker contributes to record_max_seq, so after compaction a marker cannot prove it is strictly newer than every point using that combined envelope. New point_max_seq tracks actual point emissions through flush, compaction, fragments, trimming and ingestion; metadata v7 persists it. Older metadata conservatively falls back to full envelope. Strict marker>point rule is preserved; no resource/configuration change. Serialization, reopened/equal/newer-point tests and broader targeted qualification remain pending.

Diagnostic packet _ikzbq95/deleted-range-diagnostic retains12second CPU profile (644samples,0lost) and scope. It supports repeated Seek/ScanOnce/page decoding, not a claim that mutex waits are the primary cause. Partial historical forward v0/v1=166089/189139 requests/s and reverse=97943/149977, all above retained Rocks; latest point reads stable. No full snapshot win accepted while deleted-range phase fails. Graph0mchdqte remains complete PASS; snapshot and representative relational guard remain required. Reuse existing Rocks controls; do not rerun them. Original snapshot root remains untouched. Next finish focused correctness/metadata qualification, provide safe raw headroom, freeze and rerun full snapshot once, then relational guard. Common-cause ledger still includes point I/O (Payment/Delivery/graph properties), scan restart/refill work and compaction geometry; remaining M7/M8 and ENOSPC shutdown are open. Prior entries below are historical.

UPDATE 2026-10-07T13:22Z: snapshot1B iterator-demand candidate RUNNING,
/mnt/nvme1/axiom-snapshot-iteratordemand.20261007._ikzbq95,
unit axiom-ycsb-eval-snapshot-iteratordemand-ikzbq95.service,
main3897597/native3897649/startticks178972380, started13:21:53Z. No stop request.
580 files frozen; no engine/harness edits/builds while active. Namespace adapter
owns the enclosing raw pool before the DB and releases it after DB destruction;
same workload loops/model/callers/production configuration, fresh child beneath
retained root. Original snapshot1B root is untouched. Gate168_ikzbq95 PASS new
namespace byte-isolation/history/reopen/profile fixture plus all6snapshot cases
and separate reopens. Runner15/stop6 offline checks PASS. Retained Rocks ide_rx2y
receipt8527246be4ea883cc70a103e639995652b2eb0fdfa46454fc85270981bd990c3,
outputd94e2e971f3a9faf8079ad09f98e99424db477273c1296f2a5ec1031ff2cb30b.
No new control. Automatic read-only raw admission:609501577216B free vs450629730304B
(two completed reference DB footprints, an experiment estimate not engine config).
Native starts after runner's identity/headroom checks. Bind read-only sampler.

Graph replacement0mchdqte fully PASS and sampler60382 reaped. Completed rates:
load3105514.847,Get801700.383,adj10 149981.263,trav10 143612.210,
adj100 147025.962,trav100 22330.388. Vs prior Axiom:+5.95%,-0.33%,+111.88%,
+121.94%,+68.88%,-0.85%. VsRocks:1.576,1.817,.614,3.573,1.565,4.931x.
Reopen29.19684s,HWM2833880KiB,reads1.689TB,writes785.260GB, zero stale/duplicate/
reclamation/obsolete/snapshot errors.8settled runs vs4before; routing9.86157BPE
vs9.36871 excluding fences. Finalclose1.3083s vs.5447s. Report appended to
bench/workloads/results/20261007-graph.md. Timing-derived disk latency/queue
estimates excluded for entire candidate capture because some counters decrease;
raw observations and original derived JSON retained. Candidate graph proof is
positive, but snapshot/relational acceptance remains pending.

Scoped retiremento4y6iyom PASS13:16:53Z: superseded perkey2eogyqw9 only2736SSTs/
165053202432B; allother79029catalog nodes/extents/validity unchanged. Root/evidence/
metadata preserved. Its completed Delivery profile8dyid15z also EXITED/PASS,
unit inactive/MainPID0, with full evidence retained. No active diagnostic.

Next monitor all16snapshot phases/five model checks/reopen/raw restore, compare
with retained Axiom/Rocks, then run representative relational guard against
retained keyindex/Rocks. Adjacency10 gap, Payment/shared point-read cost,
geometry/refill variability, ENOSPC shutdown failure and remainingM7/M8 remain
open. Invalidgraph5b9e88ad remains STOPPED; its stop request does not apply here.
Previous entries below are historical.


UPDATE 2026-10-07T12:58Z: replacement iterator-demand graph1B RUNNING,
/mnt/nvme1/axiom-graph-iteratordemand-retry.20261007.0mchdqte,
unit axiom-ycsb-eval-graph-iteratordemand-retry-0mchdqte.service,
main3883393/native3883426/startticks178821354, started12:56:51Z. No stop request.
Read-only resource sampler60382 is identity bound. Same qualified gate167 engine,
413 frozen files, production settings and retained graph Rocks tefj7. Engine/
harness frozen through model/reopen/raw restoration. No new control.

Headroom receipt raw-headroom.json:616100265984B free; conservative admission
481130708992B = prior failed candidate peak309345648640B + completed graph
footprint171785060352B. This is experiment admission, not a changed engine
capacity or universal space bound. Three scoped retirements PASS:1kh0b5zi removes
firstgraph2668SSTs/163325149184B;3m1yzism removes stopped invalid candidate4523SSTs/
288116178944B;6v278j0d removes superseded shared2687SSTs/164658937856B. Each verifies
all other catalog nodes/extents/validity identical, geometry and permissions
unchanged. Root snapshot database intact; all evidence/TRL/metadata preserved.
Old children marked non-reopenable. Original invalid5b9e88ad remains STOPPED;
its12:47:32 stop request does not apply to replacement.

Next finish replacement all-phase comparison; then representative forward/reverse
snapshot proof and relational guards. Common Payment point-read/key bookkeeping,
scan-wave variability and remaining M7/M8 are still open. Previous entries below
are historical, not active service identities.


UPDATE 2026-10-07T12:54Z: iterator-demand graph1B 5b9e88ad STOPPED after shared
raw pool ENOSPC; not accepted performance evidence. All six workload phases
finished, but close/reopen did not. The optional tier3 fold exhausted remaining
space and storage retries blocked close. Starting free309345648640B was
insufficient. Run-specific agent stop request12:47:32Z binds status/unit/main
3873509/native3873543/startticks178686843; native/main exited, comparison STOPPED
12:47:33Z, tracked EXITED, permissions restored root:disk0660, fuser empty.
Guard returned1 because systemd state failed despite MainPID0; helper now accepts
failed or inactive only with MainPID0; six offline guard tests PASS, retaining
identity/timestamp/scope refusals. Sampler66352 reaped. No live measured run.

Candidate source remains qualified and unchanged; validity failure alone does
not reject it. Repeat once after reclaiming adequate inactive payloads, using
retained graph Rocks tefj7 (no new control), then test representative snapshot
forward/reverse and relational guards. Firstgraph SST retirement1kh0b5zi active
under global lock; original snapshot root and all evidence must remain intact.
ENOSPC shutdown cancellation/error handling is a separate unresolved M7 issue;
do not weaken durability to evade it. Common-cause scope still includes graph
adjacency and historical snapshot scan deficits, synchronous point reads in
Payment/graph properties, compaction interference, and transaction bookkeeping.
Parent M3–M8 remains unfinished. Previous RUNNING entries below are historical.


CURRENT 2026-10-07T12:34Z: iterator-demand graph1B candidate RUNNING,
/mnt/nvme1/axiom-graph-iteratordemand.20261007.5b9e88ad,
unit axiom-ycsb-eval-graph-iteratordemand-5b9e88ad.service,
main3873509/native3873543/startticks178686843, started12:34:26Z. No stop request.
413files frozen; unchanged production profile/callers/data; retains graph Rocks
tefj7 receipt8926286510d68da91b31699f6a0e9a2e611713170a40011a077a9a8fc6461e93,
output0077abd27b84cbc258035f72481dca7f53deaaf0b291ceb41a127ca8be4b17a1.
No new control. Freeze engine/harness through full model/reopen/raw restore.
Gate166y5ir5lm1 PASS29core/scan/snapshot tests; final167fmtnqvvg PASS both-engine
graph/relational/adapter models/reopens and exact production preflights. Candidate
source backup ghr5lbyo; four changed files relative to tefj7: database.h,
database_scan.cpp,test_database_snapshots.cpp,test_database_scan.cpp. New iterator
lookahead derives from the preceding monotonic walk within existing slab budget;
no new batch constant, resource setting or retained physical lease. Verified
prefix survives speculative errors until cursor crosses its boundary. Memory/
disk/model/direction/work-count/error tests passed; performance still pending.

First graph pair tefj7 fully PASS12:24:28Z, both
samplers54871/61324 reaped. Report bench/workloads/results/20261007-graph.md and
packet graph-analysis.json. Axiom/Rocks ratios:load1.488,Get1.822,adj10 .290,
trav10 1.610,adj100 .927,trav100 4.974. Graph adjacency deficits join older
snapshot forward/reverse deficits and Payment13.53%gap in common-cause ledger.
Payment point-read waits/key bookkeeping, scan fan-out/refill variability and
remaining M7/M8 parent are still open; this candidate does not close them.

Storage preparation: raw cleanup j6ezg_at PASS12:33:39Z removed only superseded
c_erqzj5 direct-child2838SSTs/169939566592B. Other77140nodes/extents identical;
rawfree309345648640B, permissions unchanged. Earlierfjlo2xbg failed before
mutation because copied selector named already-retired routesel; receipt retained.
Filesystem cleanup51e0nlym PASS12:34:02Z removed only tefj7 Rocks1101SSTs/
148826121688B; all other DBfiles and evidence hashes unchanged. Rocks DBmarked
non-reopenable; complete control measurements preserved. Filesystemfree
499881414656B>429496729600B gate. Original retained snapshot root preserved.
Next monitor all candidate graph phases, validate resources/cleanup and compare
to both tefj7 engines. No code/build while active. Representative reverse-snapshot
proof and relational guards remain required if this iterator change is retained.

CURRENT 2026-10-07T12:11Z: graph first pair tefj7 remains RUNNING, now RocksDB.
Unit axiom-ycsb-eval-graph-first-tefj7.service/main3841789 unchanged. Axiom
native3841820 exited0 at12:07:53Z, model/reopen PASS, permissions restored.
Reopen29.337273630s, finalclose0.544721684s, HWM2878040KiB. Axiom sampler54871
reaped. Rocks native3850444/startticks178536753; its separate read-only sampler
session61324 writes rocksdb-resources/resource-samples.jsonl. Pre-calibration
PASS; no stop request. No engine/test/harness edits or builds through both arms
and post-calibration. Last qualified keyindex engine remains unchanged.

Axiom graph rates: load2931173.449, vertex-get804331.380, adjacency10 70787.586,
traversal10 64709.023, adjacency100 87058.555, traversal100 22520.944 calls/s.
Graph control is not complete. Scan10 uses exactly2 ScanOnce calls; scan100 uses
3. Settled adjacency100/traversal100 each read36.32 scanpages and4.88 waves/call,
with4 runs and no background writes. Waves include cached rounds. Earlier
adjacency10/traversal10 overlapped optional folds, reducing16 runs to4. All
source, counters and system throughput must be assessed together.

Current common-cause scope includes the older snapshot forward/reverse deficits,
Payment's remaining gap, graph outcomes, and relational scan variability. Shared
paths: synchronous point reads; iterator restart/unused-result work; scan run
fan-out/refill planning; and background compaction. Exact-key bookkeeping applies
only to modifying transactions. Do not substitute Payment-only candidates or
reopen work for this scope. /tmp/axiom-graph-analysis.py summarizes all graph
phases/resources; diskstats timing counters that decrease are explicitly invalid,
not used to infer latency/queue. It writes final graph-analysis.json once both
native arms pass. Next finish/validate the pair and select the measured common
scan/read change; no new control or tuning sweep. M7/M8 parent remains open.

CURRENT 2026-10-07T11:57Z: FIRST authorized graph1B pair RUNNING,
/mnt/nvme1/axiom-graph-first.20261007.tefj7,
unit axiom-ycsb-eval-graph-first-tefj7.service, main3841789,
Axiomnative3841820/startticks178459962, started11:56:37Z.
No stop request. Engine/harness frozen through BOTH arms, calibration, model,
reopen and raw restore. Uses qualified keyindex engine; all three subsequent
candidates (prefetch, queuedrelease, routesel) are reverted. Gate165tefj_7__
PASSbothenginegraph/adaptermodels/reopens/productionpreflights.397frozenfiles,
filesystemfree504669093888B vs429496729600B. First graph Rocks run is explicitly
authorized in planM8 item4; no existing equivalentgraphcontrol. Configuration
unchanged:1Brecords,degree100,value128,16load/96readcallers,60sphases,10/100
adjacency and traversals. Axiom uses a new retained-pool child; root preserved.
Next monitorAxiomthenrunner'sfilesystemcalibration/Rocks, bind a new resource
sampler to Rocks PID/startticks when launched, validatefullpair and compare
allphases/resources. Never edit/build while anyarmisactive.

Scopedretirement qg_x0tld PASS11:55:52Z: rejectedrouteselchild2862SSTs only,
170610655232B reclaimed; all74612othernodes/extents/validbits identical,
geometry/permissions/root/otherDBs/evidence preserved. Rawfree311191142400B.
Payment/sharedpointread+keybookkeeping and D/SL scanwave dependency remainopen.
Wavecounter includescache-served rounds, not proof of equal physicalIOwaits.
Parent graph,remainingM7operations/M8CAPI/bindings/microsuite remainunfinished.

CURRENT 2026-10-07T11:54Z: routesel1k41tuiw PASS but REJECTED:
load+3.03%,N+3.66%,P-1.80%,OS+5.18%,D-0.84%,SL-28.37%vskeyindex.
Three files restored; all engine/test/harness bytes equal frozen keyindex.
Raw restored, sampler91222 reaped. No benchmark/stop request. Evidence retained.
Common D/SL scanwaves rise1.37->2.37/8.74->19.88 perattempt, while SL physical
readbytes/attempt fell91.3->89.5KB and no concurrent compaction. Exact planning
trigger remains unresolved; not explained by routing CPU alone.
NEXT execute prepared /tmp/axiom-semantic-gate165.py for first authorizedgraph
1B pair, then scopedretirement of rejectedroutesel SSTs, freeze/runAxiom+Rocks
withunchanged profile. No repeat relationalcontrol. Parent sharedread/
bookkeeping/scanwaves,Paymentgap,graph and M3–M8 remain open.

CURRENT 2026-10-07T11:40Z: routing selection fresh1B representative RUNNING,
/mnt/nvme1/axiom-relational-routesel.20261007.1k41tuiw,
unit axiom-ycsb-eval-relational-routesel-1k41tuiw.service,
main3831904/native3831937/startticks178358285, started11:39:40Z.
No stop request. Engine/harness frozen through all phases/model/reopen/rawrestore.
Gate163nw8jhsn3 PASS49core+routing, ASan/UBSan7obh_0qqPASS; final1641k41tuiw
PASS14scan/memory/batch plus separatekeyshard and both-engine models/preflights.
404frozenfiles,filesystemfree504977371136B vs429496729600B. Unchangedproduction
profile, retainedRocks l52_2832 receipt/output hashes. Compareallphases/p99/
resources/compactionplacement to keyindexvz7aq23r. No newcontrol/profile.

Scoped retirement fjnnkojm PASS11:38:49Z: onlyfailedqueuedreleasechild2812SSTs,
170700832768B reclaimed; all71691othernodes/extents/validbits identical, raw
permissions/geometry/root/otherDBs/evidence preserved. Rawfree320857964544B.
Parent sharedcosts/Paymentgap,graph,M3–M8 remain open.

CURRENT 2026-10-07T11:38Z: routing selection gate163nw8jhsn3 PASS49core+routing,
ASan/UBSan7obh_0qq PASS. Finalgate1641k41tuiw RUNNING(exec4983). Threefile
diff vs frozen keyindex verified, no leftover queued-release changes.
No benchmark/stop request. Scoped cleanup for rejected queuedrelease xw23p4zb
prepared at /tmp/axiom-retire-queuedrelease.py (NOTRUN; receipt fjnnkojm).
Next finishfinal14+keyshard/bothengine models/config, execute scopedretirement
withfullcatalogproof,freeze routesel1k41tuiw fresh1B and reuse Rocks l52_2832.
Compare all phases, latency, resource and compaction placement to keyindex.
Parent shared costs/Paymentgap, graph,M3–M8 still open.

CURRENT 2026-10-07T11:34Z: single-pass packed-route run selection implemented,
core+routing gate163nw8jhsn3 RUNNING(exec41674). Uses existing bounded word
loader and continuation-mask vector, removes byte assembly/per-word division/
prefix recount. Same packed representation, FPR, memory, locks and RCU.
Independent scalar model covers widths1..81, all ranks, tail padding and guarded
read-only pages. Three changed files backed up in7sx38aus. Queuedrelease fully
reverted; keyindex source retained beneath this candidate. No benchmark/stop.
Next complete core/routing gate, focused ASan/UBSan packed-kernel check, final
/tmp/axiom-semantic-gate164.py, then retire only failed queuedrelease SSTs if
capacity requires, freeze fresh1B all-phase candidate and reuse Rocks l52_2832.
Parent Payment/shared costs, graph,M3–M8 remain open.

CURRENT 2026-10-07T11:31Z: queuedrelease xw23p4zb PASS but REJECTED.
load-5.67%,N+1.81%,P-5.35%,OS-22.32%,D+11.45%,SL-22.21%vskeyindex.
Three changed files restored from y1k9iic1; evidence preserved. Raw restored,
sampler7087 reaped. No benchmark/profile/build/stop request active.
Next implement single-pass packed routing run selection from existing measured
Payment/Delivery kernel cost; no new profile/control. Source-before /mnt/nvme1/axiom-route-select-before.20261007.7sx38aus.
Prepared core gate /tmp/axiom-semantic-gate163.py (NOT RUN). Qualify scalar
model/guard pages/routing visibility+migration+memory plus core semantics, then
final both-engine gate and all-phase1B versus keyindex and retainedRocks.
Parent Payment/shared costs, graph,M3–M8 remain open.

CURRENT 2026-10-07T11:19Z: queued-release fresh 1B representative RUNNING,
/mnt/nvme1/axiom-relational-queuedrelease.20261007.xw23p4zb,
unit axiom-ycsb-eval-relational-queuedrelease-xw23p4zb.service,
main3792019/native3792052/startticks178233062, started11:18:48Z.
No stop request. Engine/harness frozen through all phases/model/reopen/rawrestore.
Gate161tpgmw06a PASS28core;162xw23p4zb PASS14scan/batch/memory plus separate
keyshard and both-engine models/preflights. ASan/UBSan/TSan PASS9s1f3x7g.
404 frozen files, filesystemfree505717194752B vs429496729600B. Sameproduction
profile and retained Rocks l52_2832 receipt/output hashes; no new control.
Compare all phases/tails/resources/compaction/cleanup to keyindexvz7aq23r.

Scoped retirement ob4zj493 PASS11:18:11Z: only failed prefetch child's2831SSTs,
170540400640B reclaimed. All68834othercatalognodes/extents/validbits identical;
raw permissions/geometry/root/otherDBs/evidence preserved. Rawfree330429366272B.
Parent Payment/shared read+bookkeeping costs, graph and M3–M8 remain open.

CURRENT 2026-10-07T11:17Z: queued temporary-owner release implemented.
Gate161tpgmw06a PASS28core, including deterministic pre-registration/pre-sleep
release races, concurrent releases with mutex held, range and rehash identities,
allocation failure and shutdown/token lifetimes. Gate162xw23p4zb RUNNING
(exec83761),14scan/memory/batch plus keyshard and both-engine models/preflights.
No benchmark/stop request. Source-before backup y1k9iic1. Next finish final gate,
focused sanitizer check for new owner reclamation, scoped retirement of failed
memprefetchtgxehm2n SSTs via prepared /tmp/axiom-retire-memprefetch.py (NOT RUN;
receipt packet ob4zj493), then freeze fresh all-phase 1B queuedrelease packet.
Use retained Rocks l52_2832 and keyindexvz7aq23r; no config drift/new control.
Parent shared bottlenecks/Payment gap, graph, M3–M8 remain open.

CURRENT 2026-10-07T11:10Z: memprefetchtgxehm2n completed PASS but REJECTED:
load -4.23%, N +1.79%, P +0.90%, OS -3.51%, D -0.91%, SL -3.04% vs keyindex.
Three candidate files restored from frozen keyindex, all evidence retained.
No native benchmark/profile/build active; raw restored, sampler25585 reaped.
Next implement bounded queued temporary-owner release with registered-waiter
handshake, based on 26.180 caller-seconds Release mutex wait in 5pankj30.
Before-source backup: /mnt/nvme1/axiom-queued-release-before.20261007.y1k9iic1.
Qualify lifetime/conflict/wakeup/shutdown/allocation invariants, then fresh
all-phase 1B versus keyindex and retained Rocks l52_2832. Configuration fixed.
No new control/profile planned. Payment gap/shared read and bookkeeping costs,
graph and M3–M8 remain open. No stop request.

CURRENT 2026-10-07T10:51Z: memtable lookup-overlap fresh1B RUNNING,
/mnt/nvme1/axiom-relational-memprefetch.20261007.tgxehm2n,
unitaxiom-ycsb-eval-relational-memprefetch-tgxehm2n.service,
main3759188,native3759223/startticks178066686,started10:51:04Z.
No stop request. Source/harness frozen through all-phase/model/reopen/rawrestore.
Gate1597maqcx4zPASS28core;160tgxehm2nPASS14scan/memory/batch pluskeyshardand
both-enginefixtures/preflights.404frozenfiles. Filesystemfree506022178816Bvs
429496729600B; sameproductionprofile and retainedRocks l52_2832 hashes.
Samplerexec25585 bound to nativeidentity. Compare allphases/p99/resources/
compactionplacement vskeyindexvz7aq23r and retainedRocks; no acceptanceyet.

Scoped retirement6pcbj3u9PASS10:50:22Z,onlyrejected directrecordchild's2841SSTs,
170926276608B reclaimed; all65954othercatalog nodes/extents/validbits identical,
root/otherDBs/evidence/geometry/permissions preserved. Rawfree340045856768B.
Sourcebenchmarkkeyindex frozenbeforethiscandidate; onlynewprefetchmethods,
read/validationhintpasses and testpublicationfixture differ. Record-directory
removal remains reverted. Parent Payment/sharedcosts, graph,M3–M8open.

CURRENT 2026-10-07T10:50Z: memtable lookup-overlap gate1597maqcx4z PASS28core,
gate160tgxehm2n PASS14scan/memory/batch plus separatekeyshardtransactionfixture
and both-engine relational model/reopen/productionpreflights. No source changes
since qualification. No benchmark/stoprequest active. Scoped retirement of
completed failed directrecordv9si_nko SSTs RUNNING /tmp/axiom-retire-directrecord.py,
receiptpacket6pcbj3u9. Require catalogpreservation before fresh launch. Next
freeze packet memprefetchtgxehm2n, all-phase1B with retainedRocks l52_2832,
comparetokeyindexvz7aq23r andotherqualifiedbaselines. Parent Paymentgap/common
read andpublicationcosts, graph,M3–M8stillopen. No newprofile/control planned.

CURRENT 2026-10-07T10:46Z: directrecordv9si_nko PASScorrectness but REJECTED:
load-5.07%,N+3.58%,P-1.58%,OS-22.03%,D+13.86%,SL-17.24%vskeyindex.
OSscanpages21.109vs13.106,largeoptional fold shiftedD->SL: workplacement changed,
no all-phase gain. Fourcandidatefiles restored from4yt6zv89; evidence retained.
Groupedvalidation/exactkeyindex remain. Raw restored,sampler52598reaped.

New candidate: overlap independent cache misses across configured eligible
memtable shards with slot then immutable-record prefetches, before unchanged
real read/validation probes. No layout/budget/config changes. Gate1597maqcx4z
RUNNING(exec25106),core28plus paused-first-mmap/concurrent-prefetch/resetfixture.
No benchmark/stoprequest active. Next finishcore, finalscan/bothenginegate160,
then safely reclaim completed failedcandidate SSTs ifneeded, freeze fresh1B and
compare allphases/tails/resources tokeyindex and retainedRocks. Do not profile
another rejected candidate. Parent Payment/sharedcosts,graph,M3–M8open.

CURRENT 2026-10-07T10:30Z: direct-record fresh1B representative RUNNING,
/mnt/nvme1/axiom-relational-directrecord.20261007.v9si_nko,
unitaxiom-ycsb-eval-relational-directrecord-v9si-nko.service,
main3726474,native3726507/startticks177941203,started10:30:10Z.
No stop request. Engine/harness frozen through all phases/model/reopen/rawrestore.
Gate1572r4t2ebfPASS28core;158v9si_nkoPASS14pluskeyshard/both-enginefixtures.
404frozenfiles,filesystemfree506315411456B vs429496729600B. Sameprofile and
retained Rocks l52_2832 receipt/output hashes; no newcontrol. Samplerexec52598.

Scoped retirement2n5ry3gm PASS10:29:47Z: onlycompleted qff75n8mchild's2811SSTs,
169710977024B reclaimed, all63068othercatalog nodes/extents/validbits identical,
root/otherDBs/evidence/geometry/permissions preserved. Rawfree349656055808B.
Source-before backup4yt6zv89. Next fullall-phase comparison tokeyindexvz7aq23r,
rdcsuel5 and Rocks; assess throughput,p99,RSS,routing,FPR,largeDeliveryfold and
cleanup. Candidate notaccepted. Paymentbaseline67835.092/s remains13.53%below
Rocks; sharedreadcost+remaining key/publicationwaits, graph,M3–M8stayopen.

CURRENT 2026-10-07T10:29Z: direct-record gate1572r4t2ebf PASS28core; final
158v9si_nko PASS14scan/memory/batch plus key-selected transactions and both-engine
relational fixture/model/reopen/configpreflights. No engine changes since gates.
No benchmark/stoprequest active. Scoped retirement /tmp/axiom-retire-overlap.py
RUNNING underflock, packet2n5ry3gm, targetonlycompleted qff75n8m child SSTs.
Next require catalogpreservationPASS, freeze fresh1B packet directrecordv9si_nko,
reuse retained Rocks l52_2832, all-phase/p99/memory/cleanup comparisons required.
Current candidate unaccepted. Parent Paymentgap/commoncosts, graph,M3–M8open.

CURRENT 2026-10-07T10:26Z: profile5pankj30 PASS10:17:56Z, decode complete,
raw restored, sampler64244/decoder66798reaped. Keywait79.781->51.138caller-s,
keyCPU3760->3291despite morework; readwait606.436,batch23.364,snapshot2.851.
Zero lost,45out-of-order warnings. Details appended to decision/results.

Direct-record candidate implemented; gate1572r4t2ebf RUNNING(exec30872),build
passed,28core/memory/publication tests underflock. Removed obsolete record-block
directory; immutable extent base published by existing acquired slot/log boundary.
32Brecordlayout,slotgeometry,budgets/config unchanged. No benchmark/stop request.
Before-source backup /mnt/nvme1/axiom-read-dependency-before.20261007.4yt6zv89.
Next finish gate157, execute /tmp/axiom-semantic-gate158.py, scoped retirement of
completed overlapqff75n8m SSTs via /tmp/axiom-retire-overlap.py(prepared,NOTRUN;
receiptpacket2n5ry3gm), then freeze fresh1B all-phase candidate and reuse Rocks.
Helper previously fixture-qualified; new cleanup still requires full catalog
preservation proof underflock. Root/all otherDBs and all evidence must remain.
Parent Payment gap/shared read costs, graph and M3–M8 remain open.

CURRENT 2026-10-07T10:15Z: keyindexvz7aq23r PASS, raw restored and samplerreaped.
Full report appended: N26099.450(-2.03%vsrdcsuel5),P67835.092(+4.08%,still
13.53%belowRocks),OS80807.695(+5.71%),D12677.233(+2.52%),SL10259.059(+0.15%).
NewOrder/StockLevelp99+5.88%/+6.52%; no all-phase win claim. Reopen30.635s,
peakRSS2816740KiB,comparable Delivery42.88GBinput/33.67sfold,nostorm.

Focused continuation RUNNING: /mnt/nvme1/axiom-relational-payment-after-keyindex.20261007.5pankj30,
unitaxiom-ycsb-eval-payment-after-keyindex-5pankj30.service,main3701775,
native3701802/startticks177850633,started10:15:04Z. No stop request.
Gate5pankj30PASS10:14:35Z,384frozenfiles,enginehashesmatchrepresentative.
Source/harness frozen through capture/validation/reopen/rawrestoration. Sampler
exec64244 started duringreopen. Next decode with existing exact-PID/phase decoder,
distinguish remaining lock-index waits from shared read CPU/I/O, then implement
measured next restriction. Parent Payment/sharedcosts, graph,M3–M8 stayopen.

CURRENT 2026-10-07T10:03Z: exact-key index representative RUNNING,
/mnt/nvme1/axiom-relational-keyindex.20261007.vz7aq23r,
unit axiom-ycsb-eval-relational-keyindex-vz7aq23r.service,
main3692672,native3692706/startticks177775963,started10:02:37Z.
No stop request. Source/harness frozen through full all-phase/model/reopen/raw
restoration. Gate155vxc1ljbl PASS26core;gate156vz7aq23r PASS14scan/memory,
key-selected transaction fixture and both-engine relational fixtures/preflights.
404frozenfiles,filesystem headroom510131302400B vs429496729600B; unchanged
production config and retained Rocks l52_2832 hashes. Resource samplerexec71543.

Scoped capacity reclamation PASS at10:02:16Z, receipt
/mnt/nvme1/axiom-pool-retirement.20261007.gc3uliqi/receipt.json.
Only2563SSTs(169679519744allocatedB) of completed diagnostic child zm6fp3df
removed. All60026remaining catalog nodes, inode IDs, extents, validity bits,
names/sizes identical, geometry and raw permissions unchanged. Root/otherDBs
preserved; diagnostic logs/source/traces/results retained, child marked retired.
Free raw362026106880B before new run. Next monitor, compare all phases/tails/
resources/comparable Delivery folds vsrdcsuel5 and Rocks; candidate not accepted.
Parent Payment gap/shared costs, graph and remaining M3–M8 still open.

CURRENT 2026-10-07T10:00Z: profile shumztb4 PASS; raw restored, all native/perf
processes exited. Grouped validation CPU samples fell3631->1215 despite~8%
more attempts. Lock-manager waits75.528->79.781caller-seconds stayed near-flat
per attempt and CPU3096->3760 worsened. Rejected ONLY the allocation/retirement
staging subset; restored its two files from preserved pk__c59z. Grouped owned-key
validation remains. Latest representative rdcsuel5 all-phase gains remain
combined-candidate evidence; Payment65176.573/s is still16.92%below Rocks.

Next candidate uses an exact-key unordered index of currently owned keys,
full-byte equality and stable node pointers across rehash. Hash slots are not
lock identities/stripes. Range acquisition checks live keys; no persistent
item-scaled memory/configuration change. Gate155vxc1ljbl PASS26core; gate156
vz7aq23r RUNNING (exec92256),14batch/scan/memory, key-selected transaction
fixture and both-engine relational fixtures/reopens/preflights. No benchmark
or stop request active. After gate: safely retire only SSTs of inactive diagnostic
namespace zm6fp3df-relational to recover raw capacity, retaining original root,
all other namespaces and evidence. Helper must pass isolated pool/reopen fixture
and before/after catalog proof first. Then freeze fresh1B all-phase candidate,
reuse Rocks l52_2832 and compare all rates/tails/resources/large Delivery fold.
Parent common-cost optimization, graph and M3–M8 remain unfinished.

CURRENT 2026-10-07T09:38Z: focused Payment follow-up RUNNING on completed
validationrdcsuel5 DB; packet /mnt/nvme1/axiom-relational-payment-after-validation.20261007.shumztb4,
unitaxiom-ycsb-eval-payment-after-validation-shumztb4.service, main3668385,
native3668411/startticks177630023, started09:38:18Z. No stop request. Source/
harness frozen until native/perf/validation/reopen and raw restoration finish.
Gate shumztb4 PASS09:37:28Z;384frozenfiles, engine hashes equal representative.
Decoder additionally recognizes HasWritesSinceLocked as validation (otherwise
new frames would be misclassified as commit). Next finish capture, decode exact
phase/nativePID with /tmp/axiom-decode-payment-after-validation.py underflock.
It decodes CPU and scheduler concurrently; only analysis, no measured run overlap.
Question: did75.5caller-seconds key-index waits fall, or does that ordering still
limit useful work? Distinguish from shared record-read cost before next change.
Diagnostic continuation rates are not fresh-run acceptance. Resource sampler
started during reopen, so it should cover the complete timed phase this time.
No fresh1B until inactive-scratch capacity reclaimed; preserve root/evidence.
Parent Payment gap, graph and remaining M3–M8 stay open.

CURRENT 2026-10-07T09:35Z: validationrdcsuel5 PASS09:33:20Z, all checks and
raw restoration complete. Results appended to report/decision; rates N26641.319,
P65176.573,OS76442.839,D12365.805,SL10243.689. All above prior parallel; Payment
still16.92%below Rocks. Reopen30.261s,peakRSS2810088KiB. Delivery comparable
85.54GB/34.22s fold, admission events0..1000 not162704. Rawpool2.006TBallocated
of2.199TB: no further fresh1B without safe inactive-scratch reclamation.
Next prepare focused continuation profile to determine whether remaining key
index wait fell after moving allocation/retirement outside mutex, versus dominant
record-read time. No benchmark/stop request active; no config or new control.
Continuation rates are not acceptance. Graph and wider M3–M8 remain open.

CURRENT 2026-10-07T09:22Z: fresh1B shared-validation/lock-node candidate RUNNING,
/mnt/nvme1/axiom-relational-validation.20261007.rdcsuel5,
unitaxiom-ycsb-eval-relational-validation-rdcsuel5.service, main3659129,
native3659166/startticks177532376, started09:22:01Z. No stop request.
Source/harness frozen through all phases, model/reopen and raw restoration.
Gate1541xes45xc PASS26core, gate153rdcsuel5 PASS14scan/memory plus both-engine
fixture/model/reopen/preflights and separate key-selected transaction fixture.
Frozen405files; readiness513988583424B vs429496729600B; unchanged production
profile and retained Rocks l52_2832 receipt/output hashes. No new control.

Candidate batches owned-key conflict validation with one memory view and caller
accounting scope; sequence-only probes hash each key once, preserve range/delete
coverage and conservative disk fallback. Key nodes prepare and retire outside
the manager index mutex. No new resource capacities/settings. Next monitor
full five-phase sequence and compare to parallel6tl_fc0q/commonc_erqzj5/Rocks,
including Delivery compaction transitions, latency/memory/cleanup. Parent
Payment gap, other-phase guardrails, graph and wider M3–M8 remain unfinished.

CURRENT 2026-10-07T09:18Z: profile2qrq9cci decoded, detailed decision appended.
Remaining waits589.879sreads,75.528skey manager,14.925sbatch; validation3631CPU
samples including1221clock samples. Common validation candidate gate1526x66wja6
PASS26core. Combined with allocation/retirement outside key-manager mutex,
gate1541xes45xc RUNNING (exec90060), directed allocator/concurrency/failure
tests already pass. Next finish core then gate153 scan/memory/both-engine fixtures
and fresh1B all-phase candidate vsretained Rocks l52_2832. No measured run or
stop request active. Parent Payment performance, graph and M3–M8 remain open.

CURRENT 2026-10-07T09:02Z: profile2qrq9cci PASS08:58:12Z; native/perf exited,
raw restored. Exact-phase CPU/scheduler decode RUNNING under flock (exec50604).
Fresh parallel6tl_fc0q full results appended to relational report and decision.
Payment63212.838/s still19.43%below Rocks; Delivery12044.869/s through comparable
85.87GB/35.26s fold without retry storm. Profile continuation76986.527/s is NOT
representative acceptance. No benchmark or stop request active. Next decode
remaining waits/CPU, choose measured common read/validation or remaining owner
restriction, implement and qualify; all-phase comparisons remain required.
Graph and wider M3–M8 remain unfinished. No config changes/new control.

CURRENT 2026-10-07T08:56Z: parallel candidate6tl_fc0q PASS08:53:03Z;
raw restored before the next launch. NewOrder23853.538/s,Payment63212.838/s,
OrderStatus71685.344/s,Delivery12044.869/s,StockLevel10180.028/s;
load2978521.343/s. Payment+4.22%vscommon c_erqzj5 but19.43%below Rocks;
OrderStatus-9.20%,Delivery-0.88%,StockLevel+8.80%. All validationsPASS;
reopen29.8803s,peakRSS2796976KiB. A comparable85.87GB/35.26s optional fold
occurred without the retry storm. No across-phase win or parent completion.

Focused Payment capture RUNNING on that completed DB:
/mnt/nvme1/axiom-relational-payment-after-parallel.20261007.2qrq9cci,
unit axiom-ycsb-eval-payment-after-parallel-2qrq9cci.service,
main3616762,native3616788/startticks177372478,started08:55:22Z.
No stop request. Engine/source/harness frozen until native/perf/validation/raw
restoration complete. Diagnostic gate2qrq9cci PASS08:54:18Z,384frozenfiles;
engine hashes equal representative6tl_fc0q. No configuration/new control run.
This continuation changes its Payment totals; original logs remain immutable.

Question: after removing preparation serialization, is remaining Payment time
in key/publication ownership or in point reads? The former selects its measured
owner work; the latter selects measured read-path CPU/I/O work. Reuse earlier
Payment+Delivery profile for common costs, don't restart a broad audit. Next
finish capture, decode frozen analyze-profile.py on exact Payment boundaries
and nativePID, implement the evidenced next restriction. Graph/M3-M8 remainopen.


CURRENT 2026-10-07T08:42Z: fresh1B parallel-preparation candidate RUNNING,
/mnt/nvme1/axiom-relational-parallel.20261007.6tl_fc0q,
unit axiom-ycsb-eval-relational-parallel-6tl-fc0q.service,
main3607720, native3607753/startticks177290397, started08:41:42Z.
No stop request. Source/harness frozen through five phases, model/reopen and
raw restoration. Gate150302hku19 PASS26core; gate1516tl_fc0q PASS14final
batch/scan/memory plus both-engine fixtures/reopens and production preflights.
Frozen403files; readiness517386018816B vs429496729600B. Retained Rocks
l52_2832 reused with unchanged receipt/output hashes; no control rerun.
Resource sampler binds native PID/start ticks and exits with native.

Candidate removes the global preparation dependency for fitting single-shard
point batches using shared admission and ordinary writer hazards. Exclusive
capacity/spanning paths, snapshot fallback and ingestion retain their fences;
exclusive waiters stop new shared admission. No resource settings changed.
Next monitor full run, compare every phase and Delivery compaction transitions
against common c_erqzj5 and retained Rocks. Payment remains unresolved until
representative improvement; graph and remaining M3-M8 remain open.


CURRENT 2026-10-07T08:40Z: concurrent-preparation core gate150302hku19
PASS26tests. Gate1516tl_fc0q RUNNING (exec54073), final14batch/scan/memory
cases PASS; now builds workload binaries, then both-engine fixture/reopen/model
and production preflight. Prior gate failures and exact fixture corrections
are preserved in atomic-batch-decision.md. Implementation unchanged since core
qualification; final fixture covers key-selected spanning rollback too.
No benchmark or stop request active. Next freeze/run fresh1B relational
candidate, retained Rocks l52_2832, unchanged config. Preserve all-phase and
large-compaction Delivery guardrails. Payment60650.472/s vsRocks78449.967/s
is unresolved; graph and parent M3-M8 remain unfinished.


CURRENT 2026-10-07T08:33Z: common-cost c_erqzj5 PASS08:23:55Z;
raw restored, native and resource sampler exited. Results appended to the
relational report and atomic-batch decision. Delivery12152.375/s (+36.02%,
1.340xRocks) through a comparable75.11GB/36.27s optional fold, with no prior
retry storm. OrderStatus78943.951/s, StockLevel9357.029/s. Payment60650.472/s
(-3.19%,0.773xRocks) remains unresolved; NewOrder23066.199/s (-2.36%,1.658x).
All model/aggregate/reopen checks PASS; reopen30.842s,peakRSS2817584KiB.

Next measured candidate implemented, unqualified: fitting point batches share
preparation admission and use existing writer hazards and single-shard private
append. Capacity/spanning paths and snapshot fallback/ingestion remain exclusive;
queued exclusive owners stop new shared admission. Publication fences, memory
bounds and config unchanged. Gate1505u6snm75 RUNNING (exec53318), core26tests
with new independent publication/snapshot/exclusive admission/retirement fixture.
Next inspect results, resolve only concrete qualification failures, then
scan/memory/both-engine fixture/preflight gate and fresh1B candidate against
retained Rocks l52_2832. No benchmark or stop request active. Parent Payment,
Delivery regression guardrails, graph and wider M3-M8 remain unfinished.


CURRENT 2026-10-07T08:12Z: fresh1B common-cost candidate RUNNING,
/mnt/nvme1/axiom-relational-common.20261007.c_erqzj5,
unit axiom-ycsb-eval-relational-common-c-erqzj5.service,
main3554139, native3554172/startticks177112900, started08:12:07Z.
No stop request. Source/harness frozen through five phases, model/reopen and
permission restoration. Gate148nfn0vgkl PASS34core/fold/admission tests;
gate149c_erqzj5 PASS10scan/memory plus both-engine fixtures and production
preflights. Frozen403files; readiness517488508928B vs429496729600B. Retained
Rocks l52_2832 receipt/output hashes unchanged, no new control. Raw pool last
reported1.464TB allocated of2.199TB (common-profile final resource event).

Includes shared memtable sequence pruning, combined temporary-owner register/
acquire and borrowed key comparison, and no-progress compaction wake suppression.
No engine/workload resource changes. Next monitor entire sequence and compare
all aggregate phase rates, latency, resources and cleanup against prior Axiom
and retained Rocks; inspect admission retry counts/Delivery geometry. A healthy
Delivery interval without the giant-fold transition alone cannot clear the
prior regression. Parent modifying performance, graph and M3-M8 remain open.


CURRENT 2026-10-07T08:07Z: common profile zm6fp3df PASS07:37:09Z,
raw restored; CPU/scheduler/resource attribution for Payment AND Delivery
complete. No benchmark/stop request active. Details in atomic-batch-decision.md
and results/20261007-relational.md. Shared costs: point reads, memory/routing
and version validation; snapshot waits now small. Payment also49.999caller-s
key ownership and41.030batch write waits. Healthy diagnostic Delivery does not
clear qff75n8m's regression; no corresponding giant merge occurred.

Candidate adds shared memtable sequence pruning, combined temporary-owner
registration/acquisition with borrowed key comparison, and suppresses broadcasts
on compaction refusals whose dependency has not changed. Gate147pie8eski26core
PASS. Gate148nfn0vgkl RUNNING (exec63080), focused admission plus fold/retirement
and core regressions. Existing polling and real-progress wakeups unchanged.
Next qualify scan/memory and both-engine fixtures/configuration, freeze fresh1B
full relational candidate and compare to retained Rocks l52_2832. No control
rerun or config changes. Parent modifying performance, Delivery regression,
graph and remaining M3-M8 are unfinished. No candidate performance acceptance.


CURRENT 2026-10-07T07:24Z: Fresh common-bottleneck profile RUNNING,
/mnt/nvme1/axiom-relational-common-profile.20261007.zm6fp3df,
unit axiom-ycsb-eval-relational-common-profile-zm6fp3df.service,
main3483504, native3483531/startticks176817135, started07:22:49Z.
No stop request. Source/harness frozen until native/perf/validation/reopen and
raw restoration complete. Fixture gate zm6fp3df PASS07:20:53Z; fresh diagnostic
driver reuses relational.cpp operations with the same complete sequence and
configuration, adding perf FIFO boundaries around Payment AND Delivery only.
Engine include/src hashes equal the completed qff75n8m candidate. Frozen388files,
headroom529198100480B vs429496729600B. No new Rocks control. This new namespace
does not mutate qff75n8m. Monitor with /tmp/axiom-profile-progress.py PACKET.

Author steering: analyze ALL phases below Rocks and identify shared causes;
do not selectively optimize Delivery or dismiss its regression. Sub-Rocks phases
are Payment and Delivery. Compare CPU/off-CPU wait owners and background work
for both in this same fresh run, preserving other phases as guardrails. Captured
diagnostic-start/end events provide native PID and exact monotonic bounds;
decode only after perf finalizes. A reopened continuation could miss Delivery's
transient and is not the selected diagnostic. No candidate accepted yet.

Completed qff75n8m PASS07:12:58Z, raw restored. Full result appended to
bench/workloads/results/20261007-relational.md. NewOrder23623.552/s (1.698xRocks),
Payment62645.958/s (0.799x), OrderStatus69450.537/s (3.855x), Delivery8934.207/s
(0.985x), StockLevel9010.840/s (3.569x); load2703324.979/s. All16NewOrder
callers87.6k–90.4k attempts, max22.696ms vs prior60.298s. Delivery−38.28%
vs prior14476.274/s; p99upper10.224ms vs3.080ms. It falls to3–6k/s between
~10–45s then recovers to15–16k/s. Scan work per attempt decreased; no caller
starvation. Optional tier2→3 bucket51 merge lasts35.19s during the slow interval,
admits77.48GB, and overlaps162704 zero-I/O L0 admission attempts/output-ID waits.
Payment has no retry storm, so this does not establish a common cause. Existing
AXIOM_INSTRUMENT=0 smoothing I/O zeros are not valid absence-of-I/O evidence.
Next decode the current shared-phase profile, implement measured common limits
and Delivery-specific issues as warranted, qualify and verify representative
results. Payment gap, Delivery regression, graph and M3-M8 remain unresolved.

CURRENT 2026-10-07T07:01Z: Fresh1B overlap candidate RUNNING,
/mnt/nvme1/axiom-relational-overlap.20261007.qff75n8m,
unit axiom-ycsb-eval-relational-overlap-qff75n8m.service, main3474228,
native3474261/startticks176686336, started2026-10-07T07:01:01Z.
No stop request. Source/harness frozen through all phases, validation/reopen
and permission restoration. Gate144 txk6x6qy PASS26core; gate145 qff75n8m
PASS10scan/memory and both-engine fixtures/production preflights. Frozen402files.
Readiness529349996544free bytes vs429496729600required; retained Rocks
l52_2832 receipt/output hashes unchanged. No new control or configuration change.

Includes one-time transaction activation, snapshot/private-preparation overlap,
and memory-winner pruning of old disk routing. Next monitor to completion,
inspect all16NewOrder caller progress, compare aggregate phase throughput,
latencies/resources/cleanup against retained evidence. This candidate is not
yet performance-accepted. Parent modifying performance, graph and remaining
M3-M8 functionality/evaluation remain unfinished.

CURRENT 2026-10-07T06:57Z: Payment diagnostic bs070_v0 PASS06:38:58Z;
native/perf/decoders exited and raw permissions restored. Timed Payment:
3725248 commits, 26132 conflicts, 62087.107 commits/s, balanced16callers.
Summed caller off-CPU seconds: reads494.151 (484.990 customer pread),
batch64.421, snapshot63.748, key access31.252, validation0.126.
Zero lost samples;70out-of-order events. Complete attribution and CPU reports
are in the diagnostic packet. This continued pq0oqwpm's retained database;
final totals696096NewOrders/7057001Payments/1763496122536cents/868598Deliveries.

Implemented candidate: snapshot registration can overlap private batch copying
when history is protected and earlier writers have completed; an unsuccessful
attempt releases its fence before the existing drain path. A visible memory
winner at/above the published disk maximum skips disk routing. Concurrent
first activation uses one exclusive drain via call_once. No resource settings
changed. Core gate144 txk6x6qy is RUNNING, exec58399. Next gate145 scan/memory
and both-engine fixtures/preflights, then freeze a fresh1B relational candidate
against retained Rocks l52_2832. Do not claim a speedup until that run passes.
Parent modifying performance, graph and remaining M3-M8 work remain open.
No measured benchmark or stop request active.

CURRENT 2026-10-07T06:36Z: Payment diagnostic RUNNING, packet
/mnt/nvme1/axiom-relational-payment-profile.20261007.bs070_v0,
unit axiom-ycsb-eval-relational-payment-profile-bs070-v0.service, main3452801,
started2026-10-07T06:36:09Z. Native identity in diagnostic-config when emitted;
sudo/perf wrapper PID/start ticks bound in profile-status.json. No stop request.
Core gate14353mhwwf0 PASS26tests; diagnostic fixture bs070_v0 PASS.
One-time activation fix included; measured timed Payment behavior otherwise
matches completed pq0oqwpm candidate. Profile continues that retained DB and
will change Payment totals; original benchmark logs stay immutable.

CaptureCPU99Hz and scheduler switches through one original60s Payment phase,
unchanged16callers/profile/settings. Source and harness frozen until native,
perf, validation/reopen and permission restoration finish. Next decode frozen
analyze-profile.py with this run's native PID/phase CLOCK_MONOTONIC bounds.
Canonical stack grouping removes unknown thread-root fragmentation; inclusive
caller CPU and background self symbols emitted in the same pass. Then implement
the measured remaining restriction and fresh1B comparison; parent still open.

CURRENT 2026-10-07T06:32Z: measured candidate pq0oqwpm PASS06:30:00Z,
raw restored. Full comparison appended to results/20261007-relational.md.
NewOrder11493.275/s, Payment55528.726/s, OrderStatus69489.225/s,
Delivery14476.274/s, StockLevel9741.308/s; load3506840.417/s.
NewOrder9of16callers completed only625attempts; others87k–102k, max60.298s.
Source reveals concurrent first callers each queue for exclusive activation,
then starve behind active shared readers. Continuation validation activated
transactions before profiling, so it did not reproduce this fresh-start race.

Implemented call_once completion for first activation; deterministic barrier
regression requires one exclusive drain and all independent first commits.
Gate14353mhwwf0 running (exec98905), core26tests. No benchmark or stop request.
Next qualify diagnostic against current engine and profile Payment only on
completed pq0oqwpm DB (mutates retained child with aggregate/reopen checks).
Use updated CPU/wait attribution to choose remaining Payment fix, then qualify
and run combined fresh1B candidate to verify startup progress and throughput.
Parent modifying performance/graph/M3-M8 unfinished; no config changes.

CURRENT 2026-10-07T06:19Z: Measured-cost candidate RUNNING, packet
/mnt/nvme1/axiom-relational-measured.20261007.pq0oqwpm,
unit axiom-ycsb-eval-relational-measured-pq0oqwpm.service, main3426406,
native3426439/startticks176436982, started2026-10-07T06:19:27Z. No stop request.
Gate1415bqocjo3 PASS26core; gate142pq0oqwpm PASS10scan/memory tests and both
engine fixtures/reopens/production preflights. Frozen402files. Readiness
533033926656free bytes vs429496729600required. Retained Rocks l52_2832
receipt/output hashes verified unchanged; no new control run.

Source/harness frozen through load, five phases, native/model validation,
reopen and final cleanup. Candidate removes fitting-transaction flush wakes
and skips old-disk conflict routing via one published maximum sequence.
No allocator/workers/memory/cache/routing/FPR/storage configuration change.
Next monitor and compare complete end-to-end evidence. Parent modifying
performance, graph and remaining M3-M8 functionality/evaluation unfinished.

CURRENT 2026-10-07T06:15Z: Modifying profile attribution complete. Payment's
major waits are batch mutex (381.693 caller-seconds) and snapshot starts
(160.531); point reads111.063, key access8.281. CPU confirms per-transaction
flush broadcasts dominate non-wait batch samples (1547/(3505-1180)); validation
routing is13194/30438caller samples. Both decoders and CPU extraction finished;
packet zprayimt holds all outputs. Zero lost samples,1392out-of-order warning.
No benchmark or stop request active.

Implemented candidate, not yet qualified: point batches request pipeline drain
only for actual pressure/capacity demand; published maximum sequence permits
conflict validation to skip all older disk routing after pinning memory owners.
One scalar bound, no resource/config changes. Tests cover fitting-batch drain
independence and validation progress while routing is held, then flushed point/
range conflicts and reopen. Next execute gate141 core regressions, gate142
workload fixture/preflight, then fresh1B candidate against retained Rocks.
Global preparation/snapshot mutex remains; do not declare parent objective
complete from this candidate. Graph and remaining M3-M8 follow.

CURRENT 2026-10-07T06:03Z: Modifying profile zprayimt PASS06:02:40Z;
raw restored, native/perf exited. Final totals1645283NewOrders/3987770Payments/
996454106370cents/937317Deliveries. Before/after/reopen PASS.
Profiled rates NewOrder18117.273/s and Payment32443.952/s. Payment reproduces
the remaining gap; NewOrder is faster after reopen than immediately after load,
so this continuation alone cannot attribute the fresh-load slowdown. Do not
claim that gap solved from a diagnostic rate.

Decoders active: exec sessions36644(NewOrder),94294(Payment), using frozen
analyze-profile.py, native PID3405243, exact per-phase CLOCK_MONOTONIC bounds,
--no-inline/--ns/--show-switch-events. perf.data16676039336bytes. A premature
decode before perf finalized produced empty results; preserved as
attribution-PHASE-premature.json with original decode logs. Do not use those.
Final outputs attribution-new-order.json and attribution-payment.json,
decode-PHASE-final.log. Separate native Payment CPU report also running.
No benchmark or stop request active. Next read these CPU/wait distributions,
attribute any major lock waits to owner work, then implement measured remaining
restriction. Preserve profile-versus-fresh-load comparability limitation.

CURRENT 2026-10-07T05:57Z: User explicitly demands measurement of remaining
NewOrder/Payment bottlenecks before more point-transaction changes. Combined
profile RUNNING: /mnt/nvme1/axiom-relational-modifying-profile.20261007.zprayimt;
unit axiom-ycsb-eval-relational-modifying-profile-zprayimt.service, main3405217, native3405243,
started2026-10-07T05:57:00Z. No stop request. Preserve tracked lifecycle and
keep engine/harness frozen through capture/validation/close.

Full snapshot/index candidate zfe_qq7p PASS05:55:17Z; raw restored before this
new profile. Rates: load2794752.955/s, NewOrder9137.660/s, Payment34017.921/s,
OrderStatus69669.905/s, Delivery15621.636/s, StockLevel8222.464/s. Delivery
is22.35x previous/1.72x Rocks; NewOrder and Payment still below Rocks. Read-only
phases remain above Rocks but lower than prior candidate. Load regressed3.5%.
Reopen29.466673s; peakRSS2923228KiB; all validation/cleanup PASS. Prior totals
558230NewOrders/2041099Payments/510014465454cents/937317Deliveries are now
being extended by this diagnostic; original measured logs remain immutable.

Diagnostic fixture vq8vll3_ PASS05:56:10Z. Profile separately enables CPU99Hz
and every scheduler switch during60s NewOrder and60s Payment, with unchanged
16caller/engine settings. Payment history IDs continue above the actual stored
maximum, not committed-count estimates. TransactionPhase takes optional
history_base default0; normal workload behavior unchanged. No engine change.
Question: divide caller CPU and off-CPU time among point reads, validation,
key access, batch preparation/publication, and snapshot begin. Attribute held
locks to owner work before choosing the next fix. Frozen analyzer accepts the
phase name, excludes main thread, writes attribution-PHASE.json. After profile
PASS decode both intervals, implement the measured remaining restriction,
qualify and compare candidate against retained Rocks. Do not stop at diagnosis.
Parent modifying performance, graph and remaining M3–M8 work unfinished.

CURRENT 2026-10-07T05:44Z: Snapshot/index candidate RUNNING.
Packet /mnt/nvme1/axiom-relational-snapshot.20261007.zfe_qq7p;
unit axiom-ycsb-eval-relational-snapshot-zfe-qq7p.service, main3396505,
native3396539/startticks176221387, started2026-10-07T05:43:31Z.
No stop request. Serial benchmark lock held. No engine/harness edits, builds or
tests during this representative arm. Monitor load, five transaction phases,
validation, reopen and cleanup; reuse retained Rocks l52_2832 output/receipt.

Gate139 uf19cvcd PASS26core tests; final gate140 zfe_qq7p PASS10scan/memory
regressions, both-engine relational fixtures, exact aggregates/reopens and
production preflights. Configuration unchanged; readiness550343323648free bytes
against429496729600required. Candidate removes fixed-snapshot publication retries,
enables budget-accounted ordered memtable views, and restores direct bounded
Scan with its actual limit (existing I/O/corruption tests unchanged).
All index arrays, control owners, run vectors, merge/sort scratch and reader-
retained views remain charged in existing shard resident limits, with flush
workspace preserved. Budget refusal falls back to old index plus tail.
No performance acceptance yet; modifying transaction throughput, remaining
commit preparation serialization, graph and parent M3–M8 work remain open.

CURRENT 2026-10-07T05:29Z: Delivery diagnostic completed PASS05:27:45Z.
Packet /mnt/nvme1/axiom-relational-delivery-profile.20261007.8dyid15z;
unit axiom-ycsb-eval-relational-delivery-profile-8dyid15z.service,
main3355992, native3356067, started05:25:24Z. Raw permissions restored.
No benchmark or stop request active. Retained per-key DB now85344deliveries
(after43362diagnostic commits);416607NewOrders/577113payments/144106219814cents
unchanged. Before/after/reopen validation PASS; original measured logs unchanged.
Fixture gate dhp76byi PASS05:20:04Z, no configuration change.

Measured43386attempts,301999ScanOnce calls (6.96 per attempt),104298033788
memtable tail records, zero index builds.92387/93566 caller CPU samples are in
transaction scans; only0.335 summed caller-seconds wait in batch writes and0.074
in snapshot start. This Delivery slowdown is CPU spent scanning/retrying, not
commit-gate waiting.719024 scheduler samples,94061 all-thread CPU samples;
no lost records reported,5out-of-order events. Main thread excluded.

Implemented/unqualified: fixed-snapshot Get/iterator/MultiGet/Merge no longer
retry logical publications. Snapshot sequence fence, version retention and
physical source leases remain; latest Get retains publication protection.
Deterministic regression holds logical publication and checks snapshot Get,
MultiGet and both iterator directions before/after flush, including newer Put,
Delete and range deletion. Bounded ordered-index construction is implemented; all live index and temporary
allocations are charged before allocation, including retained reader views.
Build complete existing blocks and keep the tail readable on budget refusal.
Gate139 pe9j46xi PASS26tests05:37:25Z. Gate140 5jar2r79 exposed Scan
overread through iterator paging (limit/coverage fixtures), with8other tests
passing. Bounded Scan now directly uses one snapshot ScanOnce with requested
limit and retains the output-offset guard. Gate139 uf19cvcd PASS26tests05:41:09Z.
Gate140 zfe_qq7p now qualifies scan/memtable regressions, both-engine relational
fixtures and production preflight. Prior rxp7phhe is a preserved C++17 compile
failure corrected using allocator-aware shared_ptr construction. Next complete
core/workload gates, then representative candidate against retained Rocks.
Parallel commit preparation remains unresolved; Delivery evidence does not
establish it as the dominant gap for the other modifying phases. Parent M3–M8
performance/functionality and later graph evaluation remain unfinished.

CURRENT 2026-10-07T05:02Z: Per-key transaction candidate RUNNING.
Packet /mnt/nvme1/axiom-relational-perkey.20261007.2eogyqw9;
unit axiom-ycsb-eval-relational-perkey-2eogyqw9.service, main3347176,
native3347209/startticks175971042, started2026-10-07T05:01:48Z.
No stop request. Serial lock held. No engine/harness edits, builds or tests
while this representative arm runs. Follow comparison.json/tracked-service.status
and axiom.jsonl/log; finish validation and close, then compare all five phases
with the retained Rocks baseline. Original/shared/profile evidence preserved.
Gate137 PASS26 focused core tests; gate138 PASS both engines' small/contended
relational fixtures, aggregate/model/reopen checks and exact production preflights.
Readiness confirms unchanged settings, retained control hashes and400GiB gate.
No allocation/worker/cache/routing/FPR/compaction/storage configuration change.
Parent transaction performance and later graph/M3–M8 acceptance remain unfinished.

CURRENT 2026-10-07T04:59Z: Profile complete PASS, candidate model replacement
building in gate137 /mnt/nvme1/axiom-semantic-ops-gate137.20261007.v2mbuo8r.
No benchmark or stop request active. Profile packet:
/mnt/nvme1/axiom-relational-profile.20261007.glgtf_hc;
unit axiom-ycsb-eval-relational-profile-glgtf-hc.service, main3329189,
native3329216,04:45:05–04:47:31Z. Raw permissions restored. Candidate retained
namespace now has177,988 NewOrders after97,444 diagnostic commits; payments/
deliveries unchanged. Before/after/reopen totals pass. Original measured logs
remain unchanged. Capture uses the same profile/callers and NewOrder code.

Profile found866.05 caller-seconds waiting in DB::BeginTransaction+0xf2 for
exclusive family-registry ownership, ~90% of16×60seconds. Validation stripes
account12.10seconds.5982 CPU samples and1.51M scheduler samples recorded;
see decision.json for exact counts/coverage and the main-thread join exclusion.
Do not attribute the whole performance gap to stripe count. User explicitly
requested replacing coarse conflicts with per-key/per-row access ownership.

Implemented/unqualified: remove256 validation stripes; reuse exact-key/range
TransactionLockManager across writes/commit validation/pessimistic access.
Short bookkeeping mutex is released before reads/publication. Key entries live
only with active owners. Sticky activation drains bypassing writers once;
subsequent BeginTransaction holds shared family ownership. Capture conservative
predicate epoch before snapshot to avoid accepting a concurrent phantom.
Deduplicate written/tracked read keys, skip old runs via immutable max-sequence
bounds while retaining recent/mixed/range deletion checks and active snapshots.
No configuration changes. New regression holds a commit while colliding old-
stripe key writes and another transaction start/commit must progress. Same-key
write must remain blocked; lock entries reclaimed. Gate137 covers core plus
snapshot/Merge/range/ingest/checkpoint/backup interactions. Next qualify workload
fixtures/config and run same1B candidate vs retained Rocks control. Parent
transaction performance, graph and remaining M3–M8 acceptance unfinished.

CURRENT 2026-10-07T04:40Z: Shared-generation candidate completed PASS04:31:49Z.
Packet /mnt/nvme1/axiom-relational-shared.20261007.2c27aqfs;
unit axiom-ycsb-eval-relational-shared-2c27aqfs.service is inactive/MainPID0.
Native3317997 exited0; raw permissions restoredroot:disk0660. No stop request.
Rates/s: NewOrder1342.169, Payment2512.932, OrderStatus2306.026,
Delivery786.719, StockLevel1926.562. Functional/reopen checks pass. This is an
improvement but transaction performance remains unresolved against retained
RocksDB13914.032/78449.967/18015.424/9067.966/2524.532.

Active question: attribute NewOrder caller time to validation-lock waiting,
full-key validation work, and batch/snapshot publication dependencies. Profiling
continuation will use the retained candidate child (no reload), unchanged resource
profile and same NewOrder workload. Prior/final totals and reopen must validate;
record that the candidate DB is mutated by the diagnostic, preserve measured logs.
CPU/scheduler capture qualification uses only a private small fixture first.
Do not increase stripe count or alter any resource setting. Once the profile
identifies the dependency, implement, qualify and rerun Axiom against the retained
Rocks baseline; then resume graph and remaining M3–M8 acceptance. Parent remains
unfinished. No engine/harness edits or builds during representative measurement.

Implemented point/Merge atomic batches append unpublished records to ordinary
active shard arenas/logs, then publish heads under sequence/reader fences.
Only capacity rotates generations. No per-record staging array or batch-size
constant. Private record/arena cursors rewind on failure; touched extent pages
stay charged. Record slots remain32B and flush views8B. Range-marker batches
still use their immutable-index generation path; this is not transaction work.
Gate133 PASS19 focused tests including generation reuse/no-flush, snapshots,
atomic visibility, Merge, transaction, no_slowdown, rollback and all flush modes:
/mnt/nvme1/axiom-semantic-ops-gate133.20261007.49cb_pz5.
Gate134 PASS3 further multi-shard/capacity/refusal tests plus both engines'
concurrent relational fixtures, reopen/model checks and production preflights:
/mnt/nvme1/axiom-semantic-ops-gate134.20261007.5iq4qqsa.
Gate136 PASS12 runner tests and frozen candidate readiness, inheriting unchanged
native qualification from134; only runner/control-reuse tooling changed:
/mnt/nvme1/axiom-semantic-ops-gate136.20261007.2c27aqfs.
Gate135 readiness caught new private namespace identity being compared as a
setting. Fixed by excluding only that already-bound identity from cross-packet
configuration comparison; no DB opened in the rejected packet945odlwq.

400GiB scratch gate preserved. Reclaimed only2798 WAL files/187,168,997,376B
from stopped September WiredTiger pilot54fQAzHU after MainPID0/inactive, all
three old PIDs absent and lsof empty. Other DB files/metadata and external
evidence preserved; metadata copied/checksummed. Receipt:
/mnt/nvme1/axiom-native-pilot.54fQAzHU/wal-cleanup-20261007.json.
Baseline report: ../../bench/workloads/results/20261007-relational.md.
Continue through candidate completion/validation/close, compare to retained
baseline, resolve measured issues, then resume graph/remaining M3-M8 acceptance.

CURRENT 2026-10-07T04:10Z: Both relational native arms and validators PASS;
Rocks continuation and post-calibration completed04:02:57Z. No run or stop
request remains active. Original failed setup evidence is preserved separately.
User identified and rejected the per-transaction sealed memtable generation.
Immediate authorized work is shared-active-memtable atomic batch publication,
focused correctness qualification, then the same representative Axiom relational
evaluation against this retained Rocks baseline. Graph evaluation remains
authorized but follows this transaction fix. Do not stop at baseline reporting.
No allocator, worker, memory, cache, routing/FPR, compaction or storage changes.

Final baseline committed/s Axiom/Rocks: NewOrder59.8339/13914.0319,
Payment154.0075/78449.9673, OrderStatus1687.8377/18015.4243,
Delivery134.7625/9067.9659, StockLevel1872.0939/2524.5325.
Rocks peakRSS5,240,680KiB. This baseline rejects transaction performance;
functional validation alone does not accept the prototype's design.
Decision and invariants: atomic-batch-decision.md. Reopen optimization stays closed.

CURRENT 2026-10-07T03:47Z: Axiom relational arm PASS, including native final
completion and Python validator. Load999,561,142 records303.971519335s
(3,288,338.145/s). Committed transaction rates: NewOrder59.8339/s over167.1126s,
Payment154.0075/s over64.9254s, OrderStatus1687.8377/s over60.0259s,
Delivery134.7625/s over74.1972s, StockLevel1872.0939/s over60.0285s.
Modifying phases each committed9999 with1conflict; read phases had0conflicts.
Updated/reopened stored totals PASS; reopen35.293163542s; peakRSS2,822,852KiB.
No live profiling/attach or engine/configuration change occurred. Only read-only
logs/proc accounting used to check initial NewOrder delay. Private-generation
batch publication is a concrete follow-up cost to assess after full comparison.

Original pair wrapper3256485 ended FAILED03:45:12Z only because RocksDB Open
could not mkdir the missing parent rocksdb/ directory. Native3303629 ran~5ms,
emitted config+failure only, loaded ZERO records. Axiom and successful
pre-calibration remain preserved. Rawroot:disk0660 restored. Original unit is
failed/MainPID0. Do not overwrite that failed comparison.json or native output.

Corrected only filesystem-parent setup and canonical UTC spelling expected by
existing guarded stop tool;10/10 runner tests passed under serial lock before
continuation. Frozen continuation code/receipt at packet/resume-tooling/.
ROCKS FIRST MEASUREMENT RUNNING in
axiom-ycsb-eval-static-relational-rocks-l52-2832.service, main3303720,
native3303739/startticks175523930; started03:47:17Z.
Packet /mnt/nvme1/axiom-relational-prepared.20261007.l52_2832.
Track comparison-resumed.json, tracked-service-resumed.status,
rocksdb-resumed.jsonl/log and service-resumed.log. New coordinator preserves the
prior Axiom/pre-calibration hashes, identical native binary/config/DB path and
requires the exact missing-parent failure before resuming. No Axiom repeat,
new configuration or repeated baseline. Pre-calibration finished03:45:12Z;
setup repair adds~125s before Rocks load, report that interval when comparing.
No stop request. Do not carry original timestamps/PIDs to this replacement.

Continue through Rocks native/model/reopen and post-calibration, then record
comparative results and continue remaining authorized functional evaluations.
Graph packet prepared; its parent directory must be created before launching
old frozen runner, and its tracked UTC requires canonicalZ spelling (or use
qualified corrected runner with a separate recorded tooling receipt). Preserve
engine/profile files. First resolve unchanged400GiB headroom after relational;
only authorized disposable scratch DB files may be reclaimed with evidence.

CURRENT 2026-10-07T03:31Z: User explicitly directed execution of the prepared
comparison and clarified that representative evaluation is the objective. The
previous approval barrier was an incorrect narrowing of that direction. Do not
ask again for first equivalent-functionality Axiom/RocksDB evaluations needed
by the authorized M3-M8 plan. Preserve all established configuration and reject
unjustified repeats/tuning; failed candidates do not finish the parent task.

RELATIONAL COMPARISON RUNNING since03:30:39.564897Z:
packet /mnt/nvme1/axiom-relational-prepared.20261007.l52_2832
unit axiom-ycsb-eval-static-relational-l52-2832.service
main3256485, native Axiom3256530/startticks175424145.
Wrapper holds the serial lock across Axiom, Rocks filesystem calibration, Rocks
native run, validators and permission restoration. No stop request. Native
load reached98,041,600/999,561,142 records at25.0005s. All frozen file/library
hashes, exact effective production settings, service limits and device checks
passed before Open. Raw pool retained; child namespace only, no format/reload.
Do not mutate frozen engine/harness sources or run concurrent builds/tests/perf.
Monitor comparison.json, tracked-service.status, axiom.jsonl/axiom.log then Rocks
outputs; keep progress updates within60s. Continue through final comparison and
remaining M3-M8 acceptance. Graph packet is separately prepared; launch its first
pair after relational completion and required capacity check/authorized scratch
reclamation. No automatic retry or additional control is queued.

CURRENT 2026-10-07T01:12Z: Remaining semantic/operational work advanced; reopen
optimization stays closed. Incremental BackupEngine, persisted public OPTIONS,
axiom-tool backup/restore and cold stats properties are implemented and qualified.
Graph and relational public-API drivers now qualify against RocksDB. The latter
stores real table rows and a secondary index and exercises five transactional
operations; it is TPC-C-style, not TPC-C compliant. See workloads.md for schemas,
precise accounting, evidence and unfinished acceptance criteria.

Gate129 PASS four concurrent relational fixtures and both production preflights:
/mnt/nvme1/axiom-semantic-ops-gate129.20261007.utqed8ep (wrapper3244215 exited).
Gate130 PASS7 core tests, including current options/backup/checkpoint and private
pool root/child isolation on both routing paths:
/mnt/nvme1/axiom-semantic-ops-gate130.20261007.bvmqkx75 (wrapper3245839 exited).
Gate131 PASS latest adapter's actual external mount ownership, namespace collision
refusal, root/child reopen, both workloads/engines and four exact production
preflights: /mnt/nvme1/axiom-semantic-ops-gate131.20261007.yqobx9co
(wrapper3252128,01:03:27->01:04:33Z,session43663 reaped). The child namespace did
not change any retained-root files in the core test. No retained raw access.
Gate132 PASS7 runner failure tests and frozen packet/preflight verification:
/mnt/nvme1/axiom-semantic-ops-gate132.20261007.l52_2832
(wrapper3254115,01:09:19->01:09:20Z,exited). Failure tests cover file/library drift,
retained-root targeting, headroom, tracked service identity, child failure,
permission restoration failure and refusal of automatic retries.

Prepared but NOT LAUNCHED:
/mnt/nvme1/axiom-relational-prepared.20261007.l52_2832
/mnt/nvme1/axiom-graph-prepared.20261007.l52_2832
Each preserves qualified binaries, compile receipts, source, effective native
configuration, profile, commands, validators and dynamic-library hashes. No
representative graph/relational performance claim. Proposed first next pair:
relational999,561,142 physical records (941,901,142 table/queue rows and57,660,000
index entries),16 writers/96 readers/60s phases. Graph1B packet ready separately.
Both preserve the exact established engine/service/storage policies. Axiom uses
a new child directory of the existing raw pool; no raw.prepare/format/discard,
root DB replacement or reload exists in this runner. Snapshot1B root is retained.

Filesystem capacity RESOLVED for the first pair at01:10:27Z: reclaimed only2942
SST files/179,224,805,376B from the stopped rejected-configuration aupltuug run
under the standing benchmark-DB disposal permission. Prior unit
axiom-ycsb-eval-static-semantics-1b-ip138tjs.service verified MainPID0/failed,
all four historical PIDs absent and lsof found no DB users. Every non-SST file
and all source/log/profile/result evidence preserved; metadata SHA256 rechecked.
Receipt /mnt/nvme1/axiom-snapshot-precal-retry.20261006.aupltuug/database-cleanup.json
(wrapper3254225 exited,session5314 reaped). Free511,614,554,112B after cleanup;
unchanged400GiB guard remains before every arm. No raw-device access/permission
change, no benchmark or stop request is active, and no commit/push was requested.

NEXT DECISION: obtain approval for the new representative relational RocksDB
comparison under production plan M8 item4, whose previous authorization was for
the completed snapshot pair and excluded additional controls. This functionality
has no existing equivalent baseline. Everything needed to review the proposed
pair is frozen above; no configuration deviation is proposed. After approval,
launch the frozen wrapper in one tracked user systemd service with recorded
limits and its own main PID, monitor through native/Python validation/calibration,
then report the comparison. No automatic retry or second pair is queued.

Parent M3-M8 functionality/performance acceptance remains OPEN. Beyond these
verified APIs/drivers, M7 logging/metrics/background-error handling/shutdown and
cancel/config consolidation, M8 C API/binding coverage/full micro suite and
representative proofs remain. Do not reopen the accepted37.03s optimization or
label bounded fixtures as proof of representative performance. All working
implementation changes remain uncommitted.

CURRENT 2026-10-07T00:47Z: Gate127 PASS for both public semantic adapters,
exact production configuration preflight, and all6 graph fixtures (Axiom/RocksDB:
1009 records degree10,10101 degree100 empty payload,100003 degree100). Every
fixture completed full Get/ordered-scan models after load and reopen, aggregate
read phases, resource reporting and Python accounting validation. Packet:
/mnt/nvme1/axiom-semantic-ops-gate127.20261007.875dscpe; wrapper3242154 exited.
Binaries built/reused at /mnt/nvme1/axiom-semantic-ops-gate125.20261007.w4zak7vl/build.
No representative graph run or raw data access. Gate124 adapter/preflight PASS
packet /mnt/nvme1/axiom-semantic-ops-gate124.20261007.x2z7g_2i.
Gate128 PASS both engines' independent relational table/index model, five
transaction types, snapshot visibility, rollback, conflicting order IDs and
clean reopen. Packet /mnt/nvme1/axiom-semantic-ops-gate128.20261007.oq2hm6y0.
Current next executable action: finish relational.cpp timed workload and its
validator; add target and bounded shared qualification. Relational schema and
operations already exist in bench/workloads/relational_model.h and
relational_operations.h; tests in test_relational.cpp. Graph driver and validator
are graph.cpp/graph_model.h/validate_graph.py. No large benchmark active.

Rejected qualification attempts: gate125 native first graph model PASS but
stdout contained legacy engine text; fixed with existing harness redirection.
Gate126 reused engine and fixed JSON but unnecessary OptimisticTransactionDB
wrapper retained history against8MiB fixture WriteBufferManager and stalled at
40320 load completions.180s subprocess timeout killed/reaped child; wrapper
exited1; status manually reconciled with timeout. Records/logs retained at
/mnt/nvme1/axiom-semantic-ops-gate126.20261007.4nk1hxf2. Graph now opens ordinary
RocksDB; relational/adapter tests explicitly request its optimistic transaction
API. No resource setting changed. Gate127 proves this adapter correction.

The public cold configuration mapper db_options.* and new axiom.stats /
axiom.runs-per-tier properties are implemented and exercised by adapter/graph
gates. routing_fill_target's new default0 preserves previous behavior; production
adapter reads0.785 from the unchanged approved profile. Public Options persistence
roundtrip gate123 predates that additive field; rerun relevant options tests with
future core changes, not a broad rerun campaign.

Storage next check: storage_io.cpp FindVolume maps paths relative to a logical
mount root, and directory_iterator lists only immediate children. The existing
raw pool may therefore support a NEW child database directory alongside the
retained root DB, on the same device and2TiB pool. This has NOT been implemented
or validated yet. First prove coexistence in a private pool fixture and ensure
old root recovery ignores child DBs. Do not raw.prepare, overwrite, reload or
remove the retained1B database. /mnt/nvme1 had310GiB free at00:39Z, so Rocks1B
capacity/compaction overlap also needs an explicit prelaunch capacity check.

CURRENT 2026-10-07T00:27Z: User redirected from accepted reopen work to the
remaining semantics/operations/workload plan. Incremental backup is implemented;
gate122 PASS4/4 in7.53s at
/mnt/nvme1/axiom-semantic-ops-gate122.20261007.tmqnrq0y (wrapper3221931 exited).
Options persistence and axiom-tool backup/restore are implemented; gate123
PASS6/6 in9.64s at /mnt/nvme1/axiom-semantic-ops-gate123.20261007.icqrnc7r
(wrapper3228223 exited). Both gates used Release/glibc and bounded correctness
fixtures under the serial lock; no retained1B access or performance claim.
New files: backup.h/backup.cpp, database_identity.*, options_file.*, axiom_tool.cpp,
test_backup.cpp, test_options_file.cpp. Checkpoint lifetime gates reused through a
private capture API; copied options include the referenced OPTIONS file.
These changes are uncommitted; commit was not requested for this new work.

NEXT ACTIVE WORK: graph adjacency and table/index transactional workload drivers
using the public API and a shared Rocks adapter. Cold public-options mapping is
being factored into db_options.* for identical Open/preflight configuration.
Only new explicit routing_fill_target exposes the existing internal field;
default zero preserves prior behavior. All established benchmark/profile files
and settings remain unchanged. These mapping changes are not yet built.
M7 logger/statistics/error/cancel/config consolidation and M8 C API/shim and
representative graph/transactional proof remain unfinished. Reopen optimization
is closed. Never replace/reload the retained post-v3 1B database to make room for
new workloads. Before representative execution, resolve that storage/lifecycle
constraint without silently substituting a backend or touching retained data.
No active benchmark, build, stop request, new control, raw.prepare or cleanup.

CURRENT 2026-10-06T22:57Z: User-accepted37.028754411s recovery is committed
as9390f79e62d167700b91c347cd3dc20d28b22a92. Commit receipt:
/mnt/nvme1/axiom-qualified-commit.20261006.oy0nbp27/receipt.json,
tree9f55e7559b863e5ed7ce34c98db76fbd072e50ad. Exact qualified recovery sources,
tests and tooling; standalone configuration and all3replay registrations PASS.
Later M6/M7/M8 working sources preserved byte-for-byte. No push. Original
checkpoint4784b24 retains77.917262192s behavior; accepted37.03s is52.48% lower
in these individual runs. M3–M8 overall functionality/performance proof remains
unfinished; do not label the entire production-readiness plan complete.

Optional follow-up yrxj4mcd completed correctness PASS22:55:40Z but is NOT ADOPTED:
Open37.036144476s versus accepted37.028754411s, effectively unchanged. It removed
packed-boundary integer division via bitmap rank. All11recovery gates, both shared
model/profile suites,96callers and sampled retained-data checks passed. Merge
17.7071s vs17.9984s is offset elsewhere; no isolated/repeated-trial improvement
claim. Experimental header/test/qualification changes restored byte-for-byte to
9390f79 after verifying they still matched the frozen candidate. Disposition and
all evidence retained at /mnt/nvme1/axiom-snapshot-recovery.20261006.yrxj4mcd.
Main3207830/native3220643/startticks173770164 exited;
service inactive, rawroot:disk0660 restored. No active benchmark or stop request.
The user has accepted the reopen checkpoint; this optional candidate's result is
not a reason to weaken correctness, change configuration or start a rerun campaign.

Accepted wh_lfr18: validation3.391374269s, close0.522509904s. Phase times:
validation4.40905s, input4.57242s, sort6.66014s, merge17.9984s, trim0.353208s.
Exact1,310,651,421routes,1,501,035,056routing bytes,29batches,45,524,597derived
capacity and identical allocation/mean-presize/growth/trim totals. HWM2,420,596KiB;
CPU121.917434user/3.492828system; read18,736,246,784B/write4,702,208B, no scratch.
Eleven recovery gates and shared model/profile cases PASS. Main3201712/native
3206858/startticks173660597 exited; raw permissions restored. See result report.

Diagnostic jo1xpb0d used accepted binary;13,700samples, zero lost; merge45.83%
of sampledCPU. Its40.625sOpen includes profiling and is diagnostic only. Main
3206990/native3207016/startticks173668922 exited. Annotation requires
--no-demangle with mangled symbol. Profile and annotated assembly are preserved.
The failed qualification packets6xnztm1j/jvo_bcyq had test timeout/coverage
expectation issues, corrected with strict unchanged-engine receipts; neither
opened retained1B data. Never confuse exhaustive fixture runtime with DB Open.

Parent plan still prioritizes M3–M8 over remaining M0–M2. Existing M6 operations
and M7 ingest/checkpoint/encoding gates passed (gate121 covers the latter);
remaining M7 backup/options/logger/metrics/errors/cancel and M8 C API/shim plus
relational/graph workload proof need continuation. Preserve validated profiles,
retained1B post-v3 data and all exact run identities. No new control, raw.prepare,
reload, allocator/worker/memory/FPR/storage change or hardcoded batch capacity.

CURRENT 2026-10-06T21:47Z: Corrected candidate bjyf2qei is QUALIFYING;
unit axiom-ycsb-eval-static-recovery-bjyf2qei.service, main3153337,
started21:41:16Z, root /mnt/nvme1/axiom-snapshot-recovery.20261006.bjyf2qei.
All10 recovery gates PASS, including an independent bit-by-bit HLL register and
exact observation-count oracle. Shared model/configuration checks continue,
then retained1B reopen runs automatically. No stop request; serial lock applies.
Frozen bjyf2qei does NOT include the later parallel-validation draft described below.

Candidate yd69gnhq completed correctness PASS21:39:09Z but is REJECTED for
performance:147.321372659s, versus accepted77.917262192s. It exceeded77.9s
before a five-second99Hz profile was attached; final time includes that short
capture. Exact routes/routing bytes preserved, all29 batches and allocation/
trim counts identical; HWM2,419,820KiB, CPU450.11448user/3.875154system seconds.
Main3140121/native3153084 startticks173300012 exited; unit inactive and raw
permissions restored. Its regression profile captured1697 samples, zero lost.
65.30% sampled CPU was the radix variation-reduction loop, writing adjacent
per-lane reduction cells for every record. Disassembly confirms those repeated
stores and reloads. This identifies the next defect to fix; the short capture does not isolate the packed-stream-copy benefit.

bjyf2qei fixes that specific dependency: reduce into local register values and
publish each lane result once at the completion barrier. Its compiled primary
loop a1410..a1450 contains vector loads/shifts/ORs and no memory stores; see
radix-reduction-assembly.txt in its packet. It also coalesces the unpublished
map's HLL observation count after validation, preserving every atomic register
update and the exact final count. The accepted-binary validation annotation had
59.31% of that function's samples immediately after the per-record locked increment.
No configuration, staging capacity, allocation policy, or worker change.

WORKING DRAFT (unbuilt): independently validate witness files on the existing
four replay workers. Decoder lanes derive from the actual static Zstd workspace
cost and the configured startup pipeline loan; the one-bit route allowance is
not used before the physical count is known. Inputs retain the existing1MiB
per-lane span derived from4MiB/four workers. Independent file descriptors, decoder
state and output buffers permit read/decode overlap across files. No shared
position or nested executor barrier. Workers drain before geometry publication
and before decoder storage is released/reused for the unchanged construction
batch workspace. Shared HLL register maxima remain atomic; counters remain local.
Tests now hold one reader while another must decode, compare distinct per-lane
payloads across input/output boundaries, inject callback failure and require all
lanes drained, verify decoder/staging exclusion, and exercise parallel replay plus
corrupt-witness failure on directory and private pool backends. This draft is
only in the working tree; qualify it after the current candidate completes.
Parent reopen improvement and M3–M8 proof remain incomplete. Commit4784b24 is
the protected accepted77.9s checkpoint. No new control, reload, or scratch.

CURRENT 2026-10-06T21:30Z: Candidate yd69gnhq is BUILDING/QUALIFYING under
axiom-ycsb-eval-static-recovery-yd69gnhq.service. Packet:
/mnt/nvme1/axiom-snapshot-recovery.20261006.yd69gnhq; exact service/native
identities are recorded in queue-status.json and qualification/axiom/reopen-status.json.
No stop request. Serial lock, frozen inputs, unchanged profile and retained-data
reopen-only safeguards remain active. On all gates PASS it measures the same
1B post-v3 database. No reload or new Rocks/control run.

Accepted-binary profile nauyq48v completed PASS21:25:40Z; service3139709 and
native3139733/ticks173226116 exited, unit inactive, raw root:disk0660. Captured
17,299 CPU samples, zero lost. Flat sampled CPU: packed run copy24.63%, merge
kernel24.33%, radix kernels27.97%. Timeline: layout/budget logged by23.0s,
all29 batches and final trim by75.1s; profiled Open77.117s is diagnostic only.
The sample span is80.889s within the81.17s process. Perf timestamps and Python
monotonic timestamps have different origins here; no cross-clock phase attribution
is claimed. The one-second timeline independently covers the entire process.
Do not equate summed CPU percentages with elapsed critical-path contributions.

Candidate decision: remove measured repeated work without changing resources.
Encode global slot/file ordinal/lookahead once in the existing8B records when
the actual geometry fits; radix passes then use shifts instead of dependent
file/level probes. Keep the original8B hash fallback and16B wide fallback, so
this never expands an existing compact representation. Merge fresh output via
the already-tested packed stream writer, writing each payload byte once.
Average chunk presizing, growth, final trim, workers, workspace and decoded
witness validation remain unchanged. Recovery gates now include the independent
packed-stream bit oracle and compact64-bit boundary/fallback integration cases.
Acceptance: same routes/recency, exact final routing bytes, no scratch, same
profile and staging capacity, improvement over unprofiled77.917262192s including
trim/close. Reopen improvement and broader M3–M8 proof remain incomplete.

CURRENT 2026-10-06T21:24Z: Committed the exact qualified recovery/semantics
snapshot as4784b2451a00eb534167881473b6241c36b9b7e9; standalone root CMake
configuration and both replay CTest registrations passed. Commit receipt:
/mnt/nvme1/axiom-qualified-commit.20261006.y21z2189. Later M6/M7/M8 source stays
intact and uncommitted. User reprioritized reopen improvement:77.917s remains
unsatisfactory. Rocks Open was0.488852361s, sampled validation17.962557220s;
Axiom sampled validation2.959314859s. Do not describe sampling as exhaustive
integrity validation. M3–M8 parent remains incomplete; feature expansion is on hold.

Gate121 completed PASS21:12:19Z before this reprioritization: checkpoint,
checkpoint_streaming, encoding, ingest, ingest_streaming and sst_file_writer.
Evidence /mnt/nvme1/axiom-semantic-ops-gate121.20261006.fannwdnq. No performance
claim or retained-data access in that gate.

Current diagnostic: /mnt/nvme1/axiom-reopen-profile.20261006.nauyq48v,
unit axiom-ycsb-eval-static-reopen-profile-nauyq48v.service. See exact native/service
identity in reopen-status.json and tracked-service.status. The accepted92jt4ru2
binary and passed qualification receipts are reused unchanged. It holds the
serial benchmark lock and reopens retained post-v3 data; no reload/control/scratch.
Question: after eliminating most allocation churn, is elapsed reopen dominated
by serial witness validation/decode or by parallel sorting/chunk merging?
Full-process99Hz target-only CPU capture plus per-thread CPU/runnable-wait
counters and phase log timestamps will select the next implementation. If decode/
validation dominates, parallelize within the existing lanes/workspace; if merging
or sorting dominates, remove the measured repeated work. Profiled time is
DIAGNOSTIC, not an unprofiled performance claim. Existing worker/memory/FPR/
allocator/storage configuration is unchanged. No stop request.

CURRENT21:08Z: Average-presizing candidate92jt4ru2 completed PASS21:08:19Z.
Reopen77.917262192s versus80.700377505s for9m0ad6rm (single-run improvement
3.4487%, not a repeated-trial estimate); original1320.086586768s. All29 batches
retain45,524,597 records derived from the same801,365,636B workspace. No hardcoded
batch size. Of25,985,024 chunk merges,23,983,590 reused allocations. Entry
allocations2,001,434, including657,946 growths (2.532% of merges) and1,325,687
average presizes. Final trimming shrank579,555 allocations by19,245,152B.
Exact1,310,651,421 routes,1,501,035,056 routing bytes and9.162070292bits/entry
preserved; model PASS2.959314859s; close0.55520059s. HWM2,421,040KiB,
user172.407314s/system7.863931s. Whole process read18,736,443,392B and
wrote4,706,304B, ZERO scratch I/O. Nine recovery gates, both engines' model/
profile gates and96-caller overlap passed. No CPU profile on measured candidate.
Unit axiom-ycsb-eval-static-recovery-92jt4ru2.service inactive; main3118902 and
native3131392/ticks173121994 exited; raw root:disk0660. No stop request.
Evidence: /mnt/nvme1/axiom-snapshot-recovery.20261006.92jt4ru2.
The requested average presizing/growth/final-trim behavior is verified; the
credit candidate remains rejected. Preserve this accepted implementation and
retain the parent M3–M8 objective. Gate121 has since passed, and the latest
user instruction prioritizes further reopen improvement. The parent objective
is NOT complete. No new control run.


CURRENT: Candidate92jt4ru2 started2026-10-06T21:01:33Z, mainPID3118902,
unit axiom-ycsb-eval-static-recovery-92jt4ru2.service, root
/mnt/nvme1/axiom-snapshot-recovery.20261006.92jt4ru2. BUILD/QUALIFICATION RUNNING; the queue measures retained1B reopen on all
gates PASS. No stop request. Serial benchmark lock applies. Do not reload,
discard, or reuse raw.prepare; preserve post-v3 data.

The capacity-credit candidate _2pkr_6g completed correctness PASS20:55:34Z,
but is REJECTED:149.823307113s versus80.700377505s. It reduced derived batch
capacity from45,524,597 to35,285,133 and increased batches29->38. It performed
32,833,536 merges/18,357,094 allocations/17,013,606 growths, with16,406,176
capacity denials;579,555 trims. All routes and final routing size matched.
This does not isolate the contributions of extra batches and credit overhead.
Its main3106038/native3118527 exited; unit inactive, raw permissions restored.

Corrected candidate implements the requested per-level average presizing,
ordinary growth when needed, and final trim through Rinne. The workspace header
and its tests are restored byte-for-byte to verified9m0ad6rm, so batch capacity
continues to be derived from configured startup memory and record/workspace
sizes. No extra witness pass or credit scheme. Temporary presizing applies only
to already-counted durable routes; it is removed before Open returns. The final
routing-byte equality is now a mandatory retained-data gate. Per-lane counters
have independent cache lines. Configuration/profile/worker counts are unchanged.
User expressly forbids hardcoded batch sizes or invented tunable capacities;
AGENTS.md now records this rule. Measured capacities must not become constants.
Next: finish qualification and candidate measurement, compare with80.700377505s,
record growth/trim counts/RSS and exact routing conservation. The broader M3–M8
objective and unbuilt M7 checkpoint/M8 encoding gates remain open.


CURRENT successor: z2na2dpr stopped FAILED20:47:00Z during qualification,
main3097941 exited; no retained-data access. Eight of nine gates passed. The
bulk gate passed normal compact/derived/wide reconstruction and budget checks,
then its skew fixture asserted growth despite leaving only15 records after the
first compact batch (no size-class growth occurred). The fixture now uses
full-width records, forcing three batches and real growth plus trimming.
Engine code and configuration are unchanged from z2na2dpr.
Successor _2pkr_6g is BUILDING under
axiom-ycsb-eval-static-recovery-_2pkr_6g.service, root
/mnt/nvme1/axiom-snapshot-recovery.20261006._2pkr_6g. See queue-status.json for
exact identity. It will proceed through all gates to retained1B reopen on PASS.
No stop request; no other builds/tests/runs may overlap. Reopen improvement and
parent M3–M8 acceptance remain open.

CURRENT: 9m0ad6rm completed PASS at20:20:42Z. Reopen80.700377505s,
16.3579x faster than original1320.086586768s and4.171x faster than i_1io25k.
All1,310,651,421 routes and1,501,035,056 routing bytes preserved; model PASS.
Workspace801,365,636B;29 batches of45,524,597 eight-byte records;25,985,024
chunk merges,159,245 allocation reuses. HWM2,470,908KiB; whole process read
18,736,078,848B/wrote4,706,304B; ZERO scratch I/O. Unit inactive, main3084203
and native3096595 exited, raw root:disk0660. Focused reuse gate yxln46w2 also
PASS20:24:47Z, exercising15 compact and16 full-width chunk reuses.

Current authorized recovery work: user requested average chunk presizing,
growth when underestimated, and final trim. No extra witness count pass.
The draft uses per-level population averages already collected by validation.
Unused capacity above the ordinary Rinne size class is charged against the
existing one-bit allowance, deducted from staging in the same startup loan.
Credit exhaustion falls back to ordinary incremental allocation; no larger
memory/worker/allocator/FPR/storage configuration is introduced. Trimming is
part of Open and returns all credits before memtables start. Candidate z2na2dpr
is BUILDING under axiom-ycsb-eval-static-recovery-z2na2dpr.service, mainPID
3097941, started20:43:36Z, root /mnt/nvme1/axiom-snapshot-recovery.20261006.z2na2dpr.
It owns the serial benchmark lock and will advance through required gates to
the retained1B measurement automatically. No stop request. Compare all-in time,
RSS, route counts and BPE with9m0ad6rm. Do not reload or reuse
raw.prepare. Parent M3–M8 functionality/performance proof remains open.


CURRENT20:13Z: i_1io25k completed PASS20:01:49Z, reopen336.683736078s,
3.92085x versus1320.086586768s. Exact1,310,651,421 routes; same routing bytes
and BPE; sampled model PASS3.095778025s. Whole candidate wrote4,702,208B,
read18,747,973,632B, HWM2,022,196KiB. ZERO scratch reads/writes/files.
It still performed483,037,448 chunk merges in641 batches of2,044,998 records.
Five-second99Hz CPU sample:1915 samples,0 lost, ~33% allocator paths and
~40% merge/copy/store. This improves reopen but does not close the issue.
Main3071211/native3083609 exited; unit inactive, raw root:disk0660.

User explicitly authorized startup workspace equal to configured memtable
pipeline plus the existing one-bit-per-physical-entry allowance:608MiB plus
163,831,428B =801,365,636B (~764.24MiB) for this dataset. Recovery finishes
before EnsureActiveMemtableSet; a new guard requires zero pipeline/cache/fold
reservations at the loan boundary. No worker/allocator/FPR/storage changes.
Successor compacts staging records to8B only if required hash precision plus
file ordinal fits64bits; wider geometry retains16B full-hash records. The spare
radix half funds chunk merging when an existing allocation's capacity fits.
No future capacity reservation and no scratch I/O. All workspace is released
before normal memtable operation. Focused tests cover both encodings, batches
crossing files, stable aliases, truncation, structural validation and loan math.

New frozen successor 9m0ad6rm queued under axiom-ycsb-eval-static-recovery-9m0ad6rm.service, root
/mnt/nvme1/axiom-snapshot-recovery.20261006.9m0ad6rm. Started20:13:35Z, mainPID3084203; qualification BUILD RUNNING. Serial build,
recovery gates and engine model/configuration gates precede retained-data reopen.
No stop request. Never reuse raw.prepare/discard; retain post-v3 data. Parent
M3–M8 and representative recovery acceptance remain open.

The4.7MB residual writes are outside replay: Volume::Load unconditionally calls
Sync(true) to establish a fresh catalog epoch, and CheckStorage plus actual DB
Open each mount the pool. Process counters also include output logs. This was
explained to the user; catalog crash ordering has NOT been changed or bypassed.

CURRENT19:52Z: scratch candidate yr084pba completed PASS at19:29:21Z.
Reopen528.757004584s versus original1320.086586768s, exact1,310,651,421
physical routes and sampled model PASS. It wrote/read47,183,451,156B scratch
and is REJECTED as the recovery solution. Unit inactive/MainPID0; raw device
permissions restored root:disk0660. Frozen packet remains unchanged evidence.

Active implementation follows the user's CPU-batch/no-scratch direction:
parallel aligned positional reads, bounded streaming decompression, batches
spanning files, parallel stable radix, and disjoint chunk merges with a full
completion barrier before the next batch. Recency and physical multiplicity
remain invariant. Three helpers plus caller preserve the existing replay maximum.
The prior two64MiB file buffers plus4MiB batch/sort ceiling funds a single bounded
workspace (132MiB ceiling including1MiB fixed allowance); static Zstd decoder
and read/output buffers are charged before deriving batch capacity. No memory,
allocator, FPR, compaction, cache or storage setting change. No disk partitions.
Focused tests cover real batches crossing files/decoder/read boundaries,
truncated witnesses, aliases, bottom routes, malformed input and worker drain.
Tracked successor i_1io25k started19:52:11Z, mainPID3071211, unit
axiom-ycsb-eval-static-recovery-i_1io25k.service; root
/mnt/nvme1/axiom-snapshot-recovery.20261006.i_1io25k. BUILD/QUALIFICATION RUNNING
under the serial lock. On all gates PASS it automatically measures candidate-only
reopen of retained post-v3 raw data; NEVER reuse raw.prepare.
No stop request. Reopen acceptance and parent M3–M8 objective remain open.

CURRENT19:21Z: yr084pba QUALIFICATION PASS: nine recovery tests30.91s,
96-caller concurrency gate, ten profile tests per engine, six native/model/
reopen cases per engine. Candidate-only retained1B reopen ACTUALLY RUNNING,
same unit axiom-ycsb-eval-static-recovery-yr084pba.service/mainPID3057788,
nativePID3069929 (exact ticks in qualification/axiom/reopen-status.json).
Root /mnt/nvme1/axiom-snapshot-recovery.20261006.yr084pba. No load/control,
same profile/device/raw extent. Raw permissions temporarily ubuntu0600 under
the tracked runner, restored only after native exit and idle-device verification.
Do not overlap any builds/tests/runs or stop it without a new exact stop request.
Next: finish measurement/model/physical-route equality/resource checks and
report against1320.086586768s; a speedup is not yet measured. Parent M3–M8 open.

CURRENT19:17Z: u9jzj4vs passed all nine recovery tests (31.15s) and96-caller
concurrency. It stopped at the empty-existing-directory profile test: the safe
rejection threw filesystem ENOENT instead of the intended metadata-required
diagnostic. No retained1B access occurred. The workload guard now uses the
error-code filesystem overload, retaining the test and its no-side-effect
assertions. Configuration tests also receive a clean environment so RocksDB's
profile cannot inherit Axiom-only fixture flags. No production settings change.
Successor yr084pba is building in
/mnt/nvme1/axiom-snapshot-recovery.20261006.yr084pba, under tracked unit
axiom-ycsb-eval-static-recovery-yr084pba.service. Read queue-status.json for its
exact main PID; it owns the serial lock. The previous two failed qualification
packets remain evidence. Engine recovery code is unchanged from the passing
nine-test gate; the shared workload binary rebuild covers the guard correction.
Continue qualification and retained-data measurement, without another load or
control. No stop request; parent/reopen-performance acceptance remain open.

CURRENT19:15Z: recovery qualification u9jzj4vs is RUNNING under unit
axiom-ycsb-eval-static-recovery-u9jzj4vs.service/mainPID3053650, root
/mnt/nvme1/axiom-snapshot-recovery.20261006.u9jzj4vs. Benchmark lock held;
do not overlap builds/tests/runs. Predecessor ide_rx2y comparison is PASS.
jgwvtpg4 built successfully but failed one of nine recovery tests at19:11:32Z:
bottom_epoch_crash_recovery rejected incompatible inherited feature flags
before opening the fixture (rolling oversized fold requires rolling/streaming,
while this fixture deliberately disables both). This was qualification-wrapper
environment leakage, not a demonstrated rebuild/recovery failure. Eight other
tests passed, including new partition/bulk and both snapshot variants. Original
failure evidence remains unchanged; no retained1B database access occurred.
The wrapper now runs native CTest fixtures without the benchmark environment.
u9jzj4vs reuses the exact compiled artifacts only after verifying all source
hashes, generated CMake and relocated compiler commands match; receipts record
artifact hashes. All nine recovery gates run again under the corrected fixture
environment, then configuration/native/model/reopen qualifications continue.
Production profile, engine code, allocators, workers, memory, FPR and storage
are unchanged. On PASS, the same tracked workflow measures retained1B reopen.
No stop request applies. Continue through gates and measured improvement.

CURRENT19:09Z: aggregate1B Axiom/Rocks comparison ide_rx2y is COMPLETE/PASS,
including16 measured phases and five sampled model checks per engine, retained
snapshots/range deletion/restoration/reopen, and Rocks post-calibration. The unit
is inactive/MainPID0; raw permissions root:disk0660. Final report:
bench/workloads/results/20261006-snapshot-throughput.md.
Rocks restored190M at1,702,550.927/s, reopened in0.488852361s, and passed the
post-reopen model in17.962557220s. Its multi-hour delay was deleted-range scan
validation, not reopen. Final HWM5,176,004KiB, SST170,605,848,407B, total storage
170,631,469,327B; zero snapshots/background errors/pending compaction bytes.

Recovery queue jgwvtpg4 ACTUALLY ADVANCED to QUALIFYING after predecessor PASS.
Same unit axiom-ycsb-eval-static-recovery-jgwvtpg4.service/mainPID3041853;
root /mnt/nvme1/axiom-snapshot-recovery.20261006.jgwvtpg4. It holds the serial
benchmark lock; active step build at19:09:35Z. Do not start another build/test/run.
On all qualification gates PASS it automatically measures the candidate reopen
against the retained post-v3 raw dataset. No new control/load/configuration change.
No stop request. Recovery improvement and parent M3–M8 remain UNVERIFIED/OPEN;
if a gate fails, inspect its concrete failure and continue the authorized fix.
The older RUNNING/WAITING entries below are historical observations.

ACTIVE PRIORITY 2026-10-06: deliver the aggregate Axiom/RocksDB comparison
before feature expansion. The user clarified that TOTAL SYSTEM THROUGHPUT is
the acceptance criterion. The former single-reader measurements do not meet it.
The shared driver now uses the established96 read clients, a synchronized start,
60-second read phases, private buffers/iterators/histograms and aggregate wall
clock accounting. All returned data remains model checked. The1B record shape,
16 writers and validated engine profile are unchanged. No tuning is authorized.

The single-reader Rocks run x9w92995 was stopped at12:56:30Z using its exact
tracked unit/PID2994645 and a timestamped stop receipt. Its wrapper exited with
signal failure; the guard reported failed rather than inactive, but MainPID=0
and all recorded descendants were verified gone. Original evidence remains.
This stop request never applies to a successor.

Correction/build/qualification root:
`/mnt/nvme1/axiom-snapshot-throughput.20261006.ide_rx2y`.
The engine sources are the qualified scan-fix packet4xkuuvno; only the shared
workload/tooling changed. Unverified later features do not enter this comparison.
Build session19723 exited0. Deterministic96-caller overlap and cancellation
checks, seven configuration tests per engine and all six native/model cases per
engine PASS. The corrected comparison is RUNNING from13:08:55Z, unit
`axiom-ycsb-eval-static-snapshot-throughput-ide-rx2y.service`, main PID3002904.
Axiom measurement PID3002924/ticks170253765; native launch follows the existing
raw preparation/quiet interval. Both preflights PASS. Axiom binary
`c71f4d21b52c776d201b0dca023c2f4ca38268624c2c539e825e2442826ba98a`;
Rocks binary`11a62219133b7411fc5479c0ee2ff2d8782b687c434911379b41f05caa17c4d3`.
Profile hash remainsbcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234.
The tracked service runs Axiom then Rocks serially under the benchmark lock.
No stop request exists for this launch; the12:56:30 stop belongs only tox9w92995.
Monitor every40–50seconds through both arms, validation, calibration, permission
restoration and reporting. No builds/tests while running. The frozen packet's
source, binaries and configuration remain immutable. After the timed read phases,
ordinary edits in the separate working tree may prepare the recovery fix while
validation runs; they do not enter or change this comparison.

Axiom completed13:49:20Z: native and transcript validator PASS,16 measured
phases and5 sampled model checks. Reopen1320.086586768s; reopened validation
3.197393537s, final close0.615570641s. HWM2719388KiB; disk225314865152B,
SST213983977472B, retained physical routes1310651421. Raw permissions restored
PASS and native3003039 exited. The22-minute reopen is an unresolved performance
problem; do not call it acceptable or confuse the measured CPU mechanism with
a fix. A5-second targeted perf sample occurred only during reopen; note it when
reporting that lifecycle time. No read/write measured phase was sampled.
RocksDB arm began13:49:20Z under the same service/main PID3002904. Native
PID3031129/ticks170505525 is RUNNING at14:25Z. Load1.792177M/s, v1/v2 writes
1.753998/1.744421M/s. Getv0/v1/v2:366358/450765/467539 queries/s; MultiGet
375014/452523/469042 keys/s. Forwardv0/v1:157675/157546 scans/s; reverse
80410/93153 scans/s. Both sampled historical models PASS. Latest-view forward
scans are very slow after the100M-key range deletion:1257 reported completions
at670.6s, still draining. Progress updates are batched; do not treat this as a
final rate. A3s proc-counter sample saw4.426GB reads and15.68 CPU-seconds.
No profile/configuration/source change. Preserve the whole elapsed tail; reverse,
latest-view validation, restoration, reopen and post-calibration remain.
Update14:33Z: forward16-v2 completed1340 scans in915.127497928s =1.464276839/s,
mean32.040869s, p99 upper566.935683s, max607.873782s,1.0595TB process reads.
Inline model PASS. This rate includes the whole drain;96 callers did not remain
continuously active for915s. Latest-view reverse now448 reported/295s, RUNNING.
Update14:46Z: reverse16-v2 completed1360 scans in1030.912487417s =1.319219639/s,
mean30.641376s, max601.050241s,1.0590TB additional reads. Inline model PASS.
Separate validate-v2 is now running; restoration, reopen and calibration follow.
Reconstructed completed queries include132/135 forward/reverse starts inside
the deleted interval, with summed distances6.639/6.699B deleted keys. Read I/O
is159.585/158.096bytes per such key, strongly supporting linear physical traversal.
This is an accounting inference, not a profile. No source/configuration change.
The historical YCSB Axiom adapter uses bulk Scan with an exact result count;
the current iterator seeks one record then restarts ScanOnce for a16KiB batch.
Historical YCSB RocksDB creates an iterator for each scan; this driver reuses
one per caller for both engines. These are confirmed path differences, not a
profiled attribution of the scan gap. See the interim report for details.
Monitor through all remaining phases. Do not stop or alter the frozen packet.
No stop request exists for the active comparison. Finish the performance pair.

Update16:40Z: ETA for the remaining comparison is approximately2.5–3hours,
conditional on the present read rate and the still-unmeasured Rocks reopen.
The fixed1000 validation scan windows cross5,003,492,462 deleted physical key
positions (110 costly windows, including the window immediately before the
range). The measured read cost from timed scans implies about799GB total for
this serial validation;353GB had been read by16:40:14Z, at roughly51MB/s.
This estimates remaining work; the scan loop has no live completion counter.
All timed throughput phases are already complete. Do not skip model validation
or report the stale point-check counter as current scan progress.

Recovery follow-up ACTUALLY QUEUED16:44:36Z, with immutable339-file inputs:
`/mnt/nvme1/axiom-snapshot-recovery.20261006.jgwvtpg4`.
Unit`axiom-ycsb-eval-static-recovery-jgwvtpg4.service`, mainPID3041853,
tracked identity at that root's`tracked-service.status`; queue-status is WAITING.
It holds no benchmark lock and does no builds, tests or device access while the
comparison runs. It requires exact predecessor unit/mainPID3002904/start13:08:55Z
to finish PASS and become inactive. Then, within this same tracked service/PID,
it runs isolated recovery qualification, followed only on PASS by the qualified
candidate reopen against the retained post-v3 Axiom database. Each execution
stage acquires the serial benchmark lock and checks idle device/process state.
No new control, reload, allocator/worker/memory/routing/storage changes or retries.
Frozen input receipt SHA256:
`6935cfbdd8bcadc3699ce6ad1bb343e4b383d348e25a6f5ad589ed133653b1de`.
The queue and source preparation are not qualification or performance evidence.
Monitor both current comparison and queue; a failed gate closes only that
candidate and requires the next evidence-backed fix, not parent-task completion.
No stop request applies to either active tracked unit.

Update19:05Z: Rocks validate-v2 PASS after15,587.3687315s, with200K point checks
and15,985 scan records; process reads increased799,178,792,448B in validation.
Snapshots released, background_errors=0 and pending_compaction_bytes=0. Restore
write-v3 is active:8,659,965/190M after5.000s (~1.732M/s). Final model checks,
reopen and calibration remain; current comparison is not yet PASS. Recovery
queue jgwvtpg4 remains WAITING, exact service/mainPID3041853 unchanged.

Axiom live update13:38Z: all measured phases completed; v0/v1/v2/v3 sampled
models PASS and snapshots released. Load4.617495M/s. Get v0/v1/v2:
467633.6/464339.5/530579.0 queries/s; MultiGet595687.9/591783.9/675159.4
keys/s. Forward70284.7/75791.4/80921.8 scans/s; reverse20733.2/42128.4/
42200.8 scans/s, up to16 records each. Restore190M at5.790429M/s. Close0.590s.
Native3003039/ticks170260388 is reopening since approximately13:27:15Z;
no final acceptance until reopened model/native/validator pass. Rocks not yet
started. Interim report:bench/workloads/results/20261006-snapshot-throughput.md.

User challenged the roughly15-minute reopen cost. Decision record: three-second
proc sample saw267 CPU ticks on the main thread and20.2MB read, with other
sampled threads idle. Current Replay feeds at most262144 hashes per file/batch
through PutHashBatchDirect; repeated chunk replacement copies existing routes.
One5-second99Hz perf sample13:36:43–49 (1093 samples, zero lost; three short-lived
thread attachment races) confirms packed-copy/store ~40%, PoolAllocator::Deallocate
26.5%, additional allocator routines ~12%. Initial unprivileged perf attempt
collected no samples; privileged target-only capture succeeded without changing
sysctl or engine configuration. Evidence:root/reopen-profile-privileged. Completed
throughput phases predate capture; disclose brief sampling in reopen measurement.
Rejected explanation: raw witness read bandwidth accounts for the delay. A
single-core sample does not mean every batch is serial: full262144 batches can
spawn the existing helper threads, while partial batches remain serial. There is
sufficient evidence of repeated copy/allocation work; do not repeat profiling.
Next comparison action remains finish this run and Rocks under the same service.
The rebuild issue remains unresolved; a fix must preserve TRL representation,
FPR, memory bounds, alias recency and established configuration. Do not perform
builds during this measured comparison or return to audit loops. Working-tree
recovery edits began after all timed read phases completed; the frozen packet
and the active run remain unchanged.

Recovery implementation decision, prepared while the comparison runs:
group validated witnesses by their final routing chunk before materialization,
then allocate/encode each ordinary chunk once. Keep the existing geometry/HLL
pass, known-width ledger, physical-generation authority, duplicate multiplicity
and newest-first alias ordering. Use bounded partition/sort scratch on the
existing storage backend, with temporary files distinguishable from committed
witnesses and reclaimed after success or recovery. Do not allocate a dataset-sized
hash array, increase replay batches/workers, or alter routing representation.
Overfull/skewed chunks must retain a bounded fallback rather than exceeding the
scratch limit. The candidate is now drafted, UNBUILT and UNTESTED: bounded
partitioning and stable chunk/recency sorting in include/replay_partition.h,
one-allocation chunk materialization in TRLMap::Replay, bounded legacy fallback
for an oversized chunk, and focused partition/recovery tests. Scratch reads
verify exact lengths and checksums; success and failure reclaim temporary files.
The shared snapshot driver also has a guarded existing-database reopen-only
mode and qualification round trips. run_snapshot_reopen.py will measure only
the retained post-v3 database after all gates and the current comparison PASS.
No build, test, candidate run or frozen-packet edit has occurred during the
active comparison. Port only the recovery change onto the frozen pre-M6 engine
for qualification; the separate worktree includes unrelated M6/M7 drafts.
At15:55Z, qualify_snapshot_reopen.py is drafted (not executed) to enforce that
isolation: verify/copy the frozen source manifest, replace only Replay plus its
header and dedicated tests, copy the shared reopen tooling, build with the same
Release/glibc/instrumentation settings, then run nine recovery cases, the shared
96-reader concurrency check, ten profile tests and six native/model/reopen cases
per engine. It requires the exact predecessor comparison PASS/inactive and the
benchmark lock. A separate tracked candidate-only reopen follows qualification;
the Rocks binary receives small correctness tests only, with no new 1B control.
The reopen-only path explicitly verifies existing layout metadata inside the
actual storage backend. Native create_if_missing is enforced only for the public
column-family path, so its flag alone was insufficient for this native workload.
An empty-existing-directory rejection case covers that guard before construction.
Pool-specific recovery preparation at16:25Z: unlink alone leaves retired extents
allocated until the pool catalog syncs. Replay now syncs startup scratch/orphan
removals before replacing scratch, and the partitioner syncs removals at natural
partition boundaries and before returning. Failure unwinding attempts the same
cleanup. Private-pool tests assert allocated bytes return to their initial value
after ordinary/nested/skewed partitions and injected failures/corruption, without
waiting for Mount destruction. The log explicitly labels peak logical scratch
bytes; candidate resource output also records the pool's actual allocation peak.
All these changes still await the post-comparison build/qualification gate.
Acceptance includes exact routing/ownership counts and alias recovery tests,
unchanged geometry/FPR/configuration and bounded peak memory, scratch cleanup,
then a candidate-only reopen of the retained post-v3 1B dataset against the
existing1320.087s baseline. No fresh control/load is needed. The current raw
dataset is post-v3; the older range-probe expects post-v2 and must not be reused
with that stale model. Preserve the unbuilt checkpoint draft during this work.

Update15:37Z: Rocks remains in validate-v2's serial scan-window loop. The last
point-progress event is stale; the scan loop emits no per-window progress.
Native3031129/ticks170505525 is unchanged. All timed read phases are complete;
restoration, final model/reopen and post-calibration remain. No stop requested.
Snapshot clarification: three snapshots stay registered throughout the read
phases. Compaction continues (four optional folds completed in the Axiom log),
but retains required historical versions and caps tombstone reclamation at the
oldest read boundary; history-dependent inputs cannot use whole-run deletion.
The driver contains no post-release throughput phase. These results therefore
do not measure fully reclaimed/unpinned scan throughput or isolate retention's
contribution to the Axiom/Rocks scan gap.

The earlier raw post-v2 dataset has no surviving snapshot pins. Standing
permission in docs/evaluation_plan_2026-09-23.md explicitly makes benchmark
DB files disposable while preserving source/logs/profiles/manifests/results.
The user's corrected aggregate comparison requires a fresh shared history.
The raw lifecycle now binds the actual completed lhsmc3e5 probe as predecessor,
checks its exact stopped identity and preserved validation, and consumes that
receipt once before replacement. Preserve the same raw device/first2TiB region
and all established preparation/permission checks. Raw discard/format completed
13:09:01Z inside that bounded region; the prior validation/logs remain preserved.
The stopped RocksDB scratch database was reclaimed only after its exact processes
were gone; all non-SST metadata/logs were copied and hash checked, with the full
file list and removal receipt retained underx9w92995/database-cleanup.json.

Unbuilt checkpoint work is preserved in the worktree: checkpoint.cpp,
checkpoint_image.h, public checkpoint.h/CreateCheckpoint, Directory-only link,
bounded layout-record capture and pending-checkpoint open rejection. At15:50Z,
test_checkpoint.cpp and both ordinary/streaming CTest targets are drafted:
empty/live/deleted data and column-family round trips, Directory hard links,
private pool-to-Directory copies, source mutation/drop/reopen independence,
copy held while writes/compaction/close proceed, injected precommit failure,
checksum/unlisted-file rejection and process exits around manifest publication.
TTL timestamp and WAL-enabled flush-before-capture cases were added at16:00Z.
Contract and qualification boundaries are recorded in checkpoint.md.
Verification now rejects files outside the checkpoint's sealed manifest.
All checkpoint code/tests remain UNBUILT and UNTESTED. They are prepared only
in the worktree while the frozen comparison validates; no benchmark changes.
Last verified code gate120 covered ingestion. Do not count this draft as M7 done.
Next build gate121 only after the active benchmark is finished and permitted
by the performance-first priority. Continue comparison work first.

Independent M8 preparation at16:15Z: include/axiom/encoding.h, src/encoding.cpp
and test_encoding.cpp are drafted, with their CMake target. They provide ordered
integer/binary-string tuples, strict decoding, prefix bounds and table/index/
graph key layouts. Ordering tests use an independent typed-vector oracle and
cover boundary values, malformed encodings and namespace/prefix isolation.
See encodings.md. These are UNBUILT/UNTESTED worktree additions, absent from the
frozen comparison and the isolated recovery qualification. Relational and graph
drivers and their representative performance evidence remain unfinished.

Parent objective: implement and prove M3-M8 functionality and performance, then
finish deferred M0-M2 hardening. Historical optimization work is complete.
Do not stop after a component, test or benchmark while this objective remains.

M6 merge work in progress (2026-10-06): gates94/95 establish the bounded
associative accumulator and merge-aware retention cursor;94 failed only for a
missing cstdint include,95 passed3/3. Gate96 passed6/6: deferred chains survive
bounded memtable admission, serial/partitioned flush-compaction, metadata
fragments and reopen. A per-run merge flag uses typed record_flags bit2.
Memtable history uses existing record slots and funded sort pointers; no
per-database-key index or budget/configuration change.

Operator bindings are persisted in CFREGISTRY2 (v1 remains readable); reopening
requires matching stable operator names. Public Merge/batch operands and
captured-view resolution for Get/MultiGet/forward/reverse iterators are wired.
Gate97 stopped on a missing algorithm include in its new test; corrected gate98
passed9/9 in9.12s (both merge/transaction/family/snapshot routes plus batches).
Compaction now resolves chains below its existing snapshot/outside-record safe
boundary; callback refusal or output expansion retains an equivalent chain and
the base. Gate99 passed merge/compaction/range tests; its delete test had a stale
assertion allowing tombstone GC with boundary0. That assertion is corrected to
protect empty-transaction conflict history and explicitly permit GC after release.
Transaction Merge is now wired, including savepoints and owned iterator views;
commit validation observes sequence identity without evaluating merge callbacks,
so invalid merge values remain deletable. Gate100 passed7/7 in13.12s. Gate101
passed6/6 in1.62s including relative publication-base history and bounded private
iterators. Their sessions are reaped.

Compaction filters are now wired into public family options and registry v3
(v1/v2 readable). Gate102 passes the concurrent-filter/snapshot publication gate;
gate103 passed7/7 in12.99s including both filter routing modes, propagation of
non-bottom removal as a tombstone, bottom reclamation, callback refusals,
snapshot protection, point-read progress while a callback pauses, and reopen.
Existing snapshots skip filtering; a new snapshot waits for admitted filter
jobs to publish. Filter jobs can overlap; waiting snapshots prevent new filter
admissions. Point reads/writes do not take this gate. No filter configuration is
enabled in representative profiles.

Gates104/106 passed: callback value growth now uses disjoint 64-bit
SST/page identifier ranges for hook-enabled partitions. IDs alone are reserved;
published metadata remains dense by actual SST ordinal. This removes the prior
temporary input-byte expansion refusal without adding buffers/storage budgets
or changing non-hook compactions. Gate105's new coverage assertion failed:
the preliminary snapshot compaction coalesced input chunks, leaving only one
partition. The value bytes were correct. Gate106 separates that fixture and
passes5/5 in3.04s, including70MiB growth across multiple SSTs, full-width
partition IDs, dense metadata bounds, and reopen in both routing modes.
Sessions49870/6615/22660 are reaped.
Filter bottommost context now uses actual output-tier identity rather than the
safe-GC bound. Next: manual compaction, including a single bottom resident,
then TTL. Manual API/scheduler implementation is now under test. Gate107 built,
and its five pre-existing merge/filter/version tests passed. The two new manual
tests stalled during exception unwind: the rewrite called the extra-input
reader-budget helper with equal input counts (which correctly rejects), and
the scheduler leaked its claim when setup threw. Main-thread/claim evidence is
in axiom-manual-107-main.log and axiom-manual-107-state.log on nvme1.
First test timed out; the duplicate stalled test
PID2948981 was terminated explicitly; session79164 is reaped. No benchmark
was stopped. Gate108/session20204 completed: five existing tests passed; both
manual tests reached reclamation and exposed an unclosed range-only batch
generation when there is no active memtable. The close boundary now handles that
case. Gate109/session15455 again passed the five existing tests; both manual
tests then reached whole deletion but could not allocate a replacement physical
identity for a full two-slot bottom. Both sessions are reaped.

Gate110/session9798 passed8/8 in4.30s. Explicit manual rewrites reserve a detached
physical identity above the routing tier ranges and retain the existing logical
route through the durable generation binding. This adds no logical slot, level,
TRLMap width, per-key index, or configuration change. Allocator recovery and
scheduling use the bound logical tier; live/pending physical identities exclude
reuse and overlapping tier expansion. New focused tests cover a full tier,
pending/recovered identities, commit-before-retirement recovery on filesystem
and private pool backends, and refusal of unknown detached markers. Gate111
stopped compiling the expanded test because it used a nonexistent Status
predicate; corrected gate112 passed both routing modes in3.83s. It covers
family/binary bounds, closed/dropped/foreign handles, concurrent ordinary
read/write progress, and crashes before/after replacement registration with
live and completely deleted outputs. Gate113 passed5/5 in40.26s, adding20K-key
automatic growth after a detached replacement plus existing young/resident-fold
and generation recovery tests. All four sessions are reaped. The new manual
operation is for the public graded-bottom layout; legacy native layouts return
NotSupported before effects. See manual_compaction.md. Next: TTL with timestamp
encoding, captured read time, snapshot-safe filtering and merge composition.
No representative run is active and the retained raw database is intact.

TTL implementation gate114/session2765 passed12/12 in11.66s and is reaped.
Per-family TTL is opt-in, persisted in CFREGISTRY4 (reads1/2/3); existing raw
families cannot silently acquire TTL. Reads, snapshots, MultiGet, iterators,
transactions and hooks decode timestamps consistently. Operand composition
retains a bounded suffix across expiry gaps and never revives an expired base.
User filter changes preserve expiry; normal snapshot publication protection
guards physical reclamation. See ttl.md for clock/commit semantics and tests.
Only a test indentation warning was corrected after gate114. M6 feature
correctness now has focused proof; representative transaction/merge/filter/TTL/
manual performance and M7/M8 remain open. Next gate115. Next work: M7 operational
APIs, beginning with offline sorted-run writing and ingest; configuration and
the retained raw1B dataset stay unchanged. No active build/test/benchmark.

M7 offline writer gates115/116 are complete. Gate115/session65800 passed
both TTL modes and the existing range writer; its new coverage assertion
used less than one SST of input and failed before the multiple-SST check.
Gate116/session83127 corrected that fixture and passed both offline/range
writer tests. Both sessions are reaped. The streaming native encoder writes
typed values/deletes, bounded range markers, full-width witnesses and native
metadata, then commits a checksummed EXTERNAL manifest after fsync. Tests
read back native pages across SST boundaries and reject source errors,
unordered keys and file corruption. No representative performance claim.
Atomic ingestion is implemented. Gate117/session54049 compiled the native
changes but stopped on the new test's missing fcntl.h. Corrected
gate118/session48785 passed8/8 in8.65s, including both ingestion routes,
snapshot/transaction visibility, independent-family writes, rollback and
crashes on either side of marker commit; both sessions are reaped. See
ingest.md. Gate119/session66231 passed9/9 in9.01s: a100K-row multi-SST import,
witness-buffer boundaries, TTL creation timestamps, serializable range
dependencies, and affected publication regressions. Gate120/session84172
passed both ingestion modes in4.49s, adding postcommit-error/read-only refusal,
close/reopen recovery, and WAL-enabled ingestion. Both sessions are reaped.
No build/test/benchmark is active; retained raw data is intact. Next gate121.
Next: checkpoint/backup and the remaining
M7/M8 APIs and representative proofs. A component gate does not finish the
parent objective.
Broader merge resolution above the
outside/snapshot safe boundary remains conservatively deferred. M7/M8 and representative
performance remain unfinished. The retained raw1B database and immutable
comparison packets remain untouched; no representative run is active.

Worktree: `/home/ubuntu/axiom-semantics-first`, branch `feature/semantics-first`,
up to date with main `0688b03` (fast-forwarded on 2026-10-05; young-run-fold
test demand fix). The primary checkout stays on main. No commits requested.

LATEST UPDATE 2026-10-06T08:33Z: ge4htp16 is STOPPED. Configuration restoration
passed native and live checks. Its 1B load completed in207.785405298s at
4.812658M inserts/s, then both100M churn rounds completed. Snapshot v0/v1
sampled model checks passed. Latest-view Get was single-reader12,298.967keys/s
(81.175585us mean), MultiGet50,651.652keys/s. This harness has one read caller;
the historical YCSB service had96. Do not compare these as aggregate capacity.

Latest-view forward scans exposed a separate semantic implementation defect:
nine short scans took253.558769059s. ScanOnce checks range coverage per record
then advances one record; a seek into the100M-key deleted interval walks retained
history instead of skipping eligible source intervals. No further performance
profile is needed to establish that code path. M4 performance is unaccepted.

The assistant bound its decision to stop this failed candidate at08:27:37Z in
ge4htp16/stop-request.json (explicitly assistant-initiated, not a user pause).
The user then reported dissatisfaction; no new configuration change was
authorized. After interruption, exact unit/mainPID2867965 was reverified and
the guarded stop executed08:28:22Z. Verified inactive/MainPID0/empty cgroup and
native2868101 absent. Exported raw lifecycle restore under the benchmark lock
returned device permissions to root:disk0660. The raw1B database remains at
post-v2 flush; do not format/discard it. RocksDB representative never started.
The old stop requests cannot apply to any replacement.

Current work (09:10Z): the source interval-seek fix passes the deterministic
regression: gate82 reproduced524 decoded pages before the fix; gate83 passes
both memory/disk marker variants at20 pages, preserving newer points and older
snapshots. Gate86 passes six related scan/range/sequence/compaction tests in
13.89s. Gate84 only failed to find the newly added CMake target; regeneration
and uninstrumented/glibc build85 passed without configuration changes.

Retained-data probe PASSED and is INACTIVE, packet
`/mnt/nvme1/axiom-snapshot-range-probe.20261006.lhsmc3e5`, unit
`axiom-ycsb-eval-static-range-probe-lhsmc3e5.service`, main2885410, started
08:48:31Z; native2885444/startticks168691385. Binary SHA256
`c06bf0738b1c0951b7fdc88a3934a8fb88312b8b2cb95a220f730463aeb05314`.
Exact native production profile preflight passed. It reopened the existing raw
post-v2 database, with normal background maintenance and only read API calls;
no format/reload or configuration changes. It found15 committed markers and
202732803130 logical bytes. Reopen911.421308s; close1.341952s. All12 points and
24 bidirectional windows passed exact keys/bytes. Forward windows total7.925267ms,
maximum1.261424ms; reverse total18.140339ms, maximum2.405771ms. Maximum page reads
per window66 forward/83 reverse. Every recorded window meets the read bound
16*(runs_consulted+1)+64. Forward decoded counts26..39; reverse decoded counts
were zero because reverse entry-page positioning bypassed the existing counter.
The independent page-read counts establish bounded work for this packet.
Gate87 fixes that missing counter update and enforces positive/bounded decoded
counts and bounded reads separately in each direction; both marker fixtures now
decode24 pages total. Index endpoint/ownership/allocation tests also pass (2/2,
2.45s). This is only a counter correction after the large-data probe, not a new
skip algorithm. The native probe now asserts both read and decode bounds.
Wrapper PASS/exit0/permission_restorePASS, service inactive/MainPID0/empty cgroup,
raw permissions root:disk0660. No active stop request. Do not reuse older stops.

This is targeted retained-data evidence, not a complete snapshot performance
comparison: old pins do not survive reopen, and the full1B run remains stopped.
Source skips remain conservative when a run's sequence envelope includes a
record at/after the marker. Do not weaken the strict sequence comparison.
No full1B retry, format, or RocksDB representative run has started.

M4 candidate qualifications88/89 PASS (six config checks and five model cases
each), both sessions reaped. Axiom4xkuuvno binary
`f86dec0945b6189b58dc8068e6953d00163060dd01d122dee80ffa789d639f4f`;
RocksDBir0jxm8a binary
`ceaab3dc78e5b0f4cf067a254f5cb5fec5a227ddf77cf9ecf3cb4d2805ef8ea6`.
Their shared workload hashes match; driver explicitly reports read_callers=1.
lhsmc3e5/read-bound-validation.json records the independent page-read bound.
The retained raw database must remain intact until a replacement is authorized.

09:36Z: M6 functionality is now active. Optimistic transactions are implemented
in public DB/Transaction, including snapshot reads, pending point writes,
GetForUpdate, serializable point validation and conservative epoch validation
for iterator predicates, bidirectional overlay iterators, cross-family commits,
rollback/savepoints and safe close ownership. Fixed256 validation stripes are
used by public writers only while transactions are active; reads do not acquire
them. No existing engine/benchmark settings changed. VersionRetention preserves
boundary0 so insert/delete cycles remain visible to conflict validation.
See docs/production/transactions.md. Pessimistic locks/deadlock handling, Merge,
filter/TTL/manual compaction, M7/M8 and representative performance remain open.

Gate90 compiled all new code;4/5 tests passed, but the paused-commit fixture
incorrectly required an unrelated no_slowdown write to succeed even under engine
admission pressure. Gate91 separates that from validation locking: same-key
no_slowdown must return the exact validation Busy, while asynchronous ordinary
read and unrelated-stripe write must finish before releasing the commit gate.
Both transaction modes pass, with snapshot/history/compaction tests:6/6 in26.43s.
Sessions76614 and50887 reaped. Gate92 then passes the standalone lock manager
(session78874 reaped). Pessimistic integration is implemented: normal point/
batch/range writes honor live locks; lock waits release the family lock, and
close wakes them; deadlock victims abort and release everything. Savepoint
rollback retains locks. New timeout fields belong to these new lock semantics
and have no effect when no pessimistic transactions exist. Engine/benchmark
configuration remains unchanged. Gate93 passes both transaction routing modes,
both family modes and lock manager:5/5,4.19s, session47298 reaped.
No active build/test/benchmark. Next gate94. Next M6 work is the actual lazy
MergeOperator path (WR-5 requires read/compaction resolution, not an eager Put
substitute), followed by filter/TTL/manual compaction. Transactions, M7/M8 and
the full1B comparison still need their representative proof. M3-M8 unfinished.

PRIOR UPDATE 2026-10-06T08:15Z: corrected comparison is ACTIVE with the
recorded production configurations and enforced preflight. Coordinator root:
`/mnt/nvme1/axiom-rocks-snapshot-restored-1b.20261006.ge4htp16`;
unit `axiom-ycsb-eval-static-semantics-1b-ge4htp16.service`, main PID 2867965,
started 08:14:25Z. No stop request applies to this launch. The old 07:48:54Z
request is exhausted. Do not propagate it to this replacement.

Axiom packet `/mnt/nvme1/axiom-snapshot-workload-qual.20261006.4g9s7_h6`,
binary SHA256 `3f372d5380f8dc45f9eb57d7c3bdcf42b77ea47dc97fc24129f759429b9ffbc9`;
RocksDB packet `/mnt/nvme1/rocksdb-snapshot-workload-qual.20261006.ywoi10ys`,
binary `c5c52b836ff89ad4f7c6a820d6d1f3e84eb109f793fb3b982139faf5486d0a6f`.
Both pass six config-regression tests and five snapshot model fixtures. Their
workload/profile source hashes match. Profile SHA256:
`bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234`.
Gate81 passes four raw-lifecycle refusal tests and a read-only live dry check
against the exact completed x9lk3szy predecessor, device identity and receipts.
Earlier Axiom correction qualification vne63rv8 also passed; it predates final
Rocks profile/launch integration and is not the launched packet.

Configuration restoration includes allocator, worker counts, adaptive shards,
budgets, routing/FPR, cache/alignment, device/backend and recorded environment.
Native preflight reports the exact constructor settings and rejects a mismatch
before database access; fixture mode refuses representative scale. The launcher
also checks profile hashes and service limits. No added memory/swap cap;
MemoryMax and MemorySwapMax are both verified infinity. These requirements are
now in standing instructions. Raw preparation is the established first-2-TiB
protocol, with no fio bracket as in the recorded x9lk3szy launch. The filesystem
arm retains its calibration bracket; do not claim a matched device frontier.

At 08:14:35Z raw preparation finished bounded discard/format and entered the
established 60-second quiet period. Axiom measure PID2867973/startticks168486734.
Use the packet's raw-lifecycle.json, measurement-status.json and representative
status/output for progress and exact native identity. Axiom runs first, RocksDB
second. The coordinator holds the benchmark lock. No source edits/builds/tests
during this measurement; keep progress updates within 60 seconds. After all
native/model/resource checks, compare and continue the unfinished M3-M8 parent.
No performance acceptance yet, no new controls, tuning sweep or retries.

PRIOR UPDATE 2026-10-06T07:58Z: the author stopped the misconfigured comparison
and then explicitly requested correction. Run ip138tjs is STOPPED, not active.
The 07:48:54Z request in its stop-request.json was bound to service
axiom-ycsb-eval-static-semantics-1b-ip138tjs.service, main PID 2858463, and
/mnt/nvme1/axiom-rocks-snapshot-1b.20261006.ip138tjs/tracked-service.status.
The guarded stop delivered SIGTERM. Its final inactive-only check returned 1
because systemd reported failed; independently verified MainPID=0, empty cgroup,
native PID 2858709 absent, and comparison failure recorded signal 15. RocksDB's
representative arm never started. No replacement is active or queued. Never
reuse that stop request against another launch.

Immediate task: restore the established production profiles, separate small
fixtures, and reject effective-option drift before database access. Axiom uses
the recorded x9lk3szy configuration (raw nvme2, glibc, 8/auto flush/sort,
4 coordinators, 2 partitions, adaptive32 shards, 608MiB pipeline, 5% FPR,
alignment and 64KiB cache floor with pipeline sharing). No arbitrary service
memory cap. The user requires explicit approval for any configuration deviation.
The partial misconfigured run is unaccepted performance evidence. Preserve it.
M3-M8 remain the parent objective; this correction does not complete semantics.

PRIOR UPDATE 2026-10-06T07:45Z: author asked about the lower load rate and
record complexity. Current records are fixed 16-byte keys/128-byte values;
the most recent 5B x9lk3szy run had variable 16-256-byte keys (mean35.75) and
40-1032-byte values (mean120), plus its YCSB envelope. Current records are
simpler. Current 1B load reached 665.390M at395.01s (~1.684M/s), versus the
previous complete 5B load's2.721M/s; populations and protocol differ.

The large workload incorrectly inherited its small-qualification engine
configuration: flush/sort2/2 versus validated8/8, coordinators2 versus4,
fixed16 shards versus adaptive32 initial (which may shrink), routing FPR1%
versus5%, initial routing16 versus24 bits, no small-record alignment versus
enabled, and no cache versus64KiB elastic pipeline sharing. Storage is files
on nvme1 rather than the previous raw nvme2. Load clients16 and608MiB budget
match. These differences are established, but their contributions to the
lower rate are not attributed. Current numbers cannot isolate a semantics
regression or establish performance with the validated production profile.
Reported this directly to the author. No stop request has been received;
the exact ip138tjs run remains active and must still be monitored. Do not
launch another comparison automatically or change its running settings.

PRIOR UPDATE 2026-10-06T07:38Z: the calibration recovery passed and Axiom's
1B native load is active under the same ip138tjs unit/main PID 2858463.
Pre values: Rmax 365.4 MiB/s, Wmax 3180.6 MiB/s, combined R/W 93.7/3108.2
MiB/s, frontier 1.234. Load reached 21,816,064 records at 10.00s; provisional
rate 2.182M inserts/s. Service memory was 910,184,448 bytes. This is the
first native representative attempt; the earlier failed setup never loaded.
Use aupltuug/representative/status.json for native PID/start ticks and
output.jsonl for progress. Keep tracking through load, retained-snapshot churn,
queries, reader release/restoration, clean reopen, post-calibration and RocksDB.
No build, test, unrelated benchmark or source mutation while this runs.

PRIOR UPDATE 2026-10-06T07:36Z: first pre-calibration failed the existing
consistency gate at 07:33:17Z: solo Wmax 3095.9 MiB/s versus combined writes
3258.9 MiB/s (5.3% higher), Rmax 378.5 MiB/s. Unit xpoio69z exited 1,
MainPID is zero; its database load never started. Failed evidence is retained.

One recovery of the setup/calibration gate is active, with identical binaries
and workload settings and no native representative rerun. Coordinator packet:
`/mnt/nvme1/axiom-rocks-snapshot-1b.20261006.ip138tjs`;
unit `axiom-ycsb-eval-static-semantics-1b-ip138tjs.service`, main PID 2858463,
started 07:35:57Z. Axiom packet is
`/mnt/nvme1/axiom-snapshot-precal-retry.20261006.aupltuug` (immutable successful
qualification evidence reused by hard link; qualification-origin.json records
the old packet and failed calibration). RocksDB remains zgvgshm1. No native
run has yet begun; no further setup retry is scheduled. Both calibration and
model gates are unchanged. Monitor this exact replacement unit; no stop
request exists for either launch. Source remains frozen while it runs.

PRIOR UPDATE 2026-10-06T07:32Z: the 1B comparison is running in tracked unit
`axiom-ycsb-eval-static-semantics-1b-xpoio69z.service`, main PID 2857882,
started 07:31:45Z. Coordinator packet:
`/mnt/nvme1/axiom-rocks-snapshot-1b.20261006.xpoio69z`.
Both five-case qualifications passed; sessions 51125 and 65226 are reaped.
Axiom packet ksbdky4s binary SHA256
`f7269614a7f17de3d0f61be2537d5103d37b4b96626769fab45c7f59046f2060`;
RocksDB packet zgvgshm1 binary SHA256
`2667add9ecf82c4615d1378112cb9dc159ca03fbcf1badbc65ed90a683efbc0f`.
Shared workload code hashes match. The systemd memory ceiling is 8 GiB and
swap is disabled. Axiom keeps glibc; installed RocksDB uses jemalloc.

The coordinator owns the benchmark lock across both arms. Axiom pre-calibration
is active, followed by its 1B native/model run and post-calibration, then the
same sequence for RocksDB. No builds/tests/other benchmarks or source edits.
Monitor comparison.json, each packet's measurement-status.json, and native
representative/output.jsonl/status.json. No stop request exists. A stop must
bind to this exact unit, status path, main PID and request timestamp and use
the existing guarded stop script. Retain all evidence; no cleanup or retries.
After completion, report the comparison and continue the unfinished M3-M8
implementation/acceptance gates. M6 transactions/hooks remain next code work.

PRIOR UPDATE 2026-10-06T07:28Z: the author requested equivalent RocksDB
comparisons and selected 1B records as the first representative scale. The
shared driver now supports sparse churn and explicit sampled validation for
that run; see `bench/checkpoints/20261006-snapshot-reads/COMPARISON-1B.md`.
The 1B pair is authorized; no retry or historical 5B run is queued. Run only
after both exact binaries pass the five fixed model cases, with the tracked
serial coordinator and calibration brackets.

RocksDB's original three cases passed in packet 7d5na_2z (session 62046 reaped).
The first export attempt ra592c3k failed before native execution due to a
Python target-variable shadow; corrected. Enabling jemalloc in Axiom to match
the installed RocksDB library exposed glibc-specific heap-header reads in
both accounting paths. Packet ds0fax0t failed SIGABRT; a focused gdb stack in
`/mnt/nvme1/axiom-jemalloc-accounting-stack.qp6hsupu` identifies metadata
deallocation. Both paths now detect allocator interposition, retain requested
and usable bytes, and explicitly mark glibc chunk counters unavailable/zero
for replacement allocators. No per-key allocation or routing change.
Gate80 passed heap, metadata and snapshot tests under both glibc and jemalloc
(3/3 each, 11.56s each); session 41688 reaped. Axiom's benchmark allocator was
restored to glibc. Document the existing RocksDB jemalloc difference.

Updated Axiom workload qualification is active, session 51125, packet
`/mnt/nvme1/axiom-snapshot-workload-qual.20261006.ksbdky4s`.
After it passes, qualify RocksDB serially, then launch the 1B comparison.
Keep source frozen during jobs. M3-M8 acceptance and implementation remain open.

PRIOR UPDATE 2026-10-06T07:15Z: corrected workload qualification passed all
three fixed cases and all five model checks per case, packet
`/mnt/nvme1/axiom-snapshot-workload-qual.20261006.f4wrhj1q`.
Session 45804 is reaped (exit 0); no representative repeat is queued.
The user asked about comparisons with equivalent RocksDB functionality.
Implementing a RocksDB adapter for the exact shared snapshot/churn/model
driver, including native batched MultiGet and reverse iteration. Matching
write-buffer settings alone does not establish matching total resident memory;
record metadata memory and RSS with explicit differences. Qualify the adapter
before proposing a representative baseline under the existing approval rule.
Then continue M6-M8; all unresolved acceptance gates below remain open.

PRIOR UPDATE 2026-10-06T07:04Z: representative yinqtv6x failed and is retained.
Its oldest-snapshot reverse phase drained future-only runs before entering the
merge; the process read 4,484,071,424 bytes before that phase completed. The
exact native pid/start identity was stopped via pidfd at 06:59:49Z; see the
packet stop-request.json and bench/checkpoints/20261006-snapshot-reads/DECISION.md.
Both calibration brackets completed, but no completed performance result is
accepted. Measurement session 46179 is reaped (exit 1).

The reverse cursor now returns an invisible key to the global merge instead
of eagerly finding the next visible key within its source. Scan omits point
runs wholly beyond the read boundary while retaining their range images.
Seek/direction changes fetch the first result before longer sequential refills.
Gate77 passed all five tests in 35.05s; session 87339 reaped. The deterministic
4096-future-key regression reads one page with a wholly newer run and two with
a mixed run, on both routing backends. Snapshot/family/cross-SST models pass.
Next rebuild and run the fixed workload qualifications for this correction,
then continue M6. No repeat representative/control/profile/5B run is queued.
M3 unresolved performance, M4/RD-6 acceptance, M5 performance and M6-M8 remain.

PRIOR UPDATE 2026-10-06T06:55Z: snapshot/read workload qualified and one
representative measurement is active. Packet:
`/mnt/nvme1/axiom-snapshot-workload-qual.20261006.yinqtv6x`.
Uninstrumented build76 passed; session 59651 reaped. Qualification session
56242 passed/reaped: empty values (257 keys), spanning values (101 keys), and
retained churn (100003 keys), all five full model/scan/reopen checks each.
The representative is 1M keys, 128B values, four writers, 64 MiB pipeline,
cache zero and WAL off. Two older snapshots span two overwrite/delete rounds;
three views measure Get, 64-key MultiGet and 16-row forward/reverse seeks.
An additional write round follows reader release. Full validation, flush,
close/reopen, routing, obsolete bytes and RSS are reported separately.
Measurement uses the packet's measure_snapshot.py under the benchmark lock,
with pre/post 4 GiB file calibration. Monitor measurement-status.json, each
step log, and representative/output.jsonl; do not launch another job or edit
the frozen source. No control/profile/5B run is authorized or queued.
After this result, retain/report it and continue M6 transactions/hooks.
M3 unresolved performance, M4 guardrails, M5 performance and M6-M8 remain open.

PRIOR UPDATE 2026-10-06T06:47Z: public DB/column-family component passed
gate75 (5/5, 33.27s): family models ordinary/streaming 1.22/1.12s, snapshot
models 15.74/15.14s and batch codec 0.04s. Session 76586 is reaped. Gate74
passed four existing tests but rejected the two new fixtures' 8 MiB adaptive
32-shard ceiling before opening; added the existing fixed/adaptive option and
used two fixed shards in the fixture. Invalid options now return InvalidArgument.

Public headers expose a DB pimpl, copyable opaque snapshots, family handles,
point/range writes, batches, MultiGet and iterators. Internal Database and the
frozen adapter retain plain keys; CFREGISTRY prevents format reinterpretation.
Registry names/ids/drop intents survive reopen; ids are not reused. Drop is a
prefix range deletion, with an intent completed at open if interrupted. Handle
batch ownership is checked before publication. Tests cover family isolation,
binary/empty/long keys, copied bounds, retained readers, cross-family atomicity,
unknown ids, foreign handles, corrupt registry and pending-drop recovery.

Next implement/qualify a snapshot/read performance workload, then M6
transactions/hooks and M7-M8. M4/M5 feature performance and older M3 performance
acceptance remain open. No benchmark/control/profile is active or queued.

PRIOR UPDATE 2026-10-06T06:34Z: MultiGet qualified by gate73 (6/6, 118.21s).
Ordinary/streaming snapshot models took 15.65/15.05s, cross-SST groups 10.12s,
Get probe 0.83s, Get sequence 1.03s, existing Scan 75.53s. Session 85662 is
reaped. MultiGet retains one snapshot across bounded 64-key route/I/O batches,
shares Get's resolver, and coalesces duplicate initial pages. The model checks
snapshot versions/deletes/ranges, 128-key calls under concurrent atomic writes,
and exactly one page/one wave for 64 requests on one page. Binary iterator
bounds and foreign handles are covered too. No speed claim follows from test
duration. M4 feature performance and older M3 acceptance remain unaccepted.
Next implement the public DB facade and persistent family registry according
to column-families.md, then qualify cross-family batches/drop/reopen. M5-M8
remain unfinished. No benchmark/control/profile is active or queued.

PRIOR UPDATE 2026-10-06T06:25Z: forward/reverse iterators qualified by gate72
(4/4, 40.52s): ordinary model 15.84s, streaming model 14.54s, bounded history
0.01s, cross-page/SST version groups 10.13s. Session 61884 is reaped. Iterators
own a snapshot, copied bounds/prefix and a bounded refill buffer. No memtable
or SST lease survives a returned positioning call. Reverse traversal uses
per-page offsets and descending-sequence group selection. Idle iterators span
32 flush/compaction generations in the model. Typed Scan wraps the iterator;
legacy output mode retains its compatibility scan. Performance is unmeasured.
Implementing MultiGet with shared candidate resolution, one TRL layout per
bounded batch, grouped/deduplicated initial page reads and snapshot filtering.
Next qualify batched reads against individual Gets through concurrent churn.
M4 performance, unresolved M3 performance, and M5-M8 remain open.

PRIOR UPDATE 2026-10-06T06:17Z: snapshot-aware forward Scan qualified. Gate70
compiled the core but the new test used C++20 string::starts_with in this C++17
project; corrected the fixture. Gate71 passed all five tests in 110.91s:
snapshot model 9.44s, streaming snapshot model 9.24s, compaction versions 0.48s,
history budget 0.01s and existing Scan 91.75s. Session 74556 is reaped.
No benchmark is active or queued. Implementing a snapshot-owned iterator with
bounded refills so idle readers own no memtable lease, and page-offset reverse
cursors. Next qualify iterator model walks, bounds and flush/compaction while
idle, then implement grouped MultiGet. Parent M3-M8 remains unfinished.

PRIOR UPDATE 2026-10-06T06:09Z: snapshot Get component qualified. Gate69 passed
all nine tests in 25.44s (Database snapshot model 4.13s); session 2508 is reaped.
It includes concurrent batch/point writes, repeated flush/compaction, ownership
checks, ordinary point-read regressions and mmap allocation failure without a
record-log hole. Snapshot-aware forward Scan is now implemented with bounds,
prefix and the same sequence/range filtering. It reuses existing ordered
memtable views without building an unfunded history index; its bounded tail
selection excludes future versions. The old Scan API remains unchanged until
iterator integration. Gate70 is starting for the expanded snapshot/scan model
in ordinary and streaming route modes, plus the existing scan regression.
Sources are frozen. Next settle that gate and implement persistent forward/
reverse iterator behavior without long-lived memtable pins, then MultiGet.
M4 performance, M3 unresolved performance and M5-M8 remain open.

PRIOR UPDATE 2026-10-06T06:03Z: Database snapshots and point reads are wired;
build/tests-69 is active, session 2508.
Gate67 passed all 10 flush/history/metadata-crash gates in 19.34s; gate68 passed
all six compaction/history/delete/range gates in 23.24s. Sessions 75351 and
29635 are reaped. Selective compaction now retains the model's requested
versions, deduplicates equal sequences across sources, and reclaims deleted
keys/history on a second eligible compaction after reader release. A version
group crosses input/output SSTs. Routes remain per distinct key. Partial
publication and source-prefix trimming cannot cut a retained group; record
flags propagate through partial/final metadata. Safe range coverage and marker
GC use the oldest reader/unfinished-writer bound.

Snapshot is a copyable RAII registration; ReadOptions owns a copy. GetSnapshot
takes the batch mutex before the sequence fence, protects active heads under
the active-set lock, and registers before rotation/writers resume. Flush and
compaction capture the registry. Snapshot Get filters memory, typed/legacy
records and range markers; historical disk reads skip newer values with one
tail-page read, then follow only that key's group. Foreign handles are rejected.
The snapshot-count property and explicit ReleaseSnapshot are exposed. New
tests cover empty/retained/copied/foreign/outliving handles, concurrent batches
and point writes, repeated rotation/compaction, empty/long keys and both page
packing modes. Allocation now precedes record-log extension so failed arena
allocation cannot leave a hole for history scans; its mmap-failure test is in
the same gate. Sources are frozen until this job completes.

Next inspect/fix gate69, then implement iterator/scan reader lifetime and
bounded forward/reverse cursors, followed by grouped MultiGet. M4 performance,
M3 unresolved batch/5B acceptance and M5-M8 remain open. No benchmark is queued.

PRIOR UPDATE 2026-10-06T05:45Z: disk version groups qualified; engine flush gate
67 is active. Gate65 passed 5/7 (96.19s), exposing two concrete failures: merge
consumed one physical version at a time and multiplied route provenance; the
continuation fixture still derived metadata names from legacy SST names. Both
are fixed. Merge now consumes each complete key group once and rewinds a
partition's lower bound before choosing its SST subset. Persisted record-flags
bit 1 marks history-bearing runs so ordinary compactions keep their seek path.
Gate66 passed all six affected tests (21.95s), including aligned/unaligned and
84 MiB groups crossing SSTs, current Get/Scan, reopen/compaction, delete,
continuation and metadata round trips. Sessions 39995 and 41675 are reaped.

Optional retention is now threaded through sort workers and serial/parallel
flush producers. Hash storage stays bounded by distinct input keys; history
adds no route per version. The history-only lane sizing pass uses selected
record bytes instead of current-head GetSize. Tests cover serial and 2/4 lanes,
absolute batch sequences and intermediate deletion versions. Build/tests-67
runs under the lock; sources are frozen. Next inspect/fix its result, then add
selective compaction history output and integrate the Database registry/API.
M4 snapshots/iterators/MultiGet and M5-M8 remain unfinished, as do M3 performance
acceptance issues. No benchmark/control/profile is active or queued.

PRIOR UPDATE 2026-10-06T05:33Z: disk version-group component gate is active.
Bounded memtable history passed tests-61 (8/9); its remaining legacy empty-key
fixture was corrected and passed tests-62 (0.23s). Tests-63 passed all three
snapshot/history/delete gates in 11.08s, including historical point reads at a
full resident limit without allocating an unfunded ordered index. Sessions
56004, 39345 and 41313 are reaped. History preparation remains unwired to the
Database snapshot API, so ordinary engine flushes still select heads only.

The optional typed WriteFlushRange retention plan emits descending versions
but only one routing witness per key. New page headers use bit 15 when the
first record continues the preceding valid page's group. Equal/empty fences
are encoded by the existing restart codec. Shared RewindVersionGroup uses
existing bitmap/metadata and one page buffer; Get and Scan apply it only when
a selected page has that flag. SortedRunReader's initial subset offset and
SstableFirstKey mask/validate the header. Full compaction input subset selection,
serial/parallel engine flush and compaction version output remain unwired.

Build-64 compiled the core but failed the new fixture's missing allocator
include/raw-pointer conversion; no tests ran. Those test-only errors are fixed.
Build/tests-65 is active as session 39995 under the benchmark lock. Sources are
frozen. The new fixture checks aligned/unaligned output, empty and 5000-byte keys,
point tombstones, an 84 MiB version group across SST files, exact route counts,
both stream readers, actual Get/Scan and clean reopen. Existing point-read and
Scan gates are also selected. Next inspect the result, fix any demonstrated
failure, then integrate the retention plan into engine flush and compaction.
Deferred memtable lifetime, public snapshots/iterators/MultiGet, M3 performance
and M5-M8 remain unfinished. No benchmark/control/profile is active or queued.

PRIOR UPDATE 2026-10-06T05:15Z: snapshot boundary/registry component qualified.
Build/tests-60 passed all six gates in 11.06s; session 64609 is reaped. The new
zero-sequence snapshot fence drains older reservations and gates later writes
until registration. Registry capture holds one mutex across reader collection
and CompletedBefore; copied handles share a registration and may outlive the
registry facade. Reader nodes and retention arrays have an explicit heap tag.
Tests cover batch/point concurrency, empty/abandoned fences, allocation failure,
cross-thread release and unchanged independent write acknowledgement. Physical
file retry ownership now survives allocation/callback exceptions without double
charging already-reclaimed files; both storage backends pass that regression.

Next: bounded memtable history. Existing admission funds one pointer per live
key, not every overwritten record. At the first snapshot boundary within a
memtable, mark its current heads using an otherwise unused in-memory tag bit,
without enlarging the 32-byte record or allocating an auxiliary map. Thereafter
fund one sort pointer per marked head plus subsequently admitted record from
the same resident limit. A flush sorts that candidate set and applies its
captured retention plan; no-snapshot memtables keep the ordinary head-only path.
The mark is atomic, never persisted, and sequence/type decoding masks it. This
component must qualify before wiring Database snapshot creation. M4 memory
ownership, multi-version disk groups/merges, read APIs and M5-M8 remain open;
M3 batch/5B performance remains unresolved. No benchmark/profile is active.

PRIOR UPDATE 2026-10-06T05:02Z: physical-file lifetime integration qualified.
Build/tests-58 passed all 17 selected functional/read/cache/Scan gates in 116.42s
(Scan 91.73s; new Database lifetime test 0.60s on both backends). Build/tests-59
passed all nine scheduler/recovery gates in 243.75s, including sizing crash,
grouped/sibling folds, close behavior, young generations and bottom epoch crash
recovery. Sessions 63623 and 87173 are reaped; no job is active.

Scheduler tests now pin real metadata, and separately use the test-only
`compaction_retirement_gate.h` to hold the selected coordinator's source
invalidation directory-sync completion for claim/topology inspection. It
interposes fsync plus libstdc++ Directory remove only in those four test
executables; production readers and unrelated flushes do not wait on it. The
new Database lifetime test has no such pause and proves actual completion while
old files remain pinned. No speedup or broad M4 acceptance is claimed.

Next executable component: snapshot boundary fence and concurrent-reader
retention registry. Snapshot creation must hold batch_write_mutex before the
publication fence, hold neither active-set nor flush-queue locks while draining
older reservations, and register before releasing later writers. Retention
collection must capture reader boundaries and the unfinished-write boundary
under one registry lock. Ordinary write acknowledgements remain independent.
Full M4 still needs deferred memtable ownership, bounded history sorting/flush,
multi-version groups/compaction and reads, snapshots, iterators and MultiGet.
Do not reserve speculative history capacity or duplicate unaccounted sort
arrays. M3 batch/5B performance and M5-M8 remain unfinished.

PRIOR UPDATE 2026-10-06T04:49Z: build/gate-58 is starting under the serial
benchmark lock. Physical-file ownership component tests-57 passed both lifetime
and heap gates (0.06s), session 95764 reaped. Engine integration now gives each
immutable metadata image a physical SST interval lease. Retired prefixes and
whole runs defer exact SST/TRL deletion until the last covering view releases;
no per-key state or TRL changes. Obsolete file count/bytes and reclamation errors
are exposed. Mount ownership outlives retained physical files; cache drops name
an exact incarnation/file. The old routing-ID reference array remains diagnostic,
not a compaction barrier.

Both whole-input and prefix reader waits have been removed. Deferred retirement
also covers canceled published outputs. Sequence authority now travels in the
immutable metadata; legacy Get/Scan no longer consult a possibly recycled ID
after acquiring their physical view. The second post-CompactRuns input metadata
retirement was removed: IDs may already have been reused after the first exact
visibility withdrawal. New tests pin an old view through 24 flush generations,
require routing-ID reuse and compaction/shutdown completion, compare its bytes,
then require obsolete-byte/file reclamation on release (Directory/private pool).

Sources are frozen for build/tests-58. After the gate, migrate the remaining
scheduler tests whose old fake reader counter deliberately held a merge claim;
real readers now pin metadata and must permit that claim to finish. Their Pin
helpers are converted but timing assertions still need qualification. Then
continue reader Version/snapshot retention, iterators/MultiGet and M5-M8. M3
batch/5B performance remains unresolved. No benchmark/control/profile is active.

PRIOR UPDATE 2026-10-06T04:34Z: physical naming/recovery integration passed.
Build-53 passed; tests-53 passed 20/21 in 82.36s, with database_delete failing
only because its physical-bottom fixture still opened a legacy name. The
fixture now uses the metadata's physical number; tests-55 passed that full test
(10.74s). The new migration test initially expected a legacy file to remain
after shutdown, but the valid background compaction had already migrated it;
its assertion now permits that rewrite while checking both old and new values.
Build/tests-56 passed the migration test (1.58s): legacy open/write/compaction,
obsolete modern and legacy SST/TRL names under a live routing ID, missing counter
state for point and SST-free range runs, Directory and private pool remounts.
Sessions 28397, 51000 and 34069 are reaped. Build-54 stopped before compilation
because the new target required CMake regeneration; its log is retained.

No build/test/benchmark is active. Next: physical-file ownership per immutable
metadata view, deferred prefix/whole-run retirement, exact incarnation cache
cleanup, and deterministic held-reader tests. Keep TRL representation and
bounds unchanged. A short Get already pins immutable metadata; extend that
existing ownership rather than adding per-key state. Reader waits remain until
that component is implemented and qualified. Snapshot visibility/retention,
M3 batch/5B performance and the rest of M4-M8 remain open.

PRIOR UPDATE 2026-10-06T04:25Z: physical identity integration is ready for
its first build/gate. Build/tests-52 passed all four metadata/fragment/allocator
gates (0.48s); session 45612 is reaped. The preceding tests-51 failed the new
physical-path metadata round trip (ENOENT); the loader's existence check still
used legacy names. That path was corrected and the fixture now creates its
named SSTs. Preserve tests-51 and its fixture as failed evidence.

New Database flushes and compaction outputs now allocate durable file numbers.
Serial/parallel SSTs, witnesses, metadata fragments, source-prefix views and
replay carry them. Legacy low-level callers still default to file number zero.
Modern markers use `bucket-ID-min-max.f<16hex>.marker`; run-generation bindings
have a compatible v2 including each input/output file number. A reused routing
ID may repeat the same sequence envelope, so sequence matching alone is not
safe. The new recovery test covers exactly that case, interrupted input-metadata
removal, wrong output identities, legacy v1 and private pool remount.

No job is active yet. Next: build-53 and focused physical identity, allocator,
flush/compaction/recovery/read/delete/batch tests, then add Database migration
and orphan-replay coverage. Reader waits are still present. After naming and
recovery qualify, implement deferred physical ownership and snapshot retention.
No benchmark/control/profile is active or queued. M3 batch/5B performance and
the rest of M4-M8 remain open; component gates are not parent completion.

PRIOR UPDATE 2026-10-06T03:57Z: build-49 and all 16 focused read/deletion/
batch/Scan gates PASSED in 128.45s. The three GetWithSeq modes each passed in
1.03s; database_scan passed in 90.63s. Exec session 52424 is reaped. No job is
active. The range workload and its original full qualification remain frozen
evidence for the preceding source; the subsequent sequence API and covered-run
pruning have the focused gates above, without a new performance measurement.
Next executable work is M4 stable physical file identity and deferred reader
retirement. Preserve short current reads, existing routing IDs/geometry and
legacy names. Long-lived readers must not block flush or compaction. Batch/5B
performance, snapshots and subsequent milestones remain unresolved.

PRIOR UPDATE 2026-10-06T03:54Z: the complete range measurement PASSED at
03:52:19Z in `axiom-range-workload-qual.20261006.xbc0ecxv`; exec session 78951
is reaped. Pre/post calibration and all five 1M-key model checks passed. The
100 range calls took 0.336566s (297.119 calls/s), with 8.842ms mean, 176.161ms
p99 upper bound and 287.543ms maximum. Separately timed maintenance/model/reopen
work took 235.064920s; RSS peaked at 113,136 KiB. The report is
`bench/workloads/results/20261006-range-delete.md`. This pattern retained
440,000 covered physical entries; whole-cohort counters covered only marker-only
inputs. Do not claim whole-data physical reclamation or a speedup.

The working tree now exposes GetWithSeq from the same Get resolution, including
retained deletion sequences and legacy synthetic run sequences. It also skips
point probes when a candidate's sequence upper bound is strictly older than
captured range coverage. The prior measurement does not include these changes.
Build-49 PASSED; tests-49 are ACTIVE in exec session 52424 under the benchmark
lock. Fifteen of 16 focused gates passed, including all three new sequence-read
modes and zero-I/O covered-run assertions; database_scan remains running.
Next: reap the gate, record its result, then continue M4 reader ownership and
snapshot publication. No measurement/control/profile is active. M3 batch and
5B performance issues remain open, and M4-M8 remain the parent objective.

PRIOR UPDATE 2026-10-06T03:45Z: refreshed range engine qualification PASSED
at 03:44:52Z in `axiom-range-delete-qual.20261006.wtf179z6`. All 77 legacy
(321.04s) and 77 paced (328.66s) gates passed, as did frozen-adapter/native
content, six-reopen and 10M accounting checks. Exec session 99326 is reaped;
core freeze has ended. All 273 engine source hashes matched the workload packet
and current source before the next edits. Exact hashes and limitations are in
`bench/checkpoints/20261006-range-delete/RESULT.md`.

The one representative range measurement is ACTIVE in
`/mnt/nvme1/axiom-range-workload-qual.20261006.xbc0ecxv`, exec session 78951.
Its exported `measure_range.py` holds the benchmark lock through pre-calibration,
the 1M-key/100-range-call workload and post-calibration. Monitor
`measurement-status.json`, `representative/status.json` and the phase logs.
No overlapping build/test or automatic retry. Worktree edits cannot change the
exported binary. Next independent implementation is GetWithSeq (contract in
`docs/mvcc.md`), followed by M4 physical-reader ownership and snapshots. M3 batch
performance and 5B guardrails remain open; do not mark the parent complete.

PRIOR UPDATE 2026-10-06T03:37Z: all four fixed range workload cases PASSED
at `/mnt/nvme1/axiom-range-workload-qual.20261006.xbc0ecxv` (finished
03:31:00Z): uneven ranges, empty values, single-key ranges and the 100,003-key
compaction case. Each passed all five full Get/Scan model checks through delete,
reopen and reuse. Exec session 35952 is reaped. The exported uninstrumented
binary SHA256 is `29f2a574a380eec630f8e2cdbf2df723e2b36488c7c64c706214aa56cba48d7f`.

Refreshed engine qualification is ACTIVE at
`/mnt/nvme1/axiom-range-delete-qual.20261006.wtf179z6`, exec session 99326,
driver PID 2622363, started 03:32:21Z. It includes the new empty-cohort regression
(77 gates per mode), then recompiles frozen adapters and runs their existing
native gates. Core sources (`include`, `src`, `tests`, `lib`, root CMakeLists)
remain FROZEN through its source checks. No representative measurement is active.
After this qualification passes, compare its core snapshot with the workload
manifest, then run the exported `measure_range.py` once under the benchmark lock.
The packet specifies 1M keys, four writers and 100 range-delete calls, with device
calibration before/after, independent validation and retained evidence. No new
control or automatic retry. M3 performance and M4-M8 remain unfinished.

PRIOR UPDATE 2026-10-06T03:30Z: tests-47 reproduced the marker-only abort
in 1.25s. The coverage helper now verifies a run with empty point fences before
using its marker sequence envelope to reject coverage. A valid empty SST has
no point versions to compare or route. Tests-48 passed all five focused range
gates in 13.55s, including the new empty-cohort regression (0.41s), three API
modes and bottom reclamation/crash recovery. Sessions 57252 and 2839 are reaped.
The broad qualification driver now includes the new regression (77 per mode).
A fresh workload build/qualification packet is launching; retain the old failed
packet. Finish these fixed cases, refresh the changed engine qualification, then
take the one bracketed range candidate measurement. No representative run yet.

PRIOR UPDATE 2026-10-06T03:27Z: the range workload exposed an additional
marker-only compaction failure. Packet
`/mnt/nvme1/axiom-range-workload-qual.20261006.h6fte_3e` built/exported binary
`2166e83356019a04813385a05aa87901468135d30e4f5d92ab87676ebecce5c9`.
Uneven and wide-empty-value cases passed all five validations, but the 101-key,
one-key-per-range case aborted with `route transfer has no involved entries`.
The wrapper FAILED at 03:24:20Z; session 37427 is reaped. No representative
measurement was launched. Preserve this packet and database as evidence.

The suspected boundary is a marker-only run whose prior compaction added an
empty physical SST. Whole-cohort coverage currently rejects it from the marker
sequence envelope before recognizing the lack of point records; the ordinary
route-budget path then rejects its zero-route population. A focused
`database_range_empty_cohorts` regression is building/running unchanged core
in tests-47, exec session 57252. Next: retain the reproduction, fix recognition
of valid empty point images, rerun the focused gates, then rebuild/export a new
workload candidate and complete the four cases. Do not hide or bypass this case.

The preceding broad qualification `_e4r3drl` PASSED at 03:22:22Z: 76/76 legacy
(322.10s), 76/76 paced (324.75s), recompiled frozen adapters, native content and
six-reopen checks, and the 10M accounting/generator gate (stream hash
7023220731793515057). It establishes that snapshot's gates, not this newly
discovered shape. Core freeze has ended. M3/performance and M4-M8 remain open.

PRIOR UPDATE 2026-10-06T03:08Z: range semantics and whole-cohort reclamation
passed tests-46, six gates in 24.17 seconds, including point-delete regression,
the three range API modes, the expanded bottom-reclamation matrix and durable
generation cleanup. A covered 8192-key bottom skipped 502 merge pages and read
three boundary records, retiring all 8192 routes. A process exit immediately
after empty-output registration recovered without resurrecting input values.
Whole-run reclamation is currently limited to fully covered ordinary cohorts;
mixed cohorts, selected-resident folds and fused memory use the safe normal merge.

Broad qualification is ACTIVE at
`/mnt/nvme1/axiom-range-delete-qual.20261006._e4r3drl`, exec session 98846.
The driver takes the benchmark lock, qualifies legacy/paced engine gates,
rebuilds the unchanged frozen adapters and executes their existing native gates.
Core sources (`include`, `src`, `tests`, `lib`, root CMakeLists) are FROZEN until
the driver completes its source checks. No performance measurement is active.
Next independent work: finish the separate range-delete workload/validator;
after qualification, build it and run its fixed functionality cases before the
candidate measurement. Batch/5B performance and M4-M8 remain unresolved.

PRIOR UPDATE 2026-10-06T02:55Z: range-delete integration builds (builds-43/44).
Tests-43 passed all six existing regression gates in 104.19 seconds: point
Delete, the three batch modes, Scan and range metadata. Earlier tests-42 passed
ten component/flush/memory/write-stall checks in 2.18 seconds. New database
range tests-44 are running serially under the benchmark lock, exec session 6814,
log `/mnt/nvme1/axiom-semantics-tests-44.log`. No performance run is active.

The WAL-off API and batches now accept DeleteRange. Reads overlay shared range
coverage independently of hash candidates; a publication epoch retries reads
that cross a range-batch handoff. Marker-only generations flush and reopen
without SSTs. Compaction propagates all markers through progressive output,
suppresses covered records using exact source-route retirement, and applies
the outside-version/outstanding-writer bound only to terminal marker GC.
Opening a committed run with missing or corrupt metadata now fails instead of
silently omitting coverage. These integrated range behaviors still need the
running database tests; no range completion or performance claim is implied.
Whole-run deletion without a full point-record scan remains unimplemented.
After these tests, fix any failures, complete that fast path and qualify the
range workload. Batch/5B performance and the rest of M3-M8 remain unresolved.

PRIOR UPDATE 2026-10-06T02:31Z: full write-stall/batch qualification PASSED
at `/mnt/nvme1/axiom-write-stalls-qual.20261006.hnww138z`, finished 02:08:32Z.
All 68 legacy and 68 paced engine gates passed, along with recompiled frozen
adapters, native content/grow-shrink/six-reopen checks and the 10M-load
accounting/generator gate. Exec session 25099 exited zero and is reaped. The
exact hashes and limitations are in
`bench/checkpoints/20261006-write-stalls/RESULT.md`. No benchmark is active.

Range deletion is now the implementation slice. The new immutable interval
index passed its model, boundary, ownership and linear-memory tests-38 in
0.12 seconds. Portable checksummed .rdel encoding/decoding and its corruption
tests passed: build-39 and both exact component tests-39 passed (0.12 seconds).
Run-metadata ownership is implemented and tests-41 passed all seven focused
checks (0.56 seconds): index, codec, range metadata, streaming, fragments,
compatibility buffer and flush commit. Range images use tracked shared ownership;
v5 metadata references content-named sidecars by count, size and checksum. Existing
point-only metadata retains its v4 encoding. Coverage survives range-only recovery,
fragment assembly, SST-prefix trimming and pinned reads after sidecar retirement.
Missing, corrupt and mismatched images reject; failed sidecar sync cannot replace
the old metadata. Build-40 failed only because a null-output codec test needed
an explicit pointer type after adding the tracked-buffer overload; build-41 passed.
All exec sessions are reaped; no build or test is active.
The next implementation wires private batch range storage into reads, flush, compaction
and clean reopen, including range-only runs and whole-run reclamation.
`docs/production/range-delete-decision.md` records the invariants. Database
range operations still reject before effects. Batch/5B performance remains
unresolved and M3-M8 remains the parent objective.

Prior focused no_slowdown batch qualification passed
all three flush modes in tests-37 (5.59 seconds). The other 16 focused checks
passed tests-36; its three new fixtures crashed because PinEmpty incorrectly
assumed an active generation existed after a batch-only ForceFlush. GDB located
that null fixture pointer; it now explicitly obtains the required generation.
The subsequent broader qualification is reported above. No performance control
or new 5B measurement was launched.

Prior point no_slowdown admission and pressure
properties passed tests-33: 11/11 gates in 18.83 seconds, including rejected
WAL admission, rotation retries, Delete, existing batches and WAL pipeline
checks. Tests-32 did not run: the first build exposed a public/internal Slice
name collision; the internal fence helper is now named SeparatorSlice and
build-33 passed. Batch no_slowdown admission and one budgeted retired empty
predecessor are now implemented; expanded tests cover delayed readers,
worker reclamation, rejected WAL rotation, failed batch preparation and the
ordinary/coalesced/fused modes. See
`docs/production/write-stalls.md`. No performance claim or new benchmark run.

Prior tests-31 passed all 10 selected engine gates
in 112.62 seconds: sequence/codec, Delete, ordinary/coalesced/fused batch,
serial/parallel sequence-base flush, bounded Get probes, all Get continuation
cases and Scan. Tests-30 first reproduced a 69-page typed false candidate;
the bounded decoder now passes the one-page check and all continuation cases.
This establishes the local read-amplification fix, not a completed representative
queue result. Batch WAL remains explicitly unsupported.

The separate batch workload passed all three fixed cases, including four full
model/reopen validations per case, with exported uninstrumented binary SHA256
`41063ce393af6e4ed090e5267973019751036fece6e597ebbeaf7f0dc1d6a800`.
Packet: `/mnt/nvme1/axiom-batch-qual.20261006.6vsfa77j`. The initial k9tbpvpw
attempt rejected adaptive-shard budget geometry before writes; 42vp2g70 passed
with fixed shards but had timing instrumentation enabled. The final packet
records AXIOM_INSTRUMENT=0 in both engine/driver flags and passed requalification.
Its representative native run and validator passed all four model/reopen checks:
4096 batches / 131072 record operations in 15.584812 seconds, 262.820 batches/s
and 8410.239 record operations/s. Write mean was 12.433 ms and maximum 4.930 s.
The complete bracket wrapper FAILED at 01:22:31Z: the post-run calibration's
mixed write ceiling exceeded its solo ceiling beyond tolerance. No performance
acceptance or retry is implied. Exec session 45826 has exited and been reaped;
no benchmark is active. Keep all packet evidence, including the 4GiB calibration
file. See `bench/workloads/results/20261006-batch-replace.md` for actual resource,
storage and calibration results. Finish write-stall qualification, qualify
affected engine/adapter paths and continue range deletion.
Batch performance remains open; this component does not complete M3.

UPDATE 2026-10-06T01:04Z: the agent ended the standalone qirje3vb
representative queue candidate after its reopened validation degraded to about
25 checks/s. The final progress sample is 3,441,920/5M at 2365.044s; process
physical reads reached 530,145,603,584 bytes for a 253,317,120-byte SST population.
Only the first complete model validation passed. Native PID/start identity and
command were checked through a pidfd before SIGTERM; the runner recorded
FAILED/-15 at 01:03:58Z and exited. No benchmark is active. Its exact decision
receipt is in representative/candidate-termination.20261006T010357Z.json under
the packet. This was a new agent decision about the standalone measurement,
not a reused user stop request or a YCSB service action. Preserve all evidence;
the full result is incomplete and is not performance acceptance. No replacement
measurement has been authorized by that termination.

The typed Get decoder appears to continue scanning after its selected page
misses. The discriminating database_get_probe test is drafted; the decoder is
not changed yet. See `typed-get-probe.md`. Build-29 only found that CMake needed
regeneration for new targets; configure-30 succeeded and build-30 is compiling
the probe test, batch tests, sequence/codec tests and existing Delete/Scan/Get
continuation gates under the benchmark lock. Next run the probe before a fix,
retain failure evidence, implement the bounded probe, and qualify batch
publication. The batch replacement workload and its validator are also drafted
but UNBUILT/UNRUN. Range deletes, write stalls and later milestones remain open.

UPDATE 2026-10-05T23:46:57Z: x9lk3szy COMPLETED. Native exit 0,
validation PASS, permission restoration PASS; both units are inactive. No active
benchmark remains and the source freeze has ended. Full comparison is in
`bench/checkpoints/20261005-point-writes/FINAL.md`: load 2.721195M/s, peak RSS
9,434,500 KiB, 1,861,042,694 completed, 178,981,146 rejected, cleanup 7.62489s.
The original workload hash matches both controls. Load/RSS guardrails pass;
the total-rejection guardrail fails. The final 200k phase newly differs from the
earlier accepted comparison: mean Get 2.774570ms versus 0.164989/0.166855ms,
245,389 rejections versus zero. Whole-run probes/Get are 1.02 versus 1.01,
pages/Get 2.31 versus 2.26. Do not call the complete performance gate accepted.
Do not reopen the already accepted first-350k slowdown investigation or launch
extra profiles, controls or repeats. Continue the authorized semantic work;
the later performance differences remain explicit in its acceptance evidence.

UPDATE 2026-10-06T00:05Z: exact bottom reclamation is implemented and qualified.
Tests-25 established the actual pre-fix failure (32 retained deleted keys in a
recovered two-fragment bottom); its database remains at
`/mnt/nvme1/axiom-delete-2355186`. Earlier tests-23/24 were fixture errors.
The bounded source-provenance protocol now retires discarded resident routes,
suppresses their output witnesses and drains width-refresh buffers even when
output is empty. Tests-26 passed focused Delete; tests-27 passed 11/11 paced
gates, including forced fingerprint aliases and width refresh; tests-28 passed
5/5 legacy Delete and streaming/rolling crash-recovery gates. Full details:
`docs/production/point-delete-followup.md`. Next build and qualify the separate
queue/delete workload, then measure it once.

UPDATE 2026-10-06T00:19Z: all four queue/delete qualification cases passed,
with actual rotation and six completed compactions in the churn case. The
exported packet is `/mnt/nvme1/axiom-queue-qual.20261006.qirje3vb`; its binary
SHA256 is `db714496ad99cb92d0656f0eea230940c1995b7d8aab9f5c7e8a77cbd81b6859`.
The representative measurement started at 00:18:56Z under the benchmark lock:
1M records, 4M cycles, four workers, 128-byte values, 64MiB pipeline, WAL off.
Native PID 2385983/start ticks 165633793; status and logs are in `representative/`
under that packet. No build or test overlaps this run. Continue monitoring and
complete all model validations/cleanup. Atomic batch prototype decision:
`docs/production/atomic-batch-decision.md`; see the following implementation update.

UPDATE 2026-10-06T00:47Z: the batch prototype is drafted, UNBUILT and UNTESTED.
It prepares one budgeted private MemtableSet, assigns its relative records a
global base only during publication, and transfers the complete sealed image
through the flush queue. Ordinary point completion still clears its own slot;
only later sequence reservations wait during the brief prepared-image handoff.
The sequence domain, Get/Scan, flush and memory compaction cursors now carry the
per-shard base. New tests cover preparation independence, older writers,
whole-batch Scan visibility, private failure, empty generation reuse, budget
bounds, coalesced/fused paths and clean reopen. WAL-enabled batches are explicitly
rejected pending frame support. The exported queue measurement is unchanged and
still active; after it finishes, build and run these tests before claiming any
batch functionality. The current reopen check has passed 3.20M/5M point reads;
the first full model/scan validation passed, but the second is much slower.
Preserve its full validation time and resource evidence. No extra profile or
repeat is authorized by this observation.

Current slice: end-to-end point Delete, including typed persisted records and
bottom-level reclamation with no resurrected values or retained output routes.
User requirement: tombstones propagate until a covering final compaction can
remove the key completely; live snapshots delay reclaiming required history.

UPDATE 2026-10-05T20:47Z: the lock-based visibility prototype is rejected.
The active frozen candidate g4ogsit5 has loaded 1.685B/5B at 1.649M/s overall.
Existing matched 100M-600M intervals show about 3.7x kernel CPU per insert.
One 10-second CPU profile attributes 33.59% of sampled process CPU to futex work
on the new completion and writer-registry mutexes, using captured syscall
addresses and binary disassembly (foreground DWARF callers did not unwind).
Evidence and exact caveats: `bench/checkpoints/20261005-semantics-visibility/DECISION.md`.

Working source has now removed the global publication/acknowledgement barrier
from single Put/Delete while retaining the original per-writer GC reservations.
The delayed-writer Delete test requires independent acknowledgement and immediate
read visibility, while retaining its cross-flush tombstone coverage checks.
These corrections passed focused build/tests-22: write_sequence_domain,
database_delete and database_scan, 3/3 in 10.36s. The broader qualification is
running at `/mnt/nvme1/axiom-semantics-point-qual.20261005.d3xmej5y`, driver log
at that path plus `.driver.log`. Do not reuse the rejected prototype's earlier
qualification as verification of the corrected source.
The former completed-prefix MVCC proposal is not an accepted implementation.

UPDATE 2026-10-05T21:02:38Z: the author explicitly said to stop and rerun without
the rejected barrier. The stop request is bound to g4ogsit5 only, recorded in
its campaign root at `stop-request.20261005T210238Z.json`. The guarded stop
completed; native status is FAILED/143 (intentional SIGTERM), permission restore
PASS at 21:02:53Z. Both native and coordinator units are inactive, all recorded
PIDs gone. The coordinator recorded HALTED with no automatic retry. Preserve
all evidence; this is not a completed benchmark or a reusable stop permission.

Replacement tooling: `bench/checkpoints/20261005-point-writes/`. It verifies
the exact stopped predecessor separately from the completed u0g9n68f receipt
anchor used by the unchanged runner. No new controls. Next: finish corrected
qualification, verify/export its frozen binary, dry-check the unchanged runner,
launch the authorized fresh 5B + six-phase candidate, and monitor through final
validation/comparison. Continue M3-M8 afterward; launching or finishing this
candidate does not complete the parent objective.

ACTIVE replacement 2026-10-05T21:14:53Z: qualification d3xmej5y passed all
52 engine gates in both modes (155.48s legacy, 154.94s paced), frozen adapters
rebuilt, native variable content/grow-shrink/six-reopen checks and the 10M offered
accounting/generator gate. Artifacts were SHA256-verified and exported to
`/home/ubuntu/axiom-semantics-point-qual.20261005.d3xmej5y`.
New binary SHA256:
`169a4c6cb81da838a0a1a07e86723fcf1c2d12bb21be0610b7abace3e77c0902`.
Six stop-receipt tests pass; dry packet
`/home/ubuntu/axiom-semantics-point-dry.w156ph3b` produces the identical
established paced runner (including first 2 TiB capacity and benchmark lock).

Current run root: `/home/ubuntu/axiom-semantics-point-run.20261005.x9lk3szy`.
Coordinator: `axiom-ycsb-semantics-point-x9lk3szy.service`.
Native directory: `growth.growth-x9lk3szy/runs/axiom-on-growth-x9lk3szy` under
that root. Native unit: `axiom-ycsb-eval-static-phases-growth-x9lk3szy-axiom-on.service`.
Runner/MainPID 2253476, start ticks 164529482; native PID 2253646/start ticks
164536446, wrapper 2253643. At 21:16:28Z, load 103.534M/5B at elapsed25.004733s,
4.141M/s cumulative (provisional). No stop request exists for this replacement.
The earlier g4ogsit5 stop request is exhausted and cannot be reused.
Monitor this run through all phases, cleanup and validation every 40-50s.
No builds/tests during the measured run; no extra profiles or control reruns.
Next: full comparison against existing v4 clr6tdyu/vdpeyybi, then continue the
unfinished semantic features. No performance gain or M3 acceptance yet.

UPDATE 2026-10-05T21:47Z: the corrected candidate finished the full 5B load:
native log runtime 1837.43s, throughput 2.7212M inserts/s. Existing v4 controls
are 2.712395M/s and 2.686904M/s, so the load-rate guardrail passes. The first
100k-offered phase is running without rejections so far; all six phases, final
resource/latency checks, cleanup and validation remain outstanding. This is
not whole-run or M3 acceptance. The exact active identities above still apply;
there is no replacement-run stop request.

UPDATE 2026-10-05T22:37Z: the author accepted the reported matched-time 350k
comparison: corrected343k completions/s, 2.05% rejected, Get mean20.55ms versus
controls347k/s, 0.86%, 13.62-14.36ms at9.8min. Exact evidence is in the current
checkpoint DECISION.md. Do not continue investigating that accepted slowdown.
No stop request: finish the current run's remaining phases, cleanup and checks,
then continue semantics. First100k and200k phases completed with zero rejection;
Get means0.251886ms and0.136043ms. Memory/correctness requirements still apply.
The next engine slice is the concrete exact-retirement reclamation gap in
`docs/production/point-delete-followup.md`; then qualify the queue/delete driver
and continue atomic batches, range deletes and write-stall behavior in M3.

While the measured engine remains frozen, the separate M8 queue/delete driver
is drafted under `bench/workloads/`. It is NOT BUILT OR TESTED. It models one
live ordinal interval per worker, exercises point Put/Delete churn and delete-all,
and validates every written key plus the complete live scan after flush and
clean reopen, including empty-value reuse. Next after the benchmark: build it
under the benchmark lock, qualify uneven worker partitions/WAL modes/empty
values, then run one representative queue/delete measurement. No new control.

Current implementation: typed records (Put/Delete and 56-bit sequence), mixed
legacy/typed run decoding, Delete API/WAL encoding, sequence-based Get and Scan
resolution, and bounded scan-window refill are wired through the engine.
Bottom reclamation now removes eligible tombstones, older input values, physical
routes and durable witnesses. Coverage includes outstanding writer reservations,
memtables and outside runs; reaching the bottom alone is not sufficient. The
epoch, streaming and complete-output exact retirement paths support reclamation.
All changes remain uncommitted and under qualification.

Build: `/mnt/nvme1/axiom-semantics-build` (Release, existing dependency sources).
Evidence: `/mnt/nvme1/axiom-semantics-tests-03.log` passes existing Scan,
runmeta_fragments and TRL collision/multiplicity tests. The Delete fixture needed
a full feeder tier to trigger demand-driven bottom compaction; no scheduler
change was necessary. `/mnt/nvme1/axiom-semantics-tests-04.log` passes Delete:
mixed legacy/typed runs, WAL on/off, empty keys/values, randomized model and six
physical bottom-reclamation fixtures (epoch/streaming, empty/live/outside older).
The first failed fixture at `/tmp/axiom-delete-1967750` established an empty-key
fence rejection and missing typed serial-flush metadata; both fixes now pass.
The inactive-demand fixture is `/tmp/axiom-delete-2004688`.

Broader evidence: `tests-05.log` passes 25/29 selected tests. Four fixtures still
asserted legacy encoding/page geometry. The updated tests preserve legacy byte
checks and add typed boundaries; `tests-06.log` passes all six targeted reruns,
including the delayed writer across rotation and all eight empty-fragment
arrangements. Standalone SortedRunReader discovers codec metadata and reports
truncated value varints; Get statistics retain the missing-key denominator.

`tests-08.log` exposed a real all-deleted-state bug: the next bottom merge
aborted because its resident had zero routes. Compaction now accepts empty
levels without inventing a witness or weakening checks for nonempty levels.
`tests-10.log` passes Delete (4.97s), including demand-driven compaction of an
empty bottom, reinsertion and reopen in both publication modes. The fixture
identifies progress by sequence frontier, since routing ids are recycled.
`young_run_fold` from updated main passed in tests-08. Failed fixtures remain at
`/tmp/axiom-delete-2025013` (insufficient demand) and
`/tmp/axiom-delete-2029516` (test missed recycled ids despite successful merges).
`tests-14.log` passes the WriteBatch codec and ten compaction/reader gates,
including rolling bottom (native and pool), young-run folds and bottom epoch
crash recovery. The pending-compaction-recency fixture now preserves the source
record's actual sequence in its synthetic typed image, as compaction does;
`tests-15.log` passes that regression for both formats.

`tests-18.log` passes historical memtable reads, selective version retention,
Delete, Scan and the three memtable memory/storage/lease tests (5/5, 15.15s).
The immutable log now retains delayed older writes without replacing the latest
hash slot. Historical reads use the existing ordered index plus its tail.
History selection is not yet enabled in database flushes or compactions.

`tests-19.log` passes completed-prefix concurrency, Delete and Scan (3/3, 15.14s).
The writer domain now has a monotonic visible boundary, recovered on open.
Successful single-record writes finish publication and wait for their sequence
range to become visible, outside the memtable/WAL locks. The delayed-writer
fixture flushes the installed Delete while its acknowledgement awaits the older
reservation, preserving its original cross-rotation GC check. Get/Scan do not
yet apply a read boundary; atomic batches remain unavailable.

Visibility prototype qualification stopped at
`/mnt/nvme1/axiom-semantics-visibility-qual.20261005.adnlaiii`, driven by
`bench/checkpoints/20261005-semantics-visibility/qualify.py`; log:
`/mnt/nvme1/axiom-semantics-visibility-qualification-adnlaiii.log`.
All 48 legacy-mode gates passed; 47/48 paced-mode gates passed. The failed
bottom-epoch crash-recovery gate aborted on a typed run recovered as legacy:
`FATAL: merge partition 2 of 4 failed (bucket-33): Invalid or incomplete
multibyte or wide character`. Preserve its data at
`/mnt/nvme1/axiom-bottom-epoch-crash-2098854`. The pending flush `bucket-23`
had typed SST bytes and a published legacy bitmap, but no format-bearing rmeta.
The injected process crash landed between those two publications.

Deterministic pre-fix evidence: `tests-20.log` fails both serial and parallel
typed flushes when stopped before rmeta rename: the legacy bitmap already
authorizes recovery. The fix publishes typed rmeta before exposing that bitmap,
including the shared parallel-flush/compaction metadata writer. Legacy format
publication remains covered. `tests-21.log` is testing the fix, four metadata
crash-boundary variants, Delete and the originally failing paced recovery gate.
All six pass in 7.86s. The corrected qualification completed at
`/mnt/nvme1/axiom-semantics-visibility-qual.20261005.cufjv003`, with its driver log
at the same path plus `.driver.log`; all 52 gates pass in both legacy and paced
modes. Frozen adapters rebuilt, native content/grow/shrink/six-reopen checks and
the 10M offered-stream qualification pass. Qualified artifacts were verified and
copied to root EBS for the runner's hard-link requirements:
`/home/ubuntu/axiom-semantics-visibility-qual.20261005.cufjv003`.

The first failed qualification did not reach adapter compilation or native
workload checks. Its packet remains evidence and must not be reused as a pass.

STOPPED 5B visibility-prototype candidate (historical, no control rerun):
`/home/ubuntu/axiom-semantics-visibility-run.20261005.g4ogsit5`.
Coordinator `axiom-ycsb-semantics-visibility-g4ogsit5.service`; native run directory
`growth.growth-g4ogsit5/runs/axiom-on-growth-g4ogsit5` under that root; native
service `axiom-ycsb-eval-static-phases-growth-g4ogsit5-axiom-on.service`.
Read `tracked-service.status` for exact PIDs and timestamps before any lifecycle
action. It was stopped using the author's 21:02:38Z request above. The predecessor was completed derived-fill
u0g9n68f, verified as the last raw-device user. The runner dry check matches the
established paced runner exactly. Same first 2 TiB only, fresh 5B, 16 load and 96
service workers, six 20-minute offered phases. Compare only against existing v4
clr6tdyu/vdpeyybi; new candidate code includes current main and semantic changes.
Its partial load is diagnostic evidence only. It never reached the workload
phases or final validation. The current replacement is x9lk3szy above.

Batch work: public Status/Slice headers and owned WriteBatch encoding with
ordered Put/Delete/DeleteRange/Merge records, family ids and validated binary
round trips. Codec/ownership/malformed-input tests pass; Database::Write and
atomic publication are not wired yet. Next implement read-sequence visibility
and version retention without a per-key side map.

The temporary sandbox startup failure after an access-mode change is resolved.
Execution and writes in the checkout and NVMe directory were rechecked; no
source work was lost. No build/test remained running after that interruption.

Next: verify compaction regressions after empty-level fix; finish route
fallback reclamation as needed. Continue M3 atomic batches/range deletes and
write-stall behavior, then M4-M8. M3 and the parent objective are not complete.
The M8 delete/batch workloads and 5B comparison against existing v4 controls
remain required; unit tests establish neither performance nor crash durability.

All builds/tests/benchmarks use `flock -n /mnt/nvme1/.axiom-benchmark.lock`.
Never execute `database_nowal_rotation`; unrestricted CTest excludes
`^(database_nowal_rotation|fuzzer|zstreamtest)$`. Never run `git remote -v`,
alter the frozen harness, read durable witnesses into the live routing algorithm,
increase TRLMap memory bounds, or introduce per-key auxiliary memory.
