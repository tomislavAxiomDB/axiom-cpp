# Authorized E/F continuation, 2026-09-23

User: "Now let's do workloads E and F" after the completed A/B/C/D repair sweep.
Run E200M then F1B transactions, each following a fresh5B load. Existing workload
definitions: E95% scans/5% inserts, uniform scan lengths1..100 and Zipfian starts;
F50% reads/50% read-modify-write. F throughput counts transactions, not its
approximately1.5B underlying Get/Put calls.16load/96workload clients,608MiB
pipeline,11,960,320B per shard,64KiB obligatory cache+pipeline sharing,WALoff,
targetFPR.025,rolling bottom+oversizedincomingfold. No engine/harness change.

Reuse qualified binary124572f07efedae7ad9dc9fa1d5a1d0cb050d850b3aa493011151fe618674174.
Exact predecessor is repairedD, finished17:21:41Z; verify its frozen results,
inactive unit/PIDs, ticks, permissions and completed coordinator before reuse.
Only the same authorized raw2TiB scratch extent may be replaced. Preserve all
source/logs/results on root. No stop request and no authority to stop other runs.
The detached guarded coordinator advances only after successful native exit,
operation/read/scan validation, resource/routing gates and permission restore;
no automatic retry/restart or new control runs.

Read path distinction: scans need not use the point-read page cache. Zero E cache
hits or zero lending is a valid observed outcome, not a reason to alter the
workload/validation. Report scan work/folds, throughput, latency, cleanup, CPU/I/O,
RSS HWM, joint memory bounds, FPR and effective K. Existing A/B/C/D sharing
controls are not E/F controls; older configurations are contextual only.

Do not end at launch. Monitor both full arms through cleanup/validation and
preserve their results. Any failure closes only that arm; diagnose the concrete
failure and execute the next authorized action. Do not manufacture a speedup.
