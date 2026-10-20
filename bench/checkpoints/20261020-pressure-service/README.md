# Validated pressure scheduling candidate, 2026-10-20

The user accepted this candidate for commit after both full workloads completed.
The broader scheduling investigation remains open; this checkpoint does not
declare the historical performance gap or all compaction stalls resolved.

The engine, tests, CMake configuration and benchmark stop guard in this commit
match the qualified `source-v12` snapshot. `validated-source-check.json` records
the hashes of all 22 changed files in those categories. Later changes are
documentation and evidence packaging.

## What changed

- Replace instantaneous queue-share admission with pressure-weighted bounds on
  replenishment past closed cohorts of unfinished work. Charge transfers using
  the backing device's existing request-size limit, including each separate
  request in a scan wave. Return the original charge on short/error completion.
- Admit complete, contiguous groups of disk tiers into an available destination
  without forcing an intermediate output or rewriting an unrelated resident.
  Preserve exact supersession, route publication, reader pinning and memory
  bounds.
- Price an eligible oversized terminal resident with an optional promotion and
  revalidate it under ownership locks. Do not admit a cheaper promotion that
  skips the resident when the combined work is unfunded.
- Keep the L0 quiet timer tied to L0 activity and join the routing governor
  before destroying the owner used by its callback.

Device geometry, allocator, workers, memory, cache, routing/FPR targets, WAL
settings and benchmark workload definitions were not changed. Notification
filtering from the deferred v11 experiment is not included.

## Complete results

| Metric | Retained v10 | Candidate v12 |
|---|---:|---:|
| KV, 1B load inserts/s | 3,725,660 | 3,745,480 |
| KV, 30M E operations/s | 135,181 | 156,532 |
| KV, run plus cleanup seconds | 223.77251 | 193.68228 |
| KV, scan mean / p99 microseconds | 732.71 / 4,186.11 | 629.67 / 3,819.52 |
| KV, whole-process peak RSS KiB | 1,960,664 | 2,038,120 |
| KV, routing bits/entry excluding fences | 9.817197830 | 9.844724735 |
| KV, measured negative-query FPR | 0.039501 | 0.039502 |
| TX, 1800s measurement commits/s | 72,357.7643 | 73,321.8001 |
| TX, warmup plus measurement commits/s | 73,539.7006 | 73,818.9429 |
| TX, mean / p99 / p99.9 microseconds | 1,319.37 / 8,388.61 / 14,942.21 | 1,302.28 / 8,257.54 / 15,990.78 |
| TX, whole-process peak RSS KiB | 5,431,428 | 5,665,712 |
| TX, routing bytes excluding fences | 2,541,315,232 | 2,699,119,664 |
| TX, routing bits/entry excluding fences | 8.708745189 | 9.515441563 |
| TX, close / reopen seconds | 1.0744 / 80.0010 | 0.9894 / 73.8391 |
| TX, completed-merge admitted payload bytes | 3,013,741,547,520 | 2,927,387,803,648 |

Both full runs exited normally. KV completed all 30M operations with zero errors
and passed the 10,000-key reopen check. TX completed 600s warmup and 1800s
measurement, with loaded, updated and reopened models passing. Its final route
walk reported zero duplicate entries, stale probes, migration flips and
reclamation errors. TX has no negative-key FPR probe; false probes under mixed
traffic are not an FPR measurement.

Qualification: 248 release tests, 42 pressure integration tests, 140 ASan/UBSan
tests, and focused macro-off/sanitizer scheduler checks passed. All seven
benchmark stop-guard tests also passed before commit. No test was allowlisted.
The optional-crash fixture correction waits for the operation's output
publication; selection alone occurs before its in-flight reservation. Exact
crash exits and reopened-model assertions remain intact.

The observed KV improvement is 15.79%, but rolling mode is disabled in that
profile, so the newly added resident-fusion path cannot explain it. Independent
loads/request interleavings and compaction timing produced two final runs
instead of three and fewer memtable cursors. The observed TX improvement is
1.33%, or 0.38% including warmup; one pair does not establish a robust broad
speedup. Peak RSS, routing BPE and some latency tails increased. These costs
were reported before the user's request to commit.

The first repaired TX lineage admitted 346.47GB in one job instead of 627.26GB
across two jobs. In this production run, full optional pricing deferred the
job until the existing required path fused all five inputs; the new optional
claim path is covered by correctness tests. Later geometry changes reduced the
whole-run saving to 86.35GB. The final slow window remains in the result.

Historical TX targets of 79.3–80.9k/s used older source and a different image.
They are not matched controls. See `reference-provenance.json`.

## Reproduction and evidence

`profiles/` preserves the actual representative settings. KV uses 1B loaded
keys, 30M E operations, 16 load / 96 workload clients, WAL on, sharing off and
rolling off. TX uses the original series28 image of 999,561,142 records,
96 clients, 600+1800 seconds, WAL off, sharing on and rolling on. Both retain
the 608MiB pipeline, 64KiB cache floor, 8 flush / 4 compaction workers, glibc
allocator and original raw-pool configuration.

`validation-v12.json` and `benchmark-build-v12.json` contain the exact build,
test and driver commands, return codes and binary hashes. `recorded-tooling/`
preserves the actual qualification/build/running and read-only analysis scripts.
These are records of this machine's workflow, with their original absolute
paths and one-run guards; they are not a portable launcher. Runtime dependencies
include the retained YCSB tree, the post-load `series.py` / `build_drivers.py`
helpers, the series28 image and the verified original whole-pool backup.

The verified archives listed in `receipts/` preserve the frozen source, binaries,
complete tooling, logs, profiles, raw-pool evidence and results. They reside in
`/home/ubuntu/axiom-pressure-service-results.20261020/`. The live evidence root is
`/mnt/nvme1/axiom-pressure-service.20261020/`; the full original pool backup there
must remain intact. No database image or build output is included in this git
checkpoint.

For read-only regeneration on the recorded machine:

```sh
python3 recorded-tooling/summarize_results.py kv /mnt/nvme1/axiom-pressure-service.20261020/kv/runs/resident-fusion-v12.GdSOHE
python3 recorded-tooling/summarize_results.py relational /mnt/nvme1/axiom-pressure-service.20261020/relational-v12/priced-fusion
python3 /mnt/nvme1/axiom-pressure-service.20261020/assess_v12.py
```

The comparison checks effective configuration equality, full phase lengths,
all model results and route invariants. All 454 candidate routing profiles
contain complete peak/limit fields and satisfy their logged transient bounds.
One baseline profile line was interrupted by another logger; that coverage gap
is retained explicitly.
