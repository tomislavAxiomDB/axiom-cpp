2026-10-21T15:43:17.772369+00:00: User explicitly requested cache sharing ON and a YCSB rerun.
Execute A -> B -> C -> D -> E -> F, each fresh1B load. A/B/C/D/F use1B
logical operations; E retains30M. Exact frozen v16 binary58d6365b...479e1;
438 current source/test/driver files match qualified source. Only changed
engine property is axiom.page_cache_share_pipeline=false->true. WAL remains
ON, rolling bottom OFF, 608MiB pipeline,64KiB protected floor,5%FPR,16/96
clients,8flush/4compaction workers, glibc and all existing environment retained.
No rebuild, engine edit, repeated qualification suite, TX rerun or new control.
Constructor-entry preflight directly verified sharing=true,64KiB floor and
608MiB pipeline before any database construction; all other effective printed
configuration and commands match the same-workload completed v16 controls.
No benchmark stop authorization. Old F normal close/reopen/archive verified;
user-requested fresh runs authorize reuse of benchmark scratch. Preserve all
old evidence and the full original pre-KV raw-pool backup. Sequential controller
verifies predecessor identities, catalog and archive before replacement.
Plan: R/sharing-v16-plan.json, tools copied to P and this checkpoint.
R=/mnt/nvme1/axiom-pressure-service.20261020
P=/home/ubuntu/axiom-pressure-service-results.20261020
Next execute the whole ordered sharing comparison and compare all phases,
latency/RSS/cache/routing/FPR/cleanup/reopen against the retained same-binary
sharing-OFF runs. Existing A/D FPR and F/TX reporting limitations remain open.

A active at 2026-10-21T15:46:25.499092+00:00: packet /mnt/nvme1/axiom-pressure-service.20261020/kv/runs/sharing-a-v16.hdgtbW; unit axiom-ycsb-eval-static-a-sharing-a-v16-hdgtbW.service; native PID 918876/start ticks 300791772, main PID 918652. Constructor and native log both confirm sharing=1. Controller918637 is a detached user service; observer918640 records process/device counters. A->F remains in progress; no stop authorization.

2026-10-21T16:04:23.093000+00:00: A complete/validated/reopened/archived:1578190ops/s(+4.2845%off), load3922950/s, cleanup2.24484s, RSS2327064KiB, readp99/p99.9=424.70/1372.16us, FPR6.5541% remains above5%target. B attempt1 failed BEFORE format/constructor because generator replaced b-v16 inside ycsb-v16. Corrected token boundaries and B/D/E references; original tools/plan/failure preserved in sharing-v16-launch-path-failure-attempt1.tar.gz, SHA4032898b85cbab431c206865b952385d35506237ecaf1ed03a35d667d44a47f0. No engine/harness/settings/assertion relaxation; all five remaining actual constructor preflights PASS. Resumed B->C->D->E->F via axiom-ycsb-eval-sharing-v16-path-repaired-20261021.service, mainPID931154. Original A not rerun. See sharing-v16-path-repair.json, revised plan, and resumption receipt. No stop authorization.

2026-10-21T16:30:17.246887+00:00: A and B complete/PASS/reopened/archived. B901515ops/s(+4.3941%vsOFF863569), FPR0.066709 vs OFF4.7682% exceeds5%target; preserve concern alongside A6.5541%. C now launched: axiom-ycsb-eval-static-c-sharing-c-v16-GcQrTW.service, packet/mnt/nvme1/axiom-pressure-service.20261020/kv/runs/sharing-c-v16.GcQrTW. Controller931154/axiom-ycsb-eval-sharing-v16-path-repaired-20261021.service continues C->D->E->F. No engine/harness/settings change, no stop authorization. Read assessment-sharing-v16.json for complete phase/resource/latency comparisons.

2026-10-21T16:58:47.140378+00:00: Sharing rerun A/B/C complete, all normal exit/operation checks/cache accounting/reopen/archive PASS. A1578190(+4.2845%), B901515(+4.3941%), C783420(+63.6366%) vs same-binary OFF. C load256.344s, run1276.45s, cleanup2.4244s, RSS2132408KiB, READmean/p99/p99.9=121.89/376.06/477.69us, 600MiB cache-page payload/607.03125MiB charged loan,39.9405% cache-lookup hits. A/B/C FPR6.5541/6.6709/6.7276% all above unchanged5%target. C216 complete merge transient profiles within bounds. These are recorded quality concerns, not waived. D now axiom-ycsb-eval-static-d-sharing-d-v16-dfNv14.service packet/mnt/nvme1/axiom-pressure-service.20261020/kv/runs/sharing-d-v16.dfNv14; controller931154 continues D->E->F. No engine/configuration edits, no stop authorization. All summaries in assessment-sharing-v16.json; sharing-v16-status.json is live.

2026-10-21T17:22:32Z: D complete, normal exit, counts, cache accounting,
reopen and archive PASS. D 1290870 logical ops/s (+6.5875% versus OFF),
load 261.152s, measured run 774.669s, cleanup 2.35826s, peak RSS 2068672 KiB,
READ mean/p99/p99.9 77.35/264.70/428.29 us, FPR 6.8728% (OFF 6.8931%).
E active: packet R/kv/runs/sharing-e-v16.uYwCaQ, unit
axiom-ycsb-range-e-sharing-e-v16-uYwCaQ.service, main PID 960339,
native PID 960538/start ticks 301359827. Load 570762337/1B at 150s.
Controller 931154 continues E then F; no stop authorization or engine edits.

User asked whether elevated FPR is a widening-boundary effect. Code and C's
final log show retained older precision after growth. ComputeGlobalContractK
uses ceil(log2(1.03 * distinct_estimate / -log(1-p))); at p=.05 the 34->35
threshold is approximately 855.55M estimated distinct hashes. C is already
past that threshold, but L6 retains 345137888 entries at K=33; L4's field K
is 35 with registry widths 3..5 at bsp=30. Stable single-value levels are
skipped by the background governor (src/trl_map.cpp), so "settled" does not
certify uniform current precision. Uniform-hash calculations: all 1B at K35
predict 2.8684% FPR; L6 at K33 and all others at K35 predict 5.7518%; measured
negative-query FPR is 6.7276% from 1M probes. These calculations illustrate
the retained-precision contribution, not a complete attribution of the
residual. Ordinary bucket-space widening preserves total K. No geometry,
FPR target or compaction changes made; the ordered sharing rerun continues.

2026-10-21T17:28:06Z: E complete, normal exit, operation counts, cache
accounting, separate 10000-read reopen and archive all PASS. 180910 logical
ops/s (+28.8202% versus OFF 140436); load 263.494s, run 165.828s, cleanup
1.88286s; peak RSS 2144508 KiB; SCAN mean/p99/p99.9 527.84/4915.20/11780.09
us. 28500698 scans, 1499302 inserts, 4.85 pages and 1.36 cached pages per
scan, zero scan/database/decode errors. Measured negative-query FPR 3.9579%
versus OFF 3.9429%, within unchanged 5% target. The early slow window was
retained: 1.365M operations at 40s, then 14.150M at 90s. All five completed
workloads outperform their same-binary OFF controls in aggregate throughput;
A-D FPR concerns and A read-tail regression remain reported.
F now preparing its fresh 1B load, then 1B logical operations: packet
R/kv/runs/sharing-f-v16.ClpHoo, unit
axiom-ycsb-eval-static-f-sharing-f-v16-ClpHoo.service, main PID 969442,
started 17:27:42Z. Controller 931154 continues; no stop authorization.
F progress uses READ count, one per logical operation, not READ+UPDATE.

2026-10-21T17:42:00Z: F native PID 969637/start ticks 301418169, same unit
and main PID as above. Load completed in 261.441s at 3824950 inserts/s;
measured phase has 385199114 logical operations at 470s (819573 ops/s),
with no reported errors. F and final validation/archive remain outstanding.
E's settled routing state independently supports the precision explanation:
387060592 routes at K34 plus 614438710 at K35 predict 3.960672% FPR,
versus measured 3.9579%. This is a model calculation using logged populations;
no additional run, geometry change or engine edit was made.

2026-10-21T17:55:27Z: Requested A -> B -> C -> D -> E -> F sharing rerun
COMPLETE. All six finished the full requested load and measured operation
counts, exited normally, passed operation/error and cache-accounting checks,
passed a separate 10000-read reopen, and have verified archives. Controller,
observer and final native service exited successfully. Raw device ownership
and mode restored to root:disk 660; final F database retained. The original
raw-pool backup, all OFF controls and the failed B launch evidence remain.

| Workload | Sharing OFF ops/s | Sharing ON ops/s | Change | ON negative-query FPR |
|---|---:|---:|---:|---:|
| A | 1,513,350 | 1,578,190 | +4.28% | 6.5541% |
| B | 863,569 | 901,515 | +4.39% | 6.6709% |
| C | 478,756 | 783,420 | +63.64% | 6.7276% |
| D | 1,211,090 | 1,290,870 | +6.59% | 6.8728% |
| E | 140,436 | 180,910 | +28.82% | 3.9579% |
| F | 805,223 | 815,836 | +1.32% | 6.6809% |

These are logical workload operations. F counts each read-modify-write once;
its 1B Reads and 499997052 Updates are 1B logical operations, not 1.5B.
Each arm used a fresh 1B-record load. A/B/C/D/F measured 1B logical operations;
E measured 30M. The sole changed engine property was sharing=true. Same
qualified executable, WAL ON, rolling bottom OFF, allocator, worker counts,
608MiB pipeline, 64KiB cache floor, 5% FPR target, 16/96 clients and other
settings retained. These are independent single runs, with different random
requests and compaction histories; the comparison does not establish a
distribution over repeated runs. TX was not rerun for this KV-only toggle;
its previously completed v16 evaluation already had sharing ON.

Quality details remain part of the result, not waived by throughput gains:

- A/B/C/D/F exceed the unchanged 5% negative-query FPR target. The code and
  routing populations support retained earlier fingerprint precision as a
  material cause; an ongoing background migration is not required for this
  condition. F retains 350876368 routes at K33 while newer fields use K35.
  E is within target. OFF F had suppressed terminal routing metrics after
  rollback, so there is no valid OFF F FPR/BPE comparison; ON F has complete,
  valid settled routing measurements and passed normal reopen.
- READ p99.9 changes: A +12.61% (1218.56 -> 1372.16 us), B -0.90%,
  C -71.91% (1700.86 -> 477.69 us), D +2.14%, F +2.16%
  (922.62 -> 942.59 us). E SCAN p99/p99.9 improved 10.38%/6.80%.
  Histograms measure individual database calls; F has no end-to-end RMW
  latency histogram. Full operation histograms are in the JSON assessment.
- Peak RSS changes: A +9.59%, B -2.04%, C -0.29%, D +0.36%, E -1.86%,
  F +3.91%. Each run passed the observed cache and pipeline accounting checks
  and all complete per-merge transient-bound profiles. The unchanged
  memory_sample_ms=0 setting does not supply a continuous coherent joint
  budget history; that unobserved coverage is not claimed.
- F load/run/cleanup: 261.441/1225.74/2.30772s; peak RSS 2215688 KiB.
  Its slow window around measured seconds 670-690 coincided with logged
  compaction reads around 3.0 GB/s and writes around 2.2 GB/s; it was retained
  in the reported result. OFF F's shorter cleanup used rollback, so it is not
  a like-for-like maintenance-completion comparison.

The final source comparison covers 515 files in src/, include/, tests/,
third_party/YCSB-cpp/ and root CMakeLists.txt: all match source-v16. No engine
edits, rebuild, repeated qualification suite or commit was made for this
rerun. A trailing space in the checkpoint document was removed; git diff
--check passes. See assessment-sharing-v16.json and
sharing-v16-final-verification.json for complete results and verification.

No benchmark is active or queued. The requested comparison is finished. The
broader pressure-scheduling work and the precision/FPR issue are not declared
fully resolved, and no new optimization or rerun has been inserted. Preserve
the final F database and all evidence for the user's next direction.
