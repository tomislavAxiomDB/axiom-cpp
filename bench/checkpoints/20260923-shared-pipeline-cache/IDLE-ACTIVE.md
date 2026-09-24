# COMPLETE A/B/C/D: idle write-pipeline release + exact cache reclaim

Final17:21:51UTC: all four arms completed/PASS with native and derived manifests
verified. D1,176,240ops/s (original1,174,980), cleanup10.405s, HWM8.48348GiB;
meanloan243.424MiB, FPR1.8181%, liveK38. DCPU/op+5.806%, inclcleanup rate flat.
User subsequently requested E200M/F1B: ACTIVE detached continuation documented
in EF-ACTIVE.md. Do not stop monitoring that continuation. Updates below are
historical, not a claim A/B/C/D are still active. No stop or commit request.

Update16:42UTC: B completed/PASS at16:41:03Z; nativeexit0, permissions restored,
all input/native/analysis hashes verified. B922,971ops/s versus914,139(+0.966%),
inclcleanup+0.918%; load3,430,500/s,cleanup9.23469s,HWM8.49594GiB.
Meanloan246.174MiB versus229.298; zero0.2514%, cachehit4.6573%, FPR1.7988%,
liveK38. CPU/op-9.792%, readbytes-0.375%, but READp99 worsened335.36us versus
304.13us. One fresh-load pair: do not claim statistical speedup or no latency
regression. Full results in root runs/B/RESULTS.md.
D ACTIVE: unit axiom-ycsb-postload-shared-cache-bcd-idle-tdwb42h0-d.service,
started16:41:12Z, servicePID1492006/ticks59207369, nativePID1492296/ticks59214353,
wrapper1492293, cpu_io_begin_us1790181741754895. At16:43:41Z Dload189.228M/5B,
6.307599M/s, RSSHWM1.133GiB, loan0. Read live status rather than extrapolating.
C/A/B finished; D5Bload+1Bworkload remains. No stop request. Do not stop at B.
After D completes, finish_idle_arm.py CAMPAIGN D then overall report and final
manifest/lifecycle verification. Root free1.7GiB. No new control runs.

Update15:59UTC: C and A completed/PASS and all their input/native/analysis
manifests verified. A finished15:57:10Z,1,621,390ops/s versus1,601,760(+1.226%),
load3,474,080/s,cleanup9.65867s,HWM8.64955GiB. CPU/op+2.624%; no statistical win
claim. Meanloan136.53056MiB,zero0.3123%,cachehit2.3918%,FPR1.7988%,liveK38.
B ACTIVE: unit axiom-ycsb-postload-shared-cache-bcd-idle-tdwb42h0-b.service,
started15:57:20Z,servicePID1444013/ticks58944164,nativePID1444192/ticks58951149,
wrapper1444189. D remains queued. No stop request. Keep monitoring/reporting.
Compact monitor: python3 -B bench/checkpoints/20260923-shared-pipeline-cache/idle_live.py CAMPAIGN.
After each completed B/D: finish_idle_arm.py CAMPAIGN LETTER validates/derives
comparison, cache analysis, geometry, effectiveK, RESULTS.md and SHA manifests.
Do not stop at C/A; finish B/D and write overall handoff/results table.

Update15:23UTC: C completed/PASS (finished15:21:20Z),786,100reads/s versus700,088
(+12.286%); full607.03125MiB loan,mean601.834MiB,zero shrinking. Root C/RESULTS.md
has complete CPU/I/O/RSS/FPR caveats; CPU/op increased1.974%. A is ACTIVE, started
15:21:31Z,servicePID1395360/ticks58729304,nativePID1395659/ticks58736285,
wrapper1395656. Unit axiom-ycsb-postload-shared-cache-bcd-idle-tdwb42h0-a.service.
A1B then B1B,D1B remain queued. Do not stop after the completed C result.

User: "go for the fix ... MAKE SURE TO RUN THINGS". Parent is unfinished until
representative measurements verify the change; do not stop at build or launch.
No stop request exists. No commit/push authorization this turn.

Implemented no forecast double-charging and four-second idle active/prepared
release, dirty-tail flush, lazy writer restart, empty ordinal reuse, partial
flush-cohort drain. See idle-release-decision.md and docs/shared_pipeline_cache.md.

Qualification: all38 selected gates passed (idle release/writer concurrency,
WAL on/off, coflush/fused, abrupt exit/reopen, existing recovery/flush/budget);
cache ASan/UBSan/leaks and TSan passed. Initial broader test invocation reported
10 NOT RUN because targets were not built, not engine failures; all were then
built/relinked explicitly and the final38 passed. Logs retained.

Native smoke: /home/ubuntu/axiom-shared-cache-smoke.idle.20260923._5is9ft5
unit axiom-ycsb-native-calibration-shared-cache-idle--5is9ft5.service
10M load +20M C complete/PASS at14:43:34Z. Foreground636,518,400B loan =607.03125MiB,
zero elastic shrinks, floor65536B; load6,984,350/s, reads1,063,890/s, cleanup1.30515s.
These are qualification timings, NOT the5B performance result.

Frozen candidate SHA256:
124572f07efedae7ad9dc9fa1d5a1d0cb050d850b3aa493011151fe618674174
Source, binary, tests, logs and manifests archived on root EBS.

Detached campaign /home/ubuntu/axiom-shared-cache-idle.20260923.tdwb42h0
coordinator axiom-ycsb-shared-cache-idle-tdwb42h0.service
C500M, A1B, B1B, D1B; fresh5B load each. Same original-sharing controls:
16load/96workload,608MiB pipeline,11,960,320B/shard,64KiB protected cache floor,
sharingon,WALoff,targetFPR.025,rollingbottom+oversizedincomingfold. No new controls.
Read campaign-status.json and each runs/LETTER/tracked-service.status; do not
infer completion from this checkpoint. Each child verifies exact completed
predecessor+hashes/inactive PIDs/device before replacing authorized raw2TiB.

Initial C unit axiom-ycsb-postload-shared-cache-bcd-idle-tdwb42h0-c.service
started2026-09-23T14:45:13Z; servicePID1349249/startticks58511519.
At14:45:23Z normal fresh-device settle; nativePIDnotyetstarted. Next: confirm
nativePID, monitor/report every40–50s through load+workload+cleanup; inspect
cache/memtable joint bounds, idle tail release, CPU/I/O and rates. Continue
through queued A/B/D. Analyze vs existing original-policy matching arms; retain
all results and do not claim wins from early windows. If a candidate fails,
record its evidence then execute the next supported in-scope fix.

Root had<900MiB free. An old inactive August perf capture was losslessly
compressed and decompressed SHA verified; rootnow~2GiB. All evidence remains on
root, see space-preservation.md. No AWS resize or deletion of results/logs.
