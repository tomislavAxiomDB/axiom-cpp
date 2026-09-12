# V35: foreground scan admission during compaction

Status: implemented and completed 2B-load / 200M-E verification; 21/21
correctness/recovery gates passed in 29.17s with
`AXIOM_TRLMAP_VALIDATE=1 AXIOM_SCAN_MERGE_ADMISSION=1`; independent integration
review found no blocker. V35 completed with process/profile exit 0 on
2026-09-11 at 06:05:05 UTC; controller verified COMPLETE at 06:05:07 UTC.
No benchmark remains running and no new commit was made.
Completed V32 E (2B load / 200M operations, 45,307.9 transactions/s) remains
the control. V33/V34 are superseded partial candidates, not new controls.

## Decision and evidence

V33 repaired missing scan coverage during streaming seal publication; V34
additionally prevents bitmap-valid but unpublished entry pages from becoming
scan entry points. The latter reduced an observed scan window to about 13
pages and two I/O waves per scan, but did not cure slow proactive folds.

V34's sampled producers blocked in synchronous 64KiB scratch pwrite completion,
not route CPU work. A bounded block trace measured 914 completed writes at
about 841ms mean dispatch-to-completion latency. Temporarily switching the
device scheduler to mq-deadline did not restore writes. A 15-second reduction
of foreground read issuance via CPU affinity restored large sequential write
traffic; reverting the probe restored starvation. These are diagnostic probes,
not clean throughput measurements or proof of a particular firmware mechanism.
See `v34_live_write_waits_2026-09-11.md` for exact artifacts and caveats.

The V34 diagnostic was stopped using its guarded identity and the new decision
timestamp 2026-09-11T05:18:19Z. Its logs and database remain intact. No benchmark
ran during the V35 build. No mount, discard, scheduler or affinity change is
part of V35.

## Policy and invariants

`AXIOM_SCAN_MERGE_ADMISSION=1` enables one fixed-size controller owned by the
database's route pipeline. Default remains disabled pending representative
verification. A scan with actual device misses reserves one atomic virtual-time
slot for its whole I/O wave, then sleeps once before submitting it. It holds
no metadata/memtable lock while sleeping. Existing leases and FD pins remain
valid. No global admission mutex or allocated request queue is introduced.
Point Get, cache hits, and scans with no active compaction bypass the gate.

An active scan/merge episode starts at 100K requests/s. Successfully completed
scratch writes taking over 20ms halve this rate at most once per 100ms, down to
25K. Eight consecutive sub-5ms completions permit a 6.25% increase (minimum
1K) at most once per 200ms, up to 1M. A slow-write decision imposes a 500ms
recovery holdoff. The intermediate latency band clears the fast streak.
Feedback is ignored without recent scan/merge activity, so load does not train
the policy. These thresholds are a testable candidate, not a claimed optimum.

Reservations survive rate/episode changes so queued waves never overlap their
virtual slots. With C synchronous callers and at most R requests/wave, the
queued spacing is bounded by C*ceil(R*1e9/25K) nanoseconds, apart from OS
scheduling delays. No memory grows with that queue. No TRLMap structure,
per-entry memory, transient route-memory accounting, scratch batch size,
publication ordering, or durability/recovery behavior changes.

The existing sampler reports current admission rate and cumulative charged
requests, reserved thread-wait nanoseconds, increases and decreases. Reserved
thread-wait is aggregate across callers, not elapsed wall time or measured
sleep duration. No expensive profiling is required in the candidate run.

## Acceptance

Run focused deterministic admission tests, scan/coverage/continuation tests,
route-pipeline and journal tests, and recovery gates with validation enabled.
Then run the existing 100M-load/1M-E gate followed by fresh 2B-load/200M-E,
16 load clients / 96 workload clients, no data cache, unchanged proactive
folds and memory geometry. Verify operations/errors, final and peak memory,
merge production and cleanup, and representative whole-run throughput.
Short write recovery alone does not complete the parent task.

## Frozen V35 execution

- Packet: `/mnt/nvme1/axiom-v35-scan-admission-engine.RMhYS9KI`.
- Binary SHA256: `2e583fb736a0bf0f092b62b996f3f6c09807995552ecffce1647bddc5e3552da`.
- Patch SHA256: `785f049bf6bcce3e50d6eeb391372ca53e3dfba5ab07ee038ef9b38fa75ed86b` (includes new header/test).
- Queue: `/mnt/nvme1/axiom-v35-seal-scan-e-queue.cyZ2JTZ5`.
- Controller: `axiom-ycsb-v35-scan-admission-e-controller-20260911T052200Z.service`.
- Gate: `/mnt/nvme1/axiom-v35-seal-scan-e-gate-t96-E.20260911T052245Z.EGvkAd`.
  100M load: 24.9392s / 4,009,740 inserts/s; 1M E: 10.2156s / 97,889.2
  transactions/s; cleanup 1.42299s; HWM 888,396KiB; all controller checks passed.
- Full run: `/mnt/nvme1/axiom-v35-seal-scan-e-2b-t96-E.20260911T052326Z.4UJnjS`.
- Child unit: `axiom-ycsb-range-e-v35-seal-scan-e-2b-t96-E-20260911T052326Z.service`.
- Started: `2026-09-11T05:23:26Z`; main PID 2073557, YCSB PID 2073567;
  process start ticks 210313289 / 210313292.
- Scan admission flag is 1 in queue status and frozen gate command; scheduler
  remains `none`, XFS remains without online discard. No probes in V35.

This identity has no stop request. The old V34 stop does not apply to it.

## Final 2B E result

Both versions loaded 2B records and completed 200M E transactions, with
16 load / 96 workload clients, no explicit data cache, direct I/O, identical
configured geometry/memory limits and proactive folds, XFS without discard.
The candidate is the combined V33/V34 scan fixes plus V35 admission, not an
isolated-controller comparison. No new control was run. V35 had no scheduler,
affinity, tracing or filesystem interventions; V34 diagnostics are excluded.

| Metric | Existing V32 | V35 |
| --- | ---: | ---: |
| Load inserts/s | 3,118,680 | 2,996,800 |
| Load seconds | 641.297 | 667.378 |
| E transactions/s | 45,307.9 | 109,597 |
| E seconds | 4414.24 | 1824.87 |
| Cleanup seconds | 77.8058 | 5.38697 |
| E + cleanup seconds | 4492.0458 | 1830.25697 |
| Whole-process peak RSS, KiB | 4,190,280 | 3,754,672 |
| Whole-process peak RSS, GiB | 3.996162 | 3.580734 |
| Scan mean latency, microseconds | 2184.00 | 903.17 |
| Scan p99, microseconds | 6430.72 | 3272.70 |
| Scan p99.9, microseconds | 187564.03 | 11083.77 |
| Insert p99, microseconds | 12.50 | 13.55 |
| Pages per scan | 10.05 | 6.31 |
| I/O waves per scan | 3.27 | 1.55 |
| Final routing BPE, excluding fences | 8.797463289 | 9.507551289 |
| Final routing + physical metadata BPE | 9.656979184 | 10.403836256 |
| Sampled segpeak/segworst routing BPE | 11.855247265 / 11.855247265 | 11.747776014 / 11.747776014 |
| Paired routing + metadata BPE at those samples | 13.096404484 | 13.156931781 |

Observed E throughput is 2.41894x higher (+141.894%); E plus cleanup is
2.45433x faster. Including load, E and cleanup, elapsed time is 2.05528x
faster. Load itself is 3.91% slower in this candidate, not a load improvement.
Whole-process peak RSS is 10.40% lower. Routing denominators are physical
routing entries, not the nominal 2B dataset. Final routing BPE is 8.07%
higher; this is explicitly not hidden by the lower RSS or peak routing BPE.
Paired routing-plus-metadata BPE at the route peak/worst samples is 0.46%
higher, despite lower route-only BPE; this is not an independently selected
all-in peak statistic.

### Operation, memory and lifecycle checks

V35 completed 189,993,125 scans and 10,006,875 inserts, exactly 200M
transactions; V32 completed 189,998,890 scans and 10,001,110 inserts. The
small realized-mix difference is recorded rather than claiming identical
operation sequences. V35 engine and adapter agree on 9,594,951,883 returned
scan items. Scan, DB, decode, point-read and WAL error summaries are zero;
all 450,496 WAL requests completed. The controller independently passed its
operation-count, memory-reservation/reconciliation, profile and exit checks.

Final V35 routing state reports zero duplicate routes, zero route scratch/
map-debt/transient reservations, no active migration, and stable paired
metadata/route accounting. One million negative routing probes gave query
FPR 0.049071 and mean false candidates 0.050331, consistent with the unchanged
5% target. No TRLMap structure, memory-budget or transient-budget change was
made. The final time.log includes cleanup; the peak is not a sampled-only
foreground estimate. Both systemd units are inactive/MainPID=0 afterward.

### Layout and maintenance-volume caveat

The workloads did not end in identical layouts. V32's foreground tiers were
`0,0,0,0,1,2,1` after 9 idle folds and 8 idle L0 closes; V35's were
`0,0,1,0,2,1` after 7 idle folds and 6 idle L0 closes. V32 performed the
additional 293,248,868,352-byte bottom live-stream/geometry transition
(470.27s total), finishing during cleanup; V35 did not perform that
transition during its workload or cleanup. Its configured idle policy still
excludes the penultimate tier from ordinary idle folding and preserves
demand/deepening rules (`src/database.cpp` candidate selection).

Consequently the overall 2.42x is the observed end-to-end result of the
combined implementation with its time-dependent layout evolution, not a
fixed-layout or equal-background-byte service-rate measurement. Cleanup did
not balloon, but this does not mean the two runs performed identical future
maintenance. The three closely matched large upper-fold comparisons below
(same mode and almost equal input bytes) independently establish removal of
the long scan/write coexistence stalls. No extra fold/control was forced to
manufacture an equal-layout comparison.
The listed tier vectors are foreground snapshots, not final settled run
counts: V35 subsequently flushes bucket 30 during cleanup. Final settled
routing-level entry counts sum to 2,010,006,875, matching all successful
load and workload inserts.

The admission feature remains explicit opt-in through
`AXIOM_SCAN_MERGE_ADMISSION=1`; the frozen controller reproduces this run via
`SCAN_MERGE_ADMISSION=1`. Default remains off. This run verifies the requested
2B E scenario; it does not claim all-hardware or all-workload tuning optimality.

## Interim appendix: first two large-fold comparisons

Read-only log checkpoint on 2026-09-11, through the E 190s heartbeat at
05:37:43Z. This is **not a final 200M-workload speedup claim**. V35's E
zero-second heartbeat is 05:34:33Z; V32's is September 10 23:31:51Z.
Nominal E offsets inherit approximately one-second uncertainty from the
whole-second heartbeat anchor. Phase durations use the engine's explicit
microsecond duration fields instead.

The reference is the completed V32 run listed above. Full reference
checkpoints and cleanup boundaries are in
`v32_e_reference_checkpoints_2026-09-11.md`. No V34 diagnostic aggregate is
used as the control, and no additional run or probe was launched here.

### Geometry and phase durations

The first comparison is the tier-3 four-input ordinary upper fold producing
bucket 40. The next is the tier-2 four-input upper fold producing bucket 35.
Both use eight active cooperative workers; these are not bottom live-stream
merges. Byte ratios use exact declared input work, not measured device
traffic or physical output bytes.

| Fold | V32 input bytes / tasks | V35 input bytes / tasks | V35/V32 input ratio |
| --- | --- | --- | ---: |
| First, bucket 40 | 190,362,128,384 / 128 | 190,423,912,448 / 128 | 1.000324561 (+0.032456%) |
| Second, bucket 35 | 30,681,583,616 / 115 | 31,199,674,368 / 117 | 1.016886050 (+1.688605%) |

All durations below are seconds. `Full merge` is the separately logged,
rounded `merge ... phases total`, including setup and other work outside
the selected producer/drain/retirement phases; do not reconstruct it merely
by summing those three columns.

| Fold / version | Output production | Route drain | Retirement | Full merge |
| --- | ---: | ---: | ---: | ---: |
| First / V32 | 1970.223608 | 2.146245 | 4.565859 | 1982.99 |
| First / V35 | 111.082601 | 2.350750 | 3.312954 | 119.97 |
| Second / V32 | 348.641925 | 0.303237 | 0.072601 | 350.34 |
| Second / V35 | 19.238766 | 0.760457 | 0.078065 | 20.74 |

First-fold production is 17.7366× faster (17.7423× by declared input
bytes/second), saving 1859.141007s. Second-fold production is 18.1218× faster
(18.4279× by declared input bytes/second), with slightly more input work and
two additional range tasks. These are observed stage comparisons, not an
isolated estimate of the controller's contribution: V35 also includes the
V33/V34 scan fixes, and the runs occur at different times on the device.

The first fold's summed `scatter + scatter-wait` worker-wall time fell from
14,371.98s to 480.38s. That is waiting/work wall time, not CPU time. Its
route drain rose by only 0.204505s, so the approximately 1859s production
reduction was not simply moved into the final route-drain stage. The second
fold's route drain increased by 0.457220s, also visible in the table.

Precise V35 phase endpoints copied from `run.log`:

| Fold | Producer interval, UTC on September 11 | Route drain complete | Retirement complete | Nominal E retirement offset |
| --- | --- | --- | --- | ---: |
| First | 05:34:46.331301–05:36:37.413902 | 05:36:39.764658 | 05:36:43.575984 | 130.576s |
| Second | 05:36:47.121511–05:37:06.360277 | 05:37:07.120755 | 05:37:07.340804 | 154.341s |

V35 production-complete / drain-complete / retirement / full-merge log
lines are 87728 / 87730 / 87757 / 87758 for the first fold and
87886 / 87888 / 87915 / 87916 for the second. The producer interval starts
use the matching complete phase's `begin_unix_us`, a few microseconds after
the zero-length begin marker.

### Foreground progress at matched elapsed times

Counts are total E transactions, including scans and inserts. The V35
cumulative rate is transactions divided by the displayed elapsed seconds;
count advantage compares the actual same-elapsed V32 heartbeat. No event
count is interpolated from the phase timestamps.

| E elapsed, s | V35 heartbeat UTC | V32 transactions | V35 transactions | V35 cumulative txn/s | Count advantage |
| ---: | --- | ---: | ---: | ---: | ---: |
| 120 | 05:36:33 | 2,340,847 | 2,596,291 | 21,635.8 | +10.91% |
| 130 | 05:36:43 | 2,464,218 | 3,137,755 | 24,136.6 | +27.33% |
| 140 | 05:36:53 | 2,589,757 | 3,467,098 | 24,765.0 | +33.88% |
| 150 | 05:37:03 | 2,720,507 | 3,748,388 | 24,989.3 | +37.78% |
| 160 | 05:37:13 | 2,870,385 | 4,789,919 | 29,937.0 | +66.87% |
| 170 | 05:37:23 | 3,020,680 | 6,025,987 | 35,447.0 | +99.49% |
| 180 | 05:37:33 | 3,181,090 | 7,262,449 | 40,346.9 | +128.30% |
| 190 | 05:37:43 | 3,334,068 | 8,498,924 | 44,731.2 | +154.91% |

The post-second-fold 160–190s interval completed 3,709,005 transactions,
or 123,633.5 transactions/s. That is a short quiet interval, not a forecast
of the remaining run. At the same elapsed point V32 is still producing its
first major fold: layout differences are part of the observed coexistence
outcome, not a reason to present quiet-window rate as full-run throughput.

The one-time log inspection found no workload-time first-bottom start or
bottom live-stream marker through 05:37:43Z / E 190s. Full-run monitoring
continues with the parent agent. Later required/bottom work, final memory
and scan-error checks, and cleanup must still be included before accepting
the 200M-operation result.

### Third large upper fold and later progress

At E600s V35 completed 58,387,132 transactions versus V32's 11,548,932
(5.05563x as many at the same elapsed time). This remains a same-time
checkpoint, not a final-run speedup claim.

The later two-input tier-3 fold producing bucket 41 also completed. Its
declared input is 32,633,044,992 bytes / 122 range tasks versus V32's
32,322,301,952 bytes / 121 tasks, both eight active workers. V35 production
was 16.753993s versus 564.999614s (33.72x faster); route drain 3.604632s
versus 4.739083s; retirement 0.130865s versus 0.317319s. Rounded full merge
was 21.17s versus 571.17s. The new producer interval was
05:52:36.846067–05:52:53.600060 UTC; retirement ended 05:52:57.426066 UTC.
This third comparison also includes all V33–V35 changes and is not an
isolated-controller speedup estimate. No runtime interventions were made.
