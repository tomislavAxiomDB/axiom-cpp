# Young-run growth and scan-aware coalescing

Parent objective: improve 5B B/D interference and E scan fan-out while preserving
TRLMap structure, FPR, durability, read concurrency, and memory bounds. Authorized
after checkpoint `b20a5f6`; no push requested. CPU/uncapped-FD baseline is committed.

## November 9: required bottom work and routing preparation

The full 15B merge log exposed a separate required path: a 157,205,206-entry
penultimate cohort caused a rewrite of the 15B bottom. That job moved 4.576 TB
of merge payload over 1,560.85 seconds. The optional admission guard does not
govern this path.

Two obstacles prevented local progress. First, the newest resident was allowed
to grow only while it remained smaller than its older sibling. Age determines
which resident can absorb newer input without changing recency; relative size
does not. Second, routing preparation released the merge claim after publishing
a packed geometry expansion. The governor could complete that expansion and
shrink it back to fit the old population before the incoming records arrived.
The 15B log contains 250 repeated 26-to-27 expansions and 74 repeated 27-to-28
expansions before the required bottom rewrite.

Required progress now uses the existing penultimate cohort's geometric share
as its accumulation boundary. Below that boundary, it absorbs feeders into the
newest resident even when the optional repeated-rewrite estimate declines the
job. Once the cohort is substantial, the normal cost comparison applies. This
preserves an executable write-progress path; merely refusing the bottom job
would leave a full feeder and could stall writers. It does not promise zero
rewrite amplification: required local growth can still rewrite its selected
young resident.

The claim also remains owned through its packed geometry preparation. Its
migration hold is released, the existing parallel and byte-bounded drain settles
the expansion, and the selected-value refresh then proceeds. The claim's
geometry freeze prevents shrink-back. No scheduler, metadata, or reader lock
spans settlement, and no logical routing value or resource allowance is added.
The older sibling's precision, source retirement and durable publication order
remain unchanged.

The old binary fails a real-database regression with 1,536 penultimate entries
against 131,072 bottom entries. The fixed test also enables the governor in the
small fixture, verifies a 13-to-14 routing expansion, and proves replacement
publication while old retirement is pinned. It checks unchanged older/bottom
SSTs, reads, scans, continued writes, reopen and routing bounds. The full young
suite and relevant policy/migration/concurrency tests pass. A substantial-cohort
fixture retains required bottom progress and noncanonical-generation cleanup.

The corrected core changes only `database.cpp.o` relative to the previously
qualified combined optional-policy/descriptor build. Production settings and
the TRLMap implementation are unchanged. Representative validation is active:
local fresh 5B mixed-workload profiling and the requested remote 15B 2x then 4x
memtable trials. No performance improvement is claimed before those results.
Artifacts: `/mnt/nvme1/axiom-production-continuation-20261104/required-bottom-policy-v1`.

## November 9: source balance for optional bottom work

The aggregate penultimate-to-bottom guard below was insufficient. In the latest
5B E run, a 2.182B-record source already exceeded half the 2.818B-record bottom;
a second source of only 9.24M records therefore permitted a whole-bottom rewrite.
The giant source supplied the apparent accumulation even though the small sibling
had barely grown. This violated the original giant-plus-young acceptance case.

Optional singleton-bottom admission now requires both the existing aggregate
bound and the existing sibling-batch bound: the smaller source siblings must
total at least `ceil(largest_source_pages / source_fanout)`. With two source slots,
the smaller sibling must reach half the larger one. Both tests use physical
payload pages. The bottom resident counts toward total rewrite cost, but never
toward source sibling mass. The topology planner and the final locked claim use
the same predicate. No new configuration, per-key state, or execution barrier is
introduced; young-run growth and required capacity progress remain separate.

Regression coverage includes the September B/D and November E geometries,
balanced sources with the same total mass, rounding/overflow boundaries, and a
real database whose old source alone passes the aggregate guard. The latter
checks unchanged giant SSTs, subsequent young-run growth, full values/scans,
reopen, and bounded routing scratch. The new planner and database regressions
fail on the old engine and pass with the change; existing young-run and rolling
progress/crash suites pass.

Representative 5B E / 200M operations passed on November 9 at 04:23 UTC:
`/mnt/nvme1/axiom-production-continuation-20261104/tiny-merge-policy-e5b-v1`.
It used the canonical profile, full physical NVMe2 discard before and after the
lifecycle, and the unchanged harness. To isolate the policy, the measured core
replaced only `database.cpp.o`; other objects remained canonical, including the
storage implementation preceding the separately qualified descriptor fix.

| Metric | Canonical E | Policy fix |
|---|---:|---:|
| Full workload ops/s | 147,017 | 170,365 (+15.88%) |
| Workload seconds | 1,360.39 | 1,173.95 |
| Peak process RSS, KiB | 7,853,672 | 7,926,668 (+0.93%, user accepted) |
| Workload device reads, TB | 4.2656 | 3.5850 (-15.95%) |
| Workload device writes, TB | 1.3214 | 0.5347 (-59.54%) |
| Workload CPU seconds | 29,561.94 | 26,683.17 (-9.74%) |
| Scan p99, microseconds | 4,599.81 | 3,182.59 |
| Cleanup seconds | 2.44041 | 3.12803 |
| Reopen process seconds | 57.543 | 58.549 |
| Load + workload + cleanup + reopen seconds | 3,059.274 | 2,830.424 |
| Orphan bytes reclaimed on reopen | 776,612,169,743 | 0 |

There were zero optional bottom admissions, while upper/young-run consolidation
continued. The old run's two bottom-admission log lines described one actual
whole-bottom merge; it was unfinished at shutdown. The candidate had no
uncommitted files on reopen. Both runs had 993 complete route profiles and zero
violations of their reported, entry-derived transient limits. Aggregate route
reservations are not subject to the small fixture's fixed 8 MiB bound.

This is one trial per version. Physical routing segpeak BPE excluding fences
was 9.76977 versus 10.3661; segworst was 10.7328 at 821M entries versus 10.3661
at 4.99B entries. Scan pages/op rose 0.82%, and scan p99.99 rose from 18,857.98
to 20,873.22 microseconds; the result is not a claim that every metric improved.
The full comparison, sampled resource boundaries, commands, source snapshot,
test results and limitations are in the sibling `tiny-merge-policy-v1` directory.

## Decision record

Observed B/D whole-bottom folds consume ~732/734 GB and ~319/323 seconds. Their
penultimate runs are ~1.86B and 35/48M keys; a lone 3.85/7.79M-key feeder triggers
the fold without participating in it. Point throughput falls sharply during
these jobs. The previous cost guard rejects rewriting the giant resident, but
its fallback fills the other slot and the next tiny feeder triggers everything.

Replacement: accumulate feeder work and replace only a young resident through a
distinct physical generation of its existing logical routing value. Keep the
large sibling's data untouched. Preserve a capacity-driven bottom-fold escape
when that cheaper progress path is no longer amortized. Separately admit optional
scan coalescing from measured scan demand and avoidable fan-out, not flush-idle
time. Eligibility and background execution budget are distinct; zero scans do
not prevent required write-progress compaction. No write-admission changes.

Implementation reuses the bounded exact-provenance destination-fold kernel with
a stable logical value and a different physical generation. A small durable
`.rbind` record names the generation and the exact superseded input incarnations;
data/metadata/binding are durable before the output marker commits. Recovery
finishes that supersession before replay. Physical reader leases delay only
reclamation, not output construction or independent reads. No extra logical
value, per-key routing state, or per-chunk fence allocation is introduced.

The original capped I/O-work allowance failed E and is rejected. The current
replacement compares all legal optional targets from the whole live topology
using scan-work relief per total read+write page, including young-resident
rewrites and L0 flush/promotion. Admission uses current avoidable scan I/O
pressure versus point-read pressure, with CPU and foreground service headroom.
No credits, job-size ceiling, demand-age timer, or completion-triggered reset.
No scans means no optional fold; required write progress bypasses the policy.
Claimed work drains after a workload switch. Selected optional folds now reuse
the existing adaptive scan/write balancer: excluding them caused device-write
starvation in the first topology candidate. Point reads never enter that gate.
The bottom-inclusive implementation includes a full penultimate-to-bottom candidate instead of
categorically excluding that edge. It prices the entire bottom as input and
requires accumulated penultimate payload >= half the bottom (the existing
two-way fanout), bounding read+write work by six times incoming payload. Tiny
cohorts and point-only traffic still cannot trigger optional bottom rewrites.
Normal deepening, stable-value regeneration and recovery remain unchanged.
The immutable payload-page estimate adds one
8-byte scalar per metadata image. See the chronological rejected designs below.

## Acceptance

- A tiny feeder with giant+young residents does not trigger a whole-bottom fold.
- Batched feeders grow the young run; sibling SST identity, logical widths,
  known-bit ownership and route counts remain correct.
- Deterministic old-reader and crash/reopen coverage at publication/retirement.
- Point-only optional scan folds are absent; profitable scan work is bounded;
  demand changes cannot strand claims, create merge feedback, or break drain.
- Heavy ingestion retains bounded progress and existing transient memory limits.
- Full representative candidates reuse existing 5B B/D controls and the accepted
  CPU E baseline (112,381 txn/s). Include cleanup, latency, CPU, bytes rewritten,
  RSS, routing BPE and FPR. No new control solely for adjacency; no harness change.

## State

Latest E completed PASS on 2026-09-20 at 05:57:56Z:
`/home/ubuntu/axiom-scan-bottom-e-5b.20260920.RnXsYe4R`, frozen binary
`52ef27aac6134816ad9bab58a547c0afc8c42307cfcd62532ce32f5577dfadfd`.
Full 200M: 130,950 vs accepted CPU E 112,381 txn/s (+16.52%). Load/run/cleanup
1567.97/1527.30/5.34688s; total 3100.61688 vs 3254.8598s (-4.74%).
This is a throughput improvement, NOT an across-the-board efficiency win:
CPU/op 121.89525 vs 116.56525us (+4.57%), whole-process CPU +4.59%; workload
reads 4322.8042 vs 5142.9010GiB (-15.95%), writes 931.1194 vs 596.4461GiB
(+56.11%). Whole-process reads -6.26%, writes +13.24%. The coalescing cost is
real and must remain visible; no claim that CPU or write efficiency improved.

Mean scan latency 733.14 vs 876.88us; p99 4472.83 vs 4118.53us (+8.60%);
p99.9 8937.47 vs 9297.92us. Peak RSS 7.38747 vs 7.76955GiB (-4.92%).
Routing BPE excluding fences 7.827040964 vs 9.708993941; four final disk runs.
Scans averaged 3.03 disk runs / 4.79 pages versus 4.37 / 6.35. FPR 0.035763
and mean false candidates 0.036413 exactly unchanged. All error counters zero;
888 complete transient-profile checks, zero violations, one interleaved line
incomplete. Final routing/pipeline reservations and queues drained to zero.
All processes absent, service inactive/MainPID 0, raw root:disk 0660 restored;
completed and input hashes verified. Comparison: `comparison-vs-cpu.json`.

The new bottom option actually executed: 731.430GB input, 346.906s from producer
start through retirement (340.615s producers, 2.495s final route drain). Pressure
survived normal front deepening. Afterwards scans consulted two/three disk runs;
fresh inserts later grew fanout to four. Small upper jobs (268MB, 537MB, 1.162GB
input) coalesced those back to two without rewriting the giant bottom, restoring
~208K txn/s recent throughput. The complete average includes the initial fold,
later topology regrowth and client-exit tail; do not substitute that fast window.

User then explicitly requested a detached latest-binary A -> B -> C -> D -> F
validation sweep: fresh 5B each, 1B A/B/D/F and 500M C, 16/96 clients, 64KiB
cache. That queue completed with all five arms validated at 09:47:31Z.
Final throughput A/B/C/D/F: 1,541,060 / 871,670 / 484,718 / 1,130,570 /
803,087 txn/s. Changes versus original controls: +0.41/+32.63/+14.11/+43.70/
+6.06%. B/D held their earlier young-run performance (-0.17/+0.11%). Workload
CPU/txn decreased in all five arms, with zero optional scan-fold claims and no
scan-admission waits. A's load/run/cleanup total was 3.58% longer; F's was flat.
E's CPU/write and p99 tradeoffs remain evidence, not erased by these point results.
Full phase/resource/latency/routing/FPR data and caveats are in
`post_policy_5b_sweep_2026-09-20.md` and the run-local comparison JSONs.
Queue root: `/home/ubuntu/axiom-post-policy-abcdf-5b.20260920.oMo21NqI`;
controller `axiom-ycsb-post-policy-sweep-5b-20260920-oMo21NqI.service`, launched
06:05:19Z, PID 3645476 / ticks 29472101. A's child launched 06:05:20Z, unit
`axiom-ycsb-postload-young-sweep-a-5b-20260920-oMo21NqI.service`, runner 3645494 /
ticks 29472188. `campaign-status.json` now says COMPLETE. All controller/child
services are inactive, tracked processes absent, raw root:disk 0660 restored,
and input/result/comparison hashes reverified. Last F raw data is retained;
all evidence is on root. No benchmark remains active or queued.
All eight queue/accounting and seven comparison parser tests pass; unchanged
validator self-test and archived A/C/F parser checks pass. The automatic queue
halts on failed/ambiguous validation, compares completed arms to archived controls
(and B/D to their earlier young-run candidates), and retains all evidence on root.
No benchmark engine, shared harness or host tuning change; no commit/push.

Candidate B completed PASS: `/home/ubuntu/axiom-young-b-5b.20260919.HToTH8T8`, unit
`axiom-ycsb-postload-young-b-5b-20260919-HToTH8T8.service`, started
2026-09-19T22:49:17Z, service PID 3301032 / start ticks 26855923,
YCSB PID 3301184 / start ticks 26862903. Fresh 5B + 1B operations, 16/96
clients, 64KiB micro-cache. Binary SHA256
`e5070830462e1fd0b05ed20eabe9c250e0bf854a9fb970f02a112fc6d0ab807d`.
B finished 23:35:54Z, unit inactive/MainPID=0, device permissions restored. See
`comparison.json`: 873,122 txn/s vs 657,236 (+32.85%); read p99 357 vs 1010us,
p99.9 491 vs 1854us. Workload CPU 16.419 vs 21.423us/op (-23.36%), reads
2079.98 vs 3392.69GiB (-38.69%), writes 24.43 vs 1360.45GiB (-98.20%).
Load took 1571.74 vs 1526.50s; cleanup 8.01 vs 5.13s; combined time still fell
10.75%. Whole-process CPU/read/write fell 10.54/15.62/17.42%. Peak RSS was
7.297 vs 7.758GiB (-5.94%). Actual FPR exactly 0.035683 in both; mean false
candidates 0.036481 vs 0.036427. No profile bound violations in 882 complete
profile checks; 4 interleaved lines were incomplete. No workload merge exceeded
3.25s/6.53GB input (old largest: 319s/732GB). No optional folds or stable young
generation claims occurred: this establishes the full-scale scheduling effect,
not production young-fold speed.

Important memory-density caveat: final routing BPE excluding fences increased
9.923 vs 7.950, final bytes 6.230 vs 4.982GB, with 13 retained runs versus 4.
The lower peak RSS does not erase that higher final routing footprint. Existing
geometry/initial timing differs and the new scheduler retains runs longer; do
not present this as an unqualified memory-free win. FPR/namespace/transient
limits were not relaxed. Continue recording this on D/E.

Candidate D completed PASS: `/home/ubuntu/axiom-young-d-5b.20260919.bgGbVBSX`, unit
`axiom-ycsb-postload-young-d-5b-20260919-bgGbVBSX.service`, started
2026-09-19T23:37:19Z, service PID 3346889 / start ticks 27144097. Same frozen
engine binary and source snapshot as B; fresh 5B + 1B D, latest 95/5 read/insert,
16/96 clients and 64KiB cache. YCSB PID 3347083 / start ticks 27151068;
CPU/I/O sampling began 23:38:28Z. Latest-distribution initialization precedes
the first load heartbeat; whole-process CPU/device samples retain that cost.
D finished 2026-09-20T00:20:27Z, inactive/MainPID=0, permissions restored.
Full comparison: 1,129,360 vs 786,743 txn/s (+43.55%), CPU 12.480 vs 18.128us/op
(-31.15%), reads 1610.22 vs 2940.88GiB (-45.25%), writes 31.23 vs 1382.21GiB
(-97.74%). Read p99 332 vs 1014us, p99.9 495 vs 1840us. Combined load/run/cleanup
2474.39 vs 2781.69s (-11.05%); peak RSS 7.314 vs 7.768GiB (-5.85%). FPR and
mean false candidates exactly unchanged, 0.036062/0.036721. Final routing BPE
9.986 vs 7.991 and 22 vs 5 runs: the same density caveat as B. 886 complete
profile bounds checks, no violations/incomplete lines. Largest workload merge
8.02GB/4.17s, no optional or young-generation claims. Thus both point arms
establish work elimination; production young-fold performance is not measured.

The first E candidate (now explicitly stopped; see 02:41 record below):
`/home/ubuntu/axiom-young-e-5b.20260920.dFefZiMc`, unit
`axiom-ycsb-postload-young-e-5b-20260920-dFefZiMc.service`, started
2026-09-20T01:47:46Z, service PID 3391281 / start ticks 27926771. Same frozen
binary/source as B/D, fresh 5B + 200M E, 16/96 clients, 64KiB cache. YCSB PID
3391458 / ticks 27933742, sampling began 01:48:55Z. Compare
with accepted CPU E (112,381), not the obsolete pre-CPU 66,287 result.
The raw `/dev/nvme2n1` scratch prefix is now E, replaced only after D's exact
completed identity and hashes were verified. B, D and CPU E root evidence remain.
CPU E root: `/home/ubuntu/axiom-fence-cpu-5b.20260919.vJsO4IGU`.
Previous stopped recovery/profile runs are closed and their stop requests are
exhausted. Implementation is uncommitted; representative verification remains
outstanding. CPU/FD checkpoint `b20a5f6` is committed and not pushed.

User explicitly accepted the final-density difference on 2026-09-20: it remains
within the reasonable routing envelope because not everything was pushed into
the final level. Keep reporting it, but matching the fully bottom-compacted
control's final BPE is not a hard requirement. Existing memory/FPR/namespace
bounds remain hard constraints. Level telemetry confirms entry-weighted packed
widths B 7.926 vs 6.026 and D 7.976 vs 6.057 bits: wider shallower-level entries,
not new per-key metadata or relaxed limits. Peak RSS fell in both point arms.

Root test evidence: `/home/ubuntu/axiom-young-run-checks.20260919.6Zn50UkZ`.
Build scratch: `/mnt/nvme1/axiom-fence-cpu-build.20260919.7kzu3zkG`.
Disposable regression databases: `/mnt/nvme1/axiom-young-regression.20260919.Th48ponF`.

Focused tests pass: repeated young physical generations and reopen, concurrent
Get/Scan with an old physical reader deliberately pinned, crash on either side
of output registration, unchanged giant/bottom SST identities, exact route
counts, selected-value width-debt refresh with unchanged sibling known bits,
and required young/bottom progress without scans for ordinary and fused L0.
The expanded young test passes in 14.33 seconds; this is a correctness result,
not a performance claim. Transient reservations stay within the existing limit
and drain to zero.

Two rejected implementation details are recorded rather than hidden:

- An all-time-minimum foreground latency baseline wrongly denied optional work
  after a hot-point-to-mixed-scan workload switch. The policy now learns an EWMA
  baseline only without a merge; merge interference cannot teach itself healthy.
  Pure policy and end-to-end switching tests cover this.
- The write-pressure fixture exposed an older inline-admission omission: it
  reserved per-input arrays but not the fixed radix workspace per route worker.
  A 64-key promotion charged 441,600 bytes against a 16,392-byte allowance.
  Admission now reserves the fixed sorting workspace too; unfundable inline
  work uses the already-existing bounded exact/streaming path. No limit was
  raised. The failing fixture and the legacy fused-L0 test now pass. This was
  not caused by lazy geometry staging, despite the adjacent widening log line.

The broader suite passed 51/53 initially, including pool-backed generation
corruption/refusal/remount and the streaming crash tests. Both remaining fusion
tests raced independent startup spare preparation: observed 1 -> 2 reservations,
4 -> 8MiB, immutable=queued=0, prepared=1. The fixture now waits for that exact
startup owner before taking its baseline, asserts exactly two owners, then
retains equality and peak checks. Both reruns pass (2.59 / 2.73 seconds); all 53
selected checks are covered. No engine memory bound changed for that test fix.

### E first-window failure and next candidate (2026-09-20 02:23 UTC)

Load completed in 1567.3s (3.19020M/s). The workload initially held 17 consulted
runs / about 19.59 pages per scan at 35.2K operations/s, using about 6.5 of 32
CPU cores and 600K device read IOPS. No optional fold claims appeared. At 400s,
ordinary capacity-driven work had reduced the tree to 11 runs and recent rate
rose to 47.3K/s; at 480s, 19.095M operations, cumulative/recent rates were
39.78K/53.69K. These are provisional, not a full-run result or a policy win.

Concrete cause found in `ObserveScanFoldPolicy`: `get_pages` sampled the shared
page counter incremented by BOTH `ReadBucketPage` and `ReadScanPages`. Thus a
scan-only workload counted scan pages in both sides of the scan/point share,
roughly halving the optional-work budget. The policy-only tests supplied clean
synthetic counters and could not catch the production wiring bug.

Fix in progress: split the existing counter by owner, preserving the public
aggregate as their sum. Each path retains exactly one relaxed atomic update;
there is no added per-I/O update, timer, allocation, routing state or fence
state. Both instrumented and non-instrumented policy sampling use point-only
pages. Add a real database regression for SST/cache/memtable reads, scan waves,
reopen and aggregate conservation, plus a representative whole-job budget test.
The fixed 30s budget horizon may separately deny larger profitable cohorts;
evaluate candidate costs/benefit from the existing trace before another full E.

At 02:18 UTC the user was asked whether this unsuccessful candidate may be
stopped and restarted after correction. No stop authorization has arrived as
of 02:23 UTC. The existing E unit/PIDs remain live; source edits do not change
its frozen binary. Do not reuse a prior run's stop request.

Next executable action: finish focused accounting verification and evaluate
admission against actual E cohort costs. Continue monitoring the current E;
if a new explicit stop request arrives, bind it to this exact identity and
timestamp and use the tracked stop guard. Preserve this evidence and run the
corrected candidate for the full fresh 5B + 200M E against the existing accepted
CPU E control. No adjacent control or shared benchmark-harness changes.

### Pressure-based replacement, 02:34 UTC

User explicitly requested scan-versus-point pressure, not a fixed credit cap.
Replace the balance/debit/refund policy with candidate break-even observation:
estimated read+write pages divided by avoided scan pages/second, lengthened by
competing point-read pressure. Pressure uses summed foreground I/O service per
wall time, with scans weighted by avoidable fan-out; instrumentation-off uses
disjoint page demand. Rising point pressure acts immediately; falling pressure
is smoothed. No scans clears the demand epoch. There is no fixed observation
horizon or permanently excluded job size. Actual optional completion starts
the next observation interval; untouched geometry retries do not consume one.
Required jobs retain priority; optional candidates prefer fan-out reduction per
source byte. All existing claim, durability, reader and memory bounds remain.
This is implemented but NOT yet verified; the active E binary is unchanged.

At 02:33:42 UTC E had 52.536M/200M operations, 47.33K cumulative / 49.30K
recent. The latest 62.1s sample showed 12 runs and 14.424 pages per scan,
600.96K device read IOPS, ~8.02 CPU cores, and ZERO compaction read/write bytes.
The full accepted CPU baseline averaged 4.37 runs / 6.35 pages per scan. These
have different interval scopes; together with the policy/code evidence they
identify under-coalescing, not ongoing background I/O, as the dominant issue.

From approximately 02:34 UTC, compilation/focused correctness tests of the
replacement overlap this already-rejected candidate on separate NVMe1 scratch.
Subsequent old-E timing is diagnostic only, not a clean performance comparison.
No raw-device access or live-binary replacement is performed by these tests.
The corrected fresh 5B + full 200M run must be isolated after tests finish.

### User redirection and stopped E, 02:41 UTC

The user rejected per-level evidence timers: evaluate the whole topology at
once and choose the best pressure-relief target. The timer-based draft is NOT
accepted and must NOT be benchmarked as the replacement. It passed six focused
correctness tests, including actual counter wiring, young generation/recovery,
idle L0 close and cached/uncached scans; that does not validate the policy.
Keep the counter fix and safety coverage. Replace timer/credit admission with
one topology-wide candidate selection using current scan-versus-point pressure
and candidate costs/benefits. No per-tier demand-age reset/accumulation.

User stop bound at 2026-09-20T02:40:25Z to E status/unit/MainPID 3391281. Guard
validated the exact identity and terminated it. Runner exit 143, all PIDs gone,
permission restoration PASS at 02:40:32Z. Guard returned 1 only because the
terminated unit was systemd-failed rather than inactive; verified it was dead,
then reset only its failed administrative state. Now inactive/dead/MainPID 0,
no raw-device holder, root:disk 0660. See stopped root's stop-request.env and
stop-verification.env. Last heartbeat 71.894652M/200M, not a completed result.
That stop request is exhausted; do not apply it to any replacement launch.

Read-only comparison: `bench/compare_fold_policy.py CONTROL CANDIDATE --output REPORT`
requires completed PASS arms with matching B/D/E, 5B records, 16/96 clients and
64KiB cache. It measures workload CPU/I/O separately from load and whole-process
cost (including teardown), reports actual negative-probe FPR, routing BPE without
fences, RSS, latency and cleanup, and associates reused output IDs with individual
merge generations. Missing/interleaved profile lines are counted, not treated as
proof of bounds. Six parser checks pass. B/D self-comparisons and the known E CPU
comparison reproduce the archived numbers; no new control was executed.

### Whole-topology implementation, 2026-09-20 03:02 UTC

Current code enumerates optional upper-level promotions and legal young-resident
replacements from cached immutable payload sizes across every tier. Full
destinations exclude ordinary promotions, but a validated two-resident stable
young-value replacement remains legal. Resident costs and removed physical runs
are included. L0 close participates in the SAME comparison, with both its flush
and promotion cost and N-1 disk-run relief, and requires destination capacity.
Required capacity work retains priority. Penultimate-to-bottom rewrites retain
the existing required-capacity/deepening rules; this change does not broaden
optional whole-bottom rewriting.

The pressure controller is global: timed scan service weighted by avoidable
fan-out versus point-read service, or disjoint physical-page demand when timing
is unavailable. It reacts immediately to rising point pressure and confirms
healthy scan pressure over two samples. Existing service/CPU and write-pipeline
quiet guards remain. Cost ranks jobs but never creates an evidence-age/credit
gate. Neither finishing a fold nor reindexing tiers clears pressure. Counter
resets/clock reversal still discard invalid measurements. No added user control.

Claims revalidate geometry, complete metadata, actual rewrite price/run relief,
resident recency, capacity and ownership before mutation. An optional L0
generation cannot be absorbed into a larger downstream fusion that bypasses its
selected scope or strands its pending marker. Claim locks are released before
writer/flush drain and compaction execution. Execution, publication, reader
leases, durable generation records and memory bounds are otherwise unchanged.

Pure planner/policy tests pass: all-tier cost ranking, resident inclusion,
full-destination exclusion/replacement, topology reranking without pressure reset,
L0 competition, no job-size horizon, point/service pressure inversion, cached and
single-run scans, CPU/service guards, arithmetic and counter epochs. The broader
database tests are building; a real-image snapshot assertion was added to the
young-generation test. No fresh benchmark has launched yet. The stopped E
evidence is preserved; runner reuse requires its exact timestamped stop record,
all original PIDs absent, restored permissions, inactive unit and content hashes.

Next: complete database/recovery tests, freeze new source/binary on root, launch
isolated fresh 5B + 200M E, compare with accepted CPU E including all phases,
RSS, routing density, FPR and transient bounds. Parent objective remains open;
B/D are verified improvements, E is not yet verified.

### Whole-topology E launch, 2026-09-20 03:04 UTC

All 28 selected database/planner/recovery checks passed (81.54s); six comparison
parser checks also passed. Source/binary/tests are frozen under
`/home/ubuntu/axiom-topology-e-5b.20260920.5bB0npcx`, binary SHA256
`a46a98283bcecafb4b69c3492fccb5546a774c2a1f18aa7bd55d6028f9ca68e2`.
Unit `axiom-ycsb-postload-young-topology-e-5b-20260920-5bB0npcx.service` started
2026-09-20T03:04:29Z, runner/MainPID 3459038 / ticks 28387127. Fresh 5B load +
200M E, 16/96 clients, 64KiB cache, same archived workload/environment/harness.
Preparation verifies the explicitly stopped predecessor's exact status,
request/verification hashes and absent PIDs before reusing its raw scratch.
All prior evidence remains on root. No stop request exists for this new unit.
Benchmark isolated after compilation/tests. Accepted CPU E evidence hashes
reverified; no new control run. Monitor through completion, then compare all
phase/resource/correctness criteria; parent remains unfinished.
YCSB PID 3459225 / ticks 28394117, wrapper 3459222; CPU/I/O sampling began
03:05:39Z. Fresh header and preparation/quiet checks passed. At the first
40s heartbeat, 183.330M/5B load records, 4.583M/s cumulative; E not yet started.

New E load completed 03:32 UTC: 1595.7s, 3.13342M inserts/s. First 20s E
heartbeat: 1.013M/200M, 50.65K/s. In that first window, optional L0 close and
tier-1 work were followed by a tier-2 fold priced at 18,970,174 read+write pages
(77.7GB), removing five runs. This verifies large-job admission without credits
or per-tier waiting; it does not yet establish completed performance. Runtime
scan pressure ~80, point pressure zero. Required stable young growth also
occurred in load. Continue full run and all-phase/resource comparison.

### Optional execution starvation corrected, 2026-09-20 03:43 UTC

The whole-topology candidate was unsuccessful: at its last heartbeat it had
16,650,263/200M E operations, 42,693 cumulative / 49,258 recent ops/s. It selected
the large target promptly but could not execute it productively. With several
hundred thousand scan read IOPS, real compaction writes made only ~11-27MiB/s
progress. Eight ~2.075M-key partitions each took 61-77s. Kernel stacks captured
`pwrite64 -> blkdev_write_iter -> direct_IO -> submit_bio_wait`; iostat includes
849ms write await and seconds with zero completed writes. This is issued-device
write service, not a policy mutex or a yet-unissued queue. Full evidence is in
the candidate's root-backed writer-kernel-stack.log, thread-waits.txt and logs.

The policy implementation had incorrectly excluded optional folds from the
existing ScanMergeAdmission balancer, so all admission counters remained zero
while that optional job ran. That exclusion was an implementation mistake, not
a user requirement. Selection and execution are distinct: admitting a useful
fold does not give its writes service under an unrestricted scan flood.

The user explicitly approved stopping/fixing this candidate. The request was
bound at 2026-09-20T03:38:34Z to its exact unit/MainPID 3459038. Tracked guard
exit 0, all original PIDs absent, inactive/dead/MainPID 0, permission restoration
PASS at 03:38:50Z, no raw holders. Stop records and diagnostic evidence hashes
are verified. This stop authority is exhausted; it does not cover a replacement.

Correction: feed ALL in-flight compactions to the existing adaptive scan/write
balancer; remove the redundant required-only counter. Point reads remain outside
the gate, zero-scan workloads do not admit optional folds, and whole-topology
selection, required priority, durability, reader lifetime and memory limits are
unchanged. No new knob, host tuning or shared-harness change. Actual scan pacing
and latency cost must be included in the performance result, not hidden.

The young-generation regression now deliberately pins an old physical reader
while a selected optional fold publishes, and checks that real concurrent scan
waves advance admission counters before reclamation can complete. It retains
point-only inactivity, concurrent Get/Scan correctness, exact topology pricing,
route/width accounting, crash/reopen and transient-memory checks. Build passed;
the 28-test focused suite is running. Compilation started after termination,
so the rejected candidate's diagnostic window was not build-contaminated.

Next: finish correctness gates, freeze a distinct balanced candidate, then fresh
5B + 200M E against the accepted 112,381 txn/s CPU baseline, including load,
cleanup, CPU/I/O, latency, RSS, routing BPE, FPR and bounds. B/D improvements are
already verified; E and the parent objective remain unfinished.

Balanced-candidate correctness gate: all 28 selected tests passed in 91.07s,
including the actual optional-balancer wiring regression (22.02s). Six comparison
parser checks passed. Frozen candidate root
`/home/ubuntu/axiom-topology-balanced-e-5b.20260920.qvLuG0sd`, binary SHA256
`86a976defe9b25a60c6f8a3ddf52faafdf74180e575737a6d66c1fc08d424323`.
Preparing isolated fresh 5B + 200M E; source/build/test evidence on root.
No stop request exists for this replacement. No new control is needed.

Balanced replacement launched 2026-09-20T03:45:03Z, unit
`axiom-ycsb-postload-young-balanced-e-5b-20260920-qvLuG0sd.service`, runner/MainPID
3514441 / start ticks 28630475. All input/predecessor checks passed, fresh raw
header verified at 03:45:12Z. Normal quiet interval precedes load. No memory or
swap cap; descriptor limit 1048576. No stop request covers this new launch.
Load/CPU-I/O sampling began 03:46:12Z, YCSB PID 3514610 / ticks 28637468,
wrapper 3514607. Parent remains open; monitor full operation/phase/resource
criteria, not merely an initial throughput window.

### Remaining topology blind spot, 2026-09-20 04:42 UTC

The balanced binary fixed actual optional execution: ~1.66GiB/s compaction
writes versus 11-27MiB/s in the rejected predecessor, and the large fold
completed. Load took 1588.47s. E subsequently retained five/six consulted disk
runs, with ~107.6K/93.2K operations/s steady windows while compaction writes and
scan-admission waits were zero. At 174.653M/200M, cumulative rate was 100.4K/s,
still below the accepted 112.381K/s full-run baseline. This is a partial-run
diagnosis, not a completed performance claim. No profiler/build/tests overlap.

Root cause of the remaining selection gap is explicit code, not another timer:
PlanScanFolds and the scheduler exclude penultimate-to-bottom work from optional
choices. Pressure persists and cheap upper targets execute, but the dominant
remaining fan-out cannot compete at any price. The policy enumerates upper
edges, not the entire useful topology. That categorical exclusion is removed
in the next source candidate; the running frozen binary is unchanged.

Use the existing combined-bottom execution path for one full two-run cohort
and one complete, older stable bottom. Require physical/complete counts and
both recency orderings to agree. Price read+write of ALL source and bottom
payload, and count the correct two removed physical runs. Rank it alongside
upper/young/L0 jobs under the same scan-versus-point pressure. Required capacity
work still has priority; point-only traffic still has no optional admission.

Keep a geometric amortization bound: incoming penultimate pages >= ceil(bottom
pages/2), using the existing two-run fanout rather than a new tuning control.
Then total read+write work <= 6*incoming pages, and another voluntary rewrite
requires substantial accumulated payload again. This is not a job-size ceiling,
credit balance or elapsed-demand timer. Tiny young/feeder fixtures must STILL
leave giant and bottom SSTs untouched. This guard is separate from full-cost
ranking and foreground-pressure eligibility.

Claim revalidation includes the exact bottom cohort, cached immutable payload,
ownership, recency and amortization under the existing claim lock. The same
validated bottom snapshot feeds the ordinary execution claim; it cannot be
silently replaced by a differently priced cohort. Existing geometric deepening
and stable-bottom regeneration remain mandatory. No route/namespace/durability,
concurrency or memory bound is relaxed, and no host/harness knob is changed.

New tests cover whole-topology ordering with full bottom cost, immediate
selection after cheaper targets disappear, point-only rejection, tiny/single
cohort rejection, partial/recovery snapshots and arithmetic. A real database
case uses a substantial two-run cohort: point-only inactivity, then concurrent
Get/Scan, optional publication while an old reader is pinned, actual balancing,
normal one-time deepening, exact stable-value route counts, transient limits and
reopen. Source edits are ready; build/tests wait until the active isolated E
finishes. Continue the parent task after this candidate's full comparison.

### Balanced E completed, next correction under test (04:49 UTC)

qvLuG0sd finished 2026-09-20T04:46:27Z, validation PASS/exit 0, inactive/dead,
all processes absent, raw permissions restored and completed hashes verified.
Full result versus accepted CPU E: 99,180.4 vs 112,381 txn/s (-11.75%),
121.68565 vs 116.56525us CPU/op (+4.39%), 5640.0618 vs 5142.9010GiB reads
(+9.67%), 172.1329 vs 596.4461GiB writes (-71.14%). Load/run/cleanup were
1588.47/2016.53/7.08915s; combined 3612.08915 vs 3254.8598s (+10.98%).
Whole-process CPU/read/write changed +6.97/+10.04/-1.94%. This is a performance
rejection despite fewer writes, not an optimization success.

Peak RSS 7.26207 vs 7.76955GiB (-6.53%), final routing BPE excluding fences
9.246804618 vs 9.708993941. Scan mean/p99 1006.21/2471.93us versus
876.88/4118.53us; 5.38 runs/7.59 pages versus 4.37/6.35. FPR 0.035763 and
false candidates 0.036413 exactly unchanged; zero scan/db/decode errors.
915 complete emitted profile checks had zero bound violations; 2 interleaved
lines were incomplete. All final reservations drained. Largest optional job:
110.025GB input, 60.85s from producer start through input retirement. These
measurements establish the execution fix and the still-unresolved topology cost.

The next bottom-inclusive candidate built successfully, binary SHA256
`e56a499f9a77084a4de61ef4db0bb731a5fc85d75dfd36758a765258c359e4e7`.
Its expanded 30-test suite is running. Build began only after benchmark exit;
the completed comparison has no compile/test interference. No new commit/push,
benchmark launch, host adjustment or shared harness change. Parent remains open.

### Disposable crash-test failure and metadata publication fix (05:00 UTC)

The 30-test gate finished 29 PASS, one timeout in
`streaming_route_finish_crash_recovery`. This was NOT the completed 5B database
or a lost benchmark: the test deliberately exits a child during route work.
Its separate temporary DB was
`/mnt/nvme1/axiom-young-regression.20260919.Th48ponF/axiom-bottom-epoch-crash-3573637`.
The original logs, a read-only all-thread stack capture, and a 239MiB compressed
copy of that disposable database are preserved in the root check directory.
No benchmark ran while building/testing this candidate.

Dependency and evidence: the parent waited in Shutdown's quiescence predicate,
while compaction repeatedly rejected bucket-18. Its reservation marker and
65-byte `.vpmeta` existed, `.bmeta` contained 513 chunks, but `.csmeta` was empty.
The serial flush wrote/synced the bitmap BEFORE the chunk separators; allocator
and route recovery recognize marker+bitmap as a committed split-format run.
Thus a crash in a concurrent flush, not a scheduler lost wake, exposed an
incomplete run. Optional folding was disabled in this test (`fold_idle_ms=0`).
The new deterministic `flush_metadata_commit` test reproduced the exact
publication violation in 0.01s before the fix (saved repro log).

Fix: finish/sync both fences first, write the bitmap privately, fsync it, persist
prerequisite directory entries, atomically rename the bitmap, then persist that
commit before in-memory publication or WAL retirement. The shared parallel
flush writer had the same early-bitmap fallback risk before its first rmeta;
its compatibility bitmap now follows both durable fences too. No format change,
new production injection/policy knob, per-key allocation, or memory-budget
change. Failure paths do not advertise success or remove the surviving WAL.

Tests inject process exit at real filesystem calls using test-only linker wraps:
before separator writing, after one bitmap byte, before bitmap rename, after
rename, plus normal completion. Both real serial and two-lane parallel writers
must be exercised. Precommit recovery must reject/reclaim all partial artifacts
before ID reuse; postcommit recovery must validate metadata, every output byte,
and fence seeks across sparse parallel SST boundaries even before rmeta exists.
The expanded focused gate is rebuilding; no PASS claim or next benchmark launch
until all relevant tests finish successfully. The E performance objective is
still open; this closes a correctness prerequisite, not that objective.

05:03 UTC verification: expanded gate v2 passed 36/37, including the original
streaming-finish crash in 4.41s, real optional bottom/reader/geometry tests, all
scan coverage tests, storage pool and parallel flush. The new parallel crash
fixture used one-page chunks at 65K records, exceeded the unchanged 512KiB
assembly budget and correctly fell back to serial. Set only that fixture's
chunk size to 16: actual two-lane serial/parallel crash tests both PASS (0.21s
total), including post-rename fallback fence seeks without rmeta. All 37 unique
checks are now covered by passing results. Six parser tests PASS. Preserve
the expanded gate and corrected focused log separately. Engine binary SHA256
`52ef27aac6134816ad9bab58a547c0afc8c42307cfcd62532ce32f5577dfadfd`.
Next: freeze/launch prepared root `axiom-scan-bottom-e-5b.20260920.RnXsYe4R`
against completed predecessor qvLuG0sd, then full comparison to accepted CPU E.

05:05:04Z replacement launched: root
`/home/ubuntu/axiom-scan-bottom-e-5b.20260920.RnXsYe4R`, unit
`axiom-ycsb-postload-young-bottom-e-5b-20260920-RnXsYe4R.service`,
runner/MainPID 3597883, start ticks 29110622. Predecessor is the fully completed,
validated qvLuG0sd, NOT an explicitly stopped run. Exact identity, completion,
restored permissions, absent old processes and hashes all passed. The old
disposable raw database alone was discarded/formatted by 05:05:13Z; root evidence
is preserved. Frozen binary 52ef27aa… with all 37 unique regression checks
covered and six parser checks passing. No build/test interference or host/harness
changes. No stop authorization exists for this replacement. Standard quiet
interval then full 5B+200M E; continue monitoring/comparison and the parent task.
