# Relative sizing — implementation in progress

2026-09-25T04:17:07Z — close correction representative test COMPLETE/PASS.
Fresh5B +1B mixed/sharingOFF 0ci6i5wg: load3,572,510/s, mixed440,241tx/s,
cleanup7.69942s, inclusive438,754.400476tx/s, whole-processHWM7.914658GiB.
Fixed64KiB cache, zero loans,608MiB pipeline,16/96clients,WALoff,.025target.
270 optional admissions before close, ZERO after; zero cleanup compaction I/O,
required final flush25,796,608B. Exact counts/errors/memory/routing checks PASS.
Nativeexit0/validation04:17:01Z, permissionsrestore04:16:57Z, reporterCOMPLETE;
both exact services inactive. All frozen source/input/result/analysis manifests
PASS. Full report:/home/ubuntu/axiom-close-m1-off.20260925.0ci6i5wg/RESULTS.md.
OldOFF431,692tx/s,80.6138s cleanup,417,175.307661inclusive. Independent trials:
do not attribute foreground differences to close admission or claim significance.
No successor/commit/push. Scoped close verification complete; parent plan OPEN.

2026-09-25T03:14:29Z — close correction representative test ACTUALLY LAUNCHED.
User: "Bruh why did you not run it". Execute already-proposed fresh5B +1B mixed
sharingOFF, same runner/settings as completed h33245gg, no new control.
Root/home/ubuntu/axiom-close-m1-off.20260925.0ci6i5wg; unitstatic-close-5b-off-
0ci6i5wg; runner3376346/ticks71647089. Qualified40152fdd...3366f,53gates.
Predecessor success/inactivity/manifests/device checked; raw scratch formatted
03:14:38Z,freshheaderPASS. Old database replaced; all results/logs preserved.
Reporter unitstatic-close-report-0ci6i5wg owns completion and report, no retry,
stop, or successor authorization. Currentphasepre-loadquiet; capture actual
nativePID when available. Monitor through fullworkload and cleanup; include
zero post-close optional claims and all existingcorrectness/resource checks.
run_5b.py freezes runner/source/config/evidence and supplies close-boundary
analysis; its pure guards reject missing/duplicate markers and detect late L0
or disk claims without misclassifying already-admitted completion as admission.
No active implementation edits/builds/profiling. Parent evaluation remainsOPEN.

2026-09-25 — close-admission correction VERIFIED, no representative speedup claim.
Attempt2:53/53 rebuilt gates PASS195.04s, source snapshot unchanged, focused
close PASS3.84s. Earlier52/53 failure and deterministic poller counterexample
are preserved; test helper corrected without relaxing assertions/timeouts.
Native adapter with production governor/alignment:100k load/200k E,exit0,
zero operation errors,5 optional claims during workload/0 after close entry,
zero cleanup compaction I/O,final partial flush221,184B,cleanup0.607641s.
This is a small lifecycle test, not a 5B performance estimate. The first native
check used disabled governor fill and hit the separate120s settled-metrics
timeout; recorded known flag refresh edge, not silently counted as settled.
Full rationale/results:20260925-close-admission/README.md. Qualified binary
40152fdd419176f6c6fa505a1a33c36aa39fd32ab316c718c5b1a2974103366f;
old frozen ac433c1d...2796 unchanged. No commit,push,raw-device change or active
benchmark/successor. Current close request complete; broader evaluation OPEN.

2026-09-25T01:37Z — close attempt2 running after deterministic poller fix.
Instrumented whole rolling_sizing executable passed under gdb (inferior exit0;
gdb itself exits1 only because its final `continue` has no remaining process).
No actual long drain reproduced. A deterministic false/true/false predicate
reproduced the test-helper defect: first=1, final=0, elapsed_ms=1, exit1.
Correct both affected test pollers to return the successful observation without
resampling; preserve 20s/25s timeouts and all engine/model/lease/memory assertions.
Add that predicate as an always-run test-helper guard and --poll-only check.
Do not claim this proves the precise interleaving of the original failure;
the failing log is retained. Production close code is unchanged by this fix.
Attempt2 rebuilds the engine/adapter and all53 gates, then checks source hashes.

Bounded native adapter checks (not performance experiments):100k load/200k E,
8MiB write budget/96MiB resident workspace/64KiB mandatory cache/sharing on,
4 load/8 workload threads, directory storage in unique /mnt/nvme1 fixtures.
First native-smoke.log exited0, no errors or optional post-Cleanup admissions,
final partial flush completed. It had governor fill disabled (default0), and
the separate POST-Shutdown routing-metric settle wait hit its120s limit.
Code explains the pre-existing telemetry edge: DrainLazyWidenMigration sets
governor_settled_=false, but the normal end-of-pass refresh is governor-mode
only. No assertion of a compaction stall or qualified routing metrics from
that arm. Preserve it. Next integration check explicitly uses production
fill=.785/aligned records; it is a fresh temporary fixture, not a new 5B control.

2026-09-25 — close qualification attempt1:52/53 gates PASS; investigation open.
The new close regression passed independently (3.76s) and in the full suite.
rolling_sizing failed its pre-Shutdown "sizing drain stalled" assertion; preserve
qualified-close-attempt1-gates.log. Do NOT claim qualification or dismiss it.
The active fixture publishes young growth, releases its reader, and permits a
subsequent same-tier optional merge. Its Until helper samples a volatile drain
predicate twice after observing success. Next discriminating check: instrument
those two observations and elapsed time (test-only, unchanged semantics), run
the exact failing executable under gdb, and capture all thread owners at throw.
Logs are in 20260925-close-admission/drain-diagnostic-*.log. No engine policy
or benchmark changes for this diagnostic. If a real 20s drain stall is seen,
trace its owner; if success is followed by a second false observation, correct
the polling test with a deterministic guard, then rerun the complete gates.

2026-09-25 — close-admission correction AUTHORIZED, implementation underway.
User: "there shouldn't be new work admitted during close". Bound this change to
new OPTIONAL scan folds and voluntary L0 closes, not required durability work.
Evidence: v10 M1-off admitted a 1.451B-route same-tier penultimate merge after
foreground completion; close lasted80.6138s versus7.42106s in the on trial.
Shutdown currently sets its worker-stop flag only after final flush/drain;
the remaining smoothed scan signal can admit optional work before that flag.
Implement a distinct optional-admission gate, published under the existing
compacting claim mutex before StopPageCacheThread/ForceFlush. Reuse the existing
claim-side IdleFoldEligible rechecks in both disk-fold and L0-close paths.
Do not hold that mutex across drain/I/O, stop workers early, cancel admitted
jobs, alter routing/memory policy, or change the shared benchmark driver.
Acceptance: real close rejects eligible optional disk jobs and stale L0 plans;
already-admitted work and required promotions complete; final writes/reopen
remain correct with sharing on/off and WAL on/off. Build and RUN directed
concurrency, recovery and related engine gates; no unmeasured 5B speedup claim.
No benchmark is active; exact completed predecessor h33245gg/pf873ywp remains
preserved. Broader evaluation stays OPEN; current next action is regression
implementation and execution, not another speculative scan-policy revision.
Caller check also found AxiomDB::Cleanup prints counters and joins its routing
sampler before invoking Shutdown. BeginShutdown therefore exposes the same
idempotent engine admission boundary to the adapter at Cleanup entry, before
telemetry; Shutdown itself always calls it too. No shared YCSB driver change.
New directed close test reuses real sibling SST fixtures, blocks final flush
ownership while close begins, keeps scan pressure eligible, rejects stale L0
plans, checks required final-generation promotion, and holds an old-reader lease
on an already-published sibling merge while close waits. Sharing/WAL and reopen
checks included. Next action: compile and execute all53 gates via
bench/checkpoints/20260925-close-admission/qualify.py, preserving logs on root.

2026-09-25T01:01Z — requested v10 sharing-off E and mixed COMPLETE/PASS.
M1-off h33245gg exited0/validated00:59:08Z, permissions restored00:59:05Z;
pf873ywp COMPLETE00:59:20.818143Z, exact benchmark/coordinator inactive.
Completed/analysis manifests verified. No new code/build/benchmark/stop/commit.
Final M1-off: load3,630,760/s1377.12s; mixed431,692tx/s2316.46s; cleanup
80.6138s; inclusive417,175.307661tx/s; HWM7.933037GiB; CPU39.76987us/tx;
workload reads5539.303024GiB/writes730.478649GiB; routing10.889797bpe excluding
fences; FPR2.3345%; zero cache borrowing/errors/transient violations. Scan
6.97runs/9.19pages/8.81decoded/1.86waves. Final routing counts agree; one
historical missing input-log record disclosed. Exact1B logical transactions.

Same-build ON491,350tx/s was13.82% faster, or17.35% inclusive (489,564.669598).
ON used14.40% fewer workload read bytes,0.300552GiB greater HWM,3.23% more
CPU/tx. ON READp99=939.52us versusOFF817.15us: no universal latency/CPU claim.
Off cleanup admitted same-tier penultimate bucket50 AFTER foreground results:
2runs,1,451,323,722 source/removed routes ->1,445,890,839 output after dedup,
logical level preserved, bottom untouched,424,154,918,912B payload I/O,0 gate
waits. ON cleanup7.42106s had no such job. This materially contributes to the
inclusive gap and is policy/timing response, not isolated cache-hit benefit.
Foreground phase resource figures exclude that cleanup I/O. Independent seeds/
realized topology remain a caveat, despite identical frozen engine/runner.

E-off110,050 versusON141,750 (+28.81% ON) is also complete. User accepted v10 E
and requested this E->mixed ablation; no reason to optimize the expected slower
OFF setting or restart v11 work. The current requested pair is finished, not the
whole comprehensive evaluation. Remaining matrix is tracked in ACTIVE/plan.

2026-09-25T00:25Z — OFF mixed running, do not stop at completed E.
Exact h33245gg/native3245883; loadCOMPLETE3,630,760/s1377.12s. Mixedbegan
~00:19:08Z;~122,996,149/1B at330s,372,715.60tx/s cumulative,467,360.25recent60s,
RSS7.430GiB. These are live estimate-based mixedcounts, not final exacttotals.
pf873ywp owns completion/validation/report, no nextbenchmark afterthis. No
stoprequest or engine/helper/buildchanges; keep same frozen ac433c1d...2796.
E-off final110,050 vs ON141,750 is accepted ablation evidence (+28.8% ON),
not motivation to optimize the OFF configuration. Finish mixed and report both.

2026-09-24T23:55Z — OFF E COMPLETE/PASS; OFF mixed LAUNCHED automatically.
ppzf1myn exit0/PASS23:54:46Z, restored23:54:43Z. E110,050tx/s1817.35s,
cleanup6.03052s/inclusive109,686.375283; load3,629,470/s1377.61s;
HWM7.815796GiB, CPU125.16995us/tx, reads5322.367653/write769.726341GiB,
scan4.20runs/6.36pages/1.51waves,routing10.767654bpe excludingfences,FPR2.3013%.
Zeroerrors/transientviolations/cacheloan, cachehit0.805146%, finalcountsagree,
seven historical log gaps. ON E141,750(+28.8% versusOFF),HWM8.020329,
reads4145.707962/write608.940907; independentseeds/topology, one pair only.
OFF performed one additional large penultimate growth (~389.110GB payload);
cache changes also affect pressure/topology, so this is not purehit-cost isolation.

pf873ywp FULL_RUNNING23:55:01.228535Z M1-off
/home/ubuntu/axiom-v10-m1-off.20260924.h33245gg,
unitstatic-v10-m1-off-h33245gg, same frozenac433c1d...2796. Fresh5B+1B,
start23:55:01Z, runner3245637/ticks70450300, native3245883/ticks70457289,
wrapper3245880,cpu_io_begin1790294171114061. EarlyLOAD71,859,164/5B at10s.
608MiB/64KiBfloor/16-96/WALoff/.025 unchanged; zero sharing. Monitor actual
fullmixed/cleanup/report against ON491,350; no newengine/helper/buildchanges
orstoprequest. UserexpectedOFFbehind, not anoptimization target. ParentOPEN.

2026-09-24T23:31Z — OFF E RUNNING after complete5Bload; mixed-off queued.
Exactppzf1myn/native3191712, frozenac433c1d...2796 unchanged. Load3,629,470/s
1377.61s; E32,170,238/200M at390s,82,487.79tx/s cumulative,131,722.62recent60s.
Recent severalminutes~131.7K/s with~3GiB/s reads/zero devicewrites; initial
maintenance still included in cumulative. Actual same-tierT2=332,448,848routes
and T3=1,314,213,696routes completed, levelpreserved/bottom-fold0. T3payload
384,659,218,432B,zeroIOgatewaits,23requiredprogresssamples. Currenttiercounts
0,1,0,1,2. Fullresult/cleanup/fan-in/resource comparison pending; not an
accepted sharing benefit/regression from partialwindows. pf873ywp owns Ereport
then fresh5B/M1-off1B; no stoprequest, no source/helper/build changes.

2026-09-24T23:00Z — user accepts142K E; v10 ON mixed COMPLETE, OFF arms launched.
Do not continue v11 speculation: current authorized next experiment is same
binary E-off then M1-off, each fresh5B. ON ddn7her8:491,350tx/s2035.21s,
cleanup7.42106s/inclusive489,564.67; load3,654,450/s; HWM8.233589GiB,
CPU41.05545us/tx, reads4741.762867/write724.488491GiB,scan7.37runs/9.63pages/
1.90waves,routing10.952227bpe excludingfences,FPR2.3350%. Native/reportPASS,
zero errors/transientviolations; three historical log-input gaps. Mixedv5
489,123rate approximately matched, but writes1.99x/CPU+4.2%; noPareto claim.
uv_xkzivCOMPLETE22:58:19Z and exactservicesinactive; originalstoprequestsdead.

E-off /home/ubuntu/axiom-v10-e-off.20260924.ppzf1myn,
unitstatic-v10-e-off-ppzf1myn; continuation
Exact native identity23:01:38Z: runner3191496/ticks70121399,start23:00:12Z,
native3191712/ticks70128389,wrapper3191709,cpu_io_begin1790290882115103.
Nativecache16slots/65536bytes,sharingfalse/v10marker; earlyLOAD74.412M/5B.
/home/ubuntu/axiom-v10-sharing-off.20260924.pf873ywp,
unitstatic-v10-sharing-off-pf873ywp owns E200M -> mixed1B. Same frozen ac433c1d
...2796 and exact runner as ON; only sharingfalse,64KiBfloor/608MiBpipeline/
WALoff/.025/16-96unchanged. Existing52engine gates+native profiles reused,
no rebuild/requalification-only delay. Six new ablation and five existing
pressure offline guards pass. Record process identities and monitor both full
arms/cleanup/report. Root headroom restored to1.299GB by verified lossless
rootarchives of11inactive old build ELFs; raw backup bPNqFrVW, scriptconsumed.
No benchmark/source/results/logs removed. No new stoprequest or commit; parentOPEN.

2026-09-24T22:37Z — ongoing mixed~374.388M/1B,473.909K/s cumulative.
Exactddn7her8/native3131542, recent543.527K/s, RSS8.021GiB. Earlier low
windowwas a geometrically batched grouped source1+2->penultimate growth,
notnew same-tier orbottomrewrite. ~213.501GBpayload,3144gatewaits summed1.352s,
terminalworkspace share0.44; this does not prove proportional devicebandwidth
or sufficient point protection. Observe fullmixed/cleanup/CPU/writes/p99,
compareacceptedv5M1489,123tx/s. No source/helper/build changes or stoprequest.
2026-09-24T22:24:43Z — full5B M1 has STARTED after load3,654,450/s1368.2s.
Exactddn7her8/native3131542;30s~2.430M/1B estimatedlogical tx,~81K/s during
load-end work. Final exactmixedcounts/rate required. No code/helper/build or
benchmarkstop action; uv_xkziv reports successful fullcompletion. ParentOPEN.

2026-09-24T22:04Z — full M1 is RUNNING, do not stop at E result.
NativeM1 zxs2lhpr exit0/PASS/restored21:59:59Z:20M721,658tx/s27.7139s,
cleanup1.44414s;10Mload7,299,380/s. Full successor ddn7her8 start22:00:10Z,
unitstatic-pressure-m1-5b-ddn7her8, runner3131293/ticks69761179,
native3131542/ticks69767672,wrapper3131539,cpu_io_begin1790287274941308.
Sameac433c1d...2796SHA,5Bfreshload+1Bmixed, same16/96/608MiB/64KiBfloor/
sharingON/WALoff/.025. At130s658.547Mload,5.066M/s cumulative. uv_xkziv owns
validation/report thenCOMPLETE; no automatic successor after M1. ParentOPEN,
no newcontrol/stoprequest or code/helper changes. Next action: finish measured
mixed, compare v5 accepted489,123tx/s and resource bounds, then decide next
evidence-backed work. Remaining E cost is not solved merely by the+12.6%gain.
2026-09-24T21:59Z — v10 E completed; actual mixed validation next, not optional.
E s2a1pdit exit0/PASS21:58:10Z, restored21:58:07Z, report/manifests valid.
Final141,750tx/s1410.93s, cleanup6.57152s/inclusive141,093.323. Load3,638,300/s
1374.27s; HWM8.020329GiB; CPU119.0767us/tx; reads4145.707962/write608.940907GiB;
scan4.88runs/7.05pages/1.54waves, routing10.820303bpe excluding fences,
FPR2.3013%, zeroerrors/transientviolations, final topology/populations match.
Eight historical missing input-log records remain disclosed. Two actual
same-tier jobs, penultimate1.354695B; no bottom rewrite. Versusv9 +12.64%tx/s,
-3.92%CPU, +36.88%writes. Still16.2% below historicalE169,158: cannot declare
full recovery or Pareto dominance. Current scan topology/work improved, while
initial/repeated full resident rewrites remain consequential. Independent
seeds/layouts and older historical loader explicitly preclude isolated claim.

uv_xkziv advanced21:58:19Z to nativeM1 zxs2lhpr, unitstatic-pressure-m1-qualify-
zxs2lhpr, runner3130415/ticks69750095, sameac433c1d...2796SHA. Actualfresh5B/M1-1B
queued after qualification. No stoprequest, no newcontrol, no active code/build
changes. Complete mixed validation; unresolved scan optimization remains OPEN.
2026-09-24T21:50Z — penultimate coalescence executed; full E remains unfinished.
Same-tier bucket49 consumed/inserted1,354,694,778 routes, source level retained,
396.566GBpayload/zero gatewaits; bottom untouched. Quiet scan rate167–183K/s.
A later pressure-funded source2 growth rewrote that resident again (~371GiB
payload); during it rate~88K/s, then193K and187K/s after completion. At900s,
114.336M/200M=127.040Ktx/s cumulative. Latest58.81s4.045runs/6.313pages/
1.500waves, zeroerrors, tinycompaction. Evidence supports fan-in reduction,
NOT yet full-run superiority; repeated rewrite/initial costs must be included.
Native/fullM1 still queued byuv_xkziv. No stop/source/build changes; parentOPEN.

2026-09-24T21:38Z — actual penultimate same-tier candidate ADMITTED, still running.
s2a1pdit load3,638,300/s1374.27s. E7.682M/200M at210s=36.58Ktx/s,
43.80Krecent60s. Source1same-tier20.863Mroutes and two resident growth jobs
finished; source3same-tier now costs96,764,164workpages/removes1/bottom-fold0.
Actual new path fired at scale; bottom excluded. No quiet/postmerge result or
end-to-end win yet. RSS7.525GiB; monitor exactE then queued M1, no stoprequest.

LIVE21:11:59Z: s2a1pdit runner3076526/ticks69463232, native3076771/
ticks69469719, wrapper3076768, cpu_io_begin1790284295414300. LOAD123.578M/5B
at20s=6.179M/s. No stoprequest; frozen benchmark/helpers unchanged. Monitor
Ethenmixed automatically queued byuv_xkziv. Parent remainsOPEN.

2026-09-24T21:10:30Z — v10 full5B/E200M ACTIVE; native qualification PASS.
bx5o4s_2 exit0/permission restorePASS21:10:25Z, load6,555,680/s,
E20M314,486tx/s63.5959s, cleanup0.949042s, zeroerrors. FullE
/home/ubuntu/axiom-pressure-e-5b.20260924.s2a1pdit, unitstatic-pressure-e-5b-s2a1pdit,
sameSHAac433c1d...2796. uv_xkziv FULL_RUNNING21:10:30.551499Z, nativeM1/fullM1
queued after Evalidation/report. No newcontrol/stoprequest; monitor full result
and do not infer5Bperformance from the small qualification. Parent remainsOPEN.

2026-09-24T21:08:10Z — v10 native E LAUNCHED, fullE/M1 automatically queued.
Root bx5o4s_2, unitstatic-pressure-e-qualify-bx5o4s-2, runner3075407/
ticks69449163; SHAac433c1dd11fb631fe87ca43c4e233628657960b8f8a8b81bf8918ca0bbb2796.
Continuation uv_xkziv/unitstatic-pressure-followup-uv-xkziv, state
NATIVE_E_QUALIFICATION21:08:09.957550Z. NativeE10M/20M -> fullE5B/200M ->
nativeM110M/20M -> fullM15B/1B. Same frozen engine and comparison settings;
successor needs validated completion and restored permissions. No stoprequest,
no newcontrol, no further source/helper/build changes during measurement.
Do not stop at launch; monitor actual outcomes. Parent OPEN.

2026-09-24T21:08Z — v10-attempt2 QUALIFIED; launch actual E/mixed sequence now.
All52 rebuilt gates PASS190.44s, engine source hashes unchanged. Policy
ASan/UBSan and33offlineguards PASS. New sibling fixture and existing sizing,
grouped/rolling, cache, WAL and crash/recovery gates pass. Exact archived v9
E predecessor validated with its frozen rules/manifests, reporter inactive,
permissions restored. Root free1.45GB. Launch pressure_endpoint.py --launch,
record fresh identities immediately and monitor actual E then M1. No new
control or stoprequest; no performance win claimed and parent remains OPEN.

2026-09-24T21:03Z — focused sibling and sizing gates PASS; full v10-attempt2 begun.
Sibling fixture including model/leases/ownership/fixed capacity/unchanged bottom/
reopen/three crashes passed8.51s; existing sizing suite passed121.12s. Last
test-only race correction samples feeder count after quiescence, included in
the new full build. Qualification52gates must finish with unchanged sources;
then actually launch detached E/M1 sequence. Source edits stop during this
qualification; no benchmark currently active. Endpoint expects
qualified-v10-attempt2 and exact successful jg62m5p4 predecessor. Parent OPEN.

2026-09-24T21:00Z — first v10 gates50/52; two concrete fixes, no benchmark launch.
rolling_sizing's planner assertion classified every penultimate candidate as
downward promotion; same-tier choices are now distinguished without weakening
the bottom-protection test. Pressure fixtures permit local sibling reduction
while checking unchanged protected resident files and exact routing capacity.
The new sibling fixture caught its terminal check using keys_seen_for_overlap,
which is intentionally disabled in this mode:131072 source routes removed,
131008 inserted/final routes, but expected-output erroneously zero. Use the
existing independently producer-counted keys_flipped output count instead.
Focused rebuilt tests running; full qualification will be v10-attempt2. All
other50gates passed, policy sanitizer and33offlineguards pass. No performance
or recovery acceptance claimed yet. ActualE/M1 sequence still next after gates.

2026-09-24T20:55Z — v9 E COMPLETE/PASS; v10 build/52-gate qualification running.
Exact jg62m5p4 exited successfully; reporter vxysj4ej COMPLETE20:52:41Z,
both services inactive and native processes gone. Final E125,842tx/s,
1589.29s, cleanup5.92021s, inclusive125,375.326tx/s; load3,674,290/s.
HWM7.914925GiB, CPU123.93435us/tx, reads4302.124569/write444.864841GiB.
Scan5.43runs/7.57pages/1.84waves; FPR2.3006%, routing10.753211bpe excluding
fences; zero errors. Ten historical log-input gaps remain disclosed, final
populations match. Only+0.65% throughput versusv8; throttle correction does
not solve topology. Historical E169,158 had3.96runs/5.94pages/1.37waves.
The old planner offered promotion or incoming->young-resident growth, not
same-tier sibling coalescence. Full bottom + protected promotion leaves the
large penultimate siblings untouched: a missing operation, not an unavoidable
TRLMap/tiering constraint. User explicitly challenged this gap; acknowledged.

V10 real fixture now covers concurrent Gets/Scans, overwrite model, held old
reader, tier ownership, unchanged bottom SSTs, fixed routing windows/depth,
bounded transient memory, reopen and three crash boundaries. Full existing
supersession metadata is reused for the same-tier output. Qualification
`python3 -B qualify.py --revision v10` is RUNNING, not yet passed. Native
runner updated for v10, twelve endpoint/prepare guards pass. After52gates,
policy sanitizers and all offline guards, freeze/launch pressure_endpoint.py
--launch: nativeE -> fresh5B/E200M -> nativeM1 -> fresh5B/M1-1B. No newcontrol,
no stoprequest; parent OPEN. Do not stop after compilation or another result.

2026-09-24T20:45Z — v10 source implementation underway; v9 frozen E continues.
Report-onlyretarget20:38:44Z: stoppedONLYagent-ownedfuturecoordinatorea_dgn2m
PID2966545/ticks69037956 viaexactpidfd/cgroupguard, receiptretargeting.json.
Current benchmark jg62m5p4/native2967954 unchanged; no benchmarkstoprequest.
Newreporter vxysj4ej/unitstatic-runtime-report-vxysj4ej finishes/reportsv9E;
mixedwillfollowqualifiedv10instead, not abandoned. Do notrerun consumedretarget.

SOURCE ONLYv10: PlanSiblingScanFolds offers completeabove-bottomcohort->fresh
valueinSAMEtier, >=2runsandfreeslot, rest>=ceil(largest/fanout), allbytespriced,
currentpressurefunding required. This keeps tinyarrivals on separateyounggrowth
path instead of repeatedly mergingthelargestwitha tiny sibling. Fullcohortonly;
fixedcapacity, no bottomdestination and noextraslot. Databaseclaimrepricesand
owns tier; no activeincomingpopulationdoubling, contractfreeze withoutzeroing
retainedlevel. CompactRuns modeforcesboundedstreamingexactprovenance and leaves
levelalive; preflightownsalloldphysicalvalues. Terminalproof requiresstreamed
source==initiallevelcount, removed==source, inserted==outputrecords==finallevel;
no extra O(entries)packedmap scan. Pureplannerregressionadded. UNBUILT/UNTESTED;
real model/lease/ownership/capacity/memory/crashfixtures NEXT. Do not compile
until exactv9E finishes; sourceeditscannot change frozenbenchmarkartifacts.

2026-09-24T20:34Z — user asks why scans regressed; persistent topology is explicit.
Current v9 jg62m5p4/native2967954 still runningE; no stoprequest. Load3,674,290/s
1360.81s. E56,539,106/200M at480s=117,789.80tx/s,144,936.33recent60s.
Firstpressure-fundedresidentjob205,590,421,504payloadbytes,peak46,104,576B,
zero gatewaits,terminalshare1.00: runtime pacing flaw absent for this job.
It does NOT prove topology or end-to-end performance fixed.

Read-only log reconstruction after that fold: T3(two)649,270,496+702,144,286;
T4(two)1,382,078,128+2,267,870,400. Four substantial persistent disk cursors,
plus newly arriving shallow runs. Earlier shared-cacheE baseline final bottom
two2,748,077,504+2,251,928,648 held nearlyall5B; mean3.96runs/5.94pages/1.37waves
per scan,169158tx/s. Latestcompletedv8 mean5.70/7.72/1.84,125029tx/s.
44% more runvisits,30% more pages,34% morewaves; throughput26% lower.
Same608MiB/64KiBfloor/sharing/WALoff/.025/16load96workload, butolderload/fold
policy andindependentseeds/layouts. Notpairedablation; measuredscanworkreal.
Current20:28:00–20:28:50 interval: nomerges,5.333runs/7.584pages,zeroerrors;
heartbeat138168tx/s,~2.697GiB/sreads,~.00173GiB/swrites. Persistentreadcost
exists independently ofcompaction interference. Extra admission pressure can
repeatedly rewrite~700Mresidentwithoutremoving the otherlargepenultimatesibling.
Planner lacks same-tier coalescence; this is candidate-set/representation gap,
not proven inherent tradeoff. Need selected-values-retirement mode and tests,
offer substantial siblingcoalescence in globalcurrentpressure/fullcost ranking
without tiercapacity changes orbottomrewrite. Notimplemented yet. Preserve
ongoingnativeevidence andrequired fullmixedvalidation; parent remainsOPEN.

2026-09-24T19:59Z — v9 qualified, launch actual E and mixed sequence.
UPDATE20:02Z: native popp276t exited0/PASS20:02:07Z; permissionsrestored.
Load6,676,930/s,E20M259,519tx/s77.0656s,cleanup0.926533s. Optional job
admitted2,933,563,392payloadbytes/peak27,262,976B,0waits,terminalshare.92.
Not a5Bperformanceproof. FullE rootjg62m5p4 launched20:02:08Z, sameSHA;
unitstatic-pressure-e-5b-jg62m5p4, continuationea_dgn2m FULL_RUNNING.
This is the active measured run; mixed qualification/full queued, no stoprequest.
LAUNCHED19:59:38Z nativeE popp276t runner2966542/ticks69037954;
static-pressure-e-qualify-popp276t.service. SHA
079faae575a490ba78f48a794bb9edc548d13f2512d554b5b9c575fc8ae41e9b.
Continuation ea_dgn2m unitstatic-pressure-followup-ea-dgn2m state
NATIVE_E_QUALIFICATION19:59:37.857902Z. NativeE -> fullE -> nativeM1 -> fullM1
is queued. Do not stop at this launch; monitor/validate/report results. No stop
request, no newcontrol, no edits/build/compression while measured.
All51 rebuilt engine gates PASS186.83s, unchanged sources; policy ASan/UBSan
and33 offline guards PASS. Exact archivedv8 completion verified, allcoordinators
inactive, no stoprequest. Freeze v9 through pressure_endpoint.py --launch:
nativeE10M/20M -> fresh5B/E200M -> nativeM110M/20M -> fresh5B/M1-1B.
Same frozenbinary/settings; every successor needs successful verified exit and
restoredpermissions. Recordlaunchidentities/monitor through cleanup/results;
no new control or performance claim; parent remainsOPEN.

2026-09-24T19:54Z — v8 rejected on work efficiency; v9 runtime fix implemented.
Exact ia_r_r2l E exit0/PASS19:41:05Z, report umk0cl19 COMPLETE19:41:17Z.
Load3,673,560/s; E125,029tx/s1599.63s; cleanup6.0336s/inclusive124,559.09;
HWM7.972771GiB, CPU123.84935us/tx, reads4303.207943/write417.513466GiB,
scan5.70runs/7.72pages, FPR2.3013%, routing10.855777bpe excluding fences.
Zero errors/bottom rewrites; twelve missing historical input logs disclosed.
Versusv7 no throughput win(-0.6%), CPU+8.2%, writes3.23x. Independent seeds/
topologies caveat does not erase measured extra work. V8 mixed not launched.

V9 retains full rewrite amplification for admission, removes hypothetical future
repetitions from already-running job pacing. Runtime share uses current scan/
Get physical bytes, successful logical KV write bytes at estimated2x, backlog
and Get service feedback. Estimated write demand is not measured physical
bandwidth; existing required-progress bypass/one-I/O drain remain. Pure policy
test passes incl lightwrites/noGets, heavywrites/Gets/backlog/demand switch.
Next: full51gates+sanitizer/offline guards; actual E and mixed, not just a build.
No benchmarkactive or stoprequest; current source unqualified/unfrozen.
Qualification started19:53:50Z, no engine changes during it. Policy ASan/UBSan
and all33 offline runner/report guards PASS. Runtime headroom archive completed:
sixteen explicit inactive build-storage ELFs compressed on root, all decompressed
SHA-256 matches verified, raw copies /mnt/nvme1/axiom-old-runtime-builds.c0yNh1vg.
archive_runtime_headroom.sh is consumed; do not rerun. Rootfree1.596GB, evidence/
sources/frozen benchmarks unchanged. Exact archived v8 predecessor verifier PASS.

Bounded follow-on: same-tier coalescing could remove one persistent penultimate
cursor (two ~650M siblings) instead of repeatedly absorbing tiny upper arrivals.
Exact-provenance relocation supports same-level insertion then selected-value
removal, but CompactRuns currently counts/reset whole source levels. Requires
explicit selected-values retirement, unchanged sibling routes, claims, output
slot/capacity and crash/reader/memory validation. Not implemented in v9; first
measure the isolated confirmed runtime correction. This is not a claim that
the current whole-level-reset representation is an algorithmic requirement.

2026-09-24T19:35Z — v8 runtime feedback flaw isolated; do not spend a v8 M1.
Secondpressure-fundedfold193.527GBpayload,6.28MBpeakoutstanding,251783waits
and1037.074summedproducer-seconds,terminalshare0,requiredsamples0. No Gets;
foregroundwrites~1MB/s. Actualmodel repeatsadmission's hypothetical repeated
rewriteamplification inside execution, so a runningjob can be starved by its
OWN assumed future repetitions without real point/writepressure. CurrentE
fullaverage~126K/s, onlymodestpayoff; no acceptedoverallperformancewin.
Next boundedfix: retain fullpricedamortization admission, but executionshare
uses currentforegroundscan/Gettraffic, actualwritepipelinepressure and direct
writecost/servicefeedback; not target.work_pages/target.incoming_pages. Add a
regression where E-like lightwrites prohibit a hypothetical repeat but allow
the already-admitted job to finish at highshare. HeavyGet/write/backlog and
requiredprogresschecks remain. ValidatefullE+mixed aftercorrecting.
RunningE ia_r_r2l/native2885566 NOT stopped/edited. ReplacedONLYagent-owned
futurecoordinator o7c8mppm PID2883477/start68605137 byexactpidfd/cgroupguard
19:35:01Z; retargeting.jsonreceipt; statusRETARGETED. No benchmarkstoprequest.
Newreporter umk0cl19 unitstatic-pressure-report-umk0cl19 automaticallyfinishes
andreportsexactv8 E, withnomixedlaunch. FinishEbeforeengineedits/builds; parent
openandnextv9implement/qualify/E+mixedmustactuallyexecute, notjustproposal.

2026-09-24T19:19Z — v8 first actual pressure-funded resident rewrite FIRED.
Exactia_r_r2l/native2885566 remainsactive. Load3,673,560/s1361.08s,virtually
v7's3,679,720/s. E28,518,447/200M at280s,101,851.60tx/s cumulative,
97,948.68recent60s. Opening ordinaryfolds source1cost6,203,306pages7removed,
source2cost46,561,970pages6removed; payload191,855,718,400byteslattercompleted.
Quiet45sinterval19:15:57–19:16:42:5.000runs/7.247pages,144.3K/s,zero
compactionIO/errors. T0empty,T1single3,958,378keys,T2empty,T3two,T4two.
The planner cannot fold that soleT1 across emptyT2: CanGrowYoungResident(grouped)
requiresnonemptysource, PlanGrouped also rejects emptylast/Q<2. Current policy
waited forsecondshallowarrival/promotion. At~280s newT2single enteredpressure-
fundedresidentfold:46,932,030totalread/writepages1removed;write984870B/s,
repeatcost249706721B/s, scans90366.65/s. No bottom rewrite. Nowmeasureactual
payoff after this costlymerge plus mixedcounterbalance beforeacceptance. Empty
trailing source edge is a concrete remaining representation/planner restriction,
not an inherent algorithmic constraint; preservefornextactionif evidencewarrants.
No activecode/buildchangeorstop; continuationo7c8mppmqueuesM1afterverifiedE.

2026-09-24T18:50Z — v8 FULL5B/E200M launched, qualification PASS.
Native sanro1fw exit0/PASS18:50:21Z, restoredpermissions18:50:20Z; load10M
7,054,240/s,E20M201,911/s99.0533s,cleanup1.01426s. No performancewinclaim;
small client-finishing tail lowered cumulative rate. Active successor root
/home/ubuntu/axiom-pressure-e-5b.20260924.ia_r_r2l, unitstatic-pressure-e-5b-ia-r-r2l,
samefrozenSHA6ffe5db2...837fa. Continuationo7c8mppm FULL_RUNNING18:50:30.274305Z.
M1qualification/fullqueuedafterEreport; no sourcechanges/builds/control/stop.
Parent OPEN: need actual scan fan-in/readbytes, expensive-growth admission,
mixed protection, cleanup/CPU/RSS/routing/FPR against existing controls.

2026-09-24T18:47Z — v8 all51 rebuilt gates PASS192.87s, unchanged sources.
LAUNCHED18:47:30Z native sanro1fw runner2883474/ticks68605135;
unitstatic-pressure-e-qualify-sanro1fw; frozenSHA
6ffe5db2b818306c5e7cc4978e4b2ef21f8c7e001c4ea9ab5e23613dfcd837fa.
Continuationo7c8mppm NATIVE_E_QUALIFICATION18:47:29.665959Z; unit
static-pressure-followup-o7c8mppm. Native process notyetstarted at18:47:45Z,
ordinary guardedsetup. Followup freezes identicalbinary across E/M1 trials.
rolling_sizing127.57s, allninecrashcases53.27s; focused5/5 previouslyPASS.
Policy ASan/UBSan PASS; all33 offline runner/report tests PASS; gitdiffcheckPASS.
Launch pressure_endpoint.py --launch now: completed exactv7 l8q1ecpy predecessor,
nativeE10M/20M -> fresh5B/E200M -> nativeM110M/20M -> fresh5B/M1-1B.
No benchmark result yet, no newcontrol/stop; parent OPEN. Running optional jobs
are conservatively promoted to full I/O share whenever another required merge
is active, because shared range workers cannot be preempted mid-partition.
Telemetry reports these samples; this may limit pressure-control effectiveness
under mixed writes and must be evaluated, not presented as perfect bandwidth
isolation. Metadata/scratch I/O still ungated. Preserve existing memory limits.

2026-09-24T18:42Z — v8 foreground-pressure implementation, full qualification running.
No benchmark active. Focused5/5 gates PASS130.29s: rolling_sizing115.70s,
grouped13.96s, policy/accounting/optional-I/O concurrency PASS. Original
geometric fixtures now isolate selected jobs from newly legal scan-only folds;
all original bottom/capacity/model/lease/recovery assertions retained. Added
actual subfraction fresh-resident growth, full stable-destination exclusion,
successful Put operation/byte attribution and out-of-order sampler rejection.
51 rebuilt gates running via qualify.py --revision v8; no engine edits until
its unchanged-source validation completes. Offline17 endpoint guards PASS.

Current scan savings may justify above-bottom fresh-resident rewrites beyond
nominal batching, but only if greater than Get bytes/s plus foreground write
bytes/s * complete(read+write)/incoming amplification. Geometrically bounded
existing jobs retain their old admission; all optional jobs get current I/O
share feedback. Fixed128 cacheline-separated per-database writer counters use
existing writer hazard ordinals (8KiB, no per-entry state/new client cap).
Prequeue gate bounds optional outstanding payload bytes to a fraction of its
existing registered cursor/writer workspace; one I/O always makes progress.
Required reads/flushes/merges bypass it, completions only release, and required
space dependencies promote an admitted job to full share. No foreground queue
gate, sleeping shared completion worker, new payload buffer, timer credits,
bottom-mass relaxation, live TRL access or persistent format change. Feedback
sampling200ms; metadata/scratch I/O is not covered by the payload gate. Existing
ScanMergeAdmission scratch-write starvation safeguard remains unchanged.

New pressure_endpoint.py (offline tested) sequences native10M/E20M -> fresh5B/
E200M -> native10M/M1-20M -> fresh5B/M1-1B and reports, one frozen binary with
exact completed predecessor/permissions/device/settings guards. Not launched
yet; first predecessor exact v7 l8q1ecpy SHA12dd61d4...f42f00. Reuse v7 E andv5
M1 existing controls; no statistical/isolated grouping win claimed. Rootfree
1.39GB after losslessly gzipping36 explicit inactive ELF binaries onroot, each
decompressed SHA validated; raw backups /mnt/nvme1/axiom-old-pressure-builds.OofvTop8.
No source/results/logs deleted. Parent OPEN; next finishqualification/sanitizers,
freeze and actually launch/monitor both representative arms, then evaluate.

2026-09-24T18:10Z — v7 E complete/PASS, no grouped execution.
l8q1ecpy exited0/validated18:09:18Z; permissionrestore18:09:15Z;
qagc2zdr continuation COMPLETE18:09:32Z; bothservicesinactive, no stop.
E125804tx/s1589.77s,cleanup6.94442s,inclusive125257.214123; load3679720/s.
HWM7.868984GiB,CPU114.4635us/tx,read4271.961918GiB/write129.075645GiB.
Scan5.73runs/7.93pages; errors0; FPR2.3010%,routing10.796162bpe exclfences,
K37/38global38. All native/derived manifestsPASS.13optionalclaims but zero
first-source-tier<source-tier; do not credit unexercised grouping.9historical
input log gaps disclosed; final geometry matches routes.
Active configuration has general IoScheduler OFF. Enabled ScanMergeAdmission
throttles foreground scans in response to slow merge scratch writes. Neither
is the needed optional-background feedback for rising Gets/writes. Any new
gate must leave required merges/flushes unblocked, including promoting an
already-admitted optional merge if writers need its claimed tiers released.
Next executable: finish bounded admission/issue design and implement; no
v7M1 replay before fixing this known gap. Frozen E results remain onroot.

2026-09-24T18:01Z — next candidate: dynamic scan/Get/write pressure balance.
User: sufficient scan pressure with little competing I/O should allow expensive
merges; point queries/writes must counterbalance them dynamically in mixed load.
v7 E still active l8q1ecpy/native2790732:135.635M/200M,125.588K cumulative,
135.698K recent60s at1080s. No stop or engine edits; finish/validate first.
Observed remaining cost: six-run interval6.000runs/8.283pages per scan~126Ktx/s,
zero compaction I/O, versus historical E3.96runs/5.94pages/169.158K full average.
Grouped native path not exercised; no causal grouping win. Five-run intervals
are~135K. Current hard batch eligibility can block scan-beneficial coalescing;
ScanFoldPolicy::Sample contains Get/scan operation/device bytes, not write
demand. IdleFoldEligible excludes currently active flush/merge but does not
protect against write demand arriving after optional admission.
Next discriminating check: trace actual compaction I/O issue/completion/pacing
and existing pipeline-pressure inputs, then add the missing feedback at the
right owner. No new profile/control needed to establish these code-level gaps.
Candidate must price all input+resident bytes, relax optional upper-tier batching
only with sufficient current foreground scan benefit, counterbalance Gets and
write/flush demand, and adjust already-running optional work on demand changes.
Do not count the optional merge's own I/O as foreground demand or recreate a
credit-reset/history gate. Keep required write-drain progress and bottom mass
protection, fixed destination capacity, complete ownership/recovery, bounded
routing/reader memory. Test scan-only, mixed, point/write transitions, no-writes,
required-vs-optional progress, and accounting. Then representative E plus mixed
against existing controls with cleanup/resources; no isolated speedup claims.
Supersedes merely launching v7 M1 next; no such launcher/queue exists.

2026-09-24T17:45Z — v7 E in progress, NOT a demonstrated grouped-path speedup.
Load complete3,679,720/s1358.8s. E12,678,203/200M at140s=90,558.59tx/s,
135,206.38recent60s. Opening two ordinary single-tier folds emptied tier1/tier2
and grew young penultimate346.193M->699.549M; other penultimate650.577M and
both bottom runs1383.378M/2264.597M untouched. Completed topology at~60s five
disk runs including one L0. Three missing historical native input logs disclosed;
final routing counts still required. No multi-tier grouped claim occurred yet.
Realized load-end topology (7tier1,7tier2) differs fromv6; avoid attributing an
eventual E gain to unexercised code. Full E only inserts~10M records, possibly
too little to requalify a deep grouped batch after ordinary startup coalescing.
Finish current full E/cleanup/report; then choose next representative action
within authorized evaluation (write-heavier M1 can exercise grouping), not a
new control campaign. No stop request or engine changes during measurement.

2026-09-24T17:19Z — v7 full5B/E200M successor launched automatically.
Native qualification dgo22z8w PASS: load7,573,150/s,E268,155tx/s74.5838s,
cleanup0.951058s. Not representative5B performance. Continuationqagc2zdr now
FULL_RUNNING17:18:54.616356Z, root /home/ubuntu/axiom-grouped-e-5b.20260924.l8q1ecpy,
unitstatic-grouped-5b-l8q1ecpy, same frozen qualifiedSHA12dd61d4...f42f00.
Monitor load then actual grouped source claims/scan fan-in/E rate/resource
cost/FPR/cleanup. No new control or stop authority. Parent OPEN.

2026-09-24T17:17Z — v7 detached native qualification actually launched.
dgo22z8w root /home/ubuntu/axiom-grouped-e-qualify.20260924.dgo22z8w,
unitstatic-grouped-qualify-dgo22z8w, started17:16:24Z, runner2789277/ticks68058572.
qagc2zdr continuation PID2789280/NATIVE_QUALIFICATION automatically schedules
the frozen full5B/E200M successor/report only after verified successful exit.
Same binary12dd61d44f984bc38632be70e5e8633e6fe8a11ff6239eefb6736883f8f42f00.
No stop request applies. Setup is ordinary, native pending at17:16:40Z. Monitor
through representative result; parent not complete at launch. Root1.153GBfree.

2026-09-24T17:16Z — v7 all50 rebuilt gates PASS,209.33s total; sources unchanged.
Growth group121.01s; all nine recovery cases52.89s. Grouped gate13.92s. Existing
per-case progress checks and180s test deadlines unchanged; all original tests
still run. Policy ASan/UBSan PASS and28 offline runner/report/identity tests PASS.
Qualified artifact set qualified-v7-attempt2; binary
12dd61d44f984bc38632be70e5e8633e6fe8a11ff6239eefb6736883f8f42f00.
Launch grouped_endpoint.py: completed v6 exact predecessor4e23zmth, native10M/
E20M qualification -> identical frozen binary fresh5B/E200M -> verified report.
No active source changes during measurement, new control or stop authority.
No representative v7 performance result yet. Parent remains OPEN.

2026-09-24T17:12Z — v7 qualification attempt1:48/49 PASS, rolling_sizing timeout.
The existing aggregate took179.25s under v6 and hit180.01s here while completing
its many recovery fixtures (no assertion/engine error reported). New grouped
engine gate passed14.02s. Split the SAME old assertions/fixtures into growth
and nine crash-recovery cases as two registered tests; preserve the existing
20s per-case progress checks and180s per-registered-test timeout. Nothing omitted
or relaxed in correctness/resource expectations. V7 attempt2 requires all50
gates: original44+rolling_bottom/no_carry/run_generation+both rolling_sizing
groups+grouped_scan_fold. Policy ASan/UBSan PASS; all28 offline tests PASS.

2026-09-24T17:05Z — grouped scan coalescing v7 implemented; qualification next.

Focused scan policy + real grouped engine gates PASS (2/2,13.96s). New real
test consumed2 and3 complete source tiers, including an empty intervening tier;
checked busy-tier exclusion, point-only exclusion, both run-rank orderings,
overwrite Get/Scan model, old-reader publication/ownership, unchanged destination
value window/run count, untouched bottom/older sibling, 8MiB test route gate,
reopen and crash-before-registration/after-registration/stream-finish recovery.
Full original48+new1 gates and native E qualification remain required.

Scheduler now offers complete non-L0 source ranges into the next tier's young
resident alongside ordinary single-tier plans. All intervening tiers are
reserved together (even empty ones); every physical cohort and immutable
metadata image is revalidated before mutation. Source levels flow through the
existing streaming route pipeline/one-bit unique-level union budget. All reader
cursors share min(source_fanout,lowest_source_runs+1) ordinary cursor allowances.
No live .trl dependency, new persistent format, bottom rewrite, or destination
capacity increase. Full destinations' stable-value+grouped fusion is deliberately
not enabled; open L0 retains its existing generation-close owner.

Grouped admission: Q>=2 populated source tiers; incoming I>=ceil(R/(k*Q)),
R=selected resident pages,k=destination's existing fanout. Complete read+write
upper bound2*(I+R) competes by actual removed runs under existing foreground
scan/point byte pressure and service/CPU gates. Empty tiers buy no allowance.
Work per eliminated source tier <=2*(k+1)*I. Single-tier batching and independent
bottom-mass guards are unchanged. This is a candidate, NOT an E performance win.
Native target remains fresh5B+E200M,16/96,608MiB,64KiBfloor,sharingON,WALoff,.025;
reuse completed v6 E as predecessor/baseline, no transferred stop authorization.
Root headroom recovered losslessly from10 inactive old binaries, with verified
gzip on EBS and raw backup in /mnt/nvme1/axiom-old-v7-builds.z9gcDjz1. No results
or logs removed. Root free1.21GB; preserve native/frozen evidence on root.

2026-09-24T16:44Z — v6 E completed; user proposes multi-tier candidate groups.

4e23zmth native exit0/validationPASS16:36:06Z; continuationv1nguxr9 COMPLETE
16:36:16Z, bothinactive/MainPID0. Load3,584,090/s; E200M115,837tx/s,
1726.57s; cleanup7.91707s; includingcleanup115,307.864474tx/s. HWM7.947659GiB,
CPU116.377850us/tx, read4635.060192GiB/write29.932724GiB. Scan6.46runs/8.8pages,
zeroerrors, FPR2.3008%,routing10.912892bpe exclfences,K37/38/global38. Complete
native/derived manifests inrootRESULTS.md. V6 is31.5% below historical169,158E,
not a solved E result.
v5 only has a stopped prefix; near141M v6 took1200s vs1280s, not a full paired
trial. All evidence preserved, no active benchmark or transferred stop authority.

User's next hypothesis is broader than the remaining L0 single-source guard:
the planner should consider multiple upper tiers as one input group into a
deeper destination. Actual final disk tiers: T0=.204M;T1=7.327M;T2=81.284M;
T3=638.833M+644.064M;T4=1382.788M+2255.502M. Absorbing T0/T1/T2 into youngT3
would read~732.879M input records and remove3diskruns, with T4 untouched and
all tier capacities unchanged. This hypothetical is NOT yet implemented or
eligible under the current single-edge sizing/batching predicates.

Observed restrictions: ScanFoldPolicy ranks immediate removed-runs/full-I/O;
PlanScanFolds only offers one adjacent source tier. Exact carry can already
consume2source tiers but only special full/K-1 load cohorts. Source/route
retirement internally uses a vector, so generalization can reuse bounded
streaming exact provenance, not a tree rebuild/new route representation.
Do not merely change score weights or relax all batching (v4failed). Need a
candidate/claim model for complete contiguous sources, optional resident cost,
recency and every involved tier. Compare complete work/remaining topology, keep
point-pressure/interference/required-progress semantics, unique-level one-bit
budget and fixed read workspace, test stale claims and every recovery boundary.
No post-v6 engine changes yet. Next implementation priority is this grouped
coalescing path; L0 guard remains recorded, not independently patched/launched.

2026-09-24T16:21Z — v6 E continuing; live evidence, not final acceptance.
Exact4e23zmth/native2679070 remains active; no stop request applies. Load
3,584,090/s. E98,876,730/200M at830s=119,128.59tx/s average. The v6 singleton
path DID execute: tier1 inputs1 grew tier2 resident41 (2,565,024resident pages,
337,986incoming), after L0 grew tier1. Topology reached0,0,1,2,2, recent E
rose134K/s, then subsequent flushes restored6/7 runs. No bottom rewrite.

Remaining observed restriction to assess after the frozen run: L0 close planning
still requires >=2 physical on-disk runs and its independent filled-slot minimum
BEFORE considering a resident input. A one-run L0 plus a growable tier1 resident
is therefore excluded despite positive final run reduction; current topology
1,1,1,2,2 and no active compaction illustrates the case. Confirm byte batching,
active-generation ownership and actual configured minimum before changing it.
No engine/helper/config changes while this measured arm is running. Preserve
v6 complete throughput/cleanup/resources first; parent remains OPEN. Do not call
the early count-guard result either a full-run win or complete E-gap resolution.

2026-09-24T15:43Z — full5B E replacement actually launched.
Qualification mbvvuvll validationPASS/exit0 at15:42:45Z,20ME307,755tx/s,
64.9867s,cleanup0.954081s (not5B performance evidence). Full successor
/home/ubuntu/axiom-singleton-e-5b.20260924.4e23zmth,
unit axiom-ycsb-eval-static-singleton-5b-4e23zmth.service, started15:42:48Z,
runner2678745/ticks67497005, native pending standard prep. Exact frozen
SHA e26ac66d9377dc22a65a4a3ac57c058686380fc46e531891f59136f8e8b08e02.
Continuation v1nguxr9/PID2677376 FULL_RUNNING, auto-report after cleanup.
Same16/96,608MiB,64KiBfloor,sharingON,WALoff,FPR.025,fresh5B+200ME.
No stop authority, new control or mid-run source/config change. Monitor through
representative result and all resource/correctness/geometry checks. Parent OPEN.

2026-09-24T15:41Z — v6 qualified; native E replacement launched.

qualified-v6-attempt3 passed all48 rebuilt engine gates (182.15s total) with
unchanged engine/test source fingerprint. No timeout increase. Policy sanitizer
ASan/UBSan passed;20 offline runner/identity guards passed. The stable-resident
fixture now initializes its routing partition for the selected-value growth
path, so a temporary route-preparation decline does not redirect it to a
different legal coalescing job. Complete content, memory, publication, reopen
and crash assertions remain. Test isolation does not constrain future run count.

Frozen binary SHA e26ac66d9377dc22a65a4a3ac57c058686380fc46e531891f59136f8e8b08e02.
Native qualification root /home/ubuntu/axiom-singleton-e-qualify.20260924.mbvvuvll,
unit axiom-ycsb-eval-static-singleton-qualify-mbvvuvll.service,
started15:40:28Z, runner2677373/ticks67482937. Continuation
/home/ubuntu/axiom-singleton-e-followup.20260924.v1nguxr9,
unit axiom-ycsb-eval-static-singleton-followup-v1nguxr9.service, PID2677376,
automatically advances successful10M+20ME to fresh5B+200ME sharingON/report.
Same16/96,608MiB,64KiBfloor,WALoff,FPR.025; no new control or stop authority.
Verify and monitor the actual native/full successor through cleanup and resource/
geometry/FPR reporting. No representative v6 performance claim yet. Parent OPEN.

2026-09-24T15:30Z — USER STOPPED E; v6 applied and qualifying.

The user explicitly requested stopping the current run and applying the known
fix immediately. Request bound15:20:29Z to jq20q46r/unitstatic-endpoint-5b-
jq20q46r/MainPID2554740/ticks67087875/native2555085/ticks67094362. Exact guard
stopped it, permission restoration15:20:43Z, all original processes absent.
Continuation2mpsqqj1 HALTED15:20:49Z without retry/successor. This is not an engine
failure and grants no authority to stop any replacement. STOPPED-RESULT.md and
stop-request/verification.env preserve the event. Last complete heartbeat1280s,
140,996,069/200M,110,153.18tx/s average,98,086.05recent60s. No full E/cleanup/FPR
claim. Old sharingON E169,158tx/s remains a historical version comparator.

Applied v6: the planner and claim validation share actual-input counting,
including an absorbed resident; one-source-plus-resident growth is eligible at
the unchanged byte fraction, while plain one-source promotion is not. Removed
hypothetical upstream-growth veto from snapshot AND claim. Complete-input,
recency, metadata identity, route memory, required progress, byte batching and
independent bottom mass guards remain. No TRL representation/recovery change.

New deterministic tests cover singleton fresh/stable growth, no point-only
work, retained subfraction rejection, empty-feeder downstream coalescing,
unchanged deeper data, exact Get/Scan model, old-reader publication, bounded
routing memory, reopen and3 singleton crash boundaries. First48-gate attempt
passed47; rolling_sizing expected an unchanged resting tier after newly legal
downstream work. Fixture now makes the intended growth the cheaper option and
inspects its exact publication while the old-reader lease holds the claim;
stable cases must prove a selected-value transition, not ordinary promotion.
Full rebuild/gates rerun as qualified-v6-attempt2; do not launch before PASS.

Next actual launch: singleton_endpoint.py --launch. It binds the exact stopped
E predecessor, verifies/freeze-preserves partial artifacts, freezes qualified
v6, then launches10Mload+20ME sharingON qualification followed automatically by
fresh5B+200ME and report. Same16/96,608MiB,64KiBfloor,WALoff,FPR.025. No new
control, retry, stop, commit or push. Parent optimization/evaluation remainsOPEN.
Root headroom recovered by lossless root-resident gzip of9 inactive old generated
test binaries; original-content hashes verified, rawredundancy in
/mnt/nvme1/axiom-old-v6-builds.Wm2ZaKo8, receipts axiom-v6-binary-archive onroot
(directory prefix axiom-v6-binary-archive.20260924). No logs/results/source deleted.

2026-09-24T15:14Z — E low-write endpoint exposes remaining scheduling restrictions.

The exact v5 E run jq20q46r remains active, native2555085; continuation2mpsqqj1
will finish/report it. No stop request or mid-run source/config change. Load
completed 5B in1410.98s, 3,543,630 inserts/s. At860s E had95,456,534/200M
operations,110,995.97tx/s average,121,556.28 recent60s. This is a prefix,
not the final result. Recent reads ~2.69GiB/s and ~13.9 process CPU cores;
no recent compaction. Scan windows remain around6–7 runs versus historical
E's3.96 (different loader/fold policy, not an isolated ablation).

Decision record for the next candidate, AFTER this frozen run finishes:

- Observed dependency: a single ~8–10M-record tier1 run cannot grow the
  ~73.8M-record tier2 resident even after reaching its geometric batch size.
  Planning, candidate creation and claim validation each impose a two-SOURCE-
  run minimum; the destination resident is omitted from that count. The
  executor itself permits one upstream input plus one resident and conserves
  the complete source level normally.
- An independent topology veto blocks a tier's optional work whenever its young
  resident could grow from above, even when that upstream growth is not a
  runnable job. The same hypothetical veto is repeated at the claim boundary.
  Remove that ordering artifact; compare actual legal jobs by the existing
  whole-topology foreground pressure/full-cost rule. The bottom mass guard is
  separate and must remain intact.
- Next implementation: count actual merge inputs (including an absorbed
  resident), still require positive run reduction, preserve per-fanout batching
  and full-feeder exception, and remove hypothetical upstream-growth vetoes.
  Do not remove the batch fraction again: v4 already measured its repeated
  large-resident rewrite cost. A plain one-run promotion removes no run and
  remains ineligible. No new route representation or recovery format.
- Verification: deterministic singleton fresh/stable growth, full metadata/
  ownership/recency checks, unchanged deeper files, old-reader publication,
  exact Get/Scan model, route-memory bound, reopen/crash gates; retain point-only
  and subfraction rejection. Then native qualification and representative E
  candidate against this completed v5 result, retaining complete load/cleanup/
  CPU/I/O/RSS/FPR accounting. No gratuitous new control.

This does NOT yet explain all of E's historical gap: two already substantial
penultimate residents plus two bottom residents remain. Do not promise that
removing the singleton restriction alone recovers the old169K E rate. Preserve
v5's verified mixed improvement and all artifacts; the parent task remains open.

14:43Z: E jq20q46r NATIVE LOAD active since14:35:41Z. Native2555085/
ticks67094362,wrapper2555082,runner2554740/ticks67087875,
cpu_io_begin_us1790260541846076. StartupsharingON andall_disk_tiers verified.
At420s1.744118415B/5B,4.152663M/s average; last60s264K/s while required
loadoversizedfoldsource3->4 consumes202,281,930,752plannedinputbytes.
Device~3.01GiB/sread+3.16GiB/swrite,notidle-device stall. RSS3.297GiB.
No E workloadresult yet; samefrozenbinary/config, no stop. Continuefull5B/
200ME/cleanup/report under continuation2mpsqqj1. Noheavyconcurrentwork.

2026-09-24T14:35Z — FULL SAME-BINARY E ON ACTUALLY LAUNCHED.
Root /home/ubuntu/axiom-all-tier-e-5b.20260924.jq20q46r
Unit axiom-ycsb-eval-static-endpoint-5b-jq20q46r.service
Started14:34:37Z; runner2554740/ticks67087875; native pending standard prep.
Exact frozenSHAa2c3795..., fresh5Bload+200ME, sharingON. Settings unchanged:
16load/96run,608MiBpipeline,64KiBprotectedfloor,WALoff,FPR.025,scans1..100.
Continuation2mpsqqj1/PID2553449 FULL_RUNNING14:34:36Z will report after cleanup.
Qualificationoshjxyh_ finished14:34:27Z,exit0/validationPASS/restoredpermissions:
10Mload7,219,960/s;20ME254,925tx/s/78.4545s;cleanup0.968102s. Opening344K/s
was notfinal. Native2553775/ticks67078801,wrapper2553772,begin1790260386236810.
No further code/config/runner changes or heavywork while fullbenchmarkactive.
Monitor40–50s; finishall200M+cleanup+report; compare historicalE with policy/
geometry caveats. Currentrootfree1,156,452,352B. No stop applies to this newrun.

2026-09-24T14:32Z — SAME-BINARY E QUALIFICATION ACTUALLY LAUNCHED.
Root /home/ubuntu/axiom-all-tier-e-qualify.20260924.oshjxyh_
Unit axiom-ycsb-eval-static-endpoint-qualify-oshjxyh-.service
Started14:31:56Z, runner2553446/ticks67071816; native pending normal device prep.
10Mload+20ME, sharingON; exact unchanged SHAa2c3795ba597c2baf7850691b5adeb30ee43c3ee6d6975d61ad918b9381977c8.
Detached /home/ubuntu/axiom-all-tier-e-followup.20260924.2mpsqqj1,
unitaxiom-ycsb-eval-static-endpoint-followup-2mpsqqj1.service, MainPID2553449.
It advances successful native qualification to fresh5B+E200M ON, then reports;
no control, retry, stop, or engine build/change. Native short result is not5B
performance evidence. endpoint.py/report_endpoint.py/test_endpoint.py preserve
existing raw/predecessor/permission/hash/config/count/memory guards;16 offline
runner/report checksPASS and git diff--checkPASS before launch. SourceE/F
environment files are byte-identical. ExistingM1 results fullypreserved before
rawscratchreuse. Fiveinactiveoldgeneratedtestbinaries losslesslygzip-preserved
onroot with hashes and rawbackup /mnt/nvme1/axiom-old-endpoint-builds.nf1udobq;
receipt under /home/ubuntu/axiom-endpoint-binary-archive.20260924.*. No source/
result/log deletion. Rootfree1,158,602,752B afterarchive. Do notrerunarchive.
Monitor40–50s throughfull successor/cleanup/report; read qualification
next-run.json and continuationstatus for exact full identity. No stop applies.

2026-09-24T14:24Z — V5 ALL-TIER GROWTH FULL MIXED RESULT: PASS.

Exact run fk6gz73v and continuation dGchMfa2 are inactive/success. Native exit0,
permissions restored, all native/count/memory/geometry/manifests verified;
automatic report COMPLETE14:22:50Z. Frozen SHAa2c3795... unchanged. No stop.
Fresh5Bload3,551,300/s (1407.93s); exact1Bmixed489,123tx/s (2044.47s),
cleanup8.37397s, includingcleanup487,129.082684tx/s. Versus v3ONfnbe6thc:
mixed+13.53%, includingcleanup+13.40%; total load+mixed+cleanup3460.77397s
versus3723.47862s. Load-0.87%, cleanup+1.73535s are included, not hidden.
MixedCPU39.38537us/tx vs41.75995 (-5.69%); reads4715.327431GiB vs5447.298103,
writes363.646072GiB vs529.512478 (-31.3%). HWM8.147221GiB vs8.246166.
Scan8.28runs/10.67pages vs10.37/12.56; ~50.5rows in both; zero scan/DB/decode
errors. READavg179.53us/p99665.09; SCANavg854us/p994820.99. No mixed bottom
rewrite; largest mixed planned input24.265GiB. Upperresidentclaims189 and21
idle folds; no mixed penultimateclaims. Required load penultimateclaims5.
FPR2.3347% unchanged; nonL0effectiveK[37,38],global38. Routing10.933843bpe
excludingfences vs10.773706 (+0.160137); fullRSSlower. Final all-tier populations
match routing. Two historical missing logged inputs explicitly disclosed.
All1201 emitted transient profiles checked/no violations; no unobserved-peak
claim. Single independent-seed trial: accept as a representative improvement,
not a statistical/general-workload claim. Parent evaluation remains OPEN.

Next executable action: qualify and run SAME frozen binary on fresh5B + E200M,
sharingON/16load96run/608MiB/64KiBfloor/WALoff/FPR.025 unchanged. Question:
does all-tier accumulation retain effective scan coalescing with only5% inserts,
versus mixed's much larger write traffic? No new control or engine change.
Reuse prior E evidence only as a historical version comparison, not a matched
all-tier ablation. Preserve exact completed fk6gz73v as raw-device predecessor;
do not reuse old stopped E-off identity or stop authorization. Need slight root
headroom recovery before launch; only lossless inactive-artifact preservation.

14:07Z: V5 ON past halfway. At1080smixed~527.070M/1B,488,028tx/savg,
446,652recent60s; latestscanwindow7.697runs/9.993totalpages/7.419devicepages,
50.489rows,zeroerrors,currentRSS7.701GiB. VmHWM8,452,912KiB at14:05Z.
Aroundhalfway a13.021GB-inputupperresidentfold(source1->2)completed7.04s,
thenordinaryoptional2-run tier2 promotioninput26,052,780,032B completed12.18s
into bucket50/tier3. Neither is a bottomrewrite. Completedtopology sample
1,1,1,3,2 nowshowsa thirdpenultimate resident. That nextgrowthtransition must
remain included in the remaining workload. No finalacceptance; same2491068/
a2c3795.../dGchMfa2. Finish1B+cleanup+automaticreport; no source/configchange.

13:57Z: fk6gz73v V5 ON remains healthy and active. At510smixed estimated
255.781M/1B,501,532tx/savg/486,363recent60s; currentRSS7.739GiB. At13:55Z
nativeVmHWM8,268,048KiB (~7.885GiB). Recent scanwindows~7.2–8.2runs,
~50.5returnedrows,zeroerrors. Upper growth now demonstrably commits from
source0->destination1 AND source1->destination2. LatestL0growth folds~45Kpages
into~201Kpage resident,ref-tier2; no deeper rewrite. This remains provisional;
do not substitute prefixes for final result. Rootfree1,099,100,160B, logs safe.
Same native2491068/frozenSHAa2c3795.../dGchMfa2 continuation. No stop or source/
config change. Finishall1B+cleanup+automaticreport and evaluate whole-run work.

13:49Z: V5 fk6gz73v LOAD COMPLETE, MIXED ACTIVE. Exact5Bload1407.93s,
3,551,300inserts/s versusv3ON3,582,560 (-0.87%,singletrial). Mixedstarted
~13:48:24Z; first10s~2.646M/1B at264,592tx/s is an estimated opening prefix.
Real new upper growth already claimed AND committed:source-tier1/destination2,
fourinputs1,023,676pages intoresident40/1,703,387pages,out41,reference-tier3,
optional1,stable-value0,existingwindow8,bottomuntouched. This verifies activation,
not sustained performance. Last30s scan9.426runs/11.393totalpages/8.690device
pages,50.450rows,zeroerrors,partlyoverlapsloadtail. Same native2491068/frozenSHA
a2c3795...,sharingON608MiB+64KiBfloor. Queue dGchMfa2 FULL_RUNNING; automatic
final report stillpending. Finishall1B+cleanup and comparefanin/maintenance/
CPU/memory/FPR to v3/v4 beforeacceptance. No stop/source/config/control change.

13:34Z: fk6gz73v same native2491068, LOAD still active. At520s2.084620504B/5B,
4.008886M/s average,4.332652M/s recent. Existing load oversized-resident
correction consumed202,381,422,592 planned input bytes near1.745B; it committed
at~13:32:05Z. Low insertion interval had~2.7GiB/s reads/2.8GiB/s writes, not an
idle-device interval. This was required load work, not the new scan policy.
CurrentRSS3.591GiB. No full load/mixed result yet; same frozen ON configuration,
queue dGchMfa2 FULL_RUNNING. Continue load, all1B mixed, cleanup and final report.

13:25Z: fk6gz73v NATIVE LOAD ACTIVE, started13:24:56Z.
Runner2490839/ticks66663381; native2491068/ticks66669867; wrapper2491065;
unitstarted13:23:52Z;cpu_io_begin_us1790256296886767. Startup confirms sharingON
and growth_scope=all_disk_tiers. First10s72.563M/5B (7.256M/s), only an opening
prefix. Same finalSHAa2c3795..., no source/config change or stop request. Queue
dGchMfa2 continues full run/report. Monitor load then all1B mixed/cleanup.

2026-09-24T13:24Z: FULL V5 ON ACTUALLY LAUNCHED by dGchMfa2 continuation.
Root /home/ubuntu/axiom-relative-sizing-5b-on.20260924.fk6gz73v
Unit axiom-ycsb-eval-static-sizing-5b-fk6gz73v.service
Frozen SHAa2c3795ba597c2baf7850691b5adeb30ee43c3ee6d6975d61ad918b9381977c8.
Fresh5B+1Bmixed ON;16load/96run,608MiB pipeline,64KiB obligatory cache,
WALoff,FPR.025 unchanged. Queue dGchMfa2 FULL_RUNNING at13:23:52Z; native
load pending during standard device preparation. Read tracked-service.status
for full runner/native PID and tick identity; no stop request applies.
Qualification3u6yf1yi PASS/exit0/restoredpermissions at13:23:51Z:10Mload
7,604,460/s,20Mmixed723,109tx/s,27.6583s,cleanup1.37904s. Not5Bperformance.
The same detached queue reports the full successor after cleanup. Do not run
finish.py concurrently, change source/config, profile heavily or start another
storage job. Continue40–50s monitoring through full results/resources/FPR.

2026-09-24T13:23Z: V5 ON native qualification ACTUALLY LAUNCHED.
Root /home/ubuntu/axiom-relative-sizing-qualify-on.20260924.3u6yf1yi
Unit axiom-ycsb-eval-static-sizing-qualify-3u6yf1yi.service
Started13:22:11Z; runner2489905/ticks66653274; native pending during normal
device preparation. 10Mload+20Mmixed, sharingON, final SHAa2c3795ba597c2baf7850691b5adeb30ee43c3ee6d6975d61ad918b9381977c8.
Detached continuation /home/ubuntu/axiom-all-tier-followup.20260924.dGchMfa2,
unit axiom-ycsb-eval-static-sizing-all-tier-followup-dgchmfa2.service,
MainPID2490089. It verifies this exact native qualification, launches fresh
5B+1B ON with the identical frozen binary/settings, then reports automatically.
No new control, retry, stop or concurrent heavy work. Monitor40–50s; record
the full successor identity from qualification next-run.json/queue status.
Parent optimization remains open; this short validation is not performance
evidence. The code and benchmark settings are frozen through full completion.

2026-09-24T13:22Z: FINAL V5 QUALIFIED, ready for native validation/full run.
48/48 rebuilt engine gates PASS in139.49s with unchanged source fingerprints:
qualified-v5-attempt2-{build,gates}.log and qualified-v5-attempt2-sources.json.
Final SHA a2c3795ba597c2baf7850691b5adeb30ee43c3ee6d6975d61ad918b9381977c8.
The earlier 48/48 suite (143.02s) is preserved separately. Final code cleans
metadata/selected-value transitions before releasing tier claims, preventing
stale cleanup or transition-state collision on a subsequent owner. Point,
scan, leases, upper/L0 growth, route-bound, reopen and crash gates pass.
ASan/UBSan policy gate PASS, 16 offline queue/report + 9 parser checks PASS.
No performance benchmark yet. Launch native10M+20M ON, then identical binary
fresh5B+1Bmixed ON via coalescing_followup.py. Frozen predecessor is7ly_i_ar;
primary performance reference remains v3ONfnbe6thc, not a new control.
Verified root free1,225,519,104B after lossless old-test-binary compression;
all source/results/logs remain on root. No scope/stop/commit changes.

2026-09-24T13:16Z: V5 ALL-TIER GROWTH implemented, validation in progress.
User explicitly clarified growth should be permitted at any tier. It is now
available on every disk edge, including an optionally closed complete L0
generation feeding tier 1. Each young resident is sized against the largest
actual run in the NEXT tier. Optional promotion cannot bypass an available
small-resident growth edge. Partial resident rewrites batch at the destination
fanout fraction; full feeders retain their exception. Foreground scan/Get byte
pressure and full incoming+resident read/write pricing remain mandatory.
Ordinary upper-tier capacity/load scheduling is unchanged. Required penultimate
progress and the bottom mass guard remain separate. A full routing window
requires existing physical generation headroom; no added route bits.
L0-close ranking includes its prospective resident, with a per-pending-job
resident-page bound. A memory-fused L0 promotion may take its ordinary cheaper
path; it never waits for disk completion merely to get the new optimization.
Selected-value transition state is now a metadata-lock-protected run-sized
map, so independent edges cannot overwrite one global transition record.
Focused native tests PASS (3/3, 94.85s): fresh/stable upper growth, first disk
tier growth (real source-tier=0 claim), old-reader publication/reclamation,
unchanged deeper files, precise Get/Scan/model agreement, 8 MiB routing bound,
reopen and upper crash boundaries. First attempt's fixture file-check bug and
log are preserved; corrected helper inspects all four reference-tier slots.
16 runner/report guards and 9 parser guards PASS. Full rebuilt 48-gate suite
running (qualified-v5-*). Before freeze, tighten unclaim ordering so transition
cleanup completes while the source/destination claim is still owned; then
requalify that final binary. No native benchmark active and no performance win
claimed. Next launch: fresh5B+1Bmixed sharing ON, predecessor completed v4
7ly_i_ar, primary comparison v3 ON fnbe6thc (430,813 tx/s). No new control.
Root headroom: four old generated ASan test binaries losslessly gzip-archived
on root with verified decompressed hashes and redundant raw NVMe backups;
no source/results/logs removed. Receipt under axiom-build-binary-archive.*.

2026-09-24T12:50Z: V4 ON COMPLETE/PASS, not a performance win.
Root /home/ubuntu/axiom-relative-sizing-5b-on.20260924.7ly_i_ar; native exit 0,
GuGaJRkg continuation COMPLETE at 12:45:16Z. No benchmark remains active.
Exact 5B load 3,460,210 inserts/s; exact 1B mixed 427,007 tx/s; cleanup
15.551s; mixed including cleanup 424,190.57 tx/s. Versus v3 ON fnbe6thc:
430,813 tx/s, 6.63862s cleanup, 429,584.89 tx/s including cleanup.
Scan fan-in 10.37 -> 8.36 and pages/scan 12.56 -> 10.45, but mixed CPU
41.75995 -> 48.95079 us/tx and device writes 529.512 -> 1091.700 GiB;
reads 5447.298 -> 5314.994 GiB. HWM 8.193047 GiB; FPR 2.3347%, routing
10.753606 bits/physical entry excluding fences. Zero scan/DB/decode errors;
final geometry/routing counts and all report manifests verified by reporter.
No mixed bottom rewrite. Primary conclusion: exposing tiny partial feeders
restores most scan fan-in but repeatedly rewrites a much larger young resident;
the resulting maintenance cost offsets scan-read savings. This is one trial,
not evidence that the 0.88% throughput difference is statistically significant.
Parent objective remains OPEN. Next discriminating check: trace actual claim
sizes and the existing destination-fold ownership path to determine whether
small runs can grow cheaply one tier higher, batching expensive deeper folds
while retaining low scan fan-in. No new control, stop, or commit authorized.

Historical running updates below:

12:33Z:1640s mixed,~709.954M/1B,432,899avg/421,319recenttx/s. Recent scan
8.302runs/10.338totalpages/7.667devicepages,zeroerrors. Latestoptional2-run
growth resident7,007,962pages/incoming223,118pages (~3.18%),bottomuntouched.
CurrentRSS7.928GiB. Source/native/queue unchanged. No final result; throughput
remains nearv3ON despite lowerfan-in, so report full extra maintenance cost.

12:26Z v4 ON halfway:1210s,~522.835M/1B,432,095tx/savg,427,001recent.
CurrentRSS8.100GiB;60s20.48CPUcores/read2456MiB/s/write640MiB/s duringfolds.
Scanwindow8.200runs/10.272totalpages/7.629devicepages,50.488rows,zeroerrors.
At960savg432,354/recent481,280; at1030avg430,159/recent427,685. Do not select
bestwindow as result. Lower scan fan-in is observed, full throughput presently
nearv3ON430,813; more smaller folds incur extra maintenance, whose complete
CPU/I/O/cleanup cost remains to be evaluated. Stilltwo load-onlydepthappends,
no mixedbottomrewrite. Continue same native2370291, GuGaJRkg auto-report queue.

12:15Z v4 ON7ly_i_ar still running, native2370291. User asked whether this is
sharingON: reverified startup page_cache_share_pipeline=1/floor65536; yes,
elastic borrowing from608MiB pipeline, not a64KiB-only cache. At540smixed
~225.661M/1B,417,890tx/savg,462,075recent. Latest60s8.049runs/10.169totalpages/
7.585devicepages per scan,50.509rows,zeroerrors. Real new case demonstrated:
optional two-run feeder224,767pages folded into2,819,422-page resident(~8%,
belowold25%gate), committed bottom-untouched. Later two-run folds likewise
5–9%incoming. No mixed bottom rewrite; stilltwo load depth appends. Current
RSS7.61GiB; lastcapturedHWM8,337,124KiB. No finalspeedup/resourceacceptance yet.
Full workload+cleanup and automatic reporter remain required. No active stop.

12:07Z:7ly_i_ar LOAD COMPLETE and MIXED ACTIVE. Exact5B/1445s=3,460,210/s
versusv3ON3,582,560. Mixed start12:05:45Z. At50s roughly4.935M/1B,
98,696tx/s opening average; no final/performance conclusion. Carried load-era
growth completed, then optional upper folds/L0 closes engaged. Recent60s scan
window13.845runs/15.535totalpages/11.876devicepages/50.490rows,zeroerrors;
latest completed tier counts1,1,1,3,2. Two depth appends still bothfromload.
Native2370291 remains active, continuationGuGaJRkg FULL_RUNNING. Keep monitoring
new partial growth claims, fan-in, full workload+cleanup/resources, and compare
to fnbe6thc v3ON. Do not exclude opening maintenance from the result.

11:41Z: FULL V4 ON ACTUALLY LAUNCHED by GuGaJRkg continuation:
/home/ubuntu/axiom-relative-sizing-5b-on.20260924.7ly_i_ar,
unit axiom-ycsb-eval-static-sizing-5b-7ly-i-ar.service,started11:40:36Z.
Runner2370027/ticks66043768;native2370291/ticks66050268,wrapper2370288;
native load began11:41:40Z,cpu_io_begin_us1790250100907184. At20s118.497M/5B,
5.925M inserts/s. Only an opening load prefix; no mixed performance evidence.
Frozen SHA6b1c7b05db46cd65900b5f9e53693f3d717f8e66aa8a19d30755a0ee0bcb4990,
fresh5B+1Bmixed ON,16/96,608MiB pipeline,64KiB obligatory floor,WALoff,FPR.025.
Native qualification5t9sldhf PASS:10Mload7,523,460/s,20Mmixed663,231tx/s,
30.1554s,cleanup1.52061s. Not a5Bperformance result. Keep current full run
monitored through cleanup/reporter; no stop request, no new control, no heavy
concurrent diagnostics/build. Source frozen. Parent optimization remains open.

11:39Z: native v4 ON qualification ACTUALLY LAUNCHED at11:38:52Z:
/home/ubuntu/axiom-relative-sizing-qualify-on.20260924.5t9sldhf,
unit axiom-ycsb-eval-static-sizing-qualify-5t9sldhf.service,
runner2369120/ticks66033349;10M load+20M mixed, sharingON. SHA6b1c7b05db46cd65900b5f9e53693f3d717f8e66aa8a19d30755a0ee0bcb4990.
Detached continuation /home/ubuntu/axiom-coalescing-followup.20260924.GuGaJRkg,
unit axiom-ycsb-eval-static-sizing-coalescing-followup-gugajrkg.service,
MainPID2369305. It validates qualification, launches exact same binary at
5B+1B sharingON, waits and reports automatically. No new control, stop, build,
retry or semantic change; parent objective remains open. Monitor every40–50s.
Only completed disposable raw DB scratch is reinitialized; all evidence saved.

V4 ready to launch:48/48 rebuilt engine gates PASS in116.78s, including
partial-subfraction fresh/stable folds, read leases, unchanged bottom files,
reopen/crash and memory bounds. First failing suite preserved; test rendezvous
fixed,100 repetitions PASS, production executor unchanged. Policy ASan/UBSan
PASS;16 offline runner/report/queue checks PASS. Qualified v4 engine SHA
6b1c7b05db46cd65900b5f9e53693f3d717f8e66aa8a19d30755a0ee0bcb4990.
Freeze and execute native10M-load/20M-mixed sharingON qualification, then exact
same binary fresh5B+1Bmixed. Predecessor is completed ON fnbe6thc; the new
candidate's primary performance reference is that v3 ON, not a new control.
No v4 end-to-end performance evidence yet. No source change after qualification.

11:31Z: v3 ON fnbe6thc COMPLETE/PASS. Exact5B load3,582,560/s; exact1B
mixed430,813tx/s vs old431,642 (-0.192%); cleanup6.63862s. HWM8.246166GiB
vs10.061348; CPU41.75995us/tx vs47.952; mixedreads5447.298GiB vs5477.819,
mixedwrites529.512GiB vs1493.603 (-64.55%). Fan-in10.37 vs8.02, pages12.56
vs10.03, returnedrows50.50 vs50.49; no errors. FPR2.3347%, routing10.773706bpe
excluding fences. Native run succeeded. Automatic reporting failed solely
because finish.py omitted the analyzer's explicit elastic-cache opt-in; fixed
with an ON/OFF unit regression. Manual report then PASS, all manifests verified;
original continuation HALTED receipt/log retained, no benchmark rerun/restart.

Current user clarification: grow still-small runs, retain low scan fan-in,
do NOT preserve more runs or restore disproportionate bottom rewrites. Parent
optimization/evaluation remains unfinished. No active benchmark now.

v4 decision (implementation, not yet performance accepted):
- Observed: v3 ON scans consult2.35 more runs and2.53 more pages on average.
  Scan-weighted completed topology samples show3.54 feeder runs,3.01 penultimate
  runs and2.00 bottom runs. These include inputs already being folded, not just
  idle/waiting runs. They are sampled complete counts, not exact
  per-tier scan participation; some extra retained residents are intentional.
- Dependency: SnapshotScanFoldTopology hides partial feeder growth unless
  incoming>=youngest/destination_fanout. Claim-time revalidation repeats it.
  Thus full-cost ranking/foreground pressure cannot select those useful folds.
  v3 removed only the full-feeder case; the partial feeder still accumulates.
- Change: admit complete partial cohorts (>=2 incoming runs) to existing global
  scan-byte/point-byte pressure and resident+incoming total-work ranking. Keep
  bottom/cohort mass guard, tiny-young target, point-only exclusion, memory,
  claims/recency, streaming publication/leases and durable recovery unchanged.
  No guaranteed incoming-byte amplification bound is claimed for scan-funded
  growth: actual cost and foreground relief must determine its value.
- Verification: partial subfraction fresh/stable-output real-engine regression,
  point-only no-work, pinned readers, exact Get/Scan, unchanged bottom files,
  bounded routing memory, reopen/crash gates; then fresh5B+1Bmixed sharing ON
  with unchanged settings and existing v3/old ON comparators. No new control.
- Accept only measured lower fan-in/useful-work improvement without giant
  bottom rewrites, resource-bound violation, correctness/FPR failure, or moving
  cost into cleanup. Global optional-job serialization remains a separate
  possible contributor, not proven to be the cause of this fan-in increase.

Historical updates below:

11:35Z v4 qualification: new real partial-subfraction growth tests PASS,
47/48 suite gates PASS. Existing flush_executor_coordinator failed its
peak==2 check without a timeout. Its concurrent-callers fixture released a
wave as soon as one worker entered, so legal scheduling can run tiny tasks
serially before the second worker starts; the earlier rendezvous test actually
forces two workers and passed. Fix the TEST by withholding initial release
until peak==2. Keep exact-once, join, rollback, errors and concurrency bound
assertions unchanged. Executor/production flush code unchanged. Preserve the
failed qualified-v4 logs; rerun as create-only v4-attempt2 plus repeat gate.
Archived an old117MiB perf capture losslessly on root (.gz), verified original
SHAf1a9a05f5fa6c0543441a298e3e14cc8bedeeab1caaeada4efcbf4399dd475c2;
raw redundant backup /mnt/nvme1/axiom-profile-raw-backup.oG8de2YE/perf.data.
No results/logs removed; root free1,218,707,456B before candidate freeze.

11:05Z: ON fnbe6thc at1190s mixed, approximately508.078M/1B,426,957tx/s
average and361,304recent during a growth-fold window. Same native2262074,
HWM8,543,000KiB (8.147240GiB), currentRSS7.960GiB. Latest scan window:
13.499runs/scan,11.385physical pages/scan,50.45returnedrows,zeroerrors.
No final ON result yet. Keep monitoring current run and RxopjEh3 reporter;
no new stop request, source changes, concurrent benchmark or manual report.

Useful distinction for interpreting the completed OFF result: device read
bytes fell7.60%, but device read REQUESTS rose from1,115,555,228 to1,451,419,753
(comparison.json), alongside scan pages9.11->12.31 and fan-in7.20->10.05.
Avoid saying80%fewer write bytes means80%less foreground I/O cost: large
sequential maintenance I/O and additional small foreground reads have different
costs. This is measured extra scan work, not evidence to launch an unmeasured
new policy while the ON confirmation is running. CPU/tx nevertheless fell5.67%.

10:57Z: ON fnbe6thc at710s mixed: approximately299.843M/1B logical
transactions,422,314tx/s average,477,321recent. Native2262074 unchanged.
Full-feeder optional growth is active: latest observed8-run claim had
3,973,896 resident pages and660,939 incoming pages (16.63%<25%), optional=1,
bottom-untouched=1, followed by commit to50. Zero errors in latest scan window.
Peak borrowed pipeline cache observed364.219MiB; floor remains64KiB. Current
RSS7.525GiB. No full result or performance acceptance for ON yet; continue
same run and automatic reporter. Do not infer final improvement from this prefix.

10:45Z: ON fnbe6thc LOAD COMPLETE, MIXED ACTIVE. Same native2262074.
Exact5B /1395.65s =3,582,560 inserts/s (v3 OFF3,597,220; oldON3,480,620).
Mixed zero heartbeat10:45:25Z; full1B result still pending. Both sharing and
full-feeder sizing verified enabled. Continue actual claims, scan fan-in,
cache loans, total I/O/CPU/HWM/FPR and final comparison to existing oldON.
No stop request, source/binary/config changes or competing storage workload.

10:23Z: full ON fnbe6thc native 2262074 / ticks 65573123, wrapper2262071,
cpu_io_begin_us1790245329447115 (10:22:09Z). At60s loaded316,009,458/5B,
5,266,824 inserts/s cumulative. Startup confirms page_cache_share_pipeline=1
and optional_growth_bound=fanout_or_full_feeder. This is opening load only,
not final load or mixed performance. Same detached continuation and no stop
request. Continue monitoring this exact run through the primary ON comparison.

10:21Z: SHARING-ON FULL RUN ACTUALLY LAUNCHED.
Root /home/ubuntu/axiom-relative-sizing-5b-on.20260924.fnbe6thc
Unit axiom-ycsb-eval-static-sizing-5b-fnbe6thc.service
Started 10:21:05Z; runner 2261843 / ticks 65566637. Native not yet started at
10:21:36Z (normal device preparation/quiet interval). Frozen SHA747fcfd71fd7de42549f2414d268f5394a8b5fe183867e1c1fbba290224f406f.
Fresh 5B load + 1B mixed, sharing ON, unchanged 16/96, 608MiB, 64KiB floor,
WAL off, FPR .025. Qualification 0aaa7bma completed PASS: 10M load 7,625,450/s;
20M mixed 714,366 tx/s / 27.9969s, cleanup 1.36094s. Small qualification is
not a 5B performance result. Continuation RxopjEh3 / PID2261213 is FULL_RUNNING
and reports fnbe6thc after completion. No stop authority, retries or new controls.
Monitor this full run every 40–50 seconds through cleanup/results. Do not run
finish.py manually concurrently with the automatic final reporter. Broader
parent evaluation is still unfinished; current code changes remain uncommitted
after the requested pre-change checkpoint 8fd9533. No push performed.

10:19Z: V3 FULL SHARING-OFF COMPLETE/PASS; SHARING-ON QUALIFICATION LAUNCHED.
q1x5xi4s finished 10:18:36Z, exit 0, validation/permissions PASS, original
processes inactive. Continuation 6CM3enr1 completed its verified immutable report
at 10:18:44Z. Exact 5B load: 3,597,220 inserts/s, 1389.96 seconds. Exact 1B
mixed: 371,045 tx/s, 2695.09 seconds; cleanup 7.41868 seconds; including cleanup
370,026.56 tx/s. Load + mixed + cleanup: 4092.46868 seconds, 2.46% less than old.
Versus old M1-off: mixed +1.88%, HWM 8.102676 vs 9.974216 GiB (-18.76%),
CPU 45.03188 vs 47.73694 us/tx (-5.67%), reads 6451.883 vs 6982.299 GiB,
writes 457.393 vs 2291.581 GiB (-80.04%). Whole-run writes including load and
cleanup 4090.622 vs 6165.752 GiB; whole CPU 71462.05 vs 74161.21 seconds.
Read p99 849.92 vs 1428.48 us; scan p99 6397.95 vs 7995.39 us. Scan p99.9
slightly worsened, 17317.89 vs 17006.59 us; do not claim every tail improved.
Final scans: 10.05 runs, 12.31 pages, 50.5 rows each; zero scan/DB/decode errors.
Old scan fan-in was 7.20, pages 9.11. Routing 10.791599 bpe excluding fences
vs 10.682452. FPR 2.335% vs 1.8375%, within unchanged 2.5% target. Bottom run
56 remains 1,384,070,272 entries at K37, all other non-L0 runs K38/global38.
Final penultimate runs: 638,177,536 + 646,025,152 + 229,880,732; bottom remains
1,384,070,272 + 2,254,836,368. No mixed bottom rewrite or >60s merge overlap.
All final reconstructed non-L0 counts match native routing; two historical
missing logged input populations remain disclosed. All four manifests verified.

Decision: the disproportionate cascade is fixed in this representative off
trial, and v3 improves effective work/end-to-end time rather than shifting cost
into cleanup. Its mixed throughput is 10.11% above rejected v2, but only 1.88%
above the old reference: this is not a statistical speedup claim. More scan
work and older bottom precision are explicit outcomes, not hidden costs. Next
validate the primary sharing-on configuration using the exact same binary and
existing on reference, not a new control. Parent evaluation remains incomplete.

ON qualification root /home/ubuntu/axiom-relative-sizing-qualify-on.20260924.0aaa7bma
unit axiom-ycsb-eval-static-sizing-qualify-0aaa7bma.service, started 10:19:23Z,
runner 2261063 / ticks 65556477. Native pending at 10:19:43Z during standard
device preparation. SHA 747fcfd71fd7de42549f2414d268f5394a8b5fe183867e1c1fbba290224f406f.
10M load + 20M mixed qualification; sharing ON, 64KiB floor, 608MiB pipeline,
16/96 clients, WAL off, FPR .025. Completed q1x5xi4s DB scratch reinitialized;
all logs/results/source retained and user informed. No stop request applies.

ACTUAL detached ON continuation:
/home/ubuntu/axiom-relative-sizing-shared-followup.20260924.RxopjEh3
unit axiom-ycsb-eval-static-sizing-shared-followup-rxopjeh3.service, PID 2261213.
It advances only successful exact qualification to fresh 5B + 1B ON and reports
that successor; no retry, stop, rebuild or new control. Read status.json and
qualification next-run.json for the full identity. Same frozen binary/source
artifacts are hardlinked to avoid duplicates on root. Fourteen offline tooling
checks passed immediately before launch. Monitor through full result; do not
stop at launch or infer overall parent completion.

10:05Z: v3 remains active at approximately 703.794M / 1B, 372,378 tx/s
average and 440,584 recent. No engine/test/harness change or new benchmark.
Prepared explicit sharing-on continuation tooling while this run is measured:
prepare.py now carries the requested boolean cache mode through qualification
and full launch; finish.py chooses the existing matching on/off reference.
shared_followup.py pins this exact v3 predecessor and binary, monitors a newly
launched sharing-on qualification, then runs/reports its full 5B+1B successor.
Fourteen offline identity/queue/report/geometry checks passed in 0.014 seconds.
This continuation is NOT launched yet. First let 6CM3enr1 finish this off run
and its report; review the complete result before selecting the next action.
If accepted, native on qualification is:
  python3 -B prepare.py --qualify-after /home/ubuntu/axiom-relative-sizing-5b.20260924.q1x5xi4s --sharing on
Then launch shared_followup.py in a new detached service with a fresh evidence
directory and the returned qualification path. It cannot stop/retry anything.
Preserve the old on reference; do not start another control. Check root evidence
headroom before launching. All current and historical logs remain intact.

09:58Z: V3 q1x5xi4s remains active, native PID 2199808 unchanged.
At 1,500 seconds of mixed traffic: approximately 560.385M / 1B logical
transactions, 373,590 tx/s average and 442,585 recent. Full-feeder optional
growth has activated repeatedly below the former 25% fraction. Bottom-depth
append count remains two, both from loading; no mixed bottom rewrite observed.
Current RSS 7.719 GiB. These remain provisional, not a final speedup claim.
The v2 fraction-only candidate was rejected despite its write savings. Keep
this v3 run and its automatic final reporter intact; no stop request applies.
After full completion, compare workload plus cleanup, load, CPU/I/O, HWM,
routing/FPR and scan work against both the existing old M1-off and v2 results.
The primary sharing-on configuration and the parent evaluation remain open.


09:45Z: V3 FULL-SCALE EXCEPTION ACTUALLY ACTIVATED. Native2199808 unchanged.
Claim source2->dest3,resident50,8incomingruns,3,892,141residentpages,
855,612incomingpages (21.98%<25%),optional=1,window4,bottomuntouched=1.
This is precisely the complete feeder hidden byv2's fraction gate; c.fold=1
means scan pressure, not young_progress requiring a full upstream tier.
At690smixed~250.395M/1B,362,891tx/s average/279,675recentduringfold.
Activation is demonstrated; full throughput/cleanup/resources/FPR stillpending.
Continue current q1x5xi4s, no stop request and no engine/source changes.

09:34Z v3 q1x5xi4s LOAD COMPLETE:5B/1389.96s=3,597,220inserts/s
(v2=3,592,990; oldM1off=3,467,120). Mixed began09:33:30Z. At60s~11.921M,
198,678tx/s; same native2199808/ticks65142205. Startupv3flagverified.
Opening speed difference is NOT isolated full-feeder evidence: load-to-workload
merge timing differs. Track actual optional8-run claims with incoming<resident/4
and full end-to-end work. Load-end deep completed runs:penult638,177,536 and
339,660,624 (latterfoldinginflight), bottom1,384,070,272+2,254,836,368;
sevenfeeder runs. No stop request, engine/source/binary unchanged sincefreeze.

09:13Z v3 full q1x5xi4s actively loading. Native2199808/ticks65142205,
wrapper2199805,cpu_io_begin_us1790241020273227 (09:10:20Z).
At190s922,467,428/5B,4,855,092inserts/s cumulative,4,588,485recent60s.
Startupverifiedoptional_growth_bound=fanout_or_full_feeder. No stop request.

09:09:15Z: V3 FULL5B SUCCESSOR LAUNCHED (not merely queued).
Root /home/ubuntu/axiom-relative-sizing-5b.20260924.q1x5xi4s
Unit axiom-ycsb-eval-static-sizing-5b-q1x5xi4s.service
Runner2199526/ticks65135715, started09:09:15Z; nativependingat09:09:59Z.
SHA747fcfd71fd7de42549f2414d268f5394a8b5fe183867e1c1fbba290224f406f.
Fresh5B+1BmixedOFF,16/96clients,608MiBpipeline,64KiBcache,WALoff,FPR.025.
Qualification njl88w3i finished09:09:14Z PASS:10Mload6,876,530/s;
20Mmixed640,707tx/s,31.2155s,cleanup1.10015s. Qualification is not a5B result.
Continuation2167365/6CM3enr1 stateFULL_RUNNING, will report this exactsuccessor
after nativecompletion. No stop request, no controls/retries/concurrentstorage.
Continue40-50s updates through full workload/cleanup/FPR/memory and evaluate
against oldM1off364,208 plus firstsizecandidate336,990. Launch is not acceptance.

09:07:31Z: V3 ALL48GATES PASS (114.99s), including full-feeder fresh/stable
scan-only progress, point-only no-work, leases/values/reopen/crashes. ASan/UBSan
policy gate PASS (v3-sanitizer.md). Unchanged engine-source fingerprint verified.
Native10M+20Mqualification launched by continuation:
/home/ubuntu/axiom-relative-sizing-qualify.20260924.njl88w3i
axiom-ycsb-eval-static-sizing-qualify-njl88w3i.service, runner2198508/ticks65125240.
SHA747fcfd71fd7de42549f2414d268f5394a8b5fe183867e1c1fbba290224f406f.
At09:08:02Z devicepreparation/quiet phase, native notyetstarted. No stop request.
Fresh5B+1BmixedOFF follows ONLY successful qualification; continuation6CM3enr1
remainsactive and monitors/reports successor. Do not launch a duplicate or
reuse old E-stop authority. First DB scratch reinitialized; first logs/results/
source/manifests allpreserved. Final first candidate is correctnessPASS but
performanceREJECTED; v3 speedup is not yet measured. Parent task stillopen.

09:04Z: FIRST FULL CANDIDATE COMPLETE/PASS, NOT ACCEPTED AS PERFORMANCE FIX.
rz9ucaie finished09:04:06Z, exit0/validationPASS/permissionsPASS; all original
processes inactive. Preserved RESULTS.md, standalone-analysis.json, comparison,
corrected geometry/effective-K, immutable analysis-tools/manifests allverified.
5Bload3,592,990/s (+3.63% vs old3,467,120);1Bmixed336,990/s (-7.47% vs364,208),
runtime2967.45s,cleanup7.56947s,inclcleanup336,132.25/s. Load+mixed+cleanup
4366.61947s vs4195.79288s (+4.07%time). HWM8.026268GiB vs9.974216.
Mixed reads7137.110GiB vs6982.299;writes390.363GiB vs2291.581 (-82.97%).
Whole sampled writes3981.346GiB vs6165.752; CPUwhole74675.8s vs74161.21,
mixed47.78349us/tx vs47.73694. Thus maintenance work genuinely falls, but
extra scan work erases throughput benefit:11.92runs/scan vs7.20,14.30pages/scan
vs9.11,50.5returnedrows/scan,zeroerrors. Readavg239.14us,scanavg1380.90us,
scanp996598.65us. NegativeFPR2.3356%vs1.8375%,stillbelowconfigured2.5%;
allnonL0K38 except1.386Bbottomrun56atK37 (onebitlag),global38.
Routing10.861477bpe excludingfences vs10.682452. No mixed-depth append;
bottoms1.386B+2.258Bunchanged. Penult642.766M+653.230M+202.295M.
Single independent-seed trials; no suppressed load/cleanup/resource cost.

Continuation2167365 verified/reportedsuccess then started BUILDING_AND_TESTING_V3
at09:04:20Z. Current48gatebuild/logs qualified-v3-*; engine tests notyetcomplete.
Nextnativequalification/fullrun remains successgated; no benchmark active during
build. New source addresses observed full-feeder admission wait; parent NOT DONE.

08:43:22Z: actual detached v3 continuation ACTIVE, WAITING_FOR_FIRST.
Root /home/ubuntu/axiom-relative-sizing-followup.20260924.6CM3enr1
Unit axiom-ycsb-eval-static-sizing-followup-6cm3enr1.service, MainPID2167365.
Pins first rz9ucaie runner2112686/native2112866 and start ticks; records v3
engine/test source hashes in expected-sources.json. NO STOP authority/retries.
On exact successful first completion: preserve its final report; rebuild/run48
gates as qualified-v3-* (create-only); qualify10M+20M on new binary; then fresh
5B+1BmixedOFF and final report. Native launch retains raw-device/global-lock/
identity/permission/count/memory guards. Any gate failure HALTS, not restarts.
New full identity appears in this root/status.json successor and qualification
next-run.json. First run continues unchanged. Seven offline runner/followup
guard tests PASS. No v3 engine build/test yet. Do not edit qualified engine/test
sources while the continuation is waiting without recording/requalifying them.

08:37Z: FIRST full candidate rz9ucaie remains active/frozen (SHAe24d8347...);
working source now contains a NEXT revision, not built or tested yet. At1340s
~478.863M mixed,357,361tx/s average/324,067recent. The first mass rule adds an
avoidable wait: full8-run feeder had847,413pages against3,944,402resident pages
(21.48%<25%), so optional folding was hidden until its upstream also filled.
At1050s scan fan-in17.90, recent~270Ktx/s, compaction writes~10MiB/s; this is
not a giant bottom merge. The eventual same8-run fold loggedoptional=0.
Decision: full feeder is an available complete batch; expose it to EXISTING
foreground scan/point pressure and total resident+incoming cost comparison.
Partial cohorts retain the fraction. No point-only optional work, size-guard
bypass, new values/bits, ownership, recency, persistence or memory changes.
Snapshot and claim-time rules changed together; startup now identifies
optional_growth_bound=fanout_or_full_feeder. Added pure exact-page regression
and real fresh/stable full-feeder tests below fraction, with no upstream demand,
point-only phase, actual scans, pinned readers, unchanged bottom, reopen/values.
NOT YET EXECUTED: avoid builds/storage tests during the frozen measured run.
Next: finish/report first candidate, then build+all gates/new native qualification
and fresh5B+1Bmixed for this narrow correction. Old E stop permission exhausted;
no stop request for active native2112866. Never report first binary as new revision.

08:30Z same full candidate:940s mixed/~348.517Mtransactions,370,762tx/s
average,330,157recent60s. No post-load depth append through570s check;
three observed scan-funded young-growth folds leave bottom untouched.
Current scan fan-in sawtooth (about7to12runs) tracks upstream accumulation;
avoiding bottom rewrites does not by itself eliminate scan overhead.
Matched approximate300Mprefix from mixed_partial.py+compare_fold_policy.interval:
old296,107,346tx/1040s=284,718.60/s versus candidate299,207,906tx/800s
=374,009.88/s. Old/new reads2805.640/1907.612GiB, writes1323.300/184.198GiB,
CPU58.740/46.898us/tx, scanruns8.421/9.536, physicalscanpages10.165/11.717,
Getavg271.28/213.60us, Scanavg1723.26/1264.09us, Scanp999846.78/7454.72us.
Sample coverage>=99.94%; prefixes differ~1% in operation counts and have
independent seeds. This supports real reduced maintenance work so far, not
final acceptance or a statistical speedup. Continue full1B+cleanup/FPR/HWM.

08:15Z: FULL5B LOAD COMPLETE, same candidate/native2112866, mixed active.
Load1391.6s,3,592,990inserts/s versus existingM1-off1442.12s/3,467,120/s
(+3.63%in this single trial). Mixed began08:14:28Z. At60s approximately
7,873,400logical transactions/131,223tx/s. A95,558,746,112byte-input growth
merge into49 carried over fromload, completed54.60s, bottom untouched;
do not exclude this work from end-to-end comparison. Load-end completed
bottom runs56=1,386,092,176 and57=2,257,515,520; penult48=642,766,032,
50=342,938,512 (50 was being folded), plus upstream runs. Two depth appends
duringload, five required resident-growth commits by08:15Z. No speedup claim
for mixed yet. Read-only final reporter finish.py and2guard tests PASS;
it verifies exact native completion and stable-conservation geometry, reports
load+mixed+cleanup, IO/CPU/HWM/FPR, and reuses existing M1-off baseline.

08:04Z full candidate rz9ucaie still loading:3.024B/5B at770s,
3.928Minserts/s cumulative,4.973Mrecent60s,RSS4.743GiB. Same native2112866.
Two required resident-growth folds during load, zero optional folds expected
during pure load. First selected resident12,131,169pages against bottom
reference49,503,352pages (already98%of reference/4), with10,661,464incoming
pages from7source runs. Thus this initial rule can add a substantial resident
rewrite even when the resident is almost target-sized; count that cost in the
full load+mixed comparison. Possible refinement if measurements justify it:
consider prospective output/input mass, not merely resident<target, while
retaining required progress for a full legacy undersized cohort. Not changed
mid-run and not yet declared a regression. Existing oversized-arrival fold
bucket56 consumed202,766,667,776bytes in71.98s; high-I/O slow load window,
not an idle-device interval. Continue current run; no stop authorization.

Read-only geometry.py accounts stable folds with exact resident-remaining
conservation count, not route-flip keys (route work may differ from output
records). Unit regression passes. Native logs are never modified.

07:48Z final source:48/48 gates PASS (105s); source fingerprint manifest
qualified-v2-sources.json matches freeze. Native qualification launched:
/home/ubuntu/axiom-relative-sizing-qualify.20260924.aj6m11yr,
axiom-ycsb-eval-static-sizing-qualify-aj6m11yr.service, runner2111767,
started07:48:27Z. SHAe24d83471cc05b819b50413e36a602c3afbb4db167a75237bc4ad0b9ca68d504.
Detached queue axiom-ycsb-eval-static-sizing-queue-aj6m11yr.service advances
only after successful10M+20M qualification to fresh5B+1Bmixed off. Actual full
identity will be in next-run.json under the qualification directory. Continue
monitoring; launch is not verification or task completion.

07:44Z: checkpoint commit complete; candidate implemented. Dedicated real
8/4/2 test passed required full/fresh growth across four rounds each, concurrent
Gets/scans with pinned old readers, point-only no-work, optional scan folding,
unchanged bottom files/windows, route memory bounds and three crash boundaries.
The initial test helpers incorrectly waited for an increase in complete-run
count (inputs are already marked retiring) and generated point-heavy traffic
for the scan admission test; corrected helpers observe published metadata and
actually supply scan pressure. No engine correctness failure occurred there.
48 broader gates passed, including normal rolling promotion with/without carry.
A final claim-time revalidation closes a stale-candidate race; the exact final
source is rebuilding and rerunning those48 gates before benchmark freezing.
Policy ASan/UBSan and3 offline runner tests passed. No candidate benchmark yet.

Parent: comprehensive evaluation; immediate user direction: stop E control,
commit existing work, implement the relative-sizing fix and run it.
Checkpoint commit: `8fd9533` on `perf/rolling-oversized-incoming`. No push.
E stopped under its exact request receipt; F never launched. Do not restart.

Evidence: four penultimate runs totaling 47,760,512 records triggered a
4,994,242,408-record bottom rewrite; later four totaling 67,608,891 triggered
another 5,062,232,871-record input rewrite. Completed sharing-off mixed run:
364,208 tx/s; on: 431,642 tx/s. Both include the first large merge, only off
includes the second. Existing baselines suffice; no fresh control.

Decision: extend existing bounded destination folding to the rolling
penultimate tier. The reference size is the largest actual bottom run in
published data pages (not sparse file extent). A normal penultimate run aims
at reference/current fanout; a legacy full small cohort grows its youngest
resident until aggregate mass reaches the reference. It need not rewrite
older siblings just to equalize them. Ordinary sufficiently sized promotion
then consumes the complete cohort. This is not whole-tree balancing.

Optional growth requires incoming >= ceil(resident/fanout), bounding local
read+write work by 2*(fanout+1) times incoming. Capacity progress can bypass
that optional admission test, never the ownership or memory checks. Partial
scan promotion and exact carry cannot bypass mass admission. Point-only
traffic adds no optional work. Required scheduling and quiescence agree.

Reuse existing fresh-value fold when there is room; full tiers replace only
the youngest selected logical value using a spare physical generation in the
existing reserved ID range. No new logical IDs/bits or per-entry state. Only
one penultimate edge can own the young transition; depth append excludes its
in-flight tier claim, not unrelated merges. Existing provenance streaming,
reader leases, durable generation bindings, crash publication and route budget
remain authoritative. No live TRL file reads.

Acceptance: policy tests for both observed shapes and substantial promotion;
real full/fresh four-way folds; concurrent reads/scans and pinned-reader
publication; repeated physical generations and reopen/crash boundaries;
unchanged routing windows and bounded transient memory. Then fresh 5B + 1B
mixed candidate (sharing off first, same configuration otherwise), including
cleanup, foreground work/latency, device bytes, CPU, HWM and FPR. A launch or
passing unit test is not a performance result. Continue within authorization
if candidate fails. No speedup claimed yet.
