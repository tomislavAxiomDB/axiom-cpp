2026-11-07T20:53:40.833893+00:00: USER AUTHORIZED COMMIT TO MAIN; LOCAL THREE-HOUR TRANSACTION RUN LAUNCHED.

Remote A at 1B remains RUNNING in the same v6 unit/PID11352/worker11674:
5743169888 ops / 3749.000077 s, 1531920.450798113 ops/s
(provisional). Three-hour A -> 5B -> conditional10B progression remains automatic.

Local transaction production lifecycle: /mnt/nvme1/axiom-production-continuation-20261104/transaction-production-3h-v2
unit axiom-ycsb-eval-relational-production-3h-v2-20261107.service, controller 555251/ticks 449519140,
invocation 1a22ac860ec740ccb6bc60fc3880c48c, boot 76719836-41fb-42f6-85ec-126b4e77e315.
Native PID 555313/ticks 449519939. Fresh full-device reset
on raw /dev/nvme2n1, serial AWS648C7147E0B6DA632, existing 2 TiB pool. Actual
profile unchanged: 999,561,142 initial entries, 16 loaders, 96 transaction callers,
600 s warmup, durable five-business-operation mix, rolling bottom, cache/memory/
routing/workers/allocator unchanged. Explicit sustained duration 10,800 s; one
final close/reopen with existing exact commit totals and sampled business checks.
RuntimeMaxSec21600 limits this workload service only; never machine shutdown.
No local run completion/performance claim yet. Final binary SHA
5eca6939f81159d8083135d0ab80ba24e5555b1ff6f3de993007c436f54b6658.

New harness qualification: 16 real-native configuration cases PASS; recorded
complete business-state trace and concurrent/reopen fixture PASS; bounded pool
fixture proves empty start, dirty pool/capacity refusal and data-preserving reopen.
First v1 launch refused an obsolete retained-root-metadata guard BEFORE data
creation; reset PASS, failure evidence retained. Fixed shared workload guard to
require empty fresh pool and only its own namespace on reopen. v2 replaces v1;
no stop request applies. Core changes were not needed for this harness correction.
Native build consistently AXIOM_INSTRUMENT=0, Release O3/march=native/glibc.

User requests all validated advances committed to main. Main is an ancestor of
this branch; preserve unrelated untracked files in its /home/ubuntu/axiom-cpp
worktree. Integrate by commit plus fast-forward, no push. Qualification index:
bench/checkpoints/20261107-production-readiness/validation.json. Ongoing sustained
runs, deferred 40M model volume and wider release decisions remain explicitly open.

2026-11-07T20:19:12.601835+00:00: SUSTAINED TEST DIRECTION CLARIFIED; RESTART-HEAVY 40M MATRIX DEFERRED.

User asks to run production traffic for hours with only a few database closes
and reopens overall. The short randomized model intentionally gives lifecycle
operations high frequency; multiplying that mix into 40M steps is not the
sustained production acceptance approach. Updated production_readiness_plan.md
section 6.2 and model-testing.md: retain bounded model/directed recovery tests;
defer the historical 40M volume target, without marking it completed. Do not
reintroduce the one-sample 15-day estimate as a prerequisite/resource blocker.
Normal traffic cannot establish rare transaction/snapshot/crash semantics;
retain their focused checks and address concrete gaps rather than repeat counts.

The active remote campaign already matches the requested pattern. Same unit
axiom-ycsb-eval-static-production-scale-v6-20261107.service, PID 11352,
worker 11674/start ticks 3856124 on 54.165.139.5. State RUNNING, phase a-1b:
2615446164 completed operations in 1719.00008 seconds,
1521492.7529264572 ops/s cumulative; provisional, not final acceptance.
Requested 3h A at 1B -> grow to 5B -> conditional 10B and sustained traffic
continue automatically, with database closes only at stage boundaries.
Local collector remains tracked as axiom-production-evidence-v6-20261107.service.
No runtime code/profile changes, interruption, extra benchmark, raw reset or
machine power action. The machine must remain running. Parent production open.

2026-11-07T19:50:38.849541+00:00: FRESH 1B LOAD PASS; REMOTE SCALE CONTROLLER ACTIVE.

Load completed exactly 1,000,000,000 successful inserts, native exit zero,
3,905,490 inserts/s, 258.685 s including cleanup. Full-device reset and empty
2 TiB pool verified; effective configuration matched the retained baseline.
Load evidence copied locally and its command/log/reset hashes verified.

Remote root /home/ubuntu/axiom-production-scale-v6-20261107 on 54.165.139.5.
Scale unit axiom-ycsb-eval-static-production-scale-v6-20261107.service; main PID 11352,
start ticks 3854290, invocation 1b41ee1c045a4b80a1e9fee60c33e6c2,
boot f45bbe5a-3592-468b-b813-279ec2654660, started 2026-11-07T19:49:58Z.
Handoff verification PASS: 10,000 reads, 13.483 s including reopen/cleanup.
Three-hour A at 1B is RUNNING, worker PID 11674/start ticks 3856124. First
9-second sample: 14,152,507 operations, 1,572,487 ops/s; provisional only.
Next automatically grow to 5B, conditional 10B and remaining sustained workload.
No full campaign result yet. Same database preserved across all these stages.

Tracked local evidence collector axiom-production-evidence-v6-20261107.service,
PID 550335, invocation f7bb321557784baa89f21a26d669323a, is active.
Local receipts and live status: remote-production-v1/restart-v6 under the
continuation artifact root. The workload deadline remains Nov 8 23:35 UTC;
NO shutdown/poweroff/cloud-instance stop is authorized, including on failure.
The running controller advances the campaign and the collector copies evidence;
this is an actual tracked continuation, not a promise of unstarted work.
Parent production remains open. Full model matrix remains unexecuted; its
single-sample serial estimate is not an established runtime requirement.

2026-11-07T19:47:05.785134+00:00: REMOTE RESTART LAUNCHED; MACHINE MUST REMAIN RUNNING.

Remote ubuntu@54.165.139.5 is reachable using the previously verified host key.
Prior assistant-created shutdown timer/service are absent, and the pending OS
shutdown was canceled and its absence verified before launch. No machine power
action is authorized. The workload-only deadline remains 2026-11-08T23:35:00Z.

The instance restart replaced raw /dev/nvme2n1 (serial AWSA6DB90CDF490F1E86);
both old pool header pages were zero. Started a fresh lifecycle with full physical
discard, the established 2 TiB pool, and unchanged validated engine/profile.
Root /home/ubuntu/axiom-production-scale-v6-20261107; initial load unit
axiom-ycsb-eval-static-production-load-v6-20261107.service
PID 3402, start ticks 3827233, invocation
30638ebde92442c2a8a3081bcdf9975b, boot f45bbe5a-3592-468b-b813-279ec2654660.
Native binary SHA e2791f9a0b4c8ac719462c37665dafab75f02ba15b17fa1444ca380474eab32e.
Local receipt: remote-production-v1/restart-v6/bootstrap-launch.json under the
continuation artifact root. Initial 1B load RUNNING; not yet a completed result.
After exact successful load, bootstrap automatically starts the qualified scale
controller: 3h A at 1B, grow to 5B, conditional 10B within existing capacity,
remaining sustained workload and final bounded reopen check. Database retained.

User asked about the reference model and 15-day estimate. Clarification: model
is test-only C++ ordered maps. The 15.3676-day number is a linear serial estimate
from ONE 2,002-step/66.388-second sample, not an established required duration.
That sample includes 179 reopens, 149 flushes, 149 compactions, 130 family
recreations and repeated full-key/snapshot/iterator checks. No per-step timing
attributes the total cost. Do not claim 40M ordinary database calls take 15 days,
or treat this single-sample projection as a demonstrated resource blocker.
Full matrix remains unexecuted; acceptance criteria have not been reduced.
Parent production objective remains open. No commits, pushes or subagents.

2026-11-07T09:42:31.553017+00:00: ADDITIONAL LOCAL PRODUCTION COVERAGE DELIVERED; ENGINE/PROFILE UNCHANGED.

historical-runmeta-corpus-v2 PASS:24new corpus seeds from12unchanged real metadata
files:8version3 pinned-main2acfe68 and4version8 current clean/interrupted rewrites.
Native verify_runmeta_corpus accepts all24;26total corpus seeds plus100000generated
inputs PASS metadata/codec/heap ASanUBSan, other dependencies native.26recorded
sparse SST extent fixtures support actual metadata stat checks; no record payload
or physical-device simulation claim. tests/fuzz/runmeta.cpp only fixture extension;
new helper, verifier, provenance+extenttable andoptionalCMake target added to
worktree. Originalgolden/crash/rewrite hashes unchanged. v1failedfixture lacked
required SST extents and correctly rejected firstseed; originalfailure preserved.
FinalinputbinarySHA c0b571da81aeea1b1094131d2d63e89302fa4e12fde9a0ed94e8eed4d34a2e15.

compaction-power-loss-v1 PASS sixnew actual-SST-output loss cases using finalnative
core7c577beb25accd6c7c24964efde92aca50b0143498bcf34c23d7a6ed2b726eba.
Drop/subset/tear atdirtydata sync1/2: restoreddata pages21/6,11/4,1/1 respectively.
Setupacknowledges3family puts/deletes/merge/range-delete/reinsert, thenflush+close+
reopen BEFORE arming; active memtable empty, so postarmSSTwrites arecompaction.
Allacknowledged state andsecondreopen PASS. ThreeexistingFlushloss cases PASS
on samebinary (9/6/1actualdatapages restored). Selectedoutputsyncsonly, not every
source-retirement/directory/device failure. Extendedtest_flush_power_loss.cpp,
wrapperoperation/boundaryargs andsixnewCTestentries. CMake9registrations verified,
wrappercompactiontearboundary2 executedPASS. Existingfixture/resource settings
unchanged; no rawdevice touched. No broadsanitizer/benchmarkrerun.

Scalecontroller12testsPASS/current restart-v5 remainsprepared/notdeployed,
binarye2791f9a unchanged. Packagesv7 remainqualified (onlytest/controller/docs
changed thisturn). Remote54.175.191.160 stillSSHtimeouts; attemptedcancellation
connection didnotreachhost. Neverclaim remote machinebudgettimer canceled.
Oldlocalpowerautomationdisabled; latestuserNOAUTOMATICMACHINESHUTDOWN overrides
allolderhardoffinstructions. Firstremoteaction requiresverifiedtimer/pending
shutdowncancellation; thenboot/device/rawstate/knownkeyspacechecks beforetests.
No currentbuild/test/benchmark/collector active. No commits,pushes,subagents,
engine,allocator,workers,memory,cache,routing,compaction orstorageprofilechange.

Parentproduction OPEN. Localboundedupgrades/concurrency/parser/powerloss/package
checks delivered with scopes above; no exhaustivecrash guarantee. Outstanding
remote1B→5B/conditional10B sustainedscale result (prior1B3hPASS earlierbinary;
growthfailed), full40Mmodel matrix~15.37serialdays/resource decision, wider
portableCPU/distributions/licenseownership/signing decisions. Reuseaccepted
checks; do not manufactureanotherbroad rerun or start15dayexclusivejob silently.
Next executable remoteaction needsinstance/currentIP. Relevantindependentlocal
coverage completedabove; remaininglarge-campaign/releasechoices require concrete
resources/ownerinput. Currentstatus summaryadded atopproduction_readiness_plan.md.

2026-11-07T09:28:57.756888+00:00: SCALE CONTROLLER DELIVERED/LOCALLY QUALIFIED; REMOTE STILL UNREACHABLE.

New bench/production_scale_protocol.py and bench/run_production_scale.py use
explicit growth JSONL, exact count/frontier validation and successful native
exit before progression. Twelve protocol/process tests PASS in
production-scale-controller-v1; retained native131077insert output accepted.
Configuration drift, staleboot, partial growth, active/enabled shutdown timer,
incomplete/duplicate output, failed process and exhausted budget are rejected.
Requested1B3h→5B→conditional10B order and existing capacity policy preserved.
No engine/native binary change, no benchmark, raw reset, shutdown, retry or
remote deployment. Controller keeps database on success/failure. Older known
shutdown scripts remain disabled; remote timer cancellation STILL UNVERIFIED.

Current restart-v5 archiveSHA4ad9975c03fb6fedade77b4cfa1dbf36bd5bddd12608631b14fe9d2f18210e5e, binary unchanged
e2791f9a0b4c8ac719462c37665dafab75f02ba15b17fa1444ca380474eab32e.
restart-v4 nowSUPERSEDED_DO_NOT_DEPLOY. v5 plan requires fresh currentboot,
shutdown-cancellation and known1Bkeyspace evidence before any native launch;
no initialload or launchwrapper fabricated while remote state is unknown.
LatestSSH54.175.191.160 timedout. No active remote/local test currently.

Next independent local task: extend run-metadata input corpus with retained
pinned-main and current rewrite files from already-qualified upgrade fixtures,
then bounded input qualification. Existing TSan lock-order warning already has
mutual-exclusion proof in tombstone-gc-progress-v1/tsan/lock-order-assessment.json;
do not reopen it or suppress/relabel its original failure. Parent production
OPEN: remote scale and larger model/resource/release choices remain outstanding.
No commits,pushes,subagents or validated-setting changes.

2026-11-07T09:12:55.125080+00:00: USER PROHIBITS AUTOMATIC MACHINE SHUTDOWN; OVERRIDES EARLIER DEADLINE-POWEROFF INSTRUCTIONS.

Never power off/stop a machine or cloud instance, or schedule that action, without
a new explicit user instruction for that specific action. Recorded in home and
repository AGENTS.md. A runtime/cost limit does not authorize machine shutdown.
Keep existing workload time bounds; do not infer permission to extend workloads.

Local prior collectors/launch scripts disabled at remote-production-v1/collect.py,
launch-remote.py andscale-v2/collect.py; their exact former source and hashes retained
in no-machine-shutdown-20261107/status.json. Original collector unit is inactive,
MainPID0/loadnotfound; no local shutdown timer found in checked system/user units.
Remote54.175.191.160 still times out overSSH. Prior assistant-created remote
axiom-machine-budget-20261107.timer(service /usr/sbin/poweroff atNov8 23:35UTC)
MUST BE CANCELLED and cancellation verified before any test restart. Cannot claim
remote cancellation while host unreachable. Latestuser prohibition supersedes
all earlier instructions to preserve/recreate that machine-shutdown timer.

restart-v3 is SUPERSEDED_DO_NOT_DEPLOY. Current restart-v4 prepared, not deployed,
archiveSHA 69235280a0ab40fec97fa8dc6cadaca28b59e85d07cd6f999845075db6c828ad.
Qualified binary unchangedSHA e2791f9a0b4c8ac719462c37665dafab75f02ba15b17fa1444ca380474eab32e; no new build/test needed.
Profile forbids machine shutdown and keeps deadline as workload deadline only.
Includes syntax-checked cancellation helper and collector with no shutdown path.
Next: externalinstance start/newIP; cancel and verify earlier shutdown timer and
pending OS shutdown FIRST; then inspect boot/device/database state and establish
known keyspace before resuming requested scale stages. No benchmark is active,
no stop request targets a benchmark, no raw reset or engine/config changes.
Parent production work remains OPEN with the prior recorded passed/unfinished
gates. This user instruction is a machine-control constraint, not cancellation
of the production objective. No untracked background execution promised.

2026-11-07T05:05:44.342278+00:00: LOCAL COMPLETION CHECKS PASS; REMOTE SCALE BLOCKED ON INSTANCE START.

Parent production objective remains OPEN. No benchmark, build, test or collector
is currently running. No user stop request applies. No commit, push, deployment,
subagent, allocator/worker/memory/cache/routing/compaction/storage change.

- Old-format work: interrupted-upgrade-v5 PASS all six Directory/pool cases,
  full one-million-key verification and current rewrite/reopen. Flush loss v2,
  focused final concurrency TSan and 30-minute mixed stress remain qualified.
- Final SST reader qualification v3 PASS:16 allocation-bound cases,8 cross-file,
  32 padding cases and60seed corpus plus100000generated inputs. Six native gates
  passed on the preceding bounds fix; final padding change has directed/generated
  coverage. Reader/parser ASanUBSan, remaining dependencies native. Failed
  allocation control, old archive-member mistake, link-only failure and six-byte
  zero counterexample remain preserved. Final core SHA 7c577beb25accd6c7c24964efde92aca50b0143498bcf34c23d7a6ed2b726eba.
- Final growth driver: growth-driver-final-v1 PASS. Explicit CMake fixture target,
  delayed caller beyond old65536 window, uint64 bounds/error cleanup, loader and
  final binary reopen/read all132077 fixture keys. Prior native append of131077
  to1000 also PASS. Final YCSB SHA e2791f9a0b4c8ac719462c37665dafab75f02ba15b17fa1444ca380474eab32e.
- Packaging v7 PASS, version0.1.0+local20261107.5, final reader core included.
  Identical tar/deb payload, relocated loader, shell, reload/certificate restart.
  Daemon7335088bytes; tar6348925/deb5008834. Native CPU/Ubuntu qualification only.
  Tar SHA08842d93e402a24c1fa556b9f22183a636b9ef8cb5fc960f03dba229b87d7bf0;
  deb SHA731168e9741146f0c00c58d526b8c62059e8a3a81fe5bd893aa649d6b2c1966b.
- A/E comparison closed with limits in concurrency-ae-assessment-v1/assessment.json
  and20261107-concurrency-performance-review.md. A1548470/s(-0.793%). E current
  172498/172704vs historical182071; exact old executable now168393. Recent fixes
  not isolated as cause; no all-axis non-regression/speedup claim. Original failed
  guards remain failed, latency/RSS/routing/FPR/I/O/cleanup visible. Latest reader
  corrections postdate those measurements. No additional A/E reruns queued.

Remote54.175.191.160: three hours at1B passed16,416,340,154 reads/updates(~1.520M/s)
then grow5B failed after acknowledgement-window exceptions and signal11. Not a
5B/10B/24h PASS. That remote binary predates later concurrency/reader changes.
Collector copied and verified55,401,515B archiveSHA
9ceb96b0985cedfe480fa297f51765fbd82cedf6a82b53a23c33a8596c4d0305 then scheduled
shutdown04:43:45UTC. Collector now inactive. Latest SSH check timed out(port22).
Partial growth may have written records; raw persistence and contiguous keyspace
are unknown. Do not assume untouched1B, reset blindly, or reuse old stop requests.

Concrete restart payload PREPARED, NOT DEPLOYED:
remote-production-v1/restart-v3/axiom-scale-restart-v3.tar.gz,
SHA 16a858a48ef7b883bef521e00eb60e283083da6c92ccc3ee3fb9319dfef4cdc9, bytes27941919.
Contains final tested executable/runtime, unchanged profile, source/evidence and
replacement collector which never issues a power command. Syntax/loader checked;
collector not remotely exercised. No launcher/reset included pending known state.
Original hard deadline2026-11-08 23:35UTC remains unchanged. External instance
start is necessary; SSH cannot power on the stopped host and no cloud-control
access is available. New IP may be required. NEXT after start: verify newboot,
CPU/runtime/device serialAWS852839EEBB55A42C8/physical3750000000000/logical2TiB,
existing deadline timer and raw/database state; establish a known keyspace before
same-lifecycle1B→5B/conditional10B continuation. If new lifecycle is necessary,
use existing full physical reset/empty-start protocol and requested stage order.

Remaining acceptance: remote sustained scale/resource result; full40M model
matrix not launched(estimated15.37serialdays, resource decision outstanding),
broader historical/layout and crash-boundary coverage not claimed exhaustive;
portableCPU/distributions, source/license ownership and signing/release choices.
Bounded production checks do not mark the parent complete. User-facing next step
is external instance start/newIP; do not promise untracked background execution.

2026-11-07T04:49:15.512782+00:00: REMOTE 1B PASSED THREE HOURS; GROWTH HARNESS FAILED; HOST SHUTDOWN SCHEDULED AFTER COLLECTION.
Remote v2 completed exactly10800.004369s: READ8,208,122,768 + UPDATE8,208,217,386,
16,416,340,154 operations (~1.520M/s), valid true, cleanup2.89803s; still1Brecords.
Next grow-5b worker172747/ticks1771332 exited-11 at04:42:03Z. Log contains repeated
"Not enough window size" from legacy YCSB AcknowledgedCounterGenerator (65536 slots).
ClientThread catches utils::Exception and calls exit(1) while other threads run;
segfault follows exceptions, exact signal attribution not proven without core.
No growth completion; final observed progress0, not proof no inserts reached DB.
Controller preserved DB/no reset, restored root:disk0660 and stopped. Collector
copied55,401,515-byte archive and verifiedSHA9ceb96b0985cedfe480fa297f51765fbd82cedf6a82b53a23c33a8596c4d0305,
then scheduled remote shutdown04:43:45Z. SSH attempt rejected by pam_nologin.
Collector inactive/MONITORING ended COLLECTED_SHUTDOWN_SCHEDULED. Raw DB persistence
across host shutdown NOT established. Do not assume remote active or restart old
collector/old stop requests. Restart needs external instance action/newboot check.
Original hard machine budget Nov8 23:35UTC must not be extended.
Local archive remote-production-v1/scale-v2/production-evidence.tar.gz and
collected-grow-5b.log/command.json; earlier sealed remote binary lacks3concurrencyfixes.

New growth driver PREPARED live third_party/YCSB-cpp/core/growth_driver.{h,cc},
ycsbc main opt-in growth.records dispatch, tests/test_growth_driver.cpp. Exact
uint64 disjoint per-caller append ranges, ordinary adapterInsert, no intermediate
readable-key frontier/window, workersjoin beforecleanup onfailure. Preserves96
clients/engineprofile. Needs compilation/directedfake delayed>65536,overflow/error
checks andnativeappend/reopen qualification; no remote restart/newbundle yet.

Erepeat finished172704/s (-5.145% oldbaseline),RSS+0.947%,routingBPE+0.02843,
physicalreadbytes-0.076%,scanmean+1.215%,p99+4.819%,p99.9+9.543%,cleanup+0.355%.
Mostworkersfinishedbeforetail~8active ycsbthreads; compactionidle. FirstEhad+29%
postloadmergeinputs. completion-thread-review-v2 corrects v1zero-line alignment;
neveruse v1baseline(loadmisaligned). Bothcandidate guardsremainvisible.
ACTIVE exact retained oldbinary control: concurrency-e-old-control-v1,
unitaxiom-ycsb-eval-static-concurrency-e-old-control-v1-20261107.service,
PID518533/ticks443686621,start04:41:04Z,invocation2b3045f883804355b01799d588826309.
Sameacceptedoldbuild/profiles/fullrawresets, no source changes. Purpose distinguish
old/new code vs current compaction/finalworker variability. Finishreview, no broader
rerun campaign. No stoprequest, no concurrentheavytests.

record-input-bounds-v1 negative CONFIRMED16attempted4GiB allocations from4KiB SSTs,
interceptedbeforeallocation. Live sorted_run_reader CopyStreamBytes nowbounds count
bybuffered+remainingrunpayload withoverflow-safe pagecomparison; borrowedfastpath
untouched. Initialfixcontrollerwrong archive membername leftoldobjectfirst; record
FAILED preserved. fixed-v2 correctly replaces sorted_run_reader.cpp.o; PASS16negative
+8validcrossfile cases,coreSHA c3a00f698ee8c57c04dba245db698f8703929c6d148682b9b2efd2ce6d7eba82.
New fullrecord fuzz target prepared tests/fuzz/sst_record.cpp+CMake. Broadernative/
ASanUBSan generatedqualification andpackage refresh pending. Latestpackagingv6 still
priorqualifiedcore, doesnotinclude readerfix. ParentOPEN; full40Mmatrix/resource,
broadercoverage/releasescope ownerdecisions remain. No commits/pushes/subagents.

2026-11-07T04:34:19.640466+00:00: SIX INTERRUPTED UPGRADES + FLUSH LOSS + FOCUSED TSAN PASS; E REPEAT ACTIVE.
First concurrency-ae-v3 finished both raw lifecycles/reopens/full physical resets.
Overall sequence FAILED performance guards; do not relabel it PASS. A 1,548,470/s
vs 1,560,850 (-0.793%), RSS -3.175%; E 172,498/s vs 182,071 (-5.258%), RSS +6.101%.
measurement-review.json retains latency, routing BPE/FPR, physical I/O and cleanup.
E post-load completed merge inputs 919,356,954 vs 712,498,550 (+29%); middle merge
15.84s vs 6.07s. Physical scan bytes +0.69%; supports timing explanation, not proof.
13 routing/governor/allocator files identical to accepted source; final layouts differ.

local-finish-v1 PASS_LOCAL_SEQUENCE_REVIEW_REQUIRED, PID499012/ticks443607613,
unit axiom-production-local-finish-v1-20261107.service,
invocation56454e128e2f4d728016652ba085f093, start04:27:54.378874Z, finish04:30:26.973187Z.
Independent correctness proceeded with performance_accepted=false. Original waiting
flush-v1/TSan-v1/upgrade-v4 controllers failed upstream gate, ran no checks, preserved.
flush-power-loss-v2 PASS: 3 actual SST-loss modes (9/6/1 data pages restored),
all acknowledged values + second reopen; 6 overlay contracts, 18 WAL +18 registry PASS.
manual-generation-closure-v1/tsan-final-v2 PASS all3directed concurrency cases,
whole-engine TSan/no suppressions. Prior unrelated full-suite warning not relabeled.
interrupted-upgrade-v5/qualification/status.json PASS all6 Directory/pool cases:
before/after early fragment registration plus one completed L0 slot0/span1 in K2.
Unmodified pinned old archive; full1M-key model/current rewrite/reopen, golden/crash
images unchanged. Selected boundaries only. Packages v6 and mixed30min remain PASS.

ACTIVE axiom-ycsb-eval-static-concurrency-e-repeat-v1-20261107.service,
invocation04ae91ed84a7497c8e80a1dec61ddf34, PID508759/ticks443617365,
start2026-11-07T04:29:31Z; sequence-status.json and tracked-service.status under
concurrency-e-repeat-v1. Exact same binary326b677597d09bc829c9a6524ca87e8606acca80ec4fa7eb1cc5d4abc830a5fb,
no rebuild/tuning, unchanged 1B/30M E and full raw nvme2 physical resets. One repeat
tests reproducibility; final MEASURED_REVIEW_REQUIRED requires manual all-axis review.
No benchmark stop request applies. No concurrent heavy local work.

Remote scale-v2 remains RUNNING phase a-1b, sample 2026-11-07T04:33:31.683835+00:00,
15689909041 reads/updates at 1519015/s, still1Brecords.
Exact unit/PID69928/ticks687895/boot unchanged; collector active. 3h1B ends~04:41:16Z,
then sameDB growth5B/conditional10B, unchanged2TiB. Nov8 23:35UTC hardoff retained.
Remote earlier binary does not contain later3concurrency fixes. Parent OPEN.
Next finish E repeat review, remote growth/resource assessment, remaining production
coverage. Full40M model matrix (~15day serial estimate) not launched; broader
parser/crash states and portableCPU/license/signing/distribution decisions remain.
No commits/pushes/subagents/settings changes.

2026-11-07T04:15:55.895623+00:00: FOLLOW-UP CHECKS QUEUED BEHIND ACTIVE A/E.
Local A/E v3 exact identity and raw lifecycle from previous entry unchanged.
A load completed3,893,720/s versus3,898,650/s baseline (-0.126%); run latest
755,188,375/1B at490s (~1.541M/s). Provisional, not final acceptance.

After A/E: existing flush-power-loss-v1 waits exact v3 PASS, then compiles/runs
new3actual-SST-loss cases,6overlaycontracts and retained18WAL+18registry cases.
After flush PASS: axiom-final-concurrency-tsan-v1-20261107.service,
invocation71ede156fde64872aa9deb11ef0bb5b1,PID487539/ticks443486920,
start2026-11-07T04:07:47.459122Z. manual-generation-closure-v1/tsan-final-v1/status.json
WAITING_FOR_FLUSH_RECOVERY. Reuse full-instrumented prior archive,refresh only
finaldatabase.cpp and directedtest,run3newconcurrencychecks without suppressions.
Do not call previous full TSan suite PASS; its old lock-order report is retained.

Then axiom-interrupted-upgrade-v4-20261107.service,
invocationabbe6c16fe41401b992ef84890d8517c,PID488549/ticks443505255,
start2026-11-07T04:10:50.807560Z,interrupted-upgrade-v4/status.json waits exact
TSanidentity/PASS. Extend qualified test-only oldprobe wrapper to NotifyL0Complete:
one same-valuewrite+ForceFlush yields slot0/span1 in unchangedK2; receipt requires
onlyonecomplete slot beforeexit90. Sixcases total: prior4before/afterfragment plus
Directory/pool openL0. Source/commands frozen, notyetcompiled/tested. Pinnedold
archive andfixture unchanged. No heavy jobs overlap benchmark lock.

Remote v2 unchanged RUNNING A1B, last13.824B operations at1.516M/s; same1Brecords.
Collector+Nov8 23:35UTC hardoff remain active. Next finishA/E comparison,queued
checks,thenremote1B→5B/conditional10B resource/scale result. ParentOPEN. No commits,
pushes,subagents,tuning or benchmarkstop request.

2026-11-07T04:06:31.996526+00:00: CURRENT/LEGACY RECOVERY AND PACKAGES PASS; LOCAL A/E ACTIVE.
api-model-input-v2 PASS: 146 valid byte programs,1052model steps,all12classes,
whole-engine ASan/UBSan; original link-only failure retained. poolregistry18PASS,
Directoryregistry8PASS with actual new/old rename outcomes. packaging-v6 PASS,
version0.1.0+local20261107.4 includes all3concurrencyfixes; tar/deb identical,
relocated loader/shell/reload/certificate restart integration PASS. No deployment.

interrupted-upgrade-v2 FAILED_UNREACHED: fold-specific crash hook not entered by
ordinary fixture compaction. v3 replaces only test interception with GNU ld wrapper
of exact pinned RegisterCompactedRun ABI; old engine archive/settings unchanged.
interrupted-upgrade-v3/qualification/status.json PASS four Directory/pool before/
after cases at actual fragment registration (complete=false), full1Mkeychecks,
currentrewrite/update/addition/reopen; sealedgolden+crashimages unchanged. Not all
fragment/source-retirement/openL0 boundaries. v3unitb6a459d863374720a2ee75e3171ef384
completed. post-mixed-v2 status remains FAILED at originallegacyattempt; preceding
individual passes valid. No failed record overwritten/relabelled.

ACTIVE local axiom-ycsb-eval-static-concurrency-ae-v3-20261107.service,
invocation69195f6dc0be4b1d8f0c30dc9c586063,PID476894/ticks443442964,
start2026-11-07T04:00:27.891660Z. concurrency-ae-v3/sequence-status.json;
tracked-service.status exactstopguard. Top tracked timestamp normalized to the
existing helper's UTC whole-second Z format, receipt retained, identity unchanged.
VerifiedRelease buildPASS;YCSBSHA326b677597d09bc829c9a6524ca87e8606acca80ec4fa7eb1cc5d4abc830a5fb.
Astarted04:01:33,worker479470/ticks443450475; last878.5M/1Bloaded at230s.
A1Bops thenE1B/30Mops,retainedacceptedcontrols;unchangedprofile/rawnvme2/2TiB.
Pre-lifecyclefullphysicaldiscard+emptyformat receipts retained;no stoprequest.
Failedv1/v2waitcontrollers never started builds/raw runs; stops don't applyv3.

ACTIVE waiting axiom-flush-power-loss-v1-20261107.service,
invocation33df7caeb384482694f8f49f452cf3a6,PID485335/ticks443471569,
start04:05:13.945611Z; flush-power-loss-v1/status.json WAITING_FOR_AE exactidentity.
Preparedtest-onlySSTlogicalwrite tags+physicaloverlay mustproveactualSSTpageslost;
then3Flushdrop/subset/tearcases,6overlaycontracts,18retainedWAL+18registrycases,
CTestregistration. OwnsbenchmarklockonlyafterA/Efinishes. NOTyetcompiled/tested.
No enginechanges. Sourceinspection confirmscurrentio_uringpaths READonly; SST
asynchronouswritersuseordinarywrite/pwrite. Don'tlistnonexistentwritepathasgate.

Remotev2unchangedunit/PID69928/ticks687895/boot1c3834c2-4be0-438f-bee2-461000fa01fe,
collectoractive. Last13.086Bops,1.515M/s,still1Brecords.3hphaseends~04:41:16then
sameDB5B/conditional10B;hardoffNov8 23:35UTCretained. ParentOPEN;nextreviewlocalA/E,
qualifynewflushcoverage,completefocusedfinalconcurrencychecksandremoteresource/
scaleassessment. Full40Mmodelmatrix~15dayserialresourceissueandreleaseownerchoices
remain; no tuning,commits,pushes,subagents or remote reset.

2026-11-07T03:55:36.910392+00:00: MIXED30MIN PASS; API LINK FIX QUALIFYING; RECOVERY/PACKAGES/A&E TRACKED.
Mixed-stress-v4 PASS: 1,195,654 checked steps,642 concurrent maintenance cycles,
32 callers,1800s requested/1809.07s including final model+reopen. All12 operation
classes per caller; no worker or maintenance errors. Sampled RSS after5min
116440–136988KiB, sampled HWM143692KiB. assessment.json records bounded scope.
Latest native core remains manual-generation-closure-v1/libaxiom_core.a; no
production/config changes since qualification. Remote binary lacks these fixes.

API v1 FAILED AT LINK before test execution: missing C++ UBSan runtime symbols
__ubsan_vptr_type_cache and __ubsan_handle_dynamic_type_cache_miss_abort.
All compiled objects succeeded; v2 reuses sealed objects and explicitly links
matching Clang21 C++ runtime. No sanitizer checks disabled. Link and seed corpus
now PASS; generated programs active. V1 failure/logs and failed dependent
controllers preserved. No v1 local raw run/reset occurred.

ACTIVE sequence axiom-production-post-mixed-v2-20261107.service,
invocation e2922bf92d1841a78ff2be6e20c3ffbb,PID435811/ticks443407856,
started2026-11-07T03:54:36.805948Z. post-mixed-v2/status.json gates v4 identity
then api-model-input-v2,registry-power-loss-v1,production-registration-v2,
package-concurrency-link-v1,source-notices-v3,packaging-v6,
registry-directory-loss-v2,interrupted-upgrade-v2. Stops on first failure.
Current-format recovery precedes interrupted pinned-main compatibility; no raw
storage in these small correctness fixtures. All heavy work uses benchmark lock.

ACTIVE waiting benchmark axiom-ycsb-eval-static-concurrency-ae-v2-20261107.service,
invocation5b7c9cc04734499c9bd7dd5066633f9d,PID439567/ticks443410253,
started2026-11-07T03:55:00.781236Z. concurrency-ae-v2/sequence-status.json;
tracked-service.status is exact stop guard. Requires exact post-mixed-v2 PASS,
then unchanged Release profile,1B A/1B ops and1B E/30M ops, retained accepted
pressure-snapshot A/E controls. Full raw nvme2 physical discard between independent
lifecycles, same2TiB pool. No local benchmark/reset started yet. Old failed v1
identities/any previous stop request never apply to these replacement services.

Remote axiom-ycsb-eval-static-production-scale-v2-20261107.service unchanged
PID69928/ticks687895,invocation43783aac40c04bddb5c7427332e2441f;collector active.
Last12.047B operations at1.512M/s; still1B records. Expected3h stage end04:41:16Z,
then sameDB5B/conditional10B. Hard poweroff Nov8 23:35UTC unchanged.
NEXT review API result, advance/debug queued recovery and compatibility tests,
review packages and localA/E; monitor remote growth/resources. Parent remainsOPEN:
full40M modelmatrix(~15dayserialestimate),broaderphysical-loss/historical-layout
coverage and finalrelease decisions remain. No commits,pushes,subagents or tuning.

2026-11-07T03:30:42.326673+00:00: MANUAL GENERATION FIX QUALIFIED; V4 MIXED RUN AND FOLLOW-UP CONTROLLERS ACTIVE.
manual-generation-closure-v1/qualification-status.json PASS: four directed
empty/absent active-buffer cases with WAL on/off, forced writer-lock independence,
full publication suite, ingestion closure, manual compaction, and separate
manual-wal-status.json PASS. Prior-core negative and v3 failed database preserved.
Latest native core manual-generation-closure-v1/libaxiom_core.a contains snapshot
rotation, GC progress and manual generation closure. No configuration changes.

ACTIVE local correctness: axiom-mixed-correctness-32-v4-20261107.service,
invocation 8c68f1ae9bf94a228751d6d66ba217c7, controller3985999/ticks443165445,
worker3986000/ticks443165484, start2026-11-07T03:14:13.051486Z. Same32callers,
seed29,1800s,16keys/caller,12000maxvalue,8MiBfixture. Status mixed-stress-v4/
long-status.json; resources.jsonl sampler. Expected end03:44:13 plus verification.
Last601040 checked steps/322maintenancecycles at912s, still progressing.
V3 stop request belongs only to FAILED v3; no stop request applies to v4.

ACTIVE post sequence: axiom-production-post-mixed-v1-20261107.service,
invocation7f79ce6518e44a0d9a95b1cc01d49d25, PID4115573/ticks443202096,
start03:20:19.217300Z. post-mixed-v1/status.json WAITING_FOR_MIXED, exact v4
identity required. On PASS runs: API/model ASan/UBSan inputs; 18 pool registry
create/drop-intent page-loss cases; native/fuzzer registration; server relink;
new source notices; packaging-v6/version0.1.0+local20261107.4 qualification.
Each failure stops sequence, no retry. Package source snapshot includes latest
qualified core sources. The API/registry targets remain UNQUALIFIED until run.

ACTIVE additional Directory registry controller:
axiom-registry-directory-loss-v1-20261107.service,
invocation05a47ebd2fbd4845b4b6932b8489979c, PID112078/ticks443255875,
registry-directory-loss-v1/after-post.py waits for exact post sequence success,
then compiles/runs8temporary-loss/truncation and pre/post-rename recovery cases.
Both source wrappers are test-only. No claim of general namespace/flush/io_uring
power-loss coverage. No representative benchmark configuration or raw changes.

Remote v2 unchanged RUNNING a-1b: PID69928/ticks687895, existing exact unit and
boot identity. Last9.810B reads/updates at1.521Mops/s, one-billion-record DB.
Expected1B stage end04:41:16; then same-database5B/conditional10B growth.
Collector and2026-11-08T23:35UTC hard poweroff retained. Remote binary lacks the
three new local concurrency fixes: its performance does not qualify them.
Parent production OPEN. Large40M model matrix (~15dayserial estimate), broader
power-loss/upgrade/performance gates and release decisions remain. No commits,
pushes, subagents, config drift or local raw resets.

2026-11-07T03:11:21.523715+00:00: MIXED30MIN FAILED_STALLED; MANUAL GENERATION CLOSURE FIX BUILDING.
Local correctness v3 stalled at195765 modelsteps/104maintenancecycles, unchanged
for>10minutes. Exact unit axiom-mixed-correctness-32-20261107.service stopped after
PID3856040/ticks443031395, worker3856041/ticks443031433 and invocation
ec6b08e2879e4d9aaa8d818d97c9e29b verification. Evidence/DB preserved under
mixed-stress-v3; long-status=FAILED_STALLED, failed-stop-request.json records
request UTC. This was a small correctness fixture, not a representative benchmark.
Stacks+live state: oldestL0gen15990 onlyslot0/span1; newer15991..15993 full,
flusher15994 waitsallocation, closed_before15991 butsealed_l0_before0; no manual
scheduler pause (manual_compaction_active=false). ForceFlush closing empty/absent
active skipped trailing positions without publishing/normalizing sealed cohort.
Directed previous-core negative reproduces exact missingclosure failure at
manual-generation-closure-v1/negative.log. Fix publishes seal underactiveownership,
uses existing hazard+queue census forclosure independent of blocked writer,
normalizes before waitingfor successorallocation. No config/budget/TRLMap change.
ACTIVE build manual-generation-closure-v1/build-fix.py: directedempty/absent×
WALon/off+reopen, thenfullownedpublication suite. Next qualifyMixedv4shortDir/pool,
thenactual30min32caller. Never call v3 accepted. API model remainsunqualified;
update its source+long gate tofinalfix beforeexecution. Packagesv5 omitconcurrencyfixes.
Remotev2 remainsRUNNINGa-1b, exactPID69928/start687895/unit unchanged. Last8.127B
read/updateops5358s,1.517Mops/s,RSS2570256KiB. Same1BDB, later5B/conditional10B;
no stop/reset applies. Collector+Nov8 23:35UTC hardpoweroff unchanged.
ParentproductionOPEN; full40Mmodelmatrix notlaunched (~15dayserialestimate).

2026-11-07T02:57:34.831662+00:00: BOTH MIXED BLOCKERS FIXED; ACTUAL30MIN RUN ACTIVE.
Native GC independence and full publication suite PASS at tombstone-gc-progress-v1/
fix-status.json. Prior-core directed GC negative preserved. mixed-stress-v3 short
Directory PASS10,866steps/5maintenancecycles/25.510s and pool PASS15,395steps/
8cycles/21.448s including reopen. Same32callers15s, existing fixture unchanged.
TSan refreshed all6 changed core TUs on qualified full-instrumented base. New
snapshot-rotation and GC-progress tests PASS without suppressions. Full-suite
exit66 lock-order warning in UNCHANGED IndependentSnapshotReaders seed setup;
reproduced on prior namespace core. Outer batch_write_mutex_ shared/exclusive
ownership excludes the reported opposite inner orders. Evidence in tsan/status,
focused-status,lock-order-assessment and prior-independent-readers.log.
Do not call full TSan suite PASS; no production workaround/suppression applied.

ACTIVE local user unit axiom-mixed-correctness-32-20261107.service,
invocation ec6b08e2879e4d9aaa8d818d97c9e29b, start2026-11-07T02:51:52Z.
MainPID3856040/ticks443031395, workerPID3856041/ticks443031433.
Controller mixed-stress-v3/run.py long; long-status.json; seed29,1800s,32callers,
16keys/caller,12000maxvalue,Directory,existing8MiB fixture. Internal deadline+120s
watchdog, unit RuntimeMax1930s. Holds benchmark lock. Expected end~03:21:52Z plus
verification. Preserve first failure; no automatic retry. Latest162,565steps/
236s,87concurrent maintenance cycles; NOT final PASS.
Native5new CTest registrations and parent Clang parser targets registered PASS
at mixed-registration-v1/status.json. Initial runner lacked clang in PATH;
retained failure, used existing pinned clang++21. No install or repeated tests.

NEXT light preparation of API byte-program/model target while long test holds
lock. New tests/fuzz/api_model.cpp + parent CMake target,16seed programs; frozen
at api-model-input-v1/source, NOT compiled/tested. Fixed16byte instructions map
operations/fields, existing16key/2snapshot/12000byte fixture with WAL/Directory;
retains input+replay trace+database on failure and removes only own successful
fixture. After long PASS qualify API target, refresh packages with new core and
complete remaining relevant production coverage/resource/performance gates.
Remote v2 unchanged A1B unit/PID69928, collector active; last6.744Bops/4448s,
1.516Mops/s. Same3h1B->5Bnormalgrowth->conditional10B,hardoffNov8 23:35Z.
No stop/reset request. Parent OPEN; no commits/pushes/subagents. Full40M model
matrix remains unlaunched/resource decision pending. Latestpackagesv5 do not
contain the two new concurrency fixes; refresh only after qualification.

2026-11-07T02:47:13.144373+00:00: SECOND MIXED-TEST BLOCKER CONFIRMED; GC PROGRESS FIX BUILDING.
Snapshot fix directed/fullpublication PASS; mixed-stress-v2 then reached2154ops,
manualmaintenance0 and stalled. Original qualification timeout135s preserved.
Captures stall-stacks-root.log: manualCompactRange->TombstoneGcBefore waits
active_set_mutex; range-delete holds it inTakePreparedMemtableSet awaiting
preparer memory; flush needs fullL0 drained; background merges paused bymanual.
Firstunprivilegedattachdenied; sudo read-only stackcapture succeeded. Follow-up
owner-field capture lost racewithwatchdog, not useful evidence; no extra rerun.
New --tombstone-gc-progress-only forced ownership test FAILS on snapshot-onlycore
exactly "tombstone collection waited for writer admission ownership".
Candidate src/database.cpp uses existing hazard/refcount pin foractiveGCcensus,
retainsqueue/metadata order and oldsequencebound. Vectorappend precedesAddReader,
RAIIclearhazard protectsallocationfailure. No tuning/memorybounds/TRLMchange.
ACTIVE exec57990 tombstone-gc-progress-v1/build-fix.py; onlydatabase.cpp.o replaced,
then directedGC andfullownedpublication suite. NEXT ifPASS linkmixed-stress-v3,
shortDirectory+pool qualification, then30min32caller workload; failures mustbe
resolvedbeforelongrun/packages. Currentpackagesv5 lackthese2newconcurrencyfixes.
Remotev2 unchangedactive3hA1B; last5,814,903,699ops/3848s,1,511,149.5ops/s,
RSS2,472,636KiB,noerror. BinaryremainsoldWALqualified; nonewfixdeployedmidrun.
Collector/hardpoweroff2026-11-08T23:35Z retained; no stop/reset applies.
ParentproductionOPEN; large40Mmodelmatrixnotlaunched/resourceissuepending.

2026-11-07T02:40:02.720834+00:00: MIXED TEST EXPOSED SNAPSHOT ROTATION BUG; DIRECTED FIX PASS.
Original mixed-stress-v1/short-directory exitedSIGABRT1.917s. GDB reproduced
snapshot4151 in table[4150,4163], protected floor4164. Original failure/database
and snapshot-capture.log retained. Earlier point reservation can finish in an
unprotected successor after non-fencing snapshot's pre-drain owner check.
New deterministic test uses existing cut hook, realForceFlush, delayed test-peer
point reservation/installation; prior engine fails exactly "snapshot kept a cut
whose successor has no protected history". Negative executable/log preserved.
Fix src/database.cpp rechecks active owner AFTER earlier-writer drain; changed
owner releases tentative cut/pin then uses existing fresh fenced initialization.
No writer hot-path, engine settings, memory layout or TRLMap change.
snapshot-rotation-v1/fix-status.json PASS directed0.115s +existing full owned
publication/snapshot suite1.467s. Onlydatabase.cpp.o replaced in latestcore.
New docs decision and CTestsnapshot_rotation; newstressdriver test-only.
ACTIVE exec26656, mixed-stress-v2/run.py qualification:32callers15sDirectory then
pool; after PASS start30minDirectory with exactsame fixture/qualifiedcore.
Do not launch long run or package this fix until its qualifications pass.
Earlier GDB attempt timedout in a different paused-progress schedule; preserved,
not called PASS. Mixed test still NOT accepted; productionparent remainsOPEN.
Remotev2 remainsRUNNINGa-1b, unchangedunit/PID69928/start687895; no stop/reset.
Last5,223,141,819ops/3418s,1,528,128ops/s,RSS2,761,372KiB. v2collector active,
3h1B then5B/conditional10B, hardpoweroff2026-11-08T23:35Z. No commits/subagents.

2026-11-07T02:32:27.571169+00:00: PACKAGES AND COMPLETE METADATA INPUT TARGETS PASS; MIXED TEST BUILDING.
- metadata-input-v1/status.json PASS100k range-sidecar and100k complete runmeta
  inputs. Parser/codec/heap objects instrumented; remaining engine dependencies
  native. No broader instrumentation claim.
- package-metadata-link-v1/status.json PASS full runtime log reload/certificate
  replacement/restart integration against qualified metadata-count/WAL/logger core.
- packaging-v5/status.json PASS, version0.1.0+local20261107.3; same relocated
  loader/shell/reload/restart checks. Daemon7,335,088bytes. NativeCPU local unsigned
  artifacts, no deployment/publication. source-notices-v2 records21 components,
  Axiom/Rinne missing license declarations remain explicit.
  TarSHA42230f3711c88d2ab320a8ce0f8d432c91cdc002bc0e74fb0f0f32d925c001fd
  debSHA202c0d4d4d189a287c8734200c664e954dbedd516eb3c7eb5a09d087c0437c5d
- model-scale-v1/status.json PASS seed10001,2000requested+2final checked steps,
  66.388077sec. Full40million-step serial matrix projects15.3676days from this
  one sample; estimate only. Matrix NOT LAUNCHED, gate remains open. User told.
- ACTIVE mixed-stress-v1/build.py (exec78277): test-only32-caller mixed driver,
  disjoint independent models, cross-thread monotonic version reads, snapshots,
  iterators, batches, two transaction modes, concurrent flush/compaction, reopen.
  Same existing small fixture; no raw access/representative settings changes.
  Next qualify short Directory+pool cases, then tracked30min32-caller check;
  finish CMake registration. This does not replace conflict-model coverage.

Remote v2 same unit/PID69928/start687895/inv43783aac40c04bddb5c7427332e2441f,
worker71033, a-1b: 4662345265ops/3058.000196s,
1524638.6ops/s, no reported error. 3hA1B then normal inserts
through5B, conditional10B within same2TiB. Collector remains MONITORING;
hardpoweroff2026-11-08T23:35Z unchanged. No stop/reset request applies.
Parent production objective OPEN; no commit/push/subagent. Continue remaining
bounded coverage, resource assessment and release gaps without repeating accepted
benchmark/sanitizer suites. Legacy-upgrade interruption remains lower priority.

2026-11-07T02:17Z: CURRENT FILE-READER HARDENING CONTINUES; REMOTE A1B ACTIVE.
Delivered since prior checkpoint:
- certificate-restart-v1/assessment.json accepted: packaged daemon planned restart
  replaced server certificate/key and client CA; same named principal retains
  data/namespaces/session/transaction/retry receipts; removed issuer rejected.
  This is the documented restart workflow, NOT online certificate rotation.
- registry-input-v1/registration/status.json PASS five changed CTest registrations.
- options-input-v1/status.json PASS100k complete OPTIONS envelope/payload/pointer
  inputs, focused ASan/UBSan; short/EINTR equivalence, all failed output fields
  preserved, runtime clock/policy preserved, registry TTL authoritative, writer
  roundtrip. No production OPTIONS change. Seed corpus and docs added.
- source-notices-v1 collected21 components/source-file manifests/runtime notices.
  Missing top-level license declarations for Axiom/Rinne are recorded, never
  inferred. New server/packaging/collect_notices.py; optional --source-notices
  validates executable/runtime/tree hashes. packaging-v4/status.json PASS,
  executable/runtime/protocol identical to v3; metadata payload only changed.
  TarSHA cc138a1e7399d49db27b2ec34c60897863afbb5ead642bccf6044bc0ccc04ea4;
  debSHA d2beff34814c29b22b6465cabbbd2b61f6d319092a8c71480b4939a11033c40f.
  These packages precede the metadata fix below and need refresh after acceptance.

Confirmed NEW-TO-INVESTIGATION preexisting recovery bug: checksummed tiny .rmeta
could advertise format-valid huge counts before vector allocation. Directed
new-wrapper negative proof intercepted32GiB SST-id,160GiB chunk,96GiB separator,
48MiB range allocations before actual allocation; old output remained unchanged.
Evidence runmeta-input-bounds-v1/{decision.json,negative-2.log,negative-fixture}.
Fix src/bucket_metadata.cpp checks conservative encoded minima against actual
remaining file bytes before reservations. No allocator/settings/TRLMAP change.
New tests/test_runmeta_input_bounds.cpp + CMake; expanded file-input model count
cases. runmeta-input-bounds-v1/status.json PASS: directed case,7 metadata/range/
physical-extent fixtures, Directory+pool200-case complete-file inputs. First
runner only lacked old test objects; compile-from-frozen-source continuation
passed. Qualified archive at same root/libaxiom_core.a; incorporates WAL+logging.

ACTIVE local exec55144, metadata-input-v1/run.py:100k range-sidecar +100k complete
runmeta generated inputs. Parser/codec/heap objects instrumented; unchanged
qualified native engine filesystem dependencies not instrumented. Live sources
new tests/fuzz/{range_tombstone,runmeta}.cpp and CMake wiring; not yet accepted.
NEXT: reap55144, fix demonstrated failures if any; finalize docs/registration;
relink daemon/package against metadata-fixed core only after acceptance. Continue
production parent: broader model/stress and remaining crash coverage, resource
qualification. Do not claim full plan complete from these bounded checks.

Remote remains same v2 unit/PID69928, worker71033, same1B database and config;
3hA1B then5B growth and conditional10B within existing2TiB. Collector v2 and hard
poweroff2026-11-08T23:35Z unchanged. No stop request or raw reset applies.
Latest observed2,431,281,491operations/1598s at1,521,453/s with no reported errors.
No full24h PASS yet. No commits/pushes/subagents or new permission request.

2026-11-07T01:57Z: RUNTIME LOG RELOAD AND UPDATED LOCAL PACKAGES VERIFIED.
logging-reload-v1/status.json PASS: server logging/config, pure-C callbacks,
core logger and real-daemon integration. Focused TSan logging reload PASS with
no suppressions. First C-test link attempt put C API object in the wrong archive;
original failure retained; corrected separate libaxiom_c.a passed. No engine
failure was hidden. Reconfigure validates before atomic updates, retains sink,
and accepts only level/slow threshold; SIGHUP rejects every other config change.
Current log/CAPI source docs updated. No remote benchmark configuration change.
packaging-v3/status.json PASS: WAL reader + logging core, identical extracted
native-CPU tar/deb, relocated loader, installed shell lifecycle and runtime reload.
Daemon7,335,088bytes. TarSHA763749dbd52cd23e681e4ced8e94d50ea3a0c12c161b42478ed596117c40f7d6;
debSHAa9841004c25315f3867d3bd827222291bb762d89fd0666e81bddc7a6e3fe2c4f.
Local unsigned packages; no install/deploy/publish/commit.
Current registry input target PASS100k Clang ASan/UBSan inputs at registry-input-v1/
status.json. Actual full reader; current-format checksum repair reaches semantic
validation; full/short+EINTR reads agree, rejected input preserves old state,
accepted registry roundtrips through actual writer/reopen. No production code
change; current CMake registration/doc updates in progress.
Remote v2 A1B remains active, same unit/PID69928 and collector as preceding entry;
latest captured1,132,881,353ops/758s at1,494,566/s, no reported error. Same3h1B->5B
normal insert growth->conditional10B plan and hardpoweroff2026-11-08T23:35Z.
Parent production objective OPEN. Next finish registration/docs, then remaining
server certificate lifecycle/release work and bounded coverage as needed. Avoid
repeating accepted benchmarks/broad sanitizers. Remote test result still pending.

2026-11-07T01:49Z: CURRENT RECOVERY FIX QUALIFIED; SERVER LOG RELOAD IN PROGRESS.
WAL buffered reader PASS: directed 20,003 -> 31 reads on 1,977,051 bytes;
native WAL tail/coverage/replay, Directory+pool crash model, 100k differential
buffered/unbuffered ASan+UBSan parser inputs. Evidence root/wal-read-buffer-v1/
qualification.json. Test-link setup failures retained, final qualification PASS.
Same remote 1B DB handoff improved from 501.814s to 16.938s (retained WAL differed:
299,352,064 vs 233,885,696 bytes; not an exact matched speedup comparison).
Scale-v1 unit PID63219 was guarded-stopped at request2026-11-07T01:40:40Z;
stop-for-scale.json says STOPPED_FOR_RECOVERY_READER_FIX. Evidence archive SHA
89ef3f4bf03e2af7d0aa31eada2d279bfbe7fd96281dd9850d528f41116b9a82 verified locally.
No device reset: same loaded lifecycle preserved.

ACTIVE remote: /home/ubuntu/axiom-production-scale-v2-20261107,
unit axiom-ycsb-eval-static-production-scale-v2-20261107.service,
PID69928/start687895/invocation43783aac40c04bddb5c7427332e2441f,
launched2026-11-07T01:40:52.126006Z, worker71033 (a-1b).
Binary SHA2d6992a66d4f1b24f32c9116e48fca11f02a1256cfcebfbb08684a9aae3ca89b.
Bundle SHA0f8a5117fb9e25c060c20957a7e5f69005c5bb492125d4dfd38ee0c0253ab21d.
3h A1B in progress, then normal INSERT growth to5B, conditional10B capacity
check inside unchanged2TiB pool, remaining24h wall campaign, final bounded
reopen and full raw reset. Configuration unchanged. No stale stop applies.
Local collector axiom-production-scale-v2-collector-20261107.service ACTIVE,
invocationd5455c8033134f5eac750e1661d5e971; older collectors deliberately stopped.
Hard remote poweroff remains2026-11-08T23:35Z; normal verified-copy shutdown
is earlier. This is an active test, not a completed24h PASS.

Local next: finish/test runtime logging SIGHUP reload (only level/slow threshold,
all other settings rejected and existing sink retained). Files logger.h/c.h,
logger.cpp/c_api.cpp, server config/logging/daemon and directed tests edited.
Then refresh packages with qualified WAL+logging core and continue remaining
production work. Existing packaging-v2 is stale for these new changes.
Legacy-format interruption checks remain lower priority per user steering.
Parent production objective remains OPEN. No commits/pushes/subagents.

2026-11-07T01:37:44.562491+00:00: USER STEERING AND ACTIVE RECOVERY FIX.
User changed remote campaign to a few hours at1B then grow sameDB to5B,
possibly10B; machine budgetstill1-2days. Also approved continuing local current-
format recovery, then remaining production work. Legacy format upgrade crash
checks are explicitly lower priority; do NOT resume that proposed task first.

Original24h A fullyloaded1B then ran~349s/~539Mops at~1.548M/s before authorized
schedule handoff. Old exactunitPID49341/start552825/invocationa743062c1cfc47abaee4dcfbdb83a548
stopped via bench/stop_tracked_ycsb_run.sh atrequest2026-11-07T01:28:53Z.
RawDB preserved as SAME lifecycle. Originalpartialrun/archive SHA checked local
remote-production-v1/production-evidence.tar.gz; stop-for-scale.json overrides
controller's expected SIGTERM FAILED state. Do not call partialrun24hPASS.

ACTIVE remote replacement: /home/ubuntu/axiom-production-scale-20261107,
user unitaxiom-ycsb-eval-static-production-scale-20261107.service,
PID63219/start618044/invocation649c9a745e324fb7a7ff24efce9b32f1,
started2026-11-07T01:29:13Z. Worker63236 startedhandoff-verify01:29:14Z.
Same original1B namespace/rawNVMe2 remote serialAWS852839EEBB55A42C8.
Stageplan:10kreadhandoffcheck,3hA1B,4BnormalINSERTs->5B,then capacitydecision;
10B requires room for projectedallocateddata+fullcompactionoutput+observedoverhead
withinexisting2TiB; ifnot,continueA5Bforrest24hcampaign. Final10kreadreopen,
postrunfullphysicalreset. No engine/configchanges forscale.
Existing timedphase driver gained explicit phase.resume=true opt-in; defaultfresh
pathunchanged, no reinsertion. Directedguards/64bitfrontier andnative1000+4000
insert/reopen/all5000readfixturePASS. Binary81db9315bfc355758a017a783363dea30ffa69f75d8082c7bc567fd0d02ec233.
Local newcollectoraxiom-production-scale-collector-20261107.service active,
invocation0f830bf6b28f49ca915668b32210fa13; oldcollector stopped deliberately.
Both root-level hardpowerofftimer2026-11-08T23:35Z andnormalcopied-evidence-poweroff
remainactive. Oldstoprequest neverappliestonewunit.

CONCRETEBLOCKER: handoffreopen spendsminutes beforeforegroundwork onretainedWAL
validation/replay. Catalogshows2WALfiles total299352064bytes. Readonly GDBstack
in remote-production-v1/scale-v1/reopen-stack.txt identifies thread63241:
WalFlushCoverage::ValidateRetainedLogs -> wal_frame::Read -> File::ReadAt
32-byteheaders/recordpayload -> storage::pread -> rawpool4KiBbounce ExactIO.
9.56GBphysicalreads/2.28Msyscalls observed for~299MBWAL, laterRSS~1.7GiB.
This is not completed workload time. Debugger copiedwithprivate libraries;
no remotehostpackage upgrades orbenchmarkconfigchanges.

FIX IMPLEMENTED locally, building/qualifying before remotehandoff:
include/wal_frame.h,src/wal_frame.cpp: additive5argRead withboundedsequentialcache;
existing4argsymbol preserved; rounddownfromcallerreadallowance/filelength.
src/wal_flush_coverage.cpp andsrc/database_wal.cpp pass EXISTING configured
wal_max_bytes_threshold (65536representative). Checksums/callbacks/tailrepair
semantics unchanged; no TRLMap/hotwrite/defaultconfigchange.
Newtests/test_wal_read_buffer.cpp + CMake registration; tests/fuzz/wal_frame.cpp
buffered/unbuffered differentialoutcomes+callbackdigest,100kinputsplanned.
root/wal-read-buffer-v1/build-status.json PASS; nativearchive/ycsb ready.
DirectedtestPASS1,977,051bytes:20,003directreads->31bufferedreads; exactinput
once, identicalrecords, shortreads/EINTR andchecksumrejectionPASS.
Qualification exec11067 ACTIVE: native WALtail/coverage/replay + Directory/pool
SIGKILLmodel + focusedClang100kASanUBSan differentialparserinputs. Firstattempt
onlytestlinkfailed because oldtestobjectabsent; failure retained, testobjectsnow
compiledexplicitly; directedPASS reused, no repeated broadsuite.
NEXT: reap11067; fixanyactualfailure; qualify anddeploybufferedreader intoNEW
sealedreplacementbundle/unit, guardedstopexactcurrent63219 onlyifstillneeded,
preserveDB/evidence. Verify actualsame1BstartupI/O/recovery and3hloadstage start,
then continue current-format recovery/server/release productionparent (OPEN).

2026-11-07T01:18:48Z: USER AUTHORIZED IMMEDIATE PRODUCTION LOAD; replacement launched.
The previous sequential small reliability fixture was explicitly stopped by user
direction, NOT completed for 24 hours and NOT an unexplained test failure.
Old unit axiom-longterm-20261106-v1.service, PID6231/start98458/invocation
451bb30788e4456db0c8a6a9190ac36c: stop request2026-11-07T01:09:59Z, stopped
01:10:57Z. 28,747steps/155cycles,2successfulcrash-reopens,1saved-copy check.
Archive copied locally at root/remote-longterm-v1/small-run-evidence-v1.tar.gz,
SHA51907a94cb107a2ddc942b4bb5e769e3f4437284997bc4f346dac809e166b7b3.
The old stop request MUST NOT apply to the replacement.

New remote production lifecycle: 54.175.191.160,
/home/ubuntu/axiom-production-20261107; user systemd unit
axiom-ycsb-eval-static-production-24h-20261107.service; PID49341/start552825,
invocationa743062c1cfc47abaee4dcfbdb83a548; launch01:18:21Z; worker49588/start553529.
Raw /dev/nvme2n1 remote serialAWS852839EEBB55A42C8: full physical discard
3,750,000,000,000bytes and empty 2TiB format verified PASS before loading.
Logs/reports/builds on separate root EBS. Exact accepted A configuration/env,
1B records,16loadclients,96runclients,50/50reads/updates,zipfian,120Bvalues.
Existing unmodified phase driver phase.schedule=A:86400000, insert_budget0,
seed20260925 runs continuously 24h after fresh load; phase metrics differ from
legacy count-based benchmark, so no claim of exact throughput comparability.
No forced-crash schedule in this production workload. End checks: complete
24h/count/error validation, native read counters, single10kread clean reopen,
post-run full raw reset. First failure preserves raw DB, no automatic test retry.

Binary5cb4bcfcae931a520474de3ec10dd4818fa9c30ed91d84197cfbc0fe5d31b156:
accepted unchanged YCSB source freshly compiled at existing O3 settings against
namespace-v1 headers and qualified decoder-fix enginearchive
abe418f8a56b7ac9417edf363b87f48ad10a54148e3880505907198aec3fed38.
Matching qualified dependencies/Rinne, native CPU profile unchanged; bundled
exact tested liburing. Formatter original sealed inputs verified before relocation.
Local evidence/tooling/build/config receipts: root/remote-production-v1/.

Actual lifecycle mechanisms running: remote persistent user unit (linger enabled),
30hservice cap; local user unit axiom-production-collector-20261107.service,
PID3791525/invocation4487d8deca6b47d2b86c53d547b944ff, polls every60s and copies
live evidence every5min. On completion/failure it retrieves final archive,
verifies SHA and boot/bundle/service identity, records copy receipt and schedules
remote poweroff +1min. Remote fallback timer axiom-machine-budget-20261107.timer
powers off2026-11-08T23:35:00Z (<48h from original boot), no auto extension/retry.
Remote boot_id1c3834c2-4be0-438f-bee2-461000fa01fe.
At01:18:38Z load44.18M records /9s (~4.91M/s provisional), no error.
Next action: monitor 1B load completion/24h workload start; then assess complete
run evidence, resource trends and final verification when collector finishes.
Parent production objective remains OPEN; launch is not a 24-hour PASS.

2026-11-07T01:04:50.304339+00:00: USER RUNTIME CONSTRAINT: remote machine should run
for only about one or two days. Do not plan two sequential 24-hour campaigns plus
setup, or extend/retry automatically beyond that budget. User asks whether the
small reliability run leaves production-load testing outstanding: yes, its
sequential 16-key correctness driver is not sustained production-load evidence.
The plan requires one 24-hour mixed reliability run, not two mandatory 24-hour
runs. Recommended scheduling is to preserve this bounded small-run evidence and
prioritize a single representative long run within the total machine budget;
this recommendation has NOT stopped/replaced the existing run. No new stop
request, production-load launcher or instance-shutdown schedule exists yet.
At2026-11-07T01:03:24Z the active small run had elapsed1.013h,25587steps,
2verifiedcrash/reopens,1verifiedsavedcopy, stateRUNNING. Unit/MainPID/invocation
remain axiom-longterm-20261106-v1.service/6231/451bb30788e4456db0c8a6a9190ac36c.
Remote uptime4631.75s then (~1.29h). Production-load preparation must preserve
validated settings/rawNVMe2/full reset/artifacts elsewhere, bound data growth and
include load/verification time in the budget. Process completion alone does not
stop cloud-instance billing; never claim a shutdown is scheduled without one.

2026-11-07T00:39:05.671324+00:00: Current production-test delivery and package refresh PASS.

1. Concurrent combinations: root/concurrent-model-v1/assessment-v1.json accepted;
   8 cases, 128 rounds, 1,038 complete snapshot observations, replay and four
   registrations/wrapper passed. No production engine change. Exact scope above.
2. Complete-file inputs: root/file-input-model-v3/assessment-v1.json accepted;
   Directory/pool x seeds17/29, 200 iterations per format, WAL/rmeta/rdel/registry/
   OPTIONS. Actual readers report required corruption errors, preserve checked
   output state and inputs, enforce complete WAL prefixes and reject oversized
   checksummed lengths. v1 original pool fixture write failure retained; v2
   persisted each replacement before reuse and passed; v3 additionally checks
   exact metadata corruption error and passed. No pool-size/settings change.
   Executions59574 failure,98830 v2 PASS,15051 v3 PASS,60323 registration PASS reaped.
   Four concurrent + two file CTest registrations and pool wrapper PASS at
   file-input-model-v3/registration-v1/status.json.
3. Complete WAL generated-input target: root/parser-tests-v1/wal-v1/assessment-v1.json
   accepted,100000 inputs with coverage/ASan/UBSan, strict and tolerant-tail
   policies. Actual parser with test-only read-only memory file; real backend
   reader tests are separate above. Exec55345 reaped0. Remaining full-file
   coverage-guided targets, historical metadata versions and arbitrary API/history
   coverage remain OPEN; no full-production-complete claim.
4. Current local packages: root/packaging-v2/status.json PASS. Daemon relinked
   from unchanged qualified server objects against the previously qualified
   varint-fix archive (SHA abe418f8a56b7ac9417edf363b87f48ad10a54148e3880505907198aec3fed38).
   Exact input/link receipt root/package-varint-link-v1/status.json; original
   namespace build and packages unchanged. Exec41972 relink/21022 packaging reaped0.
   New 0.1.0+local20261107 tar/deb payloads identical after extraction; relocated
   loader and installed shell/daemon restart integration PASS. Daemon unchanged
   size7,322,800bytes. TarSHA0aae7bcf0cad53447dd34f1744b9ff11b7b6e385e18d291a79cd38b1699f455c;
   debSHA3d48cce20eb12ed989372659946c546bce6ccb3d818b35a7dee74a4131f111c7.
   Native CPU/Ubuntu runtime profile preserved; unsigned/unpublished local builds.

Remote long-run still RUNNING: 15394 operations,
83 cycles, 1 verified crash/reopens,
0 saved-copy checks as of 2026-11-07T00:38:47.891099+00:00.
Host54.175.191.160, unitaxiom-longterm-20261106-v1.service, MainPID6231/ticks98458,
invocation451bb30788e4456db0c8a6a9190ac36c; current worker25250.
Expectedfinish2026-11-08T00:02:39Z. First scheduled recovery passed. No stop request.
The service continues independently of SSH; it stops and preserves first failure.

Parent production plan remains OPEN. The requested bounded concurrency extension
and subsequent file-input/package tasks are delivered. Remaining acceptance:
finish remote24h and assess resource trends; complete broader parser/model/power-
loss/upgrade coverage as recorded, plus server settings/certificate lifecycle and
wider release work. Preserve existing benchmark evidence and profiles; no blanket
A/E or sanitizer rerun. No commit, push, host install, raw-device change or subagent.
Docs updated in model-testing.md and tests/fuzz/README.md. Source checks and
whitespace checks passed. Next execution must retain the active remote identity
and continue the outstanding production work without reopening completed tests.

2026-11-07T00:27:40.976687+00:00: Bounded concurrent transaction combinations delivered and accepted.
Evidence root/concurrent-model-v1/assessment-v1.json: 8 Release cases, 128 rounds,
1,038 complete snapshot observations, seeded program replay, four CTest
registrations and pool wrapper PASS. Build/test exec37105 and registration72495
reaped0. Live tests/test_model_concurrent.cpp, run_concurrent_model.py and CMake
entries reuse unchanged shared model fixture and qualified parser-fix archive.
No production engine/settings/performance changes. Tests combine competing and
independent commits, reads retained after savepoint rollback, pessimistic versus
optimistic validation, cross-family mutations, snapshots, ordinary range/batch
writes, flush/compaction and clean reopen. Full arbitrary-history/stress coverage
is not claimed; existing transaction benchmarks and focused tests remain valid.

User explicitly says continue delivering, no audit loop. NEXT already started:
complete-file input correctness tests for WAL recovery, run metadata/range
sidecars, registry and OPTIONS. Reuse existing focused corruption cases; extend
with seeded malformed/truncated files and verify outputs/input immutability.
No new engine fix hypothesized. Remote 24h test remains active under unit
axiom-longterm-20261106-v1.service on54.175.191.160, MainPID6231/ticks98458,
invocation451bb30788e4456db0c8a6a9190ac36c, expectedfinish2026-11-08T00:02:39Z.
Last observed7809ops/42cycles without failure at00:20:47Z. ParentproductionOPEN.

2026-11-07T00:03:31.073487+00:00: THE REMOTE 24-HOUR DATABASE RELIABILITY TEST IS RUNNING.
Host ubuntu@54.175.191.160; unit axiom-longterm-20261106-v1.service;
MainPID 6231, controller start ticks 98458,
invocation 451bb30788e4456db0c8a6a9190ac36c; worker PID 6234.
Service started Sat 2026-11-07 00:02:37 UTC.
Workload began 2026-11-07T00:02:39.099874+00:00; expected finish about 2026-11-08T00:02:39.099874+00:00,
plus the final operation/verification/close. No stop request exists.

Remote root /home/ubuntu/axiom-longterm-20261106:
- bundle/ contains the sealed worker/controller and tested liburing runtime.
- long-run-v1/status.json and events.jsonl track progress; worker-NNNN.log retains
  each generation's engine output. controller-long-v1.log has concise progress.
- launch-long-v1.json records exact argv/environment, unit and process identity.
- Restart=no: a failure is retained and stops execution; SSH disconnect is safe.

The fresh short-check-v2 passed 1,312 operations in seven cycles, two actual
SIGKILL/reopens, one saved-copy verify/open, and final model/close checks.
Original incomplete 45-second check remains FAILED and preserved. SSH exec30831
was reaped exit0; long-service launch exited0. First long-run cycle has completed
without mismatch; first-progress.json retains that observed running status.
The 24-hour result and resource trends are NOT yet accepted.

Scheduling: duration86400, crash1800, saved-copy3600, command timeout180,
seed103, ops200, keys16, snapshots2, values12000, cycle period1. This remains the
established small correctness fixture (256 MiB file-backed pool), not a 1B/raw
performance test. Database/allocator/worker/routing/memory/compaction settings
are unchanged. Remote raw NVMe devices remain untouched. This host is free for
remaining development; no local benchmark or sanitizer campaign is running.

Local evidence root /mnt/nvme1/axiom-production-continuation-20261104:
remote-longterm-v1/assessment-v1.json accepts only the short remote check and
records the active service; launch-long-v1.json and both short-check logs/status
are preserved locally. parser-tests-v1/assessment-v1.json accepts the bounded
parser fix/checks; registration-v1/status.json accepts current CMake generation.
Usage/scope docs updated: docs/production/model-testing.md and tests/fuzz/README.md.

Parent production plan remains OPEN. Next actions: inspect the exact active
remote unit/status as needed, preserve its final result and review RSS/file/space
trends after completion; a failed result requires investigation with original
artifacts retained, never automatic rerun. Independent development can continue
with remaining file-parser coverage and service/release work. Reuse accepted
A/E evidence and avoid blanket rebuild/sanitizer campaigns. No commits/subagents.

2026-11-07T00:01:34.079869+00:00: Remote reliability setup is active on ubuntu@54.175.191.160,
root /home/ubuntu/axiom-longterm-20261106. The supplied private-key file was found
at /home/ubuntu/axiom-longterm-keypair.pem and is mode 0600; no key contents are
recorded. CPU model/count/flags and main runtime libraries match; the existing
qualified liburing is bundled because the remote installed version differs.
Bundle manifest and loader checks passed. No remote raw device was formatted or
used. This is the existing small pool-file correctness fixture, not a 1B run.

Local artifact root /mnt/nvme1/axiom-production-continuation-20261104:
- parser-tests-v1/assessment-v1.json accepts four 100,000-input parser checks and
  the uint32 varint overflow correction, with seven native checks. The one-byte
  path's machine code is identical. No new A/E performance claim. Complete file
  parser coverage remains open.
- parser-tests-v1/registration-v1/status.json PASS: current CMake generates the
  long-test and upgrade executables and registers varint_bounds; random-input
  targets remain OFF by default. Configure only, no broad test/build rerun.
- remote-longterm-v1/short-check-v1 FAILED its required-event check: the 45-second
  schedule ended after two cycles and one successful crash/reopen, before a
  saved-copy check. Original status/logs retained; no data mismatch observed.
- Fresh remote short-check-v2 is running via local SSH exec30831: duration180,
  crash60, checkpoint90, timeout180; unchanged fixture/binary, seed103, ops200,
  keys16, snapshots2, value12000, cycle period1. First crash/reopen and saved-copy
  verification passed; awaiting final close/status.

Next execute prepared remote launch-long-v1.py ONLY after short-check-v2 passes.
It verifies bundle hashes then starts axiom-longterm-20261106-v1.service for
86400 seconds, restart checks every1800 and saved copies every3600, output
long-run-v1, exact fixture unchanged. No long service has launched yet. It runs
independently of SSH and stops on first failure; no automatic retry. Capture
unit/MainPID/start ticks/invocation/start and expected completion in next entry.
Parent production plan remains OPEN; no benchmark stop request, no commits or
subagents. Main-machine raw NVMe2 remains untouched. Plain-language progress
updates continue; this is ordinary database reliability work.

2026-11-06T23:42:25.755182+00:00: USER STEERING: use plain language; stop unexplained jargon. User proposes separate SSH machine for24h reliability test so thishostremainsavailableforotherdevelopment. AGREED: no24h testhere; no remotemachinecreated/connected orhostdetailsprovided. Continueotherproductionworklocally. Longtestplacementmustpreservethisdirectionthroughhandoffs.

Long-running testworker/controller prepared and shortlifecyclechecksPASS atroot/model-soak-v1/assessment-short-v1.json. Live tests/test_model_soak.cpp,run_model_soak.py;frozenbuild-v2testbinary+controller. Directory45.53s/2428ops andpool47.43s/2986ops,each2SIGKILL/reopens+2checkpointverify/opens,allmodelchecksPASS. Build5786/70678 andruns70270/36053reaped0. Shortresultsnot24hqualificationorproofRSSflat. Noactivejob, no benchmark/stoprequest;rawNVMe2unchanged. Needfinishdocs/configurechecknewsoaktarget/legacyupgrade target later; enginearchiveunchanged. NEXT independentwork: parser malformed-input testing (productionplan6.6), tools/compiler absent; UbuntuClang21package metadata saved root/parser-tests-v1/toolchain/packages.json, no downloads/install yet. Need isolatedextractionoffNVMe2, focusedparser-onlyinstrumentation; donotrunexcludedexacttargets database_nowal_rotation,fuzzer,zstreamtest. Initial fourcandidateparserareas: varint32/64, recordtags/pageheaders, WriteBatch; no fileswritten yet. NoCybersecurityframing—ordinaryDBcorrectness.

2026-11-06T23:31:11.596933+00:00: Pinned-main legacy upgrade PASS/accepted at root/upgrade-main-v1/assessment-v1.json. Exact 2acfe68e0e8397decf969c46c7cfc0e9e1d6255b built Release O3, jemallocOFF; old/current probe fixture settings matched before DBcreation. Each Directory/pool-file fixture has1Moriginalkeys andrecordedper-keychecksumlist;oldverifyPASS,currentall-originalverify+updates/additions+CompactRange+allv2record/pageformatinventory+1,001,000keyreopenPASS. Preservedgoldenfiles/checksumsSHA256unchanged. Oldbuildexec61806reaped0;probe-v1linkfaileddueinheritedCLItestobjects,probe-v2reusedcompiledoldprobeandcorrectstorage-targetlink;28563reaped0. qualification-v1runnerJSONlogparsefailedpreDB,correctedqual-v2allPASSexec18952reaped0. Nativecurrentarchiveunchanged. Live tests/legacy_upgrade_probe.cpp,run_legacy_upgrade.py;CMakelegacy_upgrade_current added. Scopeonlylegacy nativekeyspace,cleanclosedmultitierfixture;notpublicCFmigrationorinterruptedmerge/openL0crashfixture. Next executable task: mixedsoakworker/controller withboundedcycledgeneration,periodicSYNC+SIGKILL/reopen, hourlycheckpointverify+open,andRSS/file/space telemetry; qualifyshortschedulebefore24htrackedrun. FullproductionparentOPEN. Noactivejob/stoprequest;NVMe2untouched.

2026-11-06T23:22:00.361113+00:00: Bounded WAL page-loss model accepted at root/model-random-v1/power-loss-v1/assessment-v1.json. 18 Directory/pool-file batch/transaction cases (drop/subset/tear; pool dirty-sync boundaries1/2) allPASS;3 independent overlay contract modes retaincompletedsyncacrossdescriptoralias/partialpagewrites;25 model/crash/powerloss CTestregistrations and2newwrappersPASS. Executions99189build,74285qualification,81645overlaycontract,83613registration allreaped0. Test-only linker wrappers in tests/support/power_loss_overlay.*; no productioncode/configchanges. Documentation docs/production/model-testing.md states exactboundedcoverage,unsupportednamespace/flush/io_uring-write/full-devicecoverageandremaininglarge-seed/fuzz/upgrade/soakgates. Minimizernonreproductionstate corrected,syntaxchecked;notqualifiedagainstobservedenginefailure. ParentOPEN. NEXT productionqualification: pinned-main upgrade fixtures and parser-fuzz/mixedsoak support; reuseexistingchecksumcompatibilityevidencewhereapplicable,donotclaim itcoversmain2acfe68 or24hsoak. Noactivejob/stoprequest, no rawchanges.

2026-11-06T23:15:12.591390+00:00: Process-crash model bounded qualification PASS/accepted at root/model-random-v1/crash-v1/assessment-v1.json. Six SIGKILL cases (Directory/pool-file; acknowledgement counts 1/7/31), exact mixed trace replay, CTest six registrations and crash wrapper all PASS. Build exec75115, qualification93238, registration45559 reaped0. Shared tests/support/model_fixture.h retains prior model behavior, extends existing-open constructor; test_crash_model.cpp checks legal atomic prefix >=last acknowledged synchronous write and <=last submitted operation. Parent drains acknowledgement pipe after SIGKILL, verifies actual signal; no partial batch/commit accepted. No native engine rebuild/settings change or benchmark repeat. NEXT implement test-only power-loss overlay at physical write/sync boundaries for bounded WAL batch/transaction recovery on Directory/pool-file, explicitly separate from namespace/flush/full-device coverage. Production parent remains OPEN: broader model seeds, power-loss, upgrade/fuzz/soak and service/release work. No active job or stop request; NVMe2 untouched/empty.

2026-11-06T23:05:40.917858+00:00: Mixed public-API model harness bounded qualification PASS/accepted atroot/model-random-v1/assessment-v1.json. Live tests/test_model_random.cpp +tests/run_model_fixture.py +4CTestregistrations added. Frozen test_model_random-v1.cpp built/linkedagainstunchanged namespaceReleasearchive (build-v1.json;exec55290reaped0).8cases x202ops allPASS (Directory/pool-file x WALon/off x normal/streamed routing), qualification-v1/status.json;exec46060reaped0. Fulltrace replay andPythonwrapperPASS, configure-onlyCTest4registrationsPASS atregistration-replay-v1/status.json;exec3709reaped0. No native rebuild/config/perfclaim. Testincludesbinary/emptykeys,point/multiget,seek/forward/reverse,boundedpinnediterators,snapshots,put/delete/range/merge,crossCFatomicbatchserialization,optimistic/pessimistictx/savepoints/abort,catalogdrop/recreate,flush/compact/reopen. No mismatchfound. tests/minimize_model_failure.py PREPAREDONLY, exactsameerror boundedddmin, requiresrecordedfailure; notexecuted.

NEXT implement process-kill model gate reusingtest-onlyreference helpers. Parentforks beforeDBopens;childreports BEGIN/ACK foratomicwriteprograms;killafterselectedackcount,drainallreports;reopen mustmatchlegalmodelprefix >=last acknowledgedSYNC and <=lastsubmitted(opcanbeunacknowledged). Preserveallacknowledgedsynceffects/atomicbatch+commit; distinguishin-flightunknown outcome fromrollback. Filtertrace tosinglemutations/crossCFbatches/transactions (catalog crash boundaries alreadytargeted separately). ExistingcorrectnessfixtureoptionsandDirectory/poolfile only; no rawNVMe/benchmarkchanges. Needfactor modelhelpersinto tests/support/model_fixture.h withoutbehaviorchanges andadd test_crash_model.cpp,qualifyfocusedgate. Fullpower-loss/upgrade/fuzz/soak and wider service/release work remainOPEN. No activebuild/test/benchmarkorstoprequest currently; no commits/subagents. Continueupdates40-50s andauthorizedwork.

2026-11-06T22:53:37.657272+00:00: Shell accepted at root/shell-v1/assessment-v1.json;27SDK/shellcontracts+installedentrypointrealdaemonrestartPASS;READMEusagecomplete. LocalReleasepackagingQUALIFIED atroot/packaging-v1/status.json,exec66065reaped0. Tar/debidenticalpayloads;relocatedRPATH/privatecorrectedgrpc+actualshellDBrestartPASS. Daemon7322800bytes (~6.98MiB),tar6037709bytes,deb4780970bytes. Buildscriptlive server/packaging/build_package.py+README;nativebinaryreusedO3DNDEBUG/marchnative,settingsunchanged,norebuild/hostinstall/serviceactivation. ArtifactsunsignedlocalnativeCPUUbuntu26.04packages; portablebaseline,RPM/OCIexecution,fulllicenseSBOM/signing/publicdistribution remainOPEN. No repositorylicensefound; doNOTinventone. Scripts/SDK/internalpackagingdeliveryisnotfullproductionqualification.

Parent OPEN. Completedcurrentsequence:parallelverifier/importstall,OP4,OP5qualifiedA/Ewithretainedcaveats,namespaces,Python/GoSDKs,shell,localtar/debpackaging. Remaining servicecertificate/configlifecycle and wider release work retained; next engineeringgate mixed-operation reference-model/crash/upgrade harness (plan6.2-6.9), no blanket sanitizer or benchmarkrepeat. Readplanrequirements beforeimplementation; existing targetedtests don'treplacecombinedmodel orpower-loss/24hsoak. No benchmark/stoprequest;NVMe2empty,logs/source/buildsNVMe1; no commits/subagents/configchanges. Continueupdates40-50s.

2026-11-06T22:49:47.191717+00:00: Python/Go SDKs ACCEPTED at sdk-preparation-v1/assessment-v1.json and applied29filesunderliveclients. Python21contracts+realRPCrestartPASS;Go11top-levelcontractchecks(plus7scanvariants),gorace,vet,realRPCcrash/restartPASS; exec6159reaped0. BindingregenerationexactPASS atdelivery-v1/regeneration.json. Native/serverdocsupdated. Nextaxiomshimplementedlive (shell.py/shell_state.py,entrypoint,6focusedtests,shell_integration.py). Shellqualification-v1PASS viaqualify-shell-v1.py,exec30397reaped0:27SDK/shellcontractchecksandinstalledentrypointactualdaemonrestart/scriptfailure/receipt/txn/namespacesPASS. Wheel/mnt/nvme1/axiom-production-continuation-20261104/shell-v1/qualification-v1/dist/axiom_native_client-0.1.0-py3-none-any.whlsha192ded03c5d7406371191a9722be9e025814eb2234848091592c26c989742e3a. ShellREADME/assessmentpending; coreSDKqualificationpreserved, liveclientsmanifestnowextendedbyshell.

ACTIVEworkpackagingqualifiednamespaceReleasebinarywithoutnative rebuild. ReleaseO3DNDEBUG,marchnative,userallocatorprofileunchanged. Existingservercmake_install.cmake installsaxiomd+correctedprivategrpc+proto with$ORIGIN/../lib/axiom. Needfreshartifactprefix,stripcopies,recordexactlibraryclosure/packageconstraints,relocation+shellintegrationtest,tar/deb; nohostinstall/deploy. dpkg-debavailable,rpmbuild/dockerabsent(toolinggapnotengineblocker). Parentproduction/evaluationOPEN; no benchmark/stoprequest/configchange/commits/subagents. Continueupdates40-50s.

2026-11-06T22:38:33.402114+00:00: Namespace administration ACCEPTED at root/namespace-administration-v1/assessment-v2.json:20Release/20ASan/20TSan(18native+2privateRPC)PASS; completion-v3PASS22:34:10Z exec41923reaped0. Original runner failures retained, no rebuild/config/native changes. Python SDK qualification PASS at root/sdk-preparation-v1/python-v3/status.json:21contractcases +actualdaemon mTLS/binarydata/batches/scans/transaction staging/commit/restart/namespace ID/retry tests. Wheel built and tested from installed artifact. v1failedhostensurepipabsent; v2isolatedbootstrap/build/20contractsPASS thenintegration caughtTX IDlength64vsactual32; v3correctsclient+fixtureandaddsregressiontest. Bothfailurespreserved. No native edits. Go SDKsource now client.go/session.go/scan.go/transaction.go+go.mod staged; generatedbindings/tests/depsqualificationpending. Pythonpackage notyetappliedlive. NextGo qualification, SDKdocs/integration/application, then shell/packaging/rest. ParentOPEN; no benchmark/stoprequest/configchange/commits/subagents.

2026-11-06T22:33:38.302043+00:00: Namespace Release20/20 and ASan20/20 PASS. Original TSan configure/build succeeded, then runner failed before tests because loader.audit received uring['path'] instead of complete path/SHA identity. Original FAILED tsan-v1/qualification-v1/completion-v2 preserved; exec63862 reaped1. No native source/config/build changes. New qualify-namespaces-tsan-v2.py continues exact original binaries with corrected helper argument; tsan-v2 tests active (15/18PASS at22:33Z). ACTUALLY ACTIVE finish-namespaces-v3.py PID3695765/ticks441471068/exec41923, started2026-11-06T22:31:48.921178+00:00; completion-v3/status.json. Then prepared rpc-tsan-v2/script.py (BUILD remains tsan-v1/build, evidence tsan-v2+qualification-v2), assess-namespaces-v2.py. No namespace acceptance yet. Continue without rebuild/full-suite rerun; preserve failures.

SDK preparation only: staged Python session/transaction/scan retained-receipt implementation, 20 contract cases, exports/pyproject, shared clients/tests/daemon_fixture.py and Python real-RPC/restart integration.py prepared and AST parsed; not generated/installed/executed/applied. Module base github.com/Virtue-innovations/axiom-cpp/clients/go; Go implementation pending. Execute SDK dependencies/generation/tests only after namespace acceptance. User asks continue prod plan; acknowledged already active. Parent production/evaluation OPEN, next namespaces->Python/Go SDK->shell/packaging->remaining plan. No benchmark/stop request; rawNVMe2 empty, all artifactsNVMe1; no config changes/commits/subagents.

2026-11-06T22:19:31.343882+00:00: OP5 independent ownership ACCEPTED with pressure-snapshot candidate at root/performance-op5-ownership-ae-v1/assessment-v1.json (sha aee1647003d29657a26d083a6a10389f596ff14a470546c2777370f3290b54d7). OriginalpoorOP5benchmarkattemptNOTaccepted/relabelled. Acceptedcandidate source root/op5-e-regression-v1/pressure-snapshot-v1/source-v1 manifestbbe45aa4d29edc921750d8314d79552987d5a1f370d973479509c10b381a1d9e. FullOP5correctnessreused +24focusedpressure/7ReleaseintegrationPASS. CandidateAfinished22:17:56Z fullnative/reopen/fullphysicalrawreset/permissionsPASS, exactunitinactive/MainPID0/exit0. A1560850/s640.677s vs1557570 (+0.2106%), load3898650/s256.499s(-0.7530%rate),native+0.0997%,RSS2364880KiB(-0.9773%),BPEexcl10.2032491(-2.6027%),FPR6.5773%vs6.4729%,false72454vs71724,cleanup2.01682s. E182071/s/404064808960physicalscanbytes/RSS2103376KiB/BPE9.23662228 nearbaseline aspriorentry. Candidatecomparisonroot/op5-e-regression-v1/candidate-ae-comparison-v1.json. all_axis_no_regression_claim=false,parentfalse: retainEmaxscan1.092616s, slightlyhigherA FPR, historicalcleanupandrunnercaveats; no exactpressure-arithmeticcausalityclaim. UserlatestEreasonable,maybecompactiontiming; doNOTinsertextraE/controlcycle.

ACTUALLY APPLIED namespace22-fileoverlay viaapply-namespaces-v2.py22:18:46Z; inheritedacceptedcandidate (pressurefixpreserved). Frozennamespace source-v1 manifest01239bf4e7a78bdc0dd632931ad4d26a649a905b7b757f049b0e71a91a44fff9, capture-v1.json APPLIED_NOT_YET_QUALIFIED. Liveoverlayapplied, NOTaccepted yet. ACTUALLY ACTIVE finish-namespaces-v2.py PID3634709/ticks441392714/exec63862, started2026-11-06T22:18:45.557566+00:00, phase native. Nativecontrollerqualify-namespaces-v1.py PID3634714/ticks441392847, currentlyReleasebuild. Scope20focusedRelease/ASan,18nativeTSan+2privateRPC; nofullsuite/YCSBrepeat. ControllerthenRPC/assessautomatically. Monitor40-50s; iffailurepreserveexecutedattempt/frozeninputs, fixspecificissue andcontinue; don'tstopatsubtask. No benchmarkactive, NVMe2empty/root:disk0660, no stoprequest.

Next finishnamespacequalification/assessment, thencompleteSDKs/shell/packaging andrestproduction/evaluation. SDKpythonstageddraft remainsincomplete; priorcontracts/dependencyplansunchanged. ParentOPEN; no commits/pushes/subagents. Noheavyindependentworkbesideactivebuild/tests; lightpreparationpermitted.

2026-11-06T22:05:48.579135+00:00: Candidate E pressure-snapshot-e-v1 COMPLETE22:01:15Z, full native/reopen/fullphysicalNVMe2reset/permissionsPASS; unitinactive/MainPID0/exit0. E182071ops/s164.771s (oldhistorical184669:-1.4068%, matchedprofile182460:-0.2132%); physicalscanbytes404064808960/28501569scans=14176.932B/scan (-0.0133%vsold); logical19796.2B/scan,runs2.82822; postloadmergedrecords712498550 vsoldprofile727429824/newprofile971623872. RSS2103376KiB (+0.5374%vsold), BPEexcl9.23662228(-0.06615%), FPR6.0408%/false62307, cleanup1.5957s,reopen13.0921s,native422.8941s. assessment.json accepted_e_candidate=true ONLYadvanceA; parent/all-axisfalse. Caveat maximumscan1.092616s vsold0.11305s/profile0.17026s; p99/p99.9/p99.99 nearbaseline. No causalityproofthatpressurearithmetic causedpriorlayout; userlatest agreesmaybecompactiontiming andlatestEreasonable. No furtherunchangedEcontrolcampaign.

ACTUALLY ACTIVE A1Bload+1Bwork samecandidate/config: unitaxiom-ycsb-eval-op5-pressure-snapshot-a-v1-20261106.service, main3623830/ticks441293975, invocationb820167dd26d4ec281cf34d4a9308452, native3623896/ticks441294932, started2026-11-06T22:02:18.005196+00:00. Packetroot/op5-e-regression-v1/pressure-snapshot-a-v1. Pre-fullrawresetPASS, loadat652.9M/1B170s by22:05:17. No stoprequest. FinishA/reopen/reset/inactive, assessfloor>1.5M plusresource/latency; NOaggregateOP5assessmentyet. Keep40-50supdates andnoheavyworkbesidemeasurement.

PreparedUNEXECUTED root/apply-namespaces-v2.py +finish-namespaces-v2.py: inheritfinalacceptance candidate_source.directory/manifest/manifest_sha256 ratherthanoldOP5source, verifyliveacceptedpressurefiles, thenapply22stagednamespacefiles andexistingfocusedqualification/RPC. Aggregateperformance-op5-ownership-ae-v1/assessment-v1.json must supplycandidate_source andaccepted_op5_ownership_candidate=true ONLYafterAassessment. Oldcontrollerspreserved; executev2 afteracceptance. Namespace/SDKstillstaged/unqualified,parentOPEN. E maxlatencycaveatretainedforproductionlatencywork; don'tturnitintoanotherbroadprofilingloop.

2026-11-06T21:54:10.781225+00:00: Pressure-snapshot candidate qualification complete:24focusedRelease/ASan/TSan +7ReleaseintegrationPASS. ExactbenchmarkbuildPASS21:52:27Z. Originalbuild_and_check.py/receipt retained FAILED solely finalverificationCLI typo exit2; exec76118reaped1. Separatefinish_checks.py/completion.json PASS21:53:32Z verifiessealedbuild/source withoriginalreceipthashes; no build/testrepeat. Frozen source differsqualifiedOP5 ONLY io_account.h +test_io_pressure_lifetime.cpp; otherownershipfixespreserved. Specificweight-normalizationmechanismstillcandidate, notproven.

ACTUALLY ACTIVE representative candidate E: unitaxiom-ycsb-eval-op5-pressure-snapshot-e-v1-20261106.service, main3615657/ticks441241990, invocation512ab05be6ea44f28070a7c3c0f100af, native3615714/ticks441242941, started2026-11-06T21:53:38.156058+00:00. Packetroot/op5-e-regression-v1/pressure-snapshot-e-v1, buildpressure-snapshot-v1/build. Pre-fullphysicalNVMe2resetPASS, phase load-and-run; sealednewrawprobehelpertools, exactbenchprofile. No stoprequest/no heavyconcurrentwork. FinishE/reopen/fullreset/inactive thencomparephysicalI/O/topology/rate/RSS/routing/FPR/cleanup; ifrecoveredvalidateA>1.5M, otherwisecontinueregressioninvestigation. OP5 notaccepted, namespace/SDKgatesremainclosed,parentOPEN. Monitor40-50s.

2026-11-06T21:52:00.043268+00:00: Pressure-only diagnostic isolate-pressure-v2 complete PASS21:48:33Z: E185646/s161.598s,406094438400 physical bytes/28495610 scans=14251.123B/scan,2.8277runs/scan,3finalruns,1idleL0close. Fullreopen/prepostreset/permissionsPASS; unitinactive/MainPID0/exit0. RetainingOP5 transfer/callers/recyclers witholdpressure recoversoldE rate andphysicalbytes, narrowingpressurebranch withoutprovingtheexactmechanism. Comparisonroot/op5-e-regression-v1/component-comparison-v1.json; priorfailurespreserved.

Implemented candidate pressure-snapshot-v1: include/io_account.h samplescappedrawfraction/max tier/foldnumericvalues underregistrationlock, normalizesafterrelease; eachownerretained,caller sumsaturates,exactcapacityratio selection uses128bitproducts, noallocation/configchange. tests/test_io_pressure_lifetime.cpp addsretirementduringcapturedsample anddifferentcapacity/overflowchecks.24focusedpressuretestsPASSRelease/ASan/TSan, sealsPASS. Livechangescaptured intofrozen source-v1copiedfromqualifiedOP5; ONLYthose2filesdiffer. Nootherproductionengineedits. Candidate NOTaccepted.

Build/integratedcontrollerACTIVE pressure-snapshot-v1/build_and_check.py PID3605927/ticks441228477/exec76118, started21:51:23Z. ExactO3/profileverifiedbuildthen7Releaseintegrationtests. KNOWNcontrollerfinalverificationCLItypo(--verify instead of--verify-only --output) detectedafterlaunch; preservecontroller/failedreceipt, letbuild/testsfinish, thenperformseparatecorrectbuilder.verifycompletionreceipt; doNOTrerunbuild/testsforCLIfailure. Nextfresh Eacceptancepacketusesthefixedrawprobehelper, fullphysicalNVMe2resets/unchangedsettings; evaluatephysicalI/O/topology/rate/memorythenAifjustified. No benchmarkactive/no stoprequest. ParentOPEN, namespaces/SDKstagedunchanged. Keep40-50supdates.

2026-11-06T21:42:34.445768+00:00: isolate-pressure-v1 FAILED BEFORE NATIVE: own format triggered transient udisksd PID2269120; immediate fuser refusal. Discard+format completed, permissions restored; original failure immutable. No benchmark result exists forv1. Fixed benchmark lifecycle tool in live bench/raw_pool_lifecycle.py: after own format only, bounded30s wait for observed open users, recording each refusal; every attempt reruns full device guard; all other errors and every pre-destructive check fail immediately. Five focused tests PASS under lock. No daemon/host/engine/config changes. New isolated tools sealed at isolate-pressure-v2/attempt.json; executed old tools untouched.

ACTUALLY ACTIVE retry SAME pressure-isolation binary/build (no rebuild): unitaxiom-ycsb-eval-op5-isolate-pressure-v2-20261106.service, main3596411/ticks441165664, invocation84faf125a19145d28ffa12351aecadb1, native3596469/ticks441166617, started2026-11-06T21:40:54.894225+00:00. Packetroot/op5-e-regression-v1/isolate-pressure-v2. Pre-reset PASS; native load active. v1 unitfailed/MainPID0. No stop request. Finish E/reopen/reset/inactive then compare physical scan bytes, merged records and topology. Pressure versus transfer cause remains unresolved; OP5 performance unaccepted; parent OPEN. Maintain40-50s updates.

2026-11-06T21:39:43.508242+00:00: First component isolation isolate-io-v1 native E/reopen complete:189743ops/s,158.109s,370682507264 physical scan bytes/28499677 scans,3 final runs and1 idleL0close. Its full post-run discard+format completed but immediate fuser guard caught transient udisksd PID2269120. Original FAILED record preserved. Separate cleanup-recovery-v1/status.json PASS21:35:46Z verifies empty2TiB catalog, exclusive exact device, original reset seals and restoredroot:disk0660; daemon already released device, no host changes. This supports I/O branch without establishing pressure versus transfer or proving causation from one topology.

ACTUALLY ACTIVE pressure-only isolation: root/op5-e-regression-v1/isolate-pressure-v1; unitaxiom-ycsb-eval-op5-isolate-pressure-v1-20261106.service, main3596247/ticks441155879, invocation819cdc30f2134556a2cc3a1f85417e0a, started2026-11-06T21:39:17.030254+00:00. Build PASS21:37:42Z binary9a996c93ac7fe92695d73cd37c2e241340f4f02c081d4d8f32af283f67e52958. Only pressure registration/accounting restored to OP4; OP5 caller tracking,recyclers,explicit transfer ownership retained. Isolated source, NOT production candidate. Exact validated benchmark settings/full physical rawNVMe2 pre/post reset; no sanitizer repeat or heavy concurrent work. No stop request. Monitor40-50s, finish lifecycle, compare physical scanbytes/post-load merge work/topology before throughput. Then identify and fix ownership-preserving cause; do not declare OP5 accepted on diagnostic. Parent production OPEN; namespace/SDK staging unchanged.

2026-11-06T21:28:43.537854+00:00: isolate-io-v1 build COMPLETE PASS21:26:16Z, exec9324reaped0; build/formattermanifestsPASS. ACTUALLY ACTIVE single-DB diagnostic since21:27:14Z: unitaxiom-ycsb-eval-op5-isolate-io-v1-20261106.service MainPID3585509/ticks441083604, invocation5d064124edac4a0c981b3cba252ffffe, controller3585510, native3585569/ticks441084555. Packetroot/op5-e-regression-v1/isolate-io-v1. PrephysicalNVMe2resetPASS, phase load-and-run; at21:27:53Z130420971/1Bloadin30s. No stop request. This retainsOP5CallerSlack/recyclers withOP4I/Opressure/transfer ONLYin isolatedfrozen source. NOTa productioncandidate, doNOTrestoreknownmultipleDBI/Olimitationslive. Exactbenchprofile, no perf/BPF overheadforthiscausalrun, no sanitizerrepeat.

Next monitor40–50s, finishE30M/reopen/fullphysicalreset/permissions, checkexactserviceinactive, comparephysicalscanbytesandpostloadmergework first. I/Opressure/transfer versus caller/recycler partition decidesnextspecificfix/check; no broaderaudit ornextproductionstagebeforeOP5acceptance. No heavywork besideactivebench. Decisionstateupdated. ParentOPEN; allpriorprofiles/data/caveatsretained.

2026-11-06T21:26:54.524900+00:00: Matched OP4 profile COMPLETE21:18Z, all lifecycle/reopen/fullrawreset/permissions PASS; exactunitinactive/MainPID0/exit0.182460/s164.419s versus historical184669 and OP5profile166747/179.913s. Physicalscanbytes405652549632,28499502scans; final3runs,3optional folds,1idleL0close. OldCPUleaf/kernel reports complete at root/op5-e-regression-v1/profile-op4-v1. Later CPUleafmix, device meanlatency241.66us vsOP5242.54us, meanphysicaldepth115.42vs115.55, 12sclientrunning317.09svs317.18s/blocked622.37vs618.40/runnable241.61vs245.16 essentiallysimilar. Main difference: postloadmergedrecords727429824old versus971623872OP5; producerphases old0.90+5.27+0.27+31.62s vsOP50.61+2.10+14.12+34.56. Extra earlywork delayscheaperscantopology. FirstOP5 stillmorephysicalI/O(+9.69%vsoriginal); profiledOP5+3.19%; remaincentral. No ownershiprootcauseisolated; do NOT dismiss asnoise oracceptOP5.

ACTUALLY BUILDING diagnostic root/op5-e-regression-v1/isolate-io-v1, controllerPID3582379/ticks441071273/execsession9324, started21:25:10Z. source-v1 copies qualifiedOP4source-v3 plus ONLY OP5 CallerSlack/recyclers (5wholefiles incl2tests, selectedrecycler Database.cpp/h hunks). I/Opressureandtransferfiles exactlyOP4; checks/manifest/plan retained. Liveworktree/frozensources unchanged. ExactbenchmarkO3/config reused via build_ycsb_verified; lockheld, no benchmarkactive. Diagnostic ONLY: oldI/O hasknownmultipleDBlimitations; MUSTNOTinstallasfix ordeclareownerqualification. Existingcomponentqualificationreused, nofullsanitizer reruns.

Next executable: wait/reap9324, verifybuild/formattermanifest PASS; prepared isolate-io-v1/run_e.py ASTcheck, then systemd-run unitaxiom-ycsb-eval-op5-isolate-io-v1-20261106.service withWorkingDirectory=packet, StandardOutput/Errorappend:packet/sequence.log, KillModecontrol-group, TimeoutStopSec90, /usr/bin/python3 -B packet/run_e.py. E1B/30M unprofiled singleDBcomponentdiagnostic, exactprofile/fullNVMe2prepostreset. Logidentityimmediately, monitor40–50s. Ifload/postloadextraI/O disappears pursueI/Oownershipcomponent; ifremains pursuecaller/recycler. Do not stopatfailedcandidate or reprofileunchangedhotpaths. Parent OPEN; namespace/SDK staged/unqualified asbefore; no commits/subagents. UseremphasizesgreaterI/Oper scanmustnotgetlostinCPUdiscussion.

2026-11-06T21:12:56.658545+00:00: Requested currentOP5 E profile COMPLETE (profile-e-v1) all lifecycle/reopen/fullphysical reset/permissions PASS21:05:14Z; unitinactive/MainPID0/exit0.166747/s,179.913s,peakRSS2261072KiB; finalized3runs,3optional folds,0idleL0closes. CPU889038samples/lost0, core/RinneFPstacks usable, BPF3windows timings/device maps noerrors. Userstackerrors mainlykernelI/Oworkers, somecollisions; harness/liburing upperFPchains oftenunknown, retaincoverage caveat. WholeCPU reports *-cpu-leaf.txt, kernel-analysis-v1.json, later-e-stack-attribution.json. Offline defaultinline perf reportattempt was stoppedONLYafterbenchmarkinactive dueexpensiveexpansion; cpu-detail-attempt-v1-rejection.json marksoriginal *-cpu-detail.txt unusable despiteinterruptedperfreturn0. New --no-inline --call-graph none reportscomplete. Never claimoriginalreportcomplete.

I/O IS CENTRAL per latestusercorrection. Exactcache-excluded scan bytes from final[axiom-io-foreground]: OP4old404114178048/28501250scans=14178.823B/scan; firstOP5443246686208/28499264=15552.917(+9.6912%); profiledOP5416966025216/28499001=14630.900(+3.1884%). Meanphysicalwave service332.263us/380.105us/341.846us. Logicalpagebytes19831.6/23121.1/20492.2include cache. Evidence root/op5-e-regression-v1/scan-io-attribution-v1.json. Morework+service matters; summedservice not wall. Profilelaterallocator/free18.535%CPU mostlybenchmarkDecode/results, smallerengineMemCursor/HeapEntry; PrepareMemory7.87%, mutex3.079%OrderIndex. No enginefixchosen. Extra optionalmergekeys old~705M versusprofile~965M; load-endstate differs. Needdifferentiate existingtopologyvariation fromownershipeffect, notoptimizeharness.

ACTUALLY ACTIVE matchedOLD OP4 Eprofilecontrol, afterrequestedcurrentprofilecomplete: root/op5-e-regression-v1/profile-op4-v1; unitaxiom-ycsb-eval-op4-e-profile-control-v1-20261106.service MainPID3574019/ticks440986468 invocation58825eb52eef453ea4de24856b37a806 native3574080/ticks440987458. Started~21:11Z. Exactacceptedoldbinarya3bc3993f273bce04c3739e89c858ca345421849720349b908c111e32f731efb, sameCPU/BPFcapture/windows/currenttooling, unchangedvalidatedsettings,fullNVMe2pre/postreset. No rebuild/sanitizers/sourcechanges. This specificcontrol testswhetheroldbinaryreproducesextraI/O/topology/CPUcost; oldhistoricEhasnofullprofile, earlierdifferentbinaryvariationcontrolsinsufficient. Userinformed. No stoprequest. Monitor40–50s, thenfinalize/verifyinactive, generateCPUleafreportsandkernelanalysis forOLD usingnewoutputpaths, comparephysicalI/O/compactionfirst. Do notmarkOP5accepted yet. ParentproductionOPEN, namespaces/SDKstageunchanged.

2026-11-06T20:58:22.479095+00:00: Original OP5 E/A COMPLETE; exact unit inactive/MainPID0/exit0, both native/reopen/full raw reset/permission lifecycles PASS. Final A1547830ops/s vs1557570 (-0.6253%);646.066s vs642.024;RSS2314032KiB vs2388220 (-3.1064%). A meets user's >1.5M threshold; user says A not affected materially. Routing A BPEexcl11.0669815 vs10.4759063 (+5.642%), negative FPR5.2266% vs6.4729%; lower total RSS does not imply equal routing memory. E162001 vs184669 remains UNACCEPTED. Comparison performance-op5-ownership-ae-v1/comparison-op4-v1.json written; NO accepted OP5 aggregate assessment yet.

ACTUALLY STARTED requested CURRENT E profile20:57:19Z: root/op5-e-regression-v1/profile-e-v1; unit axiom-ycsb-eval-op5-e-profile-v1-20261106.service MainPID3565033/ticks440904136, invocation9e7990156740493fa61f1bb1ee0a396a, controller3565036, native3565094/ticks440905087. Exact existing qualified OP5binary f3cff3ae291e938b1bdfa741802af4a6029e0c9e66bcf1c74e980dbaf18d141f, no rebuild/settings/sanitizer rerun. CPU99Hz FP cgroup capture started20:57:29; retained core/Rinne frame pointers and symbols. BPF wait/device windows at800Mload(8s), Ebegin(12s), E100s(12s), blockedstack1-in128, map/stack diagnostics; whole native device/thread snapshots. Raw stacks symbolization/CPU decode deferred until benchmark lifecycle done. Profile overhead included; this is diagnostic, not unprofiled acceptance. Full physical NVMe2 pre/post resets; prePASS. All artifacts NVMe1.

Next monitor40–50s through requested Eprofile, actualcapture validity and reset; inspect coverage/errors and attribute extra scan work. Parent OPEN, no stop request. Do not run proposed OP4 control ahead of this explicitly requested profile. Namespace/SDK staged only as prior checkpoint. No subagents, commits, builds or unrelated tests beside active measurement.

2026-11-06T20:50:35.403172+00:00: OP5 E completed PASS lifecycle20:39:23Z but PERFORMANCE UNACCEPTED:162001/s versus OP4 184669/s (-12.275%);185.184s versus162.453s, RSS2207992KiB versus2092132KiB. Scan bytes/scan23121.1 versus19831.6; runs/scan3.61392 versus2.83080;3optional folds versus2, final4runs versus3. Load-end topology/routing differs before scans; root cause not isolated. Do not call all variation a regression proof or excuse it as noise. Investigation decision/evidence at root/op5-e-regression-v1/decision.json and retained-analysis-v1.json.

ACTUALLY ACTIVE: original OP5 E/A unit axiom-ycsb-eval-static-op5-ownership-ae-v1-20261106.service MainPID3545766/ticks440748372 invocation79fc23d042b444dd8d90dd21cb2c5c87; A controller3553933 began20:39:23Z. A load3923720/s; at20:49:48Z work549667655/1B in360s (~1.527M/s). A slowdown near138–154s coincides with large compaction; baseline similar compaction310–323s. Final result pending. User sets explicit A acceptance floor >1.5M ops/s. Finish workload/reopen/full reset, inactive check and compare-op5-ae-v1.py. No stop request.

LATEST USER ORDER: after A, rerun CURRENT E build WITH A PROPER PROFILE. This supersedes proposed unchanged OP4 control as next run; no old control first. Preserve exact profile, qualified current binary, full physical NVMe2 pre/post resets, artifactsNVMe1, no engine change/build/sanitizer rerun. Prepare capture covering CPU, waiting/runqueue, actual device I/O and compaction/layout timing; verify usable stacks/coverage and report overhead. User also says E's expected startup/compaction behavior need not be repeatedly narrated. Reuse accepted ASan/TSan results; no per-trial full reruns.

Parent production/evaluation OPEN; OP5 correctness accepted but performance NOT accepted. Namespace22files remain STAGED/unapplied/unqualified; Python SDK draft incomplete/uncompiled at sdk-preparation-v1/staged (transaction scan/commit/abort, exports/packaging/generated proto/tests/Go remain). Do not apply next-stage work while OP5 performance unresolved. Monitor40–50s; no heavy independent tasks beside benchmark.

2026-11-06T20:31:52.401187+00:00: OP5 correctness COMPLETE PASS at root/op5-ownership-v1/assessment-correctness-v1.json:362 eligible per mode (Release362, ASan362, TSan359native+Go1+RPC2), all final seals PASS. Finish controller exec85225 reaped0/PERFORMANCE_LAUNCHED. User says not to rerun ASan/TSan before each trial; reuse this completed qualification for E and A, no sanitizer reruns between arms.

ACTUALLY ACTIVE E/A: root/performance-op5-ownership-ae-v1, unit axiom-ycsb-eval-static-op5-ownership-ae-v1-20261106.service, MainPID3545766/startticks440748372, invocation79fc23d042b444dd8d90dd21cb2c5c87, launched20:31:21Z; sequence controller3545768. E run began20:31:22Z, phase pre-run-reset at20:31:31Z. No stop request. Verified Release build/formatter manifests PASS;3raw-lifecycle fixtures PASS. Frozen OP5source-v1 manifest6c60a714c04de019d7660231c5d6059286c3f29e8007d7c9374c72e99392a1c2 unchanged. E1Bload+30M thenA1Bload+1B, exact retained OP4 profile, full physical NVMe2 discard/fresh empty2TiB format before/after each lifecycle; artifacts NVMe1 only.

Monitor packet/progress.py every40–50seconds through workload/reopen/reset, then verify inactive exact service, run root/compare-op5-ae-v1.py, assess actual results with retained OP4 E cleanup-failure/recovery and FPR/RSS caveats. Need write performance-op5-ownership-ae-v1/assessment-v1.json only from completed evidence, accepted_op5_ownership_candidate true only if justified. Then prepared root/finish-namespaces-v1.py applies staged22-file namespace/CAPI overlay and focused qualification; SDKs/shell/packaging and broader production/evaluation remain OPEN. No full-model verifier repeat, no heavy build/test/archive beside measured runs.

2026-11-06T20:28:29.034563+00:00: User direction: do NOT rerun ASan and TSan before every trial. Reuse accepted results for unchanged source/dependencies; sanitizer reruns must answer a relevant memory/lifetime/concurrency question and be targeted. E/A trials reuse the completed ownership qualification with no sanitizer rerun between arms; later trial/fix cycles must not automatically restart all sanitizer gates. This changes verification cadence, not engine/benchmark configuration or acceptance correctness.

OP5 native qualification COMPLETE PASS_SELECTED_NATIVE_SCOPE_EXTERNAL_CASES_PENDING at20:27:37Z. Release362, ASan/UBSan362, TSan359 native plus68focused all PASS; final rolling_sizing224.63s. exec40015 reaped0. ACTUALLY STARTED root/finish-op5-v1.py at20:27:53Z, exec85225; exact PID/ticks/phase in op5-ownership-v1/completion-v1/status.json. Runs only remaining separate Go/RPC -> combined assessment -> E/A launch. No benchmark launched yet, no stop request. Parent production/evaluation remains OPEN; namespace/SDK work staged/prepared as prior checkpoint, not applied/qualified.

2026-11-06T20:20:42.740738+00:00: OP5 qualification v2 ACTIVE PID2735585/ticks440283411/exec40015, TSan full304/359 PASS at20:20:04Z; Release362/ASan362/focusedTSan68 PASS. No reported failure, benchmark, or stop request. Current full phase began20:05:39Z; crash/rolling/compaction cases active. Next remains finish native then execute prepared root/finish-op5-v1.py (Go -> RPC -> combined correctness -> exact1B E thenA). No source/config drift. Parent OPEN.

Namespace stage now22 files including additive C ABI ensure/ensure_dropped bindings and C admin regression; copied bases tracked in namespace-administration-v1/preparation-v1.json. Do not apply before OP5 E/A acceptance. Prepared/unexecuted root/finish-namespaces-v1.py sequences apply-namespaces-v1.py -> qualify-namespaces-v1.py -> namespace RPC runner -> assess-namespaces-v1.py. Focus20 Release/ASan and18nativeTSan+2privateRPC; no full suite/full-model repeat. Scripts syntax-checked only. Requires performance-op5-ownership-ae-v1/assessment-v1.json accepted_op5_ownership_candidate=true; that assessment does not yet exist. Namespace sources and tests remain uncompiled/unqualified.

SDK preparation only at root/sdk-preparation-v1: dependency-metadata-v1.json records official PyPI/Go metadata, no downloads/install/build (Python3.14.4, Go1.26.8 host; candidate grpcio/tools1.85.1, protobuf7.36.2; Go grpc1.85.0/protobuf1.36.12/plugin1.6.2). Keep isolated SDK dependencies; qualified C++ stack unchanged. retry-contract-v1.json and conformance-cases-v1.json capture14 scenarios including sticky uncertainty, exact retained bytes/token, client-state restore, staging/commit receipts and terminal scans. SDK implementation/execution follows namespace acceptance; not delivered yet.

2026-11-06T20:08:05.178043+00:00: OP5 qualification v2 ACTIVE PID2735585/ticks440283411/exec40015. Release full362 PASS; ASan/UBSan focused68/full362 PASS. TSan focused68 PASS and native full126/359 PASS at20:07:22Z, no failure reported; current full phase started20:05:39Z. Frozen source-v1 manifest6c60a714c04de019d7660231c5d6059286c3f29e8007d7c9374c72e99392a1c2 unchanged. No benchmark active or stop request. Next finish native, reap exec40015, run prepared root/finish-op5-v1.py for Go, RPC, combined assessment and exact-profile1B E thenA with full physical rawNVMe2 resets. Do not repeat accepted parallel full-model lifecycle. Parent production/evaluation remains OPEN.

Namespace administration remains STAGED ONLY at root/namespace-administration-v1/staged, not applied/compiled/qualified. Preparation includes exact-ID idempotent CF APIs; one bounded durable session intent; recovery before expiry/pruning; failed-command recovery/readiness latch; list/create/drop RPCs with separate optional namespace_admin grant defaultfalse; pagination and metrics. New tests now cover crash boundaries, uncertain barrier replay, corrupt intent rejection, live/startup expiry, independent data progress, checkpoint recovery, RPC restart, grant separation, bounds and stale-ID drops. CMake/main wiring and docs prepared. Preserve base hashes; apply only after OP5 E/A acceptance, then focused qualification. No deployed config changes. User clarified each same-process DB should independently own TRLMap/routing; confirmed this is existing architecture and OP5 fixes supporting ownership, not a routing/config change.

2026-11-06T19:53:58.008521+00:00: OP5 qualification v2 ACTIVE PID2735585/ticks440283411/exec40015. Release full362 PASS and ASan focused68 PASS; ASan full361/362 PASS at last observation, final rolling_sizing active. TSan and separate Go/RPC still pending. No benchmark active, no stop request. Frozen source-v1 manifest6c60a714c04de019d7660231c5d6059286c3f29e8007d7c9374c72e99392a1c2 unchanged. Next finish native then execute root/finish-op5-v1.py (PREPARED, NOT EXECUTED) to run Go, RPC, combined assessment and start-op5-ae-v1 in order; completion-v1/status.json is created on execution. It refuses incomplete native gates.

Prepared E/A packet performance-op5-ownership-ae-v1 preserves exact OP4 baseline settings and E-first/A-second full physical resets. New compare-op5-ae-v1.py validates candidate complete lifecycles against OP4, including its original E failure + separate cleanup recovery. Packet raw_pool_lifecycle adds only failed-command argv/exit/stdout/stderr to diagnostics; guard/reset behavior unchanged, original executed packets unchanged. Same diagnostic change is live in bench/raw_pool_lifecycle.py, outside frozen source. Existing three raw lifecycle fixture tests are copied into packet/tools/tests and run under benchmark lock by starter before build; no new configuration.

Independent next-stage preparation: namespace-administration-v1/staged holds COPIES ONLY, not applied to live repo or qualified. Base hashes at preparation-v1.json, design/readthrough root/namespace-administration-*-v1.json. Added conditional exact-id catalog APIs (preserve registry format, settle idempotent durability), one bounded intent in owned session CF bridging catalog to session receipt, recovery before expiry/pruning, pending-session close/expiry rejection, readiness signal, admin list/create/drop RPCs, bounded pagination and command metrics. Tests are INCOMPLETE/UNEXECUTED: conditional CF test and namespace ordering/crash fixtures staged, remaining expiry/failure/concurrency/checkpoint/RPC tests and CMake/main/docs still pending. Do not claim this implementation accepted or compile it beside active qualification/benchmark. Apply after OP5 E/A acceptance with base-hash verification. Parent production/evaluation remains OPEN.

User asked production progress and clarified multiple databases: explained OP5 means multiple independent DB instances WITHIN ONE PROCESS; separate processes already isolate this memory, and current axiomd remains one DB process with CF namespaces. This is a status clarification, not a pause or new scope. Continue current task and report every40–50seconds.

2026-11-06T19:25:25.517474+00:00: OP5 integrated Release focused68/68 PASS, including caller_slack, database_owner_isolation, io_transfer_ownership, layout_corruption and memtable_slot_storage. Full Release currently360/362 PASS; no failure seen. Controller qualify-op5-v2.py PID2735585/ticks440283411/exec40015 remains ACTIVE, source-v1 manifest6c60a714c04de019d7660231c5d6059286c3f29e8007d7c9374c72e99392a1c2 unchanged. Finish Release/ASan/TSan then prepared Go/RPC gates and assess-op5-correctness-v1.py. Full-model verifier already accepted; do not repeat it.

Prepared NOT EXECUTED: root/start-op5-ae-v1.py and performance-op5-ownership-ae-v1 packet. It inherits exact OP4 tools/settings and requires complete OP5 correctness before finalizing/building/launching established1B E then A. Baseline OP4 E retains original FAILED post-format guard plus separate cleanup recovery PASS; do not erase caveat. New comparison script still pending. No benchmark active or stop request. Continue administration/client SDK/shell/packaging and remaining production/evaluation after OP5; parent OPEN.

2026-11-06T19:17:12.235495+00:00: OP5 qualification v1 FAILED before compilation: new runner tried to resolve build targets from CTest JSON, which omits command for unbuilt executables. Original failed logs/status remain immutable; no engine result from v1. Corrected root/qualify-op5-v2.py derives61 target names for68focused cases from generated CMake declarations, preflight PASS at op5-ownership-v1/runner-preflight-v2.json. Source-v1 and manifest6c60a714c04de019d7660231c5d6059286c3f29e8007d7c9374c72e99392a1c2 UNCHANGED.

V2 ACTUALLYACTIVE PID2735585/ticks440283411/exec40015; status op5-ownership-v1/qualification-v2.json, mode dirs release-v2/asan-v2/tsan-v2. Currentstate=RUNNING, phase=focused-build. Original v1 exec93732 reaped exit1. Finish same68focused/full eligible native gates, scopedGo/RPC, then1B E/A with fullrawresets; restproduction remainsparentOPEN. No benchmark active/no stop request. Earlier entry reporting v1ACTIVE was superseded by this observed runner failure. Do not edit frozen/executed attempts.

2026-11-06T19:13:12.847909+00:00: OP5 ownership combined candidate FROZEN and qualification ACTIVE. root=/mnt/nvme1/axiom-production-continuation-20261104. Source op5-ownership-v1/source-v1; manifest 6c60a714c04de019d7660231c5d6059286c3f29e8007d7c9374c72e99392a1c2; capture-v1.json/overlay-v1.patch retain31 explicit overlay files over exact qualified OP4source-v3. Four slices: CallerSlack live per-owner scope chain; multi-owner pressure registration/caller/relief/telemetry; per-owner/request numeric transfer capability retained through scans, reader prefetch, page queues and WAL rotation; per-DB slab/object recycler bundle retained by generations with original caps and owner-specific metrics. No TRLMap representation or validated configuration changes.

Isolated gates PASS: caller-v1 negative-old-header plusRelease/ASan/TSan; pressure-v1 eight cases per mode24PASS; transfer-v1 scheduler accounting three modesPASS. These do NOT replace integrated qualification. Added database_owner_isolation and io_transfer_ownership plus extended layout-corruption and memtable-slot regressions. Full combined controller root/qualify-op5-v1.py ACTIVE PID2735079/ticks440276314/exec93732; status op5-ownership-v1/qualification-v1.json. Release68focused then full362eligible, ASan same, TSan68focused+359native with Go/privateRPC separately pending. Three forbidden tests remain excluded. Native flags/config/environment/worker counts unchanged. Initial /tmp quota headroom36229508096B; artifactFS741GiB available; no storage setting changed. All inputs frozen; do not mutate executed attempt. No raw benchmark active, NVMe2 empty; no stop request.

Next finish integrated gates, correct any demonstrated failure using a new frozen attempt, then scoped Go/RPC and established1B E thenA on completely reset raw NVMe2 against retained OP4 baseline. Do not repeat completed full-model verifier lifecycle. Continue SDK/admin/shell/packaging and remaining production/evaluation after OP5; parent OPEN. OP4 completed acceptance/caveats and E cleanup reconciliation remain in previous checkpoint. Do not stop after a gate or benchmark. Give progress every40–50seconds.

2026-11-06T18:49:31.596728+00:00: OP4-v17 qualification and representative 1B E/A COMPLETE; accepted with explicit caveats at /mnt/nvme1/axiom-production-continuation-20261104/performance-op4-v17-ae-v1/assessment-v1.json. Correctness covers all360 eligible cases per mode (Release359 original plus corrected exact-native fixture; ASan360; TSan357native+Go+2RPC). A throughput+0.10%, peakRSS+2.75%, routingBPE+3.18%; E throughput+6.84%, peakRSS-5.94%, FPR6.056% versus3.933%. Same-binary historical E pair establishes preexisting FPR variation, not equivalence or a quality-neutral memory win. No all-axis no-regression claim. Original E post-format exclusivity-check FAILED remains immutable; separate cleanup recovery PASS verifies completed discard/format plus later exact empty pool. A continuation PASS, service inactive/MainPID0/exit0. RawNVMe2 empty, root:disk0660 restored. No benchmark active or stop request.

OP5 ownership implementation ACTIVE. First candidate include/caller_slack.h replaces one overwritable TLS owner/depth with scope-funded live owner frames, bounded completed-call timing cache, move and early-outer-exit handling. Tests add A/B/A, exceptions, held threads, moves, reused address and zero-clock checks. Focused negative-old-header then Release/ASan/TSan runner ACTIVE at root/op5-ownership-v1/caller-v1/qualify.py (exec4028); this is isolated header qualification, combined engine gates pending. Capture and design: caller-v1/decision.json, root/op5-ownership-design-v2.json, op5-ownership-readthrough-v1.json. Next finish caller tests then per-database pressure/transfer/recycler ownership with unchanged configuration; qualify combined candidate and continue SDK/admin/shell/packaging and remaining production/evaluation. Parent OPEN. No completed gate is permission to stop.

2026-11-06T18:33:10.684176+00:00: OP4 A continuation remains ACTIVE, no stop request. Unit axiom-ycsb-eval-static-op4-v17-a-cont-v1-20261106.service PID2720795/ticks439978608/invocation1e0dd137f0074ff8aa91d8cdb8140707; controller2720797. A load completed3,928,230/s; workload488,892,591/1B at310s (~1.577M/s), provisional. Monitor root/progress-op4-a-v1.py every40–50seconds.

Prepared/unexecuted NEW comparison root/compare-op4-ae-v2.py validates A continuation and explicitly reconciles E cleanup from root/op4-e-cleanup-recovery-v1/status.json; writes performance-op4-v17-ae-v1/comparison-scan-v2-v2.json. Original E failure and frozen compare-scan-v2-v1.py stay unchanged. E measured184,669/s versus172,842/s; peakRSS2,092,132 versus2,224,312KiB; FPR6.056% versus3.9328%, routingBPE9.24273663 versus9.73446373. Do not call the lower RSS/BPE an isolated quality-neutral memory win.

Existing evidence context root/op4-e-fpr-context-v1.json verifies two earlier E runs used EXACT SAME binaryf96c0c2581166a88dfd9f6f7cacdc593cfe1f0518b0622d25b0a4f4636621393 and identical configuration/environment/properties, but FPR3.9479% versus6.0514%. Current high FPR therefore resembles preexisting variation; no new regression attribution or5%-target-compliance claim. No repeat/control experiment selected ahead of remaining work.

OP5 read-only design expanded in root/op5-ownership-design-v2.json (plus earlier caller/readthrough records). CallerSlack and IoScheduler/IoScope implementation/tests fully read; recycler MemtableSet constructor/destructor/header and DB retirement/failed-construction lifetime reviewed. Transfer propagation through all explicit owners still needs final scoped review before edits. No OP5 source changes or tests while A runs. Finish A/reopen/reset, verify inactive identity, run comparisonv2 and final OP4 assessment, then implement OP5 and remaining production plan. Parent OPEN.

2026-11-06T18:23:40.652477+00:00: OP4 E workload/reopen completed successfully: load3,892,520/s, E184,669/s, native421.927335872s, peakRSS2,092,132KiB, reopen13.104950708s. Original E/sequence status remains FAILED because the post-format one-shot fuser guard refused; full physical discard and fresh format had already completed. Native exits0, all read-failure counters0, configuration matched. The original check discarded stdout/stderr, so transient holder/cause is UNKNOWN.

Cleanup reconciliation COMPLETE PASS at root/op4-e-cleanup-recovery-v1/status.json (script reconcile-op4-e-cleanup-v1.py): exact old service inactive/MainPID0, current fuser empty, identity/exclusivity/fresh-empty2TiB pool verified, root:disk0660 permissions restored, all original E artifacts unchanged. No repeated E workload or reset. Original failed reset/summary must not be rewritten or called an originally clean lifecycle. Future comparison must explicitly combine original completed discard/format with this later verification.

A-only continuation ACTIVE in root/op4-a-continuation-v1 via sequence.py, unitaxiom-ycsb-eval-static-op4-v17-a-cont-v1-20261106.service, PID2720795/ticks439978608/invocation1e0dd137f0074ff8aa91d8cdb8140707, started18:23:04Z. Original E/A unit failed/MainPID0/invocation40043b7bd9e846298b0665a37383874e; no stop request applies. A uses EXACT original frozen tools, qualified binary, baseline properties/environment and original A namespace/output performance-op4-v17-ae-v1/a1b. It performs full physical pre/post resets. Monitor root/progress-op4-a-v1.py every40–50seconds. No other heavy work.

Next finish A lifecycle, verify inactive service, make a NEW comparison/assessment that retains the E failure and uses its separate cleanup receipt; original compare-scan-v2-v1.py cannot accept that component completion and must remain unchanged. Then implement OP5 and continue production parent. No engine changes or rerun experiment inserted. Parent OPEN.

2026-11-06T18:13:59.267712+00:00: OP4 E/A representative sequence ACTIVE. Unit axiom-ycsb-eval-static-op4-v17-ae-v1-20261106.service started18:12:50Z, MainPID2712488/ticks439917200, invocation40043b7bd9e846298b0665a37383874e. Starter exec35449 reaped exit0; benchmark/formatter builds PASS. E controllerPID2712490; E1B load started about18:12:59Z and reached134,270,099 inserts at30s. Full physical3750000000000-byte discard, correct device serialAWS648C7147E0B6DA632, empty2199023255552-byte logical pool PASS before E.

Packet /mnt/nvme1/axiom-production-continuation-20261104/performance-op4-v17-ae-v1. Monitor progress.py every40–50seconds. E30M workload operations follows this1B load, then its reopen/cleanup/reset; A1B load/1B workload follows automatically after complete reset. Same accepted configuration, source-v3 and retained scan-v2 baseline. No stop request applies, no other heavy work. On terminal sequence PASS and inactive service, run compare-scan-v2-v1.py, inspect complete lifecycle/resources/routing/FPR/latency and write final assessment. Then implement OP5 ownership and continue production parent, which remains OPEN. Current Go/RPC/full correctness PASS evidence is in the preceding entry.

2026-11-06T18:12:07.133100+00:00: OP4 combined correctness PASS at op4-v17-current-v1/assessment-correctness-v1.json:360 eligible cases covered per mode. Release coverage remains359 original full-suite passes plus the exact-native corrected parallel_flush fixture, not a new all-green full run. ASan360 full PASS; TSan357 native +1 Go +2 private-stack RPC PASS, clean logs and final seals. Go exec59807, RPC exec17797 and assessment exec93266 all reaped exit0. Frozen source-v3 manifest fff57941a07297ca7ae24616d5bdf969676105cb0a4d6138f246f20a15118fec.

Required E/A starter ACTIVE: root/start-op4-v17-ae-v1.py, PID2709991/ticks439910653/exec35449; output op4-v17-current-v1/ae-start-v1/status.json. Packet performance-op4-v17-ae-v1 plan finalized; Release benchmark BUILD started18:11:44Z. After build it launches axiom-ycsb-eval-static-op4-v17-ae-v1-20261106.service and records exact identity. E1B/30M operations then A1B/1B operations, same baseline configuration, full physical pre/post discard and empty2TiB format per lifecycle. Compare retained performance-scan-buffer-v2-ae-v1 with compare-scan-v2-v1.py; no new baseline. No stop request. No other heavy job during this sequence. Parent OPEN: finish performance assessment, then implement OP5 ownership, followed by remaining production work; do not stop after these checks.

2026-11-06T18:09:04.851832+00:00: OP4 native qualification COMPLETE. Release covers all360 cases through359 original passes plus the exact-native corrected parallel_flush fixture; original failed run is preserved. ASan/UBSan42 focused and360 full PASS. TSan42 focused and357 full PASS; final rolling_sizing223.07s. All saved complete logs clean and final input seals PASS. qualification-v4 controller exited0; exec11737 reaped. Frozen source-v3 unchanged.

Go C-API TSan gate ACTIVE via root/qualify-op4-go-v1.py, output op4-v17-current-v1/go-tsan-v1, PID2706616/ticks439892950/exec59807. This adds only the previously reviewed exact resolver-library entry to the runtime allowlist, with unchanged native binaries and Go command. Next execute rpc-tsan-v1/script.py --execute --attempt 1 --native-status-sha256 <completed tsan-v4/status.json SHA>, then assess-op4-correctness-v1.py and start-op4-v17-ae-v1.py. Required order remains1B E then A on fully reset raw NVMe2, then OP5 and remaining production work. OP5 read-only preparation includes root/op5-ownership-readthrough-v1.json. No OP5 code change, no raw benchmark active, no stop request. Parent OPEN; monitor every40–50seconds.

2026-11-06T17:46:06.431104+00:00: OP4 TSan42/42 focusedPASS with clean complete diagnostic log; full native build ACTIVE since17:45:29Z, then357selected native cases. Qualification-v4 samePID2186276/ticks439546057/exec11737, frozen source-v3 unchanged. ASan42focused/360fullPASS and Release360componentPASS retained. Prepared/unexecuted downstream: root/qualify-op4-go-v1.py; op4-v17-current-v1/rpc-tsan-v1/script.py --execute --attempt 1 --native-status-sha256 <completed tsan-v4/status.json hash>; root/assess-op4-correctness-v1.py; root/start-op4-v17-ae-v1.py. Combined assessment andE/Afinalizer require completedGo+RPC too. Existing private dependencies reused exactly. OP5 read-only design records op5-preparation-v1.json andop5-caller-slack-design-v1.json preserve next implementation; noOP5code changes beforeOP4performance. Monitorprogress-op4-v1.py4 every40–50seconds. ParentOPEN; no newrawbenchmarkorstoprequest.

2026-11-06T17:38:27.256060+00:00: OP4 ASan/UBSan COMPLETE PASS42focused/360full, no sanitizer reports, final_input_sealsPASS. Fullsuite started17:23:25Z, finished tests~17:37:20Z; replay_bulk154.48s, rolling_sizing126.89s, active-route error/healthy close404.06/406.93s allPASS. No second fullRelease run; retainedRelease359original+correctedparallel_flush proof covers360. TSan focused BUILD ACTIVE since17:37:47Z in tsan-v4, same qualification-v4 PID2186276/ticks439546057/exec11737. Frozen source-v3 unchanged. Next finish42focused/full357nativeTSan (3permanent+Go/RPCexcluded), executepreparedGo andRPC gates thencombinedassessment; onlythenstart1BEthenA. All root scripts/paths remain as precedingcheckpoint. Monitor progress-op4-v1.py4 every40–50seconds. ParentOPEN, no benchmarkorstoprequest.

2026-11-06T17:21:59.929523+00:00: OP4 ASan/UBSan42/42 focusedPASS with clean saved full logs; full sanitized build then360case fullsuite ACTIVE in qualification-v4, samePID2186276/startticks439546057/exec11737. Current source-v3, no new production changes. Release component360casePASS retained. Monitor with /mnt/nvme1/axiom-production-continuation-20261104/progress-op4-v1.py 4 every40–50s, inspect failure list not only final lines. Next finish ASan/full then TSan/focused/full. Prepared/unexecuted assess-op4-correctness-v1.py now requires all native modes plus Go and privateRPC; E/A finalizer requires that combined PASS, so gaps cannot silently carry forward. Execute qualify-op4-go-v1.py after native completion; RPC script requires --execute --attempt1 (actual syntax --attempt 1) and completed tsan-v4/status.json SHA. Runtime dependencies unchanged. Then assessment, start-op4-v17-ae-v1.py, monitor E1BthenA1B againstretainedscan-v2 withfullresets. OP5 bounded handoff saved root/op5-preparation-v1.json, implementationnotstarted. Parent production/evaluationOPEN. No rawbenchmark active, no stoprequest.

2026-11-06T17:11:19.355564+00:00: OP4 qualification-v4 ACTIVE, PID2186276/ticks439546057, exec11737; ASan then TSan. Current frozen source-v3/source-v3-manifest.json, capture-v3.json. v3 full Release ended359/360PASS; only parallel_flush fixture failed because its anonymous pending IDs cannot bind an L0 generation under the already-accepted whole-range allocator. AllocateForL0 is byte-identical to pre-OP4 scan-v2. Corrected fixture reserves same-generation L0 siblings then removes unused sibling markers; all4 aligned/streamed/rollover/funded cases PASS against exact v3 native engine (op4-parallel-flush-fixture-recheck-v1/status.json). release-reconciled-v1/status.json PASS covers359 original passes plus corrected complete fixture, with original FAILED fullsuite retained; no fresh-all-green claim or needless fullRelease rerun. Source-v3 differs from source-v2 only tests/test_parallel_flush.cpp; both OP4 source fixture repairs leave production/configuration bytes unchanged. Source-v2 completion fixture recheck remainsPASS. New v4 runs full focused+selected ASan/TSan with same settings. Six runner tests alreadyPASS. Deferred Go script qualify-op4-go-v1.py and RPC private-stack script op4-v17-current-v1/rpc-tsan-v1/script.py PREPARED ONLY; both updated to source-v3/tsan-v4 and require native completion. Prepared E/A starter and packet use source-v3/qualification-v4, no benchmark launch. Finish sanitized gates, scoped Go/RPC, established1B EthenA, then OP5 and rest; parentOPEN.

2026-11-06T17:01:04.510641+00:00: OP4 qualification v3 ACTIVE, PID1962584/ticks439481710, exec97173. Source-v2/source-v2-manifest.json +capture-v2.json differ from original OP4 snapshot ONLY in tests/test_uring_completion_identity.cpp. v2 focused Release ended41/42PASS: cached-prefix injector refused legitimate EOF before injecting bad CQE. Diagnostic-v1 proved fixture shape refusal; first fixture correction handled short positive reads but still rejected zero-byte EOF; diagnostic-v2 directly observed pread offset4096 len12288 result0, no accepted reads/bad CQE. Final fixture preserves zero/short payload and holds pipe until owner observes bad CQE. op4-completion-fixture-recheck-v2/status.json PASS against exact original native libraries; all direct/point/cached-prefix/iterator/MultiGet/isolation/drain/reopen cases PASS. Original failures preserved. No production or configuration change in fixture repair. v3 inherits41 original focused passes plus corrected complete fixture proof for Release, then fresh full Release build/tests; ASan and TSan retain focused/full gates. Six runner tests pass. First two qualification attempts and all diagnostics remain immutable. Prepared E/A packet/start-op4-v17-ae-v1.py now point to source-v2 and require qualification-v3 PASS_SELECTED_NATIVE_SCOPE_EXTERNAL_CASES_PENDING. No benchmark launched. Go/RPC native TSan exclusions remain pending; prior Go resolver dependency correction and private-stack RPC scripts are available, preparation only. Finish current native gates, resolve those scoped external checks, then established1B E/A and OP5/rest; parent OPEN.

2026-11-06T16:49:57.120830+00:00: OP4 qualification ACTIVE via qualify-op4-v17-current-v2.py, PID1923032/ticks439411593, exec6763; op4-v17-current-v1/qualification-v2.json. Six runner tests PASS; release focused build active, then focused/full release, ASan and selected native TSan. v1 failed only because the inherited source snapshot omitted the two runner tests (zero discovered, no engine build/test); v2 freezes the exact accepted runner and existing live tests separately under runner-tests-v1 with manifest. Engine/source unchanged. tmp-quota-recovery-v3 PASS: 61 identified inactive old fixture roots, 25,108,475,904 allocated bytes archived and byte/metadata verified before removal; uid /tmp headroom45,888,814,080 bytes. No quota or storage setting change. OP4 E/A packet performance-op4-v17-ae-v1 PREPARED ONLY: preserved baseline tools/config and E1B thenA1B; finalizer rejects before completed native qualification. Parent remains open; finish OP4, then OP5 preserved design at older checkpoint, SDK/admin/packaging and remaining production work. No benchmark running or stop request.

2026-11-06T16:42:00Z: Parallel full-model verification ACCEPTED; packet /mnt/nvme1/axiom-production-continuation-20261104/parallel-verification-v1. assessment-parallel-raw-1b-v1.json accepted_parallel_verifier=true. Both complete 1.5B-key models, exact 500M writes, deletion/reopen, raw physical pre/post discard, empty pool and restored permissions/core pattern PASS. Service axiom-ycsb-eval-relational-parallel-verify-raw-1b-v1-20261106.service inactive/MainPID0/exit0; no stop request. First/reopened scans 363.198503/363.052318s versus same-engine serial 1368.721194/1356.340860s (~73% shorter); native lifecycle 1908.595962 versus3911.949227s (-51.211%); peak RSS5237800 versus5257472KiB (-0.374%); worst1000-write batch50.756055 versus50.731376ms. Same engine/configuration; eight independent half-open ranges share one snapshot, complete-keyspace coverage and exact values, bounded per-worker metadata, drain-before-release on errors. Avoided verifier string copies also contribute; not an isolated worker-scaling or engine-throughput claim. Release/ASan/TSan verifier fixtures, negative protocol checks and raw8M fixture PASS. Earlier intermittent abort, A query-FPR and E variation caveats remain open.

OP4-v17 reviewed overlay NOW APPLIED after acceptance, capture /mnt/nvme1/axiom-production-continuation-20261104/op4-v17-current-v1/capture.json APPLIED_NOT_YET_QUALIFIED. Frozen source merges accepted import/scan/verifier with completion identity, layout publication, cooperative routing dispatch and cache-close failure handling; no configuration changes. Accepted parallel runner and validation helpers also installed. Next executable action: archive/verify only identified inactive completed /tmp test fixtures to recover uid quota, then qualify-op4-v17-current-v1.py (Release/ASan/TSan focused plus retained native gates). No representative benchmark running. Do not repeat completed full-model lifecycle without a new question. Follow OP4 qualification with established 1B E then A performance checks, then OP5 ownership and remaining SDK/admin/shell/packaging, recovery/fuzz/upgrade/soak and broader production/evaluation work. Parent objective OPEN; CI is not a prerequisite.

2026-11-06T16:34:25.248798+00:00: Parallel verification FIRST full1.5B model PASS in 363.198503076s versus serial1368.721193958s (-73.464%). Artifact parallel-verification-v1/assessment-first-model-partial-v1.json. Same full1B serviceMainPID1892843/native1892910, invocation7bca0eb156f04cdea86e3295a1052b15; no stop request. Raw-pool reopen0.914724s and destination reopen16.6981s; SECOND full1.5Bmodel ACTIVE since about16:33:38Z. Writer500Mcomplete, maxbatch50.756055ms versus50.731376ms, p50/p99bounds256us/1024us unchanged. Import315.304s, maintenance44.2744s. Firstmodel had fast opening and slower final range; report complete6min3s result, not early throughput projection. Final acceptance/resources/resets pending.

Continue40–50s monitoring progress-parallel-raw-v1.py 1b. After fullstatusPASS and serviceinactive: compare-parallel-raw-v1.py measure-parallel-raw-1b-v1, inspect resources, then assess-parallel-raw-1b-v1.py. This finalizer is prepared/unexecuted; preserves separate full-run core restoration receipt. Original full serial control remains reused. Next production controllers PREPARED/UNEXECUTED at root prepare-op4-v17-current-v1.py and qualify-op4-v17-current-v1.py; capture refuses execution before accepted parallel assessment. Reviewed OP4overlay patch24a24c1c applies cleanly to current live files (read-only check); all four new fixtures and patch read. Capture uses qualified scan-v2 fullsource + qualified parallel5files + exact accepted runner helpers + reviewedOP4hunks, preserves unrelated live files and checks current hashes before installing. Qualification preserves native-v16r5 config/env, new4tests plus retainedfocused, then fullRelease/ASan and nativeTSan with explicit existing externalRPC/Go exclusions retained as incomplete. Scripts parsed only; inspect required tests/targets at actual configuration. Do not mutate active/frozen inputs or start heavywork before benchmark cleanup. After verifier acceptance execute these and continue parent production; do not stop here.

2026-11-06T16:07:54.835697+00:00: Parallel verifier raw fixture COMPLETE/PASS, serviceinactive/MainPID0/exit0, full physical resets/permission restoration/core-pattern restoration PASS. assessment-parallel-raw-fixture-v1.json qualifies representative execution. Both full12Mmodels1.57251s/1.59781s versus9.5194s/9.38116s (-83.48%/-82.97%); native14.758814s versus30.242555s (-51.20%); RSS635712 versus666276KiB (-4.59%); raw occupancy identical. Small fixture does not establish representative performance.

Full1B+500M candidate ACTIVE since16:07:39Z: axiom-ycsb-eval-relational-parallel-verify-raw-1b-v1-20261106.service MainPID1892843/ticks439166102/invocation7bca0eb156f04cdea86e3295a1052b15. Packet parallel-verification-v1/measure-parallel-raw-1b-v1; tracking-parallel-raw-1b-v1/tracked-service.status; no stop request. Same plan9d2bc97f1a9c36292a87899d12e9786edff264da73526087f6a80e8d2cabc59e and frozen source-v1, exact same scan-v2 engine archives; candidate explicitly8verificationworkers versus reused serial control scan-buffer-fill-v2/measure-scan-raw-1b-v3/candidate. All engine/writer/settings unchanged. Monitor40–50s using progress-parallel-raw-v1.py 1b; finish complete lifecycle/resets, compare-parallel-raw-v1.py measure-parallel-raw-1b-v1, preserve new core restoration receipt and final assessment. Then apply staged OP4-v17 onto current engine and qualify; continue production plan. Do not stop after verifier. No heavy work or sealed input changes during measurement. Earlier abort/FPR/E caveats and parent production objective remain open.

2026-11-06T16:05:59.531980+00:00: Parallel verification is now the explicitly authorized next task, followed by the rest of the production plan (OP4-v17 first). The engine remains the qualified scan-v2 implementation. New bench/parallel_model_verify.h partitions the ENTIRE keyspace across eight independent iterators under one shared snapshot, bounded O(workers) verifier metadata, exact byte model, complete range exhaustion and join-before-release on all errors. Tests include held-worker independence, concurrent-mutation snapshot consistency, boundary/gap extras, missing/wrong values, worker failure and reopen. Release/ASan/TSan PASS; parallel-verification-v1/qualification-v1.json and harness-v1-release/status.json PASS. No engine or allocator/resource policy changes, no new A/E rerun required for a harness-only change.

Raw fixture ACTIVE: axiom-ycsb-eval-relational-parallel-verify-raw-fixture-v1-20261106.service MainPID1890974/ticks439153117/invocation61725eb69f0f40dab02ee2049a6d32d7, launched16:05:29Z. Packet parallel-verification-v1/fixture-parallel-raw-8m-v1; tracking-parallel-raw-fixture-v1/tracked-service.status; no stop request. Frozen plan9d2bc97f1a9c36292a87899d12e9786edff264da73526087f6a80e8d2cabc59e. Both8M+4M arms, same engine/profile, serial versus explicit8worker verification. Preflight10checksPASS including historical fullcontrol seals, identical libraries and rejection of protocol drift. Complete physical rawNVMe2 pre/post discard, original2TiB capacity, all artifactsNVMe1. Exact-path core forwarding temporarily active for new candidate; service ExecStopPost restores original pattern and per-run restoration receipt must be retained.

Next executable actions: monitor every40–50seconds with parallel-verification-v1/progress-parallel-raw-v1.py fixture; after statusPASS and serviceinactive run assess-parallel-raw-fixture-v1.py, then submit-parallel-raw-v1.py 1b. Reuse accepted scan-buffer-fill-v2/measure-scan-raw-1b-v3/candidate as historical SERIAL control; do not rerun it. Full1B+500M candidate must finish both full1.5Bmodels, source checks, maintenance/reopen/closes and resets; compare-parallel-raw-v1.py measure-parallel-raw-1b-v1. Keep RSS and lifecycle comparisons explicit; this is verifier-protocol improvement, not a new engine speedup. After acceptance, immediately rebase/qualify staged OP4-v17 then continue OP5 and remaining production work. Parent objective remains OPEN; prior intermittentSIGABRT, variableA-FPR/Econtrol and broader production gates remain unresolved. No heavy build/test/archive during measured runs. Preserve frozen/executed artifacts.

2026-11-06T14:33:24.929221+00:00: Scan-v2 representative acceptance COMPLETE, with caveats retained. Full raw packet scan-buffer-fill-v2/measure-scan-raw-1b-v3/status.json PASS; exact service axiom-ycsb-eval-relational-scan-buffer-raw-1b-v3-20261106.service inactive/MainPID0/ExecMainStatus0. Historical main1842212/ticks438185454/native1842294/invocationc79a395e05db474eab90d4152e5ade3d; no active run or stop request remains. Complete physical NVMe2 post-reset/empty logical pool and permissions PASS. Original kernel core pattern restored; native-core-capture-v1/run-1b-v3-restoration.json preserved. The installed exact-path helper is inactive. No crash occurred; this does not resolve earlier intermittent source-load SIGABRT.

Immutable final assessment scan-buffer-fill-v2/assessment-scan-raw-1b-v3.json SHA c0c15af23fb2b0b7d8115d047d74baf35484596f40695f06b05a23a01892afaf, state VERIFIED_SCAN_IMPROVEMENT_AND_IMPORT_STALL_FIX_RETAINED_WITH_CAVEATS. Comparison measure-scan-raw-1b-v3-comparison-raw-v1.json and execution log preserved. Both full1.5B models PASS:1368.721194s/1356.340860s versus1752.073604s/1725.702380s (-21.880%/-21.404%). Native3911.949227s versus4737.389581s (-17.424%); primary363.019218s versus370.260431s (-1.956%). All500M writes, worst1000-writebatch50.731376ms versus51.102365ms; p50/p99 histogram bounds256us/1024us unchanged. Source deletion/state/reopen, actual raw-pool/destination reopen, natural maintenance, identical profile/env and all reset/ownership checks PASS. No fresh full control was run; accepted gate raw1Bv3 candidate reused with seals.

Resource outcomes: wait4RSS5257472 versus5249140KiB (+0.159%); userCPU-4.292%, systemCPU-11.394%, readblocks-9.882%, writeblocks-10.362%, rawpeakoccupied600330731520 versus604619407360B (-0.709%). Quiescent/reopened physical routes1.5B, zero reclamation/obsolete-file errors. Routing BPE excluding fences10.714538496/10.67960704 versus10.69695232/10.4091956053; preserve observed variation, not identical routing memory or point-FPR claim. Post-second-model maintenance0.826845s versus65.203708s varies within same maintenance policy, so not every saved lifecycle second is isolated to paired reads. Destination reopen16.893036s versus16.500453s. Scans still substantial at22.5minutes; improvement does not eliminate full model cost.

Scan-v2 live src/database_scan.cpp, tests/test_scan_buffer_fill.cpp and CMakeLists.txt exactly match qualified frozen source; all96 focused checks, both negative controls, 1B EthenA and8M/4M raw fixture PASS. A/E assessment retains E+3.005% versus original gate but-4.162% versus faster repeated old-gate control; A+1.254%, tail/reopen/cleanup variations, candidate A queryFPR0.064904 versus0.05 configured target and variable prior A observations. Broad scan-v1 performance rejected; no long raw validation for it. V2 runner first failed only old report-root allowlist before device access; v3 runner changes only that path. Native remains v2. Preserve all failed/frozen artifacts. No configuration tuning or TRLMap algorithm/contract change.

Current import-stall and paired-buffer scan implementation/qualification scope is verified. docs/production/ingest.md records mechanism, accepted results, caveats and focused-fixture versus final-full-model testing. Do not repeat these completed full models without a new concrete correctness/performance question. Parent production/evaluation is NOT complete: prior intermittent SIGABRT, E/FPR variation and broader production gates remain open. Next production implementation action is the previously staged OP4-v17 error-surface overlay, still unapplied, followed by OP5 ownership and SDK/admin/shell/packaging, then remaining crash/model/fuzz/upgrade/performance/soak/replication work in the established plan. No OP4 mutation, new optimization, benchmark or background continuation was launched here. Native-v16r5 full qualification context unchanged: Release348/ASan348, TSan345/346 with Go launcher dependency blocked; CI is not a prerequisite to the independent implementation work. Preserve existing user execution order and configuration.

2026-11-06T14:07:32.605822+00:00: First full1.5B model PASSED in 1368.721193958s versus gate 1752.073603717s (-21.880%). Artifact scan-buffer-fill-v2/assessment-first-scan-partial-v3.json. Source1B range deletion0.0360225s and Flush0.0185079s passed; actual raw-pool reopen0.827163s, destination reopen16.893s. Second full1.5B model underway about14:07:00Z. Peak sampled RSS so far5259040KiB, not final wait4 high-water. Still same service/MainPID1842212/native1842294/plan/source, no stop request. Six-minute import stall remained fixed, worstbatch50.731376ms and primary363.019218s.

Continue40-50s monitoring via progress-scan-raw-v3.py 1b. Finish second model, reopened source check, maintenance/closes/fullphysical raw reset/permission restore and core-pattern restoration, then compare-scan-raw-lifecycles-v2.py measure-scan-raw-1b-v3. Preserve new full-run restoration receipt and write final NEW assessment only after complete PASS. Do not extrapolate early155MB/s rate: scan tail was slower and total measured reduction is21.88%. Full scan remains a substantial operation; this is one final candidate lifecycle, not a requirement after every small test. No heavy work or sealed input edits. Earlier abort/FPR and E caveats/production parent remain open.

2026-11-06T13:45:10.981710+00:00: Full scan candidate v3 import/writes/maintenance COMPLETE. All500M writes; worst1000-write batch50.731376ms versus accepted gate51.102365ms; p50/p99 histogram bounds unchanged256us/1024us. Import317.991559s, natural maintenance44.315203s, primary warmup+writes+import+Flush+maintenance 363.019217807s versus 370.260430901s (-1.956%). Partial artifact scan-buffer-fill-v2/assessment-import-partial-v3.json. Load340.993s and export451.246s near gate340.962/449.833s.

First full1.5B model underway since about13:43:52Z. Same tracked full-run unit axiom-ycsb-eval-relational-scan-buffer-raw-1b-v3-20261106.service MainPID1842212/ticks438185454, native1842294, invocationc79a395e05db474eab90d4152e5ade3d; no stop request. Native identity retained in packet. Final scan speedup/correctness/reopen/resources/reset pending. Monitor40-50s with progress-scan-raw-v3.py 1b. Finish both full models, source deletion/state checks, actual pool/destination reopen, full raw reset/permissions and exact core-pattern restoration; then compare-scan-raw-lifecycles-v2.py measure-scan-raw-1b-v3 and NEW assessment. Preserve full-run restoration receipt. No heavy work or sealed-input edits. Parent scan/evaluation/production and prior abort/FPR/E caveats remain open; six-minute write stall independently fixed and now retained in this candidate so far.

2026-11-06T13:24:41.202263+00:00: Raw scan fixture v3 COMPLETE/PASS, service inactive/MainPID0/exit0, full models/reopen/resets/permissions PASS and original core pattern restored; fixture-v3-restoration.json preserved. assessment-scan-raw-fixture-v3.json permits representative run. Candidate scans 9.4746s/9.49589s versus control12.4048s/12.5094s (-23.62%/-24.09%); native29.9787s versus36.3208s (-17.46%); RSS675824 versus721764KiB (-6.36%); raw occupancy identical; primary3.69997s versus3.71665s. Worst1000-write batch5.912ms versus5.108ms, p50/p99 histogram bounds unchanged. Small fixture does not establish 1B performance.

Full candidate ACTUALLY LAUNCHED13:24:12Z: axiom-ycsb-eval-relational-scan-buffer-raw-1b-v3-20261106.service, MainPID1842212/ticks438185454, invocationc79a395e05db474eab90d4152e5ade3d. Packet scan-buffer-fill-v2/measure-scan-raw-1b-v3, tracking-scan-raw-1b-v3/tracked-service.status, submit-scan-raw-1b-v3.json. No stop request. Same plan1894f927869d0b357e18307840679445cff0d824611bfca1a542749237d70d6b and v2 native; runner v3 report-root correction only. Exact1B source+500M writes, unchanged settings, full physical rawNVMe2 resets. Completed gate raw1Bv3 candidate reused as control with seals; no fresh full control. Core helper /usr/local/sbin/axiom-core-scan-v2 active only for exact new binary; ExecStopPost restoration required and new full-run receipt must be preserved.

Next: monitor progress-scan-raw-v3.py 1b every40-50s, finish full lifecycle, then compare-scan-raw-lifecycles-v2.py measure-scan-raw-1b-v3. Assess both full1.5B scan times, exact writer-batch latency, all fixed-work/end-to-end/resource/routing/cleanup endpoints before accepting scan v2. No heavy builds/tests/archives or sealed-input changes during run. Do not claim scan win from fixture or terminate a viable run prematurely. Import stall already verified fixed separately; earlier intermittent SIGABRT/FPR variation/E caveats/production parent remain open.

2026-11-06T13:22:28.182650+00:00: Raw fixture v2 startup failed before DB access/result creation because copied runner retained old ingest report-root allowlist. Preserve failed tracking/log and raw-runner-path-correction-v1.json. Core pattern restored; fixture-v2-restoration.json retained. No native candidate failure or data touched. New runner-scan-v3 changes exactly that report-root path; engine/binary/config unchanged. New measurement-plan-scan-raw-v3.json SHA 1894f927869d0b357e18307840679445cff0d824611bfca1a542749237d70d6b; seven read-only control-reuse checks PASS.

Replacement raw fixture v3 ACTIVE since 13:21:14Z: axiom-ycsb-eval-relational-scan-buffer-raw-fixture-v3-20261106.service, MainPID1840252/ticks438167585, invocation0a61c2e4f851487ab4d0de7fd02346a3. No stop request. Native control actually running; import and exact4M writes done by13:21:50Z, full12M models pending. Monitor scan-buffer-fill-v2/progress-scan-raw-v3.py fixture. After fixture status PASS/service inactive execute prepared assess-scan-raw-fixture-v3.py; it validates complete models/lifecycle/reset/core restoration and writes assessment-scan-raw-fixture-v3.json. Then submit-scan-raw-v3.py 1b launches prepared full candidate measure-scan-raw-1b-v3, reusing completed gate raw1Bv3 control. New helper still named axiom-core-scan-v2 and scopes exact v2 native binary; ExecStopPost restores original. Preserve fresh restoration copy per run. Native scan source remains v2, all96 checks and A/E qualified; only runner/orchestration is v3. No heavy work during run. Parent scan-performance/earlier abort/FPR variation/production still open; import-stall fix separately verified.

2026-11-06T13:20:01.199519+00:00: Scan v2 A/E complete and assessed. Both 1B arms passed correctness, reopen, full physical raw resets, permissions and all nine comparisons; service inactive, MainPID 0, exit 0. Candidate E 172842 ops/s (+3.005% vs original gate, -4.162% vs fresh old-gate E control), RSS 2224312 KiB (-0.034% vs original). A 1556010 ops/s (+1.254%), RSS 2324312 KiB (-3.884%). A query FPR 0.064904 exceeds configured 0.05 but is within prior available A observations; original gate A metric was suppressed. Retain tail, cleanup, reopen and older E baseline caveats in performance-scan-buffer-v2-ae-v1/assessment-v1.json; no statistical equivalence or long-scan speedup claim. Assessment explicitly permits raw validation.

Fresh raw harness built and capability checked; measurement-plan-scan-raw-v2.json SHA 3923fe19406e7c475c3c24be2ecd6147779ae4fe2ce118b91e4d3754ed84ee1c, all seven historical-control reuse checks PASS. Raw fixture ACTUALLY LAUNCHED at 13:19:15Z: axiom-ycsb-eval-relational-scan-buffer-raw-fixture-v2-20261106.service, MainPID 1840172, ticks 438155712, invocation e668eec4c6594cdc9390a0176a674f82. scan-buffer-fill-v2/fixture-scan-raw-8m-v2/status.json and tracking-scan-raw-fixture-v2/tracked-service.status. No stop request. Both arms 8M+4M exact work; original settings and full physical pre/post reset per arm. Exact new candidate core artifact routing active on NVMe1, ExecStopPost restores original kernel pattern. Preserve per-run restoration receipt. No heavy work or sealed-input changes while measuring.

Next executable action: monitor fixture every 40-50s, verify both full models/reopen/reset/permissions with compare-scan-raw-lifecycles-v2.py load_arm, write NEW assessment-scan-raw-fixture-v2.json. Only after PASS launch already prepared full candidate via submit-scan-raw-v2.py 1b; reuse completed gate raw 1B v3 control, no fresh full control. Complete full candidate lifecycle and compare intended scan effect/resources before accepting scan code. Broad scan v1 performance rejected, no long models run for it. Import stall fix separately verified at 1B (worst 1000-write batch 51.102ms versus prior 380.955s). Slow scan, E/FPR variability, intermittent prior source-load SIGABRT and production/evaluation parent remain open.

2026-11-06T12:49:50.753843+00:00: Scan-v2E/A ACTUALLYLAUNCHED12:49:14Z afterfreshO3buildPASS. Unit axiom-ycsb-eval-static-scan-buffer-v2-ae-v1-20261106.service,MainPID1821075/ticks437975659,invocationb33f544ee28a4ca6bb6f734146689037; packetperformance-scan-buffer-v2-ae-v1/progress.py andsequence-status.json, per-armtracked-service.status. Starterresumeexec39453completedLAUNCHED/reaped0; PID1818586finished. Firstfailedlauncherremainsimmutable,all96nativechecksPASS. No stoprequestapplies. E1B/30M firstthenA1B/1B, fullphysicalpre/postresets,originalsettingsunchanged. No heavybuild/test/archive orsealed-inputeditswhilemeasuring. Monitor40-50s. AfterbotharmsfullPASS+inactive run9compare-*.py scripts,reviewallmetricsincludingFPRandmissingroutevalues,writeNEWassessment-v1.json with explicit proceed_to_raw_validationdecision. Do not assumequalification==performanceacceptance. Rawv2toolsreadybutunexecuted; fullcontrolgate raw1Bv3reuse,raw8Mfixturethen1B/500Monlyifviable. Corehandlerv2preparednotinstalled; originalkernelpatternactive. Importstallverifiedfixed; longscan/performance/FPRvariation/earlierabort/productionparentOPEN.

2026-11-06T12:48:54.723615+00:00: Scan-v2qualification COMPLETE/PASS12:46:55Z,96/96focusedchecks,finalsource/inputsealsPASS; exec16469reaped0. BothnegativecontrolsPASS. FirstA/Elauncher FAILEDfinalize beforeplan/build/launch: finalizerkept relative scan-buffer-fill-v1 directory while requesting qualification-scan-v2.json. Originalstart-scan-ae-v2.py/statusscan-ae-start-v1 andfinalize-plan.py retained;exec46982reaped1. This was orchestrationpathfailure,notengine/testfailure.

VersionedcorrectionEXECUTING: performance-scan-buffer-v2-ae-v1/finalize-plan-v2.py pointsrightdirectory; scan-buffer-fill-v2/start-scan-ae-v2-resume.py,newstatusscan-ae-start-v2/status.json,exec39453,PID1818586/ticks437969136. FinalizationPASS12:48:09Z,plan/toolssealed; freshO3buildACTIVE. Samequalifiednative/source5d7ff4cd9fc840c606cb2125a3f6e2cbd04d97fce0463a6ad1e8c2539804fd92,settings/config/jobs32. No retestingneeded. Newunit axiom-ycsb-eval-static-scan-buffer-v2-ae-v1-20261106.service stillpendinglaunchatthischeckpoint. Monitoractualstate;EthenAfullrawresets,nofurtherheavyworkonmeasurement. After9comparisons,NEWassessmentmustexplicitlydecide proceed_to_raw_validation beforepreparedrawtoolsrun. Parentstallspecificfixverified; scan/E/FPRvariation/abort/productionOPEN.

2026-11-06T12:40:02.566765+00:00: Scan-v2 Release32/32 and ASan/UBSan32/32 COMPLETE/PASS; TSanBUILDactive. SamequalificationPID1761708/ticks437861998/exec16469. StartupPID1762267/ticks437862625/exec46982 stillWAITING_QUALIFICATION at scan-buffer-fill-v2/scan-ae-start-v1/status.json; no v2A/Eserviceyet. Allsource/scriptartifacts executed arefrozen. Source manifest5d7ff4cd9fc840c606cb2125a3f6e2cbd04d97fce0463a6ad1e8c2539804fd92; bothnegativecontrols andsmokePASS. E/Apacketpreparedwith9comparisons, auto finalization/build/EthenA onlyafter96PASS.

V2rawtoolingNOWPREPARED,NOTEXECUTED within scan-buffer-fill-v2: build-harness-scan-v2.py,prepare-scan-raw-plan-v2.py,check-scan-control-reuse-v2.py,prepare-scan-launches-v2.py,track-scan-raw-fixture-v2.py,track-scan-raw-1b-v2.py,progress-scan-raw-v2.py,compare-scan-raw-lifecycles-v2.py andrunner-scan-v2. Source/corequalificationpathsverifiedv2; fullcontrolstill acceptedgate raw1Bv3candidate. Newexplicitgate requires performance-scan-buffer-v2-ae-v1/assessment-v1.json field proceed_to_raw_validation=true in harnessbuild,planpreparation andruntimepreflight, plus bothnegativecontrols. Never set this merelyforcorrectnessPASS. Plannedoutputs fixture-scan-raw-8m-v2 andmeasure-scan-raw-1b-v2; units axiom-ycsb-eval-relational-scan-buffer-raw-fixture-v2-20261106.service and ...-1b-v2-20261106.service. Fullphysicalresets/fixedconfigretained; no rawplan/binary/launchyet. raw-preparation-v2.json recordsAST/seals. axiom-core-scan-v2.py preparedonly fornewexactharnesspath,NOTinstalled/enabled; originalkernelpatternactive. Rawcomparison/acceptanceafterA/E remainsgated. No moreoldEcontrolrepeatloop. Parentstallfixverified,scan/Equality/FPRvariation/abort/productionOPEN.

2026-11-06T12:32:08.542514+00:00: Single unchanged-gate E control COMPLETE/PASS12:25:05Z, unitinactive/MainPID0/exit0.180349ops/s/166.345s, native423.336818s, RSS2157880KiB. Comparedwith scan-v1: controlthroughput+17.6445%, native-6.6733%,RSS-3.4305%. ControlFPR0.060514 exceedsconfigured0.05target, versus scan-v1 0.039395; do not callqualityequivalent. Runs/scan2.86971,decodedpages4.64084. BothcomparisonsPASS; immutable performance-gate-e-control-v1/assessment-v1.json rejects scan-v1performance without claiminginternalcause. No more control-repeatloop; scan-v1rawlongmodelSKIPPED.

NEXT CANDIDATE IMPLEMENTED/FROZEN/SMOKEPASS: scan-buffer-fill-v2. source-scan-v2 manifest5d7ff4cd9fc840c606cb2125a3f6e2cbd04d97fce0463a6ad1e8c2539804fd92, three-fileoverlayongate. scan.cppb412479ef4c4e1570abc9e7a0905fa0d9d8e95f8bb8bedba55970a81e82fcd61, test9bb80e5232bed84040b971df671b866bb962ad97b2e4edce82ac383212267157, CMakeunchangedfromscanv1. IssueWave selects template once byexistingpersistentflag: bounded Scan oldplanner; continuingiterator pairedfillonly. No fields/resources/config/TRLMap/lifetimechanges. Fixture adds exactboundedmodel/submission assertion. BothnegativecontrolsPASS: oldgatefailmissingiteratoroverlap; rejectedscanv1failboundedsubmission. Fixedfixture/fullsmokePASS12:30:11Z; exec42884reaped0. Frozenexecutedsources/scriptsneveredit.

Qualification ACTIVE: qualify-scan-v2.py,PID1761708/ticks437861998,exec16469,scan-v2-qualification/status.json;Releasebuildactiveat12:31:40Z;32testsmode,ASan/TSanpending. Sameestablished24jobs/config/env. A/E starter ACTUALLYWAITING: start-scan-ae-v2.py,PID1762267/ticks437862625,exec46982. IMPORTANTstatusdirectory retainedname scan-ae-start-v1 WITHIN scan-buffer-fill-v2; do notlookforscan-ae-start-v2. Newfutureunit axiom-ycsb-eval-static-scan-buffer-v2-ae-v1-20261106.service; NOTlaunchedyet. Prepared packetperformance-scan-buffer-v2-ae-v1,9retainedcomparisons (includingrejectedscanv1 andfreshgateEcontrol),newboundednegativeevidence. After96PASS automaticallyseal/freshO3build/E1BthenA1B. Monitor40-50s. Rawtoolingcurrentlyonlypreparedinoldscan-buffer-fill-v1; STILLNEEDSadaptationtov2andexplicitperformanceviabilitygatebeforelaunch. Oldscancorehandleruninstalled/originalkernelpatternactive. Importforegroundstallverifiedfixed; longscan/E/FPRvariation/earlierabort/productionparentOPEN. Seev2decision-v2.json.

2026-11-06T12:17:51.563739+00:00: Scan A/E COMPLETE/PASS; original sequenceinactive/MainPID0/exit0. All7comparisons executedPASS and scan-buffer-fill-v1/assess-scan-ae-v1.py executed; immutable performance-scan-buffer-v1-ae-v1/assessment-v1.json stateCORRECTNESS_PASS_E_PERFORMANCE_UNRESOLVED. A1B643.179s/1554780ops/s (+1.1739% vs gate), native-0.6558%, peakRSS2342744KiB (-3.1218%). Aload257.945s; cleanup0.482188s. E153300ops/s (-8.6407%), native+3.3928%,RSS+0.4255%; E lower than all7retainedreferences. Bothfullresets/reopen/config/errorsPASS. Do not call scanperformanceaccepted or Edeficitnoise.

ONE UNCHANGED GATE E CONTROL ACTUALLY ACTIVE since12:17:27Z: axiom-ycsb-eval-static-gate-e-control-v1-20261106.service, MainPID1750484/ticks437784972, invocation82b5233e9d6b4d07bd8fa7242e4b4766. Packet performance-gate-e-control-v1; sequence-status.json,progress.py,e1b/tracked-service.status,launch-identity.json. Uses exact retained performance-ingest-gate-v1-ae-v1/build (NO rebuild), oldsource-gate-v1; unchangedE1B/30Mproperties/env/config/rawdevice/fullresets. No stoprequestapplies. Monitor40-50s, noheavywork. AfterPASS/inactive, run compare-original-gate-v1.py and compare-scan-candidate-v1.py in controlpacket, assess throughput, native/cleanup/resources and per-scan source/page work. Selectnextaction per scan-buffer-fill-v1/e-control-decision-v1.json; noautomatic repeatedcontrolloop. Rawlong-model remains ONHOLD untilviabilitydecision; rawtoolingnotexecuted. Importstallalreadyverifiedfixed; scan/E/abort/productionparentOPEN. docs/production/ingest.md nowdocumentsverifiedgate/rawresult andcaveats; gitdiffcheckPASS, activeplanhasno live-worktreeinputs.

2026-11-06T12:08:45.612535+00:00: Scan candidate E1B COMPLETE/PASS (reopen/cleanup/resets/errors/configuration), but performance NOT ACCEPTED:153300ops/s vs gate167799 (-8.6407%); fullnative453.6075 vs438.7224s (+3.3928%); RSS2234536 vs2225068KiB (+0.4255%). Scanavg615.89 vs555.46us, max434372.61 vs1345323.01us. Runs/scan3.63261 vs2.91617 (+24.57%), decodedpages5.42432 vs4.65269 (+16.58%); read-minus-decoded0.21822 vs0.21976, so extra unused prefetch is not supported by these counters. Cause of layout/work difference remainsunestablished. assessment-e-partial-v1.json retained under scan-buffer-fill-v1.

A ACTIVE in same sequence unit/MainPID1730730/ticks437638557. Loaded1B at3.8768M/s; at12:08:18Z completed251836737/1B mixedops,160s. No stoprequest. Continue40-50smonitoring; noheavywork. AfterfullA/reset/inactivestate, execute7AEcomparison scripts then prepared scan-buffer-fill-v1/assess-scan-ae-v1.py. Rawlong-model run ON HOLD pending E performance assessment. New decision e-control-decision-v1.json and prepare-e-control-v1.py PREPARED ONLY: exactly one E1B/30M control reusing unchanged prior gate binary/build, sameconfig/fullresets; no rebuild, A repeat or longmodel. Discriminates reproducible scan-specific deficit from contemporaneous old-binary slowdown/live-run work variation. If oldgate remainsfaster or inconclusive, keepcandidateunaccepted and constrain/redesign beforelongmodel; no repeated-controlloop. User informed. Raw8M/fulltools remainprepared, notexecuted. Originalkernelcorepattern stillactive; newscopedhandlernotinstalled. Importstallverifiedfixed; scan/E/abort/productionparentOPEN.

2026-11-06T11:53:40.361718+00:00: Scan E/A sequence ACTUALLY LAUNCHED11:53:03Z after all96focusedtestsPASS and freshO3buildPASS. Unit axiom-ycsb-eval-static-scan-buffer-v1-ae-v1-20261106.service, MainPID1730730/ticks437638557, invocation1b8f992100014c4baf7d875c2a4f0fa2. Starter PID1696472 completedLAUNCHED; exec65815 reaped0. Packet performance-scan-buffer-v1-ae-v1; sequence-status.json and progress.py, per-arm tracked-service.status forexactidentity. NOstoprequestapplies. E1B/30M first, thencompletephysicalreset,A1B/1B; unchanged configuration/env/properties/rawNVMe2/2TiB. Build ycsbSHA c624d8ecd7d2638bdc1121a9b51d518ad0432d7d002d58f9e52f2cbc8a09887d, formatter712699cc2fbab6a6f82e16db63890f9384afdf0bf85b20f5d2e4c3504de90245. No heavy builds/tests/archives or sealed-input edits during measurement;40-50sprogressupdates. Aftercomplete run7preparedcomparison scripts and NEW assessment before preparedraw8M/full1Bfollowup. Stallfixverified; scanperformancecandidateunmeasured, parentOPEN.

2026-11-06T11:52:23.386167+00:00: Scan qualification COMPLETE/PASS11:51:57Z:32/32Release,32/32ASan/UBSan,32/32TSan; final input/source sealsPASS, qualification-scan-v1.json. Same frozen source manifest1de0c5077475287d3b547d1a797cbbd8f4b5c574453cc50afd7403e5990429cc. Old-core negative control alsoPASS (expected specific failed dependency assertion). Qualification PID1670786 finished; exec19456 reaped. This establishes correctness/dependency coverage, not speedup.

Actual A/E starter PID1696472/ticks437570224/exec65815 advanced fromwaiting toBUILD11:51:58Z; finalizerPASS, plan/tools nowsealed. Do not edit those files. Fresh verified O3 build uses unchanged reference/args/jobs32; it will launch E1B/30M thenA1B/1B, fullphysicalpre/postresets, unit axiom-ycsb-eval-static-scan-buffer-v1-ae-v1-20261106.service. Once running no heavy builds/tests/archives. Monitor40-50s; afterward7comparisons and NEW assessment before preparedrawfollowup. Scoped core handler axiom-core-scan-v1.py preparedonly, NOTinstalled/enabled; originalkernelpattern remainsactive. Rawfixture/fullnotlaunched. Importstall alreadyverifiedfixed; slowiterator/performanceacceptance/earlierabort/productionparent OPEN.

2026-11-06T11:50:02.923311+00:00: User asked whether the stall is gone. Answered YES for verified 1B/500M import test: worst 1000-write batch 380.955s -> 51.102ms, versus original control 50.528ms; all500M writes and both1.5B models/reopen/resets PASS. This does not claim that long scans or broader production work are done. Continue authorized scan work; no stop request.

Scan qualification remains ACTIVE: PID1670786/ticks437531293, exec19456. Release32/32 and ASan/UBSan32/32 PASS; TSan built and first3 tests PASS, small-cache variant active. Normal scan passed under TSan; instrumentation increases runtime (Release8.68s). No inferred hang. Actual A/E starter launched11:41:40Z: PID1696472/ticks437570224, exec65815, scan-ae-start-v1/status.json WAITING_QUALIFICATION. It will seal/build/launch E1B thenA1B only after all96 PASS. Future unit axiom-ycsb-eval-static-scan-buffer-v1-ae-v1-20261106.service; no service launched yet.

Raw scan tooling PREPARED ONLY under scan-buffer-fill-v1: unchanged raw harness build linked to fresh scan-v1-smoke/build core; runner-scan-v1 copies validated runtime with exact32-test qualification gate; prepare-scan-raw-plan-v1.py explicitly reuses completed measure-gate-raw-1b-v3/candidate, not original preoptimization control. check-scan-control-reuse-v1.py, prepare-scan-launches-v1.py, track-scan-raw-fixture-v1.py, track-scan-raw-1b-v1.py, progress-scan-raw-v1.py and compare-scan-raw-lifecycles-v1.py prepared/AST PASS. No raw plan, binary or launch yet; raw-preparation-v1.json records scope. Next finish qualification/A-E, interpret7 retained-reference comparisons, build raw harness, validate control reuse,8M raw fixture then1B/500M full candidate. Keep fixed settings/completephysicalresets and no heavy work during measurements. Prepare scoped core-artifact routing for new binary before full raw run; original kernel pattern currently restored. Prior SIGABRT and E caveats remain open. Parent production/evaluation OPEN.

2026-11-06T11:40:52.106381+00:00: User asked whether half-hour reopen checks are needed after every test. Answered NO: actual pool/destination reopen0.96/16.5s; ~29min stages were exhaustive1.5B model scans. Continuing exhaustive scans on already rejected stall candidates wasted time. Working requirement: use focused small correctness/recovery fixtures for iteration; reserve full-scale model/reopen acceptance for a viable final candidate. Do not keep long verification running after an established rejection solely to finish a failed experiment; preserve rejection evidence and exact tracked-stop safeguards. No weakening of final correctness or representative settings; no blanket repeated large rerun campaign. User then asked whether stall is gone: answered YES for measured billion-record case (381s->51ms max batch, all500M writes and both1.5B models/reopenPASS). Questions did not stop continuing scan work.

Scan smoke and old-core negative control COMPLETE/PASS11:34:27Z; exec65877 reaped0. New fixture0.84s; old core failed specifically second independent slab read waited for first refill. Qualification ACTIVE via qualify-scan-v1.py, PID1670786/startticks437531293, exec19456. Release32/32PASS11:37:21Z (~37s tests after build); ASan BUILD active since11:37:25; TSan pending. source-scan-v1 frozen manifest1de0c5077475287d3b547d1a797cbbd8f4b5c574453cc50afd7403e5990429cc unchanged. Never edit executed source/scripts/reports. Next finish modes; fix actual failures with new version if needed.

Prepared only: ../performance-scan-buffer-v1-ae-v1 packet copied validated gate tools; new finalize-plan.py, sequence.py, progress.py,7 retained-reference comparison scripts,build-command.json,preparation.json. start-scan-ae-v1.py under scan-buffer-fill-v1 created/ASTchecked, NOT EXECUTED. Future unit axiom-ycsb-eval-static-scan-buffer-v1-ae-v1-20261106.service, E1B thenA1B, unchanged baseline property/env/config,32 buildjobs,fullphysical pre/postresets. Plan/tools seals/build/launch do not yet exist; finalizer refuses until qualification aggregatePASS. After qualifying, execute prepared launcher, monitor and assess E/A before representative scan validation. No needless repetition of accepted gate raw run. Earlier abort and E caveats remain open; gate corepattern restoration alreadyverified. Parent production/evaluation OPEN.

2026-11-06T11:34:32.353718+00:00: Gate raw1B v3 COMPLETE/PASS; both full1.5B models, exact500M writes, source-delete/reopen/state, actual raw pool/destination reopen, full physical pre/post resets and permissions PASS. Unit axiom-ycsb-eval-relational-ingest-gate-raw-1b-v3-20261106.service inactive/MainPID0/exit0. Native1614697 finished; old Main1614633 inactive. Original kernel core_pattern restored, NEW native-core-capture-v1/run-v3-restoration.json PASS/fresh. No stop request was issued. Comparison+assessment executed PASS; reports measure-gate-raw-1b-v3-comparison-raw-v1.json and assessment-gate-raw-1b-v3.json (state VERIFIED_IMPORT_STALL_REDUCTION_WITH_OPEN_CAVEATS).

Verified foreground result: max completed1000-writebatch51.102365ms vs original control50.527731ms, prior rejected copy380.955363s and group157.695070s; p50<=256us unchanged, p99 bound<=1024us vs<=512us retained as caveat. Primary370.260431s vs1153.243432s (-67.894%); fullnative4737.389581s vs5251.686134s (-9.793%); peakRSS5249140 vs5306560KiB (-1.082%); userCPU-9.366%,sys-15.554%. Read/write blocks+11.406/+12.306%; rawpeak604619407360 vs600273059840B (+0.724%). Quiescent/reopened routing1.5B entries, BPE10.69695232/10.409195605 excluding fences, zero reclamation/obsolete bytes. First/second full models1752.073604/1725.702380s: slow iterator remains unresolved. Reopen pool0.961633s,dest16.5005s; post-secondscan maintenance65.2037s. This successful run does not resolve earlier intermittent SIGABRT. Gate A/E Ethroughput/tail caveats remain. Parent production/evaluation OPEN, specific multi-minute foreground stall reduction now verified.

NEXT SCAN CANDIDATE ACTIVE BUILD: artifacts ../scan-buffer-fill-v1. freeze-scan-v1.py COMPLETE11:33:15Z, frozen source-scan-v1 manifest1de0c5077475287d3b547d1a797cbbd8f4b5c574453cc50afd7403e5990429cc. Exactly3-file overlay on qualified gate: src/database_scan.cpp815fe1ca987f0d5d89c6dceb6dee6559de6fc664a390bfdc4612c45ea42f01ea; new tests/test_scan_buffer_fill.cppbfebd364a30a10df28a10804ac9f468ffdaf1f8b499494abeaabfdfa666d83fe; CMakeLists9e2dc77211604b4a2c967cb150fa956f2c3b3c525613899375278b9f9a947748. Frozen executed source/tools must never be edited; new versions for failures/fixes.

check-scan-v1.py running since11:33:18Z, PID1667986/startticks437520050, execsession65877; tracking-check-scan-v1.json. ConfigurePASS; fresh Releasecore+test BUILD in scan-v1-smoke/build. Same native-v16r5 config/env/24buildjobs and benchmarklock. It next links identical new fixture against qualified old gate core, requires exact serial-read failure, then runs fixed fixture. Candidate UNQUALIFIED. New test covers held physical submission, full aligned/unaligned and straddling20KB models, deferred corrupt-page prefix, seeks/directions, shutdown/reopen. No new data slabs/workers/cache/routing knobs; two existing slabs fill together only after a full forward group is consumed; no cross-call pending I/O. See decision-v1.json. If failure preserve packet, inspect actual failure, new source/script version. After smoke/negative PASS run prepared qualify-scan-v1.py (32 focused tests/mode, Release reuses this fresh smoke build; ASan/TSan fresh). Then unchanged1B E followedbyA FIRST, before raw fixture/fullscan comparison using retained suitable control. A/E/raw tooling still TO PREPARE. Do not insert a diagnostic/rerun campaign. Continue40–50s updates and carry parent scope.

2026-11-06T11:02:17.405453+00:00: Gate raw1B v3 first full1.5B model PASSED in1752.073604s (29m12s); source1B range deletion0.036273s and source Flush0.018986s complete at11:01:32Z. Same tracked unit/MainPID1614633/native1614697, no stop request; remaining source maintenance, close/reopen, second full1.5B model, final source check and full raw reset/permissions/core-pattern restoration. Import/writer primary measurements unchanged (worst batch51.102365ms, primary370.260431s); final acceptance still PENDING. Continue40–50s monitoring.

Prepared (not executed) ingest-compaction-performance-v1/assess-gate-raw-1b-v3.py runs AFTER compare-gate-raw-lifecycles-v2.py measure-gate-raw-1b-v3. It checks complete lifecycle, serviceinactive, original kernel core pattern and fresh restorationreceipt, then NEW assessment. Scan prep is complete: scan-buffer-fill-v1/freeze-scan-v1.py -> check-scan-v1.py (fresh Release smoke + same new fixture linked against qualified old gate core) -> qualify-scan-v1.py (32 tests/mode; Release reuses that fresh smoke core, ASan/TSan fresh). Three scripts AST PASS only; all native scan draft UNCOMPILED/UNTESTED. No script launched. Freeze refuses until gate full PASS/accepted assessment and benchmarklock available. Only live CMake change versus frozen gate is the new scan_buffer_fill registration, verified. Final A/E priority and raw configuration/reset rules remain. Earlier abort/E caveats/slow iterator/production OPEN.

2026-11-06T10:48:53.474307+00:00: Gate raw1B v3 remains ACTIVE, first full1.5B model underway since10:32:20Z; no stop request. Foreground worst completed1000-writebatch51.102365ms and primary370.260431s saved in gate-performance-partial-v2.json. Quiescent route count1.5B, BPE10.69695232 excluding fences, zero reclamation errors/obsolete bytes. Final correctness/reopen/resource/reset acceptance PENDING.

Separate SOURCE PREPARATION ONLY for the already-open slow scan issue: docs in artifact ../scan-buffer-fill-v1/decision-v1.json. Live src/database_scan.cpp drafts paired reads into both existing slabs after a full forward group is consumed; no extra data slab, worker, configured depth, cache or TRLMap changes. Preserve borrowed fields before overwrite, and only demanded request failure invalidates current read; speculative suffix failure is checked at its boundary. New tests/test_scan_buffer_fill.cpp and CMake registration draft actual paired-submit hold/negative-control, exact aligned/unaligned and large-value models, valid-prefix corruption, seeks/direction, shutdown/reopen. UNCOMPILED/UNTESTED. Live source was byte-identical to frozen gate before draft; active sealed plan has no live-worktree inputs. No measured input modified and no native build/test/archive ran.

Prepared freeze-scan-v1.py and qualify-scan-v1.py in that artifact directory; AST only PASS. Freeze requires active raw state PASS plus final assessment and acquires benchmark lock. Fresh modes use exact native-v16r5 configuration/environment;32 focused tests per mode, targets mapped explicitly for variants. Still need smoke/negative-control tooling, static review and then freeze/build ONLY AFTER current gate full lifecycle/comparison/assessment/reset/core-pattern restoration. Never substitute scan prep for finishing gate acceptance. Temporary exact-harness core handler still active, ExecStopPost restores; verify receipt. Intermittent abort/E caveats/slow iterator/production remain open.

2026-11-06T10:33:40.358568+00:00: Gate raw 1B v3 import and all 500M writes completed. Worst completed 1000-write batch 51.102365ms versus control 50.527731ms, previous copy 380.955363s and group 157.695070s. Histogram p50 <=256us unchanged; p99 <=1024us versus control <=512us. Import 325.260075s; natural maintenance 44.292318s; fixed warmup+writes+import+Flush+maintenance 370.260431s versus 1153.243432s (-67.894%). Foreground stall reduction measured, NOT final acceptance. Use gate-performance-partial-v2.json (v1 has an invalid inferred last-write-time field; direct timings unchanged).

Same active unit axiom-ycsb-eval-relational-ingest-gate-raw-1b-v3-20261106.service, MainPID1614633/ticks437035802, invocation696e7a0c78e54cc5ab81ee55870b2687, native1614697/ticks437038080. First full 1.5B model began about10:32:20Z. Finish both complete models, source checks/deletion, actual raw-pool/destination reopen, reset/permissions, then compare-gate-raw-lifecycles-v2.py measure-gate-raw-1b-v3 and NEW final assessment including batch latency and resource bounds. No stop request applies. No heavy work or frozen input edits during measurement. Report every40–50s. Temporary kernel core handler remains active with exact-unit ExecStopPost restoration; verify original pattern restored and preserve NEW run-v3 restoration receipt on exit. Intermittent SIGABRT remains unresolved; E performance/tail caveats and slow public iterator remain open, as do production/evaluation parent objectives.

2026-11-06T10:13:10.173274+00:00: Crash-onlydiagnosticv2 full1Bloadcompletedwithoutabort; declaredloadendpointstopviaexactguard, WINDOW_ENDED/reset+permissionsPASS10:08:02Z, exec39512reaped0. PriorGDBload343salsonoabort. These areinconclusiveforintermittentSIGABRT,notperformance. No rootcause/fixclaim.

Corecapture repairedasartifactroutingONLY: root-owned /usr/local/sbin/axiom-core-v1 forwards originalapport/args; setsAPPORT_COREDUMP_DIR to ingest-compaction-performance-v1/native-core-capture-v1/cores ONLYforUID1000 andexactharness-gate-v2/probeexecutables. DirectprobePASS; immutableprobe-restoration.json saved. /proc/sys/kernel/core_pattern currentlytemporarilyrouteshelper; originalpattern in native-core-capture-v1/status.json. User-unitExecStopPost sudohelper --restore restoresoriginalonexit; MUSTverifyandpreservelaterrestorationreceipt. Allotherprocesses retainoriginalapportbehavior. Noengine/environment/configchange. Corefiles/logs onnvme1,neverrawnvme2.

FULL1B/500M replacementv3 ACTIVE: axiom-ycsb-eval-relational-ingest-gate-raw-1b-v3-20261106.service MainPID1614633/ticks437035802, invocation696e7a0c78e54cc5ab81ee55870b2687. Samefrozenplan b8d64883718a363083bb039d1083a8bc86c5622c1de5e16163fffeee4323f5ef,runner-gate-v2,harness-gate-v2SHA91157200f1a1b44eb9efb3b61511a6ef3b2983a403f4100680bcdaf69ab96d3b,fixturev2PASS,controlreused. NoGDB/preload. Tracking tracking-gate-raw-1b-v3/tracked-service.status; result measure-gate-raw-1b-v3/status.json; submit-gate-raw-1b-v3.json includesexactlaunch+capture/restorationhook. progress-gate-raw-v3.py 1b. NO stoprequestapplies. Monitor40–50s; ifabortrecursinspectretainednativecorebeforeanotherlaunch. Otherwisefinishoriginalfullimport/write/maintenance/models/reopen/reset acceptance. Compareusing compare-gate-raw-lifecycles-v2.py measure-gate-raw-1b-v3; newassessmentinclmaxcompletedbatch. Parentstall/unresolvedabort/Eperformancecaveat/slowiterator/productionOPEN. Noheavyworkduringmeasurement.

2026-11-06T10:03:11.673233+00:00: GDBdiagnosticv1 endedatdeclared450s viaexactguard (assistantdeadline,notuserstop),WINDOW_ENDED/fullphysicalreset+permissionsPASS10:01:11Z; exec40402reaped0. Full1Bload343s,noabort; nofailurestack/noresolution. Service1600347inactive. Do nottreatasvalidperformance.

Crash-onlydiagnosticv2 ACTIVE: unit axiom-ycsb-eval-relational-ingest-gate-abort-diag-v2-20261106.service MainPID1607458/ticks436972394,invocationbc0f54558bf2445a955d74ef4335ad9b,started10:02:02Z,native1607516 (ticksinstatus). diagnose-gate-abort-v2.py usesSAMEfailedharness-gate-v2binary/profile/1Bargv withpreviousabort-trace-v1.so LD_PRELOAD andnewtracepath; noGDB. Diagnostic-onlyLimitCORE0 avoidsfailedOSdump; tracecapturesactualSIGABRTcallerstack. Watcherwatch-gate-abort-diag-v2.py exec39512 stopsviaexactguard afterloadcompletionor450s(noabort),orletsabortcapturecleanupfinish. Filesdiagnose-gate-abort-v2/status.json,tracked-service.status,native.log,abort-stack.log. Fullphysicalpre/postresets/permissions. No userstoprequest. Nextinspectcapturedstack+ownershipandfixspecificrootcause; no blindrepresentativererun. Ifwindowdoesnotreproduce,recordinconclusiveandselecttargetednextevidence. Parentimportstall/Eperformancecaveat/slowiterator/earlierabort/productionOPEN; report40–50s.

2026-11-06T09:55:00.253286+00:00: Full gate raw1B-v2 FAILED withSIGABRT(exit-6) during sourceLOAD~74s, beforeimport/writerwork. No validity/latency result. Post-run fullphysicaldiscard/empty2TiBformat/permissionsPASS09:50:01Z, unitfailed/MainPID0. OSapport attemptedcoredump but abortedwrite anddeletedfile; no usablecore. Previousgroup06:31SIGABRT remainsunresolved; no commoncauseproven. DoNOTblindlyrerun.

Boundeddebugger diagnosticACTIVE: unit axiom-ycsb-eval-relational-ingest-gate-abort-diag-v1-20261106.service,MainPID1600347/ticks436921118,invocation520e102c67eb4535b60c9a2b8a536d81,started2026-11-06T09:53:29Z; GDB1600406/ticks436921913. Scriptdiagnose-gate-abort-v1.py anddiagnose-gate-abort-v1/status.json/tracked-service.status/gdb.log. SAMEfailedharness-gate-v2binary+1B/500Margv/profile,onlypaths+GDBdiffer;noacceptedmeasurement. CaptureSIGABRTthreadbtfull45+allbt16 thennormalquit/reset. Watcherwatch-gate-abort-diag-v1.py exec40402 bounds450s; ifnocapture itrecordsassistantdeadline-stop andusesexactguard,notuserstoprequest. No userstopapplies. Aftercaptureinspectstack/ownership,implementtargetedfix+regressiontest; preservegate-v1source/A-E/failedpackets. Parentimportstall/Eperformancecaveat/slowiterator/earlierabort/productionOPEN. Report40–50s.

2026-11-06T09:49:06.617209+00:00: Gate rawfixturev2 COMPLETE/PASS; both8Msource/4Mwriter fullmodels/sourcechecks/rawpool+destreopen/fullphysicalresets/permissionsPASS. Serviceinactive/MainPID0/exit0. Assessment-gate-raw-fixture-v2.json usesvalidatedreaders. Candidatefullnative36.545778s vs39.342423; primary3.649121s vs7.390129; peakRSS714968 vs733720KiB; rawpeak5100273664Bsame. Worstcompleted1000-writebatch5.660469ms vs5.961579ms (bothp50<=256us,p99<=4096us); no-completion interval includes writer exhaustion and is NOT batchlatency. Harnessv2 rawargumentpreflightPASS. Engine/source/A-Eunchanged.

FULL1B/500M CANDIDATE ACTIVE: axiom-ycsb-eval-relational-ingest-gate-raw-1b-v2-20261106.service MainPID1597763/ticks436888616,invocation3cf362692e9b43aba9edc149057638dc. Tracking tracking-gate-raw-1b-v2/tracked-service.status; result measure-gate-raw-1b-v2/status.json; launch-gate-raw-1b-v2.json/submit-gate-raw-1b-v2.json. PlanSHAb8d64883718a363083bb039d1083a8bc86c5622c1de5e16163fffeee4323f5ef. Exactvalidatedcontrol measure-raw-1b-v2/candidate reused; nofresh1Bcontrol. RawNVMe2/2TiB/fullphysicalpre/postreset/LimitCOREinfinity/allsettingsunchanged. NO stoprequest applies. Monitor progress-gate-raw-v2.py 1b every40–50s. Finish import+exactwrites+naturalmaintenance,bothfull1.5Bmodels,actualrawpool/destreopen,sourcechecks,finalreset/permissions. Thencompare-gate-raw-lifecycles-v2.py measure-gate-raw-1b-v2 andnewassessmentinclwriter-summarylatency. Do notclaimparentstallfixedfromfixture. Eperformance/tailcaveat,slowfullscan,earlierSIGABRT,production/evaluation remainOPEN. Noheavyworkduringmeasurement.

2026-11-06T09:45:12.867601+00:00: Rawfixture gate-v1 FAILED09:41:53Z beforecandidateDBcreation: wrong sibling range_move_live.h selected when recompiling identical .cpp from engine-source directory; unknown --raw-device. Control8M/4M fullmodel/reopenPASS42.319s. Bothpostresets/permissionsPASS; old1594545 unitfailed/MainPID0. Assessment-gate-raw-fixture-v1.json preservesfailure. Correctedbuild-harness-gate-v2.py compiles original validatedraw harness at originalpath (explicitlyseals rawhelper) usingfreshgateheaders/archive; parse-onlyrawargumentpreflightPASS; buildPASS/exec81570reaped0. Noengine/source/qualification/A-Echange orrerun.

Fixturev2 ACTIVE: axiom-ycsb-eval-relational-ingest-gate-raw-fixture-v2-20261106.service MainPID1595752/ticks436869664,invocation4f4591d52a184161a05eb2c1947fe4c9. Newplan measurement-plan-gate-raw-v2.jsonSHAb8d64883718a363083bb039d1083a8bc86c5622c1de5e16163fffeee4323f5ef;7reusechecksPASS; allv2inputssealed. Exec94766reaped0. Tracking-gate-raw-fixture-v2/tracked-service.status; fixture-gate-raw-8m-v2/status.json; progress-gate-raw-v2.py fixture. No stoprequest; LimitCOREinfinity/fullphysicalresets/unchangedsettings. NextbothfixturearmsPASS thenpreparedlaunch-gate-raw-1b-v2.json (notv1) /track-gate-raw-1b-v2.py; raw1B/500M candidate reusesfullcontrol. Parentstalls/Eperformancecaveat/slowiterator/earlierabort/productionOPEN.

2026-11-06T09:41:13.129824+00:00: Gate A/E COMPLETE/PASS09:36:45Z, serviceinactive/MainPID0, allfullphysicalresets/reopen/config/readerrorgatesPASS/root:disk0660. SixcomparisonreportsPASS; assessment-v1.json stateCORRECTNESS_PASS_PERFORMANCE_CAVEATS_CONTINUE_IMPORT_VALIDATION. E167799ops/s, load258.187s/run178.786s/cleanup1.65063s/native438.722359s/RSS2225068KiB. A1536740ops/s, load256.593s/run650.728s/cleanup0.496093s/native908.157489s/RSS2418236KiB. VsgroupE-3.3065%,A-0.1475%,RSS-1.4715/-2.1543%; Evsfirstpreopt-0.3486%,repeat-7.5044%,raw-read-15.5503%. No equivalenceclaim. Emaxscan1.345323s exceedsall6baselines; unresolvedtailconcern, avg/p99closetogroup. EfinalroutingBPE9.7537189exfences/FPR0.039479/40267falsecandidates. A finalrouting/FPRsuppressedbydocumentedshutdownrollback-requires-reopen (alsoseeninpriorruns); do notsubstitute reopendata or infernewbug. Source/modelsreopenPASS.

FreshrawharnessBUILD PASS from qualifiedgate fullcore, unchangedharnesssourceandcompilerflags; exec69678reaped0. Preparedplan measurement-plan-gate-raw-v1.jsonSHA30421bbd58ebcee63f232d2f48fbf9131fd169449568081f265d63c9af3e0860;7controlreusechecksPASS. Plan/runner/harness/launchinputs nowFROZEN, neveredit. Raw8M/4MfixtureACTIVE: unit axiom-ycsb-eval-relational-ingest-gate-raw-fixture-v1-20261106.service,MainPID1594545/ticks436841148,invocation6f44c5aab80d4967b797d0bd82798742,started09:40:19Z. Tracking tracking-gate-raw-fixture-v1/tracked-service.status; result fixture-gate-raw-8m-v1/status.json; progress-gate-raw-v1.py fixture. ServiceLimitCORE=infinity, unchangedengine/profile, fullphysicalpre/postresetsforeacharm. Submitexec77073reaped0. No stoprequest.

Nextfinishbothfixturearms/fullmodels/reopen/reset,inspectlatency/gates; launchprepared1B/500M candidate via launch-gate-raw-1b-v1.json/tracker withLimitCORE=infinity, reusedvalidcontrol. Monitor40–50s, nootherheavywork. Foregroundmulti-minutestall stillunverifiedat1B; Eperformancecaveat,slowiterator,earlierabortandproductionremainOPEN.

2026-11-06T09:21:58.049383+00:00: Gate E1B/30M COMPLETE/PASS09:21:01Z, errors0/reopen/fullphysicalpostreset/permissionsPASS. Load258.187s, run178.786s=167799ops/s, cleanup1.65063s, peakRSS2225068KiB. Vspriorgroup173537ops/s: throughput-3.306%, RSS-1.472%; load-0.198%. Scanavg555.46us vs555.61, p995861.38us same, p99.9=18432us vs18317.31; p99.99=35913.73 vs34013.18; max1345323.01us vs169345.02us. Worstscanoutlierrequiresreporting; no equivalence/win claim. Full6baselinecomparison/assessment waitsA.

A1B/1B nowACTIVE, sameunit1575256/ticks436678960/invocation1921acd92be44d32a711d5c2ead80032, Acontroller1583390, started09:21:01Z, nativeidentity{'native_pid': 1583451, 'native_start_ticks': 436727309}. FullphysicalpreAreset required/runnerchecks. No stoprequest. Monitor40–50s, no nativeworkduringmeasurement. AfterAcomplete fullcomparisons/assessment then preparedgate raw8M/full1B validation; parentimportstallandproductionOPEN.

2026-11-06T09:13:55.441472+00:00: Gate-v1 fresh verifiedO3 build PASS; 1B E/A sequence ACTIVE since09:13:07Z. Unit axiom-ycsb-eval-static-ingest-gate-v1-ae-v1-20261106.service, MainPID1575256/ticks436678960, invocation1921acd92be44d32a711d5c2ead80032, Econtroller1575259, Enative1575315/ticks436679909. Packet performance-ingest-gate-v1-ae-v1; sequence-status.json ande1b/tracked-service.status authoritative. Startup exec33871 andqualification48516 both reaped0. Full physical pre-E reset/empty2TiBstart PASS. Eloaded50,776,379 at10s; A notstarted. NO stoprequest applies.

No native edits/builds/tests/archives during measurement. Use packet progress.py, report40–50s, finish E1B/30M thenA1B/1B with fullphysical resets perarm. After sequencePASS/inactive, execute6comparisons and write NEW assessment; then preparedgate rawharness/plan/reuse/launchprep,8Mfixture and1B/500M candidate using validcontrol. Gate qualification99focusedPASS, sourcebf021e5a3349e60580735a65bbc69f1434a073674a71fa50770c29122e53eff3; representative speedup/foregroundstall acceptance stillpending. Slowiterator/earlierabort/production/evaluation OPEN.

2026-11-06T09:12:46.917022+00:00: Gate-v1 qualification COMPLETE/PASS:33Release/33ASan/33TSan in fresh native builds, finalinputsealsPASS; old-gate negativecontrol reproduced idle+queued+sleeper at33660rounds, fixed500000handoffsPASS in everymode. Aggregate qualification-gate-v1.json; manifest bf021e5a3349e60580735a65bbc69f1434a073674a71fa50770c29122e53eff3. This is99focusedchecks, not a new full native suite or speedup claim. Qualification exec48516 complete (reap result). TSan replay passed within its established fixturedeadline.

A/E continuation exec33871/PID1501115 ACTIVE BUILD: plan/tools sealed and fresh verifiedO3 build running in performance-ingest-gate-v1-ae-v1. Future unit axiom-ycsb-eval-static-ingest-gate-v1-ae-v1-20261106.service not yet launched. Afterbuild automatically E1B/30M thenA1B/1B with exactbaseline settings, rawnvme2/2TiB and fullphysical pre/postresets. Monitor40–50s; no edits/builds/tests/archives during measurements. FollowingE/A:6comparison scripts plus NEW assessment-v1.json, then preparedgate rawharness/plan/reusecheck/launchprep, raw8Mfixture and1Bcandidate. No userstoprequest applies. Parent importstall/slow scan/earlierabort/production/evaluation remain OPEN.

2026-11-06T09:00:30.003097+00:00: Gate-v1 Release33/33 and ASan/UBSan33/33 now PASS with finalinputsealsPASS; ASan complete08:59:24Z and logs clean. ASan replay_bulk PASS156.18s under unchanged180s timeout (activeCPU; no gatehang). Fresh TSan build ACTIVE since08:59:27Z; exact established native environment/liburing and24buildjobs. Same qualification48516/PID1496871 and E/A continuation33871/PID1501115 waiting. No representative run active, rawnvme2 remains empty/root:disk0660. Finish33TSan then fresh verifiedO3 and E1B->A1B; compare/assess before preparedgate rawfixture/1B. Parent import-stall improvement, slowiterator, unexplainedearlierabort andproduction/evaluation remain OPEN.

2026-11-06T08:53:08.454141+00:00: Gate-v1 fresh Release33/33 PASS, finalinputsealsPASS. ASan fresh build ACTIVE (24/33 test binaries built), followed by TSan; same qualification exec48516/PID1496871 and A/E waiting exec33871/PID1501115. Gate raw followup is PREPARED ONLY: runner-gate-v1 plus build-harness-gate-v1.py, prepare-gate-raw-plan-v1.py, check-gate-control-reuse-v1.py, prepare-gate-launches-v1.py, track-gate-raw-fixture-v1.py/track-gate-raw-1b-v1.py, compare-gate-raw-lifecycles-v1.py, progress-gate-raw-v1.py. New rawharness recompiles unchanged source against fresh gate headers and links fresh gate-v1-release/libaxiom_core.a; obsolete inline-gate objects must not be reused. No rawharness build/plan/launch yet; E/A must finish and be assessed first. Future rawservice needs LimitCORE=infinity. Failed slot E assessment-v1.json now explicitly reconciles stale parent sequence RUNNING status with exactstop, failedarm, postreset and inactiveunit; it is invalid for performance. Parent stall/slow scan/earlierabort/production/evaluation remain OPEN.

2026-11-06T08:46:54.510645+00:00: Gate handoff fix IMPLEMENTED/FROZEN source-gate-v1, manifest bf021e5a3349e60580735a65bbc69f1434a073674a71fa50770c29122e53eff3 (4125files). Three-file overlay vs slot: pressure_io_gate.h atomic ordering, new test_pressure_io_gate_handoff.cpp, CMake registration. SC publication CAS + ownership CAS(success/failure) + idle retirement store + post-retirement arrival load prevent two-location lost wakeup; unchanged same-pipeline load-only fast path, weighted finite batches, stack-node lifetime, completion independence and all resource settings. Old source-slot gate reproduced exact idle+queued+sleeper failure at33660rounds; gate-v1 same test PASS500000rounds in0.265s. Negative-control and smoke evidence retained, no representative performance claim.

Fresh qualification ACTIVE via qualify-gate-v1.py exec48516/PID1496871/ticks436508905; gate-v1-qualification/status.json authoritative. Full fresh axiom_core builds using exact native-v16r5 CMake/environment/dependencies,24buildjobs,33selected tests serially in Release/ASan/TSan (19slot/import plus14gate/scheduler/I/O). No old inline-gate objects reused. Release build active; not yet a qualification PASS. Forbidden tests remain unexecuted.

Tracked continuation ACTIVE: start-gate-ae-v1.py exec33871/PID1501115/ticks436515806 WAITING_QUALIFICATION. Prepared packet performance-ingest-gate-v1-ae-v1, future unit axiom-ycsb-eval-static-ingest-gate-v1-ae-v1-20261106.service. It waits qualification then seals, fresh verified O3 benchmark build32jobs, E1B/30M thenA1B/1B, unchanged rawnvme2/2TiB/full physical resets. No A/E service launched yet. Prior failed slot run stopped/reset as below; no user stoprequest. After correct E/A complete compare6valid baselines and write assessment; then successor gate raw8M/full1B import validation. Old prepared slot rawtools must not run their obsolete binary. Parent objectives remain OPEN; report40-50s.

2026-11-06T08:41:51.701605+00:00: Slot-v1 A/E FAILED during E load around219.6M/1B, ~319inserts/s, zero compaction I/O. A NOT STARTED. Debugger capture diagnostic-e-load-owner-v2 proves idle PressureIoGate(selecting=4), one published merge-read node, selected=false/selector=false, sleeping with no active selector. Gate source unchanged from prior grouping candidate. This is a lost admission wakeup, not a valid throughput result or evidence attributing it to slot allocation. GDB08:33:38 and08:38:50 attachments make this run diagnostic.

Exact failed run STOPPED through guard: unit axiom-ycsb-eval-static-ingest-slot-v1-ae-v1-20261106.service, historical MainPID1494587/ticks436423094, native1494647/ticks436424043, invocation377f859443fc442d8004189995b8e265. Agent-initiated execution-failure stop receipt stop-stalled-e-v1.json; not a user stop request. Stop exec87500 reaped0. Unit inactive/MainPID0; post-run full3.75TB physical discard, empty2TiB format and permissions PASS08:39:44Z; root:disk0660. No representative run active. Preserve frozen slot-v1 source/binary/reports; do not reuse its packet.

Next: fix publication/selector-retirement ordering in a NEW gate-v1 overlay, reproduce lost handoff in bounded focused fixture, qualify scheduler+slot/import correctness with established profiles, then NEW fresh verified O3 E1B/30M and A1B/1B FIRST. Only after successful A/E compare: raw8M model/reopen fixture, then1B/500M import with valid reused control. Existing raw slot scripts are prepared, unexecuted, and now require successor source/harness qualification. Parent foreground-stall, slow full scan, earlier unexplained SIGABRT, production/evaluation remain OPEN. Preserve all established settings and40–50s updates.

2026-11-06T08:31:48.099707+00:00: Slot-v1 qualification COMPLETE/PASS at08:29:23Z: exactly19Release/19ASan/19TSan, finalinputsealsPASS; held-import negativecontrolPASS. Aggregate qualification-slot-v1.json; source manifest575d2d724c5326d3201d0eb1f4451b56d2ee71d04a1b4db9781040a7a108f10c. Continuation exec8263 reaped0. This is focused qualification, not a new full native suite or representative speedup claim.

Fresh verified O3 build PASS. Slot A/E sequence ACTIVE: unit axiom-ycsb-eval-static-ingest-slot-v1-ae-v1-20261106.service, MainPID1494587/ticks436423094, invocation377f859443fc442d8004189995b8e265, started08:30:29Z. Packet performance-ingest-slot-v1-ae-v1; sequence-status.json/tracked-service.status authoritative. Startupcontroller exec36969/PID1437403 LAUNCHED (reap if needed). ycsbSHA5e441688fc340a9ed93bfb7dfda3c644b79134775fc966dcc49f8e7ba3e64497, formatterSHA2fbe3f8d0b7a31e18747312133b77f2ac673c93b1984012cfcc435b9fa78dbc6. No stoprequest applies. E1B/30M thenA1B/1B, exact established settings/rawnvme2/2TiB and fullphysicalreset pre/post eachlifecycle. At08:31:08 Eloaded126318423/1B at30s.

No native edits/builds/tests/archives during A/E measurement. Monitor progress.py and report40-50s. After sequencePASS/serviceinactive run6prepared comparison scripts and NEW assessment-v1.json; then prepared slot rawharness link/plan/reusegate/launch prep, raw8Mfixture and1Bcandidate reusing validcontrol. Use corelimit infinity for new rawservice. Parent foregroundstall is fixed in deterministic tests but unaccepted until representative latency/resources; prior groupedcandidate rejected157.695s, earlierSIGABRT and slowiterator stillOPEN. Production/evaluationOPEN.

2026-11-06T08:18:40.952461+00:00: Slot-v1 negative control PASS: unchanged group binary failed the new held-import multi-wrap test as expected after30s, confirming it catches the dependency. Same test on slot-v1 Release PASS in1.166s, with all4 WAL/rollback variants and full/reopen models. All19 Release tests and all19ASan/UBSan tests nowPASS with finalinputsealsPASS. TSan ACTIVE (1/19 at08:18:20Z, grouped import test running). Frozen source/inputs unchanged; no representative improvement claim yet.

Controllers remain exec8263/PID1436300/ticks436068329 (qualification), exec36969/PID1437403/ticks436080736 (waiting qualification then freshO3+1B E/A). No A/E service launched yet. Finish19TSan, allow tracked build/launch, monitor40-50s. Next after A/EPASS:6 prepared comparisons plus NEW assessment, then prepared raw8M and1B candidate; include service corelimit infinity. Prior grouped latency rejection/earlier unexplainedabort/slowiterator remain open. Parent objectivesOPEN.

2026-11-06T08:04:10.583176+00:00: Grouped raw1B v2 COMPLETE/PASS; native lifecycle4726.231146s, both1.5B models1738.62/1717.03s, rawpool/destination reopen0.847146/16.4394s, source-state checks, final full physical reset and permission restoration PASS. Unit inactive/MainPID0/exit0; watcher48653 reaped0. Final comparison measure-group-raw-1b-v2-comparison-raw-v1.json and assessment-group-raw-1b-v2.json COMPLETE. REJECTED_FOREGROUND_LATENCY_REGRESSION:157.695s batch vs50.528ms, despite fixedwork1153.243->390.264781s(-66.159%) and fullnative5251.686->4726.231s(-10.005%). PeakRSS5306560->5471552KiB(+3.109%); CPUuser-10.422%,sys-16.432%; input/output blockcounts+11.372/+12.303%; rawpeak600273059840->605168861184B(+0.816%). Quiescent/reopened routing BPEexfences10.695284/10.404382, exact1.5B routes, zero reclamation/obsolete errors. No pointFPR measurement. Prior groupedv1 unexplained SIGABRT remains unresolved.

Slot candidate now FROZEN and qualification ACTIVE since08:02:56Z via continuation exec8263/PID1436300/ticks436068329. source-slot-v1 manifest575d2d724c5326d3201d0eb1f4451b56d2ee71d04a1b4db9781040a7a108f10c,4124entries, eight-file overlay receipt. Never edit these source or executed scripts/results. slot-v1-qualification/status.json stateRUNNING; new held-import negative control runs against unchanged group binary first, then19 Release/19ASan/19TSan. No performance claim for new candidate yet.

A/E continuation exec36969/PID1437403/ticks436080736 remains WAITING_QUALIFICATION. AfterPASS it builds exact O3 profile and launches prepared1B E thenA. No A/E service yet, no stoprequest. After6 comparisons and new assessment, prepared raw8M fixture then1B candidate; rawlink includes qualified groupTRLMap plus new database/allocator/ingest. Rawsettings/completephysicalresets unchanged. Parent stall, slow scan, abort, production/evaluation remain OPEN; report40-50s.

2026-11-06T07:34:17.819893+00:00: Grouped v2 first1.5B key/value model PASS1738.62s. Actual rawpool reopen0.847146s and destination reopen16.4394s PASS; secondfull1.5B model now active since07:32:32Z. Existing run identity/no-stoprequest unchanged; latency rejection157.695s and unexplained earlierabort remain open.

A/E continuation is now ACTIVE WAITING_QUALIFICATION, not merely prepared: start-slot-ae-v1.py, exec36969, PID1437403/ticks436080736, status slot-ae-start-v1/status.json. It waits for slot qualificationPASS (and refuses failed predecessor controller), then finalizes the prepared packet, performs fresh verified O3 build, launches E1B/30M thenA1B/1B under axiom-ycsb-eval-static-ingest-slot-v1-ae-v1-20261106.service. This service is NOT yet launched. Preserve exact baseline configuration/raw full resets. Continue monitor40-50s. Qualification controller exec8263/PID1436300/ticks436068329 still waits for current full lifecycle before any heavy work. After future A/Ecomplete run6 comparisons and assessment before prepared rawfixture/1B followup. Parent objectives OPEN.

2026-11-06T07:32:09.227547+00:00: Next generation-allocation candidate is IMPLEMENTED in live source, NOT YET compiled/tested. Eight-file overlay: CMakeLists, bucket_id_allocator.h, database.h, bucket_id_allocator.cpp, database.cpp, database_ingest.cpp, recovered_l0_cohorts.cpp and new ingest_generation_progress.cpp. Preferred modulo placement remains; fallback requires an entirely free existing range, sibling binding persists until final retirement, routing uses actual bucket ID, recovery rejects mixed/split logical ownership. No TRLMap layout, resource setting, worker, geometry or storage change. Test holds import before commit and forces3 configured physical cycles of independent Write/Flush, with WAL on/off, rollback, old snapshot and complete/reopen models. Allocator tests cover fallback/retirement/capacity/nonmodulo recovery/split rejection.

Actual continuation ACTIVE: continue-slot-v1.py, exec8263, PID1436300/ticks436068329, status slot-v1-continuation/status.json, stateWAITING_GROUPED_LIFECYCLE. It waits for exact grouped-v2 lifecycle PASS plus service inactive/MainPID0, verifies sealed live overlay/script hashes, runs NEW full comparison and assessment, freezes source-slot-v1, runs held-import regression negative control against old group binary, then19 focused tests in Release/ASan/TSan. No heavy work while waiting. These sealed native overlay files and controller inputs must NOT be edited; failures require versioned correction. No new source manifest/binaries/qualification yet.

A/E packet performance-ingest-slot-v1-ae-v1 is PREPARED ONLY: fresh verified O3, E1B/30M thenA1B/1B, exact baseline properties/environment/storage/full resets. start-slot-ae-v1.py prepared but NOT launched. After qualificationPASS launch it, inspect6 comparisons and write new assessment before raw followup. runner-slot-v1 plus build-harness/prepare-plan/control-reuse/launch/tracker/progress/compare scripts are PREPARED, not executed. Harness must link new ingest/database/allocator objects plus qualified group-v1 TRLMap. Raw8M fixture then1B/500M using valid historical control; service core limits infinity for diagnostic retention, no debugger/preload. Current grouped-v2 unit1398416/native1398479/watcher48653 remains ACTIVE in full first1.5B model; no stoprequest. Preserve prior157.695s latency rejection and unexplained v1 abort. Parent write-stall/scan/production/evaluation OPEN; report40-50s.

2026-11-06T07:17:23.295699+00:00: Grouped raw1B v2 has a confirmed157.695070027s completed1000-write batch (valid control50.527731ms); all500M writes completed, import317.141386176s. Candidate FAILS foreground-latency acceptance despite aggregate improvement. Partial evidence assessment-group-raw-1b-v2-partial-v1.json; full1.5B model/reopen/secondmodel still ACTIVE, not yet a correctness PASS. Same unit axiom-ycsb-eval-relational-ingest-group-raw-1b-v2-20261106.service, MainPID1398416/ticks435779943, invocationf531529dbba94d4c847b48a28080ec45, native1398479/ticks435782240, watcher48653. No stop request applies. Prior v1 unexplained SIGABRT remains unresolved.

Next implementation: fixed modulo L0 allocation ties next writer generation to imported level1 even when other ranges have retired; logs show flush-ID waits until imported bucket15 is promoted/retired. Keep preferred modulo assignment but allow another ENTIRELY free configured physical range, preserving one logical generation per physical level, current four levels/eight IDs per level, logical sequence/slot chronology, whole-level retirement and TRLMap representation/observers. Route callers must use actual allocated/claimed bucket range; .l0gen already persists logical identity separately. Recovery must reject both mixed ages in one physical range and split generations across ranges. Add allocator/recovery cases plus public held-import multi-wrap progress, rollback and reopen models.

Measurement-plan input seals were checked: ZERO live-worktree inputs. This supersedes the earlier blanket no-edits note ONLY for light live-source/test/document preparation; executing source-group-v1, binaries, plan, runner and reports remain frozen. No builds/tests/archives or other heavy work until benchmark lock is free. Monitor40-50s, finish full lifecycle and final raw reset, then final comparison/assessment; qualify next source and perform1B E/A before further import benchmarks. Parent write stalls, slow scans, abort incident, production/evaluation OPEN.

2026-11-06T06:44:17.901549+00:00: Grouped raw1B v1 FAILED before import: native1390221 aborted SIGABRT(-6) after3.8225s during source load/first compaction; no stack or source error logged. All post-reset/permission restoration PASS. Old service MainPID0/failed, watcher25540 reaped0. assessment-group-raw-1b-v1.json preserves failure; it is not an import/performance result and the correctness incident is NOT fixed. No source/engine changes made in response to an unknown cause.

Bounded diagnostics COMPLETE: diagnose-group-load-v1 (exec11742 reaped0) same binary20M/10M under GDB completed full models/reopen with NO_ABORT_REPRODUCED; diagnose-group-load-v2 (exec43650 reaped0) original1B args with crash-only handler,60s window intentionally ended with NO_ABORT_IN_WINDOW. Both full physical resets/permission restoration PASS. These do not exonerate candidate or establish a cause. Installed apport ignores core retention with softlimit0. core-capture-check-v1 PASS validated standalone deliberate abort, core saved and readable in GDB. Source/configuration unchanged; no diagnostic preload or debugger in the resumed measurement.

Grouped raw1B/500M replacement v2 ACTIVE: unit axiom-ycsb-eval-relational-ingest-group-raw-1b-v2-20261106.service, MainPID1398416/ticks435779943, invocationf531529dbba94d4c847b48a28080ec45, started06:43:17Z. tracking-group-raw-1b-v2/tracked-service.status; result measure-group-raw-1b-v2/status.json; submit-group-raw-1b-v2.json; watcher exec48653 with progress-group-raw-v2.py. ONLY service crash-artifact softlimit changed from0 toinfinity; binary26bf8633e24266a7ad6456c46222f1953c0d38519df902189b1d4376a7fa03be, planSHA1b84e286c134d77c944697b3fc475400230127a7bab4369531ebbff7ce88ee9f, engine settings, workload, native env, rawdevice and reusedcontrol all unchanged. A/E and rawfixture remain valid for these unchanged inputs. New wrapper/unit/result names; never overwritev1. No stop request applies.

This retry answers missing import/writer-latency question and captures core if failure recurs; successful retry must NOT be described as fixing original unexplained abort. Cores saved outside rawdevice under/var/lib/apport/coredump; isolate by exact nativePID/start identity and inspect only matching dump. Follow full lifecycle/models/reopen/resets, report40-50s. No native builds/tests/archives/edits during measurement. Parent stalled writes, slow public-iterator scans, unexplained SIGABRT, production/evaluation OPEN.

2026-11-06T06:32:05.580575+00:00: Grouped raw8M/4M fixture COMPLETE/PASS; both full12M models/raw-pool reopens/source checks/whole physical resets/permission restoration PASS, control native lifecycle40.2137s and grouped36.2942s. Fixture unit inactive/MainPID0/exit0; watcher90084 reaped0. Small fixture establishes correctness, not representative improvement.

Grouped raw1B/500M candidate ACTIVE, exact unit axiom-ycsb-eval-relational-ingest-group-raw-1b-v1-20261106.service, MainPID1390158/ticks435708220, invocationd010bf48b8244425b389ff5a521a5c2f, started06:31:20Z. Submit receipt submit-group-raw-1b-v1.json; tracking-group-raw-1b-v1/tracked-service.status; results measure-group-raw-1b-v1/status.json; read-only watcher exec25540. Plan measurement-plan-group-raw-v1.json SHA1b84e286c134d77c944697b3fc475400230127a7bab4369531ebbff7ce88ee9f. Historical control measure-raw-1b-v2/candidate reused explicitly after exact evidence/profile/binary/model/reset gate; no fresh control. Reconstruct nativePID from candidate/native-identity.json once present. No stop request applies.

Continue source1B load -> native bundle -> import with fixed500M writes -> Flush/natural maintenance -> full1.5B model -> source deletion/close/actual rawpool reopen -> secondfull1.5B model -> final whole physical reset/permission restore. Raw nvme2/2TiB and all established settings unchanged. Check completed-batch latency, not stale no-completion age after writer exhaustion; reject six-minute blocking despite any aggregate speedup. After finalPASS run compare-group-raw-lifecycles-v1.py measure-group-raw-1b-v1 and NEW assessment. New ingest-route-prepare/ingest-routing timing lines separate preparation,original-order observers,grouped insertion. No native builds/tests/archives/edits during measurement. Report40-50s. Parent stall and separate ordered-iterator scan bottleneck,production/evaluation OPEN.

2026-11-06T06:28:37.960100+00:00: Group-v1 A/E COMPLETE/PASS at06:25:33Z; unit inactive/MainPID0/exit0, watcher22560 reaped0. E173537/s (+1.277% copy,-12.662% rawread,+3.059%/-4.341% preoptimization pair); A1539010/s(-1.391% copy,+0.030% preoptimization). Native434.377582/911.820295s; RSS2258300/2471480KiB(+8.051%/+5.021% copy,+3.686%/+2.887% preoptimization). E BPEexfences10.06139,FPR3.9409%; A10.19121,4.8959%. Both reopen, configuration, zero-error and all4 whole physical resets PASS. Five comparison-*-v1.json reports and assessment-v1.json retain mixed latency,CPU,storage,resource/routing variation; no equivalence or memory-neutrality claim. Candidate remains unaccepted pending representative import stall/resource evidence.

Grouped raw harness link COMPLETE/PASS (exec38940 reaped0); plan measurement-plan-group-raw-v1.json SHA1b84e286c134d77c944697b3fc475400230127a7bab4369531ebbff7ce88ee9f, explicit reused historical control measure-raw-1b-v2/candidate. Control reuse7/7 PASS; preparation exec7267 reaped0. New runner-group-v1/bench source and13x3 qualification/A/E seals now executed and frozen.

Raw8M/4M fixture ACTIVE: axiom-ycsb-eval-relational-ingest-group-raw-fixture-v1-20261106.service, MainPID1388155/ticks435689500, invocationa8ba204631934e3bb99da1403baf746d, started06:28:13Z. Submit receipt submit-group-raw-fixture-v1.json; tracking-group-raw-fixture-v1/tracked-service.status; fixture-group-raw-8m-v1/status.json. Read-only progress watcher exec90084. No stop request applies. Finish both fixture arms/full models/raw reopen/resets, then launch prepared launch-group-raw-1b-v1.json explicitly; do not start representative run before fixturePASS/inactive. Raw2TiB nvme2 only, complete physical resets, unchanged configuration, no builds/tests/archives/native edits during measurements. Report40-50s. Parent stall/scan/production/evaluation OPEN.

2026-11-06T06:02:17.656460+00:00: Group-v1 1B A/E sequence ACTIVE after verified O3 build PASS. Unit axiom-ycsb-eval-static-ingest-group-v1-ae-v1-20261106.service, MainPID1368795/ticks435531953, invocationadef2a4a3ca94e8195c5af0e07b60819, started2026-11-06T06:01:57.785722+00:00. Packet performance-ingest-group-v1-ae-v1; sequence-status.json/tracked-service.status authoritative. Startup controller exec98598 reaped0; receipt ingest-compaction-performance-v1/group-ae-start-v1/status.json LAUNCHED. No stop request applies. E1B/30M first, then A1B/1B; raw nvme2/2TiB, whole3750000000000B physical reset before/after each lifecycle, exact established settings.

Native source source-group-v1 remains frozen and qualified13/13 in Release, ASan/UBSan, TSan; no native edits/builds/tests/archives during measurement. Monitor progress.py and report40-50s. After sequence PASS and service inactive, execute five prepared compare-*.py scripts and write NEW assessment-v1.json before any grouped import execution. Raw follow-up scripts/runner are prepared but not launched. Then grouped8M fixture and grouped1B candidate using completed valid historical raw control. Parent stall, scan, performance and production work OPEN.

2026-11-06T06:01:11.151928+00:00: Group-v1 qualification COMPLETE/PASS at06:00:51Z: exactly13 focused Release,13ASan/UBSan,13TSan; all final input seals PASS. Exec37083 reaped0. Aggregate qualification-group-v1.json, source-group-v1 manifest b5ad822d53ea37b3c48ed0d94251f88ceeb0db10af083af9b0af8ae4a6909681. This is focused qualification, not a new full native suite or a performance result.

Tracked A/E continuation exec98598/PID1358658/ticks435457827 is BUILD. Status group-ae-start-v1/status.json. It seals performance-ingest-group-v1-ae-v1, performs verified fresh O3 build with unchanged reference settings, then launches exact planned unit axiom-ycsb-eval-static-ingest-group-v1-ae-v1-20261106.service. Reconstruct service identity on launch; no stop request applies. Run E1B/30M then A1B/1B before grouped raw import work. Raw nvme2 only, whole physical resets,40-50s user updates. After completion run five prepared comparisons and NEW assessment; then execute prepared grouped raw harness/plan/reuse-gates/fixture/representative candidate. Parent foreground-stall and scan improvement OPEN; copy-only rejected, grouping unaccepted until representative latency/resource/lifecycle measurements.

2026-11-06T05:50:12.005482+00:00: Group-v1 focused qualification remains ACTIVE: Release13/13 PASS, ASan/UBSan12/13 PASS with replay_bulk running, TSan follows. No failed test reported. Qualification controller exec37083/PID1344608 remains authoritative at group-v1-qualification/status.json. Frozen group source and executed tooling remain unchanged.

A/E continuation is now actively tracked, not just prepared: start-group-ae-v1.py, exec98598, PID1358658/ticks435457827, status group-ae-start-v1/status.json. It waits for qualification PASS, then runs prepared finalize-plan.py, verified O3 build-command.json, and launches axiom-ycsb-eval-static-ingest-group-v1-ae-v1-20261106.service. State currently WAITING_QUALIFICATION; no A/E service is active yet. Reconstruct exact service PID/ticks/invocation from its launch status when it starts. E1B/30M then A1B/1B; unchanged settings and whole physical raw nvme2 resets. Monitor and report40-50s.

Raw grouping follow-up tooling is PREPARED, not executed: runner-group-v1/bench with exact13-test/three-mode grouping preflight; build-harness-group-v1.py links both qualified ingest.o and trl_map.o ahead the existing raw harness; prepare-group-raw-plan-v1.py, check-group-control-reuse-v1.py, prepare-group-launches-v1.py, track-group-raw-{fixture,1b}-v1.py, progress-group-raw-v1.py, compare-group-raw-lifecycles-v1.py. No grouped raw plan/build/launch yet. Gates require completed A/E and interpretation first, then raw8M both-arm fixture, then raw1B candidate using the same validated measure-raw-1b-v2/candidate control. No new control run. Parent foreground-stall/scan/performance/production objective OPEN; copy-only remains rejected for380.955s write batch.

2026-11-06 05:43:15 UTC: Copy-v2 raw1B lifecycle COMPLETE/PASS at 05:40:59Z; unit inactive/MainPID0/exit0, watcher51255 reaped0. Both full1.5B models PASS (1713.28s and1694.31s), actual pool/destination reopen0.651912+16.0738s, source delete/reopen checks, full physical post-reset and permission restoration PASS. Report measure-copy-raw-1b-v1-comparison-raw-v1.json and NEW assessment-copy-raw-1b-v1.json reject copy-only candidate for380.955s worst1000-write batch versus50.528ms. Primary fixedwork1153.243->796.412s(-30.94%); full native5251.686->5025.957s(-4.30%); wait4 peakRSS5306560->5089756KiB(-4.09%), sampled5093804KiB. CPUuser+7.32%,sys+10.43%,I/O blockcounts+21.62/+22.88%,rawpeak600273059840->628085489664B(+4.63%). Quiescent/reopened routing BPE9.66734/9.65256 versus10.76219/10.75663; point FPR not measured. Exact1.5B routes and no reclamation/obsolete errors. The improvement in aggregate time does not excuse foreground latency. Scan I/O problem remains OPEN.

Grouping candidate is now FROZEN/EXECUTING, not a mutable draft. source-group-v1 manifest SHA b5ad822d53ea37b3c48ed0d94251f88ceeb0db10af083af9b0af8ae4a6909681,4123entries, eight-file overlay on source-copy-v2 (see source-group-v1-receipt.json). No source/config changes after freeze. Qualification ACTIVE via qualify-group-v1.py, exec37083, controller1344608/startticks435408588, started05:41:24Z. Status group-v1-qualification/status.json and group-v1-{release,asan,tsan}/status.json. At05:42:46Z Release passed new external_hash_partitions, new ingest_grouped_routes, ingest_copy and ingest; running ingest_concurrency. New algorithm tests passed conservation/skew/duplicates, mmap buffer bounds, error cleanup and ownership, directory/prewritten-pool backing, exact HLL/sample and candidate equivalence. New >1Mi-record public import test passed held preparation with independent writes/Flush/snapshot progress, complete models, rollback and reopen. These establish correctness properties, not representative speedup or stall removal.

Coordinator automatically completes13 focused Release tests,13ASan/UBSan,13TSan using recorded native-v16r5 environment including die_after_fork=0, then writes qualification-group-v1.json. Preserve any failure and frozen source; corrections require a new source/run version, never mutate executed evidence. Build ingester and TRLMap objects, link existing qualified foundation overrides and archive. No representative benchmark is active now; raw device is reset and permissions restored.

Next A/E packet PREPARED ONLY: performance-ingest-group-v1-ae-v1, unit axiom-ycsb-eval-static-ingest-group-v1-ae-v1-20261106.service. tools/sequence/progress/five comparisons/build-command/preparation/finalize-plan.py are prepared and syntax parsed. No plan/tool seal, build or launch yet. After qualification PASS: run finalize-plan.py, execute build-command.json (fresh verified O3/32buildjobs), launch sequence E1B/30M then A1B/1B FIRST. Preserve exact established config and complete physical resets. Then compare all five retained references and write NEW assessment before raw8M fixture and raw1B grouped import. New grouped raw harness/plan/runner are NOT prepared yet; adapt prior copy runner with explicit same valid historical control reuse and exact source/qualification/A/E gates. Do not insert a fresh control without a concrete comparability question. Parent performance/production/evaluation OPEN; keep40-50s updates and continue authorized work.

2026-11-06 05:20:50 UTC: Copy-v2 raw1B lifecycle remains ACTIVE, second full 1.5B readback. First model PASS in 1713.28 s; raw-pool reopen 0.651912 s and destination reopen 16.0738 s. At 05:20:11Z the second check had run 477 s, RSS 2951780 KiB. Same unit axiom-ycsb-eval-relational-ingest-copy-raw-1b-v1-20261106.service, main 1288666/ticks 434899449, native 1288726/ticks 434901574, invocation 48a4f5ed579c48458d9d28c2b7995222. No stop request applies. Finish model/source check/full reset/permission restoration, then run prepared compare-copy-raw-lifecycles-v1.py measure-copy-raw-1b-v1 and create NEW final assessment. Copy-only performance remains REJECTED for 380.955-second writer batch despite 30.94% lower fixed-work duration. Parent performance/production/evaluation OPEN.

Latest user explicitly said continue; the six-minute stall is unacceptable. Earlier questions clarified import is Axiom-to-Axiom range transfer, distinct from reopen; normal startup is about 17 s in these retained runs, while the 27-minute model scans are additional verification. Ordinary public Write batches would change atomic import/sequence/TTL behavior. Existing native insertion machinery can be reused without weakening those contracts.

Next candidate is DRAFTED in live source, not built, tested, frozen or accepted: bounded external hash grouping. Files: include/external_hash_partitions.h (new), include/external_run.h, include/trl_map.h, src/database_ingest.cpp, src/trl_map.cpp, tests/test_external_hash_partitions.cpp (new), tests/test_ingest_grouped_routes.cpp (new), CMakeLists.txt. First hash partition pass occurs before L0/sequence reservation; oversized children split depth-first; each leaf uses the existing batch insertion and unchanged 1Mi-hash allowance. Original-order cardinality/duplication observations are separate, insertion skips duplicate observations; configured delta and small imports retain old path. Scratch remains database storage on raw nvme2; approximately 8 GB first-pass hash payload at 1B, with recursive overlap to measure. New timing lines separate partition preparation, original-order observation and grouped insertion. No worker/configuration changes. Private whole-map construction was considered but not implemented. Exact old per-function time remains unmeasured; do not claim an established routing-kernel speedup.

Draft tests cover full hash/duplicate conservation, skew including identical hashes, mmap buffer bounds, source/corruption/truncation/missing-file/insertion errors, cleanup and exclusive-name ownership, directory plus bounded prewritten-pool backend, exact HLL registers/counts and duplicate sampling, live candidate equivalence, delta refusal, >1Mi-record public import with held preparation and independent writes/snapshot progress, full models, rollback and reopen. No tests have run. git diff --check passed. Continue source review/fixups and prepare qualification tooling. Freeze a NEW composite based on source-copy-v2 with only these eight native/test/CMake paths after the current measured lifecycle releases the lock. Then compile changed ingest/trl objects and focused Release/ASan/TSan gates using established profiles (TSan must inherit recorded die_after_fork=0); preserve failures. Required fresh 1B E then A precede new raw import benchmark. Reuse suitable completed control, retain latency/RSS/routing/FPR/resource/lifecycle acceptance.

Earlier blanket ban on live native editing during measurements is superseded only for source preparation: checked active sealed plan has no live-worktree inputs. Frozen executed artifacts are untouched; native builds/tests/archiving remain deferred until benchmark lock release. New decision appended to docs/production/continuation/20261105-ingest-compaction-performance-decision.md. Separate normal iterator scan I/O bottleneck remains OPEN. Keep 40-50s progress updates.

2026-11-06T04:55:00Z: Copy-v2 is REJECTED AS-IS for foreground latency. Import completed in 478.741 s versus 1105.83 s; fixed warmup + 500M writes + import + flush/natural maintenance took 796.412 s versus 1153.243 s (-30.94%). This is NOT an accepted improvement: the worst completed 1000-write batch took 380.955 s versus 50.528 ms; histogram p50/p99 bounds doubled from 256/512 us to 512/1024 us. All 500M writes eventually completed. Evidence: ingest-compaction-performance-v1/copy-performance-partial-v1.json and copy-stall-observation-v1.json. Full correctness lifecycle remains RUNNING, first 1.5B destination model began about 04:43:22Z; at 04:53:05Z elapsed 583 s, RSS 5093800 KiB. Final peak RSS, both full models, actual pool reopen and post-reset are not yet established.

Same exact active run: axiom-ycsb-eval-relational-ingest-copy-raw-1b-v1-20261106.service, controller 1288666/startticks 434899449, native 1288726/startticks 434901574, invocation 48a4f5ed579c48458d9d28c2b7995222. No stop request applies. Watcher exec 51255; fresh one-shot progress-copy-raw-v1.py 1b. Finish the current lifecycle and run the prepared compare-copy-raw-lifecycles-v1.py; preserve failures and create a NEW final assessment. All configuration and whole physical nvme2 resets remain mandatory. Do not alter frozen source, binaries, runners, plans or executed reports; no native edits/builds/tests during the measurement.

Latest user questions answered: the 27-minute stages are exhaustive benchmark model checks using the normal public ordered iterator; the iterator I/O limitation is a separate unresolved engine issue. The 381-second event is a foreground write blocked on free L0 generation capacity, not disk capacity. Import reserves a whole generation before constructing 1B routes and publishing; faster copying now overlaps this interval with remaining foreground writes. Repeated chunk rebuilding in PutHashBatch is a concrete candidate for the expensive routing work, but per-function elapsed attribution has not been instrumented. Do not invent an exact split. Latest file question: this is Axiom-to-Axiom range import, about 129 GB of SST key/value files, full-hash .trl witnesses and metadata/checksums; synthetic 16-byte keys/100-byte values, 1B source records plus 500M destination writes. Database bundle is on raw nvme2; artifacts elsewhere.

Parent performance/production/evaluation objectives remain OPEN. Next bounded work is to remove or shorten the import generation/routing dependency without changing generation isolation, durability, TRLMap representation/FPR, or memory bounds. Existing compact observations are sufficient to reject copy-only candidate; no gratuitous control or rerun campaign. Read-only implementation analysis continues while frozen correctness lifecycle runs. User questions did not cancel or replace the parent task. Keep updates every 40-50 seconds.

2026-11-06T04:18:21.759381+00:00: Raw8M copy fixture COMPLETE/PASS04:15:12Z, both full12M models/reopens/fourfullphysical resets/permissions PASS. Control39.913s vs candidate35.222s full verified; ingest6.113s vs1.733s. Small fixture only, no representative speedup claim. Unitinactive/MainPID0/exit0, watcher67649 reaped0.

Fresh raw1B copy candidate ACTIVE: unit axiom-ycsb-eval-relational-ingest-copy-raw-1b-v1-20261106.service, MainPID1288666/startticks434899449, invocation48a4f5ed579c48458d9d28c2b7995222, start04:16:32Z. Native1288726/startticks434901574, started after full3750000000000B discard and empty2TiB proof. Tracking tracking-copy-raw-1b-v1/tracked-service.status; result measure-copy-raw-1b-v1/status.json; watcher51255 prints40s. Explicit sealed historical control is measure-raw-1b-v2/candidate, now linked under newpair/control; no newlargecontrol ran. No stop request applies. Finish1Bload->bundle->importwith500Mfixedwrites->naturalmaintenance->full1.5Bmodel->actualpoolreopen->full1.5Bmodel->fullphysicalreset. Then execute compare-copy-raw-lifecycles-v1.py measure-copy-raw-1b-v1 and interpret allresource/lifecycle endpoints. Performance/production/evaluation parent OPEN.

Latest user asks why the27-minute low-bandwidth operations were serial. Answered from retained evidence: full1.5B verification uses one public iterator; average106-107MiB/s (low intervals40MiB/s), devicequeue~0.70, all250ms samplesinflight<=1, CPU0.32-0.34cores. Source unchanged across qualifiedv16r5/rawcommon/copyv2:16KiB per-run read groups, twoexisting slabs, blocking ReadScanPages/PreadBatchWithWork eachrefill. This is an unresolved engine scan-I/O bottleneck, not solely model CPU overhead. No newprofile/run needed. Saved reproducible analyze-long-scan-v1.py -> long-scan-findings-v1.json. User question did not stop or replace currentcopycomparison. Next investigate continuousread-ahead within existingbuffers and source/descriptor/session/cancellation lifetimes; no config changes, no native edits/builds/tests during the active measurement. Keep this issue open and preserve it through handoff; do not label the slowverification acceptable because correctnesspassed. Continue40-50s userupdates.

2026-11-06T04:13:32.145199+00:00: Copy-v2 A/E COMPLETE/PASS04:11:04Z, all four resets/reopens/config/errors PASS, unit inactive/MainPID0/exit0, watcher72331 reaped0. New assessment performance-ingest-copy-v2-ae-v1/assessment-v1.json retains E171349/s (-13.764% vs preceding198697, within earlier168386-181413), A1560720/s (+0.318% vs preceding), peakRSS2090028/2353312KiB (-2.367%/-1.409%). E native434.044s (+6.109% preceding, +2.270% earlierrepeat); A904.730s (+0.637% preceding, essentially sameNov4). E FPR6.0655%, BPE9.31546; A FPR6.6062%, BPE10.21484. Mixed latency/CPU/storage/reservations preserved in four comparisons; no unconditional performance or equivalence claim. No blind E repeat queued; changed external-copy path is not called by YCSB.

New harness-copy-v2-release link PASS, exec18741 reaped0. measurement-plan-copy-raw-v1.json SHA8abea228d0efb16667e672f18755ab4f1bb847c4c6e2eeadb11e1cd006c5ec9d frozen. Read-only reuse qualification7checks PASS (exact completed control accepted; six altered cases rejected). Plan/launch preparation exec59662 reaped0. Runner-copy-v2 is now executed/frozen; do not edit.

Raw8M fixture ACTIVE unit axiom-ycsb-eval-relational-ingest-copy-raw-fixture-v1-20261106.service, MainPID1286567/startticks434877419, invocationc32356f032db4e6cab84bc0c1ec883de, started04:12:52Z. Tracking ingest-compaction-performance-v1/tracking-copy-raw-fixture-v1/tracked-service.status; results fixture-copy-raw-8m-v1/status.json; watcher67649. Existing read candidate is control, new ingest.o candidate. Full physical pre/post clears, exact established options. No stop applies. After both fixture arms PASS and unitinactive, submit already-sealed launch-copy-raw-1b-v1.json through track-copy-raw-1b-v1.py. It runs only fresh copy candidate and reuses fully verified measure-raw-1b-v2/candidate with exact provenance; no fresh large control. Then compare-copy-raw-lifecycles-v1.py measure-copy-raw-1b-v1, interpret all endpoints/resources; performance acceptance and broader production remain OPEN. Continue40-50s updates, no native builds/tests/archives during measurement.

2026-11-06T04:04:05.724827+00:00: Copy-v2 A/E still ACTIVE, same unit axiom-ycsb-eval-static-ingest-copy-v2-ae-v1-20261106.service MainPID1267494/startticks434725558, watcher72331. E COMPLETE/PASS03:55:22Z with all30M operations, 10K reopen, full physical pre/post resets and restored permissions. E171349ops/s, load3889480/s, peakRSS2090028KiB; below immediately preceding198697 but within earlier168386-181413 range, no final pair interpretation yet. A native workload active after load3829750/s, about299M operations at190s/1.57M per second. No stop applies.

Next-phase PREPARATION ONLY in ingest-compaction-performance-v1: build-harness-copy-v2.py; runner-copy-v2/bench with verify_copy_comparison.py; prepare-copy-raw-plan-v1.py; check-copy-control-reuse-v1.py; prepare-copy-launches-v1.py; track-copy-raw-fixture-v1.py and track-copy-raw-1b-v1.py; compare-copy-raw-lifecycles-v1.py; progress-copy-raw-v1.py. All13 Python files syntax-parsed, no controller/new harness/raw run executed. Runner explicitly gates same qualified source and completed A/E, full exact profile, sealed historical control + actual old models/reopens/reset evidence, and old process absence. Representative control is measure-raw-1b-v2/candidate, reused with original timestamps via explicit link; fixture executes both arms. Plan/harness/output/launch descriptions do NOT yet exist. After A/E: run four prepared comparisons and NEW assessment-v1.json, then link harness, seal measurement plan, run bounded read-only reuse-gate check, prepare launches, run raw8M fixture, then fresh raw1B candidate. Preserve settings and report every40-50s. Parent optimization and production/evaluation OPEN.

2026-11-06T03:49:00.986011+00:00: Copy-v2 qualification COMPLETE:7 Release,7ASan/UBSan,7TSan PASS; sanitizer logs clean; exact-fixture serial negative control PASS. Receipt ingest-compaction-performance-v1/qualification-copy-v2-v1.json. Original copy-v2-tsan attempt FAILED due omitted established TSAN_OPTIONS die_after_fork=0; unchanged binaries passed all7 using exact native-v16r5 recorded environment in copy-v2-tsan-continuation-v1. Both failures retained; no suppressed/rewritten run. Exec80132 reaped0; oldcontinuation3694 reaped1.

Fresh verified O3 YCSB build PASS, exec39268 reaped0. New A/E sequence ACTIVE: unit axiom-ycsb-eval-static-ingest-copy-v2-ae-v1-20261106.service, MainPID1267494/startticks434725558, invocation336b49dec1964413b494298a292fdedd, started03:47:33.819598Z. Packet performance-ingest-copy-v2-ae-v1; exact tracked-service.status and sequence-status.json authoritative. Source source-copy-v2 unchanged, manifest bceb6fc56fb30bfa05836e629fbd4ab6139360c3e389da6e4a40dffe6537f50c. E1B/30M then A1B/1B FIRST, full physical pre/post resets, same settings. Read-only progress watcher exec72331 prints40s updates. No stop request applies; old1095428 stop is inapplicable. Monitor40-50s, no native edits/builds/tests/archives during measurement.

After A/E complete/compare: build new raw range-move harness linking qualified ingest.o onto existing raw candidate; then raw8M model/reopen/reset fixture and raw1B candidate. Reuse completed measure-raw-1b-v2/candidate as unchanged control via explicit validated runner/report provenance (not implemented yet); do not repeat88-minute control gratuitously. Parent optimization/production/evaluation OPEN.

2026-11-06T03:41:51.505514+00:00: Import copy candidate v2 implemented/frozen in ingest-compaction-performance-v1/source-copy-v2; manifest bceb6fc56fb30bfa05836e629fbd4ab6139360c3e389da6e4a40dffe6537f50c,4120 entries. Exactly3 differences vs source-raw-common-v2: src/database_ingest.cpp, new tests/test_ingest_copy.cpp, CMake registration. Uses unchanged validation worker limit, inferred from manifest SST count; all checksummed/fsynced copies join BEFORE metadata load and all readers. Separate copy/validation buffers; no settings/TRLMap changes. Live target matches frozen source. V1 FAILED and preserved: metadata loader checks physical SST existence, so its earlier metadata-first staging order was invalid. V2 corrects ordering without weakening checks.

V2 Release7/7 PASS and ASan/UBSan7/7 PASS, final input seals PASS; sanitizer log scan clean. Exact same new overlap fixture linked to unchanged serial ingest fails precisely held=1 sibling=0 result=OK, so negative-control receipt PASS at copy-negative-v2/status.json. ThreadSanitizer qualification ACTIVE via qualify-copy-v2-continuation.py, exec3694; mode status copy-v2-tsan/status.json, overall copy-v2-continuation.json. PriorRelease exec43916 reaped0; failedv1 exec90989 reaped1. No representative benchmark active; raw nvme2 empty/root:disk0660 from completed raw1B pair.

Next: finish TSan and scan logs; finalize qualification receipt. A/E packet performance-ingest-copy-v2-ae-v1 PREPARED ONLY (tools/sequence/progress/build-command/preparation), no plan/seal/build/launch yet. After qualification finish final plan/tools seals, verified fresh O3 build using unchanged build_ycsb_verified.py, baseline reference and32 build jobs; run E1B/30M then A1B/1B FIRST, full physical pre/post reset per arm and40-50s reporting. Only after A/E: raw8M correctness fixture for new copy binary, then raw1B candidate. Reuse completed measure-raw-1b-v2/candidate as matched unchanged control if runner/report provenance is implemented and verified; do not gratuitously rerun that control. No raw-copy harness/runner/plan prepared yet. Existing report assessment-raw-1b-v2.json records prior completedpair (primary+0.760%, full-0.695%, RSS+0.329%), not meaningfulspeedup. Parent optimization and production remain OPEN; CI independent.

2026-11-06T03:25:02.566320+00:00: Raw1B v2 comparison COMPLETE/PASS; final reset/permissions PASS03:23:46Z, unit inactive/MainPID0/exit0, watcher87180 reaped0. Candidate full verified lifecycle5251.43s vs5288.18s (-0.695%); fixed work through natural maintenance1153.2434s vs1144.5487s (+0.760%); wait4 peakRSS5306560 vs5289144KiB (+0.329%). All model/reopen/four resets/config/routing-bounds gates PASS. No meaningful end-to-end speedup established. Reports: ingest-compaction-performance-v1/measure-raw-1b-v2-comparison-raw-v1.json and assessment-raw-1b-v2.json. A/E priority COMPLETE/PASS. No active native run or stop request. Next execute import-copy-decision-v1: remove serial independent-file copying using the unchanged validation concurrency limit and a complete-copy barrier, qualify correctness/memory, then A/E-first representative validation. Parent optimization/production/evaluation remain OPEN.

2026-11-06T02:56:35.654995+00:00: Candidate raw1B FIRST full1.5B model verification PASS in1650.72s (control1676.84s). Source1B DeleteRange/check complete; both DBs and raw pool closed, actual pool reopened1.10955s and destination reopened15.7991s. Durable lifecycle3591.22s vs3615.46s. SECOND full1.5B destination model verification now active; same1131193 controller/1187917 native, watcher87180. Final source reopen/check, closes, full physical reset and permissions still required. No overall result/acceptance yet. Read-only import-copy-decision-v1.json records the next bounded optimization after this pair; no native edit/build/test during measurement. Preserve A/E-first order for future changed binaries. Parent remains OPEN.

2026-11-06T02:41:36.158530+00:00: Candidate raw1B remains ACTIVE, same controller1131193/ticks433521911 and native1187917/ticks434055880; service survived tool-server restart unchanged. Current read-only watcher exec87180 supersedes lost watcher65021. Candidate import1105.83s, all500M writes acknowledged, Flush0.000007549s, natural maintenance46.6868s; first full1.5B verification underway, sampledRSS5309076KiB. Preliminary import+maintenance ~0.8% longer, no demonstrated improvement. Finish both full model checks, actual raw-pool reopen, source-delete check, final full physical reset and permission restoration. No stop request; old1095428 stop is inapplicable.

New report-only script ingest-compaction-performance-v1/compare-raw-lifecycles-v1.py prepared, syntax checked, not executed against active pair. It requires final PASS and validates raw reset/empty-start/model/reopen/profile/memory evidence; generates a new comparison-raw-v1 artifact without changing older reports. A/E priority already COMPLETE/PASS. No native edits/builds/tests/archives during measurement. Continue reporting every40-50s. Parent optimization remains OPEN; after final comparison choose next action from measured bottleneck, do not accept a speedup from this preliminary result.

2026-11-06T01:56:47.553464+00:00: Raw1B baseline/control COMPLETE, model/reopen PASS, full physical post-reset and permission restore PASS at01:55:44Z. Control: load342.622s, export450.002s, import1096.78s, fixed500M writes complete, Flush0.000008735s, natural maintenance46.9991s, destination1.5B model verification1676.84s, verified lifecycle5288.18s. Native exit0, wait4 peakRSS5289144KiB (sampled RSS peak about5291948KiB); raw pool peak occupied600361140224B. No candidate comparison yet; do not call optimization accepted.

Candidate ACTIVE native1187917/ticks434055880, started about01:55:57Z after its own full3750000000000B discard and empty2TiB pool proof. Same controller/unit1131193/ticks433521911, invocationcd66b735fa54444c83e1211075df7b05. Tracking ingest-compaction-performance-v1/tracking-raw-1b-v2/tracked-service.status; results measure-raw-1b-v2/status.json. Read-only progress watcher exec65021. Continue candidate load -> bundle -> import with500M fixed writes -> Flush/natural maintenance -> full model/delete/close/raw-pool reopen/model -> final full reset. Report every40–50s. No stop request; old stop on1095428 never applies. No native edits/builds/tests/archives during measured run. After both arms pass, NEW raw-aware comparison must include all phases, exact work, model/reopen/reset, RSS, routing bounds, FPR where measured, pool peaks, and import scratch-read overlap. Prior directory100M is not a raw baseline. A/E priority already COMPLETE/PASS; see performance-raw-read-ae-v1/assessment-v2.json and earlier checkpoint. Parent optimization/production/evaluation remain OPEN.

2026-11-06T00:27:22.425884+00:00: User-prioritized 1B A/E COMPLETE/PASS at00:24:10Z. E198697ops/s (prior168386/181413), A1555770ops/s (+1.119% vs1538550, +0.381% vsNov4). PeakRSS E2140700KiB (prior2178016/2130152), A2386952KiB (prior2402140; Nov4+3.08%). Full4 resets/reopens/configuration/errors gates PASS; unit inactive/MainPID0/exit0, root:disk0660 restored. Complete comparison and limitations: /mnt/nvme1/axiom-production-continuation-20261104/performance-raw-read-ae-v1/assessment-v2.json. E FPR6.0514% vs5.6410/5.6213 while BPE9.2691 vs9.6347/9.6140; no identical-quality claim. A final routing metrics intentionally suppressed by shutdown rollback-requires-reopen, durable_sources_retained=1; 10K reopen passed. No new native bug inferred or gratuitous rerun queued.

After fulfilling A/E order, resumed the already-qualified raw1B fixed-work import comparison, unchanged binaries/configuration/scale. ACTIVE unit axiom-ycsb-eval-relational-route-read-raw-1b-v2-20261106.service, MainPID1131193/ticks433521911, invocationcd66b735fa54444c83e1211075df7b05, started2026-11-06T00:26:57Z. Tracking /mnt/nvme1/axiom-production-continuation-20261104/ingest-compaction-performance-v1/tracking-raw-1b-v2/tracked-service.status; result /mnt/nvme1/axiom-production-continuation-20261104/ingest-compaction-performance-v1/measure-raw-1b-v2/status.json. New v2 namespace/result only; earlier interruptedv1 preserved and NOT a valid comparison. Old stoprequest23:55:21Z applies ONLY to old1095428, never to1131193. Control then candidate, each1B source+500M fixed writes, rawnvme2/2TiB, full physical reset pre/post. Report every40–50s and continue through both arms/model/reopen/reset. No native edits/builds/tests/archives during measurements. Adapt raw comparison report after completion; earlier directory100M is limited mechanism evidence, never the raw baseline. Parent optimization, production and comprehensive evaluation remain OPEN.

2026-11-06T00:01:43.200135+00:00: A/E sequence ACTIVE after verified fresh Release build PASS. Unit axiom-ycsb-eval-static-route-read-ae-v1-20261106.service, MainPID1111681/ticks433367394, invocation187271113b3a44d98bdabdaa19a29df8, started2026-11-06T00:01:12.202276+00:00. Packet /mnt/nvme1/axiom-production-continuation-20261104/performance-raw-read-ae-v1; tracked-service.status and sequence-status.json authoritative. E1B/30M then A1B/1B. Whole physical nvme2 reset before/after each arm, established2TiB capacity, settings unchanged. Binary b10857e5e01323d9fde2884949fe9042bae4e8438dd66a8766f3039622c8e1f0; formatter d9ae3d831be9fcd4ae0a8ad0d6968ebd98418e071e5559ac50177aa38f274129. No stop request applies to this replacement. Report every40–50s; no builds/tests/archives/native edits. Import experiments deferred until these requested checks finish; parents remain open.

2026-11-06 00:01Z preparation: Latest explicit user order: 1B YCSB E then A FIRST, before any further import/range-move experiment. Raw import unit axiom-ycsb-eval-relational-route-read-raw-1b-v1-20261105.service (MainPID1095428/ticks433253550, invocation3be6f40636674150a61b29b2e5912a25) stopped via exact guarded request2026-11-05T23:55:21Z; STOPPED receipt23:55:54Z. Full3750000000000B discard/empty2TiB reset PASS; root:disk0660 restored, MainPID0. Interrupted control export is NOT a performance result; candidate never ran. Old stop applies only to that identity.

Fresh verified Release YCSB build active from qualified source-raw-common-v2 under performance-raw-read-ae-v1 (exec85872), same O3/settings/harness. Next launch the frozen sequence there: E1B load/30M operations then A1B load/1B operations, raw nvme2, complete pre/post physical reset for each arm. Planned unit axiom-ycsb-eval-static-route-read-ae-v1-20261106.service is not yet launched. Monitor and report every40–50s. No tuning, other experiments, or native work during measurements. Compare both pre-optimization E results plus A and retain Nov4 baseline; parent optimization/production/evaluation remain OPEN. Further import testing is deferred behind A/E.

# Active parent objective — 2026-11-04 continuation

2026-11-05 23:40Z: User reaffirmed raw nvme2 for all representative Axiom runs.
Wrong directory1B launch cancelled before starting; unnecessary retention stopped.
Shared raw export compatibility and physical-device limit inheritance passed4
Release/4ASan gates; raw runner passed6 checks. Raw8M correctness pair is active,
then raw1B automatically, with full-device reset per arm and unchanged resources.
Exact identities and next actions are in continuation/ACTIVE.md. Old directory100M
is not raw performance evidence. Production and optimization parents remain open.

Import/compaction performance optimization is active under the user's 2026-11-05 authorization. See continuation/ACTIVE.md and continuation/20261105-ingest-compaction-performance-decision.md. Read overlap candidate passed initial Release/ASan gates; final invariant-preserving version and equal-work100M/1B measurements remain pending. No speedup claimed; all validated configuration and TRLMap memory/behavior contracts remain fixed.

Current update2026-11-05 20:29Z: the user-directed investigation of the100M
ingest pair identified the longer Flush's owner. Three flush workers waited for
L0 generation slots held by the imported100M-record run; a13.90s compaction
released them. The baseline did not encounter that allocation wait and left
its import compaction unfinished until Close/reopen (18.37s after reopen).
The26.21->40.84s comparison therefore includes different completed maintenance
and different concurrent write totals. The flush-latency increase is real;
overall performance improvement/regression is not isolated. Saved-log assertions
passed; no native source/configuration changes or new benchmark. Exact evidence
and remaining obligations are in docs/production/continuation/ACTIVE.md.

Historical update2026-11-05 19:50Z: requested E/A measurements and the single
identical-binary E repeat are complete. A workload-0.73% vs historical; E first
-5.89%, repeat+1.39% (7.74% above first current E). The initial E deficit did
not reproduce; do not call it an established code regression or claim complete
statistical equivalence. All lifecycles passed and raw storage is fully reset;
both services are inactive/exit0. Detailed resource/latency differences and
unfinished production work remain in the continuation checkpoint and
/mnt/nvme1/axiom-production-continuation-20261104/performance-v16r5-assessment-v1.json.
The broader production parent remains OPEN. No benchmark is active.

Historical update2026-11-05 19:42Z: full1B E/A completed with clean lifecycles and
unchanged settings. E workload168,386/s (-5.89%), A1,538,550/s (-0.73%);
RSS E-1.56%, A+3.74%. User correctly noted1% can be run-to-run noise.
E's extra10.49s aligns with an opening compaction finishing10.3s later, with
different merge work. One identical-binary E repeat is active to measure that
variability, under axiom-ycsb-eval-static-op4-v16r5-e-repeat-v1-20261105.service,
MainPID1011876, started19:42:32Z. See the continuation checkpoint for identities,
results and next commands. No performance all-clear or production completion
claim; further Go/RPC audit work remains deferred.

Historical update 2026-11-05 19:21Z: the user directed proceeding to the regression
fix's 1B E/A comparison without more audit work first. Performance packet
performance-v16r5-ea-v3 is ACTIVE under
axiom-ycsb-eval-static-op4-v16r5-ea-v3-20261105.service, MainPID992165,
started19:14:29Z. E completed its 1B load and is running30M workload operations;
A follows automatically with a fresh device reset. Validated settings remain
unchanged; only database storage goes on the raw device. Release and ASan/UBSan
passed; native TSan completed345/346 full cases, with only the Go launcher
dependency refusal. Further Go/RPC reconciliation and aggregate qualification
are deferred. Monitor the active pair and compare against the clean-device
baseline. Exact identities and next actions are in the continuation checkpoint.

Historical update2026-11-05 19:08Z: Release and ASan/UBSan remain fully qualified.
Native TSan session15337 is finishing rolling_sizing;344 of345 completed cases
passed. The sole failure is Go's pre-execution dependency auditor omitting the
standard resolver library, not a reported engine race. An exact metadata-only
Go recheck is prepared; the original failed receipt will remain preserved.
RPC/aggregate/performance v2 controllers supersede unexecuted v1. No benchmark
has started; performance and the full production parent remain unqualified.
Exact current paths/pins/order are in the continuation checkpoint.

Historical update2026-11-05 18:38Z: fresh v16r5 Release and ASan/UBSan each
passed all38 focused/all348 full cases and final input seals. ASan/UBSan has
zero sanitizer diagnostics; both processes exited0. Native TSan is active in
root session15337. Private RPC, final aggregate and exact representative E/A
remain. Performance is still unmeasured; source/configuration remain frozen.
The continuation checkpoint records exact identities and the unfinished plan.

Historical update2026-11-05 18:06Z: fresh v16r5 Release qualification PASS,
all38 focused/all348 full cases and final input seals; session81199 reaped0.
ASan/UBSan is active in root session58853. Native TSan, private RPC and final
aggregate remain before exact representative E/A. Artifact capacity checks
passed; source and configuration remain frozen. Performance is unmeasured.
The parent production plan remains open; see the continuation checkpoint.

Historical update2026-11-05 17:51Z: artifact-space recovery completed with both
build archives fully verified at their original paths. Fresh full v16r5 Release
qualification is active in root session81199; ASan, TSan, private RPC and final
aggregate follow serially. The exact-configuration E/A packet is prepared and
unexecuted. Performance is still unmeasured. See the continuation checkpoint
for source/controller pins, active identities and the unfinished parent plan.

Historical update2026-11-05 17:41Z: the first completed build archive is verified
and promoted with original paths and contents preserved. The second archive is
being verified in session68849. Fresh v16r5 native/RPC qualification and the
exact-configuration representative E/A packet are prepared, not yet executed.
Performance remains unmeasured. Detailed identities and next actions are in
the continuation checkpoint; the full production plan remains open.

Historical update2026-11-05 17:30Z: the minimal lock-order correction passed its
old-path negative control and5/5 exact-native checks each in Release, ASan/UBSan
and TSan, with no sanitizer reports and final seals PASS. Exactly those three
files are applied/captured as v16r5; full native/RPC qualification is prepared
and awaits verified artifact-space recovery. Archive promotion session39574 is
active; original build evidence remains retained while its replacement is
verified. Performance remains unmeasured and E/A follows full qualification.
The continuation checkpoint has current run identities, source/controller pins
and the next executable actions. No raw-device action or configuration change.

Historical update2026-11-05 17:09Z: v16r4 Release component covers348 cases
(343 unchanged native cases+5 corrected crash-fixture aliases), with original
quota-limited and lifecycle-assertion failures retained. Engine bytes match the
repairedv16r3 source. ASan/UBSan passed38focused/348full tests with no sanitizer
reports, final input seals PASS, session42216 reaped0. Native TSan focused36/37
passed; fused-allocation error publication reported lock-order inversion.
Session66876 reaped1, original failure and final seals retained. A minimal
isolated lock-scope correction and actual-lock fixture passed its exact-native
Release negative control and5/5 corrected cases. ASan recheck is active in root
session8977, then TSan. The first fixture-only compile failure is retained.
RPC, aggregate and representative performance remain required. No performance
acceptance or raw-device run yet. Details and source/controller pins are in the
continuation checkpoint.

The user explicitly rejected stopping after the first foundation and authorized
the full next sequence. Parent state, ownership and next executable action are
in `docs/production/continuation/ACTIVE.md`. Durable sessions/retry receipts,
bounded transactions and selected C API compatibility have component proofs.
Native v7r6 qualification combines full suites with focused corrections; it is
not a fresh all-green full-suite run. The 100M matched ingest pair completed
correctness/reopen/cleanup, but does not establish a performance win: shorter
import moved cost to the final flush and concurrent write counts differed.
Committed-SST extent validation passed its v8r2 component gates. Current work is
OP4 background-error admission and invariant/error containment: combined v13r2
passed 24 focused and all 334 Release tests. ASan/UBSan passed all 24 focused
tests and 333 of 334 full-suite tests; replay_bulk reached its 180-second timeout.
The unchanged-binary isolated replay passed in165.61 seconds with that same
timeout; the original failed full suite remains recorded. Native TSan covers
332 cases through331 original passes plus an exact-native corrected fixture
check; both separate RPC TSan cases passed. V13r2 component qualification is
PASS with all failures retained. The next eight-fix snapshot v15r1 failed its
focused Release gate:29/32 passed. Scalar/dense removal and governor fixture
corrections now pass against the exact unchanged native build, with original
failures retained. V15r2 contains only these three fixture corrections and
passed32focused/342full Release and ASan/UBSan cases, with no sanitizer reports.
Native TSan focused31/31 passed, but the full suite has failed relational_layer
with three data-race reports involving reused ring/compression-buffer addresses.
The full suite finished339/340PASS with that sole failure retained. A private
mapping-observation library pair passed build/ABI checks. The three-arm mapping
control now passed, followed by the exact unchanged-native relational recheck
in213.619 seconds with clean logs. Only private liburing mapping observation
and local linkage changed. Original full TSan failure remains recorded; the
339 original passes plus separate recheck and the two private-stack RPC cases
now have passing component qualification. The original failed native run is
retained. The RPC receipt also retains a final-seal failure caused by its own
CTest registration command overwriting a temporary log; a separate passing
reconciliation verifies the exact saved original log and all other inputs.
Neither original failure was relabeled. Final aggregate SHA256:
e574e1c9fa18b6a9aae9dcf3cd0e51d64ca4bf8554249d7b4f1a12c9cb74b684.
Six later reviewed fixes remain unqualified: fused allocation, eager widening,
migration collector allocation, per-SQE completion identity, staging mmap
refusal and WAL rotation path exhaustion. Their frozen v16r1 snapshot has now
been captured with a necessary Go runner correction that retains CMake runtime
library paths. Its focused Release gate failed35/38; the failures are three new
fixture setups. Retirement geometry and completion byte-ledger corrections now
pass as complete fixture-only checks against the unchanged native build. The
corrected fused fixture also passed its complete direct/native-epoch/streaming
cases with exact native archives and final seals unchanged. Exactly these three
fixture corrections are applied for v16r2. Its focused Release38/38 passed,
but the full Release suite failed337/348 with11 shutdown-related aborts.
An unchanged-native debugger capture isolates WaitBottomEpochRoutes asserting
normal completion after the scheduler obeyed a terminal stop. A staged two-file
correction propagates the explicit owner's stop/error after accepted work joins;
deterministic healthy/ENOSPC recovery checks and all13 exact-native rechecks
passed, including all11 previously failed cases. Exactly the two corrected
files are applied and captured as v16r3; its fresh full Release qualification
finished with38/38 focused passes and290/348 full passes after /tmp hit its
user quota. The failed run is retained. Verified archival scratch recovery and
a separate complete unchanged-binary Release recheck precede sanitizer/RPC
continuation. Current changes remain performance-unqualified; exact established
clean-device E/A comparison follows correctness before acceptance. Original failed evidence
remains intact. OP4/OP5 and the administration sequence remain open.
No benchmark is active.
A passing subtask is progress, not a stopping condition.

# Delivered: engine operability and single-node service foundation — 2026-11-04

The user authorized continuing the production plan without waiting for GitHub
runner registration. Current implementation and acceptance state:
`docs/production/20261104-server-foundation/ACTIVE.md`. Local gates passed:
293/293 release, 5/5 ASan/UBSan, and 3/3 native TSan checks, with zero reports.
The system gRPC library was not TSan-instrumented.

This work adds the native gRPC service, explicit mTLS/RBAC configuration, a C ABI,
and cold statistics/Prometheus output. It preserves engine/benchmark tuning and
uses isolated small directory correctness fixtures. No new raw-device benchmark
is part of this work. The completed benchmark provenance repair below remains
complete and separate. Graph/index-heavy evaluation stays deferred. Full
production qualification, advanced server sessions/retries, and distributed
operation remain separate unfinished work; this is not a production-ready claim.

# Complete: benchmark provenance and final validation repair — 2026-11-04

See `bench/checkpoints/20261104-agent-repair/ACTIVE.md` for the current state.
The pin-window fix was implemented in `0528f48`, followed by memtable hazard
retirement (`f22dd90`) and empty-set flush handling (`1843db6`). The older
"still open" pin proposal below is historical. Prior YCSB results linked an old
rinne archive and do not qualify that fix. Final-tree ASan/UBSan and TSan each
passed 289/289 with zero reports, and fixed first-disk-growth passed 30/30.
Unmodified main `cfcb190` full rolling-sizing passed 29/30; run 10 reproduced
the historical intermediate-tier fixture race. The finished coordinator keeps
that failure recorded; all final-tree correctness gates passed.

The corrected-binary 1B E/A sequence completed, but retained unrelated raw-pool
catalog entries and is invalid for clean-device comparability. The completed
200M matched-catalog diagnostic likewise does not qualify the requested clean
setup. The user's latest direction requires complete raw NVMe reset between
independent benchmark lifecycles, only database storage on raw, and all logs,
reports and other artifacts elsewhere. Load/workload/verification/reopen stay
within one lifecycle; each independent arm begins clean. Preserve the validated
2 TiB logical capacity. This supersedes historical retained-pool instructions.
The initial full-device discard/format of `/dev/nvme2n1` passed at 20:43:26 UTC,
with an empty root-only catalog and unchanged 2 TiB capacity. Mandatory runner
checks, the final 28 Python tests and independent review passed. Full physical reset
and empty 2 TiB format are enforced before and after each arm; success also
requires empty final storage and restored permissions. Clean E then A PASSED
at 21:13:24 UTC, started 20:50:07 UTC under
`axiom-ycsb-eval-static-clean-ea-20261104.service`, controller PID 3893931,
invocation `4443863296364183ad9199f9ffa790d0`. The unit is inactive, MainPID 0;
raw storage is empty and `root:disk 0660` restored. Both 10K-read reopens and
all pre/post reset checks passed. Frozen tools and tracked status are under
`/mnt/nvme1/axiom-repair-20261104/clean-device`.

Clean E: load 3,946,000 operations/s, workload 178,921 operations/s, peak RSS
2,212,516 KiB. Clean A: load 3,892,900 operations/s, workload 1,549,870
operations/s, peak RSS 2,315,540 KiB. Both loaded 1B records; E ran 30M
operations and A ran 1B. The same corrected binary/configuration/environment
previously measured shared-pool peaks of 2,363,044 KiB (E) and 2,509,556 KiB
(A), decreases of 6.37% and 7.73%. Direct extent-map allocation capacity fell
about 36.4 MiB per arm. The finalized comparison is
`/mnt/nvme1/axiom-repair-20261104/clean-device/memory-comparison-ea.json`.
This is a storage-population comparison, not a memory-optimization claim or
exact byte attribution; single runs do not isolate every contributor.

This repair is COMPLETE. The verified builder now automatically emits the
formatter helper and manifest, and the bisect default supports the new build.
Fresh-build verification passed at 21:16:50 UTC, with PASS evidence in
`/mnt/nvme1/axiom-repair-20261104/tooling-repro-build/build-manifest.json`
and `formatter-manifest.json` alongside it; the service is inactive, MainPID 0.
These final tooling changes do not change the engine. The larger
production/evaluation backlog remains separate. Historical records below are
preserved.

# ThreadSanitizer census and portable build — 2026-11-03

Portable build: `-DAXIOM_MARCH=` (default `native`, the existing flags); `ci/run_suite.py
--mode portable` builds for x86-64-v2 and passed 289/289 (all 405 compile commands
x86-64-v2). The only CPU-specific code is `pause` and SSE2 streaming stores.

First whole-suite ThreadSanitizer run (`--mode tsan`, `87e9a1d`; Debug -O1, gcc 15.2;
`/mnt/nvme1/ci/tsan-census-87e9a1d`): 85 of 289 tests failed, 697 reports at 19 distinct
locations. Classified, none yet shown to lose data or deadlock:

- Lock-order inversions (244 reports, 21 distinct cycles). 243 pass through
  `CreateSnapshot`'s fenced path, which holds `batch_write_mutex_` exclusively; each of
  those cycles also needs a range-batch writer (holds it exclusively) or a point-batch
  writer (holds it shared, `LockSharedBatchPreparation`), so the two threads can never
  hold their first locks at once. TSan does not model the outer lock. The other report
  (`test_trl_migration_concurrency`) joins two different mutexes of two TRLMaps built one
  after the other at the same stack address; TSan names a `std::mutex` by address and is
  never told it was destroyed.
- `lib/rinne` handle table and relocation (10 groups, ~445 reports): the pin protocol is
  deliberately unfenced (documented residual at `is_handle_pinned`, ~1e-12 per check;
  `RINNE_PINCHECK_MEMBARRIER` is the provable option). TSan sees no ordering. One pattern is
  a formal race regardless: the ghost-slab drain reads pins of a handle number that was freed
  and reused, while `HandleTable::insert` initialises it with plain stores.
- `TRLMap::GetMemoryBreakdown()` reads chunk sizes without chunk locks while migrations
  change them (8 reports): statistics may be momentarily wrong.
- TSan effects: 15 tests timed out from the slowdown (10 also had reports); `ingest` and
  `ingest_streaming` start threads after fork (TSan refuses); `caller_slack` measures CPU.

Author's rule (2026-11-04): a TSan finding that cannot happen in normal operation is not
tested. Applied: `tests/tsan.supp` suppresses the 244 lock-order reports (patterns
`WriteSequenceDomain::BeginSnapshotBoundary(` and `Memtable::ProtectSnapshotBoundary(`,
both called only from the fenced snapshot path, and the test function
`BoundedBackgroundWave`); the TSan tier runs with `die_after_fork=0` (the engine never
forks; the crash tests' children do). Second whole-suite run with these
(`/mnt/nvme1/ci/tsan-supp-00472ee`, same build): 45 of 289 failed (was 85), 450 reports
(was 697), 0 lock-order reports; `ingest`, `ingest_streaming` and the snapshot/batch
tests pass. The 45: 15 timeouts (same count as before) and 30 with reports, all of the
`lib/rinne` handle-table/relocation kind (442 + 1 relocation copy) or the TRLMap
statistics kind (7). `uring_eintr` failed for the first time with 2 `lib/rinne` reports;
`caller_slack` passed this time.

Fixed 2026-11-04 (author: fix all of it; performance must not be affected). Release
machine code was compared function by function with `8127582` (objdump of every
`axiom_core`/`rinne_rt` object, `/mnt/nvme1/ci/objdiff-20261104`): 44 of 46 objects are
identical, including all of TRLMap, all of `lib/rinne` and every read/write-path function;
the rest differ only in `CompactRuns` (once per merge), the size estimate, the
constructor, debug output and layout.

- `lib/rinne`: the unpin is a release store (same `mov`); `HandleTable::insert` uses
  relaxed atomic stores and every spin step also yields, both in TSan builds only. The
  yield fixed a TSan-only livelock: 31 threads spinning on an installing slab kept its
  publishing store out of TSan's per-address lock (`rinne_donor_convoy` >7 min, now ~1 s).
- TRLMap statistics: chunk count/handle stores and the unlocked walk's loads are relaxed
  atomics in TSan builds only (as atomics in release the adjacent stores stopped merging).
- Compaction log lines (`[tiering] merge ... phases`, `route-transfer*`) no longer set
  `std::fixed`/`setprecision` on the shared `std::cerr`; each is formatted in its own
  stream and prints as before. Two merges finishing together raced on cerr.
- Size estimates (`ApproximateDiskBytes`, `src/database_size.cpp`) count an in-flight merge
  once, as reads do: a pending output only inside its `published_key_ranges`, its inputs
  only in the gaps. Mid-merge estimates read 3,231,744 B and 528,384 B where the settled
  layout gives 2,154,496 B; `range_export` failed in 5/8, then 10/24 concurrent TSan copies,
  now 0/24.
- TSan tier: `detect_deadlocks=0` for `transaction_lock_manager` and the four
  `relational_layer` tests (one lock-manager request holds more than TSan's 128-lock
  tracker limit; TSan failed an internal CHECK and deadlocked itself); explicit timeouts
  ×6 (largest measured 2.95×); `caller_slack` runs alone.

Result on the fixed tree (`/mnt/nvme1/ci/final-gates-20261104`): release 289/289,
ASan/UBSan 289/289, TSan 288/289 with 0 reports; the one failure (`caller_slack`,
preempted under parallel TSan load) passed alone and now runs alone in that tier. Confirmed on
the committed `8acfc23` (`/mnt/nvme1/ci/tsan-8acfc23`): TSan 289/289, 0 reports, 1,186 s.

Still open, needs the author: the documented ~1e-12 pin-check store-buffer window
(`is_handle_pinned`). A provable closure without a per-check fence is proposed (pin stores
before reading donor territory; relocators wait for the existing base-advance membarrier);
it changes release code and needs a benchmark.

# Cluster primitives, faster restart/ingest/export, WAL fix, CI runner — 2026-11-03

Branch `feat/cluster-primitives-20261103` (not pushed), details in
`docs/production/cluster-primitives.md`. Commits: `15d42db` range export and size
estimates; `e2d45ec` replay on one lane per hardware thread (1B-key reopen 22.8 s ->
8.0 s); `26b4861` corruption-test race; `ccae3bb` WAL reader refused recovery after
1-7 bytes of page padding (also on main); `fca95b0` ingest 186.3 s -> 19.96 s for 100M
keys; `91b6611` parallel export 141.4 s -> 29.3 s (a whole 100M range move ~49 s);
CI runner `ci/run_suite.py` with `rolling_sizing` on RUN_SERIAL; `74aa18a` GitHub
Actions workflow on self-hosted runners labelled `axiom-ci` (the author chose GitHub
Actions; no runner registered yet).

Fixed: `bottom_epoch_crash_recovery` failed once under full-suite parallel load (release
self-test 2 of the CI runner): right after `Shutdown()` the route transient ledger
still held 25,785 bytes (`map-transient-live`, `gate-live`). `Shutdown()` never joined
the routing-map governor (only `~Database` did, since `01f0278`). The failing log
shows a level-5 relayout (one parent at a time, largest parent 25,982 B) logging its
completion after the test's error line, i.e. still running when the test read the
ledger. In 160 diagnostic runs, 8 at a time, a relayout started during shutdown once
and the ledger was 0 at every `Shutdown()` return; the failure was not reproduced on
demand. `Shutdown()` now joins the governor after the last writer, flush and
compaction; the map stays until destruction for routing observers. Whole suite with the
change: release 289/289, sanitizer 289/289.

Open: ingest still pauses writers to its whole family and flushes all memtables; a
narrower design is proposed to the author.

# Whole unit suite green in release and sanitizer builds — 2026-11-03

DevOps checklist first step 2. Earlier qualifications ran a 107-test subset; the
whole suite (every registered ctest except `^(database_nowal_rotation|fuzzer|zstreamtest)$`)
had never been run. On `ba99b4d` it found 1 release failure (295 tests) and 5
Debug ASan/UBSan failures; four were also red on unmodified main `afa89e0`.
Fixed in `3c07575` (test byte positions predated page checksums), `b557084`
(stack-naming helper named ASan's fake stack), `15a8bf8` (sanitizer wait room,
no check changed) and `39ecb2a` (fused L0 promotion commented out at the
author's direction, marker `FUSED-L0-DISABLED`; it was off in every production
profile). Final runs on the committed source: 288/288 release in 174.6 s and
288/288 sanitizer in 535.9 s, 8 tests in parallel
(`/mnt/nvme1/axiom-devops.20261103/census-fixes3-*`, runner `census.py`). The
whole release suite fits the plan's 20-minute pre-merge budget.

# M9 relational layer — paused; M10 deferred; next deployment and DevOps, 2026-11-03

Branch `feat/relational-layer-20261027` (not pushed). REL-1..REL-5 are implemented
and the full-scale comparisons are recorded: the order workload without foreign
keys (`docs/relational_innodb_comparison.md`, latest Axiom
`bench/checkpoints/20261030-wal-catalog-overlap/RESULT.md`), with nine foreign
keys and four secondary indexes against PostgreSQL, InnoDB, MyRocks and SQLite
(`bench/checkpoints/20261030-relational-fk/RESULT.md`), and online index builds
(`bench/checkpoints/20261031-index-build/RESULT.md`). One run per engine in each.

Deferred by the author ("save this for later"): the index-heavy read series. Saved
design: reuse the foreign-key series' four-index load (`orders_by_customer`,
`stocks_by_item`, `lines_by_stock`, `histories_by_customer`) with no schema, index
or accepted-SQL change; add only new read request types in every engine — a
(warehouse, item) lookup in `lines_by_stock` followed by fetching the line, 10–100
entry range scans in the same index, reads answered from index columns alone, and
those reads mixed with the existing writes. Estimate: 4–6 h of driver work and
qualification, then about 15 h per round of four engines (load, four 600 s + 1,800 s
mixes, index counts, reopen), about 30 h for the plan's two rounds.

Future work, not pursued: one range lock and one range check per backfill batch
(patch and measurements in the index-build RESULT), read-ahead for long scans,
pacing builders while clients are busy. M10 (graph layer, GR-1..GR-3) was also
deferred by the author the same day. Next: deployment infrastructure and DevOps
(`docs/deployment_platform_plan.md`, `docs/devops_checklist.md`).

# Main integration — 2026-10-27

The user requested committing the accepted stack to main. The qualified
performance changes, refresh-deletion fix, WAL hardening and page checksums are
included with their tests, documentation and recorded benchmark tooling. See
`bench/checkpoints/20261027-main-integration/README.md` for source identity and
preservation details. Native source and validated configuration are unchanged
from the completed qualification and TX/A5B/E5B sequence. No benchmark is active.
The broader publishable-product objective remains open; historical entries below
describe their state at the time and do not authorize restarting old runs.

# Page checksum implementation and measurements — 2026-10-27

The user approved the simple checksum format and requested efficient implementation
followed by representative benchmarking. The implementation uses a four-byte
XXH3 trailer, metadata v8, verified cache admission and the existing durable
file-number reservation as its old-reader barrier. See `docs/format_v2.md` and
`bench/checkpoints/20261027-page-checksums/README.md` and `status.json` in that
directory. Qualification passed: 107 release and 107 ASan/UBSan checks, four
old/new binary compatibility cases, plus corruption regression and cache-hit
verification checks. The requested TX → fresh A5B → fresh E5B sequence completed
with validation, reopen, transient memory bounds, namespace retirement and
permission restoration passing. Rates were 62,494.75 commits/s, 2,208,880 ops/s
and 179,365 ops/s, respectively: +0.09%, -2.85% and +0.61% against accepted
pre-checksum TX/A runs and the E repeat. These are independent runs, not proof
of zero overhead; the report retains the A slowdown and all tail/lifecycle costs.
No configuration or shared-harness changes were made. The user accepted the
observed variation after the complete sequence. Implementation remains
uncommitted; the publishable-product objective remains open.

UPDATE 2026-10-27: Product-readiness work resumed after the user accepted the
qualified TRLMap refresh-deletion fix. Parent product objective remains OPEN;
this is not a request to resume the historical optimization runs below.
Current work is durable recovery and WAL-enabled feature coverage. Newest-WAL
tail repair, rejection of older/interior corruption, and WAL-backed family-drop
completion are implemented. All 90 selected tests PASS in release and
ASan/UBSan, including 30 tail-recovery cases and six family-drop crash/error
cases on each routing path. No representative benchmark or configuration change.
Current checkpoint: bench/checkpoints/20261027-durability-hardening/status.json.
Evidence: /mnt/ebs-archive/axiom-durability-hardening.20261027.
The page-checksum proposal was subsequently approved, implemented and benchmarked
as recorded above. Branch consolidation remains uncommitted; primary
main checkout is untouched. CI/packaging/operability, C API, relational M9,
graph M10, remaining evaluation and deployment phases are still required.

UPDATE 2026-10-09T17:10:59.256663+00:00: Parent ACTIVE. Completed snapshot-cut162114 PASS: measured52,663.949024/s (+11.707% versus committed47,144.641597; +0.822% retained Rocks52,234.724766),94,795,525 measured commits. Four means beat Rocks; Stock14.336761ms and aggregate tails remain worse. Severe compaction minimum1,954.513/s unresolved. Updated/reopened exact counters+10k relations PASS; reopen64.419043s/close1.159906s. Source403/frozen1434/DSO14 integrity PASS; resource80775 and review91423 reaped actual0; all processes gone/raw root:disk0660. Full root archive62,737,248B/SHA18689fe97bda0772a0648718ebb0706e8db9c775a745fe783ca5ab6c50e5dad7/fullcomparePASS, archive actual0. User authorizes commit this completed improvement, then continue per-level migration/local-coordinate/shared-budget compaction fix; no new Rocks/settings. No active benchmark. Next stage exact source/library, held-deep/shallow-progress frozen baseline failure, implement and qualify before fresh Axiom proof.

UPDATE 2026-10-09T16:51:05.870621+00:00: Parent ACTIVE. User directs per-level migration ownership for disjoint TRLMap levels and dynamic pacing without hard global staging promotion. Current frozen snapshot-cut162114 stays active/main1738522/native1738626/resource80775. Read-only source/log evidence: Layout::mig is singleton; PrepareLevelForActiveIncoming growth refuses unrelated active staging; deep optional bucket56/tier3->4 producer618.470–723.949s owns epoch79; required tiers0/1 incoming-growth repeatedly blocked. Pacer finite0.948–2.052GB/s initially, but107 exact-staging range promotions/372byte-control samples; terminal unlimited.700–720s~1,985/s, modifying attempts50–54ms vsRO5–10ms; raw5.1–5.5GB/s/native12cores; recovers56–61k/s after723–730s completion. One-secondminimum1,954.513/s,no zeros so far. Decision /tmp/axiom-disjoint-migrations-decision.md: per-level immutable migration state/local authority coordinates, exact-owner release and independently composed completion, one shared existing transient allowance; deterministic held-deep/shallow-progress baseline-fail/candidate-pass. Preserve active source403 through full cleanup/model/reopen/reap80775actual0/completion archive; then native implementation under flock and required gates/fresh proof. No config/newRocks/extra commit/subagents/stop. Snapshot spin/direct StockLevel timing gap remains separate, do not claim old profiles explain current candidate.

UPDATE 2026-10-09T16:41:08.954287+00:00: Parent ACTIVE. Fresh snapshot-cut162114 remains RUNNING, native1738626/main1738522/unit axiom-ycsb-eval-relational-snapshot-cut-162114.service/resource exec80775 ACTIVE. Source403/native/config FROZEN through cleanup and model/reopen. At mixed799.776s: measurement8,159,116 commits/40,841.233 per second, recent56,957.043/s; StockLevel recent14.150ms remains behind retained Rocks9.129ms. Warmup alone is not a win. User requests examine reducing snapshot wait. Current ReadBoundary still drains all earlier images using State::WaitBefore mutex/scan/yield; reader-to-reader and later-publication gates removed. Older completed cut alone would omit already acknowledged out-of-order commits, so not a valid fix. Next after frozen arm: attribute current StockLevel scan/points/snapshot and actual pending-writer completion versus runnable delay before choosing signaling or a representation change. Root mirroring temporarily refused below1GiB; /tmp is separate tmpfs so inactive fixture relocation20932 actual0 preserved bytes but freed no ROOT space. Exact inactive historical run directories on real root losslessly relocated with original symlinks, full SHA/metadata/fsync/unused checks; exec59567 actual0, receipt inactive-root-run-relocation.json, root896,700,416 to2,831,167,488B. Canonical root archives/active files unchanged; mirroring resumed successfully16:40:02. Continue observe every40-50s, finish600+1800/updated+reopened models/close; reap80775actual0 before completion review/archive/any native mutation. No config/newRocks/commit/subagents/stop; a negative candidate does not complete parent.

UPDATE 2026-10-09T16:23:42.224658+00:00: Parent ACTIVE. Revisedsnapshotcut fullyqualified:24855actual0 reaped; domainindependencePASS/frozenv1DBEXPECTEDFAIL/focusedv410PASS/coretyvmpt0366+actualfallback+finiteEIOretryPASS/fullconsistentSan308808poPASS/workload26m89p40bothboundedmodels/history/reopen/96/preflightPASS, exact403sources. Currentfullqualb2522vfl. Source/binaries/config nowFROZEN throughoutfreshrepresentative; NO native edits/builds/tests/capture/archive/retirementwhiletrackedrunactive. Qualifiedfullroot55428actual0/330,467,184B/SHAa57143c1aa817fbb94f0f62266c88095e8f9504079e44e32e0fcd3d8028b40c6/fullcomparePASS, rootfree1.364GB. Retirement71111actual0 n61029o7only4916exactinactive140316namespaceSSTs312,752,472,064B; allother208637catalognodes/extentsidentical, rawfree915,052,429,312B; latestegyqcontinuationvalidatedandfullyarchivedprior. Oneprematureprepareflockrefusedwithoutmutationwhile71111active; afteractual0prepare85671actual0PASSprofileSHAbcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234. Freshsnapshotcut RUNNING packet/mnt/nvme1/axiom-relational-snapshot-cut.20261009.162114, unitaxiom-ycsb-eval-relational-snapshot-cut-162114.service, main1738522, steps[{'name': 'axiom', 'command': ['/mnt/nvme1/axiom-relational-snapshot-cut.20261009.162114/axiom-relational-mixed', '--db', '/mnt/nvme1/axiom-snapshot-throughput.20261006.ide_rx2y/axiom/representative/db/axiom-relational-snapshot-cut.20261009.162114-relational-mixed', '--profile', 'validated-production-v1', '--profile-lock', '/mnt/nvme1/axiom-relational-snapshot-cut.20261009.162114/snapshot_production_profile.json', '--target-records', '1000000000', '--districts', '10', '--customers', '3000', '--items', '100000', '--orders', '3000', '--lines', '10', '--stock-window', '20', '--stock-threshold', '20', '--writers', '16', '--readers', '96', '--seconds', '1800', '--queries', '10000', '--value-bytes', '128', '--validation-keys', '10000', '--mixed-profile', '/mnt/nvme1/axiom-relational-snapshot-cut.20261009.162114/relational_mixed_profile.json'], 'started_utc': '2026-10-09T16:22:17Z', 'pid': 1738626, 'start_ticks': '197333964'}], resources80775ACTIVE identities[{'engine': 'axiom', 'native_pid': 1738626, 'start_ticks': '197333964', 'sampler_pid': 1738978, 'started_utc': '2026-10-09T16:22:27.512422+00:00'}]; launch70858actual0. Samefresh999561142seed/96tx/16load/600recordedwarm+1800measurement/allsettingsrawnvme2; AxiomONLY/retainedRocks212852+best47k000018; no newRocks/config/commit/subagents/stop. At16:22:35load65,191,872/15.0003s(~4.346M/s), provisional. Rawactivepermissionsubuntu0600 mustrestoreoncompletion. Monitorobserve-snapshot-cut.py ROOTevery40-50s withphasecounts/rates; no morethan60s betweenupdates. Nextcomplete600+1800/nativeupdated+reopenedmodels, reap80775actual0/finalmirror/finish-snapshot-cut-observers.py ROOT80775, complete-snapshot-cut-review.py underflock/reap0/all5/resources/stalls/source/readonlypool, fullcompletedrootarchive; compareall5means/tails+totalagainstretainedcontrols. Negativearmdoesnotfinishparent. Ifnegativecollectonlyspecificmissingobservation/newsourcefrozenpostrun; prospectivecapturehelpernowexcludespre-mixedlookbackbutoriginalcompletedegyqfirsttriggerfailurepreserved.

UPDATE 2026-10-09T16:08:33.508649+00:00: Parent ACTIVE. User resource-conditioned profiling delivered: egyq1ojk exactold403native/442frozen/14DSO/config/modelbefore+after+reopen/PIDs/rawrestore PASS; sampler26699actual0/completion82489actual0/decode12475actual0/review92242actual0/fullarchive79955actual0 allreaped. Completedroot641,512,032B/SHA17e30d94ec238e49db778c41c7a9bd127cb4dbc5374401f5a9ab9cb49ca04cc0/fullcomparePASS. Each3captures96callers/zeroLoss/no repeatedOUT/IN; rawnegativeidentityhandled; CPUdirectIPcomplete/fullstacksLIMITED, wakeupmissing/censoredexplicit. Firstlow_io triggerREJECTED(pre-mixedlookback); actualstartup2,373.605MiB/s. CPU-pressureactual1,636.365MiB/s/20.220runnableequivalents/125usFGreadmean; highIO5,259.462MiB/s/69.342blockedequivalents/531usFGreadmean. Commonpublication/snapshotownerblockingremains; separatedevicecontentionmeasured, no configchanges. All findings in20261009-transaction-fence-wait-profile.md anddecision. LatestcurrentDBcontinuationnowegyq1ojk/diagnostic.jsonl SHA1f76e8913581cc356895d6e813f637683411cd8b323790937468429051e69a06, original140316JSONLunchangedcc75296d..., DBretained. Additionallosslessunused3rootbuildrelocation51062actual0 preservingSHA/owner/mode/fsync/originalsymlinks/canonicalarchives yieldsroot1.697GB; receiptevidence/resource-root-relocation.json. Replacementcutreviewprovedunnecessaryreader-to-readeredge: minimaldomainEXPECTEDFAIL, frozenqualifiedcutv1 DB EXPECTEDFAIL; all403v1sources/corelibpreservedstage/reader-progress-proof/before. Corrected3nativefilesundernonblockingbenchmarkflock: per-slotreadrolepinsGCbutexcludedfromwriterdrain, SCtransition/reuse/staticunchangedslotfootprint, domain+DBprogress/history/delete/flush/budgetregressions. Newqual24855ACTIVE underflock; domain-afterPASS/frozenDBEXPECTEDFAIL, focusedv4building. Currentstage1xuodw4m remains, oldcore1cxvv9yd/sanvkzlrwho/workloadtksqyl2u PASSbelongv1andmustNOTqualifynewsource; freshgate markerswillreplaceafterfocus. Nextmonitor40-50s/reap24855actual0/allnewsource403core/San/workloadPASS, retire ONLY exact archivedinactive140316namespace withlatestegyqcontinuation, prepare+archivequalifiedsnapshotcut andfreshunchanged1B/96/16/600+1800Axiomproof againstretained47k/Rocks. No newRocks/config/commit/subagents/stop. Do notendafterqualification ornegativecandidate.

UPDATE 2026-10-09T15:49:10.103857+00:00: Parent ACTIVE. Latest user instruction requires profiling observed low-I/O, I/O-contention and CPU-contention periods before further design guesses. Snapshot-cut outer delivery qualification33686 reaped actual0: frozen-prior independent-publication EXPECTED_FAIL, revised batch-cut fixture passes prior all3modes, candidate focused10/10, clean core66+uringfallback+finiteEIO/retry PASS1cxvv9yd, consistent ASan/UBSan PASSvkzlrwho, bounded both-adapter/history/reopen/96/preflights PASStksqyl2u, source403 exact. No performance claim or new commit. Full old profile archive33479ee...verified before edits, original xr3 unchanged. External raw-identity recovery58898actual0 v725amy4 restores exactly11 synthesized-negative-header events;96callers/no repeatedOUT/IN/negative,94duplicates, boundarycensored. Resource review sewi_clh excludes discontinuous disk timing counters; prior derived uwv81aj0 superseded, no latency/queue claim from its wrap assumption. Existing capture lowI/O~1022.745MiB/s/19sampledgauge/26.256cores; fresh warm100-110s5123.929MiB/s/62gauge/15.434cores/9219/s is uncaptured high-traffic condition. Next ACTIVE targeted diagnostic egyq1ojk unitaxiom-ycsb-eval-resource-conditioned-154720.service on exactold403nativeSHA31ba4e54/config/latestxr3continuation;120s/no representative claim, existing12scapturebudget split resource triggers, allworkerCPU/switch/wakeup/rawnvme2issue-complete; resource exec26699ACTIVE. Recorder20607actual1 bareCPUname assertion preserved4hnn163r, samecapture validationactual0 qualification-v2 PASS4365pairs/1413issue+complete/zeroLoss. Qualifiedroot32,832,464B/SHAefdb10.../fullcomparePASS. Latest DBretained/no retirement/no newRocks/config/stop/subagents. Monitor40-50s, reap26699actual0/nativevalidation/reopen+restore, validatecurrent403archivedsources ratherthan pendingcandidateworktree, independently verify conditions/capturecoverage; archivecompleteddiag and preservelatestcontinuation. Then use measured causes/qualifiedcut and fresh unchangedAxiomproof, all5best+Rocks; continue unfinishedparent. Report bench/workloads/results/20261009-transaction-fence-wait-profile.md.

UPDATE 2026-10-09T14:54:41.416995+00:00: Parent ACTIVE. Fence-wait140316 COMPLETE native/updated/reopen/source403/packet982/DSO14/PIDs/observerPASS; resource52329actual0/review86533actual0 reaped, fullrootactual0/59583641B/SHAeaf972ab41cd7b53af4fb27bed47f2937c90bfe45a7b2c24dac98ad31433ede3/fullcomparePASS BEFOREcontinuation. Final45818.676036/s (82474022/1800.008842), warm43606.043911/all45265.742361; rejected -2.8125%best47k/-12.282%Rocks. MeansmsNO1.993994/Pay1.246668/OS2.636744/Del3.512482/Stock10.027182, remainingRocksNO/Pay/Stock; all5tails/reportpreserved. Peak4.56953GiB/CPU.563996mscommit, close.987479/reopen59.719612/final.977840s. OriginalJSONLcc75296d...1ff8f06 unchanged; currentDBretainedandnowcontinuationRUNNING. Losslessunusedbuild-storage relocation77963actual0/SHA+owner+mode+fsync+allprocessunused/originalsymlink, rootfree1.616GB; canonicalarchivesuntouched. Filteredrecorder95815actual0 PASS yuic375t/native2TIDs/bothCPU+IN+OUT/1434pairs2.104727s/negative0/lost0/perf2944584B. Directproductionparser proof initialassertionnonexistentALLcountFAILpreserved; correctedsumdisjointcategorycounts samefrozentrace/independent1434pairs+timeexactPASS actual0. CurrentparserSHAaab704a294f3c371c9fde26b1c42ffe82ccfe69cece679e67853abca1e50d934; productionprepguardsit. Changed-path diagnostic RUNNING /mnt/nvme1/axiom-filtered-fence-model-profile.20261009.xr3vjcoq unitaxiom-ycsb-eval-relational-filtered-fence-profile-145329.service main1606089 sampler{'state': 'RUNNING', 'supervisor_pid': 1606138, 'started_utc': '2026-10-09T14:53:44.759345+00:00', 'native_pid': 1606116, 'native_start_ticks': '196801887', 'command': ['/usr/bin/python3', '/mnt/nvme1/axiom-filtered-fence-model-profile.20261009.xr3vjcoq/resource-sample.py', '/mnt/nvme1/axiom-filtered-fence-model-profile.20261009.xr3vjcoq/telemetry', '1606116', '196801887'], 'sampler_pid': 1606139}, resource35401ACTIVE/launchactual0. Qualifiedfullrootactual0/32636098B/SHAce92d7b05c521b6cb4755b1ae45c096323b53615755af42b9a4225779e071517/fullcomparePASS. Same403native/source/96+16/120diag/middle12s/CPU99Hz DWARF installeddefaultstack+schedFPnative-maincommfilterbothdirections/no globalSWITCHmetadata/no host/buffer/nativeflagchanges. NativeprofileSHA31ba4e54...31cc5d. Nextobserve-filtered-fence-profile.py every40-50s throughinitialopen/beforemodel/mixedcapture/aftermodel/reopen. Reap35401actual0/finalmirror/finish-filtered-fence-profile-observers.py35401, check-filtered-fence-profile.py underflock/reap0(bindslatestvalidatedcontinuation), decode-model.py underflock/reap0 exact96CPU/waitcoverage/lost0/negative0/OUT-INpairs andall5sourceownerattribution; fullcompletedfilteredprofilearchiveactual0 BEFOREnativeedit. Then implementevidence-backedcommoncorrection/fullgates/freshunchangedAxiomproof; no endafterdiagnostic/negativecandidate. No newRocks/config/extra commit/subagents/stop; best47k4cafbd4committed. Currentrawpermissionsactiveubuntu0600 mustrestorerootdisk0660oncompletion. No retiredcurrentDB/continuationreclaimwhileactive.

UPDATE 2026-10-09T14:45:17.958760+00:00: Parent ACTIVE. Fence-wait140316 stillRUNNING native1588101ticks196501899/main1588000/sampler1588349/resource52329ACTIVE/launch37035actual0; frozen403source/982packetfiles/config/binaries unchanged. At2129.145778mixed/1529.145778measured:70604655commits/46172.612196/s, recent48021.020869; belowbest47144.641597/Rocks52234.724766. Nozero intervals(lastallcheck1893samples,min1968.506680warm105->106), finalreviewrequired. RootCPUobserversteady22.7user/2.97systemcores; no preciseowner attributionfromthatcounter. Nextfinishremaining~4.5minmeasurement+updated/reopenmodels, reap52329actual0/finalmirror/finish-fence-wait-observers.py PACKET52329, complete-fence-wait-review.py underflock/reap0/all5/resources/stalls/source/readonlypool, copyCPU+intervalobserver scripts supplemental, fullcompleted-fence-waitrootarchiveactual0 BEFOREanycontinuation/nativeedit. Conditionalnext missing-observationworkflow readyONLY/tmp guardedcompletedarchive: axiom-relocate-filtered-fence-root.py losslessunusedhistoricalbuild-storage→preserved-filtered-fence-root/originalsymlink(allSHA/modes/owners/fsync/unusedproof; no executeyet), axiom-filtered-recorder-gate.py separate2thread2sfixtureCPU99/DWARFdefault+schedFPmaincommfilterbothdirections, directnext_tidpairing/zeroLost/no globalSWITCHmetadata mustPASS. Then axiom-prepare-filtered-fence-profile.py verifiescurrent403qual/preflight/prior, includesboundedrecorderalltraceproof; archive-qualified-filtered-fence-profile.py underflock/reap0; launch-filtered-fence-profile.py NOouterflock; resource-supervisor.py trackedexec; observe-filtered-fence-profile.py. 120sdiagnostic/middle12s/96+16 oncompletedcurrentDB/before-after-reopen, sourceunchanged. Newdecoder axiom-analyze-filtered-fence-profile.py pairsactualSCHEDnext_tid, rejectsOUTwithoutIN/selftransitionignored, CPUdecodednativePID/DWARF; axiom-decode-filtered-fence-profile.py waitdecodeglobalfilteredSCHED(noPIDfilter), exact96callers/zeroLost/negative0. Finish-filtered-fence-profile-observers.py acceptsactualresourceSessionargv1 afteractual0reap, check-filtered-fence-profile.py handlesinitialpriorcontinuationNone andbindslatestvalidateddiag, archivecompletedfilteredprofilefullrootbeforeanynativeedit. Remainingall5CPU/releasing-ownerquestionin/tmp/axiom-filtered-fence-profile-decision.md; implementcommoncorrectiononceevidencesufficient/fullgates/freshunchangedAxiomproof. Gate/capture/profile/negativecandidate isnotparentcompletion. No newRocks/config/extra commit/subagents/stop; best47k4cafbd4committed. CurrentDBNOTretired,130054retired/evidencefullarchive9a77180c...62ba intact. Do not executeoldretirement/helper again.

UPDATE 2026-10-09T14:25:15.649650+00:00: Parent ACTIVE. Fence-wait140316 RUNNING measurement native1588101ticks196501899/main1588000/sampler1588349/resource52329ACTIVE, launch37035actual0. At934.520449s mixed,15358417measured/334.520449=45911.743398/s, recent51922.986542/s; provisionalbelowbest47144.641597/Rocks52234.724766. Warmup~43600/s. Nozero sampledintervals/min1968.506680/s atwarm105.055798->106.056048 (lastallcheck410samples; finalrequired). ReadonlyCPU supplemental-observation/user-system-cpu.jsonl showssteady~22.66user/~3systemcores, earlierdeliveryprobe17.43user/10.27system; notisolatedcausal attribution. Native/source/config/binary freeze intact; no activecapture/codeedit. Completeunchanged600+1800 andmodels, reap52329actual0/finalmirror/finish-observers52329/completion-reviewall5/resources/bounds/stalls/readonlypool/fullrootarchiveactual0 BEFOREanynativeedit/continuation. Ifremainingmean/throughputgapspersist, changed-path releasing-owner attribution is needed. Inactive /tmp/axiom-capture-filtered-fence-profile.py preparedonly: CPUwide avoidsfatal transienttaskmapping; same99Hz/middle10%120sdiagnostic, per-eventCPU DWARF(defaultstack)/schedulerFP andkerneltracepoint maincommfilterbothdirections, no globalSWITCHmetadata. Requiresseparateboundedrecorder/pairing/zeroLossvalidationAFTERcurrentarchive beforeanyproductioncapture; decoder mustpairSCHEDnext_tid directly, CPUdecodednativePIDonly. Installedperf BPFskeletonOFF so no BPFfilter/install/sysctl or bufferoverrideplanned. This targetsprior5GB/globalmetadataeventloss withoutweakeningcoverage. Onlycapturehelperprepared; no nextprofile/gates/launchyet. Current47kcommit4cafbd4 retained, parentunfinished; no newRocks/extra commit/config/subagents/stop. Rootfreeafterqualified1.248GBbeforelive; finalarchive~60MBplusmirror~35MB expectedreserveheld; futureprofilemayneedlosslessunusedbuildrelocation. No proofornegativeexperimentfinishesparent.

UPDATE 2026-10-09T14:04:20.157215+00:00: Parent ACTIVE. Fresh fence-wait RUNNING /mnt/nvme1/axiom-relational-fence-wait.20261009.140316; unitaxiom-ycsb-eval-relational-fence-wait-140316.service main1588000, identities[{'engine': 'axiom', 'native_pid': 1588101, 'start_ticks': '196501899', 'sampler_pid': 1588349, 'started_utc': '2026-10-09T14:03:43.676652+00:00'}], resource52329ACTIVE/launch37035reapedactual0. NativeSHA12191d882010a81194fe64fc27e1236d3ba81aa3fa0a9f443d61342fa3d13a68;403qualifiedsource/config/binary freeze intact. Unchanged999561142fresh/96transaction+16load/600recordedwarm+1800measurement/rawnvme2/sharingON/profilebcbdf83e...cb234; Axiomonly/retainedRocks52234.724766 andbest4cafbd4/47144.641597. Signaledordinary+prepared later-fence waits preserveactualfirst/GCcoverage; notificationoncompletion ANDlaterfenceactivationbeforeWaitBefore; no hardcodedcapacity/configchange. Focus97061actual0/10PASS andoldheader busyCPUexpectedFAIL; fullqualification83298actual0 PASS scngncai: core dj6ibb8266checks/fallback4EIO/transientretry, consistentASan/UBSan jfw4u70d, bothboundedmodels cizh0n9k/exactpreflight/403integrity. Fullqualifiedroot39967actual0/149331152B/SHA5279c9b80c7cb350d5c3773ae124551150ee3b491bdf4ef058ddda9fd8a7f7c2/fullcomparePASS. Rootfree1248403456Bbeforelivemirror; keep1GiBreserve. Retiredonlyarchivedinactive130054SST3641actual0/4399files271900999680B/allothercatalogidentical/rawfree932543725568. Completed130054 archive9a77180c...adc62ba native/model/integrityPASS, rejected35157.803325; DBnowretiredcannotreopen, allresults/evidencepreserved. Next monitor /tmp/axiom-observe-fence-wait.py /mnt/nvme1/axiom-relational-fence-wait.20261009.140316 every40-50s throughload+warm+measurement+updated/reopenmodels; reap52329actual0/finalmirror/finish-fence-wait-observers.py /mnt/nvme1/axiom-relational-fence-wait.20261009.140316 52329, complete-fence-wait-review.py underflock/reap0 all5/best/original/preceding130054/Rocks/resources/stalls/source/readonlypool, fullcompletedrootarchiveactual0 BEFOREanynativeedit/continuation. Negativecandidate/subtaskdoesnotfinishparent: selectexecute supportednextcorrection. No newRocks/extra commit/subagents/stop. ClosedprocessprogressemptyIOrowfixonlynewpacketobserver, currentfreeze includescorrectedhelper.

UPDATE 2026-10-09T13:59:34.158950+00:00: Parent ACTIVE. Fence-wait apply/focus97061reapedactual0,10/10PASS. Onlynativeheader+domainCPPchanged;403frozenpriorstage d2ilxz1c. Oldheader100.094592msblocked/100.096942msCPU failsassertion; candidateordinary100.285236msblocked/.043910msCPU, prepared100.247777/.022500msCPU, coverage/progressPASS. Fullqualification83298ACTIVE /mnt/nvme1/axiom-fence-wait-qualification.20261009.scngncai; core /mnt/nvme1/axiom-fence-wait-core-gate.20261009.dj6ibb82 PASS clean44targets/66checks+actualdisableduring+4finiteEIO+transientretry. CurrentconsistentSan /mnt/nvme1/axiom-fence-wait-full-sanitizers.20261009.jfw4u70d RUNNING build; nextboundedbothadaptermodels/preflights, reap83298actual0, retireonlyfullarchivedinactive130054SST withfence-wait-retire.py, prepare/fullqualifiedrootarchive, launchnoouterflock unchangedfresh1B/96/16/600+1800Axiomonly, observer/sessionidentitiestracked. Compareall5/tails/resources/stalls/close/reopen toretainedbest47k/Rocks52.2k andpreceding35.16k; no newcontrol/config/extra commit/subagents/stop. Rejectingcandidate/subtask doesnotfinishparent. Completed130054 fullroot9a77180c...adc62ba verifiedbeforeedit, currentdataretaineduntilnextretireguard; allpast evidencepreserved.

UPDATE 2026-10-09T13:50:08.365581+00:00: Parent ACTIVE. Snapshot-delivery130054 COMPLETE native/models/frozen403/DSO14/observer PASS; resource33013actual0 and review9222actual0 reaped; fullrootarchive actual0/58610923B/SHA9a77180c1429a96727831e14e2cf0bb6795bde85f45be17c97985dbf5adc62ba/fullcomparePASS BEFOREedit. Final35157.803325/s (63284356/1800.008818), -25.426% best47144.641597/-32.693% retainedRocks; all5meansworsebest; remainingRocksmeans NO/Pay/Stock, tailsreported. Nozero intervals/min1991.439/swarm. Reopen53.140508/finalclose.952246s; currentDBretained. Progressdisplayonly failedatclosedprocessIOemptyrow; failurelogpreserved supplemental beforearchive, frozenhelperunchanged. Nextnewpacketprogresshelper filtersrowswithoutread/writecounters, testedagainstsamecompleteddataPASS; no engine/harnessperfchange. FencewaitnativechangeAPPLIEDafterarchive onlywrite_sequence_domain.h/test_write_sequence_domain.cpp, stage d2ilxz1c403priorfrozen. Oldheader baselineexpectedFAIL/100.095msCPUper100.095msblocked. Pipeline97061ACTIVE focusedbuild; next reap0, qualification underflock, all66/fallback/4EIO/fullconsistentSan/bothadapterboundedmodels/exactpreflights. Signaled wait must notifycompletion ANDlaterfenceactivationbeforeWaitBefore. No tunables/configchanged. All/tmpfence-wait workflow+exact130054retirementguards prepared (none retirementexecuted); no newRocks/subagents/extra commit/stop. Next finishgates/retire onlyarchivedinactive130054SST/allothercatalogidentical/prepare/fullrootqualarchive/launchfreshunchanged1B/96/16/600+1800Axiom proof, all5/resources/stalls/close/reopencompare andarchive. Negativecandidate doesnotcompleteparent; execute nextsupportedactiononremaininggaps. Rootfree1.398GBafterarchive, stageheaderbaselinewithoutunneededlibcopy.

UPDATE 2026-10-09T13:38:30.246303+00:00: Parent ACTIVE. Best47k committed4cafbd4; snapshot-delivery130054 stillRUNNING main1512345/native1512447ticks196129669/sampler1512448/resource33013ACTIVE, launch72389reaped0; no stop/config/native edit. At1867.945844s mixed,44571047 measured commits/1267.945844s=35152.169326/s, belowbest47144.641597 andretainedRocks52234.724766. Current403 sources/config/native freeze intact. Next finish unchanged1800 measurement/models, reap33013actual0, finalmirror/finish-observers33013/completion-review/fullrootarchiveactual0 BEFOREnativeedit. Inactive nextcandidate scripts /tmp/axiom-fence-wait-{edit,test-edit,stage,baseline-test,focused,qualification}.py andworkflow helpers prepared; onlytmp+decisiondoc changed whileactive. Signaled later-writer fence wait preservesactualfirst/GC coverage; SC waiter handshake skipsmutexwhenempty; notify oncompletion AND laterfenceactivationbeforeWaitBefore toavoidolder sleeper/dependencycycle. CPU evidence observedpreparedfenceyieldloop fromlossy9oyavtsl, exactwaitsREJECTED; no extrapolatedwaitpercentage. Regression ordinary+prepared heldfenceCPU/progress plus existingmixedconcurrencyextendedtosuccessivecuts. Gate same66core/fallback/4EIO/fullconsistentSan/boundedbothadapters/exactprofile, thenfresh unchangedAxiom1B proof. Currentnegative isnotparentcompletion. No newRocks/extra commit/subagents; original112049 DBretired, evidencepreserved.

UPDATE 2026-10-09T13:02:14.842996+00:00: Parent ACTIVE. Fresh snapshot-delivery candidate RUNNING /mnt/nvme1/axiom-relational-snapshot-delivery.20261009.130054; unitaxiom-ycsb-eval-relational-snapshot-delivery-130054.service main1512345, identities[{'engine': 'axiom', 'native_pid': 1512447, 'start_ticks': '196129669', 'sampler_pid': 1512448, 'started_utc': '2026-10-09T13:01:34.912545+00:00'}], resource33013ACTIVE/launch72389reapedactual0. Native SHA9fed1ef5a8c0defa2913a4537556238a6aa6057ebf33dd954fe52cfb2c03af63;403source/config/binary freeze. Unchanged fresh999561142seed/96transactional+16loaders/600recordedwarm+1800measurement/rawnvme2/profilebcbdf83e...cb234/sharingON; Axiomonly, retained Rocks52234.724766/s andcommittedbest4cafbd4/47144.641597/s. Registration/membershipclosure/TTL stay underfence; creator returns and releases sequence/batch/memtable/filter ownership before leader delivers/notify_all. Held-delivery test fails frozen prior exactly, focused40582actual0/10checksPASS. Fullqualification31791actual0 PASS: core_lb30igy66checks+disableduring+4finiteEIO, consistentASan/UBSan nuc_e358 withleaks, boundedboth-adaptermodels/preflights fombssye; fullwrapper chht8s2v/403exact. Latestvalidated112049 SST retired63349actual0 only4692files/291138174976B; allothercatalogentries/extentsidentical, rawfree947861323776B, no evidence removed. Fullqualifiedroot69751actual0/222851991B/SHA1eeb1f9398bd960ae9937aa843c1e4601b4c4dc6d82d22f47dd73b2db437b3bc/fullcomparePASS. Rootfree~1.49GB before live mirror. CPUwide prior9oyavtsl trace had31lostchunks; decode83164actual1 remainsFAIL, exactwaitcomparisonREJECTED/qualityLIMITED, nativevalidationPASS; fullroot2d3abf80...024verified BEFOREedit; original112049 unchanged/currentDBretired cannotreopen. Next observe /tmp/axiom-observe-snapshot-delivery.py /mnt/nvme1/axiom-relational-snapshot-delivery.20261009.130054 every40-50s; complete load+600+1800+updated/reopenedmodels. Reap33013actual0, finalmirror, /tmp/axiom-finish-snapshot-delivery-observers.py /mnt/nvme1/axiom-relational-snapshot-delivery.20261009.130054 33013, /tmp/axiom-complete-snapshot-delivery-review.py /mnt/nvme1/axiom-relational-snapshot-delivery.20261009.130054 underflock/reap0(all5/resources/source/process/finalreadonlypool), fullcompletedrootarchiveactual0 BEFOREedit/continuation. Compareactualpreceding112049+best000018+original96+retainedRocks. If parentgapsremain, choose andexecute next evidence-backed correction; completed/negativecandidate isnot parentcompletion. No nativeeditwhileactive/no newcontrol/config/extra commit/stop.

UPDATE 2026-10-09T12:48:03.087114+00:00: Parent ACTIVE. 47k best committed4cafbd4, later112049 rejected33465.021/s. CPUwide diagnostic9oyavtsl native before/after/reopen and403source/14DSO integrity PASS, resource62247 actual0/completion19915 actual0 reaped, allnative/service/perf/samplers gone/rawrootdisk0660. Decoder83164 actual1 reaped:31 lost chunks/477432 events,96callercoverage/negative0/unmatched166730. Original decode FAIL preserved; capture-quality LIMITED rejects exact waits and quantitative prior-profile comparison. Observed CPU plus assembly resolves WritePointBatchImpl+0x2d99 to publication-lambda call and its ReservePrepared sched_yield fenced-clock loop. Snapshot creator retains sequence/batch/memtable ownership through group delivery/notify_all; no cut/retention invariant requires this edge. Limited source review14028 actual0; full completedroot433030070B/SHA2d3abf807880bc6d776291b1ebf66242571b6e1b15799a5820629fe09e8ff024/fullcomparePASS45205 actual0 BEFORE native edit. Current112049 continuation is9oyavtsl diagnosticSHA6ac3ccac...570ae; original6768f323...1b5bc7 unchanged. Historical natural-slab build relocation35755 actual0 lossless406MB/originalsymlink/SHA/mode/owner/fsync/unusedproof; rootfree~1.718GB afterarchive. Native ordering correction nowAPPLIED onlysrc/database.cpp andtests/test_owned_batch_publication.cpp: creator returns and releases all sequence/batch/memtable/filter ownership before leader delivers/notify_all; registration/membershipclosure/TTL remain underfence. Stage /mnt/nvme1/axiom-snapshot-delivery-stage.20261009.sh2dvgxc froze403prior sources/library. Held-delivery independent writer/later-fresh-cut/flush-retention/finalrelease test fails frozen prior library exactly as expected. Pipeline40582ACTIVE focused5target build/10checks; no settings/capacity/harness change. Next reap40582actual0, run /tmp/axiom-snapshot-delivery-qualification.py underflock/actual0 (same66 core/current consistent full sanitizer/bounded both-adapter models/preflights), retire only latest archived inactive112049 SST with /tmp/axiom-snapshot-delivery-retire.py underflock/reap0, prepare/qualifiedfullrootarchive thenlaunch noouterflock fresh unchanged1B/96/16/600+1800 Axiomonly. All helper names prefixsnapshot-delivery prepared; finish-observers accepts actualresource sessionargv2. Benchmark references retained Rocks52234.725 andcommittedbest47144.642; no newcontrol/config/extra commit/stop. Aftercandidate all-five/resources/model/observer/process/completionreview/fullarchive; remain ACTIVE on negative/inconclusive result and execute next evidence-backed correction.

UPDATE 2026-10-09T12:26:34.341011+00:00: Parent ACTIVE. 47k best committed4cafbd4; all later candidates rejected, latest11204933465.021/s. Both task-target captures nj8i0cyb and43zd1v5i failed255 before useful samples; native before/after/reopen PASS, observers9953/28197 actual0 reaped, raw restored, full failure archives5226f863...370bb and1d03d232...c1797/fullcomparePASS. Verified perf task-map synthesis treats a disappearing thread as fatal; CPU-wide synthesis tolerates it. Separate bounded CPU-wide recorder returned0, fixed event-label validator PASS on same retained trace, native CPU/scheduler TIDs exactly2,1293 paired waits/negative0/lost0; original failed validator retained. No native/config/perf-system edits. Changed-path CPUwide diagnostic now RUNNING /mnt/nvme1/axiom-snapshot-group-cpuwide-model-profile.20261009.9oyavtsl, unitaxiom-ycsb-eval-relational-snapshot-group-cpuwide-profile-122558.service main1451110/native1451133ticks195916983, resource62247ACTIVE. Same403 qualified sources/nativeSHA1255f1a2...b539/96+16/120s/middle12s CPU99Hz+FP+switch+scheduler; CPUwide host capture filtered to native sample PID in decode, global switch-ins only match pending native switch-outs. Qualified fullroot32350635B/SHAec73cf1aa57dffd925b3beef88604fcd874ee075826dd64e6c629cf9eedee7f7/fullcomparePASSactual0. Current112049 DB prior is latest failed43zd1v5i diagnostic, original benchmark unchanged. Next observe /tmp/axiom-observe-snapshot-group-cpuwide-profile.py every40-50s, finish native validations/reap62247actual0/finalmirror/finish-cpuwide-profile-observers62247/check-completion underflock then decode-model/resolve-snapshot-group-profile underflock and reap0. Analyze all-five CPU and actual releasing-owner waits, full completed archive before any native edit, implement supported common correction and deterministic regression/full gates/fresh unchanged Axiom1B/96/600+1800 proof. No stop/config/new Rocks/extra commit; parent unfinished.

UPDATE 2026-10-09T12:15:05.004552+00:00: Parent ACTIVE. Changedpathnj8i0cyb nativebefore/after/reopenmodelsPASS butperfattachFAILED255(readLOSTcount on transientexitedthread/proc1449527),554080B no usabletrace. Resource9953reapedactual0/allmain/native/perf/samplersgone/rawrootdisk0660; failurefinalizeractual0 preserved403sources/426frozen/14DSOs/nativecontinuation andfullfailedroot32701242B/SHA5226f8636cdf9c36ff9ebb27d5fc2a3e30271232670a7e419591de2f505370bb/fullcomparePASS. Native current112049 DB nowrequiresnj8i0cyb diagnosticJSONLaslatestprior; originalbenchmark6768f323...1b5bc7 unchanged, no nativeedit/configchange. Oneidenticalmissing-observationretry RUNNING43zd1v5i, unitaxiom-ycsb-eval-relational-snapshot-group-retry-profile-121400.service main1450053/native1450076ticks195845382/sampler1450079/supervisor1450078, resource28197ACTIVE. Samequalified403binarySHA1255f1a2...b539/96+16/120s/middle10%CPU99Hz+FP+switchwait/noClose, priorresultsfailedvalidateddiag, no instrumentationchange. Qualifiedroot32348476B/SHA0a6751b64b7557cfd4e5ec665075fa4d4c1f94c3a13ac93660616b02d86c1797/fullcomparePASSactual0. Nextobserve/tmp/axiom-observe-snapshot-group-retry-profile.py every40-50s, finishnativevalidation/reap28197actual0/finalmirror/finish-retry-profile-observers28197/check-retry-completionunderflock tobind latestcontinuation, decode-modelunderflock/reap0, resolve-snapshot-group-profileunderflock/reap0/all5sourceownerreport/fullcompleted-retryrootarchiveactual0 BEFOREnativeedit. Then nextsupportedcommoncorrection/deterministicregression/fullgates/freshAxiomonlyproof; donotstopatfailedprofiler/rejectedcandidate. Representative112049REJECTED33465.021/CPU.815873msall5slowerpreceding, fullroot7dc05d7...ece4PASS;47kcommitted4cafbd4partialbest/retainedRocks52234.725. Parentunfinished/no stop/config/newcontrol/extra commit.

UPDATE 2026-10-09T12:09:35.618773+00:00: Parent ACTIVE. Fresh112049 completedALLnativeupdated/reopenedmodels/frozen403sources+DSOsPASS, resource30069reapedactual0/observerPASS/completion81904reapedactual0. Final33465.021204/s(-29.016%best47144.642/-35.934%Rocks52234.725),warm32385.261031/all33195.233110,CPU.815873mscommit/27.083cores,peak4.007309GiB,read35667.333/write9753.877Bcommit,close1.073923/reopen51.451356/final.877588s. Meansms NO2.771551/Pay2.039611/OS3.097941/Del4.455193/Stock10.531208 allworseprecedingcandidate;RocksmeanNO/Pay/Stockremain/tailgapsNO+Payp99+p999/OS+Stockp999. Zero intervals0/min7519.531/s. ClassifiedREJECTED_AS_PERFORMANCE_CANDIDATE_PARENT_ACTIVE/report20261009-transaction-snapshot-group.md. Fullcompletedroot58396302B/SHA7dc05d7d164947abbd91a232b8f0d59c83933c47ffd1d993054d05cb49e2ece4/fullcomparePASSactual0. Losslesshistoricalbuild-trl-structopt-malloc relocation88932reaped0, originalsymlink/SHA/owner/modes/fsync/unusedproof;rootfree1.909GB/canonicalevidencenativessourceuntouched. Changedpathall5profilenj8i0cyb nowRUNNING same120s/96/16/middle12sCPU+wait/noClose claim; unitaxiom-ycsb-eval-relational-snapshot-group-profile-120852.service main1449110, resource9953ACTIVE. Qualifiedfullroot32345492B/SHA1bcdca654add2364b7749ab187b9463855a336f2eaeaeb706b88f23c70102bee/fullcomparePASSactual0;403sources/binaries/settingsfrozen. Questionactualgroup-leader/releasingowner vsaddedCPU/membership/allocator/notifications/readservice, all5; comparepriorx80guz0wonlydifferenthistoryattributionnotpairedcause. Nextobservevia/tmp/axiom-observe-snapshot-group-profile.py; finishbefore/after/reopenmodels/reap9953actual0, finalmirror/finish-profile-observers9953/check-completion bindingcontinuation; decode-modelunderflock/reap0 thenresolve-snapshot-group-profileunderflock/reap0, inspectall5owner/source/report/fullrootarchiveactual0 BEFOREnativeedit. Thenlargest supportedcommoncorrection/deterministicregression/currentgates/freshAxiomonlyproof.47k4cafbd4partialbest; parentunfinished/no stop/config/newRocks/extra commit.

UPDATE 2026-10-09T12:00:31.763632+00:00: Parent ACTIVE. Snapshot-group112049 RUNNINGfrozen1B/96/16/600+1800rawnvme2; unitaxiom-ycsb-eval-relational-snapshot-group-112049.service main1433300/native1433401ticks195527725/sampler1433762/resource30069ACTIVE. Measurement1415.956327s/48015240commits=33910.114/s/recent35340.491, allmixed33456.469/RSS3.4915GiB/27.264cores, no failure. ~6.4minmeasurementremain thenupdated/reopenmodels. Source/config/binary403 unchanged/fullqualification/fullroot83f4ba93...63435. Rootfree1171591168B/live mirrormaintained. Preparedlosslessreservehelper now selects historical build-trl-structopt-malloc(~780MB), internal/absolutesymlinkschecked, no moveexecuted; onlyaftercurrentcomparison+observer+completionPASSunderflock, fullSHA/mode/owner/fsync/allprocessinactivityproof+originalpathsymlink, canonicalevidence/sourceuntouched. This replacesearlier406MB natural-slab choice tofund fullcompletion/profile/nextqualification archives. Nextreap30069actual0 atnativecompletion, finalobserver+finish-observers30069, complete-snapshot-group-reviewunderflock/reap0, reserveasneededvia preparedrelocationthenfullcompletedarchiveactual0. Conditionalall5profilehelpersreadyonly AFTERfullarchive/unresolvedgap; same120s/96/middle12sCPU+wait/noClose/newRocks. Attributeleaderandactualreleasingowner/CV/membership/allocation/notification/readservice; implementnextsupportedcommoncorrection/currentgates/freshproofwithoutwaitingforprompt.47kcommitted4cafbd4partialbest, currenttrails47144.642and52234.725; parentunfinished/no stop/config/newcontrol/extra commit.

UPDATE 2026-10-09T11:47:48.553957+00:00: Parent ACTIVE. Snapshot-group112049 remainsRUNNINGfrozen1B/96/16/600+1800, unitaxiom-ycsb-eval-relational-snapshot-group-112049.service main1433300/native1433401ticks195527725/sampler1433762/resource30069ACTIVE. Measurement654.580932s/22403779commits=34226.141/s/recent35954.911; allmixed33346.051/s/RSS2.881GiB/27.21cores, no failure. Source/config/binaries untouched, qualification andfullrootarchive83f4ba93...63435 unchanged. Rootfree1177882624B; live mirror maintained. Completion archive/profile may need additional reserve: /tmp/axiom-relocate-snapshot-group-profile-root.py PREPARED ONLY, allowed only aftercomparison/observer/completionPASS underflock, losslessly moves unused historical build-natural-slab-dev (~406MB) withSHA/mode/owner/fsync/inactive-process checks and originalpathsymlink; canonical evidence/source untouched. No relocation executed duringrun. Nextfinish1800measurement+updated/reopenmodels/reap30069actual0; finalmirror/finish-observers30069; /tmp/axiom-complete-snapshot-group-review.py underflock/reap0, reservecheckedlosslessrelocationifneeded thenfullcompletedarchiveactual0 BEFOREedits/continuation. Conditionalall5profilehelpersreadyonly ifgapremains, same120s/middle12sCPU+wait/96/noClose/noRocks. Traceleader/releasingowner/membership/allocator/notification/readservice, thenimplementnextsupportedcommoncorrection/freshproof ratherthanstopatnegativecandidate.47k4cafbd4partialbest; currenttrailsbothbest/Rocks. No stop/config/newcontrol/extra commit.

UPDATE 2026-10-09T11:37:20.321427+00:00: Parent ACTIVE. Fresh snapshot-group112049 stillRUNNINGfrozen1B/96/16/600+1800 rawnvme2; unitaxiom-ycsb-eval-relational-snapshot-group-112049.service main1433300/native1433401ticks195527725/sampler1433762, resource30069ACTIVE. Load~296s/3.37Minserts_s; warm~32.4k/s. Measurement45.274946s/1663428commits=36740.585/s/recent36362.458, allmixed32691.443/s/RSS2.657GiB/27.14cores, no failure; belowbest47144.642 andRocks52234.725, no acceptance. Early recordedunsuccessfulattempts<1%, notsufficienttoexplainlargerdrop; read-only also slower. Allnative/source/config/binaries frozen,403exactfullqualification androotarchive83f4ba93...63435 unchanged. Conditional snapshot-group profile helpers syntaxcheckedONLY, notlaunched: /tmp/axiom-prepare-snapshot-group-profile.py and profile-decision.md; requiresnativecompletion/fullcompletedarchive/unresolvedgap, same120s/same96/middle12sCPU+wait/noClose/newcontrol, attributes group leader and actualreleasingowner, membership/allocation/notifications/readservice/all5. Next continueobserveevery40-50s/reap30069actual0 aftermeasurement+updated/reopenmodels; finalmirror/finish-observers with30069, /tmp/axiom-complete-snapshot-group-review.py underflock (all5comparison/resources/report/finalreadonlypool), /tmp/axiom-archive-completed-snapshot-group.py underflock/reap0 BEFOREedits/continuation. Rootreservecurrently1182912512B; maintain>=1GiB. Prior094942DBretiredonlyec9umbqz/benchmark+profilefullyarchived; currentDBretainedforconditionalattribution. Thenparentacceptanceornextsupportedcommoncorrection/freshproof; do notstopatrejectedcandidate.47kcommitted4cafbd4partial; no stop/config/newRocks/extra commit.

UPDATE 2026-10-09T11:21:44.542119+00:00: Parent ACTIVE. Fresh snapshot-group112049 RUNNING Axiom-only frozen999561142/96tx/16load/600warm+1800measurement rawnvme2; unitaxiom-ycsb-eval-relational-snapshot-group-112049.service main1433300/native1433401 ticks195527725/sampler1433762, resource30069ACTIVE. Launch2443reaped0. Full qualification40508reapedactual0: coremkjvtsxr clean66/66PASS148.89s, actualfallback/fourEIO, consistent fullASan/UBSan79og8hllPASSwithleaks, boundedbothadaptermodels/history/reopen/legacy5/96fixtures/productionpreflightsworkloadjnq1cohwPASS;403sourcesexactmatch. Baseline78149EXPECTED_FAIL and focused3396410/10PASS; groupmembershipclosesunderfinalfence beforeTTL sampling, no completedcutcache, failurefanout/laterwrite/ordinal/delete/history/finalcopytestsPASS. Prior094942 SST retiredONLYec9umbqz,4523reaped0:5543files/346335215616Bfreed/allothercatalog+extentsidentical/rawfree964164583424B; priorbenchmark+continuationfullyarchived. Preparedcandidatecf2047exit0profilebcbdf...234; fullqualifiedarchive86051reapedactual0,222485841B/SHA83f4ba93bf6315948f1fdc621e551f3be24fb538d31c60a09b8ac46a23763435/fullcomparePASS/rootfree1204146176B. Next observe via /tmp/axiom-observe-snapshot-group.py every40-50s, maintainrootmirror/reserve>=1GiB, native/source/binary/settingsfrozen. Complete1800measurement+nativeupdated/reopenmodels; reap30069actual0, finalobserver/finish-observers30069, fullcompletionreviewunderflock/all5comparison/resources/report/finalreadonlypool, fullcompletedarchiveactual0 beforeedits/continuation. Then parentacceptance or nextsupportedcommon correction, neverstopatnegativecandidate. Best47k4cafbd4partial, retainedRocks52234.724766; no newcontrol/config/stop/extra commit.

UPDATE 2026-10-09T11:10:47.346352+00:00: Parent ACTIVE. Snapshot grouping implemented in database.h/database.cpp with tests in existing owned-batch fixture. Baseline78149 reapedactual0 with EXPECTED_FAIL on separate registrations against frozen prior403 sources/library. Focused33964 reapedactual0,10/10PASS29.98s including deterministic group registration, later write/delete/ordinal and history/flush/lifetime, TTL and actual leader allocation-failure fanout/retry. No settings/capacity drift. Full serial qualification40508 ACTIVE underflock, wrapper05brqzu7/coremkjvtsxr currently clean build44targets then66checks/fallback+fourfiniteEIO, consistent fullASan/UBSan build and both-adapter bounded models/96fixture/productionpreflight. Exact prior094942 DB remains retained/currentdiag0c980...f0ddc; no active native representative process or stop. Next complete/reap40508 actual0, archive qualification, exact archived priorSST retirement with all-other-catalog preservation, freeze/prepare/fullrootarchive and launch Axiom-only fresh1B/96/16/600+1800. Keep sources/config/binaries frozen throughout proof.47kcommit4cafbd4 remains partialbest; prepared-only39504 rejected and profilefullarchivedb4ebf03...bec20. If gaps persist, continue supported common correction; no newRocks/extra commit.

UPDATE 2026-10-09T11:06:09.937922+00:00: Parent ACTIVE. Profile x80guz0w fully decoded/resolved: 553.465824 summed thread seconds on blocking snapshot publication mutex; batch preparation wait10.044313, total batch79.452627, moved convoy. Decode22673/source68666/archive91216 all reaped actual0. Full profile root archive169024688B/SHAb4ebf03ae2a609ef6658f8302558d21c2cf16466dfb0cf52a1e2fdbc0b7bec20/fullcomparePASS. Current094942 DB continuation diagSHA0c980c7f35ed849782b823a39db6b09e7039094ca165adebd4b601cd153f0ddc; original native JSONL unchanged; all processes gone/rawroot:disk0660. New snapshot-group stage bhdaazto froze403 exact sources and prior normal library/flags/link underflock before edits. Implemented overlapping-call group: close membership while final sequence fence held, then TTL time/registration-result publication; no completed cut cache, membership mutex never held for fence/allocation/history, exception fanout. Added shared registration/later write/delete/history/refcount/TTL/allocation-failure regression in existing fixture. Next baseline EXPECTED_FAIL against frozen prior library then focused/clean66/fullconsistent sanitizer/both-adapter model gates, full qualified archive, exact archived094942 retirement and fresh unchanged Axiom-only1B/96/16/600+1800 proof. No settings/capacity changes/newRocks/stop/extra commit. Best47k committed4cafbd4 partial; current39504 rejected; parent remains unfinished.

UPDATE 2026-10-09T10:48:19.730139+00:00: Parent ACTIVE. Changed-path prepared-snapshot profile x80guz0w completed native before/after/reopen models and capturePASS. Resource24348 reaped0; observer/frozencompletion96080reaped0,426files/403sources/14DSOs matched/all main/native/perf/samplers gone/rawroot:disk0660. Current094942 DB continuation now bound to diagnosticSHA0c980c7f35ed849782b823a39db6b09e7039094ca165adebd4b601cd153f0ddc; originalbenchmark a4f0771c...cc1d7 unchanged. Perf1503855768B/SHA480666e9301e58cb82bbb56360b3d517ee7c5350f28fe634dcd45191248ca5dc. Decode22673 ACTIVE underflock:CPU complete26233samples/no losses/same12.024482s; wait-parser1372877 making99%CPU progress, no wait result yet. CallerCPU categories batchpublication3846/scan5635/routing2864/keyownership625/snapshot731, cannot select fix until wait/source-owner attribution. Exactquestion remains unsafe-writer fallback vs active unprotected-history marking vs moved fence/slot/read costs; source publicationmutex alreadyblocking, no rejectionretry. Next reap22673actual0, /tmp/axiom-resolve-prepared-snapshot-profile.py underflock/reap0, inspect all5/owner/source, concise report and fullprofile root archive before native edit. Then largest supported common correction with deterministic regression/currentcore/workloadqualification/freshAxiom-only1B/96/600+1800; no additional Rocks or configuration/capacity changes. Fresh094942 REJECTED39504.122330/s vs47144.641597 committed4cafbd4 and52234.724766 Rocks, allbenchmark/model/integrity/fullrootarchivePASS (completed58601171B/SHA6624ae59...219ab4). Parent remains unfinished; source frozen; no stop/extra commit.

UPDATE 2026-10-09T10:40:32.459462+00:00: Parent ACTIVE. Prepared-snapshot094942 completed all native updated/reopened models,992frozenfiles/403sources/14DSOs PASS, processes gone/rawroot:disk0660. Resource33820 reapedactual0, completion73372reaped0, fullcompletedroot58601171B/SHA6624ae59a8527d269b97aa21a48e663f8db61cdb7b2777fdb7bc6bf640219ab4/fullcomparePASS actual0. Final39504.122330/s (-16.207%best47144.641597/-24.372%Rocks52234.724766/-1.438%preceding40080.529943); warm38318.463775; CPU.654444ms/commit (+12.233%preceding/+25.466%best),peak4.055126GiB,read34423.168/write9177.816Bcommit;close1.321191/reopen56.303389/final.868509s. Meansms NO2.421101/Pay1.637823/OS3.008059/Del3.533979/Stock9.161609;aggp9912.582911/p99922.020095/max175.75115ms. Zero intervals0/min6707.645/s warm19–20s. ClassifiedREJECTED_AS_PERFORMANCE_CANDIDATE_PARENT_ACTIVE; report20261009-transaction-prepared-snapshot.md. CurrentDBretained, no continuation yet at launch. Lossless inactive historical build-trl-chunk-malloc relocationPASS98374reaped0, originalsymlink/SHA/modes/owners;rootfree1.636GB before profilearchive. Changed-path allfive diagnostic now RUNNING /mnt/nvme1/axiom-prepared-snapshot-model-profile.20261009.x80guz0w; unitaxiom-ycsb-eval-relational-prepared-snapshot-profile-103910.service main1371813/native1371840(start195278283)/supervisor1371864/sampler1371865, resource24348ACTIVE. Same120s/same96+16/middle10%CPU+wait/~12s/noClose claim. Qualifiedfullroot32319952B/SHA7ab8c9cf6db4a5667c361e88877eaea6f8cbe1789a9eb2281a7a71c16376a69c/fullcomparePASS actual0;source/binary/settings frozen. Question remaining common releasing owner/CPU/actualreadservice; specifically GetSnapshot fallback unsafewriter vs unprotected activehistory (publication mutex is blocking, rejectedhypothesis), not a paired-history causal comparison. Next observevia/tmp/axiom-observe-prepared-snapshot-profile.py; finishbefore/after/reopen/reap24348actual0, finalmirror/finish-profile-observers with24348, frozencheck/continuation proof, decode-model.py then /tmp/axiom-resolve-prepared-snapshot-profile.py, all5report/fullrootarchive BEFORE native edit. Then supported common correction/currentcorrectness/cleanworkloadgates/freshAxiomonly proof. No newRocks/config/stop/extra commit;47kcommitted4cafbd4 partialbest. Do not stop after diagnosis or rejectedcandidate.

UPDATE 2026-10-09T10:29:24.347974+00:00: Parent ACTIVE. Fresh prepared-snapshot094942 still RUNNING frozen1B/96/16/600+1800 rawnvme2. Unitaxiom-ycsb-eval-relational-prepared-snapshot-094942.service main1354945/native1355046(start194983924)/sampler1355049, resource33820ACTIVE. Measurement1384.973s/54998441commits=39710.853/s, recent43579.645; no eventfailure/RSS3.325GiB, below committed47k and retained52k. Approx7minutes measurement remain, then actual updated/reopen model and service drain. All native/source/settings and full qualified root archive unchanged. Next reap33820actual0 only after native completes, final frozen observer/mirror, finish-observer receipt33820, completion review underflock (fullfrozenproof/allfivecomparison/report/acceptance/finalreadonlypool), fullcompletedarchive underflock and actual0 before native edits or continuation. Candidate DB must stay retained for conditional allfive changed-path attribution; preceding074711 retiredcub3o8zn. Conditional prepared-snapshot profile helpers ready only, no profile launched; branch question distinguishes active-history protection vs unsafe reservation fallback, releasing owner and actual useful IO. Different histories not paired causes; no selective one-type optimization or new control. Parent continues after rejected result. No stop/config/extra commit;4cafbd4 partialbest.

UPDATE 2026-10-09T10:16:09.589194+00:00: Parent ACTIVE. Fresh prepared-snapshot094942 continues frozen1B/96/16/600+1800 rawnvme2; unitaxiom-ycsb-eval-relational-prepared-snapshot-094942.service main1354945/native1355046(start194983924)/sampler1355049, resource33820ACTIVE. Load999561142/315.255110995s, warm~38.3k/s. Latest measurement570.574s/22981180commits=40277.288/s/recent39074.113, ~26.2CPUcores/RSS3.188GiB, no eventfailure; below47k localbest/52k retainedRocks. Not performance acceptance. Qualifiedfullroot221668229B/SHA076816eefedf7403d5a89d634a98e7966440a080c18a7933488e190971fe02ff remains verified, allsource/config/binaries frozen. Conditional profile tools prepared only; updated decision distinguishes GetSnapshot fallback for unsafe earlier writes from active unprotected history; publication-mutex fast-path rejection hypothesis ruled out by blockingunique_lock source. /tmp/axiom-prepared-snapshot-followup-hypotheses.md records branch/owner question; no native changes or profile launched. Next complete1800measurement+native updated/reopen checks; reap33820actual0, frozen synchronous observer/finalmirror, observer receipt with33820, /tmp/axiom-complete-prepared-snapshot-review.py underflock, fullcompletedarchive underflock/reap0 BEFORE edits. If parentgap remains, /tmp/axiom-prepare-prepared-snapshot-profile.py plus qualifiedarchive/launch/resource/observe/decode/resolve/report/fullarchive, all96 same120s/middle12s noClose/newRocks; attribute actual remaining common owner and then implement, do not stop at rejected candidate. Exact074711 DB retired via cub3o8zn; current094942 DB retained for conditional attribution. No stop/config/extra commit.47k committed4cafbd4 remains partialbest.

UPDATE 2026-10-09T10:02:09.692363+00:00: Parent ACTIVE. Fresh prepared-snapshot094942 RUNNING frozen1B/96/16/600+1800 Axiom-only rawnvme2; unitaxiom-ycsb-eval-relational-prepared-snapshot-094942.service main1354945/native1355046(start194983924)/sampler1355049, resource33820ACTIVE. Load999561142/315.255110995s (~3.171M/s). Warm355.190601s/12968770commits=36512.143/s/recent40174.541; provisional below committed47k best and retained Rocks52k, no throughput win established. All prior source/config/qualification archives unchanged. Root live mirror kept with frozen synchronous observer. Conditional prepared-snapshot-profile helpers (prepare/check/observe/decode via inherited capture/resolve/summarize/archive/finalobserver) syntaxchecked only, NOT executed. They require completed candidate semantic/integrity/full root archive and remaining comparison gap; same120s continuation/middle10% CPU+wait/all96, no Close claim and no new Rocks. Compare previous fully archived owned-profile18mvvf4j, especially prepared-admission convoy vs moved fence/slot/shard/latest/ownership or actual read service; different history remains explicit. Next finish warm+1800measurement, update/reopen validation, reap33820actual0/finalmirror/observer/completionreview/finalpool/fullcompletedarchive before edits, then acceptance or next supported correction. No stop/config/extra commit.47k4cafbd4 remains partial best, parent unfinished.

UPDATE 2026-10-09T09:51:06.808215+00:00: Parent ACTIVE. Final clean qualification19382 reaped0: core _m2kuwcc66/66+disabled fallback+finite4EIO PASS; both bounded adapter relational/history/reopen/actual96/preflight gates _9tx0zx9 PASS; complete consistent sanitizer2r_mpp8u PASS including leak detection. Six current applied source files frozen; no settings or workload change. Exact archived inactive074711 namespace retirement cub3o8zn PASS,41673reaped0:5623SST/354030714880B reclaimed, everyother catalog node/extent identical, rawfree983335698432B;074711 DB retired. New candidate /mnt/nvme1/axiom-relational-prepared-snapshot.20261009.094942 prepared493files and profileSHA bcbdf83e...234 matched; qualified full root archive221668229B/SHA076816eefedf7403d5a89d634a98e7966440a080c18a7933488e190971fe02ff/fullcomparePASS,80391reaped0. Fresh Axiom-only1B/96/16/600+1800 RUNNING; unitaxiom-ycsb-eval-relational-prepared-snapshot-094942.service main1354945 identities[{"engine":"axiom","native_pid":1355046,"start_ticks":"194983924","sampler_pid":1355049,"started_utc":"2026-10-09T09:50:37.509788+00:00"}]; launch63882reaped0/resource33820ACTIVE, synchronous frozen-packet progress/mirror commands only. Native/source/binaries/config frozen. Rootfree~1.406GB before live mirrors. Compare all-five means/tails, total/warm throughput, CPU/RSS/I/O/routing and close/reopen against committed4cafbd4 best47144.641597 and retained Rocks52234.724766. Next continue monitoring through native update/reopen validation, reap resourcesactual0, finalmirror/observer proof/completion review/finalreadonlypool/fullcompletedarchive BEFORE source edits; then parent acceptance or next evidence-backed common correction. No fresh Rocks/settings/stop/additional commit. Gate/benchmark completion alone does not finish parent.

UPDATE 2026-10-09T09:47:10.971435+00:00: Parent ACTIVE. Final clean66 core axiom-prepared-snapshot-core-gate.20261009._m2kuwcc PASS (149.53s), actual-disabled snapshot and transaction models PASS, finite4 async-pwrite EIO checks PASS, frozen403source matches complete consistent sanitizer2r_mpp8u. Stage current six-source applied proof refreshed from actual clean66 (including previous focusedten); original ten-check proof preserved. Qualification19382 remains ACTIVE, now clean workload build axiom-prepared-snapshot-workload-gate.20261009._9tx0zx9 before both bounded adapter relational/history/reopen/preflights; no representative Rocks run. Lossless route-debug relocation PASS, source/configuration frozen. Next reap19382actual0, exact archived inactive074711 SST retirement/catalog preservation, prepare/freeze candidate/full qualified root archive, fresh unchanged1B/96/600+1800 Axiom-only proof vs47k committed4cafbd4 and retained Rocks52k. Parent all-five mean/tail/total throughput/resource/lifecycle acceptance remains unmet. No settings/new Rocks/stop/additional commit.

UPDATE 2026-10-09T09:40:16.460710+00:00: Parent ACTIVE. Final complete consistent ASan/UBSan73843 reaped actual0; packet2r_mpp8u PASS publication/domain/full snapshot with leak detection, frozen403 sources and all Axiom/Abseil compile commands instrumented. Diagnosed zero-length compaction memcpy and caller-thread scalar page leaks corrected; full prior failure archives retained. Clean qualification19382 ACTIVE at g3zclv8k: lossless inactive build-route-debug relocation PASS with original-path symlink/SHA/modes/owners (rootfree~1.63GB), clean66 core currently building at _m2kuwcc. Native source frozen since lifetime correction. After clean core0, stage focused hashes will be qualified by same66 including previousten, then clean both bounded adapter workloads/history/reopen/config gates. Next reap19382actual0, exact inactive archived074711 namespace SST retirement, prepare/freeze/full root qualified archive, launch fresh unchanged1B/96/600+1800 Axiom-only proof against committed4cafbd4 best47144.641597/s and retained Rocks52234.724766/s. Current074711 inactive DB still not retired. No new Rocks, representative settings, stop or extra commit; parent continues after every gate/candidate until all-five throughput/tails/resources/lifecycle criteria are satisfied or concrete necessary decision.

UPDATE 2026-10-09T09:37:35.674170+00:00: Parent ACTIVE. Full consistent sanitizer retry7980 reaped1 after all snapshot semantics passed: LeakSanitizer found12288B in three scalar-read thread page allocations at database.cpp5160. Existing raw thread_local pointer intentionally never freed; replaced with same one-page reuse plus thread-exit destructor, and correct posix_memalign error propagation. Full retry failure archived before edit:65768380B/SHAc75695da1841289cc5bbe9a2794ff124a5756d7c7f934e68a990b8b013dc1d73/fullcomparePASS,51557reaped0. Final full sanitizer73843 ACTIVE, packet2r_mpp8u; owned and domain checks pass, full snapshots running. Source adds compaction zero-copy guards and scalar-page lifecycle fix to prepared-only snapshot drain. Stage focused-before-thread-cleanup preserves prior10check proof/applied files. Next reap sanitizer0, clean66 core (also qualifies previous focused checks), refresh stage hashes with actual clean-core proof, both bounded adapter workload/history/reopen/config gates, exact inactive archived074711 SST retirement, qualified frozen root archive, fresh unchanged1B/96/600+1800 Axiom-only proof. Prepared lossless relocation helper targets inactive original build-route-debug with original-path symlink/SHA/modes proof; not executed. Parent remains unfinished; no new Rocks/settings/stop/additional commit.

UPDATE 2026-10-09T09:34:00.138982+00:00: Parent ACTIVE. Complete consistent ASan/UBSan43541 reaped actual1: owned publication and sequence checks PASS, database snapshots detected existing null zero-length memcpy at compaction.cpp6116. Full failed packets archived before source edit:125025909B/SHA03d8964327851f2858e44304ceccd18fbedae15313ea2aa5f0a33cc6436edb41/fullcomparePASS, archive48926 reaped0. Guarded zero-length key/value copies; encoding/settings unchanged, existing snapshot fixture is reproducer. Prior normal core qualification now superseded because compaction source changed. Full consistent sanitizer retry7980 ACTIVE at yimcdy09, reused separate fully instrumented builddrt9chna. Next reap sanitizer0, fresh clean66 core and both bounded adapter workload/history/reopen/preflight gates, exact inactive archived074711 SST retirement, freeze/full qualified root archive and fresh unchanged1B/96/600+1800 Axiom-only proof vs committed47k and retained Rocks. No new Rocks/config/stop/additional commit. Parent continues after gates or any rejected candidate.

UPDATE 2026-10-09T09:30:55.419769+00:00: Parent ACTIVE. Committed best4cafbd4 remains47144.641597/s versus retained96 Rocks52234.724766/s. Prepared-only snapshot drain now passes clean66 core checks, actual-disabled snapshot and transaction models, four finite async-pwrite EIO retries and frozen403-source integrity; core3317 reaped actual0. Focused10/10 PASS and deterministic baseline EXPECTED_FAIL retained. Partial sanitizer91284 failed/reaped actual1; all failure evidence retained at z4infzq1. ABI probe73910 reaped0 confirms ordinary Database size/trl_map offset284864/283768 versus ASan284992/283888 because Abseil generation fields differ; mixed object check is invalid. No production fix/config change for that tooling error. Complete separate Debug ASan/UBSan engine+dependencies now RUNNING underflock, exec43541; packet7bzw9t1g/builddrt9chna, prepared publication/domain/database snapshots fixtures. Workload qualification not yet started. Next reap full sanitizer0, clean both bounded adapter models/history/reopen/config gates, exact archived inactive074711 SST retirement, prepare/freeze/full root archive and fresh unchanged1B/96/600+1800 Axiom-only comparison. Old owned40080.529943/s rejected; profile18mvvf4j fully archived, current074711 DB continued but inactive and not retired. No new Rocks, settings, stop or additional commit authorization. Preserve parent acceptance across every candidate.

UPDATE 2026-10-09T09:12:02.064696+00:00: Parent ACTIVE. Owned-publication changed-path18mvvf4j complete/native+samplers gone; resource58944/completion39804/decode57801/source84655 reaped actual0. Frozen426/source403/14DSOs intact, original074711 output90e5744e...e2fd6 unchanged; continuation binds diagnostic4c2020d7...824171. Same12.017119s CPU/wait,24285total/23634callerCPU,5275615scheduler/all96/lost0/negative0/unmatched130/noClose. Batch waits679.324/881.213summed seconds; shared admission condition624.998+notification34.225+shared11.895. Exclusive preparation30.418 includes29.826GetSnapshot fallback; shard only3.734, old global range gate no longer dominant. CPUadmission2232samples/batch3170; read120.211s, changed history prevents causal service comparison. Report20261009-transaction-owned-publication-profile.md. Full root archive240090791B/SHA3904fae96bff0c94320f7b18780d31ad8d3b4bb51981004e885e405422be67f2/fullcomparePASS,89349reaped0 before native edits. Selected correction now implemented: existing writer-slot high-bit prepared marker, marker-aware GC and snapshot wait only for older prepared images, unsafe owners retain existing fallback; prepared overflow-checked CAS avoids idle-sentinel collision. No slot-size/per-key metadata/capacity/settings change. Stage7o8r2uum freezes403 sources+qualified lib; new paused publisher/snapshot/independent preparation regression EXPECTED_FAIL against frozen baseline26985reaped0; patched focused10/10 PASS87143reaped0, complete cuts/ordinal/delete/history/flush/bounds plus marker/GC/later fence/no-wait/unsafe lease reuse/limit/retry. Decisionprepared-snapshot-decision.md. Clean66 corevhfnsddt currently RUNNING underflock, exec3317ACTIVE. Next reapcore0, extended full snapshot+write/facade/ingestion ASan/UBSan and standalone sequence sanitizer, both bounded adapter workload/history/reopen/preflight. Twelve prepared-snapshot run/archive/retire/monitor/review helpers prepared only, NOT executed. Current074711 DB inactive/archived+continued, not yet retired. After clean qualification exact archived SST retirement, prepared candidate/full qualified root archive then fresh unchanged1B/96/600+1800 Axiom-only proof vs committed4cafbd4 best47144.641597 and retained Rocks52234.724766. No new Rocks/config/commit/stop. Parent remains unfinished even if candidate/gates finish; common costs require representative improvement and all-five/tail/resource/lifecycle acceptance.

UPDATE 2026-10-09T08:42:25.253656+00:00: Parent ACTIVE. Owned-publication074711 full fresh run+updated/reopened exact counters/10000 relations PASS; all981 frozen files/403 qualified sources/14DSOs intact, native/main/samplers gone, rawroot:disk0660. Resource37736 reaped actual0, completion-review55943 reaped0, final readonly pool PASS. Measured40080.529943/s (-14.984% best47144.641597/-23.268% retained Rocks52234.724766); warm40257.413103/s, CPU.583113ms/commit, peak4.126228GiB, read34287.797/write9029.451Bcommit; close1.124394/reopen58.571965/final1.167168s. Meansms NO2.456048/Pay1.816609/OS1.721485/Del3.461928/Stock6.967085; NO+24.221%/Pay+37.152% versus best, aggregate p99.9 17.301503ms and max157.924821ms. Zero sampled intervals0/min10429.221995/s; large135477556entry narrow metadata publication logged0ms, no causal isolated-component claim. Final routing8.987907bpe excluding fences; duplicates/stale/migration/reclamation/obsolete0. Classification REJECTED_AS_PERFORMANCE_CANDIDATE_PARENT_ACTIVE; report20261009-transaction-owned-publication.md. Completed full root archive57793529B/SHA7046766ee629167dce6359e51d45459ae80a02c2b8b8d256fa6c9edf5bd9da28/fullcomparePASS actual0. Changed-path diagnostic now RUNNING /mnt/nvme1/axiom-owned-publication-model-profile.20261009.18mvvf4j; unitaxiom-ycsb-eval-relational-owned-publication-profile-084113.service main1244320; sampler{'state': 'RUNNING', 'supervisor_pid': 1244367, 'started_utc': '2026-10-09T08:41:39.109829+00:00', 'native_pid': 1244347, 'native_start_ticks': '194569582', 'command': ['/usr/bin/python3', '/mnt/nvme1/axiom-owned-publication-model-profile.20261009.18mvvf4j/resource-sample.py', '/mnt/nvme1/axiom-owned-publication-model-profile.20261009.18mvvf4j/telemetry', '1244347', '194569582'], 'sampler_pid': 1244368}, resource exec58944ACTIVE. Same120s all-five96+16 continuation/middle10% CPU99Hz/FP+wait/all96/noClose; qualified root32312988B/SHA0ed5312886e4c2dd0f91763a52bd525c92f4236556dfbf224359358df6a97191/fullcomparePASS actual0. Question current releasing owners: displaced snapshot/preparation/shard/publication/epoch/ownership vs useful read service/planning across all-five. Source hypothesis/tmp/axiom-owned-publication-followup-hypotheses.md: safe prepared owned reservation currently triggers conservative snapshot exclusive-preparation fallback; unsafe ordinary writers still require fallback to avoid cycles. This is not yet selected without attribution. Next monitor native before/after/reopen, reap58944actual0/mirror/observers/completion/continuation, decode/source attribution, full verified root archive before native edits, then implement supported common correction and focused/clean gates/fresh unchanged Axiom-only proof. No new Rocks/config/commit/stop; parent unfinished,47k committed4cafbd4.

UPDATE 2026-10-09T08:10:16.685589+00:00: Parent ACTIVE. Fresh owned-publication074711 unchanged frozen native/config now measurement: mixed634.274915s, measured1359358/34.274915s=39660.434379/s; recorded warmup provisional24154841/about600s=40258.068333/s versus preceding best warm47364.958183/s. Early unfavorable signal, no acceptance. Unit/main1227868/native1227976 ticks194276233/sampler1228141/resource37736 remain active; no stop request. Root live mirrors maintained. First419 sampled seconds zero-commit intervals0/min10772.402922/s; full-run interval/tail review still required. Conditional owned-publication changed-path profile helpers prepared only in/tmp, NOT executed; guards completed full candidate+verified full root archive+unresolved gaps+unchanged qualified sources/effective config. Same120s all-five96 continuation/middle10% CPU+wait/all96/noClose; question common read service vs displaced snapshot/preparation/shard/epoch/ownership/index waits, prior i09 wait shares not current truth. No new Rocks/settings/build/commit. Next monitor remaining1800s full measurement/model/close/reopen, reap37736actual0 and final observers/frozen/all-five/resource/routing/pool/fullrootarchive. If parent gaps remain, execute one changed-path attribution and implement the largest supported common correction; candidate completion does not finish parent. Validated47k committed4cafbd4; retained Rocks52234.724766/s.

UPDATE 2026-10-09T07:53:36.703787+00:00: Parent ACTIVE. User-authorized exact validated47k commit4cafbd4352bb70b1d6fc96d34260e02912229b18 complete; all399 frozen qualified sources match commit, experimental working bytes preserved/index clean. Owned-publication qualification complete: core8dce0k2b66/66+actual disabled-uring models+exact4 finite async-pwrite EIO/source integrity19146reaped0; complete changed-path ASan/UBSantr1aq1cw and both bounded adapter workload/model/history/reopen/preflight nfoz5zsb81453reaped0. Exact archived inactive053544 namespace retirementl9h7q0ex4882SST/310145712128B freed, all other catalog nodes/extents identical71744reaped0. Qualified full root archive192535132B/SHAcee2b106ccaa1fa705b8dcb54ed1c0de6e8d533606504eb2508ac578f91d71a1/fullcomparePASS71649reaped0. Inactive historical async-prefetch build losslessly relocated to NVMe1 with original symlink/byte-owner-mode verification; receiptowned-publication-root-relocation.json,82949reaped0; rootfree1912606720B. Fresh candidate now RUNNING/load /mnt/nvme1/axiom-relational-owned-publication.20261009.074711, unitaxiom-ycsb-eval-relational-owned-publication-074711.service started07:52:33Z main1227868/native1227976 ticks194276233/sampler1228141, launch72084reaped0/resource37736ACTIVE. Frozen source/binaries/config; same999561142seed/96tx+16load/600recordedwarm+1800measurement/rawnvme2/sharingON; no new Rocks/settings/commit/stop. Private exact-key-owned concurrent publication and multiwriter latest epoch plus published narrowing are qualified dependency corrections, not measured performance claims. Retained best47144.641597/s/Rocks52234.724766/s; common read I/O417.013 summed seconds remains unresolved. Next monitor every40-50s through load/mixed/model/close/reopen, final mirror and resource37736actualreap0, observer/frozen/all-five means+tails/resources/routing review, readonly pool and completed full root archive. Parent remains active if criteria unmet; next evidence-backed correction must continue within authorization.

UPDATE 2026-10-09T07:42:59.634832+00:00: Parent ACTIVE. Owned publication clean core8dce0k2b PASS66/66 plus disabled-uring snapshot/transaction models and exact4 finite async-pwrite EIO/source integrity; exec19146 reaped actual0. Qualification tail exec81453 ACTIVE underflock: ASan/UBSan complete write-batch/facade/ingestion/focused tests at tr1aq1cw, then clean both-adapter workload models/reopen/preflight. Native sources frozen; no representative run currently active. Private guarded publication plus multiwriter latest epoch and retained published narrow remain unmeasured candidates. Approved profile/procedure/runner SHA unchanged versus frozen baseline; dependency-and-config-review.json PASS. Prepared owned-publication prepare/retire/archive/launch/observe/complete helpers not yet executed. Next reap tail0, retire exact archived inactive053544 SST namespace with catalog proof, freeze/qualified root archive, fresh unchanged1B/96/600+1800 Axiom-only proof vs committed4cafbd4 best47144.642 and retained Rocks52234.725. No new Rocks/settings/commit/stop; read I/O remains common obligation, parent not complete.

UPDATE 2026-10-09T07:33:57.390216+00:00: Parent ACTIVE. User-authorized validated47k commit4cafbd4352bb70b1d6fc96d34260e02912229b18 matches all399 frozen qualified sources of000018; current working bytes preserved with isolated index, real index clean. Best47144.641597/s vs retained Rocks52234.724766/s, not parent acceptance. Published narrowing qualified61/61+fallback/EIO, sanitizer and clean workload pejh2vbo PASS; all sessions reaped0. Baseline frozen full sources/lib in owned-publication stage rvt6b9cr and immutable root archive79452318B/SHA88225e306be8c775c4ffedec5981214441878989d173705577da1a4b86779908/fullcomparePASS, archive57392reaped0. Current selected common fix private facade key-owned concurrent publication with ordinary contiguous sequence reservations, multiwriter latest-read epoch and complete snapshot fence; unowned direct-engine path remains fenced. Deterministic unrelated-publication baseline EXPECTED_FAIL/50083reaped0; initial focus build failed only old snapshot-fixture raw epoch API, failure preserved/91316reaped1; RAII fixture adapted. New independent/rollback/history/multiwriter-read/no-wait/exhaustion/facade-conflict/reopen tests plus focused10/10 PASS,90344reaped0. Clean66-check owned-publication core currently ACTIVE, next clean bounded both-adapter models/preflights and sanitizer, then exact archived inactive053544 SST retirement, qualified archive and fresh unchanged1B/96/600+1800 Axiom-only proof. No candidate run currently active, no new Rocks/settings/stop; common read417.013s still unresolved and parent remains active.

UPDATE 2026-10-09T07:13:43.662640+00:00: Parent ACTIVE. Published narrow retry core x1yj3_gh PASS61/61 plus actual fallback models and exact4 finite async-pwrite EIO; exec74378 reaped actual0. Base b3dsg1ku clean61/61 retained. Background bad_alloc leaves mixed authority retryable; partial route submission always joins accepted tasks before stack/RCU release; retirement vector reserves before segment detach. New background allocation-failure test passes; no settings/capacity changes. Sanitizer qualification currently ACTIVE, followed by clean workload/model/reopen/preflight and fresh unchanged1B/96/600+1800 Axiom-only proof versus retained batched Rocks. Prepared lazy-narrow helpers not executed; current053544 continued DB remains inactive and archived, no SST retirement yet. Read417.013s/publication219.060s common costs remain obligations; severe eager narrow stall correction is a candidate, not parent completion. No new Rocks/config/commit/stop.

UPDATE 2026-10-09T06:58:16.438305+00:00: Parent ACTIVE. Completed i09 root archive204420020B/SHA9f73e01313c2d7afb386af23b5a0f6df823b5fa4713c2eaefd3c49696defad5a/full compare PASS; archive13544 reaped0. Published narrowing implemented in include/trl_map.h/src/trl_map.cpp: ordered two-parent authority flip, immutable successor, shared demand/background credits from existing1bit/entry+existing minimum, shared route access during migration, existing pipeline lanes, pair-aware prefix/census/known-bits helpers and one-namespace governor steps. No engine setting/capacity changes. Stage2w5698p6: baseline qualified library EXPECTED_FAIL unrelated routing (91018reaped0); new focused4/4 PASS (26118reaped0); strengthened allocation-failure retry and concurrent readers/route updates/removals PASS (24133reaped0). Current clean core b3dsg1ku61checks/41targets building underflock, exec24991ACTIVE. Steady read417.013s and publication219.060s costs remain unresolved; current source CPU shows mutex handoffs exceed hash-probing, so no speculative private-overlay change selected. Next finish/reapcore; source-supported retry/shutdown review, sanitizer and both bounded models/preflight, freeze/qualified archive, exact inactive current SST retirement, fresh unchanged1B/96/600+1800 Axiom-only proof versus retained Rocks. No new control/settings/commit/stop; parent not achieved.

UPDATE 2026-10-09T06:43:09.509873+00:00: Parent ACTIVE. Changed-path i09w2qn0 source/decode complete; all96, same12.022705s, CPU26786/caller24720/scheduler4108573, lost0/negative0/unmatched147. Resources61615/completion3844/decode3511/source85684 reaped0; all native/service/perf/samplers gone, rawroot:disk0660. Read I/O417.013s, batch219.060s (shard103.145/range-fence91.155), ordered-index admission20.906s. Read volume2.49GB/s versus prior1.26GB/s, wave elapsed324/328us; different history/background work prevents causal completion comparison. Stall evidence representative-stall-context.json:3 zero seconds, level6 narrow8047ms/two flush.route~7.9s, exclusive width-freeze dependency; uncaptured actual stall stacks. Report20261009-transaction-direct-completion-profile.md. Next full verified i09 root archive BEFORE native edit, implement published bounded narrow pairs using existing redirect/RCU/workers/transient budget, deterministic progress+correctness/core/workload/reopen gates, fresh unchanged Axiom-only proof; steady read/publication gaps remain parent obligations. No new Rocks/config/commit/stop. No run currently active.

UPDATE 2026-10-09T06:30:14.904747+00:00: Parent ACTIVE. Changed-path diagnostici09w2qn0 native/service/perf/samplers gone, all before/after/reopen models PASS; resource61615 reaped0, observerPASS, completion3844 reaped0. Frozen423/source400/14DSO intact; perf1708555576B/SHA62490b21a424a201775cd18a48325283cacd6cb4fe8ce576040d8cd83d3467df. Original053544 benchmark unchanged; database-continuation binds diagnostic.jsonl SHA2ce96d0da13a9cdaec9347ed10a9bff4038b535a5ca6e8e1329a232f5ef3ff0a. Decode ACTIVE session3511; CPU side26786samples/allcaller categories decoded, wait side pending. No Close attribution. Source/log stall evidence: zero-commit mixed848.673211–851.674079; resource850.180605/851.181101 show1.009/1.019cores and0device reads/writes/inflight, then resumes. Immediately following [trl-governor-action] level6/275979258entries narrow29/6->28/7 duration8047ms, overlapping flush.route waits7.923547/7.849968s (bucket11/12). NarrowLevelBitspace holds exclusive width_freeze_ and widen_mutex_ across RebuildLayoutForConfigs; PutHashBatchSection waits shared width, causing backlog/admission dependency. Need preserve precision/memory/redirect/RCU invariants, not disable narrowing or alter governor configuration. Next finish/reapdecode, resolve current all-five waits/source and compare66tcf0vf, fullrootarchive then implement supported common correction plus severe-stall correction and clean/fresh Axiom-only proof. No new control/settings/commit/stop; profile/candidate completion is not parent completion.

UPDATE 2026-10-09T06:24:23.436496+00:00: Parent ACTIVE. Direct-completion053544 completed all updated/reopened models, observer/frozen source/library/process checks and readonly pool capture. Resource72511 reaped0; completion-review72161 reaped0; full root archive55495967B/SHA d6a72110ef1417db4d55407b14cd3e887bd57c3815ce590497264e756b3baed5/fullcomparePASS. Performance REJECTED:45317.679034/s versus strongest Axiom47144.641597 and retained batched96Rocks52234.724766. Means ms NO2.026273/Payment1.012246/OrderStatus2.866575/Delivery3.951560/Stock12.100109; CPU.592170ms/commit, peak4.719593GiB, close1.444638/reopen58.164118s. New unresolved severe tail:3 zero-commit sampled seconds around mixed848.673211s and3352.230773ms maximum; do not dismiss as ordinary background variation. Current same-population changed-path diagnostic RUNNING /mnt/nvme1/axiom-direct-completion-model-profile.20261009.i09w2qn0; unitaxiom-ycsb-eval-relational-direct-completion-profile-062355.service main1086115; resource exec61615 ACTIVE. Same120s all-five96+16/current qualified binary/config; middle10% CPU99Hz/frame-pointer and scheduler/wakeup common window, no Close attribution; native before/after/reopen models and unique ordinals. Qualified root32205221B/SHA f3a983765778169582c50692fe27717fb75fbcc0c0b176bb8885fd3958c2fcd1/fullcomparePASS. Question remaining shard/index admission releasing owners versus sequence/range publication and read/group/kernel work across ALL sub-Rocks types; old66tcf0vf shares are not current truth. Next finish/reap61615, mirror/observer/completion/continuation proof, decode/source owners, investigate zero-window context, archive then implement largest supported common correction and fresh unchanged Axiom-only proof. No new representative Rocks/settings/commit/stop; diagnostic/candidate completion does not finish parent.

UPDATE 2026-10-09T05:53:47.422324+00:00: Parent ACTIVE. Fresh direct-completion053544 now measurement, same frozen native/source/config/unit main1067625/native1067720 ticks193457454/sampler1067937/resource session72511 ACTIVE; no stop request. At703.573746 mixed seconds, measured4948910commits/103.573746s=47781.510102/s, provisional. Recorded warmup27008030/about600s=45013.383333/s. Early measured means ms NO1.931793/Payment.936070/OS2.744822/Delivery3.419037/Stock11.938974; retained Rocks52234.724766/s, Payment.613991/Stock9.129044. Full1800s/model/Close/reopen/integrity/resource comparison remains required; no candidate acceptance. Conditional changed-path diagnostic helpers /tmp/axiom-prepare-direct-completion-profile.py and companioncheck/archive/observe/finish scripts PREPARED ONLY, not executed: guards require completed full current candidate+verified root archive and unresolved comparison gap; same120s/all-five96+16/middle10%99HzCPU+FP+switch waits/noClose/current qualified binary. Decision /tmp/axiom-direct-completion-profile-decision.md. Unselected representation hypotheses and required correctness cautions /tmp/axiom-direct-completion-followup-hypotheses.md; do not implement from speculation. Need current owner/source evidence if direct range/sequence fence simply replaced readyqueue waits or readCPU/I/O remains primary. Once sufficient evidence selects a safe common correction, implement/gate/freshproof; no open-ended profile campaign/newRocks/settings/commit. Next monitor through1800s; finish/reap72511 and current packetobserver/frozen/comparison/finalpool/completed root archive, then continue unresolved parent.

UPDATE 2026-10-09T05:36:30.736568+00:00: Parent ACTIVE. Fresh direct-completion candidate RUNNING/load: /mnt/nvme1/axiom-relational-direct-completion.20261009.053544; unitaxiom-ycsb-eval-relational-direct-completion-053544.service; main1067625; native identities[{'engine': 'axiom', 'native_pid': 1067720, 'start_ticks': '193457454', 'sampler_pid': 1067937, 'started_utc': '2026-10-09T05:36:16.813926+00:00'}]; resource supervisor session72511 ACTIVE, launch6535 reaped0. Same999561142 seed/96transaction+16load/600recordedwarm+1800measurement/all-five, Axiom-only rawnvme2, all engine/storage/cache/FPR/allocator/pipeline settings unchanged. Coreyw8memec PASS48/48+actual fallback/fourfinite EIO (3404reaped0); workloadk6itljbm both models/history/reopen/actual96 and production preflights PASS (88746reaped0). Exact archived continued041058 SST retirementkki31tea PASS4889files/302300266496B, everyother catalog node/extent identical, rawfree1020223553536B (42413reaped0). Qualified root archive69439182B/SHA6cf486a8b81ac93417c7e16c466656c81d2bd9b88e9c7620df74add3b6583572/fullcomparePASS (10758reaped0), includes initial failed fixture source/logs and corrected4/4. Native source/binaries/config frozen through run. No stop request, commit or new representative Rocks. Compare against strongest Axiom47144.641597/s and retained batched96Rocks52234.724766/s. Next monitor load+both mixed phases every40-50s, model/close/reopen/finalmodel, finalmirror/reap72511, observer/frozen/cleanbuild proofs, all-five/resource/routing comparison, readonlypool and completed root archive. If parent criteria remain unmet, continue evidence-backed implementation; candidate completion alone is not parent completion.

UPDATE 2026-10-09T05:32:48.430642+00:00: Parent ACTIVE. Direct-completion clean core /mnt/nvme1/axiom-direct-completion-core-gate.20261009.yw8memec PASS 48/48, actual disabled-uring snapshot/transaction models and exact four finite async-pwrite EIO; source-integrity PASS, session3404 reaped0. Workload clean qualification /mnt/nvme1/axiom-direct-completion-workload-gate.20261009.k6itljbm RUNNING, session88746. Candidate engine remains direct prepared-owner publication (no ready queue), retained shared fitting admission, actual submitted completion-count wait; no configuration/capacity changes. Corrected two-shard fixture keeps a participating writer's real lease alive; initial failed gate and source retained with focused4/4 PASS. Next finish/reap workload, exact archived continued041058 inactive SST retirement, prepare/root-archive and fresh same1B/96/600+1800 Axiom-only proof against retained strongest Axiom47144.641597/s and Rocks52234.724766/s. No representative control rerun, commit or stop; gates/candidate completion do not complete parent.

UPDATE 2026-10-09T05:27:20.456553+00:00: Parent ACTIVE. Initial direct-completion core gate d5xcn5mr passed 46/48; two shared-admission fixture failures came from a separate seed writer consuming one of two shard leases, allowing participants to choose the same remaining shard depending on registration order. Production implementation unchanged. Tests now reuse a participating writer for seed/first/later with its actual lease alive. Corrected focused default/keyshard/coalesced/fused checks PASS in /mnt/nvme1/axiom-direct-completion-fixture-check.20261009.02k4ayci; session 56365 reaped 0. Failed packet and original fixture source retained. Replacement clean core gate /mnt/nvme1/axiom-direct-completion-core-gate.20261009.yw8memec RUNNING, session 3404, 48 selected checks plus actual fallback/four finite EIO. Next finish/reap core, clean workload qualification, exact archived continued041058 inactive-SST retirement, qualified root archive and fresh unchanged 1B/96/600+1800 Axiom-only proof against retained Rocks. Native/source/config remain frozen through gates/run; no new control, commit or stop. Parent does not end at qualification or candidate completion.

UPDATE 2026-10-09T05:19:06.329584+00:00: ParentACTIVE. Full66tcf0vf rootarchive210715694B/SHAe66fe3b078fa8abf8a291909c0a6efc2697e747ba1daf9d4969851828c0e5540/fullcomparePASS/55282reaped0. Applied direct prepared-owner publication (remove rejectedreadyqueue, retainsharedfittingadmission) and wait actualsubmittedreadgroup beforeCQEdrain, no settings/capacitychanges. Stage/tmp/axiom-cq-group-stage.t75ojmgr preservesbefore; newgroupwaitregression expectedbaselineFAIL/87417reaped0. Direct testsretainactualfence/snapshot/history/same-key/delete/rollback/exhaustion andfinishedownerrelease. Core/mnt/nvme1/axiom-direct-completion-core-gate.20261009.d5xcn5mr RUNNING cleanbuild exec38365,48selectedchecks include newgroupcompletion/fallback andexistingoverlap/signalstorm. Next finish/reapcore, cleanworkloadgate, exactarchived041058continuedinactiveSST retirement, qualification/rootarchive andfreshsame1B/96/600+1800 Axiom-only proof vsstrongestAxiom47144.642/retainedRocks52234.725. No newprofile/control/commit/stop; parentdoesnotendatgateorcandidatecompletion.

UPDATE 2026-10-09T05:15:32.394747+00:00: ParentACTIVE. Prepared-publication66tcf0vf decode46675reaped0/source CPU+waitPASS/all96/27958CPU27041caller/4217179sched/lost0negative0unmatched157, noClose attribution. Batch346.962s/shard163.409/readyqueue151.506/index-admission85.199 versusoldbatch227.508/shard51.063/index12.859; fittingexclusive3.173 versus107.640supportsretainingadmission. Shared group lifetime retainsoriginalshard untilfollower scheduling. Separate group-read wait146.101s acrossallfive andsingleCQE waitloop althoughallgroupneeded. Selectedactualnextfixdirectpublicationwithoutqueue plus demand-derived whole-group kernel completion wait; staging/tmp/axiom-cq-group-stage.t75ojmgr currentlyNOTAPPLIED. Report20261009-transaction-prepared-publication-profile.md. Next fullrootarchive beforeproductionedits, then deterministicfence/retry/drain regressions andclean/freshproof unchangedconfiguration/control. No stoppingatprofile/candidatecompletion.

UPDATE 2026-10-09T05:07:07.642585+00:00: ParentACTIVE. Prepared-publication-model-profile66tcf0vf all native before/after/reopen checks PASS, capturePASS, observer completionPASS, resource48119reaped0; all native/service/perf/samplers gone; completion9734reaped0, frozen424/source401/DSO14 intact, perf1744975968B/SHAf288776cd3ab4db39f1eb63aa1805eed5b5b84aa95c59037ef1e86161f6336d1. Original041058 benchmark unchanged and latest continuation bound todiagnostic.jsonl SHA6810488bde0c4c0f2b22c9532a8544a16e7e0226279c48aa2dfd6b49c0e43fdb. Decode now ACTIVE (session in current tool transcript). No source/binary/config changes. Next awaitdecode, source-attribution anddecision report/fullrootarchive, then implement supported commoncorrection andclean/freshproof; do notstopatprofilecompletion. Representative finalphase43536.385076/s (earlier43536.351473 was provisional sampled-boundary denominator); strongestAxiom47144.641597/retainedRocks52234.724766.

UPDATE 2026-10-09T05:02:27.093431+00:00: Parent96caller total throughput/all-five latency ACTIVE. Prepared-publication041058 all models/reopen/frozen completion PASS530files/401source/14DSO, all native/service/samplers gone, supervisor6561 reaped0. Performance REJECTED:43536.351473/s versus strongestAxiom47144.641597/retainedRocks52234.724766; CPU/commit1.931792xRocks. MeansmsNO2.000390/Pay1.051224/OS3.087025/Delivery3.996804/Stock13.914506. Min1975.339822/s warm102.082769–103.083103; zero intervals0. Fullrootarchive54906079B/SHA9f035fd101d0ef2f3de34f082248cb8267e4fb36ca2d375b350345e89302a72a/fullcomparePASS, readonlypoolfree723834109952B; DB retained for one changed-path profile. Lossless2inactivebuild relocation49384reaped0/rootfree2065346560B/originalsymlinks/SHA/owner/modes preserved. Same-population120s all-five CPU/wait diagnostic RUNNING /mnt/nvme1/axiom-prepared-publication-model-profile.20261009.66tcf0vf; unitaxiom-ycsb-eval-relational-prepared-publication-profile-050207.service; main996599; sampler{'state': 'RUNNING', 'supervisor_pid': 996600, 'started_utc': '2026-10-09T05:02:14.574362+00:00', 'native_pid': 996623, 'native_start_ticks': '193253667', 'command': ['/usr/bin/python3', '/mnt/nvme1/axiom-prepared-publication-model-profile.20261009.66tcf0vf/resource-sample.py', '/mnt/nvme1/axiom-prepared-publication-model-profile.20261009.66tcf0vf/telemetry', '996623', '193253667'], 'sampler_pid': 996625}; resourceexec48119active. Qualifiedroot32219404B/SHA01c16620f38b3d1f30eddb331989b5b21c7ed998c191659c81c714f2d703783a/fullcomparePASS. Same current qualified binary/source/config, CPU99Hz/FP and sched waits middle10%, all96coverage/loss checks, noCloseattribution/no newcontrol. Next complete native/observer/supervisor, completion/continuation binding, decode/source attribution/fullarchive, then largest common measured correction and focused/clean/freshproof. No commit/settings change/stop; candidate or diagnostic completion does not finish parent.

UPDATE 2026-10-09T04:36:01.055645+00:00: Parent96caller all-five/total-throughput objective ACTIVE. Prepared-publication041058 still RUNNING/measurement unchanged/frozen: unitaxiom-ycsb-eval-relational-prepared-publication-041058.service main979253/native979348 ticks192948144/sampler979525, resourceexec6561active. At1064.027mixedseconds/464.027measurement, measured20112325commits=43343.022/s, recent44814.598/s; recordedwarm24332261/about600s=40553.8/s. Provisional belowstrongestAxiom47144.642/retainedRocks52234.725; notaccepted. RecentStock13.686ms/Payment1.040ms remain gaps. Next finish1800s measurement, updatedmodels/Close/reopen/finalmodels, observe/reap6561, observercompletion helperwithactualsession, frozencompletion/compare/render/acceptance/readonlypool/completedrootarchive. Conditional all-five120s continuation helpers PREPARED ONLY in/tmp/axiom-prepare-prepared-publication-profile.py and/tmp/axiom-prepared-publication-profile-decision.md; notexecuted, guardsrequirecompleted/archivedcurrentrun. This would answer changedowner/commonCPU-I/O question, not repeatoldprofilingcampaign: shared/exclusive admission, readyqueue/wakeup/shard lifetimes, range/sequence, read issue/completion, routing andorderedhistory. Existingwuvhsc7_ ReserveOrderIndexBytes wait exactly12.858914s (Stock9.097341/OS1.905896/Delivery1.852906, point-onlynegligible), lowerprioritythanoldbatch227/readIO377; no nextfixchosenfromsmalloldsitesalone. ObservedorderedprefixcompareCPU Stock1153/9072/OrderStatus82/2129/Delivery174/1782; notall-five commonprimary. MultiGettwoCPUwindowsreuseexistingUringRead::BatchWindow(kRingDepth), nottwoI/Orequests; no batching/configchangeauthorized. Live telemetrydoesnotestablishcachecreditstarvation. Source/config/binariesunchanged duringcurrentrun. No stoprequest/newcontrol/commit. Continue actualsupportedimplementation afterresult/requiredchangedpathattribution ifobjectiveunresolved; neverendjustonbenchmark/profile completion.

UPDATE 2026-10-09T04:11:58.281465+00:00: Parent96caller all-five/total-throughput objective ACTIVE. Fresh prepared-publication candidate RUNNING/load: /mnt/nvme1/axiom-relational-prepared-publication.20261009.041058; unitaxiom-ycsb-eval-relational-prepared-publication-041058.service; main979253; native979348/ticks192948144; sampler979525; resourceexec6561active, launch3541reaped0. Same999561142seed/96transaction+16load/600recordedwarm+1800measurement/1ssamples/allfive, Axiom-only raw2, no source/binary/config changes during run. Corey12bkbs7 44/44+queueASan/UBSan+fallback+4finiteEIO and cleanworkload8ks4t9zn allmodels/history/reopen/actual96/productionpreflight PASS, exec61765reaped0. Exact030440inactive archivedSST retirementq01t814m PASS4706files/302017150976B, allothercatalognodes/extentsidentical, rawfree1037187416064B; exec38850reaped0. Qualificationrootarchive67832703B/SHA52a15a416080580c6f5e5ec61f441a6dd07fff8c3546910c3d11fea197fc1aad/fullcomparePASS, exec94413reaped0. Retained strongestcompletedAxiom47144.642 andcompleted96Rocks52234.725; no newcontrol. Next monitor load andbothmixedphases, models/reopen; finalmirror/reap6561/frozenintegrity/all-five comparison/pool/rootarchive. Group/admission dependency tests are not throughput acceptance. If improvement remains unresolved, continue evidence-backed implementation within parent authorization. No stop request/configchange/commit.

UPDATE 2026-10-09T04:07:16.048322+00:00: Parent96caller all-five/total-throughput objective ACTIVE. Implemented shared fitting admission (waiters no longer perpetuate exclusive census; genuineexclusive priority and no_slowdown preserved) and demand-derived prepared publication groups with onefence/pergroup leaderhandoff, no fixedcapacity/timer/worker/configchanges. Corey12bkbs7 PASS44/44 including new actualengine grouped snapshot/history/same-key/delete/rollback/exhaustion/shardrelease tests indefault/coalesced/fused, readyqueue ASan/UBSan, disableduring snapshot/transaction fallback andexact4finite EIO; exec20317reaped0. Queue/helperfiles new, representativeprofile unchanged. Source/binaries remain frozen through qualification/run. Lossless3inactiveOct5build relocation31503reaped0, rootfree1328799744B, originalsymlinks/SHA/owner/modes/fsync preserved. Workload cleanqualification8ks4t9zn RUNNING exec61765, then exact archived030440SST retirement, prepare/archive and fresh1B/96/600+1800 Axiom-only comparison versus strongest completedAxiom47144.642 andretainedRocks52234.725. Cache/fence030440 performance rejected41805.024; allmodels/reopenPASS/fullrootarchive6ca5b7054725c5c69f72c351fe5cf27038e580b29a71c3fe210fadc324f9a7a0. No newprofile/control/configuration/stop/commit. Tests prove dependencies; representative gain remains unverified and parent cannot end on gate completion.

UPDATE 2026-10-09T03:56:06.316535+00:00: Parent96caller total-throughput/all-five latency objective ACTIVE. Cache/fence030440 completed all models/reopen, native/service/samplers gone and resource70530 reaped0, frozen534/source399/DSO14 PASS. Rejected:41805.024361/s versus45727.907072 preceding and52234.724766 retained Rocks; CPU/commit+8.607%, NewOrder/Payment means regressed. Completed rootarchive54483150B/SHA6ca5b7054725c5c69f72c351fe5cf27038e580b29a71c3fe210fadc324f9a7a0/fullcomparePASS/noexclusions, finalreadonlypool735170265088free. No database retired yet. Source-backed primary cause: fitting WritePointBatchImpl arrivals join exclusive queue whenever any exclusive waits, perpetuating shared gate closure; measured107.489s topwait actual WritePointBatchImpl admission, range63.041/shard51.063. Applied staged shared admission preserving actualexclusive priority/no_slowdown/hazard/drain order and demand-derived prepared publication groups; NOT BUILT or performance accepted. Stage/tmp/axiom-prepared-publication-stage.0mhkstqd. Next complete deterministic fitting-waiter/queue group/atomicity/exception/handoff tests, clean core/workload qualification, exact archived030440SST retirement, fresh unchanged1B/96/600+1800 Axiom-only proof versus retained completed96 Rocks. No new profile/control/configuration/commit/stop. Candidate failure does not complete parent.

UPDATE 2026-10-09T03:24:50.980324+00:00: Parent96caller bottleneck/throughput/all-five latency objective ACTIVE. Cache/fence030440 RUNNING/measurement, unitaxiom-ycsb-eval-relational-cache-fence-030440.service; main925125/native925218(ticks192549934)/sampler925452, resource70530active. Frozen399source/config/binaries, qualifiedarchive700b4668b10c06bb2bc781a62418eb0d20158f59ac16410c5a10c5d3c2c99260. Load andinitialvalidationPASS; recordedwarmup approximately44250/s. At839.439mixed seconds, measured10827129/239.439s=45218.781/s, provisional andbelowretained Rocks52234.725. Means/allintervals/resources preserved. Next finish unchanged1800s measurement, models/reopen, reap70530 and allprocesses, frozen completion/all-five comparison/pool/rootarchive; unresolvedgap continuesparent. Existingwuvhsc7_evidence resolves227.508s batch wait, primarilyWritePointBatchImpl (top107.489s exclusive admission), range63.041/shard51.063; PublishCPUonly46samples, perrecordhash notproven dominant. Conditional next implementation prepared publication groups is stagedONLY/tmp/axiom-prepared-publication-group-decision.md and uncompiledprototype/tmp/axiom-prepared-publication-queue-prototype.h, notchangedfrozenengine: derivegroup fromreadyintrusive requests, reserve/publishonefence, handoffafteronegroup sooriginalleader releasesitshard. No fixedcapacity/timer/newworkers/resources. If currentgap persists, implement/tests/freshproof rather than newprofilingcampaign orendingafternegativecandidate. No control rerun/configchange/stoprequest/commit.

UPDATE 2026-10-09T03:05:26.267641+00:00: Parent96caller all-five throughput/latency objective ACTIVE. Fresh cache/fence candidate RUNNING/load: /mnt/nvme1/axiom-relational-cache-fence.20261009.030440; unitaxiom-ycsb-eval-relational-cache-fence-030440.service; main925125; native925218/startticks192549934, sampler925452; resource supervisor exec70530active. Launch87415reaped0; prepare/archive44268reaped0. Strengthened corexy5o928k42/42+sanitizers+fallback+4finiteEIO and clean workloadd8q4cky0 allmodels/history/reopen/actual96fixtures/unchanged preflight PASS; workload60075reaped0. Qualified rootarchive69831548B/SHA700b4668b10c06bb2bc781a62418eb0d20158f59ac16410c5a10c5d3c2c99260/fullcomparePASS; engine source399/binaries/config frozen; profilebcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234. Same999561142seed/96transaction+16load/600+1800sec/allfive/1s samples, Axiom-only rawnvme2 first2TiB. Retained96Rocks52234.724766/s vs preceding localownership45727.907072, precedingglobal47144.641597. No control rerun. Next monitor load and both recorded mixed phases with rootmirrors/resource sampler, finish models/reopen, reap70530/native/service/sampler, frozen completionproof and allfive means/tails/CPU/RSS/routing/compaction/cleanup comparison, readonlypool/rootarchive. No config change, stop request or commit. If gap remains, batch preparation/publication227.508s remains measured common write dependency; profile/core/benchmark completion does not finish parent.

UPDATE 2026-10-09T03:02:31.366636+00:00: Parent96caller all-five throughput/latency objective ACTIVE. Local012323 rejected45727.907/s versus preceding47144.642/retained Rocks52234.725. Retrywuvhsc7_ complete/decodePASS, fullrootarchive199338772B/SHA94439466f897f62f29acb452f9ceeed7357cd1134003d99f6675bdc8b5b615b8/fullcomparePASS; observers gone. Source-resolved fixed-floor lookup64.555932s/insert27.174695s (91.730627 total), elastic4.825281s separate; immutable archive report grouped96.56, corrected repository report separates them. Implemented one-slot fixed-cache index without allocations/free, definitive-miss fingerprint bypass, shared counters outside copy lock, existing exact unsigned fence comparator. Capacity/mapping/CLOCK/identity/policy/all engine config unchanged. Firstcorelqipn1ih42/42PASS; strengthenedcorexy5o928k42/42+ASan/UBSan+fallback+exact4finiteEIO PASS, exec89089reaped0. Both dependency/allocation regressions fail with original qualified cache as expected. Lossless four coldOct3build relocation preserves originalsymlinks/SHA/modes; rootfree1334927360B. Exact inactive archived012323SST retirementf_7nryln PASS5190files/322525200384B, all othercatalog nodes/extents identical, rawfree1054049566720B andpermissionsroot:disk0660 restored. Workload cleanqualificationd8q4cky0 RUNNING/exec60075 (both bounded models/history/reopen, actual96fixture, unchanged production preflight); then freeze/archive and fresh Axiom-only1B/96/600+1800 proof vs retained Rocks. No control rerun, stop request or commit. Batch admission/publication227.508s remains explicit measured follow-up, not claimed resolved by cache work.

UPDATE 2026-10-09T02:46:48.422976+00:00: Parent96caller throughput/latency objective ACTIVE. Local012323 performance rejected45727.907/s versus preceding47144.642 and retained Rocks52234.725; models/reopenPASS. Retry profilewuvhsc7_ completed, all observers reaped, source399/frozen422/DSO14 completionPASS. Same12.019806s CPU/wait window/all96callers/lost0/negative0; Close not captured. Ownership wait16.283s versus521.035 prior; batch227.508s (exclusive107.640/range-publication63.041/shard51.063), readIO377.341s; fixed-floor cache locks96.56s overlapping categories/allfive. Report20261009-transaction-local-ownership-profile.md. Next archive complete profile, implement allocation-free single-slot cache and exact fence comparison, focused/core/workload gates, fresh unchanged1B/96 Axiom-only proof against retained Rocks; batch gate remains measured follow-up. No config change, new control, stop request or commit. Candidate/profile completion does not complete parent.

UPDATE 2026-10-09T02:24:39.951367+00:00: Parent96caller bottleneck objective ACTIVE; local-ownership012323 performance rejected (45727.907/s vs47144.642 preceding/52234.725 retained Rocks; allmodels PASS). First postcandidate diagnosticw52gu91j nativebefore/after/reopen PASS but perf attachment failed255/unusabledata; no attribution claim. Nativecontinuation failure-completion PASS/source399/frozen422/DSO14/observers43764reaped0; originalbenchmarkunchanged and latestdatabasecontinuation bound to that diagnostic. Failedrootarchive32583997B/bbc053db84d3836f9f4b662fea8605d1ed8e9de051ad92ed103bff0aa8b46599 fullcomparePASS, no exclusions. Bounded self/attach/verbose recorder tests84840/60123 reaped; basic live-worker attachment failed but post-worker verboseattach succeeded, cause not established. Retrynow RUNNING/mnt/nvme1/axiom-local-ownership-retry-model-profile.20261009.wuvhsc7_, unitaxiom-ycsb-eval-relational-local-ownership-retry-profile-022018.service, main855930/native855954(ticks192282657)/supervisor855931/sampler855956; resource54600active. Same120s/samepopulation/fiveclasses/96+16/sameevents99Hz+FP+switch waits andmiddle10% window; only recorder verbosity changed. CapturePASS/perf1623035960B; finished~5.05Mcommits/currentreopen. Frozen configuration/native/source; qualifiedretryroot32192884B/173c5fb78123a4b7552ae593f9efc883011e042a03e5acedb991db3197b9d94c fullcomparePASS. Next reap54600, finalrootmirror/source/process/continuationproof usingpacketcheck-completion.py (expectspriorfailedcontinuation), decode/sourceall5wait/CPU, archivebeforeedit, supported commonfix/core/workloadgates/freshAxiom-onlyproof. No newRocks/settings/stop/commit. No repetition of candidate until actual cause identified.

UPDATE 2026-10-09T02:13:45.825272+00:00: Parent96caller common-bottleneck improvement ACTIVE. Fresh local-ownership012323 completed all models/reopen,529frozen/399source/14DSO proofs and observers PASS,43537 reaped0; native/main/samplergone. Measured45727.907072/s versus47144.641597 previous and52234.724766 retained96Rocks; throughput−3.005%, CPU/commit+9.745%, Paymentmean−17.080%, OrderStatus+30.881%,Delivery+13.246%,StockLevel+33.345%; rejected as performance candidate, parent not complete. Minimum1956.342475/s warm113–114s, zero intervals0. Reportbench/workloads/results/20261009-transaction-local-ownership.md. Finalreadonlypool749961478144free. Completedrootarchive54453833B/17cdd2733b7653f3843c7a5ec22acae4f2b281be225222d4fe83e414a051ed51 fullcomparePASS. Readonlycapture52924/relocation52269 reaped0; lossless four inactive qualification builds originalsymlinkpreserved, root relocationreceiptlocal-ownership-profile-root-relocation.json. Conditional diagnostic now RUNNING /mnt/nvme1/axiom-local-ownership-model-profile.20261009.w52gu91j; unitaxiom-ycsb-eval-relational-local-ownership-profile-021256.service, main854772/native854796(ticks192239065)/supervisor854773/sampler854798, resource43764active. Source/binary/config frozen.120s samepopulation all5, same middle10% CPU99Hz+FP+switch waits/~12s/noClose,96coverage/lost0required. Qualifiedrootarchive32190494B/5ec99dd8022f043848992f22f081f89529c2bf45b20c31321e2f7e4a2a2616c5 fullcomparePASS. Next nativebefore/after/reopen, observers/sourcecontinuationproof, decode/sourceattribution; locate residualregistry/layout/chain/publication orreadCPU/I/O commoncause; supportedfix/gates/freshrepresentativeproof. No newRocks/config/commit/stop. CurrentDBretain until diagnostic/archive before anyretirement.

UPDATE 2026-10-09T01:40:32.604190+00:00: Parent96caller common bottleneck objective ACTIVE. Candidate012323 /mnt/nvme1/axiom-relational-local-ownership.20261009.012323 now measurement; unitaxiom-ycsb-eval-relational-local-ownership-012323.service main836988/native837080(startticks191946035)/sampler837225, resource43537active, no watch. Frozen source/binaries/config. Recorded600s warmup provisional27880811commits/600.0s=46468.018/s, prior00001847364.958183/s; no decisive gain yet. Load completed~330s (same999561142records), slower than prior292.65s despite load not using transactional key manager. Recentmixed~47-53k/s, Paymentmean~1.05ms better than prior1.324519 but Stock~10ms vs prior8.563926; nativefinalrecords authoritative. Large warm compaction interval read4.83GB/s+write2.25GB/s slowedrecentto33.3k/s. No errors. Next complete1800measurement+validation/close/reopen and allfrozen/process/observer/finalpool/archive proofs; compare4arms candidate/000018/original96Axiom/retained96Rocks using frozen extractor. If residualgaps, conditional /tmp/axiom-prepare-local-ownership-profile.py and run/check/decode/archive/observe scripts prepared only, not executed; guarded on completed candidate archive/no retired DB;120s continuation, same~12sCPU/waits/all96/noClose. Question residual registry vs affected-chain/layout/publication vs readCPU/I/O, then implement measured common fix; no newcontrol/tuning. Keep parentactive after failed/inconclusivecandidate. Qualifiedarchive8fa3315b... fullcomparePASS. No stop/commitrequest.

UPDATE 2026-10-09T01:24:52.961896+00:00: Parent96caller common bottleneck improvement ACTIVE. Fresh local-ownership candidate RUNNING /mnt/nvme1/axiom-relational-local-ownership.20261009.012323; unitaxiom-ycsb-eval-relational-local-ownership-012323.service, main836988, identities[{'engine': 'axiom', 'native_pid': 837080, 'start_ticks': '191946035', 'sampler_pid': 837225, 'started_utc': '2026-10-09T01:24:20.490946+00:00'}], resourceexec43537active/launch80572reaped0. Source/binaries/config frozen. Core33/33+ASan/UBSan+fallback+4finiteEIO PASS; workload qpqswu25 PASS both models/history/reopen/bounded5+96/preflights. Old actual-global-index dependency reproduction expectedFAIL verified. Core70150/workload66108/prepare98926reaped0. Qualified root archive97577961B/8fa3315b78be9bf9345cf80bf13eabc289f7234df032a420002dbb6b22fcccec fullcomparePASS. Exact archivedSST retirement3510pointbound214198910976B +4877previous315566850048B PASS, everyother node/extent identical, rawfree1072213000192B, root:disk0660 unchanged. Current000018 andpointbound DBs retired; all evidence and latestdiag archived, no furtheropen. Lossless two inactiveSep29build relocation receiptlocal-ownership-root-relocation.json. No config/new Rocks/commit/stop. Next complete fresh999561142load+600recordedwarm+1800measurement, all-five means/tails and CPU/RSS/I/O/routing vs preceding000018/original96Axiom/retained96Rocks52234.724766/s, native model/history/reopen, source/manifest/observer/processproof/finalpool/rootarchive. A completed benchmark is not parent completion; remaining common bottlenecks require evidence-backed follow-through.

UPDATE 2026-10-09T01:18:34.586933+00:00: Parent96caller common bottleneck objective ACTIVE. Residual profile completed root archive192607628B/ccce79c1c880616eb79fc38be4dc271be726da570c3ad30ae96ceddae7dc9d09 fullcomparePASS, archive42091reaped0. Implemented demand-grown exact-key local index bookkeeping: no fixed stripe capacity/configuration change; precomputed hashes/nodes, atomic affected-chain checks/install, short owner registry and cold wait graph, per-owner lifetime and release/Close drain. Focused dependency/migration/allocation rollback tests PASS; ASan/UBSan PASS. Core gate /mnt/nvme1/axiom-local-ownership-core-gate.20261009.g76e2l5_ exec70150 RUNNING selected33checks (20passed), clean build complete. Frozen source399. Next finish33checks/fallback/four finiteEIO; matched bounded workload gates, readonly qualification/archives, exact inactive namespace retirement/current+olderpointbound, fresh Axiom-only1B/96/600+1800 against retained96Rocks. Current000018 remains PARTIAL; do not treat dependency/profile/gate completion as parent completion. No new control/commit/stop.

UPDATE 2026-10-09T01:08:06.021793+00:00: Parent96caller objective ACTIVE. Residual whvo9kcr native/service/sampler gone; completion/decode PASS, resource5032/completion77771/decode35035 reaped0. Same middle12.017990s CPU/waits, all96, lost0/negative0/unmatched110, noClose capture. CPU26884/caller26193/source24969. Global ownership Release entry262.000599s + Acquire entry247.315260s /850.860958 caller offCPU (59.86%). Entire key521.035042s; readIO160.083852s; batch prep/publication71.437366s. Actual conflicting-key waits small. Next implement local index bookkeeping growing from actual live keys, short owner/graph registry operations, exact full-key ownership/ranges/atomicity/rollback/recovery/memory preserved; no fixed stripes or config. Report20261009-transaction-residual-ownership-profile.md. Candidate000018 remains PARTIAL, retained96Rocks52234.724766/s. Archive completed profile before source edits, then deterministic overlap/core/workload gates and fresh representative Axiom proof; extra exact archived SST namespace needed for headroom. No stop/commit/new Rocks control.

UPDATE 2026-10-09T00:52:22.534251+00:00: Parent96caller throughput/latency objective ACTIVE. Fresh000018 candidate and
all native updated/reopen checks PASS; source582frozen/399qualified/14libs intact,
observer69617 reaped0/main781837/native781930/sampler782098 gone, rawroot:disk0660.
Measured84860750/1800.008381=47144.641597/s, +42.7729% prior33020.730426,
0.902553652ratio retained96Rocks52234.724766. CPU.521611ms/commit vs.448616
prior (+16.2711%); mixed24.619997cores; peak4.846840GiB vs3.910820 prior.
Meansms NO1.977160/Pay1.324519/OS2.095375/Del3.457560/Stock8.563926.
OS+52.040% andStock+54.219% regress vs prior, aggregatep99.9worse; Pay remains
2.15723xRocks, NO1.16526x. MarkedPARTIAL_IMPROVEMENT_PARENT_ACTIVE, not acceptance.
Min sampled1966.491884/s inwarmup121.056444->122.056703, zero intervals0.
Close1.093243/reopen58.174200/finalclose.736218; updated12.905157/reopened7.941502s PASS.
Reportbench/workloads/results/20261009-transaction-write-contention.md.
Finalreadonlypool capture52651 reaped0, rawfree550999425024B; current SST retained.
Completedrootarchive55282673B/d10cb4563bfcfc41e0283a8d19f654d771673605b4463ecb6841d94d976f9aba
fullcomparePASS. No moreRockscontrol/settingschange/commit/stop request.
Residual diagnostic now RUNNING /mnt/nvme1/axiom-write-contention-residual-profile.20261009.whvo9kcr;
unitaxiom-ycsb-eval-relational-residual-profile-004913.service;
main800445/native800468(startticks191742301)/supervisor800485/sampler800486;
resourceexec5032active. Same120s all-five continuation/96callers/16loaders,
uniqueordinals/before-after-reopen. Actualcapturemiddle10%(~12s), CPU99Hz+FP and
scheduler/switchmetadata atactual existingnativePID; CPU/wait samewindow, Close
notattributed. Capture-status is authoritative forscope, legacyrunner scope text
still mentions Close. Require96coverage/no lost/negative events. Qualifiedroot
archive32058853B/5c532ae5f563dd9d8170ae12ddf2f4bab8219fe4b2ab00c8128432b0b4877c8e
PASS. Rootspace losslessly relocated three unusedSep30 qualificationbuilds;
receiptresidual-profile-root-relocation.json, exec10011reaped0, originals symlinked,
canonical archives unchanged. No native/source recompile. Next monitor/reap,
profilecompletion+continuationproof, decode/source lines, supported common fix
and focusedgates/fresh representative proof. Knownfuturefreshrawheadroomneeds
additional archived exact-namespace SST reclamation aftercurrent retire; catalog
can identify safe targets. No blanketcleanup. Profile/gate completion is not parent completion.

UPDATE 2026-10-09T00:37:54.838276+00:00: Parent96caller mixed-throughput/latency improvement ACTIVE; candidate000018
RUNNING/measurement, main781837/native781930(startticks191443474)/sampler782098,
unitaxiom-ycsb-eval-relational-write-contention-000018.service; resource69617 active.
At1918.787s mixed elapsed,64141968 measured commits/1318.787s=48637.113/s,
versus prior33020.730426 and retained batched Rocks52234.724766. Results provisional.
All-source/config/binaries frozen. Every sampled interval checked: no zero-commit
intervals, but min{'rate': 1966.4918840615533, 'start_elapsed_s': 121.056444486, 'end_elapsed_s': 122.056702873, 'phase': 'warmup'}; final tails/interval minima must be assessed.
Next finish remaining~8min measurement, model/history/reopen, reap observers,
frozen completion proof/all-five means+tails/resources, readonlypool/rootarchive.
If common/Payment gap remains, conditional residual diagnostic scripts are
prepared only in/tmp: unchanged120s all-five continuation on completed candidate,
CPU99Hz+FP+switch waits attached to actual native only over original middle10%
window. CPU and waits share that window; no Close attribution. Require96caller
coverage/no lost/negative events. This avoids full120s scheduler payload; no engine
config change or new control. Preparation guards require completed archived
candidate first; none executed. Then source/ownership attribution and supported
fix, focused gates and fresh Axiom-only proof. Candidate/profile completion does
not complete parent. No stop request or commit.

UPDATE 2026-10-09T00:15:58.815816+00:00: Parent96caller mixed-throughput/latency improvement ACTIVE; candidate000018
now RUNNING/measurement, resource supervisor69617 active. Main781837,
native781930/startticks191443474, sampler782098, unit
axiom-ycsb-eval-relational-write-contention-000018.service. Qualified source/
configuration/binaries remain frozen. Fresh999561142 load complete; warmup
provisional28419409 commits/600s=47365.681667/s; warm meansms
NO1.986836/Pay1.429760/OS1.939343/Del2.942772/Stock7.739602.
First7.247760 measured seconds52515.948/s, too short for acceptance. Prior96
Axiom33020.730426/s and retained batched Rocks52234.724766/s. Warmup included
variable compaction-overlapped intervals; all recorded. No errors/complete stalls.
Next finish unchanged1800s measurement, updated/history/reopen checks, reap
observer/native/service, source+manifest proof, all-five mean/tail/resource
comparison, final raw pool capture and root completed archive. Remaining gaps
must drive next evidence-backed action; candidate completion is not parent
completion. No new control, stop request or commit. Latest root qualified
launch-correction archive ad7a35d86257c20ff897f23d558fd4d65c43a436631315e3ce86e003bd893c24 PASS.

UPDATE 2026-10-09T00:00:54.930469+00:00: Parent96caller common-write-contention improvement ACTIVE; fresh candidate RUNNING.
Packet /mnt/nvme1/axiom-relational-write-contention.20261009.000018; unitaxiom-ycsb-eval-relational-write-contention-000018.service; main781837; telemetry[{'engine': 'axiom', 'native_pid': 781930, 'start_ticks': '191443474', 'sampler_pid': 782098, 'started_utc': '2026-10-09T00:00:35.673800+00:00'}].
Resource supervisor exec69617 active; launch63531 reaped0. Fresh999561142 seed,
96 transactional/16 loader callers, unchanged600+1800 recorded protocol and
production profile bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234.
Core33/33/fallback/four finite EIO and all workload gates PASS; source399/five
clean binaries qualified. All configuration frozen. Retained96Axiom33020.730426/s
and96batchedRocks52234.724766/s; no new Rockscontrol. Exact4547 old Axiom SST
retirement ty5ginup PASS,294470549504B freed, all other catalog nodes/extents
identical, rawfree875657428992B. Exec77008 reaped0.
Initial launch235819 failed before any native/calibration step: outer launcher
held the service's flock; failed packet/journal retained. Corrected fresh000018
unit owns flock, outer launcher does not. Initial qualification archive PASS
95946494B/e7e5312c89e47467a7399370ae554ce68ee83083f8ef4f109d7ccf004d792487;
launch-correction archive PASS74084391B/ad7a35d86257c20ff897f23d558fd4d65c43a436631315e3ce86e003bd893c24;
full byte comparisons, no exclusions. Archive68877 reaped0. Rootspace preserved
by lossless inactive Sep28 qualification-build relocation89486 reaped0; original
paths symlinked, manifests/fsync/unused proofs, canonical root archives untouched.
Rootfree1268989952B before live mirror,1GiB reserve enforced.
Next monitor/reap workload+observer, frozen completion proof, all-five latency/
CPU/RSS/I/O/routing vs retained96pair, final readonly pool capture/rootarchive;
accept only representative improvement. No stop request or commit. Benchmark
completion is not parent completion; unresolved improvement must continue.

UPDATE 2026-10-08T23:58:05.268648+00:00: Parent96caller common-write-contention improvement ACTIVE. Core yjlmd0pn PASS33/33
plus fallback/four finite EIO/old-manager dependency expected failure. Workload
xdkvlwif PASS, all five clean binaries/source399 intact. Both adapters models,
legacy/timed/Stock20/explicit5/actual96, invalid callers, production preflight,
runner/stop/validator/diagnostic history+reopen passed. Exec67894 reaped0.
Initial tiny Rocks zero-success Delivery failure preserved. Expanded5005-attempt
fixture reached Rocks WriteBufferManagerStallWrites with idle background workers;
stack/decision and timeout retained; exec80056 reaped1. Final matched fixtures
restore original1001 attempts with one warehouse per caller; all five types
success-covered, validator/config/binaries unchanged. This was bounded fixture
coverage, not production or a performance control.
Exact archived212852+profile SST retirement RUNNING exec77008/ty5ginup;
next reap, prepare/freeze/archive and fresh Axiom-only~1B/96/600+1800 vs retained
matched96Rocks. No new control, stop request or commit. Parent not complete.

UPDATE 2026-10-08T23:54:31.830625+00:00: Parent96caller shared-write-contention improvement ACTIVE. Core yjlmd0pn PASS
33/33 plus fallback, four finite EIO and old-manager dependency regression.
Workload xdkvlwif clean build PASS; original tiny Rocks5-caller coverage gate
FAIL preserved status-initial-failure.json: all34 measured Delivery attempts
conflicted, native totals/history/reopen PASS. Validator unchanged. Resume
exec80056 RUNNING: both engines matched explicit5/actual96 fixtures now use
one warehouse per transactional caller and5005 attempts derived from original
1001 budget times5 operation types. Production configuration/protocol unchanged.
Source399 and all five clean binary hashes checked, no rebuild required.
Next reap gate; exact archived212852+profile SST retirement; prepare, freeze,
archive and launch fresh Axiom-only~1B/96/600+1800 vs retained96Rocks. No new
control, stop request or commit. Parent not complete on gate/benchmark alone.

UPDATE 2026-10-08T23:47:39.913859+00:00: Parent96caller common-write-contention improvement ACTIVE. Core yjlmd0pn PASS:
33/33 selected checks, expected failure of old-manager allocation-overlap
regression, actual native batchfallback for snapshots/transactions, exactly4
finite async-pwrite EIO, source-integrity PASS. Exec6144 reaped0. Reclamation
now passes; prior-independent zero-bit stable bottom recovery defect corrected,
empty/live valid and outside binding refusal tested, authoritative recovery
required. Failed vh_sl55v and exact old-engine reproduction preserved.
Workload qualification now RUNNING: clean five binaries, both relational
models/history/reopen, legacy/unequal/actual96 fixtures, diagnostic/validator/
runner/stop and unchanged production preflights. Next reap, exact archived
212852+diagnostic SST retirement, prepare/freeze/archive, launch Axiom-only
fresh~1B/96/600+1800 vs retained96Rocks. No representative control rerun,
configuration deviation, stop request or commit. Completed gate is not parent
completion. Current Axiom DB retained until scoped retirement proof.

UPDATE 2026-10-08T23:43:25.071976+00:00: Parent96caller contention improvement ACTIVE. Initial core vh_sl55v FAIL1/31:
range reclamation reopening reported deleted witness replayed. All new batch/
allocation/reclamation concurrency checks, atomicity, snapshots, transactions,
write stalls, point deletes and range APIs passed. Prior qualified engine
lib linked into the exact same deletion fixture reproduces the failure (old
library proof/log retained), unrelated to new pressure/key changes. Concrete
root cause: generation binding physical26->stable24 is valid in zero-value-bit
bottom, but replay's bound-value guard erroneously requires nonzero valueBits.
Removed that width guard; retain exact range validation and fail-closed outside
binding. Added empty/live zero-bit replay and invalid binding refusal; bottom
reclamation now also asserts authoritative routing. No config/resource changes.
Core clean requalification yjlmd0pn RUNNING, exec6144,33selectedchecks, expected
old key-regression failure, fallback and4finiteerrors. Initial86903 reaped1;
old-engine reproduction completed0wrapper/exit1fixture. Workload gate and
fresh Axiom-only~1B/96/600+1800 vs retained96Rocks follow; current DB retained,
retirement/preparation scripts not executed. Rootfullprofile archive PASS
03439239b8d72673a579eea652d5cb0ad2e97c9298caa9d38bfa05f17f40d3e7. No new
Rockscontrol, stop request or commit. Failed gate closes only that check,
parent remains active and implementation proceeds from the concrete evidence.

UPDATE 2026-10-08T23:38:34.109353+00:00: Parent96caller throughput/latency improvement ACTIVE. Full r92cpjya profile
archive and byte comparison PASS, rootcopy SHA03439239b8d72673a579eea652d5cb0ad2e97c9298caa9d38bfa05f17f40d3e7,
1162315706B, no exclusions. Exec79537/37236 reaped0; staging NVMe archive retained.
Root free1282777088B and1GiB reserve enforced. Lossless inactive-build relocations
92404/3203/99048 reaped0, original symlinks intact. Profile report saved in
bench/workloads/results/20261008-transaction-write-contention-profile.md.
Implemented pressure-independent shared point-batch preparation and key-node
staging/extraction/reclamation outside bookkeeping, unchanged configuration.
Core clean gate vh_sl55v RUNNING, exec86903, lock serialized. New pressure,
allocation and reclamation dependency tests plus both-owner allocation rollback;
expected-failure old-manager check and31selected semantic/memory/recovery checks,
native batchfallback and4finiteasync-pwrite errors follow build. Workload gates,
exact archived212852+diagnosticSST retirement, freeze/archive fresh Axiom-only
~1B/96/600+1800 candidate vs retained96Rocks next. Candidate/lifecycle scripts
prepared only, no new representative run or retirement started. Analysisfixture
6ew25z_6 PASS identityAxiom1 andretainedRocks.6321605134; no native DBoperation.
No stop request or commit; benchmark/profile/gate completion is not parent completion.

UPDATE 2026-10-08T23:33:04.051246+00:00: Parent 96-caller transactional bottleneck improvement ACTIVE. The full matched
212852 pair is complete/PASS, Axiom 33,020.730426/s versus retained Rocks
52,234.724766/s. Diagnostic r92cpjya native/service/perf/sampler all gone;
resource98203, integrity23931 and decoder88826 reaped0. Completion integrity
PASS23:18:21Z; CPU+wait decodePASS23:24:21Z. Complete mixed CPU232207 samples,
caller169153; middle12.022662s wait covers96callers, lost0, negative0,
unmatched switch-ins130; CPU decoder1445out-of-order events. Summed caller
wait958.426997s: batch298.791872, exact-key289.974916, readIO336.685368.
Exact exclusive LockBatchPreparation247.412023; key manager mutexentry
Release143.141381+Acquire141.798243; actual key-conflict CV3.907009. Short
publication24.771604, shardprep23.145943, snapshot3.098559. Categories are
summed blocked time, not removable elapsed fractions. Decision is
transaction-write-contention-decision.md. Source proof already complete;
implementation now removes pressure-induced exclusive copying (same atomic
pacing clock/hard budget) and stages key/owner nodes, defers release frees
outside global bookkeeping. No configuration/capacity/stripe changes.
Deterministic pressure/preparation and allocator/reclamation overlap regressions
being qualified; next selected core/recovery/finite-IOfailure + both relational
models/unchanged96productionpreflights, then fresh Axiom-only1B/600+1800 vs
retained96Rocks. No new Rockscontrol/commit/stop requested. Completed profile
full archive pending; qualified root archivePASS01128347bee9c480b617df3529e33e0f22454a3c6cc782e42180f7c47b933532.
Nine inactive September build dirs losslessly relocated with original symlinks;
receipt callers96-profile-root-relocation.json, exec92404 reaped0. Root free
2159738880B. Current Axiom DB retained, continuation marker binds r92cpjya;
SST retirement waits complete profile evidence archive and exact live catalog.
No native/service running. Completed benchmark/profile is not parent completion.

UPDATE 2026-10-08T23:11:44.263166+00:00: Parent96caller bottleneck improvement ACTIVE; CPU/wait diagnostic RUNNING.
Full fresh pair212852 PASS23:08:12Z, observer61752/70085 reaped0.
Integrity539frozen/399source/14libs PASS23:09:09Z. Axiom33020.730426/s versus
Rocks52234.724766/s=0.6321605134ratio. Meansms Axiom/Rocks: NO2.938317/1.696752,
Pay2.637540/.613991, OS1.378176/3.953217, Del3.876095/6.914049,
Stock5.553092/9.129044. MixedCPUmscommit.448616369/.328783.
Reportbench/workloads/results/20261008-transaction-callers96.md.
CompletedrootarchivePASS60253883B SHA55af4730596021e0e0f60df50c76cb1572151a245429651165b7efec9c1eac94.
Excludedexact2000RocksSST251621779913B plusgenerated4GiBcalibrationtestdata;
allsource/binaries/logs/measurements/proofs/nonSST DBmetadata retained.
Initialoutputcapfailurepreserved/movedto siblingaxiom-callers96-archive-failure.20261008.231009;
completed successfularchive bytecomparePASS. ExactRocksSSTretirementPASS;
allnonSSTfilesidentical. Historical4Septemberbuild/profiledirslosslessly
relocated, originalsymlinks, rootreserve/canonicalarchivespreserved.
Diagnostic /mnt/nvme1/axiom-callers96-model-profile.20261008.r92cpjya,
unitaxiom-ycsb-eval-relational-callers96-profile-231108.service;
main722124/perf722148/native722151/startticks191148563/sampler722153/supervisor722125;
resourceexec98203 active, launchreaped0. QualifiedrootarchivePASS32014289B
SHA01128347bee9c480b617df3529e33e0f22454a3c6cc782e42180f7c47b933532.
Source/configfrozen throughdiagnosticproof.120sallfive96caller continuation,
uniqueHistoryordinals/before/after/reopenchecks,99HzCPU+schedswitch/fp;
fullCPU/middle10%wait withrawnativeframes/state/source-lineattribution.
ParserfixturePASS exactinterval/class/state/nativeoffset/CPUcategory.
Next finish/reap/proveprofile, decoderoot/counters/losses/coverage andactual
releasingowners; implement supportedcommon-costfix, focusedgates andfresh96
Axiom-only candidate against retainedcompleted96Rocks. No moreRocks control,
configuration deviation, stoprequest or commit requested. Benchmarkcompletion
isnotparentcompletion.

UPDATE 2026-10-08T22:53:17.871600+00:00: Parent96caller throughput/latency improvement ACTIVE, source/settings frozen.
Axiom completed/PASS33020.730426 measuredcommits/s,CPU14.852221cores,
0.448616369ms/commit. Rocks remains RUNNING/measurement; at22:52:56Z
53228228measuredcommits/999.3081s=53265.082069/s. This is a real96scaling
gap; NewOrder/Payment means materially lag currentcontrol. Prior16readwait
98.3%cannot establish96bottlenecks. User explicitly requires identifying and
fixing bottlenecks; no stop or configuration change authorized.
Currentmain701602/Rocksnative717636/startticks190821921/sampler717685;
resources61752/progress70085 active. Next fullRocks600+1800/updated/reopen/
postcalibration; reapobservers, completionintegrity, pairedcomparison,
readonlypoolcapture, rootcompletedarchive; exactarchivedRocksSSTretirement.
Then preparedqualified120sallfive96callerCPU+schedulerwaitcontinuation on
currentclosedAxiomDB, source/configpreserved, uniqueHistoryordinals and
before/after/reopenchecks. Followupscripts/decisionrootpreserved under
axiom-evidence/20261008-model-costs/transaction-callers96/followup; NONEof
followup preparation/profile/retirement executed. FullCPU+middle10%wait
analysis coversallclasses andbackgroundwork; identifyactualreleasingowner
andcorrectnessdependency beforemeasuredcommon-costimplementation.
Completedbenchmark doesnot finishparent. No newRockscontrol/commit requested.
Rootfree1.3558GB; preparedlosslessrelocationof4inactiveSeptemberprofile/build
dirs afterpairproof tofundfullperfevidencearchive. Canonicalarchives stayroot.

UPDATE 2026-10-08T22:18:20.490427+00:00: Parent96caller matched comparison ACTIVE/source frozen.
Axiom arm COMPLETE/PASS, native701693 reaped by service22:15:23Z; exact
updated/reopened counters+10000relations PASS. Measurement59437554commits/
1800.00724495s=33020.730425811/s; warm33363.958486394/s;
all79456423/2400.008253382s=33106.729065633/s. CPU14.852221cores,
0.448616369ms/commit; RSS3.910820007GiB. Close1.012511288/reopen50.311859544/
finalclose0.645613533s; min1s13298.5973, zero intervals0. ResultsSHA
1d7a883a87dc82d5743cf32840bebaf897fb2b15a8e86e8687b7e14a3752f175.
Allfive meansms NO2.938317/Pay2.637540/OS1.378176/Del3.876095/Stock5.553092.
This is scaling context, not yet a matched96competitor claim.
Pre-Rocks filesystem calibration PASS22:16:57Z,94s. Fresh Rocks RUNNING/load,
native717636/startticks190821921; main701602;
resource61752/progress70085 active. Telemetry identities [{"engine": "axiom", "native_pid": 701693, "start_ticks": "190535204", "sampler_pid": 701946, "started_utc": "2026-10-08T21:29:16.157724+00:00"}, {"engine": "rocksdb", "native_pid": 717636, "start_ticks": "190821921", "sampler_pid": 717685, "started_utc": "2026-10-08T22:16:58.027553+00:00"}].
No source/settings edits, stop request or commit. Next monitor full fresh
Rocks load+600recordedwarmup+1800measurement+validation/reopen/postcalibration;
then reap observers, frozeninputs/libs/rawpermissions proof, compare both
96arms and contextual16scaling, capture final rawpool readonly, archive/report.
Root compressed Rocks empty log prefix initialized losslessly; originals and
frozen observer untouched. Completion archive must exclude only disposable
Rocks directchild.sst payloads with exact metadata inventory, retaining all
sources/binaries/results/logs/nonSST DB metadata; prepared outside frozen packet.

UPDATE 2026-10-08T21:44:39.615156+00:00: Fresh96caller pair remains RUNNING/source frozen.
Current arm Axiom, mixed elapsed637.216s; cumulative21251694commits,
measured1232825commits since600s boundary. Rocks has not started.
main701602/native701693/startticks190535204/sampler701946;
resource61752/progress70085 active. No failures or stop request.
Next finish Axiom1800measuredseconds, exactupdated-state/history/reopen,
then fresh96Rocks in same service; monitor and compare only after both proofs.
Parent higher-concurrency total-system comparison ACTIVE, no commit requested.

UPDATE 2026-10-08T21:29:38.334112+00:00: Approved fresh96caller pair RUNNING at /mnt/nvme1/axiom-relational-callers96.20261008.212852.
Unit axiom-ycsb-eval-relational-callers96-212852.service, main701602, Axiom native701693,
startticks190535204; resource supervisor61752, progress70085 active;
launch84165 reaped0. Source/settings frozen through both arms and final integrity.
Axiom then fresh batched Rocks,999561142initialkeys,96transaction callers,
16loaders,600srecordedwarmup+1800smeasurement each; allengineprofiles preserved.
Qualifiedrootarchive PASS66178961B SHA
a2b52abb63d3af39d220e28ed30e106bae61d5cbbb0936ce6e63d378240cc96e,
full bytecomparison, rootfree1369509888B. Preparation68629 andarchive reaped0.
Exact203214SST retirement zbb9duop PASS4032files/248935088128allocatedB,
allothercatalogentries/extents/permissions identical;41774 reaped0.
Rawfree892024651776B exceeds increased874732711688B disk-space preflight.
No client limiter, engine config change, stop request or commit requested.
Next monitor both full arms every40-50s; reap native/service/samplers/observers,
verify both profiles/source/libs/rawpermissions, analyze throughput/allfive
means/tails/CPU/RSS/IO/routing/cleanup, archive and report matched96comparison
and contextual16scaling. One completed arm does not finish this objective.

UPDATE 2026-10-08T21:28:46.774073+00:00: Parent96caller comparison ACTIVE. Core pmg14o4m PASS:
33selectedchecks, explicit native fallback and4finite async-pwrite EIO.
Workload58r43ay2 PASS: clean five-binary build, both model/history/reopen
adapters, legacy3/3, unequal5/3, actual96/3 fixtures, invalidcount rejection,
productionpreflights96transactions/16loaders, runner/stop/validation/diagnostic.
Exec97605 and58663 reaped0. Engine profile unchanged. Exact203214 archived
inactive SST retirement running zbb9duop, exec41774; no production run active.
Next reap retirement, freeze approved96freshpair, root archive/byteverify,
launch tracked serial Axiom+batchedRocks~1B/600+1800s; monitor to completion.
Projected raw requirement874732711688B preserves old649422319505B floor and
adds linear6x maximum observed full-stage mixed net growth to prior high-water
plus complete footprint481130708992B. It is a disk-space estimate, no runtime
gate. Expected reclaimed free891704958976B; verify live before launch.
No stop request/commit/configuration deviation beyond approved96callers.

UPDATE 2026-10-08T21:24:29.256280+00:00: Parent higher-concurrency transaction comparison ACTIVE.
Completed 203214 PASS; all native/service/sampler processes gone and observers
56127/5457 reaped0. Completion integrity PASS: 512 frozen, 399 source, 14 libs.
Measured 24420.653221 commits/s versus accepted 181121 24444.729929/s (-0.0985%).
Routing-word candidate rejected; only its two bound source/test files restored.
Completed root archive PASS, 53601876 B, SHA
e8b75472424c8dd38e6e3d999a7a79956b55a81303046034e5edbb80355f5a97.
Approved96 caller harness and mixed profile applied after completed proof;
loader16 and all engine profiles preserved. Mixed profile SHA
c1853541ed2ab7c47a58d7b276c03b95a6827df8a4695fef60b373ee12a630ca.
Core qualification running at /mnt/nvme1/axiom-callers96-core-gate.20261008.pmg14o4m,
exec97605; workload gate prepared, not run. No production run active.
Next finish/reap core, execute workload gate, exact archived inactive SST
retirement and disk-space preflight, freeze/archive and launch fresh~1B pair
Axiom then batched Rocks with96 transaction callers/16 loaders/600+1800s.
No client limiter, engine configuration change, stop request or commit requested.
Both96 arms must complete and be compared; existing16 controls contextual only.

UPDATE 2026-10-08T21:08:29.374011+00:00: parent higherconcurrency transaction comparison ACTIVE.
96foregroundcallers BOTHengines explicitly approved;16loaders/allengineprofiles
unchanged. Runtimewriteadmission/backpressure engineowned; diskspacepreflight
adds no clientlimiter/pertransactiongate. Current16candidate203214 remains
RUNNING, sourcefrozen; measurementends~21:17:24Z thenvalidation/close/reopen.
At21:07:51Z1195.478measuredseconds, latest40s23104.416commits/s.
Resources56127/progress5457 active; main660545/native660636/ticks190195672/
sampler660690. No stoprequest. Candidate notaccepted;181121 remainsreference.
Approved96implementation/proposal/auth/diffs/gate/applyscript preservedroot at
/home/ubuntu/axiom-evidence/20261008-model-costs/transaction-callers96,
/tmp/axiom-transaction-caller-proposal staging. Prepared /tmp/axiom-apply-callers96.py
requirescurrentPASS/integrity/assessment/completedarchive/allgone; NOTexecuted.
Prepared /tmp/axiom-callers96-workload-gate.py requiresunchangedcorehashproof,
legacy+unequal5/3+actual96callerfixtures/history/reopen/invalidcountchecks/
both96productionpreflights; NOTexecuted. Keepbackgroundsettings andloader16.
Next finishcurrentfullcomparison/archive/assess; chooseacceptedenginebasehonestly,
apply/qualifyapproved96harness andserialfreshAxiom/Rocks pair. Needderivefree
spaceestimate for increased netrecordgrowth and reclaimexactinactivearchived
DBSSTs ifneeded. No livepoolreads/retirement/builds during currentrun.
No commit requested; currentbenchmarkcompletion is notparentcompletion.

UPDATE 2026-10-08T20:57:10.856416+00:00: parent transactional throughput / StockLevel objective ACTIVE.
User APPROVED increasedcaller comparison inresponse to concrete96foreground
transactioncaller proposal. Next freshAxiom andfreshbatchedRocks at96mixed
callers; retain16loadthreads/allenginebackgroundworkers/resources/records/
seed/mix/600+1800stiming. This approves newmatched96caller Rocks control,
not an engineworker/configtuning deviation. /tmp/axiom-transaction-caller-proposal/
authorization.json bindsapproval;4fileoptionalcountimplementation staged,
notapplied/built. No stoprequest: current16caller203214continues/sourcefrozen
through fullmeasurement+validation/reopen/integrity to assess routingword
change against retained16caller controls. Then apply/qualify96callerharness,
explicitunequal-loader/caller fixtures/coverage/history/preflights, archive
andlaunch serialfresh96Axiom/Rocks pair. Existing16resultsnotmatched96controls.
Resources56127/progress5457 active; main660545/native660636/ticks190195672/
sampler660690. Next collect currentfullallfive means/tails/CPU/RSS/IO/routing/
cleanup, preserve andassess, then executeapprovedhigherconcurrencycomparison.
No commit or backgroundengineconfigurationchange authorized.

UPDATE 2026-10-08T20:49:58.127164+00:00: parent transactional throughput / StockLevel objective ACTIVE.
User queried16transactioncallers versus historical96KVclients. Confirmed mixed
loop uses options.writers16; genericreaders96 does not drive thisloop. Both
retainedRocks andAxiom arms use16actualtransactioncallers. Existingresults are
comparisons at16concurrency, NOT provenmaximumsystemthroughput/saturation.
Prepared review at/tmp/axiom-transaction-caller-proposal/REVIEW.md andproposal.json:
optionalmixedprotocoltransaction_callers96, separate16loaders, samefresh1B/
600+1800s/seed/mix/semantics andallengineprofiles.4sourcepatches stagedoutside
repo, notapplied/built. Proposed96matchedRocks is a NEWcontrol andrequires
explicitapproval, asdoes theconfigurationdeviation. No approvalreceived yet;
noquestiontoolqueued. Current203214continues unchanged/sourcefrozen.
At20:49:27Z first123.1947measuredseconds3225418commits/26181.47s; provisional
meansms NO0.566032/Pay0.219323/OS1.159282/Del1.165504/Stock4.212312.
Next finishcurrent16arm validation/close/reopen/integrity/archive/assessment
versusaccepted181121/125817/Rocks; preserve96caller proposal forrequireddecision.
Resources56127/progress5457 active; main660545/native660636/ticks190195672/
sampler660690; no stoprequest/commit. Existing13k/swarmwindow processCPU13.22
cores/read5.059GBs/write2.600GBs recordedas correlation, notcausalproof.

UPDATE 2026-10-08T20:32:56.097691+00:00: parent transactional throughput / StockLevel objective ACTIVE.
Fresh routingword203214 RUNNING/load at/mnt/nvme1/axiom-relational-route-word.20261008.203214,
unitaxiom-ycsb-eval-relational-route-word-203214.service, main660545/native660636
(startticks190195672)/sampler660690; resource56127/progress5457,
launch72229reaped0. Source/settings frozen through completion/integrity.
Full fresh999561142keys/16mixedcallers/600+1800s, no newRocks control.
NativeSHA96244a3f1535cbb187ed41979ce36bb6efc74f63525eb7d29bd17d54ea9144c7.
Coree375u2axPASS33/nativefallback/fourEIO,46567reaped0; workload64c1raipPASS,
399sourcebound,3620reaped0. QualifiedrootarchivePASS94265143B SHA
e83b599bb83e25d7ecb6c45a28795fe4e6f38b802815d357171cf433a9b9ebc7,
53551reaped0. Rootfree1497550848B; losslesscompressedlive logmirror.
125817+c8 exactSSTretirement nv3gpebvPASS4257files/267538923520B,
allothercatalogentries/extents andrawpermissions preserved;63754reaped0.
Rawfree906013704192B exceeds unchanged649422319505B guard. Existing125817
results andlatestc8 bound; DB marked retired only. Acceptedreference181121.
Next monitor fullrun every40-50s, reapexactnative/service/sampler/observers,
verifyfrozeninputs/libs/config/rawperms, compareallfive means/tails/systemcosts/
slowwindows/cleanup with181121/125817/retainedRocks. Archive/assess, continue
ifparentgap remains; no newconfiguration/control/commit/stoprequest.

UPDATE 2026-10-08T20:31:56.357842+00:00: parent transactional throughput / StockLevel objective ACTIVE.
Routingword coree375u2ax33checks/fallback/fourEIO PASS,46567reaped0; workload
64c1raip bothadapters/200rowStock/history/reopen/runner/stop/validation/preflight
PASS,399sourcebound,3620reaped0. Next older125817+c8 exactSSTretirement underflock
to restore unchanged headroom, prepare/freeze/archive/launch one fresh1B16caller
600+1800s Axiom candidate vs181121/125817/retainedbatchedRocks. No newcontrol,
configurationchanges/commit. Parent Stockmean/CPUgap remains unresolved.

UPDATE 2026-10-08T20:29:27.068881+00:00: parent transactional throughput / StockLevel objective ACTIVE.
Bounded routingword coregate e375u2axPASS:33selectedchecks137.04s, bothreal
AXIOM_SCAN_URING=0 models and4finiteasync-pwriteEIO, cleanbuild/sourceproof.
46567reaped0. Workloadqualification RUNNING at/mnt/nvme1/axiom-route-word-workload-gate.20261008.64c1raip, serialflock;
no productionbenchmarkactive. Next bothsmalladapters/200rowStock/history/reopen/
productionpreflight, oldercompleted125817+c8 exactSSTretirement because current
free638474780672B is below unchanged649422319505B guard, then prepare/archive
andlaunch fresh1B16caller600+1800sAxiom arm versus accepted181121/125817/Rocks.
Rejected192853archived/reverted, parentgaps unresolved. No resourcechanges/new
representativeRocks/commit request.

UPDATE 2026-10-08T20:24:13.937174+00:00: parent transactional throughput / StockLevel objective ACTIVE.
192853 rejected/archivePASS f63ec55af49bce2e1ddb678fd4947743544c7ad26d6b50701264c1c35982a7e4,
54590566B, full bytecomparison; all priorresults/source preserved. Exact192853
SSTretirement s42718ndPASS,3820files/234500390912B, all other catalogentries
and rawpermissions identical;25794reaped0. Free638474780672B is belowunchanged
649422319505B guard. Older completed125817+c8mzd8q0 exactSSTretirement prepared,
notexecuted duringcoregate; both rootcompletedarchives PASS, latestcontinuation
52dc3157971a0c2df71bb87379535a232fa8375656ca097d9a49939db391df57 bound.
Reviewed rollback/applied2file routingwordchange20:23:00Z underflock,
/tmp/axiom-route-word-staging/application.json binds all5before/afterSHAs.
Clean coregate RUNNING/build at/mnt/nvme1/axiom-route-word-core-gate.20261008.e375u2ax,
exec46567; no productionbenchmarkactive. Next finish33checks/nativefallback/EIO,
workloadqualification then exactolderSSTretirement/headroom and fresh1B16caller
600+1800s Axiom arm vsaccepted181121/125817/retainedbatchedRocks. No new
representativeRocks/configurationchanges/commit; parentgaps unresolved.

UPDATE 2026-10-08T20:22:28.955219+00:00: parent transactional throughput / StockLevel objective ACTIVE.
Candidate192853 COMPLETE/PASS, performance REJECTED: measured23153.999585/s
versus accepted18112124444.729929/s(-5.2802%); all40min23145.395509/s,
CPU0.364578ms/commit(+5.6856%). All five means worse; Stock4.521122ms.
Close0.805865/reopen45.510918/finalclose0.768867s; exactcounters+10000relations
before/after reopenPASS. Integrity20:18:05Z:509frozen/399source/14libs match;
main618826/native618941/sampler619219 and resourceadopter632183 gone, unitinactive;
99551/37200 reaped0, old tool sessions50317/71897 unavailable but original
sampler coverage preserved. Source freeze released. No stop request.
Report bench/workloads/results/20261008-iterator-interval-end.md; assessment.json.
Read-only finalpoolcapture14293 reaped0, free403974389760B. Next archivecomplete
underflock, exactinactiveSSTretirement, reviewed3file interval-end rollback,
apply staged2file boundedroutingwordfix and clean33corechecks/workloadgate.
Next fresh1B16caller600+1800s Axiom arm versus retained181121/125817/Rocks.
No new representative Rocks or configuration changes; no commit request.

UPDATE 2026-10-08T20:07:41.702320+00:00: parent transactional throughput / StockLevel objective ACTIVE.
Fresh interval-end192853 remains RUNNING/measurement, main618826/native618941
(startticks189817253)/sampler619219. Source/settings frozen through completion.
At20:06:41Z measured28,132,257 commits/1231.515s=22,843.616/s; latest40s24,989/s.
Candidate not accepted; full600+1800s and validation/close/reopen still pending.
Direct raw descriptorO_DIRECT verified. Low-bandwidth40s window582MB/s read,
6.17KB/read,0.145ms/read and13.96 weighted requests. Foreground admission OFF;
no CPU quota/throttling.16 callers consume~7.32/8.08 cores in observed window.
Maintenance window20:00:10Z read1.705GB/s/write1.358GB/s,22.75 weighted requests.
See transaction-read-concurrency-decision.md; negative reference tick deltas
are INVALID and excluded. Scalar pread wait is not evidence of ring fallback.
Existing CPU evidence selects shared packed-word loads/mask-phase division.
Implementation/tests STAGED_NOT_APPLIED at/tmp/axiom-route-word-staging;
core/workload/lifecycle scripts prepared, not run. See routing-full-word-decision.md.
Next finish192853, prove allgone/frozen sources/libs/profile/rawpermissions,
compare allclasses/resources/cleanup, archive and assess. If rejected, reviewed
rollback removes only interval-end changes from3files via bounda7nig0h1 source,
then applies staged2file word change; apply script requires rejection/integrity.
Qualify33core checks+unchanged small workloads before fresh1B600+1800s Axiom arm
against retained181121/125817/batched Rocks; no new representative Rocks.
Observers: old tool sessions50317/71897 unavailable; original sampler continuous.
Progress restarted37200; sampler adoption99551/PID632183 records exactidentity.
Root mirror paused at reserve guard, resumed20:03 with native original intact.
Rootreserve restored~1.65GB by lossless relocation of historical baseline build
and profiles, original paths retained, exact hash receipts; primary checkout and
canonical root archives unchanged. Earlier four fixture relocations freed tmpfs,
not root; correction recorded. Completed192853 full archive now fits without
binary exclusions. Prepared exact192853 SST retirement requires completed root
archive/integrity/allgone; not executed. No stop request or commit authorization.

UPDATE 2026-10-08T19:31:02.364916+00:00: parent StockLevel / transactional-model objective ACTIVE.
Fresh representative interval-end candidate RUNNING at/mnt/nvme1/axiom-relational-interval-end.20261008.192853,
unitaxiom-ycsb-eval-relational-interval-end-192853.service, main618826/native618941
(startticks189817253)/sampler619219; resource50317.
Launch72880reaped0; initial observer attempt preceded status publication, reaped1,
restarted afterlaunch; mixed resource coverage begins beforewarmup. NativeSHA
d07b715ee2596a029ad34301c2a134f80f399b9ab55c4ecb6b858f80f4fa2cad. Source/settings frozen throughcompletion/integrity.
Full fresh999,561,142initialkeys/16mixedcallers/600+1800s, no newRocks arm.
Corepr7cqzaePASS22checks/fallback/fourEIO, source340; workloadsu2q3ompPASS both
adapters/200rowStock/history/reopen/runner/stop/config;54068reaped0, source399.
QualifiedarchivePASS19:29:12Z67635694B SHA
2ed6d3caf48ef76aa8d7258893ebccd494bae50f3c2f1aa4e4afdf3e0b90b337,bytecompared.
Rootfree1090732032B; newrootlive log mirror compressed losslessly, exactoffsets
and final fullhash verification; native log intact. Canonicalrootarchivesunchanged.
Completed181121SSTsretired at k4ndsl94PASS19:28:14Z:3947files/244530020352B,
othercatalog nodes/extentsidentical, rawpermissionsunchanged;43997reaped0.
Free651712004096B passes unchanged649422319505B guard. Latest181121continuation
5357ac828b6ad5619954eca5a186fc34bf144b4ab1946b49506801a4a5c91b38 bound.
Rootcompletedduplicate115958/181121mirrors losslesslyrelocated,59486722B, paths
preserved, invalid115958 remainsinvalid. Readonlypoolcapture21734reaped0.
Next monitor/load/warmup/measurement every40-50s; reapobservers/native/service,
verify sources/libs/config/permissions andcleanbinding; compare181121/125817/
batchedRocks allmeans/tails/systemresources/slowwindows/cleanup. Usecompleted
archive excluding only identicalalreadyqualifiedbinaries ifrootreserve requires,
with exacthashverification. No parentcompletionfromrun alone; continueifgapremains.

UPDATE 2026-10-08T19:24:22.957652+00:00: parent StockLevel / transactional-model objective ACTIVE.
Conservative iterator interval end core qualificationPASS at
/mnt/nvme1/axiom-interval-end-core-gate.20261008.pr7cqzae;45969reaped0.
22selectedchecks, both actualAXIOM_SCAN_URING=0 snapshot/transaction models,
four finite async-pwrite failuresPASS. Focused no-terminal-rescan and cap/bound/
prefix/direction/reseek/historical memory-flush-compaction testsPASS; sourceproofbound.
Next unchanged workload qualification including200row Stock fixture, production
preflight, completed181121exactSST retirement ifheadroomneedsit, fresh1B600+1800s
Axiom arm vsretained181121/125817/batchedRocks. No newrepresentativeRocks/configchange.

UPDATE 2026-10-08T19:17:59.349614+00:00: parent transactional-model / StockLevel objective ACTIVE.
Elapsed diagnostic a7nig0h1 COMPLETE/PASS19:13:58Z; service593750/native593774
(startticks189699689)/supervisor593751/sampler593775 gone, session3100 reaped0.
IntegrityPASS19:14:10Z:415frozen/399source/14libs match, rawroot:disk0660.
Measured99,805Stock attempts:scan2.942623ms(58.8%), allpoints1.896854ms,
callerprep0.154458ms(3.1%). CPU3.251923ms; exactpartition99.98884%, timerestimate
0.057878ms. FiveScanOnce/Stock,11.682170scan nativewaves and3.871469pointwaves.
Scanwait1.422833ms/orderedviews0.650768ms; point routing+leases0.884687ms.
Not comparative performance.181121 remains currentthroughputref; fresh nextarm.
Latest DB continuation bound to diagnostic.jsonl SHA
5357ac828b6ad5619954eca5a186fc34bf144b4ab1946b49506801a4a5c91b38.
CompletedarchivePASS19:15:09Z:2241361B SHA
f1cfcaeb6625ec3547d754a2b734ea536aecc8a9c13dbdfe209de33fc5ca2cec;
identical native already hashverified inqualifiedarchive230398c473e2cce82297120ba1547ecd6175b00f3da06a9d25ea3bb609eee5a4.
Reportbench/workloads/results/20261008-stock-elapsed-stages.md.
Selected/applied conservative successful interval-end propagation through
ReadResolution/DatabaseIterator; record/byte/error exits do not proveend.
Focused tests cover terminal no-extra-scan, source exhaustion vsfulloutput,
bounds/prefix/direction/reseek/snapshot memory/flush/compaction. Decision
 docs/production/iterator-interval-end-decision.md. Next clean core qualification,
unchanged workload/config qualification, safe exactinactiveSSTreclamation if
needed, fresh1B600+1800sAxiom arm vsretained controls. No resourcechange/newRocks.

UPDATE 2026-10-08T19:09:37.030790+00:00: parent transactional-model / StockLevel objective ACTIVE.
181121 remains accepted throughput reference: measured24,444.729929/s, +9.960%
vs125817/+25.118% vsbatchedRocks; Stockmean4.415688ms, +8.092% vsRocks.
Exact elapsed-stage diagnostic qualification PASS at
/mnt/nvme1/axiom-stock-stage-gate.20261008.ch3oqi4s; session62842 reaped1.
Initial gate9myf1nrj compile failure preserved, corrected misplaced scope.
Corrected build/model/fixture/history/reopen/timing accounting all passed;
final flag assertion wrongly required -g for wrapper, original FAIL retained in
initial-status.json. verification-correction.json proves compiler flags exactly
match accepted baseline except timing define. No source/binary rebuild needed
for this assertion correction. Qualified151Stock attempts:80initial+71continued,
exact401logicalrows, exclusivewall/CPU; clockpair186.717ns.399sourcefilesbound.
Diagnosticbinary919c3201e9bc7e25fb6026e8d28c57c5b9b3d8b1237226aaac1496bfed0b447e.
Preparing/freezing/archiving one120s16caller all-five continuation on181121 DB.
Next launch service without outerflock; service acquires its own nonblocking lock,
track/reap native/main/sampler; verify frozen inputs/config/permissions and bind
latest DB continuation. Then report scan/allpoints/callerprep ms and execute the
measured next model change. No resource configuration change or newRocks control.

UPDATE 2026-10-08T19:02:02.415430+00:00: parent transactional-model / StockLevel objective ACTIVE.
Point-overlap181121 COMPLETE/PASS. Main573493/native573586/sampler574012 gone;
66779/14703 reaped0. IntegrityPASS18:59:15Z:496 frozen/397source/14libs, no drift;
rawroot:disk0660. Measured24,444.729929/s, all40min24,658.124948/s; CPU0.344965
ms/commit, RSS3.768482GiB. Measured meansms NO0.597789/Pay0.237141/OS1.263597/
Del1.384291/Stock4.415688. Allfive improve vsfresh164336; four beatRocks,
Stockstill8.092% above4.085121. Vsaccepted125817 throughput+9.960%, all+11.640%,
CPU/commit-10.801%; NO/Pay means+1.980%/+1.946%, RSS+6.320%. Accepted as
throughput improvement with known gaps, current performance reference181121;
NOT parent completion. Close0.687242688/reopen46.540644175/final0.845130127s;
cleanup-inclusive24,173.912161/s. Minmeasured60s18,209.244/s, nozero intervals.
Physicalroutes1,468,902,072/routing1,715,750,608B/9.344397510BPE exfences;
duplicate/stale/reclaimerrors/snapshots0. Exactcounters+10000relations beforeafter
reopenPASS; scalarFPR counters excludeMultiGet. Readonly finalpool free411113095168B.
Report bench/workloads/results/20261008-batched-point-overlap.md; assessment.json.
CompletedarchivePASS19:01:20Z:54,416,790B SHA
95bb68ef80094e6fe4a3963aeaa22ad757b04c661a571050dd3febcbc538aed6,bytecompared;
rootfree1,229,262,848B. Four completed duplicate live mirrors relocated losslessly
19:01:16Z,114109245B, originalpaths preserved, separate relocation-stock-stages
receipt; no source/archive/database payload removed.

Exact Stock elapsed attribution APPLIED as diagnostic-only compile hooks, then
qualification RUNNING/build at/mnt/nvme1/axiom-stock-stage-gate.20261008.9myf1nrj, session4442. Native/workload sources frozen
through gate and following diagnostic proof. Default production compiles all
hooks away; separate build AXIOM_READ_STAGE_TIMING=1 only. Timers partition
lifecycle/District/callerSetup/wholeScan/wholeStockMultiGet wall+threadCPU; nested
callbacks excluded fromouter readwait; actual nativebatch waves/requests/bytes,
perStockScanOnce/one-rowSeek/run counts. Staging/tools/tmp/axiom-stock-stage-staging.
Next reap4442 andfinish deterministic accounting/clock overhead, model+401row
smallcontinued fixture/history/reopen, source/build/preflight. Then prepare/archive
one qualified120s16caller all-five elapsed-stage continuation on181121 DB, no
sampling profiler or newRocks. Track exact service/native/sampler identities,
prove source/libs/allgone/rootperms, bind continuation, report scan vs allpoints
andcaller/engineprep msperStock. Continue evidence-selected model fix if unresolved.
Conditional-next-action.md records UNSELECTED conservative terminal-result hint
only if repeated scans dominate; proof must exclude byte/record cap/error exits.
No configuration deviation, newcontrol, commit or stoprequest.

UPDATE 2026-10-08T18:41:58.344370+00:00: parent transactional-model / StockLevel objective ACTIVE.
Representative point-overlap181121 remains RUNNING/measurement; packet/mnt/nvme1/axiom-relational-batch-overlap.20261008.181121,
unit axiom-ycsb-eval-relational-batch-overlap-181121.service, main573493/native573586
(startticks189353416)/sampler574012; resource66779/progress14703 active. No stop
request. Source/settings frozen through native completion and integrity proof.
At18:38:26Z measured16,726,650 commits/673.319s=24,842.086/s, provisional.
Latest user steering requests actual elapsed attribution of scan vs point reads
and preparation. Existing CPU sample and summed-wait percentages do not answer
that critical-path question. Staged diagnostic ONLY at/tmp/axiom-stock-stage-staging: exact exclusive
wall/threadCPU group+stage accounting, native batch issue counts; nested overlap
not double-counted. NOT APPLIED/BUILT/LAUNCHED. Seven modified source copies,
read_stage_timing.h, deterministic timing test, qualify.py, prepare-diagnostic.py,
run-stage-diagnostic.py, analyze.py and decision.md prepared. After181121 source
proof/comparison/report/archive, apply under lock, qualify distinct diagnostic
build and both small/model+401row continued fixtures, preflight exact config,
freeze/archive, one existing120s16caller all-five continuation on181121 DB;
then prove allgone/source/leases/counters/reopen and report ms perStock transaction.
No new Rocks control, engine resource settings, source edits during run, or commit.
Diagnostic completion is not parent completion; select/execute measured next fix
if the transaction gap remains.125817 remains accepted pending181121 decision.
Completed duplicate rootlive141913/153538 mirrors losslessly relocated to
/mnt/nvme1/axiom-completed-live-mirrors.20261008, original paths preserved as
symlinks; originals/archives/evidence unchanged. Receipt relocation-receipt.json;
59,338,934B reclaimed from root, not DB retirement. Root reserve remains1GiB.
Next continue full1800s measurement (ends~18:57:12Z), validation/close/reopen,
reap66779/14703 and all native/unit identities, integrity/compare/report/archive.

UPDATE 2026-10-08T18:13:04.158703+00:00: parent transactional-model / StockLevel objective ACTIVE.
Representative bounded point-overlap181121 RUNNING/load. Packet
/mnt/nvme1/axiom-relational-batch-overlap.20261008.181121; unit
axiom-ycsb-eval-relational-batch-overlap-181121.service. Main573493 started18:12:06Z;
native573586/startticks189353416 started18:12:12Z; sampler574012; resource66779 and
progress14703 active; launch59141reaped0. No stop request. Source/config frozen.
Native SHAbee963c767acdba566ae8a94d33e56b013a8b06c59d4f8aa3977028a31a5af82.
Fresh999561142 keys,16mixedcallers,600s recordedwarmup+1800s measured. Reuses
accepted125817, priorfresh164336, batched Rocks082954; no newcontrol. Effective
profileSHA bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234,
glibc/sharedcacheON/608MiBpipeline32shards/flush8sortauto/comp4/K8/FPR.05/
rawnvme2 unchanged. CPU lookahead state from existingringwindow; no newIObuffers.

Clean corrected coresp8a_um2 PASS18:07:44Z +source338proof18:07:54Z; session53282
reaped0. Workloado8gvhhxm PASS18:10:00Z bothsmallmodels/history/reopen/diagnostic/
preflights +source397proof;69719reaped0. Temporary memory readers end with copied
preparation, removing held-read->flush dependency; exactsnapshot/physicalleases
retained. Initial heldfixture stopapfcjf8k/93048reaped1 andsource preserved.
Retirementwh2beblf PASS18:10:27Z/session71933reaped0: ONLY4531 archived164336
SSTs283248689152B, latest0gsl9xcf continuation bound; allothercatalog/extents/
root/permsunchanged. Rawfree665488195584B >unchanged649422319505Bguard.
Preparation181049 failed beforeanyDBopen on stale prior-assessment filename;
originalmanifest/packetretained, corrected181121prepared independently.
Qualified archivebyteverified18:11:28Z:105731583B SHA
7da5029ca60519bbe3f5c1fa39f9c84ef9c3e6e30232c77c7a108a5f880bf24c;
rootfree1145389056B;26461reaped0. Includes stoppedgate andfailedpreparation.
Next monitor fullload/warmup/measurement/validation/close/reopen; reapsupervisors,
prove frozen source/native/libs/permissions, compare allfive means/tails/slow
windows/resources/routing/cleanup, archive/decide. Stock164336mean5.217494ms still
27.719% aboveRocks4.085121ms;125817 remains accepted. No currentperformance claim.
Completing or rejecting this candidate does not complete parent; continue measured
modelwork if unresolved. No commit/configuration deviation/stop request.

UPDATE 2026-10-08T18:10:03.831893+00:00: parent transactional-model / StockLevel objective ACTIVE.
Corrected bounded-point-overlap coresp8a_um2 PASS18:07:47Z/session53282 reaped0:
22selectedchecks, explicit engine/transaction AXIOM_SCAN_URING=0,4finiteEIO.
Source338proofPASS18:07:54Z, no drift. Held-preparation snapshot/flush test
passed unchanged after temporary copied-memory reader refs release at preparation
end; snapshot history/physical file leases remain through reads. Initial stopped
apfcjf8k packet and exact reconstructed338sourcebytes preserved,93048reaped1.
Workloado8gvhhxm RUNNING/build session69719,started18:07:54Z; same frozen sources/
validated settings. Both small relational/history/reopen/diagnostic/configuration
preflight checks follow clean build, not a new representative Rocks control.
Prepared lifecycle scripts in/tmp/axiom-*batch-overlap*.py. Retirement script
/tmp/axiom-retire-fresh-order.py remains NOT EXECUTED; requires completed164336
and archived0gsl9xcf continuation/inactiveexactidentities, direct SSTs only.
After qualification, retire those SSTs, prepare/freeze/archive candidate, launch
unchanged Axiom-only1B16callers600+1800s. Existing accepted125817, immediate
fresh164336 and batched Rocks082954 references are explicit in next report.
No benchmark currently active, no newRocks/configuration/commit/stoprequest.
Stock164336mean5.217494ms remains27.719% aboveRocks4.085121;125817 stillaccepted.
Completing a gate or candidate does not complete the parent objective.

UPDATE 2026-10-08T18:04:53.104210+00:00: parent transactional-model / StockLevel objective ACTIVE.
Bounded point preparation overlap implemented through engine and DB/transaction
sources. Initial coreapfcjf8k clean build and11checks passed; held-next-preparation
snapshot fixture exposed current-window copied-memory reader refs blocking
ForceFlush. Stopped ONLY identified fixture548667 andctest545525 at18:02:00Z,
core session93048 reaped1; no benchmark/service involved. Source reconstructed
exactly to original338hashes and preserved under stopped packet/source-at-launch.
No weak test replacement. Temporary memory readers now end with CPU preparation:
all values/ranges/sequences copied, snapshot protects history, physical metadata
leases separately span disk waves. Both preparation windows keep no tablecursor.
Next clean coresp8a_um2 RUNNING/build, session53282, sources frozen; same22selected
checks+actual AXIOM_SCAN_URING=0 snapshot/transaction checks+4finitewritefailures.
Initial extra fallback arguments corrected before they were ever executed.
Next reap/PASS andsource338proof, clean workload bothmodels/history/reopen/
diagnostic/preflights/source397proof; then qualified retirement only archived
inactive164336 SSTs with latest0gsl9xcf continuation, prepare/freeze/archive and
one unchanged Axiom-only1B600+1800s candidate. Comparison adds immediate164336
pre-overlap candidate alongside accepted125817 and existing batched Rocks082954.
No newRocks/control/configuration/commit/stoprequest.125817 still accepted;
Stock1643365.217494ms remains27.719% slower than Rocks4.085121ms. Parent does
not end at a rejected experiment, completed profile, gate or benchmark.

UPDATE 2026-10-08T17:57:14.932907+00:00: parent transactional-model / StockLevel objective ACTIVE.
Residual fresh-order profile0gsl9xcf PASS/integrity17:40:53Z:413 frozen inputs,
397 sources,14 libraries; main538492/native538520/perf538519/sampler538540 gone,
35754/96953/91041/1270 reaped0. Same rawperf decoded;99,096CPU/34,752Stock,
0 lost,6boundaryswitchins,798/34,752Stock native callsites unresolved retained.
Stock ordered43.312615%CPU;batch routing25.791321%. Middle12.012773507s:
orderedscan15.698215506 / batchpoint6.436255375 summedthreadseconds; neither
sample fractions nor summedwaits are removable critical-path contributions.
Latest164336 continuation0gsl9xcf exact counters and10000relations before/after
reopenPASS; bound database-continuation.json, original benchmark immutable.
Profile archivePASS17:48:25Z,261334360B SHA
161f4a42b7ce407eb07c379cfdba1f272b53b4149905509ddcb244f8795af85c;
rootfree1254625280B,losslesscompare/1GiB reserve.86620 reaped0.
Report bench/workloads/results/20261008-fresh-order-model-profile.md.

Selected bounded MultiGet preparation overlap IMPLEMENTED/UNQUALIFIED.
DB/transaction wrappers previously capped every engine call at one ring window;
internal bounded source now carries prepare/finish through those callers, so
first submitted current read overlaps next family/key/memory/routing/lease CPU.
Only two CPU states, capacities from existing BatchWindow, second allocated
only for larger inputs; existing I/O slabs/ring/settings unchanged. Finish and
private merge/TTL remain after drain. Pessimistic update lock-wait path stays
serial: it releases DB lifetime lock. Snapshot/physical owners/validation and
exception drain retained. New deterministic real submission/held preparation/
independent Put+flush/snapshot/provider-failure test. Decision
 docs/production/batched-point-overlap-decision.md.
Next clean selected core gate +finite failures, source proof, clean workload
models/history/reopen/diagnostic/preflight. Then archive qualified packet,
retire ONLY archived inactive164336 SSTs (latest0gsl9xcf continuation), and one
unchanged Axiom-only1B600+1800s candidate, compare allfive/tails/resources.
No new Rocks/control/configuration/commit/stop request.125817 remains accepted;
Stock164336 mean5.217494ms is27.719% slower than Rocks4.085121ms. Four class
means beat Rocks; improvement of allfive versus earlier Axiom never meant allfive
beat Rocks. Candidate or diagnostic completion does not finish parent.

UPDATE 2026-10-08T17:36:14.241146+00:00: parent transactional-model / StockLevel objective ACTIVE.
Fresh-order164336 native PASS; integrity PASS17:32:17Z:489 frozen files,
397 qualified sources,14 libraries, no mismatches; clean build binding PASS.
Main524890/native524983/sampler525257 gone; sessions87529/77372 reaped0.
Raw root:disk0660 restored. All updated counters and10000 sampled relations
passed before/after reopen. Measured22,292.376190/s (+0.278%vs accepted125817),
all40minutes22,901.435839/s (+3.687%), CPU0.371926ms/commit (-3.830%),
RSS3.666447GiB (+3.441%). Meansms: NO0.641148,Pay0.250756,OS1.347814,
Delivery1.441236,Stock5.217494; aggregate0.716736. Four means beat Rocks,
Stock remains27.719% above4.085121ms. NO/Pay worsen9.377%/7.799% vs125817.
Min1s9177.150/s, minmeasured60s16359.957/s, nozero intervals. Close0.847499303 /
reopen49.450589983 / finalclose0.626990310s; cleanupinclusive22425.592886/s.
Finalroutes1431921830, routing1644950144B/9.190167282BPE excluding fences;
duplicates/stale/reclaimerrors/snapshots0. Scalar falseprobe counters only.
Tail10,737,665,824 vs accepted115,617,019,672; indexbuilds52,948,446 vs2,456,569.
NOT_ACCEPTED_AS_OVERALL_MODEL_FIX;125817 remains accepted reference.
Report bench/workloads/results/20261008-fresh-ordered-runs.md.
Archive byte-verified17:34:30Z:completed-fresh-order-164336.tar.zst,
54,667,537B SHA a8d469a3f8103b93b4508b4bbed07120223af853543236ed8ef75dae682abf03;
rootfree1518186496B,1GiB reserve. Finalpool readonly capture/session45678 reaped0;
free432342564864B. Report initially refused by global lock while capture ran;
retried after capture finished, separate receipt. No repeated native run.

Residual diagnostic0gsl9xcf RUNNING, packet
/mnt/nvme1/axiom-fresh-order-model-profile.20261008.0gsl9xcf; unit
axiom-ycsb-eval-relational-fresh-order-profile-173452.service.
Main538492 started17:35:27Z; perf538517; native538520/startticks189133020;
resource supervisor538539/session35754, sampler538540. No stop request.
Native diagnostic SHA33a221a2c8f4613f6113f7ae564890cb7a722269c6a8f7bb5c074c65813fa244.
One qualified120s all-five continuation on completed164336 DB, then Close/reopen;
same source/resources, no representative throughput acceptance from diagnostic.
Source frozen through diagnostic completion/integrity. Question distinguishes
far more index publications/ordered seeks/merges/refusal from batch routing/
decode/serial windows; cover allfive and lost/unresolved records.
Next monitor, reap35754/all PIDs, completion/integrity + bind continuation;
decode corrected perf field format (same rawcapture), native source attribution,
archive, choose and implement measured cause. Conditional flush-snapshot reuse,
bounded batch-window overlap and unselected requirements in/tmp/axiom-followup-ordered-model-hypothesis.md.
No newRocks, configuration deviation, stop request orcommit. Completing or
rejecting a candidate does not finish the parent objective.

UPDATE 2026-10-08T17:11:14.456772+00:00: fresh164336 RUNNING/measurement; parent ACTIVE.
Main524890/native524983/sampler525257, resource87529/watch77372 unchanged and
active; no stop request. Same frozen qualified sources/settings/native SHA as
16:49 checkpoint. Load999561142/351.487240194s=2843804.917209inserts/s;
independent history, slower than accepted Axiom125817 (3,324,512.456920/s).
Warmup14837182/600s approximately24728.637/s; definitive phase rows follow native
completion. At17:10:56Z measured15094678/629.313s=23985.949/s; allmixed29931860/
1229.313s=24348.438/s. Provisional cumulative measured meansms: aggregate0.666124,
NO0.597540/Pay0.233712/OS1.268409/Del1.271514/Stock4.869899. Stock still above
Rocks4.085121; four classmeans below Rocks there. No current performance acceptance.
All warmup/slow windows remain recorded; no failures reported. Accepted125817
remains reference. No newRocks, configuration changes orcommit.

Next finish remaining unchanged measurement, validation/close/reopen, reap
87529/77372 and prove frozen build/source/native/libs/permissions before edits.
Completion/compare/read-service/pool/report/archive scripts prepared in/tmp.
If finalgap persists, conditional/tmp/axiom-prepare-fresh-order-model-profile.py
is prepared but NOT executed: one existing120s all-five continuation to distinguish
changed ordered-run seek/merge/refusal costs from batch routing/decode/serial I/O.
Old2f profile does not directly attribute this new index algorithm. Only capture
if final comparison leaves a concrete gap. /tmp/axiom-followup-ordered-model-hypothesis.md
records unselected bounded window-overlap and flush-snapshot reuse/lifetime
hypotheses; no code edit or performance claim. Candidate completion is not parent
completion; continue the evidence-backed unresolved work without another prompt.

UPDATE 2026-10-08T16:49:09.045338+00:00: parent transactional-model/StockLevel objective ACTIVE.
Fresh ordered-run164336 representative RUNNING/load. Packet
/mnt/nvme1/axiom-relational-fresh-order.20261008.164336; unit
axiom-ycsb-eval-relational-fresh-order-164336.service, main524890 started16:44:27Z,
native524983/startticks188827516 started16:44:33Z, sampler525257 started16:44:42Z.
Resource supervisor87529/progress watch77372 active; launchwrapper3714 reaped0.
No stop request. Native SHA
c87f3e1698dc406b0c3a36bf4b166c4d3c35b24f118585f8281b6ff66ab208d9.
Source/configuration frozen. Fresh999561142 keys,16 mixed callers,
600s recorded warmup+1800s measurement; accepted Axiom125817 and existing matched
batched Rocks082954 controls reused. Latest16:48:33Z684939136keys/235.011s.

Clean corepmz9vks3 PASS16:38:56Z:22selectedchecks+4finitewrite failures,
session14341 reaped0, source338matches16:39:54Z. Clean workloadwkxp9sft
PASS16:41:56Z both models/history/reopen/diagnostics/preflights, session62898
reaped0, source397matches16:42:49Z. Initial fixturecompilefailurefx8dmex7
preserved separately; packed field value copies corrected fixture before clean gate.
Retiremento469495z PASS16:43:03Z/session73900 reaped0: only3740archived153538
SSTs/237160628224B; all other nodes/extents/root/permissions unchanged,
rawfree681257730048B.153538database-retired receipt recorded; accepted125817
and all evidence retained. Qualified fresh archive byte-verified16:44:27Z,
65764548B SHA f6eee37fc817ee8d2f823a8396e9510634b8a092666477f2f02403abaafd4346;
rootfree1606623232B,1GiB reserve. Initialmanifest immutable.

Fresh actual pieces share old immutable arrays without partial-prefix replacement;
existing fanout/block/minimum/consolidation constants and charged budget unchanged.
No performance acceptance before full comparison.125817 remains accepted;
153538rejected/rolledback,141913unaccepted,115958invalid stay excluded.
Next monitor fullload/warmup/measurement/validation/close/reopen, reap observers,
prove finalsource/native/libs/build/permissions, compare allfive means/tails,
slowwindows/resources/routing/cleanup, archive and decide. If unresolved,
continue evidence-backed model work; completing a candidate does not finish parent.
No newRockscontrol,configuration change orcommit.

UPDATE 2026-10-08T16:37:44.191646+00:00: parent transactional-model/StockLevel objective ACTIVE.
Ordered-key153538 nativePASS16:23:47Z, exact updated counters and10000 relations
before/after reopenPASS; main485404/native485440/sampler485626 gone, observers
56162/64627 reaped0. IntegrityPASS16:24:20Z477frozen/397sources/14libs,no mismatches,
clean-build bindingPASS, rawroot:disk0660. Source freeze released after proof.
Measured22507.201572/s (+1.244% vs accepted125817); all40min22002.046831/s
(-0.385%); CPU0.396260ms/commit(+2.462%),RSS3.603943GiB(+1.678%). Meanms:
NO0.617765/Pay0.246741/OS1.335618/Del1.453803/Stock5.352274; aggregate0.709920.
Four beatRocks, Stock remains31.019% above4.085121ms. NO/Pay means worsen5.388%/
6.073%vs125817; some p99.9/maxima and slowminute worsen. Min1s5561.849/s,
minmeasured60s11597.935/s,nozero intervals. Close0.787497/reopen44.629307/
final0.810736s. CPU/resource/warmup costs prohibit overall acceptance.
Candidate REJECTED_AS_OVERALL_PERFORMANCE_CANDIDATE;125817 remains accepted.
Full packet archived/byte-verified16:25:55Z54442943B,SHA
7e215dff80f9c16a805a5e32505b53dbc3e3cfba05505f2fe1a2620bbd78456d;
completed-ordered-key-153538.tar.zst. Rootfree1672097792B,1GiB reserve.
Report bench/workloads/results/20261008-ordered-key-kernels.md.
Rawreadonly finalpoolfree444097101824B; current153538 SSTs retained for now.
Three pure-kernel source files restored from qualified2f2haam4 without oldmtime;
rollbackreceipt separate, binary oracle retained. No commit/configuration change.

Fresh ordered-run replacement IMPLEMENTED, UNQUALIFIED. Measured116579686112
tail records/14807289 scans motivate actual-fresh-piece immutable publication;
no growing partial-prefix carry/replacement. Existing512block/8fanout/8minimum/
65536consolidation and12Bentries unchanged. Classes derived from actual counts,
nonincreasing with fewer thanfanout runs/class; published arrays merge only
into a larger class. Balanced adjacent passes charge both arrays/boundaries/
control/pinned views. Busy/refused builder leaves readable oldview+capturedtail;
release publication only after exact prefix coverage. No write-side work.
FreshOrderReuse checks contiguous/exact IDs, mixed append extents, sharing,
retained arrays, class/fanout/amortized work, snapshots and byte bound.
Decision docs/production/fresh-ordered-run-decision.md.

Coregatepmz9vks3 RUNNING/checks, session14341; clean buildPASS,22selected checks
then4finitewrite failures. Native source frozen. Predecessorfx8dmex7 failed
ONLY newtest compile (packed fields forwarded by reference); engine compiled.
Session84544 reaped1, logs+initialimplementation/testgenerator preserved;
correctedvalue copies and stale comments before newclean build. No result erased.
Workload/tmp/axiom-fresh-order-workload-gate.py PREPARED/notrun. Next corePASS/
source338proof, workloadclean smallmodels/history/reopen/preflight/source397proof;
then prepared/tmp/axiom-retire-ordered-key.py underglobal lock ONLY archived
153538 SSTs, preserve125817/root/allothercatalog/evidence. Prepare/freeze/archive/
launch fresh unchanged Axiom-only1B600+1800s via/tmp/axiom-prepare-fresh-order.py
and/tmp/axiom-launch-fresh-order.py (waits comparison file before observers).
No new Rockscontrol,settings change,stoprequest orcommit. Benchmark or rejected
candidate completion does not finish parent; continue until verified outcome or
concrete exhausted blocker requiring user input.

UPDATE 2026-10-08T16:01:02.188735+00:00: ordered-key153538 RUNNING/measurement.
Native485440/main485404/sampler485626; supervisors56162/64627 active. No stop
request. Latest sample16:00:46Z:10665090 measured commits/487.321s,21885.132/s;
allmixed22957046/1087.321s,21113.398/s. Provisional means from preceding sample:
overall0.716324ms, StockLevel5.534497ms; existing Rocks overall0.817833ms /
Stock4.085121ms. Four class means below Rocks there; Stock gap remains. No
current performance acceptance or significance claim. Warmup12291956 commits
in600s,20486.593/s. Source/resources frozen, profiles unchanged, no newRocks.
Accepted125817 remains reference;141913 unaccepted; rejected/invalid candidates
stay excluded. Next finish unchanged1800s measurement, close/reopen/counter
validation, reap observers, integrity/build/source/library proof and full
latency/resource/slow-window/routing/cleanup comparison and archive. Parent
ACTIVE; candidate completion alone will not end the parent objective.

UPDATE 2026-10-08T15:38:24.526561+00:00: parent objective ACTIVE; ordered-key representative RUNNING/load.
Packet /mnt/nvme1/axiom-relational-ordered-key.20261008.153538; unit
axiom-ycsb-eval-relational-ordered-key-153538.service; main485404 started15:35:53Z,
native485440/startticks188416152 (15:35:59Z), sampler485626;
resource supervisor session56162 and progress watch64627 active. No stop request.
Native SHA b5e2c0e97e7acdbc0ec8f65283b753ca5e83fecd6ef241020fcf16164381ffdf.
Frozen source/resources unchanged; fresh999561142 keys,16 mixed callers,
600s recorded warmup+1800s measurement, existing Rocks082954 control.
Coreayolxi5l22checks+4finite failures and workloadrmlm7b69 both models/
history/reopen/diagnostic/preflightsPASS, sessions51228/93697 reaped0.
Source proof338/397filesPASS. Initial observers preceded comparison.json,
exited1; observers restarted after file creation, native not restarted;
correction receipt preserves initial-load telemetry omission, fullmixed yetto start.

Retirement7zdhee0zPASS15:35:20Z/session83696reaped0: only4363 archived141913
SSTs/273568235520B; allothernodes/extentsidentical, permissionsunchanged,
rawfree694499147776B. Accepted125817/root and all evidence preserved.
Qualified archive byte-verified15:35:42Z65302880B,
qualified-ordered-key.tar.zst SHA6b4869255aa00136e32638692efee9108c55160580293caf18160e2c937534db;
rootfree1758633984B,1GiB reserve retained. Initialmanifest immutable.

Next monitor to nativecompletion, drain/reap observers, prove source/native/libs/
permissions/build binding, compare allmeans/tails/resources/slowwindows/routing/
close/reopen and archive.125817 remains accepted reference;141913 unaccepted
combined candidate. Stock gap33.638%vs Rocks remains unresolved; no speedup claim
for current candidate. Rejected051226/105220 and invalid115958 excluded. No new
Rocks,configuration change orcommit. Benchmark completion is not parent completion.

UPDATE 2026-10-08T15:35:35.492646+00:00: parent transactional-model / StockLevel objective ACTIVE.
Shared ordered-key implementation passed clean core ayolxi5l (22 checks + 4
finite write failures; session 51228 reaped 0) and clean workload rmlm7b69
(both small models/history/reopen, diagnostics and unchanged production
preflights; session 93697 reaped 0). Source integrity: 338 / 397 files, no drift.
No performance claim before representative evaluation. Accepted reference
remains Axiom125817; matched batched Rocks082954 reused without rerun.
141913 remains an unaccepted combined scan-overlap candidate: overall mean
0.704116 ms vs Rocks0.817833 ms, but StockLevel5.459261 vs4.085121 ms remains
33.638% slower. NewOrder/Payment means and some tails regressed vs125817.

Guarded retirement RUNNING: packet7zdhee0z, session83696; only archived141913
candidate direct-child SSTs, after completed/archived continuation2f2haam4.
Original pool/root, accepted125817 DB, other catalog entries and all evidence
retained. No stop request. Prepared ordered-key lifecycle scripts in /tmp;
next reap retirement/PASS, prepare/freeze and byte-verify qualified archive,
launch fresh unchanged Axiom-only999561142-key/600+1800s comparison, monitor,
verify lifecycle/counters/reopen/resources/all means/tails and decide. No
configuration change, new representative Rocks run or commit. Completion of
this candidate does not finish the parent objective.

UPDATE 2026-10-08T15:29:03.233321+00:00: parent StockLevel/model latency objective ACTIVE.
Residual profile2f2haam4 COMPLETE/PASS; completion integrity15:17:22Z413frozen/
397sources/14libs, no mismatches,native/main/perf/sampler gone,supervisor91135
reaped0,rawroot:disk0660. CPU103680samples,Stock39997;ordered57.332%,routing18.604%;
scanI/O71.054%ofStock middle12.011s summedwait;no lostevents,4boundaryswitchins.
Native source attribution38927/39997Stock samples resolved;all unresolved retained.
Two output-format decode failures preserved; same raw capture reused,decodePASS
15:19:56Z,exec15368reaped0,source attribution44217reaped0. Original141913output
unchanged,latestDBresults2f2haam4/diagnostic.jsonl bound separately.
ArchivePASS15:23:18Z269817789B,SHA9af25861e103f433f2498003001d68975d293e38d5d7500e6cced3917dbc8757;
completed-overlap-model-profile-2f2haam4.tar.zst. Profile report and decision:
bench/workloads/results/20261008-residual-ordered-key-profile.md,
docs/production/ordered-key-work-decision.md. Rootfree1825374208B,reserve1GiB.

Selected measured shared work IMPLEMENTED: Memtable KeyPrefix uses existing
bounded word helper;EntryLess/EntryKeyBelow/merged/tail use cached prefixes and
one exact comparison;scan heap compares a key pair once. Same12-byteOrderEntry,
unsigned key/short/empty order,sequence-descending ties,reverse/coverage rules,
allocations,leases,locks,waveform andresource profiles. NewOrderedBinaryKeys
integration oracle covers embeddedzeros/highbytes/longprefixes/lengths/versions.
No performance acceptance before representative test. Current scan-wave overlap
remains a combined candidate;125817 remains accepted performance reference.

Core gateayolxi5l RUNNING/clean build,exec51228;22selected checks including
byte_key_order guardpages/history/budget,snapshots/merge/range/family/TTL/private
transactions and retained overlap/drain/fallback/EINTR;4finitewrite failures follow.
Native source frozen through gates. Next reap corePASS/source proof;run prepared
/tmp/axiom-ordered-key-workload-gate.py (clean build,smallmodels/history/reopen/
preflights);then /tmp/axiom-retire-scan-overlap.py underglobal lock, guardedonly
archived141913SSTs with completed2f2haam4 continuation. Retainaccepted125817DB/root.
Prepare/freeze/archive/run freshAxiom-only1B600+1800s against125817/Rocks082954.
No newRocks,configuration changes,stop request orcommit. Failedexperiment or
benchmark completion does not finish parent. Rejected051226/105220,invalid115958
remain excluded. Latest representativeStock5.459261ms vs Rocks4.085121ms gap
33.638% unresolved;four classmeans beatRocks,three improvevs priorAxiom125817.

UPDATE 2026-10-08T15:15:20.566028+00:00: parent StockLevel/model latency objective ACTIVE.
Scan-overlap141913 native COMPLETE/PASS; integrity15:07:30Z479frozenfiles/
397sources/14libraries, no mismatches, clean-build bindingPASS, native/main/
sampler gone, supervisors38554/73576 reaped0; rawroot:disk0660.
Measured22,691.972/s vs accepted12581722,230.571/s (+2.076%);all40min22,690.294/s
(+2.731%). Overallmean.704116ms vs Rocks.817833ms;four classmeans beat Rocks,
Stock5.459261ms vs4.085121ms remains33.638% slower. NO/Pay means worsen2.544%/
3.043% vs125817;CPU percommit+.438%,RSS+2.023%,minimum60s12,956.308/s worsens.
Load2.826M/s vs prior3.325M/s slower; one history does not isolate attribution.
Candidate NOT accepted as complete model fix;125817 stays accepted reference.
Full packet archived/byte-verified15:10:39Z:completed-scan-overlap-141913.tar.zst
53,936,371B,SHA1b871150ed91cb4a19fc43db1d17baf552006200cfa75abca195073ae1b65c9b.
Report bench/workloads/results/20261008-scan-wave-overlap.md;original receipts
unchanged. Readonly finalpoolfree463,777,824,768B; originalpool/root retained.

One qualified120s residual-cost diagnostic RUNNING, packet /mnt/nvme1/axiom-overlap-model-profile.20261008.2f2haam4;unitaxiom-ycsb-eval-relational-overlap-profile-151209.service,
main462842,started2026-10-08T15:12:30Z,perfPID462867,
native462870/startticks188275323,sampler462872,
supervisor462844/exec91135. Native source frozen; no stop request.
Profile fullCPU+middle10% wait attribution across allfive plus nativePC/symbol
source-line sites distinguishes ordered tail/index/heap/refills from batch
routing/metadata/decode. Existing settings preserved, no diagnostic acceptanceTPS.
Current141913 DB will be continued; bind latestdiagnostic results separately.
Next finish/reap/verify profile, decode_overlap_model.py then
/tmp/axiom-attribute-native-lines.py, select measured common cause, implement and
qualify. No more audit or benchmark-only completion.125817 remains acceptedbase.
No newRocks/config/commit. If nextfresh1B required, archive and guarded-retire only
candidate141913 disposableSSTs after profile complete; preserve125817 bestDB/root.
Rejected051226/105220 and invalid115958 excluded. Rootarchive reserve1GiB remains.

UPDATE 2026-10-08T14:48:24.678216+00:00: scan-overlap141913 RUNNING/measurement.
Latest observation14:47:56Z:16,841,832measurement commits/728.338s,
23,123.654/s provisional; allmixed30,453,012/1328.338s,22,925.653/s.
RecentStock5.536ms is not a final phase mean. Accepted prior125817 Stock mean
5.787856ms vs Rocks0829544.085121ms remains the unresolved baseline gap.
Exact unit/main/native/sampler identities unchanged from14:34 update;
resource supervisor38554 and watch73576 active, no stop request. Native source/
config frozen. Finish remaining~18min measurement plus updated/Close/reopen/
reopened checks, reap observers, run prepared integrity/build binding and
comparison/report/archive helpers. Reuse valid125817/Rocks082954 controls.
Qualification and qualified root archive PASS; configuration unchanged.
Parent StockLevel/model latency and M3-M8 evaluation ACTIVE; no new commit.

UPDATE 2026-10-08T14:34:37.028625+00:00: parent StockLevel/model latency objective ACTIVE.
Candidate141913 full999,561,142-key load finished; recorded warmup RUNNING.
At14:34:11Z:11,199,738commits/503.123s,22,260.435/s cumulative;
recent24,826.267/s and StockLevel5.081ms are provisional, not acceptance.
After600s warmup, finish1800s measurement and exact updated/Close/reopen checks.
Packet /mnt/nvme1/axiom-relational-scan-overlap.20261008.141913;
unit axiom-ycsb-eval-relational-scan-overlap-141913.service, main448863,
native448907/startticks187959437, sampler449104; supervisor38554/watch73576
active, no stop request. Freeze native source/settings until full completion proof.
Coreizx2u4t3/workload322fmk0y/pooled fixture PASS, clean build SHA b4393afc0849c4b8f31455ff3595c3c90e6d1b55a5755dcf2b8231a434f5eb6f;
qualified archive57429351a27f0bbe0cbf7e7dc5552c48c0c07689dbb227519de212a48861ea09.
Reap observers, completion/source/library/build binding, final pool capture,
comparison/report/archive helpers prepared in /tmp. Reuse125817 and Rocks082954.
Accepted125817 overall attempt mean.718764ms beats Rocks.817833ms; four class
means beat Rocks, Stock5.787856ms vs4.085121ms remains41.681% slower.
All-five earlier improvements were versus prior AXIOM095103, not Rocks.
Do not mark benchmark completion as parent completion. Rejected051226/105220,
invalid115958 stay excluded. No configuration changes, new Rocks run or commit.

UPDATE 2026-10-08T14:20:48.939590+00:00: scan-wave overlap candidate141913 RUNNING/load.
Packet /mnt/nvme1/axiom-relational-scan-overlap.20261008.141913;
unit axiom-ycsb-eval-relational-scan-overlap-141913.service, main448863,
started14:19:47Z; native448907/startticks187959437, samplers[449104];
resource supervisor exec38554 and progress watch73576 active. No stop request.
First observer launches raced comparison.json creation and exited before any
sampler start; retry succeeded during first load seconds. No native retry.
Full mixed resource coverage and append-only root live mirror required.
Native source/config frozen through lifecycle/completion integrity.

Coreizx2u4t3 PASS21checks+4finite async-pwrite failures, source338 PASS14:16:02Z;
workload322fmk0y PASS both small models/history/reopen, runner/stop/diagnostic/
production preflights, sources397 PASS14:18:23Z, exec43388 reaped0. Pooled sparse/
zero/fragmented128MiB correctness fixture PASS14:18:32Z, exec68092 reaped0; only
scratch file backing, no production device access. Fresh clean-build native SHA
b4393afc0849c4b8f31455ff3595c3c90e6d1b55a5755dcf2b8231a434f5eb6f.
Canonical production/mixed profile hashes unchanged.

Archived superseded095103 SST retirement7ou0s2v3 PASS14:19:09Z:3679files/
229,839,470,592B reclaimed, all other catalog nodes/extents identical,
permissions unchanged. Best125817+c8mzd8q0 DB and original raw root retained;
rawfree709,723,422,720B exceeds unchanged649,422,319,505B admission.
Qualified candidate/gates/retirement root EBS archive byte-verified14:19:38Z:
qualified-scan-overlap.tar.zst68,141,153B,
SHA57429351a27f0bbe0cbf7e7dc5552c48c0c07689dbb227519de212a48861ea09.
Live mirror uses live-axiom-relational-scan-overlap.20261008.141913.

Next finish999,561,142 load +600s recorded warmup+1800s measurement and exact
updated/Close/reopen/reopened checks. Reap38554/73576, verify frozen source/
packet/libraries/raw permissions/clean-build binding before further native edits,
then full comparison vs accepted125817 and matched batched Rocks082954 (reuse,
no new control). All-five means/tails/slow windows, CPU/RSS/I/O/routing/cleanup
required. Stock mean gap5.787856ms vs Rocks4.085121ms remains unresolved; all-five
prior improvements refer to AXIOM095103, four beat Rocks. Parent model/latency/
M3-M8 evaluation remains active. Rejected051226/105220 and invalid115958 excluded.
No configuration changes or commit.

UPDATE 2026-10-08T14:18:15.563085+00:00: scan-wave overlap coreizx2u4t3 PASS21/21 +4finite injected failures;
exec24759 reaped0, source integrity338files PASS14:16:02Z. ActualSQ/CQ/pending-pipe
submission-before-work proof, over-depth/exact-once/drain/empty/fallback, CPU
exception deferred until real wave completion, EINTR/fullscan and snapshot/
merge/range/family/private transaction models PASS. Ordered preparation body
unchanged vs125817; canonical profile hashes unchanged; fresh-object clean build.

Workload322fmk0y RUNNING/global lock, exec43388, clean build on same settings.
Next finish/reap both small models/history/reopen/runner/diagnostic/production
preflights and source proof; then one small pooled sparse/zero/fragmented fixture
(ephemeral source bound to qualified core, no production device access), guarded
retirement of archived superseded095103SSTs, preserve best125817+c8mzd8q0 DB/root,
freeze/archive and fresh Axiom-only1B/600+1800s mixed candidate. Reuse matched
Rocks082954. Native source/config frozen. No new Rocks/config/commit/stop request.
Parent StockLevel/model latency work remains ACTIVE; Stock5.787856ms vs4.085121ms
Rocks unresolved. All five latest mean improvements refer to prior AXIOM095103;
only four means beat Rocks. Earlier accepted routing result is not parent completion.

UPDATE 2026-10-08T14:12:10.186138+00:00: parent transaction model/StockLevel latency investigation ACTIVE.
Routing125817 accepted:22,230.571482/s vs prior09510321,222.243862/s and matched
Rocks08295419,537.402849/s. All five means improve versus PRIOR AXIOM, four beat
Rocks; Stock5.787856ms vs Rocks4.085121ms remains41.681% slower. Three p99.9
values and minimum windows worsen; no all-latency completion claim.

Qualified diagnostic c8mzd8q0 COMPLETE/PASS14:01:34Z; integrityPASS14:02:01Z,
411frozenfiles/396sources/14libs, no mismatches. Native426351/main426324/perf426348/
sampler426353 gone, sampler supervisor426325/exec20072 reaped0, root:disk0660.
DecodeCPU+wait PASS14:03:17Z, exec81439 reaped0. CPU101,103all-thread samples;
Stock39,522, ordered paths58.137% ofStockCPU, routing18.853%; scanI/O76.072%of
Stock summed caller waits in middle12.012s. No lost events;16 unmatched boundary
switch-ins. No acceptance TPS from the continued instrumented DB. Exact counters
and10k sampled relations pass before/after/reopen; fullHistoryonlysmallfixtures.
Original125817 output unchanged; latest valid DB results now c8mzd8q0/diagnostic.jsonl,
bound by125817/database-continuation.json. Sourcefreeze released afterintegrity.
Fullpacket archived rootEBS and byte-verified14:06:52Z,282,064,100B,
SHA5484a0a3eb37bf3465e528c9b5fdcd279a9bec90be452382e1071e75170f10b2,
completed-stock-model-profile-c8mzd8q0.tar.zst; all raw capture preserved.
Report bench/workloads/results/20261008-stock-model-profile.md.

Selected implementation: submit existing first scan read wave on caller's ring,
then construct independent memtable ordered cursors/index/tail while requests
are outstanding, drain tagged completions and release FD pins before decode or
CPU exception rethrow. No new queue/worker/capacity or configuration; deferred/
refill waves unchanged. Read service counters include issue-to-observed-completion
span with overlapped CPU. Decision docs/production/stock-model-cost-decision.md.
Batch shared-page decode remains secondary, not selected by current attribution.
Rejected bounded-I/O051226/partial-tail105220 and invalid115958 remain excluded.

Core qualification izx2u4t3 RUNNING/global lock, exec24759, --clean-first.21selected
checks include actual-submission/pending-pipe overlap, over-depth/exact-once/drain/
fallback/empty reads, CPU exception deferred until real wave completion, EINTR,
fullscan/snapshot/history/merge/range/family/private transaction models and four
finite async-pwrite failures. Native source frozen during gates. Next finish/reap
core and source proof, execute prepared unchanged-configuration workload gate;
only afterPASS scoped-retire archived095103SST payload with inactive/catalog guards,
retain best125817+c8mzd8q0 DB and original root. Then freeze/archive/launch fresh
Axiom-only1B/600s recorded warmup+1800s mixed candidate versus125817 and existing
matched Rocks082954. Include all-five means/tails/slow windows, CPU/RSS/I/O/routing
and full cleanup/reopen. No fresh Rocks, configuration changes, commit or stop request.
BroaderM3-M8/comprehensive evaluation and parent model investigation unfinished.

UPDATE 2026-10-08T13:57:29.264776+00:00: routing125817 COMPLETE/PASS; parent model/latency investigation ACTIVE.
Clean representative999,561,142keys,16mixed callers,600s recorded warmup+1800s
measurement passed exact updated/reopened checks and10k sampled relations.
Measured22,230.571482/s (+4.751% vs validated Axiom095103,+13.785% vs matched
batched Rocks082954); all40min22,087.125237/s (+3.369%,+10.844%). CPU/commit
.386737ms (-6.594% vs095103), RSS3.544476GiB. All five means improve versus
PRIOR AXIOM; only four beat ROCKS. StockLevel5.787856ms vs Rocks4.085121ms
(41.681% slower) remains unresolved. Three p99.9 values and minimum windows
worsen versus prior Axiom. Close.744149/reopen44.528025/finalClose.559607s;
including all mixed+both closes+reopen21,673.242/s vs prior20,977.039/s.
No configuration changes, no fresh Rocks, no commit; broader M3-M8/evaluation
unfinished. Accepted routing fix alone does not finish the parent task.

Completion integrity and clean-build binding PASS13:45:39Z,475frozen files/
396sources/14libraries; native412139/main412097/sampler412141 gone, observers
6065/24174 and pool observer67044 reaped0; unitinactive/MainPID0/exit0,
root:disk0660. Invalid115958 remains excluded. Completed125817 packet and
post-analysis separately archived and root EBS byte-verified13:55:48Z:
completed-route-select-clean-125817.tar.zst53,491,857B,
SHA1b95b66140092508ac3267eb179a29651430e6de1220e2db9e6a874fc2c761c9,
receipt /home/ubuntu/axiom-evidence/20261008-model-costs/completed-route-select-clean-125817-receipt.json.
Raw root, best095103DB and125817DB retained; rawfree506,860,666,880B at final pool
capture. Profiles/initial proofs immutable; acceptance-scope-clarification.json
states the exact Axiom-versus-Rocks mean comparison and active parent objective.
Reports: bench/workloads/results/20261008-route-select-clean.md and
20261008-transaction-model-analysis.md.

Next executable action RUNNING: qualified120s all-five CPU/wait diagnostic on
completed125817DB, packet /mnt/nvme1/axiom-stock-model-profile.20261008.c8mzd8q0;
unit axiom-ycsb-eval-relational-stock-profile-135643.service, sampler supervisor
exec20072. Native source/config frozen; build SHA651677aa3874cca1f98138a1d4516ad60f90e1d09b27608e1daca7b40636c2b2
matches clean qualified diagnostic. Question: StockLevel200-key batch route/
decode/copy versus ordered scan setup/refills and I/O dependencies. Branches in
packet decision.md; reuse capture protocol, no representative claim from continued
DB. After exact continued/reopened validation, reap sampler, verify integrity,
attribute operation-by-category, then implement supported common-cost removal.
Do not revive rejected bounded-I/O051226/partial-tail105220 or invalid115958.
No stop request. Current tracked identity:
state=RUNNING
unit=axiom-ycsb-eval-relational-stock-profile-135643.service
service_scope=user
started_utc=2026-10-08T13:56:54Z
service_pid=426324
result_dir=/mnt/nvme1/axiom-stock-model-profile.20261008.c8mzd8q0

UPDATE 2026-10-08T13:29:34Z: clean routing125817 RUNNING/measurement.
Same main412097/native412139(startticks187472512)/sampler412141;
supervisor6065/watch24174 active. No stop request or native source/config change.
At measured947.43s:21,284,606commits/22,465.72 persecond; allmixed34,278,683/
1547.43s/22,152.07 persecond. Provisional only. Multiple background-I/O slowdowns
and recovery windows retained. Complete warmup stage12,994,077commits; source/
clean-binary provenance and qualified root archive bound; live mirror active.
Next finish remaining853s measurement and exact updated/Close/reopen/reopened
checks, reap6065/24174, complete frozen source/library/raw-permission/clean-build
proof then comparison against095103/073630 and matched Rocks082954. No new Rocks;
invalid115958 explicitly excluded. Assess allfive means/tails, resources/cleanup
and remaining shared costs. Parent transactional model/latency request active.

UPDATE 2026-10-08T13:14:06Z: corrected routing125817 RUNNING/measurement.
Same main412097/native412139(startticks187472512)/sampler412141;
supervisor6065/watch24174 active, no stop request or native source/config changes.
Fresh999,561,142 load PASS300.663979s/3,324,512.457inserts/s. Warmup stage snapshot
12,994,077commits/about21,657/s; final phase event follows full mixed completion.
At measured20.17s:464,682commits/about23,041.68/s; allmixed13,458,759/
620.17s/about21,701.83/s. Provisional only. Recorded warmup includes substantial
background-I/O slowdown and recovery; no acceptance from early windows.
Clean-build object/test-symbol/binary evidence and prelaunch root archive remain
bound; full mixed resource coverage and root live append mirror active.
Next monitor1800s measurement and exact updated/Close/reopen/reopened checks;
reap6065/24174, run prepared clean completion proof then comparisons vs095103/
073630/matched Rocks082954. No fresh Rocks, no use of invalid115958 as baseline.
Assess allfive means/tails, CPU/commit, RSS, I/O, BPE, cleanup and common model costs.
Parent model/latency request active; negative closes only its candidate.

UPDATE 2026-10-08T12:59:03Z: corrected routing candidate125817 RUNNING/load.
Packet /mnt/nvme1/axiom-relational-route-select-clean.20261008.125817;
unit axiom-ycsb-eval-relational-route-select-clean-125817.service, main412097,
started12:58:37Z; native412139/startticks187472512, sampler412141;
supervisor exec6065 and progress watch24174 active. No stop request.
Core pxahqmed and workload elcp7c9u PASS after --clean-first; explicit fresh
memtable/restored-test compilation, rejected-symbol absence and workload binary
SHA proofs PASS. Source integrity337/396 files PASS; both canonical profile hashes
unchanged. Copied native SHA dc236491bf7d590051cfd49f4edebb37dfa11c71dc80e2ac4abd4db4d5de53d1
matches clean-build provenance. All32 focused checks +4 finite failures and both
small models/history/reopen/production preflights/runner/stop/diagnostic PASS.

Qualified corrected packet/gates/guarded retirement archived and root EBS byte-
verified12:58:29Z, qualified-route-select-clean.tar.zst63,838,635B,
SHA25f4b83b39b90e692ba86b97817a0bda9ce5547588c467a059e5c68acae40633.
Live mirror uses live-axiom-relational-route-select-clean.20261008.125817.
First compact observer read raced telemetry creation; retry succeeded12:59:03Z.
Samplers started during load; full mixed coverage required. No native retry.
Source/config frozen through full lifecycle/completion integrity.

Next load999,561,142 +600s recorded warmup +1800s measured +exact updated/reopened
checks; reap6065/24174, verify packet/source/libraries/raw permissions and clean
provenance, compare095103/073630 and matched Rocks082954. No fresh Rocks.
Invalid115958 remains invalid, never a baseline or accepted gain. Parent model/
latency request active; finish representative assessment and common-cost analysis.

UPDATE 2026-10-08T12:55:46Z: clean requalification advancing after invalid115958.
Core pxahqmed PASS32/32 +4 finite failures; exec67816 reaped0, source integrity337
PASS12:55:16Z, fresh memtable/restored-test compilation and rejected-symbol absence
PASS. Clean workload elcp7c9u RUNNING/global lock, exec70783; same build/settings,
--clean-first, native binary hashes bound to clean proof before preparation.
Scoped invalid115958 SST retirement f_ggaq8n PASS12:55:30Z:3763files/
232,884,535,296B, all other catalog nodes/extents identical; rawfree762,433,241,088B,
permissions unchanged, validated095103 and original root preserved.
Invalid115958 full packet/correction/old qualification archived and root EBS
byte-verified12:55:42Z, completed-route-select-115958.tar.zst54,672,673B,
SHAe961bec9c83b62ee137c922de514fe6bed3a33bb2b349574fe0c1cfc651b6d6c.
Next finish/reap workload models/preflights and source proof, freeze corrected
packet with clean-object/binary evidence, archive and launch Axiom-only1B/600+1800s.
Reuse matched Rocks082954. Source/config unchanged; invalid result not acceptance.
Parent model/latency request active; continue through representative validation.

UPDATE 2026-10-08T12:50:33Z: routing115958 native COMPLETE, build provenance INVALIDATED.
Native correctness/updated/reopened PASS; main372560/native372594/sampler372604
and observers4823/94819 gone/reaped0. Completion integrity PASS12:47:24Z verifies
473 frozen files,396 source files,14 libraries and raw permissions, but source
hash equality alone did not prove object freshness. Old timestamps preserved by
rollback left memtable.cpp objects from10:45/10:50;12:48 inspection found no
memtable recompilation in either gate log and PartialOrderReuse still in the core
binary despite its removal from source. Exact proof in115958/build-provenance-invalidation.json;
original receipts and native outputs retained. Do NOT accept the observed22,277.173/s
or attribute the observed CPU reduction to routing-only intended source.

Corrective action RUNNING under global lock: clean core gate pxahqmed, exec67816,
started12:50:32Z. Same source/config; --clean-first plus explicit fresh memtable
object, restored-test compilation and rejected-test-symbol absence proofs.
Next clean workload gate, all32 core + finite failures + small models/preflights,
scoped-retire invalid115958 SSTs after guarded inactive proof, archive all invalid
run/evidence, prepare/freeze/launch corrected Axiom-only1B/600+1800s. Preserve
validated095103 DB and original raw root. Reuse matched Rocks082954, no new control.
Parent model/latency request active; a misbuilt candidate does not finish it.

UPDATE 2026-10-08T12:36:34Z: routing115958 still RUNNING/measurement.
Identities unchanged: unit axiom-ycsb-eval-relational-route-select-115958.service,
main372560/native372594(startticks187122210)/sampler372604; supervisor exec4823
and watch94819 active. No stop request, source/config changes or extra native job.
At measured1271.54s:28,395,337commits/22,331.48 persecond; allmixed41,997,510/
1871.54s/22,440.10 persecond. Provisional, not acceptance. Multiple background-I/O
slowdowns and recoveries retained. Fresh999,561,142 load300.289490s; warmup stage
13,602,173commits. Full root live mirror/resource coverage active.
Next finish remaining528s measurement, exact updated/Close/reopen/reopened checks;
reap4823/94819, run frozen-source/library/permission completion proof and prepared
full comparison vs095103/073630/matched Rocks082954. Include allfive means/tails,
CPU/commit, RSS, I/O, routing BPE and cleanup. No new Rocks. Parent model/latency
work remains active; do not end at a benchmark or negative candidate alone.

UPDATE 2026-10-08T12:15:46Z: routing candidate115958 RUNNING/measurement.
Same unit/main372560/native372594(startticks187122210)/sampler372604,
supervisor4823/watch94819 active; no stop request or native source/config edits.
Fresh999,561,142 load PASS300.289490s/3,328,658.428inserts/s. Warmup stage
snapshot13,602,173commits/about22,670/s; final phase event follows mixed completion.
At measured23.18s:480,565commits/about20,730.6/s. Provisional only; early mixed
slowdown/recovery retained. Root live append mirror and full resource sampling
active; qualified source/evidence archive byte-verified before launch.
Next finish all1800s measurement, exact updated/reopened validation, reap observers
and completion integrity, compare full TPS/allfive means/tails/CPU/RSS/I/O/BPE/
cleanup against095103/073630 and completed matched Rocks082954. No fresh control.
Parent model/latency work active; a negative closes only this candidate.

UPDATE 2026-10-08T12:00:23Z: routing candidate 115958 RUNNING/load.
Packet /mnt/nvme1/axiom-relational-route-select.20261008.115958;
unit axiom-ycsb-eval-relational-route-select-115958.service, main372560,
started12:00:15Z; native372594/startticks187122210, sampler372604;
supervisor exec4823 and progress watch94819 active. No stop request.
Source/config frozen through full native lifecycle and completion integrity.
Core w4m39cff PASS32 checks +4 finite async-pwrite failures, sources337 PASS;
workload tvv4zik8 PASS both small models/history/reopen, validator/runner/stop/
diagnostic and unchanged production preflights; sources396 PASS11:59:36Z,
exec11658 reaped0. Both canonical profile hashes unchanged.

Scoped superseded105220 SST retirement ga1i2c8d PASS11:59:49Z:3681files/
228,147,068,928B, all other catalog nodes/extents identical, raw permissions
unchanged. Original raw pool root and best validated095103 DB preserved.
Qualified new packet/gates/retirement byte-verified on root EBS12:00:03Z,
qualified-route-select.tar.zst63,197,527B,
SHAcff616bc9ae0e2f57f1e7659cfe10a2c405203b968dab850f53598651e52d56c.
Live append mirror /home/ubuntu/axiom-evidence/20261008-model-costs/live-candidate-route-select.

Next monitor load999,561,142 +600s recorded warmup +1800s measurement and exact
updated/reopened checks; reap observers, verify frozen packet/source/libraries,
then full throughput/tails/CPU/RSS/I/O/routing/cleanup comparison vs095103/073630
and matched batched Rocks082954. No new Rocks arm. A correctness pass alone is
not acceptance. Parent transactional model/latency work and M3-M8 remain active;
a negative result closes only this candidate. Earlier records are historical.

UPDATE 2026-10-08T11:58:25Z: routing runend selection implemented; qualification active.
The rejected partial-tail experiment is restored in four reviewed files exactly
to the validated 095103 source; earlier authoritative-memory and geometric-run
improvements remain. No configuration change or commit.

Diagnostic w5ymg2c4 is COMPLETE/PASS. Main349778/perf349801/native349804/
sampler350149/supervisor350148 gone; supervisor exec3448 reaped0. Completion
integrity PASS11:45:57Z, decode exec93629 reaped0/PASS11:47:08Z. The 120.124s
capture has103,823 all-thread CPU samples: routing lookup20,747 self (19.98%),
ordered-view construction7,533 (7.26%). Middle12.012s:95.372 summed caller off-CPU
seconds,98.10% at read I/O. Ownership1.26%, atomic publication0.18%. No lost events;
6 boundary switch-ins and27 out-of-order CPU decode events retained. Resource
sampler coverage is partial; no acceptance rate from this diagnostic. Exact
continued/updated/reopened counters and10k sampled relations PASS. Full History
scans apply only to the small correctness fixture; do not claim them here.
Latest105220 database-continuation.json binds this diagnostic's results SHA.
Complete diagnostic evidence byte-verified on root EBS11:52:26Z:
completed-tail-model-profile-w5ymg2c4.tar.zst247,761,799B,
SHA0698d8e4a100d40802ce84ec7a53645958fd18beb66ba8abae444d8215be015c.

Routing lookup formerly counted runends by word then recounted the entire prefix
entry by entry. The new bounded helper selects the requested end in that word.
Existing periodic masks, packed format, pins/locks/RCU, visibility, candidate order
and resource settings remain unchanged. Core w4m39cff PASS32 selected checks +4
finite async-pwrite failures; source integrity337 files PASS11:58:25Z; exec91024
reaped0. Workload tvv4zik8 is RUNNING under the global lock, exec11658/pid370579:
both small engine models/history/reopen and unchanged production preflights.
Next reap and verify this gate, scoped-retire only superseded105220 SST payloads
using latest diagnostic guards, then freeze/archive/launch Axiom-only1B/600+1800s.
Preserve best validated095103 DB and original raw pool root. Reuse matched Rocks
082954; no new Rocks arm. Parent transactional model/latency request remains
active; reject unsupported local wins and continue from end-to-end evidence.

UPDATE 2026-10-08T11:43:41.134098+00:00: partial-tail105220 COMPLETE/correctnessPASS,
performanceREJECTED. Native/main/sampler gone, observers87849/70007 reaped0,
unitinactive/MainPID0/exit0; completionintegrityPASS11:40:21Z470frozenfiles/
396sources/14libs/rawroot:disk0660. Corrected rootarchive pointer in separate
completion-integrity-amendment.json, originalreceipt retained. Nativeoutputunchanged.
Measured19,188.120789/s(-9.585% vs095103), all40minutes19,936.817400/s(-6.694%),
CPU.439307ms/commit(+6.103%), allfive measuredmeansworse. RSS3.601814GiB,
read/write37,218.015/11,515.248Bpercommit(+1.441%/+2.938%). Close.690867s,
reopen45.575223s/final.755941s; exact updated/reopenedchecksPASS;zero1sintervals0.
Recordedindexbuilddeltas42,211,625vs2,315,910;tailvisits42,210,610,811vs108,997,598,756,
scancalls13,415,104vs14,378,590. Build deltasoverlapacrossconcurrentcalls and are
notunique counts. Do not claim smallerfiltering meansend-to-endimprovement.
Fullnegative report bench/workloads/results/20261008-partial-tail-candidate.md.
Completepacket archivedroot completed-partial-tail-105220.tar.zst39,953,786B,
SHA23572364358b75198aeabf7deccbbdc8154e59df8304f789b7b81574fd1e3b0a,
losslessbytecomparisonPASS11:41:41Z. Bestvalidatedcombinedreadmodel095103 retained.

Next evidence-backedaction EXECUTING:120s allfive mixedCPU/middle10%waitcapture
oncompleted105220DB, packetaxiom-partial-tail-model-profile.20261008.w5ymg2c4,
unitaxiom-ycsb-eval-relational-tail-profile-114038.service/main349778,
started11:40:38Z;perf349801/native349804(startticks187004064), sampler350149,
samplersupervisor350148/exec3448. Nativemodelcontinuationpreviouslyqualifiedin
workloadejryb1nu, perfprocedurein prior4skisbbh. InitialbeforevalidationPASS.
Samplerstarted11:41:39Z aftercapturebegan; fullCPU/waitperf authoritative,
resourcecoveragepartial; no acceptance rate fromprofile. Completedarchive0.6s
happenedearlycapture; middlewaitwindowlater. Sourcestillfrozen, no stoprequest.
Question: partialrun construction/allocations versus remaining sharedcursor/
routing/readIO costs. SelectreplacementfromcapturedCPU/waits ratherthan tune
resources. Fullupdated/history/reopenedchecks, observers,integrity/continuation
marker next, then decodeexistingqualifiedprocedure and implement. No newRocks.
Parentmodel/latency requestactive; negative closesonlythiscandidate.

UPDATE 2026-10-08T11:09:16.853008+00:00: partial-tail105220 RUNNING/measurement.
Exactmain336504/native336543(startticks186716413)/sampler336816 unchanged,
supervisor87849/watch70007 active; no stoprequest/native source/config edits.
Fresh999,561,142 loadPASS 362.601951s/2756634.760298inserts/s,
initialvalidationPASS. Warmup stage snapshot 13309759commits/about22182.932/s;
finalphase event emitted after fullmixed completion. PROVISIONAL candidate,
no acceptance or isolatedcontribution claim. Early slow read/write window and
recovery retained; recentStock~5.6ms. Full1800s measurement+updated/reopen checks
next, reapobservers and prepared integrity/extractor vs095103/073630/Rocks082954.
Live rootmirror active; frozen qualification/evidence rootarchives byteverified.
Native source freeze untilcompletion/integrity; parentmodel/latency taskactive.

UPDATE 2026-10-08T10:53:23.151452+00:00: partial-tail105220 RUNNING/load,
/mnt/nvme1/axiom-relational-partial-tails.20261008.105220;
unitaxiom-ycsb-eval-relational-partial-tails-105220.service/main336504,
started10:52:37Z; native336543/startticks186716413/sampler336816.
Supervisor87849 andwatch70007 execsessions active; first observer invocations
preceded comparison.json creation and exited immediately, then wrappers waited
for creation and successful samplers started during load. Full mixed CPU/I/O
coverage required for acceptance; no native retry or config change.
No stoprequest; source frozen through fullnative lifecycle/completion integrity.
Qualified packet/core/workload/failedcompile/retirement archived root EBS,
qualified-partial-tail-105220.tar.zst63,121,042B,
SHA3bed70e33235a9c79aad4f9c1ebea2f2aa4a70f4f3ef0bb9ab073204214df2a2,
losslessbytecomparisonPASS10:52:29Z. Live logs/resources mirrored root EBS.
Superseded073630SST payload retired10:52:16Z,4214files/264,012,562,432B;
retirementnxbx2ot1 PASS allothercatalog nodes/extentsidentical, rawpermissions
unchanged, originalrootandnewest095103DB preserved. Rawfree788,378,157,056B.
Next monitor40-50s load+600s recordedwarmup+1800s measured+exact checks/reopen;
reap observers/integrity, fullmetricsvs095103/073630/matchedRocks082954. No fresh
Rocks. Parentmodel/latency workactive; continuefromevidence onrejection.

UPDATE 2026-10-08T10:52:18.340272+00:00: partial-tail corettq_huyd PASS16/16+4finite async-pwrite failures,
source integrity337files PASS; workloadejryb1nu PASS both small models/history/
reopen, runner/stop/validator/diagnostic and unchanged production profile preflights.
No representative Rocks rerun. Completed095103 evidence archived root EBS,
completed-model-read-095103.tar.zst52,996,026B,
SHA848e12e4821dcf542d8cb99a3f58ff8ede4371bf46132de11a02e393b23aa851,
lossless tar byte comparisonPASS10:51:59Z. Latest partial qualification sources
frozen; next scoped073630SST retirement binds original run AND4skisbbh latest
continuation receipt/counters, inactive units/main/native/perf/sampler guards.
Then prepare/freeze/archive and launch fresh partial-tail Axiom-only1B/600+1800s.
Parent unchanged; compare completed095103/073630 and matched Rocks082954.

UPDATE 2026-10-08T10:49:11.463635+00:00: read-model095103 COMPLETE/PASS10:40:24Z; all exact updated/reopened checks PASS.
Main308376/native308411(startticks186362000)/sampler308591 gone, unit inactive,
ExecMainStatus0; observers62633/81342 reaped0. Completion integrity PASS10:41:44Z
before subsequent source edits:471 frozen files/396sources/14libs, rawroot:disk0660.
Measured21,222.243862/s (+1.273% vs073630,+8.624% vsbatched Rocks082954);
all40minutes21,367.164349/s (+4.670%,+7.230%). CPU/commit.414040ms (-6.432%),
RSS3.594341GiB, read/write36,689.427/11,186.501B percommit. Close.565239s,
reopen43.348539s/finalclose.720825s. Every measured class mean improved slightly;
Stock6.086643ms remains slower than Rocks4.085121ms. Some tails/maxima worsened;
no claim all latency solved or isolated contribution from the two combined fixes.
Full report bench/workloads/results/20261008-transaction-model-reads.md.

Residual109B unindexed tail visits/14.379Mscan calls (~7,580.5 percall) plus prior
profile select next shared engine change: retain sorted partial runs in bounded
OrderIndex instead of rounding coverage down to512-record blocks. Existing
minimum8-record build increment and all configurations unchanged; geometric
full runs reused, immutable prior views and refusal/fallback accounting retained.
Core8ri220ey failed compile from new test's wrong ScanStats member name, retained;
fixture corrected only. Corettq_huyd now running under global lock. Next finish
16checks+finitefailure gate, workload models/preflights, scoped obsolete073630
SST retirement with latest diagnostic4skisbbh guards, then fresh Axiom-only1B/
600+1800s candidate. Reuse completed batched Rocks082954, no freshcontrol.
Preserve newest095103DB and original rawroot. More partial rebuilds are a tradeoff
requiring representative proof, not accepted from the counter or unit tests.
Parent M3-M8/model latency objective remains active; continue evidence-backed work.

UPDATE 2026-10-08T10:26:21.979812+00:00: model-read095103 still RUNNING/measurement; exactunitmain308376/native308411
(startticks186362000)/sampler308591 unchanged, supervisor62633/watch81342 active;
no stoprequest, no native source/config/build changes. Fresh999,561,142 load
PASS338.797704s/2,950,318.523inserts/s and initial state validationPASS.
Recorded warmup13,081,162commits (about21.8k/s) includes observed maintenance dip.
At measured990.43s:21,121,573commits/about21,325.60/s, allmixed34,202,735/
1590.43s/about21,505.30/s. PROVISIONAL, no acceptance/contribution claim.
Several slowdown/recovery windows retained; StockLevel recent mean~6.37ms,
others .628NO/.229Pay/1.540OS/1.672Delivery. These are recent windows, not final
class statistics. Live results/telemetry mirrored to root EBS; original qualified
packet/profile/comparison already archived and byte-verified there.
Next monitor40-50s through full1800s measurement, exact updated-state checks,
Close/reopen/reopened checks; reap observers then run prepared completion-integrity
check and existing extractor against073630 and batched Rocks082954. Report all
classes/tails/warmup/CPU/RSS/I/O/BPE/cleanup; reject any unsupported win. Do not
finish at the benchmark or an inconclusive candidate; parent model/latency task
unfinished until the requested verified outcome, explicit pause or concrete blocker.

UPDATE 2026-10-08T09:54:17.449929+00:00: combined model-read candidate RUNNING:
/mnt/nvme1/axiom-relational-model-reads.20261008.095103;
unitaxiom-ycsb-eval-relational-model-reads-095103.service, main308376,
started09:53:33Z, modeaxiom-only. Resource supervisor62633 and watch81342 exec
sessions active; exact sampler/native identities in telemetry/identities.json.
No stoprequest. Native source frozen through lifecycle/integrity.
Corem9ek6w20 PASS16/16+4 finite async-pwrite failures; deterministic blocked-routing
and historical disk-base merge checks PASS. Incremental index5632records published
9216newentries within geometric bound; sorted/retained/historical/budget checksPASS.
Workloadc1o87meo both small models/history/reopen/productionpreflight and runner/
stop/validator/diagnostic PASS. Production and mixed profiles unchanged SHA
bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234 /
c4fd568a56496a37f2f9875576e170c0f1209f61da92d59e645b14e41b0a69c0.
Fresh999,561,142initialkeys,16callers,600s recordedwarmup+1800s measurement,
allfive types. BOTH changes are tested together; no isolated performance
contribution claim. Existing batched Rocks082954 reused; no new control.
Compare full throughput/warmup/alltypes/tails/CPU/RSS/I/O/close/reopen against
073630 and matched Rocks. Do not accept from correctness gates alone.

Root EBS evidence preserved and losslessly byte-compared09:53:04Z:
/home/ubuntu/axiom-evidence/20261008-model-costs/comparison-profile-qualified-candidate-v2.tar.zst,
403,871,854B,SHAa54e9046a8ed667065deb6aca5f9d3c9f1e835311b8e571f52947e657564549c.
Includes v1/v2 Axiom, matched Rocks, complete CPU/wait perf and analysis, new
qualifications and frozen candidate. Excludes only disposable4GiB Rocks fio
calibration payload; all its logs/config retained. Original attempt hit the
reserved-space cap due that payload; failed receipt/log retained and only the
incomplete derivative archive removed. No original evidence removed.
Rootfree3,313,459,200B; rawadmission767,114,084,352B. Parent M3-M8 and latency/model
objective unfinished; monitor40-50s through full lifecycle and continue from
evidence on any negative result. Earlier entries historical.

UPDATE 2026-10-08T09:47:28.023901+00:00: memory-only shortcut coreqm10t33c and workloadyi_pszcr PASS; both
small models/history/reopen/preflights and15semantic checks plus4 finite async
pwrite failures PASS. Firstcoreeuq_i8hu retained FAIL: new test incorrectly
assumed range-delete would leave preceding points memory-only; range batches
explicitly request immediate flush. Corrected test setup; engine unchanged.

Measured second shared cost implemented before the representative run:
bounded active Memtable::OrderIndex retains existing geometric runs instead of
reconsolidating its entire prefix every512-record extension. All existing
block/fanout/consolidation constants unchanged; final/legacy consolidation
retained. Reader-built immutable states, try-lock fallback, exact index/scratch/
retained-view accounting and record publication are unchanged. Snapshot reads
and scans already support this representation for larger views. Repeated
consolidation copies O(N^2/block) within the small-view range; geometric reuse
reduces this work but may increase cursor fanout. This tradeoff must pass full
representative measurements, not just the CPU hypothesis.
New deterministic reuse test counts newly published array entries over growth,
validates sorted/retained views and historical points, and checks resident budget.
Combinedcorem9ek6w20 running under global lock; next workload gate then one
Axiom-only1B/600+1800s candidate with BOTH shared engine changes vs073630 and
completed matched Rocks082954. No new Rocks representative control. Source
changes are not accepted on a profile or correctness result alone.

Completed superseded v1062539 SST payload retired09:44:26Z, receipt
/mnt/nvme1/axiom-pool-retirement.20261008.09o5fn1v:3799files,
235,486,052,352B reclaimed. All other catalog nodes/extents identical, rawroot
and permissions unchanged; free767,114,084,352B exceeds649,422,319,505B admission.
All source/evidence retained; v1marked non-reopenable; latest073630+diagnostic
DB retained. Full diagnostic analysis REPORT/analysis-manifest and repo profile
report saved. Parent M3-M8/model latency objective unfinished. Earlier entries historical.

UPDATE 2026-10-08T09:40:55.914291+00:00: diagnostic4skisbbh COMPLETE/PASS; all native/main/perf/sampler PIDs gone,
unitinactive/MainPID0/exit0; integrity408files/source/libs/PERF PASS09:33:20Z,
decodePASS09:34:40Z. Original073630 output unchanged; live DB continued and
latest valid counters now bind4skisbbh/diagnostic.jsonl. Profile not acceptance.
111,895 CPU samples: routing scan-level self20,335 (~18.2%); caller ordered
memtable construction23,056 (~20.6%); StockLevel48,057 (~42.9%) despite4% mix.
Middle12.013s:90.118 summed caller offCPU seconds,98.3% readI/O; exactkey
ownership1.17%, atomic publication.16%; no lost events. Full artifacts retained.
This does not prove removable time or elapsed critical-path contribution.

First evidence-backed candidate IMPLEMENTED: MultiGet now applies scalar's
pinned-memory/monotonic published-disk bound per key, compacting only unresolved
keys into existing bounded routing requests. No configuration, capacity,
allocator, ownership lifetime or publication changes. Memory deletes/ranges and
merge fallback preserved. Deterministic blocked-routing regression plus mixed
mapping/snapshot/flush and disk-base merge tests added; core gate next, then
workload/model gates and Axiom-only representative1B600+1800s against existing
completed v2 Axiom/Rocks082954. No fresh Rocks. Ordered memtable index repeated
consolidation remains a separately measured next candidate. Parent M3-M8/model
latency task unfinished; do not end at a profile or gate.

UPDATE 2026-10-08T09:29:17.703702+00:00: matched batched comparison082954 COMPLETE/PASS09:22:38Z.
Rocks native269261/main269037/sampler gone; unitinactive/dead/MainPID0,
supervisor4145/watch13428 reaped0.440frozenfiles/396sources/14libs and retained
Axiom073630 output/receipt hashes verified PASS09:22:48Z. Both calibrations PASS.
Measured Axiom20,955.395464/Rocks19,537.402849 commits/s(+7.258%); all40minutes
20,413.752824/19,926.385010(+2.446%). Warmup Axiom18,788.569003/Rocks21,093.282856.
Means/p99 favor Axiom for NewOrder/Payment/OrderStatus/Delivery; StockLevel
6.144693/18.350079ms versus Rocks4.085121/11.010047ms. Mixed CPU9.033135/4.411356cores,
RSSpeak3.556755/6.741776GiB; readB/commit37,481.817/34,274.375 andwrite11,587.659/16,947.536.
Rocksclose.243663/reopen.618203/finalclose.176680s; updated/reopened exactchecksPASS.
No statistical or general resource-efficiency claim. Historical sequential control
is separate. Paired source/resources/timeline artifacts are in082954.

Completed Rocks disposable DB retired under exact inactive/idle/global-lock guards
09:25:51Z:184,450,060,288allocatedbytes reclaimed, all results/frozen sources and
metadata retained; rootspecific rocksdb-retirement.json marks it non-reopenable.
NVMe1free536,565,985,280B restores unchanged400GiB gate. Raw untouched/root:disk660.

Current follow-up Axiom-only diagnostic RUNNING:
/mnt/nvme1/axiom-v2-model-profile.20261008.4skisbbh;
unitaxiom-ycsb-eval-relational-model-092758.service,main273621,
started09:27:58Z,perf273645/native273648/startticks186208074.
Sampler273685/supervisor24664 began09:28:31.85Z; startup coverage gap recorded.
Qualified v2 source/config unchanged;120s mixed continuation,16callers,allfive
classes on retained073630~1B population, exact before/after/reopen and History
checks. Source frozen/no other native/storage/build jobs. No stoprequest.
Gate m3lnjicp native continuation/FIFO capture passed; original decoder refusal
(ownership and event-name spelling) preserved in FAIL status. Decode-only resume
PASS uses same capture, --force, actual cpu-clock/freq=99/ name;7CPUevents/3100sched
and usable caller/batch stacks/no losses. No native retry/settings change.

Next monitor through diagnostic lifecycle; decode complete CPU and middle10% wait
window with allfive attribution/background owners. Then implement the measured
shared dependency/repeated-work fix and qualify/representatively measure it against
v2 and earlier Axiom baselines, reusing082954. Also finalize v2 and matched reports.
Native continuation changes073630 DB history; subsequent diagnostics must bind to
4skisbbh/diagnostic.jsonl completion, not original benchmark counters.
Parent M3-M8 plus requested model/latency investigation unfinished. No additional
Rocks control authorized/planned. Uncommitted changes/46a67e5 intact.
Earlier entries historical.

UPDATE 2026-10-08T08:55:45.423038+00:00: user explicitly requested AFTER this matched comparison to
analyze remaining Axiom transaction-model inefficiencies relative to its KV
advantage. Finish current Rocks082954 lifecycle/post-calibration first, report
matched whole-system/class/resource facts, then quantify common costs across
snapshot/version lookup, iterator setup/scans, exact-key validation, commit
publication and compaction overlap. Use existing evidence, targeted CPU/wait/I/O
measurement and the smallest useful diagnostic; implement evidence-backed fixes
within standing scope. Preserve configuration and avoid hardcoded capacities or
selective class prioritization/audit loops. No additional Rocks run authorized.
Current native269261/main269037/unit082954/supervisor4145/watch13428 continues;
no stoprequest, no source changes. Parent M3-M8 plus latency/model investigation
remains unfinished; completing this comparison does not finish the new follow-up.

UPDATE 2026-10-08T08:32:33.648513+00:00: fresh batched Rocks replacement082954 RUNNING/native load.
Packet /mnt/nvme1/axiom-relational-batched-rocks.20261008.082954;
unit axiom-ycsb-eval-relational-batched-rocks-082954.service, main269037,
started08:30:12Z; native269261/startticks185870781 began08:31:46Z.
Supervisor4145/watch13428 active; telemetry/identities.json binds sampler.
Pre-calibration PASS08:31:46Z with existing guard/settings. Effective native Rocks
config exactly equals frozen preflight and Axiom073630's qualified Rocks config;
identical binary and v2 point/update batch procedure.16 mixed callers,999,561,142
initial entries,600s recorded warmup+1800s measurement. Only fresh Rocks executes;
Axiom073630 reused byte-for-byte. Both resource profiles unchanged.

Prior082604 failed pre-calibration08:27:53Z before any Rocks DB/native workload:
combined W2786.6MB/s exceeded solo Wmax2684.4MB/s. Preserve failure/trace and
replacement-decision.json; no native retry or same-packet restart. Post-hoc Axiom
log reads overlapped that calibration; causation unproven, file-heavy analysis
paused through replacement calibration and native control. Prior unitdead/MainPID0,
supervisor56706/watch62794 reaped0; no stop/kill/config/threshold changes.

Axiom073630 analysis: RSS3.556755GiB/CPU9.033135cores, mixedR/W
1,836,349,083,648/567,714,914,304B; percommit37,481.817/11,587.659B,
+4.557%/+5.360% versus062539. Overall40min throughput-0.435% despite measured
+2.531%; no whole-system improvement/resource-efficiency acceptance.
Routing1,382,908,989 physical entries/1,588,002,896B/9.186449BPE excludingfences.
Reopen43.517703s reclaimed446orphans/13,900,615,835B, scratchR/W/peak0.
Min mixed1s7120.79/s/zero0; min measured rolling60s14,729.69/s.
Next monitor through Rocks validation/Close/reopen/post-calibration and then
complete the matched v2 table/report, latency and resource comparisons. Native
source frozen; no further file-heavy analysis during native/calibration. No
stoprequest. Parent M3-M8/latency unfinished, changes uncommitted/46a67e5 intact.
Earlier entries historical.

UPDATE 2026-10-08T08:27:11.436796+00:00: Axiom073630 completed PASS08:24Z; fresh equivalent batched Rocks
RUNNING in /mnt/nvme1/axiom-relational-batched-rocks.20261008.082604.
Unit axiom-ycsb-eval-relational-batched-rocks-082604.service, main268722,
started08:26:21Z, supervisor56706/watch62794; current step calibration-before.
Only Rocks executes; completed Axiom output/receipt hashes and full settings/
workload equivalence verified via explicit --reuse-axiom. Same v2 batches,
999,561,142 initial entries,16 mixed callers,600s recorded warmup+1800s measure;
all validated resource settings/profile SHA bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234 unchanged.
User explicitly authorized fresh batched Rocks; prior no-fresh-control rule
superseded for this run. No Axiom rerun, raw allocation or raw permission mutation.

Axiom073630 measured20,955.395464/s(+2.531%vs062539), all40min48,993,065 commits/
20,413.752824/s(-0.435%), warm18,788.569003/s(-9.222%). Measured mean.762506ms/
p996.684671ms/max38.563896ms. NewOrder mean.627148ms improves; Payment.254604,
OrderStatus1.506763,Delivery1.614854,StockLevel6.144693ms regress versus062539.
No net whole-workload throughput gain claim. Updated/reopened exact counters+
10k sampled relations PASS. Close.588329/reopen43.517703/finalClose.566887s.
Frozen467files/396qualifiedsources/14libs integrity PASS08:24:55Z BEFORE runner
edits; native/main/sampler gone, serviceinactive/dead, supervisor59386/watch50016
reaped0. Rawroot:disk660 restored. Final rawO_RDONLY free563,352,698,880B.
Runnergate082529 caught variable shadowing selecting Rocks output for retained
Axiom; fixed before any native launch. Fresh gate082549 runner/stop/validator PASS,
unchanged native qualification inherited fromvsw3lvwx, no native rebuild.

Next monitor40-50s through Rocks calibration/load/mixed/validation/reopen and
post-calibration; meanwhile analyze/freeze Axiom lifecycle/resources. Report matched
v2 whole-system comparison and every class/tail/resource cost, retain older
sequential Rocks separately. No stoprequest. Changes uncommitted/46a67e5 intact;
parent M3-M8/latency unfinished. Earlier entries historical.

UPDATE 2026-10-08T08:01:40.962592+00:00: user explicitly authorized fresh Rocks with the same batching.
This supersedes the earlier no-fresh-Rocks restriction for this comparison.
Current Axiom073630 continues; next reuse its completed validated native result
and run only fresh Rocks with identical v2 query procedure/1B mixed protocol.
Both native adapters already qualified in vsw3lvwx. Preserve every engine/resource
setting; no Axiom rerun or concurrent native work. Prepare explicit retained-Axiom
runner mode outside the frozen source tree, apply/qualify only after current
native/lifecycle/integrity gates finish. Bind completed Axiom output/receipt hashes,
effective settings and workload parameters before control launch; preserve old
sequential reference as historical. Parent M3-M8/latency unfinished. No stoprequest.

UPDATE 2026-10-08T07:37:46.689356+00:00: qualified update-read batching representative RUNNING.
Packet /mnt/nvme1/axiom-relational-update-batches.20261008.073630;
unit axiom-ycsb-eval-relational-update-batches-073630.service,
main254810/native254853/startticks185542692, started07:36:59Z/native07:37:05Z.
Supervisor59386/watch50016 active; sampler255033 began07:37:09.8Z.
Initial5s launch-receipt observer expired; service was already starting, never
retried/stopped. Receipt present before telemetry start; first~5s native coverage
gap retained in launch-observation.json and telemetry identities.
Coreg9or2tjr15/15+4retry and workloadvsw3lvwx both exact models/history/reopen,
updated adapters, repeated private stock updates, production preflights and
runner/stop/validator gates PASS. Frozen command --axiom-only; no Rocks launch.
Fresh999,561,142 initial entries then600s recorded warmup+1800s measurement,
16 mixed callers. Profile SHA bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234.
Direct nvme2 original pool/root preserved; raw admission headroom810,417,127,424B.
No configuration/new capacity change or stoprequest. Changes uncommitted,
46a67e5 intact. Next monitor40-50s through exact state validation/Close/reopen/
finalClose, compare immediate062539 and older013003 including every class, warmup,
I/O/resources/rework. Historical sequential Rocks194650 only; no matched-batch
competitive claim. Negative candidate closes only this hypothesis; parent
M3-M8/latency unfinished. Earlier entries historical.

UPDATE 2026-10-08T07:35:00.325828+00:00: update-read batching implementation qualified at core gate
/mnt/nvme1/axiom-update-batch-core-gate.20261008.g9or2tjr:15/15 plus4finite
async-pwrite retry cases PASS. Cold MultiGetForUpdate shares existing grouped
kernel; optimistic existing/absence validation and pessimistic ownership,
savepoint retention, timeout/no-wait, independent waiter progress, snapshot
retention, deadlock victim release and Close wakeup PASS normal/streaming.
Common Payment/NewOrder procedure uses exact update validation in both adapters;
no production/resource setting or new capacity. Shared model adds native-adapter
read-only existing/absence conflict and repeated private stock updates at items==lines.
Workload gate /mnt/nvme1/axiom-update-batch-workload-gate.20261008.vsw3lvwx
RUNNING, session87615; source frozen. No representative claim or benchmark yet.

Authorized scoped old013003 SST retirement xu837lwk PASS:3868files/
241,999,806,464bytes reclaimed; raw free810,417,127,424B. Every other catalog
node/extent identical, latest062539/originalroot/snapshot/graph preserved.
013003 source/log/results retained; its database can no longer reopen. Raw
root:disk660 restored/unchanged. No stoprequest or process termination.
Next finish both workload model/history/reopen and unchanged-production preflight
checks, prepare frozen Axiom-only 1B candidate against062539, and monitor full
lifecycle/resources. No new representative Rocks control authorized. Historical
Rocks194650 remains sequential context only. Uncommitted changes/46a67e5 intact;
parent M3-M8/latency unfinished. Earlier entries historical.

UPDATE 2026-10-08T07:21:49Z: Axiom-only batching candidate062539 COMPLETE PASS07:13:25Z.
No new RocksDB run. Measurement20,438.079665 commits/s (+4.6436%vs013003),
warmup20,697.425041/s (+15.4369%), all40min49,207,234 commits/20,502.956894/s
(+7.1726%). Overall mean0.781827ms/p996.553599ms/max32.139960ms.
StockLevel mean6.063293ms(-17.70%), OrderStatus1.417751ms(-6.56%); NewOrder
mean+3.90%, Payment+5.70%/p99+7.55%, Delivery+3.55% versus own baseline.
Allfive means/p99 below historical sequential Rocks; StockLevel mean margin only
0.88%, no statistical/matched-batched-control claim. Historical total-rate ratio
2.117x. Mixed read/write B/commit+7.49%/+6.98%, RSS3.585117GiB/CPU8.732828cores.
Minimum mixed1s6674/s, zero0; min measured rolling60s15,961.67/s.

Updated exactaggregates+10k relations PASS18.585s; reopen44.871642s; reopened
validation PASS13.876s. Close0.874970/final0.577146s both activecompaction1,
requires-reopen1/workspacebytes0/I/Oerrno0. Reopen reclaimed561 orphanfiles/
17,068,373,336bytes; final interruptedbucket44 retains132SSTs/7,678,001,152
logicalbytes (future rework excluded). Final rawO_RDONLY free568,417,320,960B.
Native227782/main227748/sampler228016 gone, serviceinactive/dead/MainPID0,
supervisor46035/watch19951 reaped0; root:disk660 restored, no stoprequest.
444frozenfiles/396qualifiedsources/14libraries integrityPASS before follow-up edits.
Report bench/workloads/results/20261008-transaction-batch-reads.md. New work
uncommitted/46a67e5 intact; no benchmark running or queued.

Parent M3-M8/latency unfinished. Continue the evidence-backed common point-read
serialization fix: transaction MultiGetForUpdate preserving conflict/lock/absence/
private-write/family/TTL semantics; apply to known Payment rows and NewOrder item/
stock sets in both adapters. No shared resource setting or new batch cap. Preserve
snapshot ordering and prove distinct stock keys from Shape::ItemForLine with
items>=lines; never substitute plain MultiGet for update validation. Qualify
optimistic and pessimistic locks/timeouts/lifetimes plus full bounded workload
models before next representative Axiom-only candidate. Existing source/status/
benchmark evidence is final, no fresh Rocks run authorized. Earlier entries historical.

UPDATE 2026-10-08T06:26:45Z: user selected Axiom-only representative measurement;
NO fresh RocksDB control. Supersedes the pending pair decision below. Existing
sequential Rocks194650 remains historical reference with the changed StockLevel/
OrderStatus read procedure disclosed; do not claim matched batched-control gains.
Explicit --axiom-only runner mode qualifies in062516 (unchanged native binaries,
inherited isyqmw1s native/model/history/reopen gates; runner/stop/validator PASS).
First062455 gate failed only because validator lacked its required fixture CLI
argument; corrected invocation passed. No native or benchmark settings changed.

RUNNING packet /mnt/nvme1/axiom-relational-batched-reads.20261008.062539;
unit axiom-ycsb-eval-relational-batched-reads-062539.service, main227748/native227782/
startticks185115826, started2026-10-08T06:25:51Z.
Supervisor session46035/watch19951 active; telemetry identities in packet.
Fresh999,561,142 entries then600s recorded warmup+1800s measurement,16 mixed
callers; direct nvme2 original pool/root preserved. Effective profile SHA
bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234.
No stop request applies. Current work uncommitted/46a67e5 intact. Next monitor
40-50s through updated-state validation/Close/reopen/final Close, compare against
Axiom013003 including warmup, all transaction classes/tails/resources/rework;
retain historical Rocks caveat. A negative candidate closes only that candidate;
select and execute the next evidence-backed action. Parent M3-M8 unfinished.
Earlier entries historical.

UPDATE 2026-10-08T06:19:57Z: committed prior implementation/tests/evidence as46a67e5.
Bounded-scan representative051226 PASS but rejected: 17,679.762 measured commits/s,
-9.479% versus013003; all40min -7.445%, read B/commit +3.35%, write B/commit +9.29%.
Native scan candidate removed; its frozen source/fixture/report remain reviewable.
Scoped rejected-SST retirement e6a_z6vs PASS, 215,361,781,760 bytes reclaimed;
all other catalog nodes/extents unchanged. Raw free817,083,973,632 bytes.

Transaction MultiGet and the same independent StockLevel/OrderStatus batch-read
procedure in BOTH engines implemented, uncommitted. Existing ring depth/workspace
and all validated resource settings preserved. Core mbsiae3l14/14 plus4 finite
async-pwrite recovery cases PASS; workload isyqmw1s both engines' exact bounded
model/history/reopen, production preflights and runner/validator gates PASS.
142 cold keys use3 waves; bounded strace confirms grouped kernel submissions.
No representative batching performance claim. Parent M3-M8/latency unfinished.

Prepared packet /mnt/nvme1/axiom-relational-batched-reads.20261008.061351;
unit planned axiom-ycsb-eval-relational-batched-reads-061351.service, NOT STARTED.
Both arms fresh999,561,142 entries,16 mixed callers,600s warmup+1800s measurement;
profile SHA bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234.
Configuration, filesystem and read-only raw admission PASS. No live benchmark,
stop request or process termination; /dev/nvme2n1 root:disk660 remains restored.
The common query procedure changed to independent-point-batches-v1; the retained
sequential Rocks194650 control is invalid for that comparison and runner rejects
its reuse. Fresh control requires explicit user approval under AGENTS.md150-153.
Await that necessary decision after delivering concrete qualified code/packet.
After approval, execute frozen launch-command.json, wait for comparison receipt,
start frozen resource supervisor/watch, track both arms through final validation,
Close/reopen and analyze all phases/classes/resources. No old stop request applies.
Decision docs/production/transaction-batched-read-decision.md. Earlier entries
historical; no subtask or rejected candidate completes the parent objective.

UPDATE 2026-10-08T06:02Z: representative bounded-scan candidate051226
COMPLETE PASS05:58:53Z, performance REJECTED. Measurement17679.762/s(-9.479%vs013003),
all40min42495535commits(-7.445%),overallp998.389->9.437ms. Read B/commit+3.35%,
write B/commit+9.29%; quietClose.522/final.475/reopen41.913s, no replay orphan work.
Report bench/workloads/results/20261008-bounded-scan-io.md; source/fixture/rejected
patch retained in packet.461manifestfiles/396qualifiedsources/14libs integrityPASS.
Serviceinactive/dead/MainPID0,native/sampler/supervisor92666/watch11434 drained,
root:disk660 restored, no stoprequest. Raw finalfree601722191872B, catalogO_RDONLY.
Removed rejected src/database_scan/CMake/test changes, returning native base46a67e5;
shared phase-end p50/p95/p99.9 reporting retained (hot path unchanged). Next
implement transaction MultiGet and use known independent StockLevel/OrderStatus
key sets in BOTH adapters, preserving snapshot/overlay/merge/TTL/family/conflict
and existing ring-window/workspace contracts. Decision recordtransaction-batched-read-
decision.md. Qualify concrete code/procedure before required new-control approval:
retained sequentialRocks194650 cannot represent a batched query plan. No new
control or configuration change; parentM3-M8/latency objective unfinished.
Earlier entries historical.

UPDATE 2026-10-08T05:13Z: representative bounded-scan candidate051226
RUNNING, unitaxiom-ycsb-eval-relational-bounded-scan-051226.service,
main190511/native190550/startticks184676994, started05:12:43Z. Supervisor
session92666/watch11434 active; native source frozen. Workloadgate9jb0pz5r
PASS (both engine models/history/reopen/preflights, diagnostic and runner gates),
48 shared histogram reports monotonic,396 qualified source hashes unchanged.
Raw admissionPASS829204463616Bfree vs649422319505Brequired; original rawroot
not replaced or reformatted, directnvme2 profileSHA bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234.
999561142 fresh entries then600s recorded warmup+1800smeasure,16mixedcallers;
retainedRocks194650 reused, no rerun. Immediate baseline013003 plus accepted224243
and original194650 remain comparison anchors. Initial telemetry launch raced
comparison receipt availability and exited before sampling; restarted after receipt,
within first6s of native load; retain this startup coverage gap. No stoprequest.
Next monitor40-50s through model/Close/reopen, analyze total40min and all resources,
per-class tails, I/O and recovery/rework. Candidate performance pending, changes
uncommitted/46a67e5 intact, configuration unchanged, parentM3-M8 unfinished.
Earlier entries historical.

UPDATE 2026-10-08T05:12Z: bounded disk-scan candidate core qualification
3qbocqec PASS05:08Z,26/26 plus finite async-pwrite retry; fullscan93.97s.
Both packed/aligned expanded typed snapshot/empty/delete/spanning-version models
PASS. Workloadgate9jb0pz5r RUNNING/session71869, both equivalent fixture engines,
model/history/reopen and unchanged production preflights. Shared histogram hot
path unchanged; phase reporting now exposes collected p50/p95/p99.9 alongside
existing p99. Superseded224243 SST payload retirement dzfvjab5 PASS:223172624384B
reclaimed, rawfree829204463616B, every other catalog node/extent identical;
source/log/results kept, latest013003/originalroot/snapshot/graph untouched.
No production run/stop request. Next finish workload gate, prepare fresh1B same
600s warmup +1800s measurement and retainedRocks194650; compare immediate013003,
accepted224243 and full lifecycle/resources. Configuration unchanged, candidate
uncommitted,46a67e5 intact; parentM3-M8 remains unfinished. Earlier entries historical.

UPDATE 2026-10-08T05:06Z: implementation/evidence committed as46a67e5 at
user request; continued authorized latency work without changing configuration.
Current bounded-scan I/O candidate is uncommitted. Existing013003 samples show
allfiveclasses slowing with get service155->419us/scanwave169->470us. Focused
fixture baselinebtox5uy2 PASS:32single-row intervals128pages/excluded256KiBvalue
68pages/included256KiBvalue68pages17waves. Candidate8aj2nwcv PASS:34packed or
32aligned pages/excludedvalue1page/includedvalue65pages17waves. Forward cursors
now stop at decoded exclusive end before payload; speculative group length uses
lazy existing end-fence lookup, with actual field continuation demand independent.
No new batch/resource limit. Expanded typed snapshot/empty/delete fixture and
26affected semantic/lease/recovery checks RUNNING in core3qbocqec/session94716,
plusfiniteI/Oretry; native sources frozen. Next finish core gate, retire only the
superseded224243 SST child if headroom is needed (logs/source/results retained;
013003/originalroot/snapshot/graph preserved), equivalent-engine workload gate,
then fresh1B sustained candidate against013003 and retainedRocks194650. No new
control run or benchmark stoprequest. ParentM3-M8 remains unfinished; avoid
claiming a representative gain from the focused fixture alone.
Earlier entries historical.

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
