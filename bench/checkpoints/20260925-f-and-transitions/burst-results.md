# Short-write-burst results — complete

2026-09-25. Campaign: /home/ubuntu/axiom-burst-phases.20260925.lqc1bp_g.
Full settings, qualification, lifecycle and claim limits are in BURSTS.md.
This is a new eight-phase workload, not a repetition of the earlier five-phase
sequence. No scan-heavy E phase precedes mixed here. All averages include
overlapping background maintenance and slower windows.

All four arms completed normally. Coordinator finished17:13:32Z. At18:14Z all
original result manifests, derived result manifests and the comparison manifest
were rechecked successfully; all native validation states PASS, original PIDs
absent, coordinator inactive and raw permissions restored to root:disk0660.
The new idempotent Splinter restoration hook avoided the earlier status-append
incident: its original completed-results.sha256 passes without an exception.

## Full comparison

Phase rates are successful logical transactions/s; load is inserts/s. RSS HWM
is GNU-time maximum RSS over the entire process, not final RSS or a cache limit.

| Metric | Axiom ON | Axiom OFF | RocksDB | SplinterDB |
|---|---:|---:|---:|---:|
| Load inserts/s | 3,369,568 | 3,587,472 | 1,166,904 | 4,094,039 |
| Initial C, 300s | 794,505 | 442,998 | 391,976 | 353,434 |
| A burst 1, 30s | 1,577,902 | 1,656,360 | 805,875 | 748,485 |
| Recovery C, 150s | 885,273 | 876,768 | 708,066 | 431,760 |
| A burst 2, 30s | 1,685,855 | 1,572,085 | 782,395 | 779,638 |
| Recovery C, 150s | 823,749 | 859,249 | 733,226 | 451,955 |
| A burst 3, 30s | 1,644,293 | 1,655,053 | 783,044 | 823,412 |
| Mixed, 300s | 448,034 | 426,578 | 337,959 | 333,811 |
| Final C, 300s | 868,835 | 866,254 | 679,736 | 499,354 |
| Whole-process RSS HWM GiB | 7.959038 | 7.888908 | 10.409992 | 8.413227 |
| Cleanup seconds | 7.208390 | 6.996140 | 0.138863 | 1.806020 |

Axiom leads both competitors in every workload phase; Splinter leads load.
ON's burst rates are1.96–2.16x the competitors' rates; mixed is32.57% aboveRocks
and34.22% aboveSplinter. ON peakRSS is23.54% belowRocks and5.40% belowSplinter.

Sharing is not a uniform throughput win in this trial: ON/OFF initialC+79.35%,
mixed+5.03%, subsequentC+0.97%/-4.13%/+0.30%, and bursts-4.74%/+7.24%/-0.65%.
ON load is6.07% lower thanOFF. Both use the same frozen binary/configuration
except sharing, but timed throughput, realized streams, topology and maintenance
differ. These single independent trials do not establish causal or statistically
significant per-phase changes. Subsequent read-only performance also benefits
from ordinary memtables and workload history; it is not solely a cache effect.

OFF measuredFPR2.3038%,23423falsecandidates/1Mprobes. Optional admissions
before/afterclose were42/0OFF and25/0ON; no new optional close work on either arm.

Final evidence: campaign RESULTS.md, comparison.json and comparison-results.sha256;
each arm's RESULTS.md, summary.json, transition-analysis.json, intervals.jsonl,
completed-results.sha256 and analysis-results.sha256. Per-operation latency,
scan useful work and CPU/device intervals are retained in those reports.

## Completed Axiom sharing ON

Native validation, original/derived checksums PASS. Latest fixed binary
26bc2954...372e39e6; fresh5B,16load/96workloadclients,WALoff,608MiBpipeline,
64KiBobligatoryfloor,2.5%globaltargetFPR.

| Phase | Duration s | Successful logical tx/s |
|---|---:|---:|
| Initial C | 300 | 794,505 |
| A burst 1 | 30 | 1,577,902 |
| Recovery C | 150 | 885,273 |
| A burst 2 | 30 | 1,685,855 |
| Recovery C | 150 | 823,749 |
| A burst 3 | 30 | 1,644,293 |
| Mixed | 300 | 448,034 |
| Final C | 300 | 868,835 |

Load3,369,567.871inserts/s over1483.869799s. Whole-process GNU-time RSS HWM
7.959037781GiB; final cleanup7.208390s. Measured negative-query FPR2.3023%
(23023/1M),23415falsecandidates. Optionalcompactionadmissions25beforeclose,0after.
Phase histogram allocation46,139,328bytes versus30,759,552for the previous
five-phase driver configuration; this extra measurement memory is charged equally
to every new arm and included in process HWM.

Every read-only phase had zero reclaim-count increases between its preceding
boundary samples. Each A burst had18reclamations and a sampled loan minimum of0;
the separately funded64KiBfloor is not part of this borrowed-capacity gauge.
Aggregate reclaim times were118.227/104.813/109.990ms per burst, not per-request
stall percentiles. Exact per-operation phase latencies are in summary.json.

Full607.03125MiB loan was first observed13.42s into initialC,9.23s afterburst1,
10.48s afterburst2, and10.66s aftermixed. Burst3 leads directly into mixed, so do
not relabel the last value as immediate post-burst3 read-only recovery.
These are sampled observations, not exact event times: recorded boundary gaps
reach~0.76s despite a configured250ms sampling interval. Counter deltas and gaps
are preserved in cache-transition-observations.json. Two offline analyzer tests
PASS; cache-observations.sha256 binds the frozen analyzer/tests and input/output
artifacts. Read recovery also reflects normal memtables, locality and maintenance;
it is not isolated proof that cache sharing caused the entire throughput change.

Completion times: ON14:08:28Z; OFF14:55:00Z; Rocks16:29:31Z; Splinter17:13:02Z.
No burst campaign remains active. The comprehensive parent evaluation remains
open: moving locality and the other stages listed in the durable plan are not
completed by this result. The user's current request was a results/status report;
no additional run or engine change was launched as part of answering it.
