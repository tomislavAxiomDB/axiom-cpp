# InnoDB relational comparison

The user requested this extension on 2026-10-28 after the completed
[Axiom/MyRocks/PostgreSQL comparison](relational_myrocks_comparison.md).
The objective is one complete InnoDB resource point, followed by comparison of
read/update throughput, latency, memory, CPU, I/O, storage and restart cost.
No Axiom optimization or additional competitor rerun precedes this arm.

## Shared workload and guarantees

Use the exact MariaDB 11.8.6 packages and Connector/C from the MyRocks run.
The same schema file supplies all ten table definitions (nine business tables
and the shape row); only `ENGINE=ROCKSDB` becomes `ENGINE=InnoDB`. Procedures,
normal primary/secondary indexes, integer-cent amounts, result draining and
the prepared client protocol are shared. Every procedure commits or rolls
back before returning its result and rolls back on a SQL exception.

The unchanged representative workload has 999,561,142 initial entries,
1,922 warehouses, 16 loaders, 96 transaction callers, 600 seconds of warmup
and 1,800 seconds of measurement. The mix is 45/43/4/4/4
NewOrder/Payment/OrderStatus/Delivery/StockLevel, seed 20261007. This is a
TPC-C-style comparison, not a compliant TPC-C result.

REPEATABLE READ and MariaDB's native snapshot isolation remain enabled.
MariaDB 11.8 reports changed-row snapshot conflicts as error 1020; the adapter
counts these as aborted attempts without retry, alongside deadlock/time-out
conflicts. The initial qualification exposed this missing error classification
after deterministic business parity had passed. Its failed packet is retained;
the fix preserves isolation and the stored procedures' full rollback behavior.

## Explicit resource point

The profile is derived from retained controls, not host option files:

| Setting | Selected value and basis |
|---|---|
| Buffer pool | 1 GiB, the recorded RocksDB aggregate 128 MiB × 8 write budget, also used for PostgreSQL shared buffers |
| Redo file on disk | 1 GiB, derived from the same aggregate budget; not counted as RAM |
| Log buffer | Native 16 MiB |
| Load transaction envelope | The same 128 MiB logical batch budget divided across loaders, with row/index widths determining rows per batch |
| Read/write I/O and purge workers | Native 4/4/4; no worker matching against Axiom or RocksDB |
| Flushing capacity / emergency ceiling | 21,083 / 42,166 pages/s |
| Neighbor flushing | Disabled for the local NVMe workload |
| Data and log I/O | Native O_DIRECT / unbuffered file settings |
| Commit and page integrity | Sync redo commits, doublewrite ON, full_crc32 checksums |
| Allocator | The same jemalloc server preload as MyRocks |
| Total service memory | Existing unlimited allowance, swap disabled; actual process and cache costs measured |

Flushing capacity is the ceiling of the completed MyRocks NVMe1 host write
bytes divided by sampled seconds and the native 16 KiB InnoDB page size.
The emergency ceiling uses the documented factor of two. This avoids the
native 200/2,000 starting values but is only an evidence-based starting point,
not a hardware capacity measurement or a claim of optimal tuning. The inputs
and formula are recorded in `innodb-profile.json`; measured capacity is never
an implementation constant. Native adaptive flushing and emergency synchronous
flushing remain enabled. All effective settings are verified before application
table creation and again at server restart, and server mappings verify jemalloc.

Initial load uses the same disjoint bounded INSERT SELECT batches with
uniqueness and WAL enabled. The post-load maintenance interval includes
FLUSH TABLES FOR EXPORT / UNLOCK TABLES and ANALYZE, keeping the normal runtime
flushing policy unchanged. The export lock is acquired only after loaders join.
The fixture checks this path before the representative launch.

## Qualification, lifecycle and evidence

Qualification matched the retained 1,000-operation trace and complete contents
of nine tables, then passed 2,000 concurrent attempts, business totals,
duplicate constraints, rollback, clean reopen and real server restart.
Release and ASan/UBSan builds passed, as did the MyRocks regression fixture.
All three have trace SHA-256
`4ba13b2f1f7919df15ee31843a0107ea0829cebbd9ce8e47a2956e1d68677d6e`.
Nine Python guard tests and five native preflight cases passed. Native preflight
rejects workload, engine, memory-policy and load-envelope drift.

The full arm must complete load, warmup, measurement, initial/final sampled
business checks, reopen and actual server restart before reporting a completed
score. Whole-service memory includes client/server processes, shared mappings,
kernel memory and charged filesystem cache. CPU and memory are service-wide;
device I/O counters are host-wide. Storage totals need the final population
alongside them because timed runs create different numbers of rows.

Campaign: `/mnt/ebs-archive/axiom-innodb-relational.20261028`.
All 310 frozen source, binary, dependency and profile inputs were verified at
launch and after completion. Runs and checks were serialized under the benchmark
lock. The InnoDB service ran from 06:48:31 to 07:47:03 UTC on 2026-10-28 and
exited successfully after actual server restart verification. The completed
controls were reused without altering their measurement evidence. The reviewed,
inactive PostgreSQL 6 GiB database image was retired for scratch space under
the standing disposable-database authorization; its complete logs/results and
file manifest remain archived in `retire-reviewed-postgresql6.json`.

## Completed results

The campaign's `comparison.json` contains all four completed results. InnoDB
committed 18,091,441 measured operations in 1,800.020264768 seconds, with 80,164
conflicted attempts (0.441%). All initial/final business checks, client reopen,
actual server restart checks and clean shutdown passed. At this scale the
checks cover committed business totals and 10,000 sampled relations; exhaustive
row parity belongs to the small fixtures. There were zero memory-limit or OOM
events. These restart results concern clean, warm-state lifecycles, not crashes.

| Metric | Axiom | MyRocks | PostgreSQL 6 GiB | InnoDB |
|---|---:|---:|---:|---:|
| Measured commits/s | 47,531.95 | 15,447.75 | 20,731.91 | 10,050.69 |
| Load entries/s | 1,341,957 | 667,697 | 593,380 | 979,797 |
| Load seconds | 744.85 | 1,497.03 | 1,684.52 | 1,020.17 |
| Post-load flush seconds | 0.108 | 0.224 | 29.675 | 0.959 |
| Mean measured service memory, GiB | 3.703 | 11.698 | 5.999 | 1.541 |
| Peak service memory, entire lifecycle, GiB | 5.479 | 18.255 | 6.000 | 2.127 |
| Committed p50, ms | 1.475 | 5.243 | 2.359 | 7.471 |
| Committed p99, ms | 10.748 | 42.992 | 34.603 | 36.700 |
| Committed p99.9, ms | 23.069 | 59.769 | 63.963 | 77.595 |
| Maximum committed latency, ms | 113.154 | 1,041.519 | 163.845 | 390.649 |
| Mean CPU cores | 23.25 | 19.72 | 11.65 | 13.34 |
| Approximate CPU microseconds / committed operation | 489 | 1,277 | 562 | 1,328 |

Axiom's overall commit rate is 4.73 times InnoDB's at these profiles, while
InnoDB has the lowest observed mean and peak memory of the four engines.
InnoDB also loads faster than MyRocks and PostgreSQL. The comparison therefore
does not establish Axiom's dominance across both throughput and absolute memory.
InnoDB's small observed footprint leaves a concrete question for a separately
approved larger-buffer point; this run does not estimate its scaling curve.

InnoDB's measured memory consists of approximately 1.486 GiB private anonymous
memory, 0.016 GiB filesystem cache and 0.034 GiB kernel memory. The measured
phase's sampled peak is 1.550 GiB; the larger 2.127 GiB lifecycle peak occurred
outside that phase. These are whole-service values, not the small client's RSS,
and observed residency is not the minimum required memory.

| Committed operation p99, ms | Axiom | MyRocks | PostgreSQL 6 GiB | InnoDB |
|---|---:|---:|---:|---:|
| NewOrder | 10.224 | 16.253 | 22.020 | 41.943 |
| Payment | 8.389 | 4.850 | 14.942 | 13.894 |
| OrderStatus | 11.534 | 7.209 | 11.272 | 16.777 |
| Delivery | 17.302 | 12.583 | 21.496 | 41.943 |
| StockLevel | 25.166 | 69.206 | 71.303 | 16.777 |

Percentiles are histogram bucket upper bounds. InnoDB wins StockLevel p99
among these four observations. Its Payment median is also lower than Axiom's
(0.836 versus 0.999 ms), although its Payment p99 is higher. Per-operation
values describe the common mixed workload, not isolated operations.

Full 30-second InnoDB windows range from 9,035 to 11,068 commits/s, with a
10,109 median; the maximum source-sample gap is 1.001 seconds. Its throughput
is lower and more uniform than the Axiom control, whose windows include a
10,680/s trough and a 56,144/s maximum. One observation per competitor profile
does not establish confidence intervals or peak sustainable performance.

### I/O, deferred work and restart

InnoDB's sampled measurement interval recorded 1,566.25 GiB read and
1,522.07 GiB written on NVMe1, approximately 92,958 read bytes and 90,336 write
bytes per measured commit. These are host-device costs, not NAND wear or an
intrinsic write-amplification measurement. Its final private database occupies
192.46 GiB, including system files and redo, after 10,617,320 new orders and
10,132,426 payments across warmup plus measurement. Other engines created
different populations, so the smaller final image is not an equal-population
space-amplification result.

Native counters cover the entire 2,400-second mixed phase, including warmup:
133,680,726 buffer-pool reads against 3,404,158,433 logical read requests
(3.93%), 232,166 buffer-pool wait-free events, 117,395 row-lock waits and zero
additional log-buffer waits. The 93 log-buffer waits already present at mixed
start belong to earlier work. These counts do not measure blocked time or prove
a causal bottleneck; they support investigation of page availability before
attributing the result to commit logging or mutex contention.

The undo history list was 75,701 at mixed completion and reached zero during
the following validation/reopen interval. Final resource capture still showed
11,704 dirty pages; the subsequent clean server shutdown completed in 0.666
seconds. Actual server startup took 0.335 seconds, followed by business
verification, and final shutdown took 0.365 seconds. The 0.0018-second client
reconnect is reported separately and is not server recovery. This clean startup
is materially shorter than Axiom's 64.420-second reopen in the retained control.

Exact deltas are in `innodb-counter-analysis.json`; lifecycle and verification
receipts are in the representative packet and `final-verification.json`.
The analyzer reads archived evidence without reopening databases:

```sh
python3 bench/relational/summarize_rum.py \
  /mnt/ebs-archive/axiom-myrocks-relational.20261028 \
  --postgres-packet /mnt/ebs-archive/axiom-myrocks-relational.20261028/representative-postgresql-memory6g \
  --partial-postgres-packet /mnt/ebs-archive/axiom-myrocks-relational.20261028/representative-postgresql-memory9g \
  --innodb-packet /mnt/ebs-archive/axiom-innodb-relational.20261028/representative-innodb \
  --output /path/to/comparison.json
```

The interrupted 9 GiB PostgreSQL point remains explicitly partial. This
completes the requested InnoDB comparison, not the broader production release,
concurrency saturation, memory frontier or repetition program.

This extends the MariaDB comparison, not Oracle MySQL/InnoDB. One fixed profile
does not establish saturation, a Pareto frontier, or general engine superiority.
The Axiom throughput dips, 64-second clean reopen and relational API overhead
remain recorded limitations of the controls.

## References

- [MariaDB InnoDB variables](https://mariadb.com/docs/server/server-usage/storage-engines/innodb/innodb-system-variables)
- [MariaDB 11.8 transaction behavior](https://github.com/mariadb-corporation/mariadb-docs/blob/main/server/server-management/install-and-upgrade-mariadb/upgrading/upgrading-from-to-specific-versions/upgrading-from-mariadb-11-4-to-mariadb-11-8.md)
- [FLUSH TABLES FOR EXPORT](https://mariadb.com/docs/server/reference/sql-statements/administrative-sql-statements/flush-commands/flush)
