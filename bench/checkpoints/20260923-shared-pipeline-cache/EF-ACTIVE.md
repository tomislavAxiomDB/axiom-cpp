# COMPLETE: E200M and F1B on the qualified idle-release implementation

Final update 2026-09-23: both arms completed/PASS; coordinator COMPLETE at
18:57:10Z. See EF-RESULTS.md and the root-EBS campaign RESULTS.md. F finished
18:57:03Z: load 3,425,440 inserts/s, 1B transactions at 837,992/s, cleanup
9.54091s, whole-process RSS HWM 8.656441 GiB, mean cache loan 152.052 MiB,
SST cache-lookup hit rate 2.5494%, measured FPR 1.7988%, effective TRLMap K 38.
E's final rate is 169,158/s for 200M, load 3,358,560/s, HWM 8.488361 GiB.
All operation/memory/cleanup/geometry checks passed. Coordinator and children
are inactive, tracked processes are absent, and device permissions restored.
Native/derived artifacts are preserved on root EBS. No new control, stop,
commit or push was performed. No active run remains in this campaign.

Historical F is explicitly rejected as a control due to its old loader; the
provisional roughly-5% benefit claim is withdrawn. Current F is standalone.
The requested E/F continuation is complete, not an unfinished control campaign.
Earlier progress notes below are historical and do not authorize relaunches.

Update18:42UTC: user explicitly rejected oldF as a valid comparison because it
used the old load algorithm. ACKNOWLEDGED: matching elapsed time does not repair
different loaded topology/background work. Do NOT headline a +5% sharing gain
or treat historicalF as a matched control. Report currentF standalone only.
A valid sharing-effect control must use currentloader/tree/FPR/WAL/pipeline
with sharing disabled. No such F control exists and no new control has been
authorized/launched. Continue currentF to completion; user objection was not a
stop request. CurrentF at18:41:06Z203.190M/1B,846.625K/s, HWM8.520GiB.
Earlier historicalF values below are retained as provenance, not accepted
performance evidence for the feature. All older E comparisons likewise retain
their explicit whole-version/loader/topology caveats.

Update18:38UTC: F5Bloadfinished3,425,440inserts/s (1459.67s). At18:37:33Z F25.151M/
1Btransactions,838.383K/s overall,853.772K/s recent,HWM8.520GiB,loan121.406MiB.
Continue to1B+cleanup/validation; no stop request. Then finish_ef_arm.py ROOT F,
historical comparison, final reports/manifests/lifecycle checks. E's historical
comparison has its own verified historical-comparison.sha256.
HistoricalnonsharingF: /home/ubuntu/axiom-post-policy-abcdf-5b.20260920.oMo21NqI/runs/F,
803,087txns/s,load3,146,780/s,runtime1245.2s,cleanup8.46588s,HWM7.373947GiB,
READ1B,UPDATE499,993,221. WALon,.05FPR,oldergeometry: contextual notisolatedcache.

Update18:14UTC: E completed/PASS18:11:24Z, all native/derived hashesPASS.
E169,158ops/s,load3,358,560/s,cleanup6.52657s,HWM8.488361GiB,meanloan231.984MiB,
peak364.219MiB,cachelookuphit38.884%,FPR1.8035%,liveK38. HistoricalnonsharingE
130,950/s: current+29.178%,inclcleanup+28.919%,CPU/op-6.442%,readbytes-19.561%.
More runs/scan3.96vs3.03 butcachepages1.82vs0.05. Old/newINSERTmeans2.58/2.62us;
WALsecondaryforforeground,asyncbackgroundnotisolated. Full caveats in
E/HISTORICAL-COMPARISON.md and comparison-vs-historical-nonsharing.json.
F ACTIVE: unit axiom-ycsb-postload-shared-cache-bcd-idle-ef-3pt1-wi1-f.service,
started18:11:28Z,service1590634/ticks59748900,native1591059/ticks59755914,
wrapper1591056,cpu_io_begin_us1790187157362308. At18:13:20Z FLOAD242.719M/5B,
6.067964M/s. F5Bload+1Btransactions remains. Monitor through cleanup/validation;
do not stop at completed E. progress.py correctly uses FREADcount as transaction
count, not its1.5x engine-call heartbeat. No stop request.

Update17:57UTC: E29.113697M/200M at300s,97.0457K/s overall,185.018K/s latest60s;
loan121.406MiB,memtable486.5MiB,HWM8.48836GiB. User asked comparison to no-sharingE.
Best completed priorE: /home/ubuntu/axiom-scan-bottom-e-5b.20260920.RnXsYe4R,
200M at130,950ops/s,1527.3s,cleanup5.34688s,load3,188,840/s,HWM7.387466GiB.
Oldfirst300s10.937312M=36.4577K/s versusnew29.113697M=97.0457K/s.
Old29.1M reached~486s (between27.919M at480s and30.077M at490s); new300s.
User told earlycandidateahead, both acceleratewithcompaction, no finalwinclaim.
OldE WALon,FPRtarget.05,singletonbottom/oldergeometry versusnewWALoff,.025,
rollingbottom andhigherRSS; NOT isolatedcacheeffect. Nativeoldsummary/runlog
and provenance comparison under post-policy ABCDF root support these numbers.

Update17:53UTC: Eloadfinished3,358,560/s (1488.73s). At17:52:54Z E5.288M/200M,
66.100K/s overall,73.215K/s recent, loan364.219MiB,HWM8.488GiB. F remainsqueued.
Code check confirms Database::ReadPages in src/database_scan.cpp consults and
fills the SAME SST-page cache. Interpret E cache hits as scan-path activity,
not point-Get counts; prior "may not exercise" note below was a conservative
expectation, not measured behavior. Analysis helper now handles zero point-Get
denominator without changing engine or benchmark. Focused E/F metric testsPASS.
Use finish_ef_arm.py ROOT E/F after each completion for standalone metrics,
cache analysis,geometry/effectiveK,report,analysis-tool snapshot and hashes.
A/B/C/D aggregate now archived/checksummed at priorroot/RESULTS.md; all4prior
identities/manifests/inactive units reverified. Repo IDLE-RESULTS.md links it.

User authorized E/F after A/B/C/D completed; side question about comparisons
does not cancel monitoring. Both arms require fresh5B loads. No stop request.
No commit/push request. Do not stop at launch, load, or completed E; finish F.

Root: /home/ubuntu/axiom-shared-cache-ef.20260923.3pt1_wi1
Coordinator: axiom-ycsb-shared-cache-idle-ef-3pt1-wi1.service
E unit: axiom-ycsb-postload-shared-cache-bcd-idle-ef-3pt1-wi1-e.service
E started2026-09-23T17:25:33Z, service1539655/ticks59473466;
native1539971/ticks59480488, wrapper1539968, cpu_io_begin_us1790184403105158.
At17:26:51Z native load started, no nonzero progress sample yet. F queued.
Use live status for current phase/identity, not extrapolation from this checkpoint.

Same frozen binary124572f07efedae7ad9dc9fa1d5a1d0cb050d850b3aa493011151fe618674174;
16load/96workload,608MiB pipeline,11,960,320B/shard,64KiB obligatory cache floor,
sharingon,WALoff,targetFPR.025,rollingbottom+oversizedincomingfold. E95% scans/
5% inserts, uniform scan lengths1..100; F50% reads/50% RMW. F rates must count
transactions, not underlying Get/Put calls. No engine or workload semantics
changed. The only runner change is the authorized arm guard; two focused
runner tests and existing validator/campaign tests passed before launch.

Monitor every40-50s, never>60s without commentary:
python3 -B bench/checkpoints/20260923-shared-pipeline-cache/idle_live.py ROOT
Full CPU/I/O: live_full.py ROOT/runs/E. Coordinator advances only after validated
exit0, exact prior identity/manifests/inactive processes and permissions restore.
No auto retry/restart or stop authority. Only rawNVMe2 authorized2TiB scratch;
all results/source/logs on root EBS. Root had1.7GiB free at launch; reserve at
least768MiB, budget220MiB per new arm. Do not delete evidence.

E scans may not exercise the point page cache; zero lending/hits is valid, not
a reason to change validation or workload. Inspect scan work/folding/latencies
and CPU/I/O in addition to cache counters. Existing finish_idle_arm.py assumes
a matched original-sharing control, so DO NOT invoke it unmodified for E/F.
Derive standalone report/geometry/effectiveK and sample resource summaries;
older E/F runs are contextual, not identical-source/FPR/WAL controls. No new
unchanged control runs authorized. Keep source gates/validation/error checks.

Previous campaign /home/ubuntu/axiom-shared-cache-idle.20260923.tdwb42h0 is
COMPLETE17:21:51Z. All4arms/native/analysis manifestsPASS. D finished17:21:41Z,
1,176,240ops/s,cleanup10.405s,HWM8.48348GiB,meanloan243.424MiB,FPR1.8181%,K38.
Dthroughput+0.107% vs originalsharing, inclcleanup-0.004%, CPU/op+5.806%.
Other fixedrates:A1,621,390,B922,971,C786,100. C+12.286% vs originalsharing;
600MiB payload+7.03125MiB metadata loan. No across-the-board CPU/latency win:
A/C CPU/op+2.6/+2.0%, BREADp99 worsened335.36us from304.13us.

Latest side question answered with nonsharing/initialsharing/fixed rates:
A1,585,920/1,601,760/1,621,390(+2.24% vs no sharing),
B871,670/914,139/922,971(+5.89%), C484,718/700,088/786,100(+62.18%),
D1,130,570/1,174,980/1,176,240(+4.04%). A no-sharing control is
/home/ubuntu/axiom-fpr-1x-half.20260923.qqjfpyrg (matched settings, source before
sharing). B/C/D no-sharing are /home/ubuntu/axiom-post-policy-abcdf-5b.20260920.oMo21NqI/runs,
WALon,targetFPR.05,oldergeometry: not isolated cache gains. PeakRSS A8.560->8.650GiB;
B7.314->8.496,C7.282->8.444,D7.354->8.483GiB. Preserve this caveat.
