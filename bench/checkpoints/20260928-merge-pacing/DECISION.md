# Optional mixed-read merge pacing

Parent request 2026-09-28: commit current work, then improve merge behavior
without sacrificing useful throughput or the scan-coalescing policies.
Checkpoint commit: 6e1d495 (not pushed). Broader evaluation remains unfinished.

Evidence: growth-resource-findings.md in the preceding frontier checkpoint.
98.8% of final Axiom200k-step losses overlap three optional tier2->tier3 resident
folds, roughly51–56GiB payload I/O per job. Existing buffer-share throttle was
active, with zero required-progress bypass samples on the first job, yet burst
traffic displaced foreground service. CPU versus device/dependency contribution
within the producer work remains unresolved.

Candidate1 changes execution ONLY: retain all target selection, economics,
geometry, run capacities, merge algorithms and output/recovery publication.
Mixed Get+scan optional jobs get a byte issuance schedule, independent of buffer
capacity, at (foreground scan+point read bytes/s)*existing OptionalIoShare().
That share already responds to Get service degradation and competing write
traffic. No hypothetical repeated rewrites enter current execution pacing.
Scan-only, point-only and idle retain previous behavior. Required/close/dependency
bypass clears pacing debt. No benchmark-queue feedback or harness changes.

Dependency chain: range producer -> byte/concurrency admission -> existing
reader/writer queue -> I/O completion -> release -> usual publication/reclamation.
Both gates precede shared read capacity and writer queue locks. Completion workers
never wait for pacing; independent required reads/flush writers bypass it. Existing
worker/dependency escape checks remain. No new thread, queue, buffer or per-key
state. Burst allowance is2ms of the current byte rate, plus at most one wide
request whose full bytes become debt; idle time cannot accumulate excess credit.

Tests: deterministic synthetic-clock pacing, oversize requests, bounded idle burst,
rate changes, required bypass, completion without debt erasure; real read/write
queue tests prove required work progresses while optional issuance waits. Existing
scan policy, geometry, close, content/visibility and crash gates are retained.

Build scratch /mnt/nvme1/axiom-merge-pacing.crwef7Y6/build; durable root
/home/ubuntu/axiom-merge-pacing.20260928.crwef7Y6. Reuse frozen extended common
driver and adapters; replace engine library only. Native qualification precedes
fresh5B/two-hour extended Axiom comparison against completed x0nnr9_k baseline.
No new control run. Same5B/16load/96service/WALoff/FPR2.5%/608MiB sharing/64KiB floor.

Acceptance: materially fewer final-step rejections/tails, without loss of useful
high-rate completions, scan work, load throughput or memory bounds; include
cleanup and topology/debt. Single-run variation must be disclosed. Do not declare
success from unit tests or a favorable early interval. If inadequate, use the
result to choose between pacing refinement, optional resident-fold economics,
and focused CPU/dependency profiling. Old46 sweeps remain deferred.

## Qualification and active measurement

All23 engine gates passed, including paced required-work bypass tests and
route/rolling crash checks. Native ordered variable-KV content, interleaved
inserts/scans, grow/shrink, six clean reopens and10M offered qualification PASS.
Candidate binary SHA256:
0d876a774e149d63351422be612b91cda0164ba45a967ed7e0eb5726f7cc4f4b.
No throughput claim follows from these tests.

Actual detached root /home/ubuntu/axiom-merge-paced-run.20260928.kxmrea70,
coordinatoraxiom-ycsb-merge-paced-kxmrea70.service PID1301525.
Childgrowth.growth-kxmrea70/runs/axiom-on-growth-kxmrea70; service
axiom-ycsb-eval-static-phases-growth-kxmrea70-axiom-on.service PID1301544,
startticks97927644,started04:14:35Z. Native1301691/startticks97934614,
wrapper1301688,cpu_io_begin_us1790568944368526 (~04:15:44Z).
Raw identity/2TiB discard/format guard passed; standard60s quiet period retained.
At39.005833s load147,260,834/5B,3,775,354inserts/s average; early only.
No stop request; continue through complete workload, cleanup and validation.
Source/build immutable for this arm; new economics changes wait for its result.

Root headroom reclaimed via verified lossless archives (old b94 build directory
and six old backup inventory/listing files), receipt
/home/ubuntu/axiom-merge-headroom.20260928.oZ2RRd5i/restore.txt.
Root archives are verified durable copies; redundant raw copies retained onNVMe.
Benchmark logs/results untouched. No pushes or second commit of candidate yet.

## Live measurement checkpoint

Candidate 5B load completed in 1949.572375s (2,564,664.982 inserts/s),
versus baseline 1896.939281s (2,635,825.010/s): approximately 2.7% lower
throughput in this single trial. This is not a load improvement. Required load
merge producer spans included 198GiB/68s and 323GiB/112s; pure loading does not
engage the new mixed-read optional byte rate. No causal attribution of the
load difference to the candidate is established. Native identity unchanged.
The six-step two-hour workload has started at 100k offered/s, initial zero
rejections. Continue every step and cleanup before accepting/rejecting the
candidate. Root still approximately 1.2GiB available. No stop request.

At workload1395.30s: first100k step complete119,991,714, zero rejections.
Second200k step38,627,978 completed/195.30s;430,855 rejections, all in samples
1218.255..1223.256s. Already exceeds baseline whole first200k-step losses.
Queue drained afterward; recent199,947/s. HWM9.54468GiB versus baseline9.45642.
Run epoch1790570894009430us. Optional source-tier3 job bucket-57 input
344,518,950,912B began1790571988336020us (~1094.33s), still active at checkpoint.
Required small merge bucket-35 producer1216.997..1222.664s overlaps losses.
Sampled1217..1224 device3089MiB/s reads+2143MiB/s writes, versus preceding
1200..1215 1982+434MiB/s. Existing in_flight_compactions>1 bypass is a strong
candidate explanation, not yet confirmed by optional job's final counters.
It exists to release shared range workers for required work: do not simply
delete without proving independent required-work progress. This exposes a
possible limit of byte pacing alone; continue frozen candidate to measure full
effects, then choose an evidence-backed follow-up, rather than declare success.
Large required bottom deepen bucket-65 input559,178,747,904B completed its
producer span867.75..1090.06s (222.31s), with zero first-step losses. Preserve
this distinct path and its memory peak, not misattribute it to optional pacing.
