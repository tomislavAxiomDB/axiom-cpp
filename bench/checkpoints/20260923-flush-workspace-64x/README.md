# Authorized64x with reserved flush workspace

User: "do64x" after completed fixed32x. Run one fresh5B load plus1B workloadA,
scaling BOTH per-shard memtables and total pipeline64x:765460480bytes/shard
(730MiB),40802189312bytes pipeline(38GiB),adaptive32->16shards. Same16/96clients,
WALoff,64KiB microcache,rawdirect storage,rollingbottom/oversized policy enabled.

Reuse EXACT completed32x executable and frozen source/build/test artifacts:
/home/ubuntu/axiom-flush-workspace-32x.20260923.2ehnuwwy
SHA256 b97845e6dee10ac3d87b5508da10baeafd50a962842d5c6bfc75943bb5200652.
No engine, harness, profiling or host-setting change. No new control; the32x
completed arm is the same-binary baseline. Old16x is a secondary comparison
with old workspace policy AND one-quarter the new memory budget.

Keep original tracked-run/raw-identity/exclusive-lock/header/permission guards.
Exact completed predecessor is runner965660/ticks54040049,native965862/ticks54046905,
unitaxiom-ycsb-postload-flush-workspace-32x-2ehnuwwy.service,finished02:44:50Z.
Verify all predecessor manifests and inactive/absent processes before replacing
only the guarded2TiB disposable raw scratch. Results/logs remain on root.
The earlier stopped-unfixed32x request is exhausted and NEVER applies here.

Use detached user service; no new RSS cap and no queued follow-on arm. Preserve
inputs/results on root. Monitor40-50s,verify native identity/settings and funded
parallel admission. Complete load,A,cleanup and validators; report throughput,
CPU/device work,peakRSS,latency,FPR,routingBPE,livefingerprintK and remaining
stalls against completed32x. Do not end at launch or call early rate a final win.
No commit/push requested. No use of persistence-only TRL files for live work.
