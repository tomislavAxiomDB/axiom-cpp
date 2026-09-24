# Comprehensive evaluation — ACTIVE

Parent authorization: user requested a comprehensive durable plan and then
execution of all of it on 2026-09-23, after completed E/F and the discussion of
mixed traffic, adaptation, memory/latency frontiers and correctness.

Authoritative plan: `docs/evaluation_plan_2026-09-23.md`.
Do not stop at a benchmark launch, completed arm or failed candidate. Track and
execute the remaining stages unless the user redirects or a concrete external
blocker survives safe alternatives. No commit/push authorization in this task.

Update 2026-09-24T07:15Z: USER STOPPED E; F CANCELLED; COMMIT BEFORE ENGINE FIX.
User: "Stop this stupid control. Implement the fix." Stop request observed
07:13:44Z and bound to E-off status/unit/MainPID2038992/native2039237,
started07:04:42Z. Guarded stop completed07:14:36Z; permissions restoredPASS.
Coordinator HALTED07:14:42Z on unsuccessful predecessor; F-off never launched.
No database files or evidence deleted. STOPPED.md in E-off distinguishes
user-directed exit143 from engine failure; native status remains verbatim.
Last load heartbeat520s/2,088,619,642records,4,016,576inserts/s cumulative,
4,964,854recent60s. No E workload result. Do not resurrect this queue or apply
the exhausted stop authorization to any replacement. No benchmark should remain
active; verify before building or storage tests.

Latest user instruction: "Commit things first though if anything is uncommitted".
Checkpoint the current implementation/tests/reproduction tooling on existing
branch perf/rolling-oversized-incoming BEFORE changing engine code. No push or
branch-merge request. Then implement and verify relative run sizing/resident
growth/mass-aware promotion; do not stop at the checkpoint commit. All preceding
code reads and exact regressions remain recorded below. No size-fix code written
yet. Parent evaluation stays open, but this optimization is the immediate task;
E/F controls cancelled in favor of it.

Historical update 2026-09-24T07:06Z: M1-OFF COMPLETE/PASS; E-OFF ACTIVE; IMPLEMENT SIZING FIX.
M1-off finished07:04:32Z exit0/validationPASS/permissionsPASS, service inactive.
5Bload3,467,120inserts/s (1442.12s); exact1B mixed364,208tx/s (2745.68s),
cleanup7.99288s, includingcleanup363,151.34tx/s; HWM9.974216GiB. Workload
reads6982.299GiB/writes2291.581GiB; CPU47.73694us/tx; routing10.682452bits
per physical entry excluding fences; FPR1.8375%; all live non-L0 TRLMapK38.
374optionalclaims/201idlefolds,7.20runs/scan,zeroerrors. Two big bottom rewrites
vs one in matched on431,642tx/s. Single-run off beats Rocks343,867 by5.9% and
Splinter302,451 by20.4%; do not attribute the on/off delta purely to cache hits.
Full report/derived tools/manifests verified by finish_static_arm.py:
/home/ubuntu/axiom-eval-sharing-controls.20260924.x8pa6chb/runs/M1-off/RESULTS.md

Queued E-off started07:04:42Z unchanged archived ef-matched SHA124572f0.
Unit axiom-ycsb-eval-static-controls-x8pa6chb-e-off.service; runner2038992,
ticks64388366; native2039237,ticks64395355; wrapper2039234;
cpu_io_begin1790233551768504. Fresh5Bload then200M E, sharingOFF,64KiBfloor,
608MiBpipeline,WALoff,targetFPR.025. F-off remains queued after success.
No stop request applies to E or coordinator. Continue monitoring every40-50s.
At10s load70,779,347records/7,077,935inserts/s (opening prefix only).

Current requested optimization is now authorized to implement in working tree:
relative run sizing, resident growth and mass-aware promotion/cascade policy.
Source/design work may overlap archived measured controls; builds and storage
tests must be serial outside measured arms. Frozen E/F binaries are unaffected.
Read scheduler/TierWantsMerge/quiescence, planner, full young/rolling resident
tests, destination-fold validation/publication/retirement, generation allocation
and recovery. Generic streaming machinery preserves selected logical values;
current two-slot validation and singleton-only planning must be addressed, not
merely lifting the !rolling_bottom guard. Stable young_transition_ is one
global transition; avoid unsafe concurrent use when widening eligible edges.
No new engine code written yet; next implement pure size policy/regressions,
then wire bounded existing fold execution, claim revalidation and drain progress.

Historical update 2026-09-24T06:56Z: SECOND MERGE FINISHED; UPSTREAM SIZE DIVERGENCE MEASURED.
Bucket81 finished total391.79s, output5,031,430,737 records, retired73+72.
At2270s: ~768.340M/1B logical tx (estimated from calls/1.1),338,476tx/s
cumulative,487,367recent60s; RSS8.007GiB, VmHWM10,458,724KiB. Same PID1976690.
Sharing-on completed with bottom4,987,072,880+105,912,904 and penultimate
THREE runs38,080,691+32,306,404+24,406,516=94,793,611records. Off triggered
its second bottom merge with FOUR runs totaling only67,608,891. Thus less
feeder data, more occupied slots, and an additional almost-full-DB rewrite.
At the first heartbeat around601.89M logical tx (approximate matched work;
independent request streams), on had48earlyL0closes vs off105. On filled-slot
histogram {2:14,3:1,4:1,5:28,6:2,7:2}; off {2:102,3:1,5:2}. Median completed
tier1 output2,765,202.5records on vs1,221,317.5off; tier4 output20,818,202on
vs8,880,574off. On reached that prefix1540s,off1670s. Counts taken only after
Run threads and before that heartbeat; job timings and exact request streams
not paired. This establishes smaller-cohort/more-closure behavior, not the
exclusive causal contribution of cache hits versus scheduling/run variation.
User agrees relative sizing must govern growth and promotion, and reiterated
the fix is required. Still honor completion of this unchanged active run.

Historical update 2026-09-24T06:50Z: SECOND WHOLE-DATABASE CASCADE; FIX STILL DEFERRED.
Same active M1-off PID 1976690; no stop request. At ~1706.6s mixed a second
depth append occurred (run.log line 303976, source tier 6 -> new tier 7).
Penultimate tier 5 had four runs: bucket65=18,354,723;64=16,736,027;
67=16,434,032;66=16,084,109 records, sum 67,608,891. Bottom tier 6 had
bucket73=4,994,242,408 and72=67,990,463 records (73.45:1 imbalance),
sum 5,062,232,871. New bucket81 began 1790232420592722us / 06:47:00.593Z,
740,532,674,560 input bytes (689.674797 GiB). Optional tier4 merge into the last
slot had only 2,467,823,616 input bytes. This time the bottom siblings ARE
extremely unequal: the protection against an oversized incoming sibling does
not cover a tiny incoming sibling beside an already huge resident. No second
bottom rewrite occurred in the completed matched sharing-on run. Do not
attribute the final on/off difference solely to direct cache-hit savings.
User explicitly reconfirmed this MUST be fixed after seeing 5B + 68M; earlier
instruction to finish the current run unchanged still stands. Next change
must cover tier mass, sufficiently sized arrivals and progress via upstream
folding without repeated giant rewrites; retain the bounded routing design.
At 1900s: ~647.829M/1B mixed, 340,962 tx/s cumulative, 144,998 recent 60s,
current RSS 9.296 GiB. Keep monitoring through completion and validation.

Historical update 2026-09-24T06:42Z: USER DEFERRED SIZING FIX UNTIL THIS RUN FINISHES.
User clarified that the count-based bottom merge was mechanically legitimate,
but the penultimate tier should accumulate appropriately sized runs first:
with four runs, each should be roughly one quarter of a deeper run. Permit
folding small arrivals into penultimate residents until sufficiently grown;
47.76M records must not force a 4.994B-record bottom rewrite merely by using
four slots. Treat this as the next authorized implementation after M1-off,
NOT authority to stop or modify the active run or its frozen inputs. Keep
the already queued, matched E-off/F-off controls intact and avoid heavy
builds/profiling while any measured arm runs. Source/design work is safe.
Before implementation read resident-fold execution/publication/recovery paths
and tests. Reuse bounded existing machinery; do not revive rejected sibling
regrading or consult persistence-only TRL files. Account for full induced
cascade cost, age ordering, write/drain progress and repeated-fold write amp.
At 1430s: ~493.793M/1B mixed, 345,309 tx/s cumulative, 478,204 recent 60s;
same native PID 1976690, HWM 10,224,400 KiB (9.750748 GiB), still RUNNING.

Historical update 2026-09-24T06:36Z: EXACT CASCADE MASSES; MERGE COMPLETE, RATE RECOVERS.
Reconstructed from emitted flush births, completed route-flip counts and
assembled free-inputs records, NOT from persistence-only TRL files or database
reads. At rolling-bottom-deepen logline287646, tier4 had:
bucket56=21,646,333;57=8,896,461;59=8,696,039;new58=8,521,679records.
New58 merged bucket51=4,465,766 and49=4,383,839 (8,849,605inputs),
with1,294,602,240physical input bytes. Penultimate total47,760,512records,
FOUR slots, less than1% of bottom. Bottom inputs65=2,743,317,264 and
64=2,250,925,144; total/output4,994,242,408records,680.412GiBinput.
This demonstrates slot-count pressure triggering a disproportionate merge;
it is not badly unbalanced bottom siblings. All source counts known.
Bucket73 completed total397.89s (on387.74s). At1060smixedoff~306.683M/1B,
289,323tx/s cumulative/518,129recent60s,currentRSS7.771416GiB.
User requested the exact run sizes and has been given both triggering and
bottom inputs. No request to stop or change this benchmark; keep monitoring.

Historical update 2026-09-24T06:34Z: SAME M1-OFF; LARGE BOTTOM MERGE CONFIRMED.
User requested continued monitoring, then asked why the slowdown and whether
sharing-on had the same merge. YES: off optional tier3 fold has1,294,602,240
input bytes and fills penultimate tier; rolling-bottom-deepen source5->6 then
starts bucket73 with730,586,861,568input bytes (680.412GiB) at06:27:41.894Z,
~548s after mixed began. On had729,538,011,136bytes (679.435GiB), started
~672s into mixed, and took387.74s overall. This is the previously recorded
induced-capacity cascade, not a compaction-free on-reference. Optional planner
prices the immediate job, not the downstream bottom rewrite. No engine fix or
active-run changes authorized/inferred from these diagnostic questions.
At930smixedoff~242.512M/1B,260,765tx/s cumulative/173,731recent60s,
currentRSS8.195GiB. Completion of bucket73 not yet checked at this snapshot.
Continue to exact1B+cleanup/validation before finalsharingcomparison.

Offline report tooling now accepts --remaining-controls and binds each arm to
the exact archived profile and on-reference;9reporttestsPASS. No live runner,
frozen evidence or engine modified. After successfulinactiveM1-off run:
python3 -B bench/checkpoints/20260923-comprehensive-evaluation/finish_static_arm.py
/home/ubuntu/axiom-eval-sharing-controls.20260924.x8pa6chb M1-off --remaining-controls
Same command applies to E-off/F-off after they complete. Remaining-controls
report clearly labels engineering ablation and older matched E/F policy.

Historical update 2026-09-24T06:23Z: M1-OFF LOAD COMPLETE; MIXED IN PROGRESS.
Same native1976690/unitx8pa6chb-m1-off, no stop request. Exact5Bload
completed1442.12s/3,467,120inserts/s (~0.39% below matched on3,480,620/s).
Mixed began06:18:34Z;at290s61,934,645enginecalls/~56,304,222logicaltx,
194,152estimatedtx/s cumulative/347,166recent60s,currentRSS7.156475GiB.
LiveVmHWM8,990,816KiB=8.574310GiB;not finalHWM. No finalmixed result yet.
Matched onrddeylcr at290smixed had70,139,670enginecalls (~219,873.6tx/s),
so off is ~11.7% behind at this elapsed prefix. Single independent-seed runs;
do not compare this early cumulative rate directly to on's full431,642tx/s
as an isolated sharing gain. Finish1B+cleanup/validation before finalcomparison.
Detached coordinator remainsRUNNING; E-off/F-off follow only successful finish.

Historical update 2026-09-24T06:08Z: SAME M1-OFF; UNIFIED FPR INVARIANT RECORDED.
At820s3,151,016,674/5B loaded,3,842,703inserts/s cumulative,
630,527/s recent60s,currentRSS4.586433GiB,native1976690 unchanged.
User emphasizes TRLMap is one unified fingerprint universe, not separate
maplets each assigned its own target FPR. Levels supply local routing encodings;
they do not multiply the global collision budget. Plan section1 now states this
and distinguishes distinct-fingerprint FPR from physical candidate/probe work.
No engine/configuration changes or stop request; continue existing campaign.

Historical update 2026-09-24T06:03Z: SAME M1-OFF; CORE PAPER CLAIM RECORDED.
User articulated the central insight: compact global maplets decouple lookup
routing from tiered/leveled compaction geometry, enabling leveled-style reads
and tiered-style writes with lower measured memory. Added that framing and its
measurement boundaries to section1 of the plan; no engine/run changes.
Same native1976690 at510s2,084,357,142/5B loaded,4,086,975inserts/s cumulative,
4,954,589recent60s,currentRSS3.519073GiB. No stop request; continue campaign.

Historical update 2026-09-24T06:01Z: SAME M1-OFF RUN CONTINUES; ABLATION CLASSIFICATION.
At390s1,744,677,777/5B loaded,4,473,533inserts/s cumulative,
2,527,080/s recent60s,currentRSS3.220467GiB. Native1976690 below unchanged.
User clarified sharing-off is an engineering-mechanism ablation, not a core
algorithm ablation. Stage8 of the durable plan now records that distinction:
TRLMap supplies the core algorithmic contribution; this experiment attributes
the incremental contribution of budget sharing only. No run or configuration
change, no stop request. Continue the existing detached serial campaign.

Historical update 2026-09-24T05:55Z: MATCHED AXIOM M1-OFF FULL RUN ACTIVE.
Modern10M+20Mqualification finished05:53:21Z,exit0,validationPASS,
load6,891,470/s,mixed640,806tx/s,cleanup1.09746s. Not a5Bcomparison.
Full fresh5B+1BM1-off launched05:53:28Z:
/home/ubuntu/axiom-eval-sharing-controls.20260924.x8pa6chb/runs/M1-off,
unitaxiom-ycsb-eval-static-controls-x8pa6chb-m1-off.service,
runner1976523/ticks63960961,native1976690/ticks63967450,wrapper1976687,
cpu_io_begin_us1790229272722363. Native load started05:54:32Z;
at20s123,617,680/5B loaded,6,180,884/s provisional,currentRSS0.792GiB.
User asked why sharing-off: it is a matched ablation of pipeline/cache borrowing,
not a TRLMap ablation or a rollback. Same binary46d476...,64KiBfixedcache,
608MiBpipeline,FPRtarget.025,WALoff,16load/96run. Only sharing disabled in
the engine settings. ActualRSS need not match: available pipeline memory can
serve cache only in sharing-on. Existing on-run reused. No new stop request.
Continue monitored full M1-off,then queued matched E-off/F-off under same
detached coordinator. Preserve Rocks final report below; parent NOT complete.

Historical update 2026-09-24T05:52Z: ROCKS FULL5B+1B COMPLETE/PASS; CONTROLS ADVANCED.
Same Rocks full run f17sZw7S finished05:51:36Z,exit0,validationPASS;
coordinatorCOMPLETE05:51:38Z. Exact5Bload1,145,100inserts/s/4366.44s;
exact1Bmixed343,867tx/s/2908.1s,cleanup5.05319s,
includingcleanup343,270.65tx/s. Whole-process RSSHWM10.427277GiB.
WorkloadCPU38.60717us/tx,reads5064.606GiB,writes628.077GiB.
Finalscanavg1835.83us/p994198.4us;READavg139.24us/p99616.96us.
RESULTS.md/mixed-analysis.json plus frozen analysis-tools and checksums saved
in the full result directory. Counts total1B, no failed operation counts.
Single independent-seed trial; common driver lacks competitor returned-scan
rows/bytes. Do not claim identical useful scan work or statistical significance.

Already-queued sharing-off campaign x8pa6chb automatically advanced to
qualify-M1-off at05:51:37Z,runner1975743/ticks63949914,
unitaxiom-ycsb-eval-static-controls-x8pa6chb-qualify-m1-off.service.
Result /home/ubuntu/axiom-eval-sharing-controls.20260924.x8pa6chb/runs/qualify-M1-off.
Native1975913/ticks63956889,wrapper1975910,cpu_io_begin_us1790229167110208.
At05:52:58Z10smixed6,630,041enginecalls (~6.027Mlogical),~603kestimatedtx/s.
Small10Mload+20Mmixed qualification only, not a5B performance comparison;
fullM1off/Eoff/Foff remain success-gated and serialized. NO stop authorization.
User's side question about best-paper potential does not stop monitoring;
TRLMap is the central algorithmic contribution, engineering enables its use.
Parent evaluation and the Axiom induced-cascade/optional-job issues remain open.

Historical update 2026-09-24T05:46Z: ROCKS5B LOAD COMPLETE;1B MIXED CONTINUES.
Same full Rocks run below, no stop request or configuration change. Exact5B
load finished05:03:02Z,4366.44s,1,145,100inserts/s.96-client mixed began
05:03:02Z. At2620s991,777,596enginecalls/~901,615,996estimated logical
transactions,344,128tx/s cumulative/345,324recent60s,currentRSS10.149109GiB.
ProcessVmHWM at05:19Z10933792KiB (~10.427GiB), not finalHWM yet.
Intermediate mixed logical counts are estimates (engine calls/1.1); final
throughput/cleanup/full validation remain unavailable. Native1894521 remains
active. Sharing-off controls
x8pa6chb still WAITING_FOR_ROCKS; no concurrent storage benchmark. Continue
40–50s updates through load,1Bmixed,cleanup and validation. Then save the
competitor report and monitor the already-queued matched controls. Parent
evaluation remains unfinished. Original stop request remains exhausted and
applies to no active run.

Historical update 2026-09-24T03:59Z: ROCKS FULL LOAD CONTINUES; MISSING CONTROLS QUEUED.
FullRocks /home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe/runs/rocks-M1.f17sZw7S,
runner1894373/ticks63215436,native1894521/ticks63221795,wrapper1894518,
cpu_io_begin_us1790221816170824,nativeloadbegan03:50:16Z. At510s710.928M/5B,
1.394Minserts/soverall/1.368Mrecent,RSS2.288GiB. No stop request. Same64KiB
microcache,WALoff,directI/O,16load/96workload clients. Continue monitoring.

Following existing parent authorization, queued missing sharing-off controls:
/home/ubuntu/axiom-eval-sharing-controls.20260924.x8pa6chb,
unitaxiom-ycsb-eval-static-controls-x8pa6chb.service,WAITING_FOR_ROCKS.
Exact fullRocks campaignhash/unit/start/PIDs/ticks bound; completion, manifests,
counts and inactive processes required.6newcoordinatortestsPASS, archivedcontrol
manifestschecked. NO concurrentbenchmarks,enginechanges,automaticstops/retries.
Order: modern10M+20Mmixed-offqualification, modernfresh5B+1Bmixed-off,
archivedmatchedfresh5B+200ME-off, archivedmatchedfresh5B+1BF-off.
M1off usesSHA46d47622... exactlymatchingcompletedforeground-byteM1onrddeylcr.
E/Foff useSHA124572f0... exactlymatchingE/Fon3pt1_wi1 (which predateforeground-
bytepolicy). Reuses existingM1off10Mqualification31r5rjbe for that olderbuild.
Do NOT present E/Fcontrols as an evaluation of the newerfoldpolicy; they isolate
sharing with identicalearlierbuilds. No gratuitousnewoncontrol runs.
Eacharm checksrootheadroom, rawidentity/globalbenchmarklock, lastcompletedraw
writer(fixedSplinter forfirstarm) plus separatecompletedRocks serialdependency.
Allbinary/source/config snapshots remainonroot. Broaderparentstages and Axiom
optional-jobserialization/induced-cascade issues stillunfinished.

Historical update 2026-09-24T03:49Z: ROCKS QUALIFICATION PASS AND FULL5B LAUNCHED.
Qualification /home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe/runs/rocks-M1.CV6zl6eA
finished03:49:06Z, native1893638, exit0,20MexactlogicalcountsPASS.
10Mload1,534,030/s;20Mmixed499,180tx/s/40.0657s;cleanup0.626926s.
Smallqualification only; not5Bperformancecomparison.
NEW fullroot
/home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe/runs/rocks-M1.f17sZw7S,
unitaxiom-ycsb-eval-rocks-mixed-rocks-M1-20260924T034912Z-f17sZw7S.service,
launched03:49:12Z. Read status for runner/native/startticks after standardquiet
preparation. Same tuned64KiB/WALoff/directI/O/16load96run settings. NO stop request
applies. Detachedcoordinator1869829monitors; noautomaticretry orstop. Next: monitor
full5B+1Bmixed andcleanup tovalidation, savecompetitorreport, then continuemissing
matchedAxiomcontrols andbroaderparentplan. FixedSplintercomplete report below.

Historical update 2026-09-24T03:47Z: FIXED SPLINTER FULL5B+1B COMPLETE/PASS.
Native1869634 finished03:39:41Z, exit0, allcounts/profile/telemetryvalidationPASS,
normalcleanup1.30375s,rawpermissionsrestored. Alloriginalprocessesinactive.
Root /home/ubuntu/axiom-splinter-lock-fixed.20260924.4eue_2iz/runs/mixed.
Final load4,477,790inserts/s over1116.62s;1Bmixed302,451tx/s over3306.32s;
includingcleanup302,331.85tx/s;transition1.97245s;HWM8.376472GiB.
99,978,981scans; zero failedcounts/fataldiagnostics. WorkloadCPU65.44981us/tx,
reads6954.109GiB/writes196.706GiB. RESULTS.md/mixed-analysis.json and immutable
analysis-tools/analysis-results.sha256 saved/verified. The specific deadlock fix
now has representative full-scale completion evidence; not proof of all possible
stalls eliminated or a multi-trialperformanceclaim. Same6GiBcache/no extra RAM.
Candidate source directory has newFULL-SCALE-VALIDATION.md; old qualified-evidence
and RESULTS.md remain unchanged. OriginaldeadlockSTOPPED evidence preserved.

Retired ONLY inactive BFtreeDB
/mnt/nvme1/axiom-bftree-5b-q0otjcbk-A.dujy42j6/database at03:46:58Z after exact
file/parentinode, stoppedmanifests, oldservices/PIDs, noopenusers and global-lock
checks. No benchmark active during deletion. Source/results/logs unchanged.
Receipt /home/ubuntu/axiom-bftree-5b.20260921.q0otjcbk/DATABASE-RETIREMENT-20260924.md.
XFS space reclamation caught up;1,683,060,375,552bytesfreeNVMe1 at03:47:14Z.
Oldcontroller was terminalfailed/MainPID0, not alive; initialstrictinactivecheck
refused harmlessly, then exact terminalstate/absentPIDs verified before deletion.

ROCKS QUALIFICATION NOW RUNNING, not just queued:
campaign /home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe, coordinator1869829.
result /home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe/runs/rocks-M1.CV6zl6eA,
unitaxiom-ycsb-eval-rocks-mixed-rocks-M1-20260924T034712Z-CV6zl6eA.service,
runner1893532,start03:47:12Z. Read tracked-service.status for ticks/nativeIDs
after fstrim/quiet preparation. It verified the completed exact fixed Splinter
predecessor. Same tuned64KiBmicrocache,WALoff,directI/O,16load/96runclients.
Qualification10M+20Mthenfresh5B+1B is automatic only on success. NO STOP REQUEST
applies. Next: monitor qualification/fullrun/cleanup; then continue parent controls
and broader stages. Axiom induced-cascade and optional-job serialization issues
remain unresolved. Parent evaluation NOT complete.

Historical update 2026-09-24T03:18Z: SAME PATCHED SPLINTER603.041M/1Bestimatedmixed
at2020s,298,535tx/soverall/311,772recent,663,344,908exactenginecalls,
RSS8.356GiB. No deadlock recurrence; no finalresult or cleanupvalidation yet.
Fullnative1869634/unitlockfix-4eue-2iz-mixed remains active; no stop request.
Rocks1869829 remainswaiting. Keep monitoring; all next actions below unchanged.

Historical update 2026-09-24T03:02Z: SAME PATCHED SPLINTER CONTINUES, no stop request.
Fullnative1869634, at1030smixed~299.889M/1Bestimatedlogicaloperations,
291,154tx/soverall/301,127recent,329,877,588exactcompletedenginecalls,
RSS8.341GiB. No recurrence of originaldeadlock; no fullresultyet. Finalexact
logicalcount/throughput and cleanupvalidation remain required. Rocks1869829
waits behind this same exact run; do not launch concurrent storage work or
reapply exhausted02:18:13stoprequest. Continue monitoring to completion.

Historical update 2026-09-24T02:46Z: PATCHED SPLINTER HAS PASSED ORIGINAL STALL POINT.
Same full run1869634, no new stop request. Fresh5B load completed4,477,790/s
over1116.62s; close/reopen1.97245s. Mixed phase began02:44:33Z.
At100s~26.653Mestimated logical operations,266,533tx/scumulative,
273,137tx/srecent,29,318,672exact completed enginecalls,RSS8.249GiB.
Original froze18,712,820enginecalls/~70s. Candidate continues past that point,
but DO NOT declare all stalls eliminated or full5B+1Bvalidationcomplete yet.
Rocks newqueue /home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe,
coordinator1869829, still waits for this exact successful completed candidate.
Continue monitored full1B and nativecleanup. Then preserve derived report,
reverify/retire only the inactive BFtreeDB to supply Rocks1.5TiBfreeNVMe1.
All original failed evidence remains. Parent evaluation still incomplete.

Historical update 2026-09-24T02:26Z: RAW QUALIFICATION PASS; FRESH5B ACTUALLY LOADING.
Candidate campaign /home/ubuntu/axiom-splinter-lock-fixed.20260924.4eue_2iz.
Qualification10Mload4,225,320/s;20Mmixed803,819tx/s/24.8812s;cleanup1.02306s,
close/reopen2.07325s; nativecount/error/profile/lifecyclevalidationPASS.
This is small-scale validation, not a5B throughput comparison.
Fullroot /home/ubuntu/axiom-splinter-lock-fixed.20260924.4eue_2iz/runs/mixed,
unitaxiom-ycsb-eval-splinter-mixed-lockfix-4eue-2iz-mixed.service,
started02:24:52Z,runner1869449/ticks62709454,native1869634/ticks62715694,
wrapper1869631,cpu_io_begin_us1790216755163965. Native load began02:25:55Z.
At10s59.285M/5B,5.929Minserts/s,RSS7.60GiB. Same frozen settings as original.
NO STOP REQUEST applies to this new run. Continue monitoring through mixed1B
and cleanup; investigate any new failure based on its own dependency evidence.

Rocks requeued EXPLICITLY against this exact full patched predecessor:
/home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe,
unitaxiom-ycsb-eval-rocks-mixed-mautqnfe.service,WAITING_FOR_SPLINTER.
New coordinator binds the exact candidate librarySHA67134a4... along with all
process/start identities; retains success/count/profile/manifest gates. Six
coordinator tests PASS; old frozen queues unchanged. No concurrent benchmark.
It still needs1.5TiBNVMe1free after Splinter completes: reverify/retire ONLY the
known inactive BFtree database (details below); no cleanup during active measured
run. Reporter updated to bind and explicitly disclose patched library;4testsPASS.
Parent matrix and Axiom induced-cascade/optional-serialization issues unfinished.

Historical update 2026-09-24T02:23Z: USER APPROVED stopping the original deadlock and
launching the patched fresh5B+1Bmixed. NEW request bound at02:18:13Z to original
unitaxiom-ycsb-eval-splinter-mixed-ltt6e84k-mixed.service/runner1787233,
native1787543/wrapper1787540. Guarded stop succeeded02:18:32Z; verified02:18:42Z
unitinactive/MainPID0/allthreeabsent/rawroot:disk0660. Original run preserved
as STOPPED.md with stop-request.env, stop-verification.env and checksummed
stopped-results.sha256. Load4,407,950/s complete; mixed deadlocked18,712,820calls,
NOT a completed1B result. Stop authorization EXHAUSTED; NEVER apply to replacement.
Both old Splinter/Rocks coordinators HALTED naturally; frozen queues untouched.

Patched detached campaign ACTUALLY LAUNCHED:
/home/ubuntu/axiom-splinter-lock-fixed.20260924.4eue_2iz
coordinatorunitaxiom-ycsb-eval-splinter-mixed-lockfix-4eue-2iz.service.
Qualificationunitaxiom-ycsb-eval-splinter-mixed-lockfix-4eue-2iz-qualify-mixed.service,
started02:23:12Z,runner1868797/start62699438. Read tracked status for native IDs
after60sstandarddevicequietperiod. Same6GiBcache,20load/96run,192MiBmemtable,
WALoff,directI/O,raw1128GiBarena,unchangeddriver/validator/workload.
Library67134a4cdb90431bc5a703d5cf752948ed095ed508c7483d54b9b350fb0b8a1e.
New explicit stopped-predecessor branch permits ONLY original identity+request
and ONLY10M+20Mqualification; fresh5B requires successful completedqualification.
Six new runner checks PASS. Original manifest/diagnosis/test evidence verified.
Coordinator auto-starts fresh5B+1B only after nativequalificationpasses; no retries
or automatic stops. Next: monitor through native completion/cleanup, then requeue
Rocks explicitly against the new exact full predecessor; old Rocks queue will
NOT resume. Parent still incomplete. No stop request applies to this replacement.

Historical update 2026-09-24T01:59Z: fixed-library native mixed correctness check COMPLETE.
Fresh10Mload+20Mmixed,96clients,6GiBcache,192MiBmemtable,WALoff,directI/O;
all20Mlogical operations including1,999,942scans, count/error/profile/lifecycle
validationPASS,cleanup1.58998s. NEW regular-file8GiB arena, with original stalled
process still live: NOT a throughput comparator or replacement for5Bconfirmation.
Qualified releaseSHA67134a4cdb90431bc5a703d5cf752948ed095ed508c7483d54b9b350fb0b8a1e.
Complete diagnosis/patch/source/libraries/reproducers/gates/results preserved at
/home/ubuntu/splinter-scan-lock-fix.20260924.LbfQbnMf/RESULTS.md.
No original engine/harness inputs or raw device changed. No cache increase.
Original1787543 remains deadlocked; cannot adopt new library without restart.
Exact stop permission was requested during ongoing tests and not yet received.
Next: obtain that direction, guarded-stop exact original, preserve incomplete
result, then explicitly launch fixed-library qualification+fresh5B/1B campaign.
Do not reuse old stop requests or weaken halted-queue gates. Parent incomplete.

Historical update 2026-09-24T01:49Z: user explicitly requested continued investigation and
remediation until the Splinter stall is eliminated, including more cache if
needed. This is database concurrency/performance work. Do NOT move on to Rocks
and abandon the unresolved Splinter failure. Original live run identities are
unchanged; no stop request received. Asked in ordinary commentary whether it may
be stopped after gates pass to permit full-scale confirmation; awaiting reply.

Concrete progress: original library reproduces the SAME lock cycle with256
records,64MiBcache,one writer/one scanner, in BOTH sync and async paths. Exact
live-bound inspection shows an ordinary upper-key gap, not stale-pointer
evidence. Original controls with an existing upper key complete. The pinned
upstream938676b source also contains the vulnerable ordering.

Candidate source fork and durable artifacts:
/home/ubuntu/splinter-scan-lock-fix.20260924.LbfQbnMf
build scratch /mnt/nvme1/splinter-scan-lock-build.meIWfxnT.
Minimal change moves the existing active-node copy/read-ref release before bounds
computation in sync/async paths; adds a debug ownership assertion. No added
buffer/cache budget, page format or durability change. Original inputs untouched.
16 directed cases PASS: original gap-race deadlocks in both paths; candidate
completes both real operations and verifies exact scan keys/values plus all355
records forward/backward and355seeks. Tests use real insert/tree/cache functions;
cache-vtable wrappers only delay/report calls, never alter lock/page state.
Gates now PASS through01:55Z: optimized-debug5btree+32quick+3stress;
release32quick;20repeated directed gap schedules;96-client exact-value and
close/reopen tests with WALon/off. Candidate libraries/patch/source on root.
Initial256MiB component stress cache filled with pinned unflushed tree pages;
diagnosed and stopped only owned testPID1858273/start62497091, retained evidence,
reran with suite's standard5GiB cache:3/3PASS in10.072s. Not the main lock cycle.
Original1787543 remains alive, no new stop request. See candidate DECISION.md.
Next: finish correctness/lifecycle gates, qualify real mixed workload, then
full5B+1B confirmation after retiring original deadlock with exact stop authority.
Do not claim a full-scale win from the directed test. Parent matrix incomplete.

Historical update 2026-09-23T22:12Z: SPLINTER MIXED HAS A CAPTURED LOCK CYCLE.
Same runner1787233/native1787543 and exact full-run unit below; no stop request.
Load completed5B/1134.31s =4,407,950 inserts/s; transition2.24861s.
Workload last advanced at22:01:30Z/70s,18,712,820 completed engine calls
(~17,011,654 estimated logical operations). Unchanged through22:12:20Z/720s;
recent throughput0,31.97 user CPU cores,zero device I/O,RSS8.21552GiB.
Do NOT report this as a completed1B result or use completed-call latency to
describe the still-pending operations. Current cumulative rate is meaningless
as a successful performance result.

Evidence is on root in /home/ubuntu/axiom-splinter-mixed-stall.20260923.ZAMrBrQb.
Five-second user-cycle profile after progress had stopped:16,430 samples,zero
lost,98.18% self clockcache_get_read,1.04% batch_rwlock_lock,0.77% get_write.
Read-only GDB snapshots detached normally. Splitter LWP1794292/logical tid68
holds root page53084160 write lock while waiting for leaf6386270208 readers.
Scanner LWP1794285/tid54 holds that same leaf read reference while re-entering
root lookup from btree_iterator_compute_end_idx. Cache entries134/894857 and
ref stripes[1,0,0,0]/[1,0,1,0] confirm the specific pages and reader stripes.
This is a root/leaf lock-order cycle; other callers and memtable incorporation
are blocked behind it. Compiled source is the frozen NVMe snapshot
/mnt/nvme1/splinter-threads128.fQL9ixue/source, not today's repo copy.
No engine changes, no benchmark stop, no automatic retry. Provenance check22:15Z:
compiled btree.c byte-identical to preceding64-thread candidate and initial
vendoring commit559f0e9; clockcache.c identical to preceding cache-fix candidate.
Neither thread-capacity nor publication patch alters the tree's lock order.
Do not extrapolate to all upstream versions or unmeasured64-client outcomes.
Relevant complete source files, both patches and original packet now preserved
with profiles/stacks on root in the diagnostic directory. Live native VmHWM
8,623,024KiB (~8.224GiB) at22:15:35Z; not a completed-run HWM.

Rocks coordinator1789805 remains WAITING_FOR_SPLINTER. It requires successful
completion and must not be relaxed or supplied a fake PASS. If user authorizes
stopping this exact stalled run, use the guarded stop with a NEW bound request;
then create an explicit continuation for Rocks after recording the incomplete
Splinter result. Never reuse an older stop request. No DB cleanup while active.
Next: request direction on stopping the stalled run and proceeding to Rocks.
Diagnosis is sufficient; another profile is not needed to prove this cycle.
Parent matrix remains unfinished. No stop authorization exists yet.

Historical update2026-09-23T21:54Z: Splinter full load3.233B/5B at760s,
4.254M inserts/s cumulative/3.087M/s recent, RSS8.141GiB. Same exact native
1787543 and service1787233; no stop request/errors. Rocks1789805 is waiting.
Read-only finish_competitor_mixed.py added; three tests PASS including enclosed
CPU/device accounting at declared clock ticks, exact phase starts, create-only
artifacts and rejection of qualification as5B evidence. Its short qualification
load resource interval honestly covers~63% because the native load lasted2.42s;
no extrapolation or relaxation of native operation/error validation.
After full Splinter completes/inactive, run:
python3 -B bench/checkpoints/20260923-comprehensive-evaluation/finish_competitor_mixed.py splinter /home/ubuntu/axiom-eval-splinter-mixed.20260923.ltt6e84k/runs/mixed
It preserves exact counts, per-call latency, workload resources/coverage,
whole-process HWM and transition/cleanup; explicitly discloses missing competitor
scan rows/bytes in the frozen common driver. No engine/harness edits or build.
Then reverify/retire only inactive BFtreeDB as below so waiting Rocks can advance.
Full parent matrix and Axiom induced-cascade/optional-serialization issues remain.

Update2026-09-23T21:49Z: Rocks mixed successor is genuinely queued:
/home/ubuntu/axiom-eval-rocks-mixed.20260923.1fz8xmn_,
unitaxiom-ycsb-eval-rocks-mixed-1fz8xmn-.service, coordinatorPID1789805,
stateWAITING_FOR_SPLINTER. Exact predecessor is Splinter fullmixed1787543,
with all unit/start/PID/tick identities frozen. Five new coordinator tests,
five competitor-profile tests and five common validator tests PASS in packet.
No engine edits or builds, no benchmark runs concurrently. On successful exact
predecessor completion: wait for1.5TiBfree onNVMe1, then fresh10M+20M native
qualification followed by fresh5B+1B. Uses existing tuned Rocks64KiB/WALoff,
16load/96run clients; no stops/retries/deletion authority in coordinator.
Storage retirement remains a MANUAL next action only once Splinter is inactive:
known inactive BFtree database path in competitor-decision-record.md;
read-only stat21:43Z confirmed file device66310/inode2959588226/size1374389534720.
Its spec scratch_inode2959588225 refers to the parent directory, NOT the file.
Reverify old unit/PIDs/open users/result manifests and exact parent/file identities
before deleting only this disposable database file; preserve all root evidence.
Current Splinter load2.138B/5B at420s:5.091M/s overall,4.625M/s recent.

Update 2026-09-23T21:42Z: Axiom foreground-byte candidate COMPLETE/PASS;
Splinter full mixed campaign has STARTED, not merely queued. Axiom root
/home/ubuntu/axiom-foreground-fold-5b.20260923.rddeylcr finished21:38:40Z,
exit0, validation/permissions/manifests and immutable derived analysis PASS.
Fresh5B load3,480,620 inserts/s; exact1B mixed431,642tx/s over2316.73s;
cleanup8.04348s; including cleanup430,149tx/s; whole-process HWM10.061348GiB.
Full workload reads5477.819GiB/writes1493.603GiB,47.952CPUus/tx,
206optional claims/107idle folds,8.02runs/scan,0scan/DB/decode errors.
Routing10.769875bits/physical entry excluding fences; measured negative-query
FPR1.8375%; live effective TRLMap K38 throughout reconstructed non-L0 runs.
Full report and separately checksummed analysis-tools are in that run's RESULTS.md.
The old baseline is STOPPED, not a completed1B comparator. At the matched~484.2M
prefix candidate366,825vs350,921tx/s(+4.5%), physical scan pages7.81vs14.28,
but device writes1356.90vs56.96GiB and worse p99/CPU/HWM: NOT a clean win.
See matched-prefix-foreground-20260923.md. Induced729.5GB bottom rewrite and
global optional-job serialization remain unresolved; no engine edits since freeze.

Splinter qualification10M+20M completed21:40:14Z, validationPASS:
load4,135,070inserts/s, mixed923,610tx/s (qualification only), cleanup1.85163s,
load/run close+reopen2.06149s. Full root
/home/ubuntu/axiom-eval-splinter-mixed.20260923.ltt6e84k/runs/mixed,
unitaxiom-ycsb-eval-splinter-mixed-ltt6e84k-mixed.service, start21:40:21Z,
runner1787233/ticks61002328, native1787543/ticks61008571, wrapper1787540,
cpu_io_begin_us1790199683928802; native load began21:41:23Z.
Fresh5B+1B mixed,6GiB unified cache,20load/96workload clients,WALoff.
Coordinator1753269 remains active. No stop request applies. Use systemctl --user.
Next: monitor Splinter through validation; prepare Rocks' missing mixed run
without concurrent builds/storage cleanup, then continue parent controls/stages.
Root has1.7GiB free; NVMe1 has292GiB until verified inactive DB retirement.

Update 2026-09-23T21:19Z: induced bottom merge has completed; still RUNNING
the same1B workload, native1727185. At1180s estimated410.472M,347,858tx/s
cumulative/recent523,376; RSS8.004GiB, HWM10.061GiB. At the matched1180s
baseline351,551tx/s: candidate still~1.1%behind despite fewer scan reads.
Whole-prefix physical scan pages8.003vs14.218; READ average247.82vs246.06us,
READp991627.13vs894.98us; scanp996897.66vs4694.02us. Initial and induced
compaction interference must remain in the comparison; no accepted win yet.
Recent scan fan-in6.68 and~523Ktx/s show post-merge benefit, not final acceptance.
No implementation edits since candidate freeze. Source reads found existing
young-resident path hardcodes two-value destination, singleton bottom, and
geometric-front mode (not this rolling4->2 topology). Compaction validates
output_tier_window==2; safely extending it is not merely changing an admission
boolean. Next: finish native result, retain matched pre-stop comparison, then
address induced-cascade pricing/avoidance and optional-job serialization while
preserving write progress, stable route replacement/recovery and memory bounds.

Update 2026-09-23T21:15Z: candidate STILL RUNNING, no stop request.
At920s estimated318.790M/1B, cumulative346,511tx/s/recent189,435tx/s,
sampledHWM9.618GiB. Initial deep folds finished, reached~550K/s recent and
391K/s cumulative at620s vs366K/s baseline(+6.8%), but a NEW induced cascade
is spending that gain. Optional source-tier3 promotion of1.376GB filled the
fourth penultimate slot; TierWantsMerge then initiated a729.538GB-input
bottom merge into newtier6/bucket73 at1790197862801990us(~21:11:02Z).
The optional planner priced only the small immediate merge, not this induced
capacity work. Rolling topology lacks the singleton-bottom mass/growth guard.
See foreground-fold-decision-record.md for exact evidence/code dependencies.
Do not call this accepted from the earlier fast window. Continue to measure
full native outcome/cleanup/memory; then address this remaining policy issue.
No engine edits/builds after the frozen candidate launch. Only read-only analysis
and benchmark-tool preparation; current binary and all frozen inputs unchanged.
Splinter successor ltt6e84k remains WAITING_FOR_AXIOM (lastcheck21:05:49Z).

Update 2026-09-23T21:00Z: candidate MIXED WORKLOAD STARTED. Load completed
5B/1436.53s =3,480,620 inserts/s. Initial30s estimated6.416M logical ops,
213,866tx/s. Three actual optional claims already emitted (source tiers2,1,3),
so the admission correction activates at5B. First claim scan2.122GB/s versus
point0.498GB/s, foreground byte share0.80. Do NOT call early throughput a win:
large proactive work is running and full outcome/cleanup remain unmeasured.
Read-only scan_window.py and mixed_partial.py added, three tests each PASS.
For comparisons exclude the old baseline's heartbeat after the stop request:
last PRE-STOP heartbeat20:23:21Z/1380s =estimated484,270,589 ops at350,921tx/s,
zero optional claims;16.151runs/scan,18.647pages/scan,14.276physical scan pages.
The original1390s/487.351M stopped-result record is preserved, but its final
heartbeat occurred during guarded termination. Use pre-stop/matched windows.

Update 2026-09-23T20:49Z: replacement Splinter mixed follow-up is queued.
Root /home/ubuntu/axiom-eval-splinter-mixed.20260923.ltt6e84k,
coordinator axiom-ycsb-eval-splinter-mixed-ltt6e84k.service, PID1753269,
started20:49:18Z, WAITING_FOR_AXIOM. Exact predecessor is the current full
foreground candidate below (not either halted historical queue). Holds no
device lock and runs no benchmark while waiting. Native completion/validation,
manifests, original process identities and permissions must pass before fresh
10M+20M qualification then fresh5B+1B mixed. Same qualified Splinter6GiB,
20load/96workload clients/WALoff; no retries, automatic stops or engine edits.
Six coordinator tests, five profile tests and five stopguard tests PASS.
The current Axiom run is3.105B/5B loaded, cumulative3.882M/s/recent4.618M/s.
Report tool's standalone foreground-candidate branch now has explicit rejection
tests; six reporter tests PASS. Continue monitoring and evaluate candidate.

Update 2026-09-23T20:45Z: replacement full candidate is actively loading.
Root /home/ubuntu/axiom-foreground-fold-5b.20260923.rddeylcr,
unit axiom-ycsb-eval-static-foreground-5b-rddeylcr.service, start20:34:50Z,
runner1726990/ticks60609191, native1727185/ticks60615677, wrapper1727182.
Load2.168B/5B at540s: cumulative4.014M/s, recent60s4.279M/s,
RSS3.641GiB, sampledHWM4.069GiB. No stop request applies to this run.
User requested an ETA; reported roughly12–16min to mixed phase at20:44Z,
allowing for load slowdown. Next: monitor every40–50s through completion,
inspect actual optional claims and scan fan-in at workload start, compare
matched partial windows to the stopped baseline. Current runner/binary frozen.
The historical static and Splinter queues below are HALTED, not queued.
Missing controls/competitors must be explicitly requeued, never auto-retried.

Update2026-09-23T20:35Z: NATIVE QUALIFICATION PASS, automatic5B launch succeeded.
Qualification20M/28.029s=713,547tx/s, cleanup1.45586s. Real optionalL0/disk
fold claims occurred under mixed traffic with separate foreground byte/benefit
logs. This is activation/correctness evidence, not a representative speedup.
Fresh5B+1B candidate root:
/home/ubuntu/axiom-foreground-fold-5b.20260923.rddeylcr
unitaxiom-ycsb-eval-static-foreground-5b-rddeylcr.service.
Read its tracked-service.status for exact new runner/native identities. No stop
request applies. SameSHA46d47622d62ced593c2595680d6c02972f03becd45325f322cfd23bd555e06e3.
Follow-up coordinatoraxiom-ycsb-foreground-followup-1qgnbbad.service launched
this arm at20:34:50Z after exact completed qualification verification.
NEXT: monitor through load/workload/cleanup, compare matched partial baseline
windows (baseline user-stopped at~487M, not a completed1B result). Preserve all
gates/resource/FPR/topology evidence; continue parent evaluation afterward.

Update2026-09-23T20:33Z:44/44 candidate gates PASS, headerASAN/UBSAN PASS,
3runner checks+4stopguard checks PASS. Native candidate qualification LAUNCHED:
/home/ubuntu/axiom-foreground-fold-qualify.20260923.1qgnbbad
unitaxiom-ycsb-eval-static-foreground-qualify-1qgnbbad.service,
started20:33:07Z,runner1726164/ticks60598894. BinarySHA256
46d47622d62ced593c2595680d6c02972f03becd45325f322cfd23bd555e06e3.
Fresh10M+20Mmixed qualification; raw prep finished20:33:16Z, normal60ssettle.
No stop request applies to this replacement. Nextlaunch is fresh5B+1Bmixed,
same16/96clients,608MiBpipeline,64KiBfloor+sharing,.025targetFPR,WALoff.
prepare_foreground_fold.py --await-full verifies qualification then launches
the detached5B run; does not retry or stop anything on failure.

Update2026-09-23T20:24Z: USER STOPPED BASELINE. Request20:23:22Z bound to
M1-on unit/runner1648329/native1648642 and original ticks below. Guarded stop
completed20:23:38Z; all3original processes absent, raw restored root:disk0660.
Stop request is exhausted; never apply it to a replacement. Root run contains
stop-request.env,stop-verification.env,STOPPED-RESULTS.md. Partial workload
487.351M estimated logical ops/1390s=350,613tx/s; load5B=3,353,460inserts/s.
The static coordinator HALTED by its completion guard, so no M1-off/E-off/F-off
launched. Splinter follow-up will also halt on this unmet predecessor; it has
not run a benchmark. Requeue unfinished controls/competitors explicitly later.
Immediate next action: finish/build/test the foreground-byte policy correction,
then native qualification and fresh5B mixed candidate using this stopped baseline.
Pure header regression PASS (0.60s compile); full engine/gate build started only
after baseline processes exited, exec session33444, logforeground-fold-build.log.

Update 2026-09-23T20:15Z: mixed sharing-ON WORKLOAD estimated312.858M/1B,
average359,606tx/s, recent60s379,441tx/s; HWM8.81934GiB. Load completed
5B/1491s=3,353,460inserts/s. Same exact active identities below, no stop request.
User corrected the optional-fold policy requirement: actual foreground operation
traffic and bytes, NOT summed I/O waiting time or total device traffic. Current
policy already excludes background I/O from its ratio, but uses scan/Get wait
time and a hard50%share veto, plus a3s publication-quiet gate. Source correction
is now the immediate scoped task; preserve frozen running/queued baselines.
Read-only live policy evidence at20:09:15Z: scan share0.3065856,
scan pressure25.2647, point pressure57.1421, healthy windows0, recent scans true;
CPU utilization0.4117, service ratios1.063/1.087, no active flush/compaction or
flush queue, last publication0.251s earlier. Independent vetoes confirmed.
At20:05:43Z: scans1992.52MiB/s of2465.96MiB/s total reads, compaction only
12.16MiB/s reads+9.84MiB/s writes;16.584runs/scan,19.115pages/scan. Do not
confuse summed foreground wait time with CPU time or device utilization.
See foreground-fold-decision-record.md for scope, evidence and next actions.

Update2026-09-23T19:59:50Z: full mixed sharing-ON load4.890648523B/5B,
elapsed1460s, average3.349759M/s, recent60s3.832053M/s, HWM8.335365GiB.
Same exact unit/native identity below; no stop request. Root1.8GiB free.

Detached Splinter follow-up is now genuinely queued, not merely proposed:
`/home/ubuntu/axiom-eval-splinter-mixed.20260923.3igbpedl`, coordinator
`axiom-ycsb-eval-splinter-mixed-3igbpedl.service`, PID1690802, started19:59:42Z.
State WAITING_FOR_AXIOM_QUEUE; it holds no device lock and runs no benchmark yet.
After the entire current Axiom queue completes and all exact identities/gates
reverify, it will run fresh10M+20M mixed qualification, then fresh5B+1B mixed,
using the existing qualified6GiB Splinter binary/library/settings. Same96 workload
clients; preserve/report its tuned20 load clients. Four profile/validator tests
and three coordinator tests PASS in the frozen packet. No retries/stops/restarts.
See competitor-decision-record.md; Rocks follow-up remains to implement/execute.

Update 2026-09-23T19:40Z: both 10M-load/20M-operation qualifications PASSED;
the full mixed workload with sharing ON is loading its fresh 5B database.
Result `/home/ubuntu/axiom-eval-static.20260923.31r5rjbe/runs/M1-on`.
Unit `axiom-ycsb-eval-static-31r5rjbe-m1-on.service`, started19:34:26Z;
runner PID1648329/start ticks60246736, native PID1648642/ticks60253225,
wrapper1648639, cpu_io_begin_us1790192130471710. At19:40:27Z load1.357305398B,
elapsed290s, average4.680363M/s, recent60s4.850566M/s, RSS2.658848GiB,
HWM2.844982GiB. No stop request or errors observed.

Qualifications finished19:32:28Z (on) and19:34:20Z (off), with exact mixed
logical counts, cache-mode/memory bounds, manifests, permissions and completion
gates PASS. Their small-data rates are not representative performance claims.
Read-only `compare_fold_policy.py` analysis now recognizes M1 as1B logical
operations and retains exact mixed counts; eight analysis tests PASS.

User asked what M1 means and what makes it canonical. Explained that it is a
custom synthetic mix, not an official YCSB workload or Axiom version, and its
chosen percentages are not based on a production trace or empirical study.
Use "mixed workload" in user updates; do not call it canonical. The sensitivity
and production-derived stages remain necessary. These are side questions,
not a stop request or cancellation of the parent evaluation.

Read-only report tool added: finish_static_arm.py, with five tests PASS; existing
E/F archived-data report rendering and eight comparison parser tests PASS.
It rejects qualifications as 5B evidence, verifies completed native identities
and manifests, preserves exact mixed logical versus engine-call counts, and
creates immutable derived resource/cache/geometry/effective-K reports. No active
runner or engine was changed. Invoke only after a full arm completes.
Source inspection also established that the initial frozen driver uses random-
device-seeded per-thread streams. Plan now explicitly distinguishes matched
distributions from identical replay/seeds; later shared-driver stages must add
reproducible streams. Do not claim seeded pairing for this initial campaign.

Historical update 2026-09-23T19:31Z: first detached campaign LAUNCHED and monitored.
Root `/home/ubuntu/axiom-eval-static.20260923.31r5rjbe`.
Coordinator `axiom-ycsb-eval-static-31r5rjbe.service`.
Initial child `axiom-ycsb-eval-static-31r5rjbe-qualify-m1-on.service`, started
19:30:44Z, runner PID1646525/start ticks60224581. Native not started at19:31:07Z
(normal device preparation/quiet interval). Read tracked-service.status for its
native PID once launched. No stop request. Do not terminate or restart the queue.

Order: qualify-M1-on/off (each10Mload+20Mtransactions), M1-on/off (eachfresh5B+
1Btransactions), E-off (fresh5B+200M), F-off (fresh5B+1B). It advances only after
validation, completion, inactive exact identities, manifests and permissions.
Parent stages2..8 and competitor M1 runs remain outstanding after this queue.

Tooling: static_campaign.py, validate.py, verify_cache_mode.py,
test_static_campaign.py and static-decision-record.md. Five validator tests,
five runner/cache/progress tests, two original cache tests PASS in the frozen
campaign. Mixed final counts reconstruct exact logical RMWs from extra calls.
Mid-run M1 is an explicitly labeled estimate (calls*10/11); load/E/F and final
native tx/s are exact. Per-call latency only; no invented combined RMW p99.

Root now1.9GiB free. Three inactiveAugustperf captures are preserved losslessly
as adjacent root .gz files; decoded SHA256s match originals. Archive manifest at
/home/ubuntu/axiom-eval-evidence-archive.20260923.lGvBJaji. Redundant raw copies
are at /mnt/nvme1/axiom-eval-raw-profile-copies.jl9yrytw; root does not depend on
them. No benchmark source/results were deleted.

Current stage: 0/1, preserve/freeze/qualify the static M1 campaign and missing
sharing controls. M1=50% Get, 20% overwrite, 10% insert, 10% RMW, 10% scan,
Zipfian, scan length 1..100, fresh 5B + 1B logical transactions.

Historical prelaunch state: existing E/F COMPLETE 18:57:10Z. Exact last predecessor
is `/home/ubuntu/axiom-shared-cache-ef.20260923.3pt1_wi1/runs/F`, unit
`axiom-ycsb-postload-shared-cache-bcd-idle-ef-3pt1-wi1-f.service`, runner PID
1590634/ticks59748900, native PID1591059/ticks59755914, wrapper1591056,
finished18:57:03Z. It exited0, validation/permissions PASS; no current stop request.
Do not reuse scratch until all identities/manifests/device guards reverify.

Current engine source is dirty and belongs to the user. Qualified binary SHA256
124572f07efedae7ad9dc9fa1d5a1d0cb050d850b3aa493011151fe618674174 can support
static mixed proportions without engine changes. Existing RMW latency reporting
is per-call, not whole logical transaction; do not fabricate a combined p99.

Next executable actions:
1. Monitor the current full mixed workload at40–50s commentary intervals. If it
   fails, diagnose the concrete failure; do not manufacture a pass or stop there.
2. Monitor all four full arms through cleanup and validation; both initial
   qualifications already passed and the automatic full-run transition succeeded.
3. Derive complete static/memory/latency/topology reports and matched E/F
   comparisons. Do not build/compress during measured intervals.
4. Proceed to qualified competitor M1 and later stages of the parent plan.

Rejected comparisons: old-loader E/F (and old nonsharing B/C/D) are not cache-only
controls. Approximate5% F benefit claim was withdrawn. New missing matched
controls are explicitly in this newly authorized plan. Prior failed/regressed
sibling balancing and live use of persistence-only TRL files remain rejected.

Required engines: Axiom/RocksDB/SplinterDB. BF-Tree historical/high-memory results
separate. Do not resume abandoned WT/LeanStore merely because user said everything.
