# Large online index builds: Axiom against PostgreSQL, InnoDB and MyRocks

M9 "large online-index build rates", measured 2026-10-31/11-01 on the full-scale
order workload without foreign keys (999.56M records; `order_lines` holds
576.6M rows at load). Each arm loads, builds `lines_by_item(i)` on `order_lines`
with nothing else running, checks it, drops it, then rebuilds it online from the
start of the 1,800 s measured window under 96 mixed-workload clients (600 s
warmup), checks it again, closes, reopens and checks again. Each engine's
baseline is its earlier run of the same workload that never had the index:
Axiom `wal-catalog-overlap` r1 (10-30), and the 10-28 PostgreSQL (6 GiB cap),
InnoDB and MyRocks runs. Packets, logs and the comparison JSON are under
`/mnt/nvme1/axiom-index-build.20261030` (`comparison-index-build.json`,
`compare-index-build.py`).

## Results

| Engine (build method) | Idle build, 576.6M rows | Online build | Clients during online build vs baseline | Clients after build vs baseline | Full window commits/s vs baseline | p99 ms vs baseline | Arm |
|---|---|---|---|---|---|---|---|
| **Axiom r4** (r3 + grace-period schema gate + batched conflict validation, `b496216`) | **132 s** (4,379.8k rows/s) | **326.4 s** (753.0M rows scanned) | 20,625 vs 56,630 (−63.6%) | 50,349 vs 54,204 (−7.1%) | **44,965.0** vs 54,645.9 (−17.7%) | 10.75 vs 8.00 | PASS |
| Axiom r3 (build-cost fixes, `d757c9e`) | 136 s (4,235.2k rows/s) | 328.2 s (751.7M rows scanned) | 21,295 vs 56,632 (−62.4%) | 49,572 vs 54,201 (−8.5%) | 44,418.4 vs 54,645.9 (−18.7%) | 10.75 vs 8.00 | PASS |
| Axiom r2 (parallel backfill, 32 builders, `e62a355`) | 220 s (2,615.5k rows/s) | 512.5 s (764.1M rows scanned) | 24,985 vs 55,288 (−54.8%) | 49,410 vs 54,388 (−9.2%) | 42,459.7 vs 54,645.9 (−22.3%) | 11.27 vs 8.00 | PASS |
| Axiom r1 (one batched builder, `883ba8f`) | 2,235 s (258.0k rows/s) | 5,625.8 s (1,800 s under load, rest alone) | 47,976 vs 54,644 (−12.2%) | — | 47,977.7 vs 54,645.9 (−12.2%) | 8.91 vs 8.00 | stopped after online check |
| PostgreSQL tuned r2 (9 build workers, 1 GiB sort memory) | 441 s (1,307.0k rows/s) | 526.8 s | 10,068 vs 21,152 (−52.4%) | 19,628 vs 20,557 (−4.5%) | 16,832.2 vs 20,731.9 (−18.8%) | 44.04 vs 34.60 | PASS |
| PostgreSQL defaults r1 (`CREATE INDEX CONCURRENTLY`, 2 workers) | 478 s (1,206.9k rows/s) | 745.5 s | 10,431 vs 21,112 (−50.6%) | 19,236 vs 20,462 (−6.0%) | 15,591.5 vs 20,731.9 (−24.8%) | 52.43 vs 34.60 | PASS |
| InnoDB tuned r2 (64 MiB sort buffer, 32 GiB online log) | 1,258 s (458.3k rows/s) | 2,493.3 s (1,800 s under load, rest alone) | +1.1% (no measurable cost) | — | 10,159.4 vs 10,050.7 (+1.1%) | 31.98 vs 36.70 | PASS |
| InnoDB defaults r1 (`ALGORITHM=INPLACE, LOCK=NONE`) | 1,309 s (440.6k rows/s) | **failed after ≈2,407 s** (MariaDB 1799) | +0.8% (no measurable cost) | — | 10,134.2 vs 10,050.7 (+0.8%) | 31.98 vs 36.70 | FAILED |
| MyRocks (`ALGORITHM=INPLACE, LOCK=SHARED`) | 2,207 s (261.3k rows/s) | 2,350.6 s, writes blocked throughout | 0 commits/s (−100%) | — | 4.2 vs 15,447.7 (−100%) | 41.94 vs 42.99 | PASS |

Index correctness: Axiom's full count (16 read transactions over 64+64 key
ranges) matched exactly after the idle build (576,600,000 entries = rows), after
the online build (r2 1,079,785,710; r3 1,096,517,140; r4 1,102,558,600 = rows) and after reopen;
r1's serial counts matched the same way. Competitors used 1,000 sampled per-item probes against the
generated rows (exact at every check that ran); their builds are the vendors'
own code.

## What the numbers say

- Parallel builders made Axiom's idle build 10.2× faster than one builder and
  2.2× faster than PostgreSQL, 5.9× faster than InnoDB and 10.0× faster than
  MyRocks. Online, Axiom finished in 512.5 s against PostgreSQL's 745.5 s.
- Online builds trade build time against foreground throughput differently:
  - Axiom r2 and PostgreSQL both lose about half their client throughput while
    building. In absolute terms Axiom clients still committed 2.4× PostgreSQL's
    rate during the build and 2.7× over the window, at 11.3 ms against 52.4 ms p99.
  - One Axiom builder cost clients 12.2% but took 94 minutes.
  - InnoDB left clients untouched but did not finish: after about 40 minutes of
    sustained writes its online-change log exceeded
    `innodb_online_alter_log_max_size` (128 MiB, MariaDB's default, kept by the
    validated profile) and the `ALTER` aborted with error 1799.
  - MyRocks cannot keep writes running during `ADD INDEX` (`LOCK=NONE` is
    rejected with MariaDB 1845); with `LOCK=SHARED` every client blocked on its
    first write for the full 2,350.6 s build.
- Axiom's online scan re-copies rows that clients already indexed during the
  build (764.1M rows scanned for a table that ended at 1.08B; r1 scanned 1.09B).
  The result is exact; the extra work is not skipped.
- After the build, Axiom's index data enlarges the periodic bottom-tier
  compactions (246 GB / 83 s and a following heavy one in r2; r1 534.7 GB /
  129 s against the baseline's 479.9 GB / 94 s).

## Tuned competitor reruns (2026-11-03)

The r1 competitor arms used each vendor's default build settings, while Axiom
used 32 builders. At the author's request PostgreSQL and InnoDB were rerun
(r2) with build-specific settings; everything else, including the benchmark
binary (`extension-v2`), is identical to r1 (`profiles-tuned/`,
`prepare-competitor-tuned.py`, `chain-tuned.py`).

- PostgreSQL: `max_parallel_maintenance_workers` 2 → 31 (leader + 31 = Axiom's
  32 builders), `max_parallel_workers` 8 → 32, `max_worker_processes` 8 → 40,
  `maintenance_work_mem` 128 MiB → 1 GiB, `autovacuum_work_mem` pinned at the r1
  value (128 MiB). PostgreSQL sized the build from the table and launched 9
  workers for both builds (`postgresql-r2-workers.jsonl`).
- InnoDB: `innodb_sort_buffer_size` 1 MiB → 64 MiB (its maximum),
  `innodb_online_alter_log_max_size` 128 MiB → 32 GiB. MariaDB builds an index on
  one thread.

Results:

- PostgreSQL's idle build went 478 → 441 s (−7.7%) and its online build 745.5 →
  526.8 s (−29.3%). Only the table scan and sort use the workers; the tree load
  and both `CONCURRENTLY` validation passes run on one process and took about 6
  of the online build's 8.8 minutes. Axiom's idle build stays 2.0× faster; its
  online build (512.5 s) is now only 2.7% faster, at a similar relative client
  cost (−54.8% vs −52.4%) and 2.5× PostgreSQL's absolute commits during the
  build.
- InnoDB's idle build went 1,309 → 1,258 s (−3.9%). With the larger log its
  online build completes, in 2,493.3 s: 4.9× Axiom's. Its clients lose nothing
  measurable while it runs; the build thread got a small share of the device
  under load (table scan ≈30 min under load vs ≈15 min idle).

## Build-cost fixes (2026-11-03, r3 and r4)

Profiled on the 50M-row `index_build_bench` micro (`/mnt/nvme1/axiom-build-profile.20261103`),
the parallel backfill spent 8.2 µs of CPU per row, over half of it on per-key
transaction bookkeeping: every source row was tracked through an ordered set,
every index entry was locked and validated at commit, a registry rwlock was taken
twice per row, and each batch waited for its WAL fsync. Under 32 synchronous
updaters, builds also stalled 0.7–22 s at READY waiting for the exclusive schema
lock (glibc's reader-preferring `std::shared_mutex` starved it).

| Commit | Change | 50M micro, idle (2 runs) |
|---|---|---|
| baseline `e62a355` | — | 2.88M rows/s, 7.9 µs/row |
| `be92dc5` | non-unique backfill entries published untracked (`Transaction::PutUntracked`); the source row owns the conflict | 3.41M, 6.07 µs |
| `f5e3914` | batch source rows tracked in one call (flat buffer, one registry lookup) | 4.26M, 5.14 µs |
| `2b3a9da` | batches unsynced; READY's synchronous commit is the durability point (WAL prefix) | 4.03M, 5.17 µs |
| `1a12d7f` | buffer reuse | 4.56M, 4.73 µs |
| `d7b6183` | grace-period schema gate: transactions never wait for schema changes; READY keeps the generation and waits for nothing | READY wait 0.7–22 s → 0.0 s under 32 updaters |
| `b496216` | conflict validation probes memtables 64 keys at a time (`FindLatestBatch`) | 4.61 → 4.18 µs/row idle, 5.23 → 4.74 µs with 32 updaters |

Larger batches (4× and 16× the 64 KiB WAL buffer threshold) were measured and
rejected: no idle gain, and under 32 updaters 3–11× more batch retries
(`batch-scale.log`). The updaters-only commit-path A/B for the schema gate gave
53,935 vs 52,945 updates/s (old vs new, 3 alternating runs each; the old path's
own spread was 5%).

At full scale Axiom's idle build is 3.3× faster than tuned PostgreSQL's and its
online build 1.6× faster, with 2.67× PostgreSQL's commits over the window at a
quarter of its p99 and a smaller relative window loss (−17.7% vs −18.8%).
PostgreSQL keeps a smaller relative dip *during* its build (−52.4% vs Axiom's
−63.6%), over 527 s instead of 326 s. What remains of Axiom's loss is build CPU
and I/O: builders run 17–20 of 32 cores busy, waiting on one-page-group scan
reads, and about a third of build CPU plus the −7.1% after the build is the
engine writing every index entry through memtables, flushes and tier merges.

## Open questions for the author

1. Should Axiom's online build yield to foreground work (fewer builders while
   clients are active, or letting the existing pressure pacing slow builder
   batches)? r4 shows the cost of 32 unthrottled builders.
2. (Answered 11-03: InnoDB rerun with a 32 GiB online log; it completes.)
3. (Answered 11-03: not pursued.) Builders writing each batch's index entries
   as one finished sorted file that the engine adds directly, stamped older
   than any later client change. The engine sends each key to its newest
   location and orders tiers by age, so such a file would need a new place
   below the bottom tier; the author ruled that the tiered engine does not
   change.
4. Engine: compaction throws `route transfer has no involved entries`
   (`src/compaction.cpp`, `BuildRouteTransientBudget`) after a `DeleteRange` over
   a small key prefix in the sanitizer build; reproduced 2/2 and worked around in
   the relational layer only.

## Future work: one range lock and one range check per batch (11-03, reverted)

Each backfill batch still takes a lock and makes a conflict check for every
source row it copied (c8 profile, idle: per-row checks 10.5% of build CPU, per-row
locks about 4.5%). A replacement was built and measured, then reverted at the
author's direction and left as future work. It is saved as a patch against
`67b8d36`: `/mnt/nvme1/axiom-build-profile.20261103/range-lock-per-batch.patch`
(sha256 `9f6ebeff…c2af8`); its new tests were written but never compiled or run.

- `Transaction::TrackRangeForUpdate(family, lower, upper)`: one range per batch,
  from the batch's first key through the last row copied.
- Engine `HasRangeWritesSinceLocked`: one binary search per in-memory sorted
  run, then a walk over the records inside the range; a flush of records newer
  than the snapshot during the batch makes the batch redo.
- Lock manager: a new commit's range is installed at once (later commits
  touching it wait), then it waits only for commits already holding a key
  inside it, instead of scanning every lock chain under the exclusive lock.

50M-row micro, 2 runs each, against the c8 control (same code as `b496216`):

| | range lock, idle | c8, idle | range lock, 32 updaters | c8, 32 updaters |
|---|---|---|---|---|
| CPU per row | 3.43 / 3.39 µs | 4.18 / 4.18 µs | 3.92 / 3.89 µs | 4.73 / 4.75 µs |
| Build time | 12.91 / 10.96 s | 11.68 / 12.12 s | 11.74 / 12.89 s | 13.43 / 12.29 s |
| Rows/s | 3.87M / 4.56M | 4.28M / 4.12M | 4.26M / 3.88M | 3.72M / 4.07M |
| Batch retries | 0 / 0 | 0 / 0 | 95 / 87 | 120 / 126 |
| Updates/s | — | — | 11,717 / 9,240 | 10,774 / 13,342 |

Build CPU per row dropped about 18% (4.18 → 3.4 µs idle, 4.74 → 3.9 µs with
updaters), but build time and updater throughput did not change by more than
the runs' own spread. Fewer cores were busy (13.3–16.7 against 17.2–19.3), so
the builders spent the saved CPU waiting; where they waited was not measured.

## Other measured facts

- A single Axiom cursor reads one 16 KiB page group at a time (queue depth
  0.69, 92 µs per read, 57–124 MB/s); the serial full count took 1,451 s at
  576.6M rows and 3,164.9 s at 1.12B. Parallel key ranges reduced it to 135.2 s
  and 252.0 s.
- Loads: Axiom 472 s (r2) / 466 s (r1); PostgreSQL 1,965 s (baseline 1,685 s);
  InnoDB 941 s (baseline 1,020 s); MyRocks 578 s (baseline 1,497 s, older loader).
