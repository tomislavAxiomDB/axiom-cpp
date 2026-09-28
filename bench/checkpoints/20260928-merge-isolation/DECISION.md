# Merge interference correction from checkpoint 6e1d495

Parent request: preserve useful throughput and scan coalescence while removing
merge-induced foreground stalls. User rejected the first pacing candidate and
requested rollback and a correct implementation on 2026-09-28. Engine source
and tests were restored byte-for-byte to 6e1d495 before this candidate.

Rejected candidate and evidence remain on root:
/home/ubuntu/axiom-rejected-merge-pacing.20260928.yJefIiRV
/home/ubuntu/axiom-merge-paced-run.20260928.kxmrea70
Stop request05:19:30Z bound exclusively to child unit
axiom-ycsb-eval-static-phases-growth-kxmrea70-axiom-on.service,
main1301544/startticks97927644, native1301691/startticks97934614.
Guarded stop succeeded; processes absent, raw permissionsroot:disk0660.
Coordinator halted without retry. Its AssertionError is the completion guard
rejecting an intentionally stopped run, not a database assertion failure.
That stop request is exhausted and must not affect any replacement.

Decision-driving evidence:
- Baseline final200k losses overlap optional resident folds, despite existing
  buffer-share admission. Geometric batches bypass recurring rewrite economics.
- Rejected byte-pacing candidate completed the first100k step without losses,
  but first200k at584s rejected610,763 vs baseline153,871 at the matched point.
- A required~0.9GB merge overlapped an optional344.5GB-input merge; writes jumped
  from~434MiB/s to2143MiB/s during the first loss burst. Existing global
  in_flight_compactions>1 bypass removes throttling, whether or not the required
  job depends on that optional output. The long optional range tasks otherwise
  can occupy all8 shared workers while sleeping in byte admission.

Replacement dependency design:
1. Required and optional range batches share the SAME bounded executor. Reserve
   progress capacity from optional range ownership; do not add worker threads,
   nested merge stacks, live range workspaces, or unbounded queues. A required
   batch must complete while optional producers remain held in admission.
   Idle reserved range capacity may still perform existing independent route
   helper work. Preserve ordinal execution, joins, errors and reclamation.
2. Remove the unrelated-concurrent-job escape. Restrict acceleration to actual
   shutdown/flush/dependency pressure, retaining forward progress. Rate and
   concurrency admission remain before shared read/write queue locks; completion
   never waits for policy. Record why any escape happens, not one opaque count.
3. Price recurring resident rewrite work for ALL optional resident targets,
   not only exceptions to geometric batching. Foreground scan relief must pay
   that work under the current Get/write mix. Do not charge the entire unrelated
   point stream as a fixed per-target rewrite cost, nor disable scan coalescence.
   Geometry, run capacities, ordering, routing/recovery and required work stay
   unchanged. Keep pure-scan and mixed-write scenarios in directed policy tests.

Implementation and qualification complete: all26 engine gates PASS, including
the new deterministic same-executor test with optional ranges blocked by both
outstanding-I/O admission and explicit zero byte rate. Required ranges execute
real shared-pipeline reads while those optional ranges remain held. Exceptions
drain siblings, worker bounds stay fixed, and route/recovery gates pass.
Native variable content, grow/shrink, scans, six reopens, and10M offered
load/accounting/generator gates also PASS. Driver/adapters are unchanged.
Durable qualified build: /home/ubuntu/axiom-merge-isolation.20260928.vyHzzhKp.

Next: RUN the fresh5B extended candidate against the existing baseline, with
exact stopped-predecessor guard plus separately verified completed anchor.
No new control or competitor rerun.
Acceptance requires measured improvement including high-rate useful completions,
tails/rejections, scan work, HWM, routing bounds, and cleanup. A passing test or
benchmark launch is not completion. The broader evaluation remains unfinished.

Candidate2 actual run: /home/ubuntu/axiom-merge-isolated-run.20260928.g5uh29i0.
Load5B1969.424198s=2,538,813.124/s, -3.6805% versus baseline(singletrial).
Workload epoch1790576503419516us; scheduledend08:21:43Z, then cleanup.
At364.074088s first100k:36,415,491completed,zero rejections. Baseline sample
364.075946s also100k/zero losses. Live weighted response mean0.231066ms vs
2.095015ms; Get execution mean141.427us vs346.753us. Provisional and different
merge histories: useful early interference evidence, NOT high-rate acceptance.
Two initial optional jobs completed with byte pacing andzero dependency escapes;
79,808,077,824B and9,305,059,328B payload respectively. This is actual logged
traffic, not an inferred configured rate. Preserve all late-phase and cleanup
costs when judging the replacement. Read-only observers in this checkpoint.

User asked why second-step Get execution is slower while queueing improves.
At matched224s in200k: native Get158us vs128us baseline; response0.199ms
vs3.086ms. Generator queue wait is OUTSIDE native execution; disk waits are
INSIDE it. Candidate wallwindow1250..1500s compaction791MiB/s vs79 baseline,
scanread872vs704MiB/s,11.45vs3.98runs/scan. This is interval traffic, NOT
total-work amplification. Comparable huge promotion: baseline319.819GiB input,
producer491.408..628.943s (137.536s); candidate310.993GiB starts1159.683s and
still active at1980s. Earlier comparisons also differ in maintenance timing.
Baseline requiredbottom starts267.933s/ends487.469s, NOT867s (that867s episode
belonged to rejectedcandidate1). Candidate requiredbottom929.627..1155.609s.

Non-stopping read-only capture of EXISTING IoAccount numeric counters (no
injected call, debugger attach, process stop, DB file access or engine change)
saved in campaignroot get-io-before.json andget-io-after.json. Exact PID/start,
binary inode, ELF symbol+size and mapping checked; reads took11.3us/14.9us.
76.285s interval: physicalGet159153IOPS,mean147.898us; compactread404.828MiB/s,
compactwrite401.848MiB/s,scan895.429MiB/s. Get reads issued withzero compact
reads ANDzero background writes:mean124.903us,8,318,245reads. Withzero compact
reads andone background write:254.213us,1,296,386reads. Conditioning describes
issue-time overlap, not randomized causality or guarantees acrosswhole syscall.
Sampledpreemption272of189708reads; not evidence for a dominant CPU regression.
Matched residualdeviceRead afterscan/compaction is4013.5vs3896.6bytes/completed
Get (~3% higher), includesunclassified reads andslightlydifferent boundaries;
NOT an exact Get-read/FPR counter. Supports sustaineddeviceinterference, not a
23% increase in Getreadcount. Next compare recentnativeGet intervals before/
after pacedmerge completion, then high-rate useful work andfinaldebt. Do not
declare accepting a burstiness/steady-latencytradeoff untilfullrun measured.

Update 2026-09-28T07:01Z: large optional bucket57 producer completed at
1986.66085s, elapsed826.977467s versus baseline137.53591s. Admitted payload
668,615,495,680B; all required-progress/close/feeder/geometry escape counters0.
Recent native Get execution after completion:125.678us over2046..2106s,
127.251us over2261..2321s,126.632us over2317..2377s, near baseline128us.
Compaction writes fell from~400MiB/s to ordinary small-job levels. This strongly
supports sustained I/O interference during the paced merge, not a permanent Get
CPU regression; conditioning/timing alone are not randomized causal isolation.
Direct cumulative scan-telemetry deltas at workload0..2300s (nearest samples,
boundary error<0.4s): candidate compaction read916.02264GiB/write911.24463GiB,
baseline962.58687/957.01691GiB. Total compaction traffic is4.81% LOWER so far,
despite the much-higher instantaneous rate after baseline's huge merge ended.
Scan bytes1430.67999vs1216.34756GiB (+17.62%);10,194,790vs10,186,372scans;
37.879vs31.673pages/scan. Slower consolidation has a real scan-work cost.
At2377.525s candidate second200k phase235,536,798completed/zero rejected;
full high-rate/return phases and cleanup remain outstanding. No stop or restart.

User asks p99: at2610.588s completed-request Get response p99 live log2-us
bounds:100k2048..4095us vs baseline final6643us;200k512..1023us vs201855us;
first350k through210.588s131072..262143us vs matched baseline262144..524287us.
Native Get execution p99 at350k256..511us in BOTH. Queue dominates response
tail. Early350k candidate meanresponse was worse despite this better p99:
moderate stalls can affect more requests while the most extreme tail improves.
Do not confuse means, quantiles, native execution or response latency. Rejected
requests are excluded from completion-latency histograms and reported separately.
Live histogram/counter snapshots occasionally differ by one concurrent update;
use histogram population, expose discrepancy, do not invent exact percentiles.
High-resolution HDR percentiles are emitted at final run completion.

Update07:22Z: first350k phase drained413,622,179completed/420,035,403offered,
6,413,224rejected=1.526829%; baseline410,262,344complete/9,773,059rejected
(2.326723%). Totalcompleted/1200=344685.149/s vs341885.287/s, +0.819% useful
completions; exact deadline metric remains final-run output. Get mean31.63116ms
vs17.01179ms; nativeGetmean199.472us vs182.326us. Candidate Get responsep99
livebounds131.072..262.143ms vs baseline394.239ms; nativep99bounds256..511us
vs529us. Confirms mixed mean/tail outcome, not universal improvement.
Candidate late350k dip overlaps optional tier2 bucket51 production3361.843..
3395.965s,34.122082s,35,578,888,192B admittedpayload andall escapes0. Lastminute
322k/s during this episode recovered349k/s afterward. No engine failures.
500k step now active; returning350/200k and cleanup still required. User asked
for completed references plus candidate means/p99 table; savedlatency-reference.md.

Update07:42Z:500k drained428,470,651completed/599,980,638offered,
171,509,987rejected(28.585920%), versus baseline426,554,483completed;
useful completions+0.449%, essentially matched capacity, not a large speedup.
Getmean183.752508ms vs184.521219ms; nativeGetmean226.028us vs215.992us.
Responsep99livebounds262.144..524.287ms cannot rank precisely against baseline
430.335ms. Worker occupancy during first233s averages67.2nativeGet and28.2scan
clients(candidate), with writes~0.16clients; includes I/O wait, NOT CPU cores.
Scanmean2575.6us vs2495.7us baseline;33.557vs31.747pages/scan. Both saturated
at~95.5of96native service clients. Opening capacity gap was not write blocking.
Late500k dip overlapped optionaltier2 bucket51: producer4669.840..4716.840s,
46.999590s,50,335,535,104B admittedpayload,all escapes0. Native traffic and
recent throughput recovered afterward.500k averaged357058.876totalcompleted/s;
exact deadline-completed figure remains final-run metric (accepted tail differs).
At4841s returning350k already active; no stop. Finalreturn200k is critical to
the original tail/rejection failure; continue through final validation/cleanup.

User asks whether original return-to-low-rate p99 was carry-over foreground
queueing after higher completed work at500k. Direct original one-second samples:
500->350k queue63348 at+0.191s,14192 at+2.192s,4 at+3.192s,first0 at+5.193s;
only851rejections byfirstempty vs14,640,924bylastphase sample. Final200k begins
withqueue2; first0at+3.575s andfirst rejection onlyat+152.622s. Thus not sustained
unrecovered request backlog. Earlier analysis:98.8%of final200k rejections overlap
three lateroptional folds, queue drains between. Same65536requestcapacity on all
engines; higher completions do not allow Axiom a larger outstanding queue.
Indirect maintenance debt/history remains a real comparability caveat. Actual
500k-phase completedINSERT+UPDATE: baselineAxiom60,069,629, Rocks42,297,659,
Splinter34,687,953, candidate60,377,017. Candidate initial350k writes57,908,182
vsbaseline57,439,575. Candidate completes MOREwrites inbothhighphases, so better
returntails cannot be credited simply to fewer accepted earlier writes. This
does not equate maintenance work/physicalbytes acrossengines or isolate causality.

User authorization update: finish this candidate, preserve baseline/candidate as
selectable operating modes, qualify and commit the incremental update; then
continue reducing mean latency while retaining the tail gains. No push requested.
Do not stop at the commit. Current source is hardwired; selection must be built
and verified rather than merely described. No engine edits/builds during the
active measured run. Existing baseline remains the control; no new control run.
At08:09Z return350k is drained:414,215,921completed/5,778,307rejected,
1.375806% rejects, +2.1864%useful completions versusbaseline405,353,304.
Getmean30.374043144ms versus24.238351ms, livep99bounds131.072..262.143ms
versus495.871ms. Final200k at436.725s:87,339,196complete/zero rejects,
recent200,012/s, HWM9.531853GiB. Continue through cleanup/finalHDR/gates.
