# Growing, variable-KV MixGraph-derived sweep

Updated 2026-09-27T23:46Z. ALL THREE EXTENDED ARMS COMPLETE/PASS.
This is the SECOND sweep, not the completed original-model two-hour reference
in `aging-mixgraph-results.md`. Matching extended Rocks result is now complete.

Contract: `GROWTH-VARIABLE-KV.md`. Evidence root:
`/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k`.
Child: `growth.growth-x0nnr9-k`; result arms under its `runs/` directory.
Coordinator `axiom-ycsb-growth-variable-x0nnr9-k.service` (PID1047369).
Same qualified native engine/adapter objects; common driver extended and tested.

Final combined evidence is in the guarded Splinter-only continuation root
`/home/ubuntu/axiom-growth-splinter.20260927.ogp8nabu/comparison.json`.
Its coordinator is inactive, stateGROWTH_VARIABLE_KV_COMPLETE. Both original
Axiom/Rocks result paths remain unchanged; original coordinatorHALTED records
the pre-native Splinter setup failure, not failure of either completed engine.
Final comparison, Splinter completed-results and analysis manifests independently
verifiedPASS; device permissions restoredroot:disk0660; no measured job active.

## Final three-way result

All engines:2,040,023,840offered arrivals, exactstream8670319918756205816;
all18 generator gatesPASS. Rates below count completions before each deadline;
late accepted work remains in total completions and run time. No failures hidden.

| Metric | Axiom ON | Rocks | Splinter6GiB |
|---|---:|---:|---:|
| Load inserts/s | 2,635,825.010 | 958,848.265 | 3,448,654.141 |
| 100k offered, deadline tx/s | 99,993.083 | 99,721.138 | 99,993.072 |
| 200k offered, deadline tx/s | 199,790.183 | 199,652.114 | 199,383.356 |
| 350k offered, deadline tx/s | 341,885.232 | 248,124.633 | 210,687.039 |
| 500k offered, deadline tx/s | 355,407.378 | 245,993.396 | 203,066.548 |
| Return350k, deadline tx/s | 337,794.359 | 249,074.783 | 198,590.928 |
| Return200k, deadline tx/s | 198,134.853 | 199,839.593 | 195,994.755 |
| Completed operations | 1,839,671,951 | 1,491,083,825 | 1,329,521,395 |
| Rejected arrivals | 200,351,889 | 548,940,015 | 710,502,445 |
| Whole-schedule completed tx/s | 255,509.430 | 207,093.680 | 184,646.322 |
| Process-exit RSS HWM GiB | 9.456417 | 11.974697 | 9.372974 |
| Highest observed live VmHWM GiB | 9.456417 | 11.974697 | 9.381237 |
| Cleanup seconds | 8.223020 | 0.276981 | 1.338380 |

Axiom completed23.3787%more operations than Rocks and38.3710%more than Splinter.
Splinter wins load and uses slightly less measured peakRSS than Axiom; Axiom
uses21.0300%less HWM than Rocks. No universal throughput/memory/latency win.
Splinter time.log/wait4 HWM9,828,276KiB versus observedproc/status9,836,940KiB:
8,664KiB discrepancy retained, cause not established. Do not substitute finalRSS
or nominalcachecapacity for these lifetime peaks. Original reference showed a
similarly small live/exit discrepancy; neither is silently discarded.

### Latency and overload

| Offered tx/s | Axiom mean response ms | Rocks mean response ms | Splinter mean response ms | Splinter rejected % |
|---:|---:|---:|---:|---:|
| 100,000 | 1.006880 | 12.315339 | 1.424182 | 0 |
| 200,000 | 4.689210 | 8.445558 | 15.877017 | 0.321657 |
| 350,000 | 17.056230 | 264.374733 | 311.398256 | 39.793151 |
| 500,000 | 184.598662 | 266.744092 | 323.109591 | 59.374441 |
| Return350,000 | 24.286306 | 263.427681 | 330.390883 | 43.243328 |
| Return200,000 | 11.855694 | 7.491734 | 311.000032 | 1.971089 |

Means weighted from exact response-nanosecond sums/completed counts over all
operation types. Rejected arrivals excluded from latency, explicitly retained
as separate outcomes. Offered-rate means are not maximum sustainable capacity.

| Final200k Get latency | Axiom | Rocks | Splinter |
|---|---:|---:|---:|
| Response median us | 117 | 137 | 323,583 |
| Response mean ms | 11.8278 | 7.3731 | 310.857 |
| Response p99 ms | 485.631 | 246.399 | 410.879 |
| Response p99.9 ms | 532.479 | 421.631 | 704.511 |
| Queue mean ms | 11.6875 | 7.21724 | 310.507 |
| Queue p99 ms | 484.863 | 246.143 | 410.623 |
| Native execution mean ms | 0.139187 | 0.154643 | 0.349428 |

Splinter's persistent queueing makes its median/mean much worse, even though
Axiom's intermittent spikes give Axiom a higher final p99. Different quantiles
answer different questions; do not use p99 alone to claim a universal ordering.
Follow-up counter/log analysis is in `growth-resource-findings.md`: 98.8% of
Axiom's final-step rejections fall in three episodes overlapping optional
tier2->tier3 resident-fold production and heavy read/write traffic. Precise
CPU/device/dependency attribution within those merges remains unresolved.

Splinter final native exit0/permissionsPASS23:43:09Z, validationPASS23:43:12Z.
Exactload1449.840951s;work7200.367621s;cleanup1.338380s;generatorp99us4/6/6/8/6/4.
UserCPU79,360.47s/system30,031.46s;minor faults4,701,263,major0. Final200k
235,259,260completed,4,730,410rejected. Actual initial value distribution identical
on all3:mean120.0012878656fieldbytes, key/value widths and serialization as below.
Splinter load/run32->16BG adapterclose/reopen2.44737s separately disclosed.

This completes the requested extended three-engine sweep, not the parent
comprehensive evaluation, repetitions, missing/new-key locality or durability.
Phase-separated resource rates and a recorded-telemetry breakdown of Axiom's
queueing episodes are now recorded in `growth-resource-findings.md` and its
reproducible analysis JSON. Amplification/causal profiles remain distinct open
work; these counters do not isolate per-Get or NAND amplification. Old46 stay deferred.

83% Get /7% overwrite /7% new insert /3% scan; variable16..256-byte keys and
40..1032-byte value fields, including initial load. Fields serialize with14
additional bytes. New keys interleave by rank/suffix, scans encounter successful
inserts; point Gets and overwrites remain initial-key-only. This does NOT cover
point locality on newly inserted keys. No unbounded per-key acknowledgement map.
Six1200s Poisson steps100k/200k/350k/500k/350k/200k, fresh5B each, WALoff,
directIO,16load/96service clients. Axiom608MiB pipeline/sharingON/64KiB obligatory
cache/FPR2.5%; Rocks64KiB blockcache; Splinter6GiB unifiedcache. Splinter's
disk-only arena is2048GiB within the authorized raw2TiB extent; memory unchanged.

## Completed Axiom arm

`runs/axiom-on-growth-x0nnr9-k`; service1049340/native1049466 exited0,
permissions restoredPASS17:44:34Z, validationPASS/finished17:44:38Z.
Rocks predecessor checks verified completed/analysis evidence before launch.
Exact offered stream hash **8670319918756205816**; preserve as integer/string.
All6 generator gates passed (producerp99us5/5/9/8/9/5).

| Metric | Axiom sharing ON |
|---|---:|
| Load inserts/s | 2,635,825.010363 |
| Load seconds | 1,896.939281 |
| Offered requests | 2,040,023,840 |
| Completed requests | 1,839,671,951 |
| Rejected arrivals | 200,351,889 |
| Workload seconds including accepted tail | 7,200.015873 |
| Whole-schedule completed tx/s | 255,509.429903 |
| Lifetime RSS HWM GiB | 9.456417 |
| Cleanup seconds | 8.223020 |

HWM9,915,772KiB is lifetime process-exit accounting, matching liveVmHWM, NOT
finalRSS or nominal cache budget. Lower-rate points are offered-load limited.
Overall throughput combines different demand steps, not a capacity estimate.

| Offered tx/s | Deadline-completed tx/s | Rejected % | Get response p99 ms | Get p99.9 ms | Scan response p99 ms |
|---:|---:|---:|---:|---:|---:|
| 100,000 | 99,993.083333 | 0 | 6.643 | 132.991 | 52.031 |
| 200,000 | 199,790.183333 | 0.118290 | 201.855 | 421.887 | 205.823 |
| 350,000 | 341,885.231667 | 2.326723 | 394.239 | 464.127 | 399.871 |
| 500,000 | 355,407.377500 | 28.905292 | 430.335 | 587.775 | 438.271 |
| Return350,000 | 337,794.359167 | 3.485982 | 495.871 | 582.655 | 501.247 |
| Return200,000 | 198,134.853333 | 0.928297 | 485.631 | 532.479 | 491.007 |

Response includes producer lag, queueing and native execution. Final200k Get
queuep99=484.863ms versus nativeexecutionp99=.736ms. Near-target throughput
does not eliminate substantial tails or intermittent queue overflow. Rejected
arrivals never entered the native engine; they are not native errors/timeouts.

Successful native workload operations:128,909,254newINSERT;128,995,863UPDATE;
1,526,562,919READ;55,203,915SCAN. Actual initial keybytes178,747,996,040
(35.749599208/key); fieldbytes600,006,439,328 (120.0012878656/value),
min40/max1032/p50=40/p95=520/p99=1032. With14-byte fieldserialization, initial
logicalKV bytes848,754,435,368 (169.7508870736/record), not on-device bytes.
The original reference was105B/record with no new inserts, so its faster load
and workload are NOT a same-data optimization regression comparison.

Observed issues retained for follow-up, without causal profiling/intervention:

- Load near3.407B barely advanced over54s while bucket57 merge partitions kept
  completing and device read/write each~3GiB/s. Foreground recovered afterward.
- During500k step, recent60s fell to~247k/s near elapsed4040s. Existingiostat
 16:51:57..59Z showed~281..283kreadIOPS,5.72..5.77KiB/read,~1582MiB/s reads,
 0writeIOPS and~45%iowait. Do not call that sampled interval a merge-write burst.
- Return350k and200k retained intermittent overflows/high response tails.

## Completed Rocks arm and two-way comparison

`runs/rocks-growth-x0nnr9-k` exited0, permissions/validation PASS21:12:51Z.
Exact offered stream hash8670319918756205816 matches Axiom. All6 generator
gates passed, producerp99us4/6/6/8/6/6. Load5214.589399s=958,848.265399inserts/s;
run7200.045038s;cleanup0.276981s. Completed1,491,083,825 of2,040,023,840 offered;
rejected548,940,015; whole-schedule207,093.680266tx/s. Lifetime exitHWM
12,556,380KiB=11.974697GiB, matching observed live maximum, not finalRSS.
UserCPU138,513.01s/system45,390.61s;minor faults156,463,993;major0.

| Offered tx/s | Axiom deadline tx/s | Rocks deadline tx/s | Axiom rejected % | Rocks rejected % | Rocks Get p99 ms | Rocks Get p99.9 ms | Rocks Scan p99 ms |
|---:|---:|---:|---:|---:|---:|---:|---:|
| 100,000 | 99,993.083333 | 99,721.138333 | 0 | 0.271953 | 728.063 | 926.207 | 736.767 |
| 200,000 | 199,790.183333 | 199,652.114167 | 0.118290 | 0.187304 | 270.335 | 520.447 | 278.271 |
| 350,000 | 341,885.231667 | 248,124.633333 | 2.326723 | 29.097598 | 389.887 | 470.015 | 399.359 |
| 500,000 | 355,407.377500 | 245,993.395833 | 28.905292 | 50.788794 | 372.479 | 507.903 | 397.567 |
| Return350,000 | 337,794.359167 | 249,074.782500 | 3.485982 | 28.819172 | 369.407 | 468.991 | 385.279 |
| Return200,000 | 198,134.853333 | 199,839.592500 | 0.928297 | 0.075880 | 246.399 | 421.631 | 256.127 |

Axiom completed23.3787%more operations overall at21.0300%less processHWM;
500k deadline throughput44.4784%higher. Not every metric favors Axiom: Rocks
final200k throughput/rejections better, and later-step response tails often
lower. Identical offered streams do not imply identical accepted DB histories
after overload. Single chronological trials, not statistical significance.

Final200k mean latency comparison, weighted from exact histogram sums/counts
over completed operations (rejected arrivals excluded, separately reported):

| Mean latency ms | Axiom | Rocks |
|---|---:|---:|
| All operation response | 11.855694 | 7.491734 |
| All operation queue wait | 11.690570 | 7.219711 |
| All operation execution | 0.163958 | 0.270796 |
| Get response | 11.8278 | 7.3731 |
| Get queue wait | 11.6875 | 7.21724 |
| Get execution | 0.139187 | 0.154643 |

Both Get queue medians3us; Axiom queuep95=14us/p99=484863us versus Rocks
165us/246143us. Axiom Get responsep50/p95=117/427us versus Rocks137/599us.
Repeated overflow episodes, with queues draining between, not simply one
undrained prior-step backlog. This identifies bursty queueing as immediate
response-latency cost, NOT the underlying cause of worker service interruptions.
Do not automatically attribute it to compaction; no concurrent causal profiling.

Splinter's original launch refused `discard-scope` BEFORE any native process,
discard or permission change: runner/engine/validator correctly selected2048GiB,
but inherited launch metadata still supplied1128GiB. Both completed arms and the
failed packet are immutable/preserved. Fixed the working launch helper to accept
an explicit bounded extent and require exact runner-capacity agreement; original
default unchanged. Offline regression tests cover growth2048GiB, default1128GiB,
mismatches, invalid types and out-of-authorized-range sizes. No engine changes.

Guarded Splinter-only continuation:
`/home/ubuntu/axiom-growth-splinter.20260927.ogp8nabu`, coordinator
`axiom-ycsb-growth-splinter-ogp8nabu.service`,PID1242478,started21:17:44Z.
Child`growth.growth-ogp8nabu/runs/splinter-growth-ogp8nabu`, service
`axiom-ycsb-eval-static-phases-growth-ogp8nabu-splinter.service`,PID1242505,
ticks95426796,started21:17:46Z. Authorized raw2TiB preparation completed21:17:55Z;
6GiBcache unchanged; no prewrite. Native1242629/ticks95433744,wrapper1242626,
cpu_io_begin_us1790543935663632 (~21:18:55Z). At35.007257s170,327,113/5B,
4,865,480.120inserts/s cumulative,liveHWM9,042,956KiB (~8.62GiB); early notfinal.
Fresh5B load subsequently completed1449.840951s (~3,448,654inserts/s).
Load/run adapter32->16BG close1.30239s+open1.14498s=2.44737s, separately
reported. Two-hour workload began~21:43:08Z, expectedend~23:43:08Z. Opening
6.001152764s600,305completed,0rejected,queue0;liveHWM9,477,712KiB (~9.04GiB).
First100k step completed119,991,714/119,991,714offered,0rejected. At1230.249861707s
second200k step6,047,999completed,0rejected,queue0 (199,934.765tx/s earlyaverage).
Second200k step then completed239,260,107 of240,032,187offered,772,080rejected
(~.321657%);completed/1200s199,383.4225tx/s, finaldeadlineratepending.
First350k step at2437.531346899s8,097,527completed,4,973,460rejected,queue65530,
215,753.701tx/s opening38s average (not final). PeakRSS last9,769,164KiB (~9.32GiB).
First350k step then completed252,890,079 of420,035,403offered,167,145,324rejected
(~39.79%);completed/1200s210,741.7325tx/s, finaldeadlinepending.
Fourth500k step active at3608.833s1,750,722completed,2,599,064rejected,queue65534;
opening9s only. PeakRSS last9,783,392KiB (~9.33GiB).
Fourth500k step completed243,745,490 of599,980,638offered,356,235,148rejected
(~59.37%);completed/1200s203,121.241667tx/s, finaldeadlinepending.
Return350k step at4817.164s3,424,968completed,2,515,470rejected,queue65534,
199,539.490tx/s opening17s average. PeakRSS last9,791,008KiB (~9.34GiB).
Return350k step completed238,374,745 of419,994,228offered,181,619,483rejected
(~43.24%);completed/1200s198,645.620833tx/s, finaldeadlinepending. Final200k
step active since6000s, queue stillnearlyfull at6001.503s. PeakRSS last9,801,068KiB
(~9.35GiB); await final accounting, no engineinterventions.
The new coordinator retains/reuses both completed reports and will produce the
combined three-way comparison; no Axiom/Rocks repeat, no automatic retries.
Original coordinator remains HALTED with failed setup evidence, not an engine
failure. Continue monitoring fresh5B then7200s, cleanup/validation and report.

## Historical progress and scratch retirement

Provisional Rocks load comparison, checked2026-09-27T18:47Z from each arm's
existing`load_sample`records. First sample at/above threshold, recent interval
is~60.007seconds ending there; not best-window selection. Original reference
is`axiom-mixgraph-aging.20260927.zhmxri2x/runs/rocks-zhmxri2x`.

| Loaded records | Original recent inserts/s | Extended recent inserts/s | Original elapsed s | Extended elapsed s |
|---|---:|---:|---:|---:|
| 0.5B | 1,259,127 | 1,356,900 | 394.043 | 354.039 |
| 1B | 1,227,451 | 1,227,677 | 801.090 | 748.088 |
| 2B | 1,203,401 | 1,044,468 | 1,625.193 | 1,624.191 |
| 3B | 1,218,482 | 972,336 | 2,453.301 | 2,609.311 |
| 3.5B | 1,197,415 | 842,765 | 2,868.350 | 3,151.377 |
| 3.8B | 1,183,462 | 786,723 | 3,118.378 | 3,515.423 |

Extended initially faster; elapsed advantage gone around2B; recent records/s
~33.5%lower at3.8B. However, initial logical records are61.7%larger, so at3.8B
estimated logical input is~134MB/s extended versus124MB/s reference. This is
not proof of an earlier pathological bottleneck or a same-data regression.
Those matched-count rates are milestone measurements, not full-load averages.

Rocks load subsequently completed in5214.589399s (~958,848inserts/s);
prepare_for_run26us. Twohour offeredworkload began~19:12:48Z, expectedend
~21:12:48Z. First100k step completed119,665,393 of119,991,714offered,
326,321rejected (all observed by32s). Second200k step completed239,582,597
of240,032,187offered;449,590rejected (~0.187304%). Completed/1200s=
199,652.164167tx/s includes boundary drain; final deadline rate pending.
First350k step completed297,815,191 of420,035,403offered;122,220,212rejected
(~29.10%). Completed/1200s=248,179.325833tx/s includes boundary drain;
final deadline rate pending. Fourth500k step completed295,257,707 of599,980,638
offered;304,722,931rejected (~50.79%). Completed/1200s=246,048.089167tx/s
includes boundary drain; final deadline rate pending. Return350k step completed
298,955,370 of419,994,228offered;121,038,858rejected (~28.82%). Completed/1200s=
249,129.475tx/s includes boundary drain. Final200k step active since6000s;
at6002.495s 499,418completed,8rejected,queue1.
LiveHWM12,510,036KiB (~11.93GiB), not final. Await full nativeexit, accounting
and generator gates.

Rocks unit`axiom-ycsb-eval-static-phases-growth-x0nnr9-k-rocks.service`,
service1146197/ticks94148846 launched17:44:46Z; native1146303/ticks94155484,
wrapper1146300,cpu_io_begin_us1790531153061870 (~17:45:53Z).
Load44.004819s:64,607,652records,1,468,194.927inserts/s; EARLY, not final.
Splinter will follow serially. Continue monitoring/validation; no stop request.

Before this Rocks arm, guarded cleanup removed completed reference database
scratch `/mnt/nvme1/axiom-5b-af64-data.rocks-zhmxri2x/db`:4,575files,
568,469,655,455bytes, unrecoverableDBcontents. All result/log artifacts retained;
metadata archived and hash recorded in child`retired-rocks-scratch.json`.
User informed. Root~1.6GiB/NVMe1~1.8TiB free after retirement.

Remaining: matching extendedRocks/Splinter runs, exact offeredstream match,
final three-way report. Parent comprehensive evaluation, repetitions, newest-key
point locality and crash/durability coverage remain unfinished; old46 sensitivity
trials remain deferred. Do not restart them implicitly.
