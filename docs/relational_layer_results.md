# Relational layer qualification and comparison

Completed 2026-10-28 on `feat/relational-layer-20261027`, based on `afa89e0`.
The design is in [relational_layer.md](relational_layer.md); the public API is
[`axiom/relational.h`](../include/axiom/relational.h). Changes remain uncommitted
in `/home/ubuntu/axiom-relational-layer` for review.

The previous implementation was transactional KV with hand-maintained tables
and indexes in the workload. The new optional `axiom_relational` library adds
a persisted schema catalog, typed rows, primary/unique constraints, automatic
composite and covering indexes, streaming access paths, batched reads across
tables, and resumable online index creation/drop. These operations use the
existing transaction and durability mechanisms. No existing core KV or original
workload implementation was modified.

This is an embedded relational storage API. SQL parsing, a query optimizer,
foreign keys, decimal types and general column migrations remain future work.
Large online index builds and the separate index-heavy performance matrix are
not qualified by this comparison. This delivery does not close every M9 release
gate or the broader production-readiness/evaluation plan.

## Correctness and recovery

- 25/25 selected release checks and 25/25 ASan/UBSan checks passed. They include
  four relational WAL/routing modes, transaction isolation and MultiGet,
  snapshots, column-family/drop recovery, WAL durability/tail recovery and
  range-delete regressions.
- Axiom, PostgreSQL 18.6 and SQLite 3.46.1 matched on 1,262 semantic commands per
  engine. Coverage includes typed values, NULLs, constraints, mutation, ordered
  access and rollback; the final 77 rows matched.
- The new API, PostgreSQL and unchanged legacy operation definitions produced
  the same nine tables and results over 1,000 deterministic business operations.
  A further 2,000 concurrent attempts per engine passed committed-counter and
  relation invariants. Concurrent histories naturally differ by scheduling.
- Business comparisons also passed ASan/UBSan and the actual uninstrumented
  performance build. PostgreSQL server restart verification passed.
- Library tests cover unique-claim races, stale-schema commits, savepoints,
  multi-table rollback, covering/non-covering cursor views, foreground writes
  during paused backfill, malformed catalogs, and abrupt process exits at
  BUILDING/progress/READY boundaries.
- Both representative arms passed initial and final state validation and
  close/reopen checks. PostgreSQL additionally passed a real server restart.
  All 5,905 pre-existing raw-pool entries retained their identities, sizes and
  allocations; device ownership/mode returned to `0:6 0660`.

These are selected regression gates, not a claim that every repository test or
the full production failure-injection matrix was run.

## Representative results

All three runs use the established five-operation mix, 999,561,142 initial
table/queue/index entries, 1,922 warehouses, 16 loaders, 96 mixed callers,
600 seconds of warmup and 1,800 seconds of measurement. The mix is
45/43/4/4/4 NewOrder/Payment/OrderStatus/Delivery/StockLevel. This is TPC-C-style,
not a compliant TPC-C result. Latency percentiles are histogram bucket upper
bounds for committed operations.

| Metric | Prior hand-written Axiom TX | New Axiom relational API | PostgreSQL 18.6 |
|---|---:|---:|---:|
| Committed transactions/s | 62,494.75 | 47,685.92 | 25,381.96 |
| Committed transactions in measurement | 112,490,929 | 85,835,004 | 45,688,199 |
| Commit p50 | 1.081 ms | 1.475 ms | 2.294 ms |
| Commit p99 | 8.651 ms | 10.748 ms | 19.399 ms |
| Commit p99.9 | 18.350 ms | 22.544 ms | 44.040 ms |
| Maximum observed commit latency | 150.441 ms | 140.607 ms | 402.056 ms |
| Conflicted attempts | 0.330% | 0.359% | 0.828% |
| Initial load entries/s | 3,574,928 | 1,305,870 | 489,400 |
| Initial load time | 279.603 s | 765.437 s | 2,042.424 s |
| Post-load flush/maintenance | 0.232 s | 0.176 s | 21.556 s |
| Measured-phase full-group memory peak, sampled | unavailable | 4.91 GiB | 137.48 GiB |
| Entire-lifecycle full-group memory peak | unavailable | 5.43 GiB | 137.68 GiB |
| Measured-phase average CPU cores, full group | unavailable | 23.33 | 13.85 |

The new API achieved 1.879 times PostgreSQL's aggregate commit rate in this run.
It was **23.70% slower than the prior hand-written Axiom workload**, with higher
p99 latency and a 2.74-times longer load. That difference is material. The new
API checks schemas and primary/unique constraints, derives index mutations and
encodes full typed rows; its values also carry primary columns and codec bytes.
The old loader directly inserted encoded KV entries, whereas the new loader
uses relational Insert in byte-bounded transactions. These measurements do not
isolate each added cost or establish a raw-KV regression.

Both Axiom runs used their existing WAL-enabled, nonsynchronous load writes
followed by Flush. Mixed transactions explicitly used synchronous commits.
PostgreSQL loaded native typed tables with INSERT SELECT in disjoint partitions,
including automatic indexes and WAL, then CHECKPOINT and ANALYZE. Load methods
and their maintenance time are reported separately from mixed throughput.

| Committed p99 by operation | Prior Axiom TX | New relational API | PostgreSQL |
|---|---:|---:|---:|
| NewOrder | 7.995 ms | 10.224 ms | 18.874 ms |
| Payment | 7.078 ms | 8.389 ms | 15.729 ms |
| OrderStatus | 10.224 ms | 11.534 ms | 5.374 ms |
| Delivery | 13.631 ms | 17.302 ms | 18.350 ms |
| StockLevel | 20.447 ms | 25.166 ms | 48.234 ms |

PostgreSQL is faster on OrderStatus latency. The aggregate advantage does not
mean Axiom wins every access path.

## Variation, cleanup and recovery

Full 30-second windows, derived consistently from the recorded one-second
counters, show the following committed rates. Maximum sample gaps were below
1.005 seconds. Window boundaries use linear interpolation; overall throughput
uses the exact final counters and actual elapsed measurement time.

| Window rate | Prior Axiom TX | New relational API | PostgreSQL |
|---|---:|---:|---:|
| Minimum | 13,193/s | 11,104/s | 22,344/s |
| Median | 68,975/s | 53,719/s | 25,455/s |
| Maximum | 74,263/s | 56,355/s | 27,474/s |

The new layer has substantial interval variation, including about 11.1k/s
between measurement seconds 1,200 and 1,260. The prior Axiom run also has dips;
their cause is not established by this comparison. The new run's maximum
observed operation latency was 140.6 ms, so these interval-rate drops should not
be described as multi-second pauses in individual operations. No memory-limit
or OOM events were recorded in either new representative arm.

Axiom's first close took 0.670 seconds, reopening took 66.489 seconds, and final
close took 0.650 seconds. The prior TX reopening took 70.256 seconds. PostgreSQL
client reconnect took 0.003 seconds; that is not server recovery. Its separate
server shutdown/restart took 0.114/0.112 seconds, followed by verified reads and
a 0.032-second final shutdown. These are clean, cache-warm lifecycle checks,
not cold power-loss recovery benchmarks.

## Resource accounting and comparison limits

The host has 32 logical CPUs (Intel Xeon Platinum 8559C) and 259,750,960 KiB of
RAM. Both services retained the existing unlimited memory allowance. PostgreSQL
used captured defaults, including 128 MiB shared buffers, with REPEATABLE READ,
fsync, full-page writes and synchronous commits enabled. The large group
footprint is predominantly filesystem cache, not its small client process.
The measurements count server/client processes, shared mappings and charged
file cache together; shared buffers are not summed once per backend.

Axiom retained glibc/16 arenas, the 608 MiB pipeline, 32 shards, 8 flush workers,
4 compaction workers, 2 merge partitions, K=8, rolling bottom, 5% target FPR,
the existing cache-sharing policy and raw pool. Axiom used direct raw I/O on
NVMe2; PostgreSQL used a buffered filesystem on NVMe1. These actual memory and
storage differences are explicit: this is not an equal-memory experiment or
a universal engine ranking. No resource tuning was applied to improve a score.

Over approximately 1,799 sampled measurement seconds, Axiom's device recorded
3.197 TB read and 1.851 TB written; PostgreSQL's recorded 0.499 TB read and
4.084 TB written (decimal TB). These are host-wide device counters, not
per-service attribution. The other data device recorded no I/O in each arm's
sampled window. I/O latency is not inferred from the host's discontinuous time
counters. CPU and memory metrics, in contrast, cover the actual service group.

Axiom's routing statistics at the end of warmup plus measurement were
1,988,820,208 routing bytes excluding fences and 8.912 bits per physical route
entry, over 1,785,306,857 physical entries. The combined 40-minute mixed window
added 774,650,940 probes and 29,823,015 false probes. Their 3.85% ratio is a
candidate fraction, not a calibrated per-negative-query FPR. Final mixed
statistics reported zero duplicate routes, stale probes and reclamation errors.

The retained-catalog reader recorded 444,818,522,112 additional bytes of occupied
1 MiB raw extents after Axiom's full lifecycle. PostgreSQL reported
339,063,551,679 bytes through pg_database_size. Those accounting definitions
differ, and Axiom executed more transactions and created more rows in the same
time. They do not establish a storage-amplification win. Likewise, the prior
Axiom run's 5.184 GiB process RSS and the new run's 5.145 GiB process RSS are
not evidence of a memory optimization: end-of-run populations differ.

One representative run per engine establishes these observations, not a
confidence interval. The new API's overhead, load path and interval variation
are concrete targets for subsequent profiling. Online index backfill currently
used one durable transaction per row (1,226 rows/s in a later 50M-row diagnostic);
it now batches up to the WAL envelope (234,356 rows/s in the same diagnostic).
Performance acceptance is separate from the passing correctness gates.

## Evidence and reproduction

The immutable campaign is
`/mnt/ebs-archive/axiom-relational-layer.20261027`:

- `comparison.json`: exact results, per-operation histograms, 30-second window
  rates, resource summaries, lifecycle times and comparison limits.
- `representative-postgresql/`: PASS summary, effective settings, native output,
  process/cgroup samples and server shutdown/restart verification.
- `representative-axiom-r1/`: PASS summary, native output, samples, allocation
  catalogs and restored-permission receipt. Its executed plan is
  `plan-executable.json`; `launch.json` contains the exact service command.
- `seal.json`: original qualified source, binary, profiles and dependency hashes.
  `launch-correction-1/seal-complete.json` additionally pins the corrected
  controller and executed replacement plan. Benchmark C++/SQL source and binary
  remained identical between arms and match the current implementation.
- `qualification/` and the named gate receipts: semantic, deterministic business,
  concurrent/recovery, sanitizer and performance-build checks.

Two safeguards rejected setup before any representative Axiom database opened.
The initial diagnostic build had timing instrumentation enabled; a dedicated
performance build restored the previous compile profile and passed its tests.
The first Axiom service then compared live tuple allocation pairs with archived
JSON lists. Normalizing their representation fixed that check without ignoring
any retained identity, size or allocation bits. Focused tests and a live read-only
catalog comparison passed; all retained entries were unchanged. The original
rejections and intermediate package checks remain archived. The replacement
controller's complete import dependencies were checked before relaunch.

Both services are finished. Generated database images remain in their owned
namespaces for review. No pre-existing database was deleted or reformatted.

Reproduce the archived analysis without reopening a database:

```sh
python3 bench/relational/summarize.py \
  /mnt/ebs-archive/axiom-relational-layer.20261027 \
  --axiom-packet /mnt/ebs-archive/axiom-relational-layer.20261027/representative-axiom-r1 \
  --baseline /mnt/ebs-archive/axiom-page-checksums.20261027/tx \
  --output /tmp/relational-comparison.json
```

Build and fixture instructions are in
[`bench/relational/README.md`](../bench/relational/README.md). Representative
plans reject configuration drift before database creation and run serially
under the benchmark lock. Do not reuse fixture settings for performance claims.
