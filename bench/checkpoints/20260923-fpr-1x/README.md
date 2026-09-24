# Authorized 1x FPR-target sweep

Run two fresh 5B loads, each followed by 1B workload A operations and cleanup.
Order: half the baseline 5% target (2.5%), then one-quarter (1.25%).
Both use 1x memtables AND pipeline: 11960320 bytes/shard and 637534208 bytes
total pipeline, adaptive 32 to 16 shards. Keep WAL off, 64KiB microcache,
16 load / 96 A clients, raw direct I/O, rolling bottom and oversized fold on.

Reuse exact qualified reserved-flush-workspace binary from the completed 64x:
b97845e6dee10ac3d87b5508da10baeafd50a962842d5c6bfc75943bb5200652.
No engine, shared harness, host setting, profiler, or RSS-cap change.
Targets are explicit native properties, verified against AXIOM_CONFIG.
Parameterize only the validator's expected FPR; retain correctness gates.
At 1x, flushes need not exceed the old 512KiB allowance: require actual events
and enforce their bounds, but do not require a large-batch rescue to occur.

Question: what are throughput, actual FPR, live fingerprint K, routing BPE,
HWM, CPU/I/O work and cleanup at the two tighter targets? Target is not outcome.
Use archived 1x/5% evidence; no extra control run authorized. That old binary
predates the reserved-workspace patch, so it is not an FPR-only controlled pair.
The two new arms use the same binary; differences in merge timing/topology
must remain visible in the full load + A + cleanup comparison.

Launch half with prepare.py half --launch. After complete, verified exit0/PASS,
launch quarter with prepare.py quarter --prior EXACT_HALF_ROOT --launch.
Do not overlap, open an old database, or read persistence-only TRL files.
Only guarded 2TiB raw scratch on /dev/nvme2n1 is replaced. Preserve all results,
source, binaries and checkpoints on root. Every stop request needs a new
timestamp bound to the exact current status/unit/PIDs; historical requests
are exhausted. Continue monitoring both authorized runs to completion.
No commit/push requested.
