COMPLETED UPDATE 2026-10-21T20:25:53.140256+00:00: Requested sharing-ON WAL-off A -> B -> D -> E -> F sequence completed.

| Workload | WAL on ops/s | WAL off ops/s | Change | Peak RSS on MiB | Peak RSS off MiB | Off FPR |
|---|---:|---:|---:|---:|---:|---:|
| A | 1,578,190 | 1,605,910 | +1.76% | 2272.52 | 2246.63 | 4.9424% |
| B | 901,515 | 903,311 | +0.20% | 1997.61 | 2178.76 | 4.9461% |
| D | 1,290,870 | 1,288,830 | -0.16% | 2020.19 | 2063.54 | 5.0914% |
| E | 180,910 | 201,900 | +11.60% | 2094.25 | 2148.93 | 3.9549% |
| F | 815,836 | 824,565 | +1.07% | 2163.76 | 2269.68 | 4.9455% |

F completed 1B logical operations at 824,565/s, load 248.039s, run 1212.76s,
cleanup 2.23759s. READ mean/p99/p99.9 114.11/366.08/932.86 us;
UPDATE 1.97/8.39/28.64 us. Logical counts are 500,015,221 pure reads and
499,984,779 read-modify-writes. All error counters zero; WAL activity zero;
all complete routing-memory profiles within bounds. Normal 10,000-read reopen
passed in 31.849417s including close. Archive /home/ubuntu/axiom-pressure-service-results.20261020/kv-waloff-f-v17-completed.tar.gz
SHA256 47593af0f76aecaf96d0e6a982aed3f6cea2090fc8227366670e919f75ecce69; catalog bc788c622b32be14b56d42947e95e7d31c311401b50aa13c0582838c5ef33d0a.
Controller and observer exited zero; both inactive with MainPID zero. The
external F memory observer also ended normally. Final raw F database retained.
No stop request, engine/configuration change during monitoring, or commit.
516 source/test/driver/CMake files still match the qualified v17 snapshot.

D's original v16 reopen FAILED; the corrected v17 same-database recovery passed.
Do not relabel the original failure. E/F measured with the compaction ownership
fix; retained WAL-on controls are v16. F also had extra read-only memory
observation during its final 895.67s: 97 valid captures, 0 failed, 3.824605s
summed capture wall time (0.427% of observation duration). This is observer
cost, not a measured benchmark slowdown. C retains its existing read-only
WAL-on result and was not rerun. D's 5.0914% measured FPR remains above the
unchanged 5% target. Single-run differences are not confidence intervals.

RSS findings: B crosses the quotient-width threshold by 0.65%; bigger bitmap
is offset by smaller packed entries, and final routing total excluding fences
is 11 MiB lower. Temporary old/new tables increase observed routing memory;
brief kernel peaks were not captured with exact ownership. E's corresponding
table increase is 8.5 MiB and final routing differs by only 1.91 MiB. F's
captured 20:17:43 -> 20:17:51 increase is 120.10 MiB total, -17.43 MiB resident
routing, +127.5 MiB read buffers. This establishes a buffer-overlap contribution
within F, not a complete attribution of the cross-run RSS difference. F's
highest captured RSS is 2251.73 MiB vs kernel maximum 2269.68 MiB. D ON's
historical external RSS timeline is unavailable because it sampled preflight.
All limitations, raw observations and initial invalid coverage analysis are
preserved in rss-attribution-waloff.json and rss-diagnostics-assessment.json.
RSS evidence archive SHA256 73a2349a33ab34cd406f5333c2ea6d2cf07bc4f657bdc0c5cb59a161453c4c66.

NEW USER DIRECTION: extend real-world relational comparisons to PostgreSQL
and high-performance engines on datasets larger than memory; consider the
provided Medium article and its claimed MongoDB replacements. Full article
was supplied in chat. It names PostgreSQL/JSONB, Supabase, Neon and SQLite/Turso.
Prepare equivalent native-SQL and document workloads and preserve existing
Axiom settings. No SQL competitor has been installed or benchmark launched.
Current Axiom relational profile is 96 clients, 600s warmup +1800s measurement,
999,561,142 initial entries, sharing ON, WAL OFF, rolling-bottom ON; do not
copy the YCSB rolling-bottom OFF setting into it. Broader evaluation and
pressure/precision issues remain open; this completed sequence closes only
its requested WAL-off comparison. Next executable work is to inspect and
prepare the PostgreSQL comparison using existing transaction definitions,
with explicit resource and durability matching before representative launch.

ACTIVE UPDATE 2026-10-21T20:19:05.374439+00:00: RSS investigation during the requested F run.

B's extra quotient widening is confirmed by the actual incoming bounds: WAL ON
548,499,216 entries selects 29 quotient + 6 remainder bits; WAL OFF 578,352,336
selects 30 + 5, with the same 35-bit hash precision. The cost model's 29-to-30
threshold is 574,619,648 entries. OFF is only 0.65% above it. The extra table
and locks cost 68.5 MiB and the packed saving is 68.945 MiB; the model's net
steady saving is 466,586 bytes. Doubling the table alone is not evidence of
waste. Final recorded routing memory excluding fences is 11 MiB lower OFF.
Transient table overlap is real: sampled segment allocation maxima 132.8125
-> 214.625 MiB, destination array 68 -> 136 MiB. This does not explain the
entire 181.148 MiB process RSS difference: 1-second routing / 5-second RSS
sampling missed the brief process peak. E's table increase is only 8.5 MiB;
its final routing total differs by 1.91 MiB. See rss-attribution-waloff.json.
D ON's old external observer captured constructor preflight, not the measured
process; its RSS timeline is unavailable. Kernel maximum and native routing
series are retained. Invalid initial attribution is retained and superseded.

A separate read-only residency observer follows F PID 1037702 / start ticks
302317162 in unit axiom-ycsb-eval-static-f-waloff-f-v17-hNITyN.service. It began
20:08:57Z, after load, with 100ms status reads, bounded PAGEMAP_SCAN at new
high-water marks at most once per second and every 10 seconds otherwise.
No engine binary or benchmark configuration changed. Observation cost must
be recorded with F's comparison. At 20:17:43 -> 20:17:51, sampled RSS grew
120.10 MiB while resident routing fell 17.43 MiB; newly resident read buffers
were 127.5 MiB. This particular F increase is buffer overlap, not routing
growth. Whole-process peak and exact cross-run attribution remain separate.
The observer ends automatically with F; files are R/rss-diagnostics/.

F remains active with no stop authorization. At 20:18:09Z, 716,329,515 / 1B
logical operations, 823,367/s overall, 848,715/s recent. Controller PID 1028584
continues the authorized E -> F resumption. Next finish F, verify normal
shutdown and 10,000-read reopen, archive, finish WAL-off and RSS assessments,
and report the requested comparison. Preserve original D failure and corrected
v17 recovery as distinct results. No new benchmark or engine optimization.

ACTIVE UPDATE 2026-10-21T19:58:25.234616+00:00: E v17 COMPLETE/PASS/reopened/archived:201900ops/s (+11.6025% vs retained v16 WAL-on180910), load247.304s, run148.589s, cleanup1.78111s, peakRSS2200504KiB (+2.6111%), FPR3.9549%. Scan4.21pages vs4.85; SCANmean/p99/p99.9=473.81/4935.68/11763.71us. All WALactivity0 and available memory/accounting checks pass. Newenginecorrectnessfix also differs from control; not solely WAL attribution. F now axiom-ycsb-eval-static-f-waloff-f-v17-hNITyN.service mainPID1037532 start2026-10-21T19:57:32Z packet/mnt/nvme1/axiom-pressure-service.20261020/kv/runs/waloff-f-v17.hNITyN. Controller1028584 continues F; no stop authorization. Finish full1Blogicaloperations, verification/reopen/archive, then final requested WALcomparison. Original D failure remains recorded, corrected same-database recovery passed.

Update 2026-10-21T19:50:17.441116+00:00

A and B completed with v16. D measured 1,288,830 ops/s but its separate v16 reopen deadlocked during compaction shutdown; that validation remains FAILED. Two producers owned almost the entire journal budget and each waited for another allocation before making any records available to consumers. The v17 correction passes existing slice ownership to routing workers without a second allocation when the copy cannot fit; memory stays charged until consumption. No resource settings changed.

The original implementation reproduced the deadlock in a deterministic regression. Corrected regression and ASan/UBSan passed, as did 23 targeted integration/recovery tests. v17 reopened the same retained D database, completed the previously stuck 163,003-record fold at journal peak 2,009,772 bytes / limit 2,009,806, and verified all 10,000 reads. Shutdown joined in 34.8 ms; total process cleanup was 2.03 s. Failure and corrected recovery are archived together with original statuses unchanged.

Requested E -> F resumed with v17, fresh 1B loads, E30M/F1B logical operations, sharing ON and WAL OFF. All established settings remain. Retained WAL-on controls are v16, so the E/F comparison includes the compaction correctness fix. Do not attribute its difference solely to WAL or silently rerun earlier workloads. C remains the existing read-only WAL-on result.

Live controller: waloff-v17-status.json; identities: waloff-v17-controller-launch.json. Current E packet: kv/runs/waloff-e-v17.uEcbS6, unit axiom-ycsb-range-e-waloff-e-v17-uEcbS6.service, mainPID1028601, start19:48:25Z. No stop authorization. Next complete E/F, read/decode and accounting checks, normal reopen, archive, then final comparison. Current aggregate: assessment-waloff-results.json.

2026-10-21T18:09:18.881819Z: User requested WAL OFF for today's workloads
that are not read-only. Execute A -> B -> D -> E -> F; retain the completed
sharing-on C result without rerunning it or relabeling its WAL configuration.
The parent pressure-scheduling objective and known precision/latency concerns
remain open. This sequence isolates the authorized WAL toggle in the existing
v16 benchmark configuration; it is not a new engine optimization.

R=/mnt/nvme1/axiom-pressure-service.20261020
P=/home/ubuntu/axiom-pressure-service-results.20261020
W=/home/ubuntu/axiom-pressure-service

Each arm uses a fresh 1B-record load, then A/B/D/F 1B logical operations or
E 30M. Same frozen executable SHA256
58d6365b5b2f04e0c546e3c70ac18662acaa9395dd315e9a746eb9abd4f479e1,
source manifest d67976ce10b41a1232a355c49335b9e16583b6646e9b640c1c3ca77b4a3da3a4.
All 515 current engine/test/driver/CMake files match that source snapshot.
No engine edit, rebuild, qualification-suite rerun, TX run or commit.

Only added engine property: axiom.disable_wal=true. Sharing remains ON,
rolling bottom OFF, 608MiB pipeline, 64KiB protected cache floor, 5% target
FPR, 32 adaptive shards at 11960320B, 8 flush/4 compaction workers,
2 merge partitions, K8, glibc/MALLOC_ARENA_MAX=16, 16 load/96 run clients,
128B records and the established environment. Properties file retained;
explicit command-line overrides supply the representative scale and WAL flag.
memory_sample_ms=0 remains unchanged. All five constructor-entry preflights
passed before database creation; actual DatabaseConfig.disable_wal and
page_cache_share_pipeline are true, and the complete printed configuration
differs from each sharing-on control only in wal=enabled -> wal=disabled.

Controller axiom-ycsb-eval-waloff-v16-20261021.service, PID982639,
start ticks301656067. Observer axiom-ycsb-observe-waloff-v16-20261021.service,
PID982642/start ticks301656075. Live status R/waloff-v16-status.json;
compact monitor R/waloff_status_v16.py. Plan SHA256
23e7cc539ad59730d6c7812807fec2ab3f2d779d65ea0ef20de705bf9c91ed32.
52 preparation/launch/validation/observation tools and plan copied to
P/waloff-v16-tools and this checkpoint's recorded-tooling/waloff-v16.
Launch receipt: waloff-v16-controller-launch.json.

All previous controls, the original full raw-pool backup, and failed-launch
evidence are retained. Completed sharing F's normal exit, reopen, archive and
catalog are verified before authorized scratch reuse. Each successor requires
its predecessor to complete, pass checks and be archived before format.
No stop authorization applies to this sequence.

Runtime checks retain operation/error, sharing and accounting validation and
add zero WAL sync counters, zero WAL write/fsync operations and bytes, and no
WAL write-pipeline activity. Each arm gets a separate 10000-read normal-reopen
check, preserved catalog/non-payload evidence, and a verified EBS archive.
F progress and throughput count each client RMW once. Any terminal rollback
or unavailable routing metrics must be preserved and reported, not fabricated.

Next: monitor the full ordered sequence, preserve resource measurements and
slow windows, assess against kv-sharing-{letter}-v16-summary.json, and finish
all validation/archives. Report load/run/cleanup, logical rate, latency, RSS,
cache accounting, routing/FPR and reopen coverage. No configuration change,
new optimization or extra control run is authorized ahead of this work.

A launch: axiom-ycsb-eval-static-a-waloff-a-v16-apCnLW.service; packet /mnt/nvme1/axiom-pressure-service.20261020/kv/runs/waloff-a-v16.apCnLW; main PID982655, started2026-10-21T18:09:19Z. Native load has not started at18:10:10Z; backup/format preparation is in progress.

2026-10-21T18:27:37Z: A COMPLETE/PASS/reopened/archived. 1605910 logical ops/s (+1.7564% vs sharing-on/WAL-on); load250.73s, run622.699s, cleanup2.23365s, RSS2300548KiB. READ mean/p99/p99.9=115.28/396.54/1366.02us; UPDATE2.73/16.62/110.33us (p99.9 worsened from75.97us). Measured FPR4.9424%, within5%; all WAL sync counters and WAL write/fsync I/O zero. All complete route profiles passed. This result does not resolve retained-precision issues generally; loaded/compacted topology differs across independent runs. A native982833/ticks301667890 finished normally.
B active axiom-ycsb-eval-static-b-waloff-b-v16-vsW81K.service; packet /mnt/nvme1/axiom-pressure-service.20261020/kv/runs/waloff-b-v16.vsW81K; mainPID994569, started18:26:30Z. Controller982639 continues B->D->E->F. No stop authorization. Full details assessment-waloff-v16.json.

2026-10-21T18:52:21.919568+00:00: B COMPLETE/PASS/reopened/archived. 903311 logical ops/s (+0.1992% vs sharing-on/WAL-on); load249.047s, run1107.04s, cleanup2.1663s. Peak RSS2231048KiB (+9.0683%); READ mean/p99/p99.9=111.01/360.96/477.44us (control111.31/360.45/476.67us); UPDATE2.18/8.38/16.96us. FPR4.9461%, within5%; all WAL activity zero. 225 complete route profiles within bounds. Archive SHA256 d47657e6c1314865d122944ea0ec96fe859af41cb6bf9e7bb7a07e7f4e4de7fb. Independent load/compaction topology differs; no causal precision-fix claim.
D active axiom-ycsb-eval-static-d-waloff-d-v16-78sVmM.service mainPID1004290, started18:51:39Z; packet /mnt/nvme1/axiom-pressure-service.20261020/kv/runs/waloff-d-v16.78sVmM. Controller982639 continues D->E->F. No stop authorization, engine or configuration change. Full details assessment-waloff-v16.json.

2026-10-21T19:19:19.955934+00:00: BLOCKER: D measured1B operations completed normally at1288830ops/s (-0.1580%vs today sharing-on/WAL-on1290870); load248.833s, run775.9s, cleanup2.16398s, RSS2113060KiB, FPR5.0914% exceeds5%. Separate reopen read/decode10000 checks all succeeded, but shutdown is deadlocked. Reopen nativePID1014343/start302026595, wrapper1014308, started19:11:03Z under controller982639. Both compaction producers retain four55827-record buffers totaling2009772bytes of2009806-byte journal cap and wait for733743/733284 bytes to scatter them; all route consumers idle. Source compaction.cpp matches committedHEAD. Capture/decision in waloff-d-v16-reopen-diagnostic; evidence archive SHA169da440a7c22c24966335ad4688182e288823fde71a9a8a077088f79b73a687. No engine/config/test changes, no process termination or runtime mutation. D is NOT validated; controller waits; E/F have not started. Correct bounded routing handoff and add deterministic regression; preserve original result and raw data. No stop authorization. See waloff-v16-blocker.json.
D's earlier resource observer captured constructor preflight; identity corrected18:56:05Z and original records preserved in waloff-d-v16-observer-identity-correction.json. First~2m of load process CPU/RSS samples missing; all measured-phase samples follow the correct PID, and separate device log is retained.
