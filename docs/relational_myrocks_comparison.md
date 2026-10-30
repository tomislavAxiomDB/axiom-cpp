# Relational RUM comparison with MyRocks

This extends the relational-layer comparison on `feat/relational-layer-20261027`.
The objective is to measure read/update performance against actual memory,
storage and I/O cost. Native use of available compute is part of the result;
equal worker counts are not an acceptance criterion. No engine hot path is
changed for this comparison.

The subsequent [same-version InnoDB extension](relational_innodb_comparison.md)
also completed on 2026-10-28. It reuses these controls and reports the fourth
engine separately, including its lower observed memory and lower aggregate rate.

## Resource profiles

The reference is the validated KV configuration, preserved in
`snapshot_production_profile.json`, not MariaDB's distribution defaults.

| Resource | Axiom | MariaDB/MyRocks | PostgreSQL |
|---|---|---|---|
| Write/page budget | Existing 608 MiB aggregate pipeline, 32 adaptive shards | Recorded RocksDB 128 MiB memtables, up to 8 buffers | 1 GiB shared read/dirty-page pool, derived from RocksDB's aggregate buffer capacity |
| Data cache | Existing 64 KiB floor plus unused pipeline capacity | Recorded 64 KiB data cache; index/filter metadata outside it | The shared pool above; additional OS file cache is measured |
| Background work | Existing 8 flush, 4 compaction workers, automatic sort pool and 2 merge partitions | Recorded 16 background jobs and 4 subcompactions | Existing PostgreSQL worker policies; 128 MiB per-maintenance workspace, derived from the recorded target-file budget |
| Storage | Existing direct raw NVMe2 pool | Direct reads and flush/compaction on NVMe1 | Supported buffered filesystem I/O on NVMe1 |
| Allocator | Existing glibc / 16 arenas | jemalloc, as in the RocksDB KV reference | Existing allocator settings |
| Durability | Existing WAL and synchronous mixed transactions | WAL enabled, flush-at-commit=1 | fsync, full-page writes, synchronous commits |

Axiom's complete effective configuration must equal the recorded profile.
MyRocks additionally preserves the recorded RocksDB level geometry, file sizes,
L0 thresholds, Bloom policy, concurrent memtable writes and no compression.
`myrocks_profile.py` maps exposed knobs and rejects effective-value drift before
application tables are created. It also checks the persisted RocksDB OPTIONS
file because MariaDB omits zero-valued bottommost compression from its SQL
options view. The actual allocator mapping is captured from `/proc/PID/maps`.

The original three-arm plan retained the existing unlimited service allowance.
After MyRocks and Axiom completed, the user stopped PostgreSQL during loading
and requested a replacement that prevents large page-cache accumulation. The
replacement uses a 9 GiB whole-service cgroup ceiling, with swap disabled and
no separate soft-throttle threshold. This allowance follows earlier bounded KV
peer evaluations; it includes server/client memory, shared mappings, metadata
and charged filesystem cache. SQL buffers, workers, durability and workload are
unchanged. This is a bounded PostgreSQL resource point, not an equal-cap
comparison with the completed Axiom/MyRocks arms. The interrupted unlimited
packet is retained and supplies no completed load or transaction score.

The user subsequently requested a 6 GiB PostgreSQL run after the 9 GiB run,
explicitly retaining the same shared-buffer size. That point uses the identical
executable and SQL resource profile; only the total cgroup ceiling changes.
The user then stopped the 9 GiB measurement early to prioritize the 6 GiB run.
Its final recorded sample contains 15,730,757 measured commits over
733.267203044 seconds (21,452.97/s), with zero OOM events/kills. This is partial
evidence: final-state validation, full-run latency and restart verification are
absent. Its server shut down cleanly; logs, profiles, samples and a database-file
manifest remain archived. Only that inactive run's disposable database files
were retired to restore space for the fresh 6 GiB run.

The 6 GiB run finished its full lifecycle at 06:11:04 UTC on 2026-10-28.
The comparison below uses a common measured prefix when assessing the cap
change and keeps the interrupted result separate from completed arms. The prior completed
uncapped PostgreSQL control used different shared-buffer/maintenance settings,
so its difference from these runs does not isolate the cap alone.

Configured buffers
are not total memory: SQL execution, locks, routing/index metadata, compaction
workspace and charged filesystem cache all count in the measured service group.
PostgreSQL's settings are analogous resource amounts, not MyRocks memtables or
an identical memory architecture. Its worker counts are not reduced to match
another engine. PostgreSQL 18 documents `debug_io_direct` as a developer-testing
feature with a performance penalty; this production-oriented comparison keeps
its supported buffered path and reports that memory/I/O distinction.

MariaDB 11.8.6 bundles RocksDB 6.29.5, whereas the prior KV arm used RocksDB
9.11.2. MariaDB does not expose the recorded native pipelined-write switch or
both write-thread yield controls. Those native transactional-path differences
remain explicit limits. This is a comparison of deployable relational stacks,
not an isolated estimate of SQL overhead on identical RocksDB binaries.

## Workload and invariants

The workload remains 999,561,142 initial table/index entries, 1,922 warehouses,
16 loaders, 96 mixed callers, 600 seconds of warmup and 1,800 seconds of
measurement. The deterministic mix is 45/43/4/4/4
NewOrder/Payment/OrderStatus/Delivery/StockLevel, seed 20261007. It is TPC-C-style,
not a compliant TPC-C result. The existing request loop and validation remain
unchanged.

MyRocks uses nine typed SQL tables, native primary/secondary indexes, joins,
prepared calls and repeatable-read transactions. Every procedure commits or
rolls back before emitting its result. The client consumes all CALL results,
including the trailing completion packet, and counts no success before the
protocol completes. Conflicted attempts are counted without retry. SQL errors
roll back the whole business operation. Foreign keys and generic relational
feature parity are not claimed.

The small correctness fixtures compare all nine tables. Representative runs
check 10,000 initial entries, committed business totals and 10,000 sampled
order/stock relations, then repeat the final checks after reopening and SQL
server restart. Passing that lifecycle does not mean every row in the full
database was exhaustively rechecked, and clean restart is not a crash test.

Load uses disjoint native INSERT SELECT batches with normal indexes, uniqueness
checks and WAL. Transaction size derives from one recorded memtable divided by
the loader count and the logical row/index width, also respecting the native
row-lock limit. This bounds logical batch bytes, not allocator overhead or RSS.
MyRocks retains an active transaction's writes in memory, so PostgreSQL's
loader-wide SQL transactions would be unsuitable here. Actual load throughput,
flush time and resource usage are reported separately from mixed transactions.

## Qualification and execution

The default-profile adapter and the mapped KV profile both match the retained
Axiom/PostgreSQL/legacy oracle on 1,000 deterministic operations and complete
contents of all nine tables. Each also passes 2,000 concurrent attempts,
committed-total/relation checks, duplicate constraints, error rollback and a
real server shutdown/restart. The mapped profile passes ASan/UBSan with leak
detection enabled. The release Axiom/PostgreSQL/legacy fixture also passes with
the selected PostgreSQL budget settings. Exact comparable trace SHA-256:
`4ba13b2f1f7919df15ee31843a0107ea0829cebbd9ce8e47a2956e1d68677d6e`.

Initial fixture failures are retained: MariaDB's reserved `lines` identifier
needed quoting, and its explicit CONSISTENT SNAPSHOT mode forbids writes.
The adapter uses ordinary START TRANSACTION under verified REPEATABLE READ,
which is MyRocks' writable snapshot-isolation path. A configuration preflight
also exposed MariaDB's omitted zero-valued compression field; verification now
uses the native persisted value, without waiving the compression requirement.

The full campaign is `/mnt/ebs-archive/axiom-myrocks-relational.20261028`.
MyRocks, Axiom and the 6 GiB PostgreSQL replacement passed load, mixed work,
validation, close/reopen and (for SQL servers) actual server restart verification.
All three services exited successfully. Source/binary/profile hashes,
effective settings, identities, one-second resource samples and lifecycle
receipts are archived. Runs are serial under the benchmark lock. The earlier
completed Axiom/PostgreSQL results remain separately preserved controls.

## Completed observations

The source of these tables is the campaign's `comparison.json`, generated by
`bench/relational/summarize_rum.py`. All three completed measurements lasted
1,800 seconds plus the drain of already-issued operations. Latency percentiles
are histogram bucket upper bounds for committed operations.

| Metric | Axiom relational | MariaDB/MyRocks | PostgreSQL, 6 GiB cap |
|---|---:|---:|---:|
| Measured commits | 85,557,869 | 27,806,024 | 37,319,257 |
| Commits/s | 47,531.95 | 15,447.75 | 20,731.91 |
| Committed p50 / p99 / p99.9, ms | 1.475 / 10.748 / 23.069 | 5.243 / 42.992 / 59.769 | 2.359 / 34.603 / 63.963 |
| Maximum committed latency, ms | 113.154 | 1,041.519 | 163.845 |
| Conflicts / attempts | 0.360% | 0.533% | 0.651% |
| Initial load, entries/s | 1,341,957 | 667,697 | 593,380 |
| Initial load, seconds | 744.85 | 1,497.03 | 1,684.52 |
| Post-load flush, seconds | 0.108 | 0.224 | 29.675 |
| Whole-service mean memory during measurement, GiB | 3.703 | 11.698 | 5.999 |
| Whole-service peak over entire lifecycle, GiB | 5.479 | 18.255 | 6.000 |
| Mean CPU cores during measurement | 23.25 | 19.72 | 11.65 |
| Approximate CPU microseconds / committed operation | 489 | 1,277 | 562 |

Axiom averaged 3.08 times MyRocks' and 2.29 times bounded PostgreSQL's commit
rate, with a lower observed whole-service peak. Its process RSS high-water mark
was 5.117 GiB; the SQL clients' RSS is not the SQL servers' footprint. These are
observed costs under the profiles above, not a common hard-cap experiment.
PostgreSQL recorded zero OOM events and kills. Its cgroup peak exceeded the
configured 6 GiB by approximately 260 KiB; the rounded figure is not a claim
that every instantaneous reading was at or below exactly 6 GiB.

Aggregate throughput hides differences between operations:

| Committed operation p99, ms | Axiom | MyRocks | PostgreSQL 6 GiB |
|---|---:|---:|---:|
| NewOrder | 10.224 | 16.253 | 22.020 |
| Payment | 8.389 | 4.850 | 14.942 |
| OrderStatus | 11.534 | 7.209 | 11.272 |
| Delivery | 17.302 | 12.583 | 21.496 |
| StockLevel | 25.166 | 69.206 | 71.303 |

MyRocks has lower Payment, OrderStatus and Delivery p99 than Axiom here;
PostgreSQL also has slightly lower OrderStatus p99. These measurements are
inside the fixed mixed workload, not isolated operation benchmarks.

Throughput also varies over time. Axiom's full 30-second windows range from
10,680 to 56,144 commits/s (median 53,449), versus MyRocks' 12,900–16,981
(median 15,569) and PostgreSQL's 18,976–22,545 (median 20,587). Axiom's two
slowest windows occur at measurement seconds 1,200–1,260. The largest source
sample gap is about 1.013 seconds, so those windows are not the result of a
long missing-sample interval. The aggregate win does not establish uniform
throughput, and this comparison does not attribute the slowdown to a cause.

### PostgreSQL memory reduction

The interrupted 9 GiB run and completed 6 GiB run have identical recorded SQL
settings apart from their filesystem/socket identities. Both use 1 GiB shared
buffers, 128 MiB maintenance workspace and the same native worker policies.
Over their first common 720 measured seconds, the rates are 21,438.46/s at
9 GiB and 21,099.02/s at 6 GiB: a 1.58% reduction. Load throughput fell 9.44%,
from 655,267 to 593,380 entries/s. One observation at each cap cannot establish
a repeatable penalty or that the difference is within noise. The 9 GiB arm
lacks final validation, completed latency statistics and restart verification.

The completed 6 GiB measurement averaged these memory categories:

| Category | GiB |
|---|---:|
| Ordinary filesystem cache, excluding shared memory | 4.080 |
| Shared memory, including the shared buffer pool | 1.066 |
| Private anonymous memory | 0.385 |
| Kernel memory | 0.464 |

About 68% of the observed total is ordinary filesystem cache. The kernel's
`file` counter includes shared memory, so subtracting `shmem` avoids counting
the shared pool twice. Counters are sampled independently and need not sum
exactly. These are resident bytes, not a minimum memory requirement or a
measurement of which index blocks must remain resident.

The earlier completed uncapped PostgreSQL control averaged 25,381.96/s and
peaked at 137.68 GiB for the service group, largely filesystem cache. The new
6 GiB result is 18.32% slower overall. That earlier control had 128 MiB shared
buffers and 64 MiB maintenance workspace, so this difference does not isolate
the effect of the cap. Its memory peak was neither backend RSS nor required RAM.

### I/O, storage and reopen costs

| Cost | Axiom | MyRocks | PostgreSQL 6 GiB |
|---|---:|---:|---:|
| Host device reads during measurement, GiB | 2,972.33 | 2,721.72 | 1,365.66 |
| Host device writes during measurement, GiB | 1,721.97 | 578.72 | 3,126.17 |
| Host read bytes / measured commit | 37,302 | 105,100 | 39,293 |
| Host write bytes / measured commit | 21,611 | 22,347 | 89,945 |
| Final allocated storage, GiB | 385.16 | 159.87 | 310.14 |
| New orders committed across warmup + measurement | 51,094,757 | 16,171,798 | 22,205,107 |
| Payments committed across warmup + measurement | 48,730,659 | 15,375,999 | 21,046,785 |

Device counters are host-wide NVMe2 for Axiom and NVMe1 for the SQL engines;
the run intervals were serialized. Bytes per commit are coarse normalization,
not intrinsic write amplification or NAND wear. Storage covers Axiom's owned
raw namespace and the SQL engines' entire private directories, including WAL
and system files. Faster engines created more rows, so final sizes are not an
equal-population space-amplification comparison. All 19,056 pre-existing raw
catalog nodes were verified unchanged.

Axiom's close took 0.625 seconds and reopen took 64.420 seconds. MyRocks'
actual server shutdown/start took 1.069/1.047 seconds; PostgreSQL's took
0.264/0.119 seconds. Client reconnect times are excluded from these server
figures, and post-restart validation runs separately. Axiom's much slower
reopen is a material operational disadvantage in this observation. Final
shutdown/close also succeeded; clean restart does not qualify crash recovery.

Axiom's 47,531.95/s repeat is 0.323% below its earlier 47,685.92/s result,
with unchanged engine settings. The earlier result's approximately 23.7%
overhead relative to the hand-maintained transactional workload still applies;
adding relational behavior has not been shown free. Neither two Axiom runs
nor one run per competitor profile supplies a confidence interval or proves
every engine has reached its maximum throughput.

The final analysis runs from archived events without reopening databases.
All six catalog/memory-admission unit tests pass; native admission checks and
the bounded PostgreSQL semantic/concurrency/restart fixture passed before
launch. This completes the requested comparison at these resource points.
Broader saturation, repeatability, crash qualification and production release
acceptance remain open.

## Establishing the engines' limits

The current three-arm campaign measures a fixed, validated resource point. It
does not establish a Pareto frontier or prove that each engine has reached its
maximum sustainable throughput. MyRocks, Axiom and the requested PostgreSQL
replacement were completed in that order; no additional engine was launched.

Further comparisons must give every engine a credible implementation and native
parallelism. Use observed CPU, I/O, latency, memory and engine counters to identify
the limiting resource; neither low throughput nor high device utilization alone
identifies a bottleneck. Check that the client and adapter can supply enough work,
and distinguish protocol/SQL execution costs from storage-engine costs. Preserve
failed and slower trials alongside selected configurations.

Any later saturation sweep needs an explicit profile and a concrete question:
increase offered concurrency until useful throughput stops improving or latency
and backlog cease to be sustainable, then repeat the relevant boundary points.
Memory-budget and workload-mix sweeps measure different axes and must be labeled
separately. Changes to the established callers, allocator, workers, memory/cache,
compaction or storage settings require approval before editing or execution.
Use equal semantic and durability requirements, not equal worker counts. Include
cleanup and restart, and account for deferred work rather than shifting it out
of the measured interval. Report variation across repeats rather than selecting
only the best score.

For a new local relational baseline, same-version MariaDB/InnoDB can isolate the
storage-engine choice within the existing SQL stack. Oracle MySQL/InnoDB is a
separate production baseline. LeanStore needs an exact implementation, durability
contract and new question beyond the retained bounded KV trial. Aurora belongs
in a separately labeled replicated-service comparison. These are recommendations,
not additional arms in the sealed current campaign.

Report whole-service memory, anonymous memory and charged filesystem cache;
process RSS alone misses relevant costs. Observed cache occupancy is not a
minimum-memory requirement. Device bytes establish host I/O cost, not NAND wear,
and CPU utilization is not a power measurement. A frontier claim requires
multiple reproducible resource points with the same guarantees and complete
cost accounting, including points where Axiom loses.

## References

- [MariaDB MyRocks variables](https://mariadb.com/docs/server/server-usage/storage-engines/myrocks/myrocks-system-variables)
- [MyRocks transaction isolation](https://mariadb.com/docs/server/server-usage/storage-engines/myrocks/myrocks-transactional-isolation)
- [MyRocks explicit consistent snapshots](https://mariadb.com/docs/server/server-usage/storage-engines/myrocks/myrocks-and-start-transaction-with-consistent-snapshot)
- [PostgreSQL resource settings](https://www.postgresql.org/docs/18/runtime-config-resource.html)
- [PostgreSQL developer I/O options](https://www.postgresql.org/docs/18/runtime-config-developer.html)
