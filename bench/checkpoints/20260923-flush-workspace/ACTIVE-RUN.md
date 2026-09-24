# COMPLETED: funded flush workspace, fresh 32x

Later user request "do64x": the separate64x run completed03:35:21Z,exit0,PASS.
See ../20260923-flush-workspace-64x/RESULTS.md for final comparison.
The32x completion record below is unchanged historical evidence, not a stop target.

User explicitly: "I WANT YOU TO BUILD THE FIX AND LAUNCH IT" after stopping
the old unchanged32x. Implemented, launched and verified through load/A/cleanup.
Full results and caveats are in RESULTS.md. Finished2026-09-23T02:44:50Z,
native/serviceexit0,validationPASS. Nothing remains running or queued.

Result: /home/ubuntu/axiom-flush-workspace-32x.20260923.2ehnuwwy
USER unit: axiom-ycsb-postload-flush-workspace-32x-2ehnuwwy.service
Service started2026-09-23T02:19:58Z, tracked start02:19:59Z.
Runner/mainPID965660, start_ticks54040049. Native965862/start_ticks54046905,
wrapper965859; native load began02:21:07Z. Startup exact32x budgets,64KiB cache,
WALoff,rawdirect and fresh replay0 files/hashes verified. Funded minimum slice
3981312bytes (3.796875MiB); executable verified against frozen SHA below.
Fresh raw headerPASS02:20:06Z; retained60s quiet before load.
Native binary SHA256:
b97845e6dee10ac3d87b5508da10baeafd50a962842d5c6bfc75943bb5200652
Source basea2de03a plus frozen source.patch and source-additions.tar.gz.
Engine remains V39-derived; descriptive candidate label reserved-flush-workspace.

Settings unchanged from stopped32x:5B fresh load +1B workloadA,16/96 clients,
382730240 bytes per shard,20401094656 total pipeline,adaptive32->16 shards,
WALoff,64KiB microcache,rollingbottom and oversizedpolicyON, rawdirect nvme2n1.
No profiler/harness/host changes, no RSS cap. Exact guarded2TiB disposable
scratch replaced after predecessor identity, stopped-results hashes, closed
device and restored permissions checks. All source/binaries/results on root.

Code: include/flush_workspace.h conservative shape estimator and up-front
page-rounded1/1024 grant carve-out; MemtableSet owns slice, shard resident caps
exclude it, logical lookup geometry unchanged. GetMemoryUsage budgets the
slice. Coalesced flushes sum only their own owners. FlushSortedRanges admits
against legacy512KiB + live reserved slice, with wide overflow arithmetic.
No new flush-time Reserve/wait/lock. Existing durability/publication unchanged.
Native [axiom-flush-workspace] records selected lanes/required/limit/reserved.

Verification:19 focused memory/concurrency/output/crash/recovery gates PASS
plus2 runner tests. First added disk fixture used1-page chunks whose estimate
exceeded its charged2MiB slice, correctly refusing admission before I/O; fixed
fixture to2-page chunks, still above512KiB and below funded allowance. Original
failed focused-gates.log retained; full final gates.log passes all19. No engine
correctness failure was concealed. Unit checks include observed32x shapes and
16/32/64 budgets,overflow,full-budget borrowing,RAII and unchanged slot geometry.

Lifecycle: OLD request02:01:38Z exhausted on old unit
axiom-ycsb-postload-v39-32x-axiom-a-5b-20260923-d59cd6c1.service
runner941853/native942033. Controller925647 halted/exited. No64x launched.
That stop request MUST NEVER be applied to this later replacement.
Replacement completed normally without any stop request. Service is inactive,
all trackedPIDs absent, raw device closed and restoredroot:disk0660. For any
future run, bind a new stop request to that exact identity; do not reuse these.

Control evidence:
- old32x partialroot /home/ubuntu/axiom-v39-large-pipeline.20260923.haal62_q/runs/32x
  last3,557,648,930 operations at1010s,3.522425M/s,observedHWM24.695591GiB.
  WorkloadA never started. Compare only matched partial intervals to that arm.
- completed16x in same campaign:load4.80455M/s,A1.96208M/s,HWM16.51379GiB,
  FPR5.1919%,bottom774M K35 +2.418B K37,other liveK37. Different memory budget.
- completed8x /home/ubuntu/axiom-v39-sweep-continuation.xx2oxkev/runs/8x.

Executable identity and startup configs have been verified. Actual large-flush
production is parallel: first61.319520M-record flush used4lanes and6.838845s
producer elapsed vs stopped32x61.371232M/33.711045s; second41.802720M took
4.453928s vs41.827648M/23.646516s. These are stage times, not full-run results.
Final checker saw213/213 parallel admissions,212 above the old cutoff,zero
serial fallbacks,all required<=funded limit. Load5B/945.532s=5.28803M/s;
A1B/467.898s=2.13722M/s;cleanup9.29854s;total1422.72854s.
Final kernelHWM27,940,696KiB=26.646324GiB. All19engine+2runner gates PASS.
29complete transient-routing profile checks,0violations; all reservations freed.
FPR5.3123%;routingBPE11.190369925excluding fences. GlobalfingerprintK37;
run40(815,718,432) andrun49(1,671,968,096) areK36;other live non-L0runsK37.
No oversizedfold claimed/committed. This is not a new compaction-policy win.

Root packet now also contains matched-stopped32x.json and load-device-bandwidth.json.
Candidate crossed old3,557,648,930insert endpoint between660and670s (old1010s).
At upper heartbeat candidate3.604738B/670s versus old3.557649B/1010s; enclosed
sample CPU16113.25s vs15548.40s,read1079.588GiB vs1034.786GiB,write1611.885GiB
vs1557.599GiB. Counts/background retirement differ; no exact interpolated claim.
This is primarily more parallel execution, not demonstrated reduced CPU work.

Remaining load stall around560-610s: L0 reached32runs while lower levels cleared;
topology at560s32,4,2,0;570-600s32,4,0,1;610s32,0,1,1;620s25,1,1,1.
Concurrent disk work remained high; don't confuse this with old serial flushing.
Second slow window near4.73B: at906s memtable reservation was at19GiB cap,
11.72GB immutable memtables and topology13,2,2,1. Not claimed same cause.

Completed-load device analysis:945.075s enclosed samples,4.002830GiB/s combined,
23.96483processCPUcores; below4GiB/s335.203s,below3GiB/s195.275s. Completed16x
had419.857s/240.022s respectively. Low bandwidth is not device utilization proof;
memory budgets differ. Final including-cleanup comparison:8.77% less elapsed
than16x,10.06% more load throughput,8.93% more A throughput. CPUtotal-1.01%,
loadCPU+0.58%;readbytes-15.20%,writebytes-13.95%. HWM+61.36%,routingBPEhigher,
FPRslightlyhigher;readmean/p99better,updatemean/p99worse. See RESULTS.md.

Requested fix and fresh32xverification complete. Input/manifest/completed-result
hashes verified. Comparison JSON, geometry/liveK,bandwidth and partialold32x
evidence preserved in root packet. No new commit/push asked.64x not queued.
Remaining L0/pipeline stalls are documented, not claimed eliminated. Any next
sweep should use this completed candidate; do not rerun unchanged controls
without explicit approval and do not resurrect the old halted controller.
