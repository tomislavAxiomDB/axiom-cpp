# Axiom AWS Benchmark Handoff

Updated: 2026-08-18 UTC

## How to continue

Read this file completely before acting. Treat the measurements below as
completed evidence; do not rerun them unless a replicate is explicitly needed.
The immediate next experiment is the SplinterDB 48 MiB memtable arm described
at the end.

When giving the user a remote command, provide the complete copy/paste-ready
command block. Do not provide narration in place of commands. Never put `exit`
in an interactive shell block. After `sudo perf`, restore ownership of the
exact output files so that rsync can read them. Do not hot-patch source code in
shell commands; make principled repository edits, test them, and commit only
when requested.

## Repository state

- Local repository: `/root/axiom-cpp`
- Branch: `trl-dev`
- Dynamic memtable budget implementation commit:
  `426c1a6 Dynamically budget memtable generations`
- Focused tests passed when that change was made:
  `database_nowal_rotation`, `flush_pipeline`, and `memtable_budget`.
- The dynamic allocator grants a preferred large generation when space is
  available, shrinks later concurrent generations to an aligned minimum, and
  accounts for live reservations against the pipeline budget.

## AWS storage baseline

On `ubuntu@ip-172-31-43-77`, `/mnt/nvme1` measured approximately:

- Sequential write: 3,213 MiB/s
- Sequential read: 4,070 MiB/s
- Simultaneous read and write: 4,093 MiB/s read plus 3,213 MiB/s write

The device was effectively fully utilized by fio, but database load tests use
far less bandwidth and are not simple sequential-I/O-bound workloads.

## RocksDB AWS baseline

100M records, 16 YCSB clients, `meta_direct_nocache` preset:

- Foreground: 99.0922 s, about 1.009M raw ops/s
- WaitForCompact cleanup: 18.6184 s
- Settled throughput: 849,541.16 ops/s
- Maximum RSS: 997,500 KiB
- Database size: 11 GiB

## Recommended memory-matched Axiom result

Configuration:

- `AXIOM_MEMTABLE_SHARDS=32`
- `AXIOM_MEMTABLE_SET_BYTES=382730240`
- `AXIOM_MEMTABLE_PIPELINE_BUDGET_BYTES=637534208`
- `AXIOM_MAX_IMMUTABLE_MEMTABLE_SETS=4`
- delayed-write rate 0
- flush slowdown threshold 2 sets
- flush stop threshold 4 sets
- automatic flush-sort threads
- pace compensation enabled
- WAL enabled, 5 ms fsync period

Dynamic 608 MiB replicate 1:

- Tag: `aws-axiom-dynmem608-20260818T191853Z-131739`
- Foreground: 43.059 s
- Cleanup: 17.7073 s
- Settled: 1,645,648.99 ops/s
- RSS: 923,420 KiB

Dynamic 608 MiB replicate 2:

- Tag: `aws-axiom-dynmem608-v2-20260818T192103Z-131739`
- Foreground: 44.3191 s
- Cleanup: 10.7469 s
- Settled: 1,816,002.62 ops/s
- RSS: 957,972 KiB
- A 1M-operation reopen/read gate completed with no read failures and
  `K_FIELD_DRIFT_LEVELS=0`.

Across the two 608 MiB runs:

- Mean settled throughput: approximately 1.731M ops/s
- Mean RSS: 940,696 KiB
- Worst observed RSS: 957,972 KiB
- Approximately 2.04x RocksDB's settled throughput
- Mean RSS was 5.7% below RocksDB; worst observed RSS was 4.0% below RocksDB

The 640 MiB dynamic configuration was faster in one replicate but reached
1,028,168 KiB in another, so it did not reliably stay below the RocksDB RSS
baseline.

## SplinterDB AWS evidence

Original arm:

- 8 YCSB clients
- direct I/O and log enabled
- 1,024 MiB cache and 1,024 MiB checkpoint interval
- 24 MiB memtable
- fanout 8, I/O queue depth 256
- no explicit background workers (`memtable_bg=0`, `normal_bg=0`)
- Runtime: 437.026 s
- Throughput: 228,819 ops/s
- Cleanup: 0.380724 s
- CPU: 128%
- RSS: 1,168,284 KiB
- Database size: 37 GiB

16-client/background-worker arm:

- Tag prefix: `aws-splinter-load-100m-t16-bg2-4`
- 16 clients, `memtable_bg=2`, `normal_bg=4`, `queue_scale=100`
- Runtime: 426.761 s
- Throughput: 234,323 ops/s
- Cleanup: 0.294166 s
- CPU: 180%
- RSS: 1,193,332 KiB
- Database size: 40 GiB

Background-only arm:

- Tag:
  `aws-splinter-load-100m-t16-bg2-4-bgonly-20260818T194900Z-131739`
- Same 16 clients and background workers
- `queue_scale=18446744073709551615`
- Runtime: 429.061 s
- Throughput: 233,067 ops/s
- Cleanup: 1.6356 s
- CPU: 189%
- RSS: 1,176,376 KiB
- Database size: 41 GiB

Conclusion: moving queued maintenance exclusively to background workers did
not improve throughput. It was 0.5% slower than the `queue_scale=100` arm and
used slightly more CPU. Foreground participation in queued background work is
therefore not the primary bottleneck.

Both 16-client arms show a sharp throughput increase at roughly 70--75M
inserted records. This looks like a discrete tree/compaction topology phase,
so the 100M endpoint is somewhat phase-boundary-sensitive.

SplinterDB is not resource-comparable in the favorable direction: it uses more
RSS than the selected Axiom configuration, much less CPU parallelism, produces
37--41 GiB versus RocksDB's 11 GiB, and achieves only about 233K ops/s. Its
cleanup only closes the database and does not impose a RocksDB-like explicit
full compaction-settling boundary.

## Immediate next experiment

Run one controlled SplinterDB arm that changes only:

- `splinterdb.memtable_mb=48` instead of 24

Keep:

- 100M records and operations
- 16 YCSB clients
- `memtable_bg=2`
- `normal_bg=4`
- `queue_scale=18446744073709551615`
- direct I/O and log enabled
- 1,024 MiB cache/checkpoint
- 64 GiB disk, 4 KiB pages, 128 KiB extents
- fanout 8, I/O queue depth 256, filter hash bits 26
- HDR histogram measurement

Use a fresh timestamped target and capture the full log, `/usr/bin/time -v`,
exit code, throughput, cleanup time, RSS, CPU, and database size. Expected
runtime is about seven minutes. Compare against 233,067--234,323 ops/s and
watch whether the sharp acceleration boundary moves. If 48 MiB does not help,
do not blindly raise concurrency again; profile the shared tree/rotation and
task-queue paths or run a carefully bounded 64 MiB arm.
