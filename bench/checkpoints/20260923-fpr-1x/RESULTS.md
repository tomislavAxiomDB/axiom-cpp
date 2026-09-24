# Completed 1x FPR-target sweep, 2026-09-23

Both requested fresh 5B loads + 1B workload A + cleanup completed with native
exit0, service success and validation PASS. The measured result is a precision/
memory tradeoff, not a demonstrated throughput win. No further run is queued.

## Main results

| Metric | Archived 5% target | New 2.5% target | New 1.25% target |
|---|---:|---:|---:|
| Load, M inserts/s | 3.47983 | 3.41398 | 3.40461 |
| Workload A, M ops/s | 1.59075 | 1.58592 | 1.59029 |
| Load seconds | 1436.850 | 1464.570 | 1468.600 |
| A seconds | 628.633 | 630.548 | 628.815 |
| Cleanup seconds | 7.50786 | 9.96618 | 9.22685 |
| Full sequence seconds | 2072.99086 | 2105.08418 | 2106.64185 |
| Whole-process peak RSS/HWM, GiB | 7.891380 | 8.559738 | 9.065437 |
| Measured negative-query FPR | 3.5683% | 1.7988% | 0.9078% |
| False candidates per 1M probes | 37535 | 18831 | 9437 |
| Global and all live fingerprint K | 37 | 38 | 39 |
| Routing bits/physical entry, excluding fences | 11.131459 | 12.142014 | 13.153544 |
| Routing bits/physical entry, including fences | 12.011620 | 13.021626 | 14.033388 |
| Physical routing entries | 5174400612 | 5177526152 | 5177684585 |
| Read mean / p99, microseconds | 117.65 / 406.27 | 117.66 / 405.50 | 117.53 / 399.10 |
| Update mean / p99, microseconds | 1.56 / 10.89 | 1.75 / 12.54 | 1.70 / 11.91 |

Relative to archived5%, half target has load throughput -1.89%, A -0.30%,
total elapsed +1.55%, HWM +0.668358GiB. Quarter target has load -2.16%,
A -0.029%, total elapsed +1.62%, HWM +1.174057GiB.
Between the two new same-binary arms, quarter load is0.274% lower, A0.276%
higher, full elapsed0.074% higher and HWM0.505699GiB higher.
These are individual measurements, not repeated-run confidence intervals.

The target changes produced approximately one and two extra routing bits per
physical entry (+1.010554 and +2.022085) and roughly halved/quartered measured
negative-query FPR. FPR is the observed probability of at least one false
candidate, distinct from mean false-candidate count. It is not a failed-read
rate. K denotes TRLMap fingerprint width, not tier fanout.

## Resource work and evidence limits

| Resource | 5% | 2.5% | 1.25% |
|---|---:|---:|---:|
| Whole-process CPU seconds | 36692.10 | 38539.44 | 37991.02 |
| Load CPU seconds | 26588.66 | 27654.94 | 27124.69 |
| A CPU seconds | 10091.02 | 10868.44 | 10851.68 |
| Whole device reads, GiB | 4327.155 | 4323.253 | 4324.526 |
| Whole device writes, GiB | 4014.202 | 4017.012 | 4021.543 |
| A device reads, GiB | 1183.961 | 1180.776 | 1177.910 |
| A device writes, GiB | 139.637 | 141.983 | 142.273 |

CPU relative to archived5% rose5.03% for half and3.54% for quarter; it was not
monotonic in target precision. No cache-miss profile was collected, so these
results do not establish L1/L2/L3 thrashing or isolate a pure metadata CPU tax.
Whole I/O stayed nearly equal. A reads fell only0.27% and0.51%, much less than
the reduction in negative-query FPR. This A workload is successful reads plus
updates, not a negative-lookup workload; FPR ratios need not translate directly
to equal reductions in its total reads or runtime.

The old5% binary predates the reserved-flush-workspace patch. It is an archived
reference, not a perfectly isolated FPR-only control. Both new arms use the
exact same qualified executable and settings except the FPR target. No extra
5% control was authorized or launched. Historical5% native exit0 and ordinary
validator PASS were preserved; its extra policy checker wrongly rejected
repeated preallocation claims and was separately revalidated. The original
failed service record remains unchanged.

Counters include foreground and background work. Device I/O is device-wide on
the exclusively locked benchmark device. Resource intervals use enclosed
samples, not extrapolation; coverage and exact boundaries are in the JSON.
HWM is the final kernel high-water measurement, not exit RSS or a fixed floor.
Neither608MiB pipeline nor microcache size is a whole-process memory cap.

## Verification and final geometry

Same qualified19 engine tests reused for unchanged binary;7 runner/validator
tests passed per arm. Native configuration confirms exact target and budgets.
Half:8042 observed parallel flushes,quarter:8027; zero serial fallbacks, all
observed workspace estimates in bounds. Neither1x arm needed more than the old
512KiB cutoff. Half had1037 complete routing-bound profiles and1 incomplete
interleaved line;quarter1033 complete and2 incomplete. No observed violations.
These checks do not cover unobserved physical peaks.

Both arms performed one oversized fold with one commit and no preallocation
retry. No live fingerprint K lag remained. Pipeline reservations peaked at
637534208bytes in each, with zero reservations/immutable sets at shutdown.
Final duplicate-entry counters and route scratch reservations were zero.

Quarter native/reconstructed populations agree:
L0=1,223,563; tier1=23,555,709; tier2=86,511,099;
tier3=950,089,814; tier4=1,371,677,440; bottom/tier5=2,744,626,960.
All live widths39. Half non-L0 reconstruction agrees, all live widths38;
its native L0 count786865 differs from the last logged L0 birth sum765844.
Use native L0 telemetry rather than claiming exact per-run reconstruction for
that arm. See half RESULTS.md. No database reopen or TRL-file access occurred.

Slow load windows near1.75B and late in load occurred in both new arms.
The largest A-overlapping merge took17.683s in half and17.264s in quarter.
Planned input sizes (41.77GB/40.18GB) are not measured total device traffic.
Changed runtime/topology timing is included, not excluded to improve the result.

## Exact settings, identities, and preserved artifacts

1x means11960320bytes per-shard memtable and637534208bytes (608MiB) pipeline,
adaptive32->16shards,16load/96Aclients,5Brecords/1Boperations,
WALoff,64KiBmicrocache,ZipfianA,rollingbottom/oversizedincomingON.
No profiler, RSS cap, engine change, shared-harness change, or host retuning.
Binary SHA256:
b97845e6dee10ac3d87b5508da10baeafd50a962842d5c6bfc75943bb5200652
Source basea2de03a plus frozen uncommitted reserved-flush-workspace patch.

Half root: /home/ubuntu/axiom-fpr-1x-half.20260923.qqjfpyrg
Unit: axiom-ycsb-postload-fpr-1x-half-qqjfpyrg.service
Runner994849/ticks54917325,native995085/ticks54924297,wrapper995082.
Trackedstart04:46:11Z,nativeload04:47:21Z,finished05:22:28Z.

Quarter root: /home/ubuntu/axiom-fpr-1x-quarter.20260923.c04qm3jo
Unit: axiom-ycsb-postload-fpr-1x-quarter-c04qm3jo.service
Runner1043221/ticks55138801,native1043475/ticks55145786,wrapper1043472.
Trackedstart05:23:06Z,nativeload05:24:16Z,finished05:59:25Z.

Both complete,exit0,PASS; input/manifest/completed-result hashes verified.
Quarter service inactive/dead,all tracked PIDs absent,raw device has no holders,
permissions restoredroot:disk0660. Half completion was verified before quarter.
Only guarded disposable2TiB raw scratch on /dev/nvme2n1
(serialAWS648C7147E0B6DA632) was replaced. No results/logs were deleted.

Root packets retain native logs, telemetry, binary, frozen source, commands,
tests, comparison JSONs, geometry and live-K evidence. This report and combined
sweep-comparison.json are also in the quarter packet; analysis-results.sha256
binds its post-run artifacts. Repo checkpoint comparison.json matches the
combined root JSON. No commit/push or follow-on benchmark.

Future design discussion is separate: a guaranteed obligatory cache-capacity
floor (e.g.64KiB) plus revocable cache borrowing from pipeline capacity, with
explicit total-budget accounting and protected ingestion/compaction progress.
Protected capacity does not imply permanently pinned cache contents.
No pipeline-sharing implementation was requested or performed in this sweep.
