# STOPPED by user: V39 16x / 32x / 64x sweep

SUPERSEDING TASK: user subsequently explicitly requested building the workspace
fix and launching it. New candidate ACTIVE at
/home/ubuntu/axiom-flush-workspace-32x.20260923.2ehnuwwy; see
../20260923-flush-workspace/ACTIVE-RUN.md. The old stop is exhausted; never apply
it to new unit axiom-ycsb-postload-flush-workspace-32x-2ehnuwwy.service/PID965660.

AUTHORITATIVE UPDATE2026-09-23T02:03Z: user explicitly requested killing the
active run after diagnosing its serial-flush cutoff. Bound stop request at
02:01:38Z to32x status/unit/mainPID941853, invoked bench/stop_tracked_ycsb_run.sh.
32x stopped about02:02:22Z; controller HALTED02:02:24Z and exited. All original
controller/runner/wrapper/native PIDs absent; both USER units inactive.64x
NEVER LAUNCHED, no64x result directory. Do not restart this campaign or launch
the rejected queued configuration. No stop authority transfers to a future run.
Raw device closed, permissions automatically restored root:disk0660. No DB
files deleted or engine changes made. Full16x result remains valid/preserved.

32x last heartbeat02:02:20Z:3,557,648,930 inserts at1010s,3,522,424.683/s overall,
3,826,534.7/s over last60s. USER-STOPPED PARTIAL LOAD, not a completed5B result;
workloadA never began. See runs/32x/partial-stop-summary.json and the verified
partial-results.sha256. Native sampler records cumulative VmHWM; final time.log
is empty after SIGTERM. Shell FAILED/143 and controller non-completion text
are consequences of the requested stop, not a demonstrated database failure.

Diagnosis/design retained in FLUSH-SLOWDOWN.md. User asked whether to draw the
parallel-flush allowance from the pipeline budget; recommended a batch-sized
slice of the up-front set reservation, not a new flush-time blocking request.
That change is NOT IMPLEMENTED. The newest request was to stop, not to patch
the engine. Parent sweep was interrupted by user:16x complete,32x partial,
64x unrun. Any future continuation must use a new explicit authorization and
fresh tracked identities; never reuse this frozen controller/status.

Everything below is historical context from BEFORE the explicit stop:

UPDATE2026-09-23T01:45Z:16x COMPLETE, exit0/validationPASS/normal cleanup.
Load4.80455M/s (1040.68s), A1.96208M/s (509.664s), cleanup9.11078s,
HWM16.513790GiB, FPR5.1919%, routing10.206389BPE excluding fences.
K_GLOBAL37; bottom resident774,060,720 records remains K35 (2-bit lag), its
2,418,332,704-record sibling K37; all other live runs K37. No oversized fold
occurred: no policy claims/commits. Manifests and comparisons verified.
geometry.json, live-run-effective-k.json and load-device-bandwidth.json saved.

ACTIVE NOW32x, result campaign root/runs/32x, USER unit
axiom-ycsb-postload-v39-32x-axiom-a-5b-20260923-d59cd6c1.service;
started01:44:21Z, runner941853/start ticks53826303. Native942033/start ticks
53833274, wrapper942030; fresh load began01:45:30Z. Live executable SHA,
32x BOTH budgets, WALoff/cache65536, policyON and replay0 files/hashes verified.
64x remains queued. Do not
restart16x. No stop request applies. Initial16x identities below are history.

01:55Z diagnostic for user's sorting question: existing phase telemetry and
source establish a size-triggered parallel-flush fallback. The unchanged
FlushSortedRanges assembly workspace bound is fixed at512KiB, not scaled with
pipeline size. At32x the ~20.94M-record/3.036GB input already exceeds that
bound using JUST its conservative bitmap/control estimate, before chunk costs.
Near first1B records,16x has77 parallel2-lane and10 serial completed production
events;32x has36 serial andZERO parallel. Sorting job-wall totals68.43s vs85.88s,
production615.85s vs355.69s (overlapping job sums, not elapsed critical path).
Example32x41.83M records: sort2.214s, produce23.647s, producerCPU22.212s.
See FLUSH-SLOWDOWN.md. This is a real implementation bottleneck, not proof of
the entire run's slowdown or a counterfactual speedup. No profiler attached,
engine modified or running benchmark stopped for this explanation request.

Parent objective: finish all three fresh 5B load + 1B workload A arms, scaling
BOTH memtable and pipeline sizes; compare throughput, cleanup, HWM, actual
CPU/I/O, routing BPE, negative-probe FPR and live-run fingerprint K to prior
1x/2x/4x/8x. User explicitly added16x and reiterated scaling memtables too.
Do not stop after one arm or after merely launching the queue.

Live authority:
/home/ubuntu/axiom-v39-large-pipeline.20260923.haal62_q/campaign-status.json
Controller USER unit:
axiom-ycsb-v39-pipeline-sweep-5b-20260923-d59cd6c1.service
Started2026-09-23T01:16:56Z; PID925647/start ticks53661802.

Order16x ->32x ->64x. The existing validated controller launches separately
tracked children and advances only after native success, validation, exact
identity/process exit, restored permissions and input/result hashes. A failure
halts the queue without retries. No stop request applies to ANY new child.

Initial active16x:
- Result: campaign root /runs/16x
- USER unit: axiom-ycsb-postload-v39-16x-axiom-a-5b-20260923-d59cd6c1.service
- Started2026-09-23T01:16:57Z
- Runner925679/start ticks53661881
- Native PID925900/start ticks53668850, wrapper925897. Load started01:18:06Z
  after retained fresh-format proof and60s quiet. Live binary SHA verified;
  raw fresh replay0 files/hashes, exact16x memtables/pipeline, WALoff/cache65536
  and oversized policyON verified from native startup telemetry.
- Cgroup MemoryMax=infinity; no artificial RSS cap. Host had241GiB available.

Memtable / pipeline bytes:
-16x:191365120 /10200547328 (182.5MiB per shard /9.5GiB pipeline)
-32x:382730240 /20401094656 (365MiB per shard /19GiB pipeline)
-64x:765460480 /40802189312 (730MiB per shard /38GiB pipeline)

Same V39 engine e27b360, source snapshot a2de03a. Tested executable SHA256:
3d1b151679abe9ce436c44e9112275d87b868891b82e231d8287280d4148fc74.
16 load /96 A clients, WALoff,64KiB microcache, rawdirect /dev/nvme2n1.
No engine/harness/host/profiler changes. Reused22 engine gates; four new
configuration tests passed. New tooling is uncommitted (no new commit asked),
but copied and checksummed in the root packet along with executable/sources.
All logs/results on root. Only predecessor disposable DB scratch is replaced.

Initial predecessor is the COMPLETE8x b076c5df service, native/service exit0,
validationPASS, inactive, rawclosed/root:disk0660. No old stop authority carries.
Automatic comparison reuses that8x baseline; never launch an extra control.

Next: monitor every40-50s with concise phase/count/cumulative/recent-rate updates.
Verify each actual child binary/config/native identity once it starts. Keep
monitoring across side questions. After all arms, verify completion and hashes,
compute final liveK from logs without reopening DB, preserve a six/seven-point
comparison. Prior result table is20260922-v39-pipeline-sweep/RESULTS.md.
EffectiveK tools are20260922-oversized-incoming/effective_k.py plus existing
geometry.py. Do not count empty IDs as lag or confuse tier fanout with K.
Historical8x work-ledger has a disclosed incomplete flush-lineage event; actual
CPU/I/O/FPR/HWM and final native uniform widths remain independently verified.
