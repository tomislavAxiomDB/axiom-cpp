# Foreign-key contract and qualification

The embedded relational API supports immediate `MATCH SIMPLE` / `RESTRICT`
foreign keys. Qualification completed on 2026-10-30 after fixing a transaction
that deleted and restored a referenced key before adding its child. This is
correctness evidence. The representative FK order workload has now completed
on Axiom, PostgreSQL and InnoDB. MyRocks and the four-index Axiom arm without
FK enforcement also passed. Disk-backed SQLite and the separate index-heavy
matrix remain open.

`Schema::foreign_keys` names child columns, a parent table and the corresponding
parent columns. An empty parent-column list selects the primary key. A zero
parent-table identifier at table creation selects the table itself. Types and
arity must match. The parent target must be a primary key or a ready unique
index; child columns must prefix its primary key or a ready secondary index.
The caller supplies that index explicitly. Definitions persist in the catalog.

A NULL in any child component skips that reference check. Non-NULL references
use the ordinary exact key lookup and transaction conflict protocol. Binary and
composite keys are supported; no probabilistic positive acceptance is involved.
Deleting a referenced parent or changing its referenced unique tuple fails while
children remain. Removing children first in the same transaction is allowed.
The current API does not implement cascading actions, deferred constraints or
adding a foreign key to an existing table.

An ordinary parent lookup registers a native point dependency. An already-read
parent from the same transaction can reuse its observation while retaining the
same dependency. Parent removal scans the indexed child prefix, then records an
exact empty-range requirement. Commit checks the latest committed view plus
private writes while holding that range through publication. This prevents
snapshot write skew between a child insertion and a parent deletion.

The new `RequireEmptyRangeUnlessPut` variant waives an obsolete requirement only
when the final private writes contain a Put of the exact referenced parent key
in the same column family. A restored unique tuple can belong to a different
base-row owner, since the foreign key references that tuple. The Put retains
normal key ownership and snapshot conflict validation. A committed parent, a
different key, a final deletion or an unresolved Merge cannot waive the check.
Savepoint rollback restores both the write set and predicate scope. No extra
database-wide structure, lock, memory budget or on-disk format was added.

Failed relational mutations leave the transaction uncommittable until rollback
or rollback to a prior savepoint. Index and row mutations remain in the same
atomic WAL-backed batch. Catalog generation checks reject transactions that
could otherwise bypass newly installed references. Removing a table or index
needed by another table's constraint is rejected.

The retained accepted performance build reproduced the restore bug with
`Busy: required range contains a pending key`. The corrected build passed:

- Two focused tests, then all 29 selected release checks, including WAL-off and
  streaming variants and existing transaction/index/WAL regressions.
- Six ASan/UBSan checks covering the new tests and existing relational,
  transaction, lock-manager and private-write storage tests.
- Native parent/child races in both commit orders and with simultaneous commits;
  pessimistic ownership; primary and unique targets; composite, NULL, arbitrary
  binary and self-referencing keys; schema changes; a 256-step independent
  row/index model through flush and reopen; and four process-crash states.
- A held native validation/publication test: conflicting child inserts cannot
  publish while the range is required, unrelated commits progress, and exact
  parent ownership remains when a final Put waives the range.
- 78 matched semantic steps against PostgreSQL 18.6 and SQLite 3.46.1, using real
  FK constraints, binary/composite keys, savepoints, secondary indexes and clean
  reopen. SQL concurrency and crash guarantees are not inferred from that serial
  fixture; the native race and crash tests are separate evidence.

All runs used the established small correctness profiles, sequentially under
the benchmark lock with `MALLOC_ARENA_MAX=16`. They changed no representative
benchmark configuration. The accepted transaction performance result does not
enable FK constraints and must not be presented as FK throughput.

Reproduction sources are `tests/test_relational_foreign_keys.cpp`,
`tests/test_transaction_empty_range.cpp`, and
`bench/relational/compare_foreign_keys.py`. The complete source manifests,
commands, logs, expected old failure and SQL trace are in
`/mnt/ebs-archive/axiom-relational-fk-qualification.20261030`.
The exact accepted performance snapshot remains separately preserved at
`/mnt/ebs-archive/axiom-relational-wal-catalog-overlap.20261030/source`.
The FK restoration fix and these new tests are subsequent work, not part of
that accepted progress point. The accepted progress point is committed as
`614087f561b64c9c06ef3c9f361f1af10fbad70d`; the subsequent FK work remains
uncommitted, and no push was performed.

## Representative FK order workload: completed arms

The workload loads 941,901,142 base rows and 826,460,000 secondary-index entries.
Nine immediate foreign keys and four secondary indexes are enabled. All existing
engine resource settings, 16 loaders, 96 mixed callers, 600-second warmup and
1,800-second measurement are preserved. This is the combined constraint/index
feature cost, not an isolated cold FK lookup benchmark or compliant TPC-C.

| Metric | Axiom | PostgreSQL 18.6 |
|---|---:|---:|
| Load seconds | 1,855.017 | 4,630.518 |
| Base rows loaded/s | 507,759 | 203,412 |
| Measured commits | 84,976,499 | 25,384,139 |
| Measured commits/s | 47,208.67 | 14,101.46 |
| Committed p99 latency, ms | 8.913 | 36.700 |
| Whole-service CPU, cores | 23.804 | 13.738 |
| CPU microseconds/commit | 504.228 | 974.223 |
| Mean whole-service memory, GiB | 5.368 | 5.999 |
| Lifecycle peak whole-service memory, GiB | 6.898 | 6.000 |
| Host device read bytes/commit | 35,725 | 49,339 |
| Host device write bytes/commit | 21,550 | 129,295 |
| Final allocated database bytes | 427,592,515,584 | 368,988,176,384 |

Axiom's throughput is 3.348 times PostgreSQL's and its load completes 2.496 times
faster in these observations. PostgreSQL retains the previously requested 6 GiB
whole-service cap, swap disabled and 1 GiB shared buffers; Axiom's established
allowance is uncapped. Mean residency is not minimum required memory. Device I/O
is host-wide. The fixed-duration runs complete different numbers of writes and
finish at different maintenance states, so final storage is not a same-state
compression ratio. These are single runs, without a confidence interval.

Both arms passed initial, updated and reopened validation. PostgreSQL also passed
validation after an actual server restart: shutdown 0.4155 seconds, restart
0.1217 seconds, final shutdown 0.1141 seconds. Axiom reopen took 145.449 seconds.
The PostgreSQL client reconnect timing is not equivalent to native engine reopen.

Evidence is retained under
`/mnt/nvme1/axiom-relational-fk-orders.20261030`: complete packets,
`comparison-analysis.json` (Axiom against its accepted FK-free baseline), and
`comparison-axiom-postgresql.json` (completed engine comparison). Axiom's FK
variant measured 13.61% fewer commits/s and a 3.612 times longer load than its
accepted FK-free baseline, with the additional indexes and changed load order.

PostgreSQL completed PASS at 2026-10-30T14:02:44Z under
`axiom-ycsb-eval-relational-fk-postgresql-r1-20261030.service`, invocation
`0422d963141646a78e06fc2e91bf0c36`. After analysis, exact identity, inactive-server,
file-manifest and evidence-preservation checks, only its owned disposable data
directory was retired. The receipt is `retire-completed-fk-postgresql.json`.

InnoDB's unchanged FK profile launched at 2026-10-30T14:04:02Z, unit
`axiom-ycsb-eval-relational-fk-innodb-r1-20261030.service`, invocation
`f2b80115bb6c443eade14fe04ac7bc6f`. MyRocks must be labeled as matching indexes
without native FK enforcement. SQLite will use an actual disk database with
WAL/FULL and native foreign keys; neither of those new adapters is yet qualified.

InnoDB completed PASS at 2026-10-30T15:40:41Z, including initial, updated,
reopened and actual server-restart validation. It loaded the same rows/indexes
in 3,279.602 seconds and committed 12,192,982 transactions in 1,800.010 seconds:
6,773.84 commits/s, p99 53.477 ms. Mean service memory was 1.551 GiB and
lifecycle peak 2.039 GiB; CPU 2,182.953 microseconds/commit. Host NVMe read/write
bytes per commit were 136,846/120,611. Final allocated data-directory size was
254,291,910,656 bytes. Axiom delivered 6.969 times its throughput and loaded
1.768 times faster; InnoDB used less memory. Completed three-engine evidence is
`comparison-axiom-postgresql-innodb.json`. MyRocks index-only mode is now being
implemented and qualified; SQLite follows that full run.

MyRocks expanded-index qualification passed all retained operation/table,
concurrency, restart, rollback and schema-mode checks. The representative arm
started at 2026-10-30T15:47:52Z under `axiom-ycsb-eval-relational-fk-myrocks-r1-20261030.service`,
invocation `8f1333c5e9204c69aa0c9312728eb0e8`. It preserves the original resource
profile and workload scale, with four secondary indexes and no native FK
enforcement. Its immutable extension is `extensions/myrocks-indexes`; the
original three-arm binaries and sources remain unchanged.

MyRocks completed PASS at 2026-10-30T16:56:26Z: 24,370,459 measured commits
in 1,800.006761 seconds, **13,539.09 commits/s**, p99 **41.943 ms**. Load was
1,610.026 seconds /585,022 base rows/s. Mean whole-service memory was
12.662 GiB, lifecycle peak 18.918 GiB, CPU 1,790.538 microseconds/commit.
Host read/write bytes per commit were 108,681/23,549; final allocated database
size was 195,137,482,752 bytes. All validation and actual restart checks passed.
Axiom with FKs achieved 3.487 times MyRocks throughput; MyRocks loaded 15.22%
more rows/s without native FK enforcement. Complete evidence is
`comparison-axiom-postgresql-innodb-myrocks.json`.

The user additionally requested Axiom with the same four indexes and no FK
enforcement. That arm is being qualified next, retaining the FK run load and
transaction order to isolate enforcement. SQLite remains afterwards.

The four-index Axiom run without FK enforcement launched at 2026-10-30T17:03:16Z
under `axiom-ycsb-eval-relational-index-only-r1-20261030.service`, invocation
`7687edf5819b41c7af881cf68329938d`. It retains the FK-run load and statement
ordering and all original resource settings. Its new catalog has four secondary
indexes and zero FK constraints. Relevant release/sanitizer, parity, concurrency,
reopen and mode-rejection gates passed. The previous completed FK scratch
namespace alone was retired; 39,054 unrelated nodes were verified unchanged.

Axiom four-index/no-FK load completed in **949.487 seconds**, **992,010 base
rows/s**, with all 1,768,361,142 initial logical entries. Flush took 0.128 seconds;
initial validation passed. Its load throughput was 1.696 times MyRocks and
1.954 times FK-enabled Axiom, with the same Axiom load scheduling and resource
profile. Warmup and measured transactions are still pending completion.

## Four-index Axiom without FK enforcement: completed

All four secondary indexes, the FK-ready load queue, parent-first transaction
statement order, original resource profile and full workload scale were retained;
only the nine FK definitions were absent. Initial/updated/reopened validation
passed. Load completed in 949.487s (992,010 base rows/s), and measurement completed
72,354,460 transactions in 1800.013s: **40,196.643 commits/s**, p99 **9.961ms**.
Mean whole-service memory was 5.191GiB, lifecycle peak6.996GiB, process RSS HWM
6,650,104KiB. Reopen took110.965s; final namespace allocation326.513GiB.

Compared with enforced-FK Axiom, loading was1.954x faster but transaction throughput
was14.853% lower. CPU cost rose504.228->632.062us/commit. Device bytes per commit
were nearly unchanged (reads+0.69%,writes+0.47%). Logged merge/route/publication
activity covered796.18s versus779.68s; extra merge occupancy does not explain it.
Recorded resource intervals clear of logged merges by at least1s averaged60.17k
versus48.97k commits/s and432.8 versus547.7CPUus/commit. Intervals wholly inside
logged merges averaged25.13k versus25.23k commits/s. These groups interpolate the
1s transaction counters and do not hold tree state/workload age constant.

The exact CPU cause is unresolved. Load-end tree geometry differed (6 versus19
runs), and scan memtable index builds per commit increased13.2% across warmup plus
measurement. Neither proves causation; no hardware-counter/call-stack profile was
recorded to separate extra work, cache/frequency or scheduling effects. Retain the
result as a regression requiring attribution, not evidence that FK checks improve
performance. The requested SQLite arm remains next; no extra optimization/rerun
campaign has been inserted.

Evidence: `/mnt/nvme1/axiom-relational-fk-orders.20261030/comparison-axiom-index-only.json`
and the adjacent reproducible `analyze-axiom-index-only.py`. Final disk sizes reflect
different committed write counts and compaction states.


## Regression investigation: unchanged repeat recovered

The complete fresh repeat used the exact original no-FK executable and all
validated settings: four secondary indexes, 941,901,142 base rows,
826,460,000 index entries, 16 loaders, 96 mixed callers, 600-second warmup and
1,800-second measurement. It finished PASS at 2026-10-30T19:33:38Z, including
updated-state and reopened-state validation. No native code change was made.

| Metric | FK enabled | No FK, original | No FK, unchanged repeat |
|---|---:|---:|---:|
| Load seconds | 1,855.017 | 949.487 | 699.928 |
| Measured commits/s | 47,208.667 | 40,196.643 | 48,188.611 |
| CPU microseconds/commit | 504.209 | 632.026 | 489.321 |
| p99 milliseconds | 8.913 | 9.961 | 8.913 |
| Mean whole-service GiB | 5.368 | 5.191 | 5.400 |
| Peak whole-service GiB | 6.898 | 6.996 | 6.975 |
| Process RSS HWM KiB | 6,535,264 | 6,650,104 | 6,591,856 |
| Device read bytes/commit | 35,725 | 35,973 | 35,486 |
| Device write bytes/commit | 21,550 | 21,652 | 21,419 |
| Reopen seconds | 145.449 | 110.965 | 122.173 |

The repeat completed 86,739,706 measured commits in 1,800.004260558 seconds:
19.88% more throughput than the original no-FK run and 2.08% more than the
FK-enabled run. CPU cost fell 22.58% relative to the original no-FK run.
Load throughput rose 35.65%. The original result is retained; this repeat
must not silently replace it or be presented as a confidence interval.

Recovery also appears outside recorded compaction. All one-second resource
intervals clear of logged merge/route/publication activity by at least one
second averaged 61,326.59 commits/s and 420.90 CPU microseconds/commit in the
repeat, versus 48,971.83 and 547.75 originally, and 60,168.14 and 432.80 with
FKs. These groups do not fix tree age/state or exclude unlogged work.
Logged merge-producer occupancy was 681.93 seconds in the repeat versus
670.61 originally; including routing/publication, 800.48 versus 779.68.
Less maintenance occupancy therefore does not explain the recovery.

Native point-read service returned from 225.38 to 215.23 microseconds, and
scan/MultiGet wave service from 279.18 to 246.56, close to FK-enabled values
215.79/247.67. These timers include completion and scheduling, and cannot
identify SSD media latency. Scan memtable builds per commit returned from
3.14155 to 2.79169 (FK: 2.77526). Native counters span warmup plus measurement;
CPU and device-byte metrics above span measurement. Load-end run counts were
6/19/13 respectively, so exact initial topology was not held constant.

The evidence supports a transient machine or process-state slowdown and does
not reproduce a deterministic penalty from removing FK enforcement. It does
**not** isolate the historical mechanism or prove a degraded SSD. Historical
whole-host CPU showed about 0.4 non-Axiom busy cores in both runs and zero VM
steal. No critical NVMe warning or media error was recorded. Original frequency,
instruction and call-stack attribution are missing; kernel device-time counters
have discontinuities and cannot supply valid latency. Repetition cannot recover
those missing historical observations. No speculative engine fix or further
blind control is selected; a recurrence should be captured while it is slow.

The earlier retained-database 120-second diagnostic also recovered to 49,710.57
commits/s, but its advanced database state and profiling make it diagnostic only.
Its usable 20-second capture had 28,184 samples and zero lost samples; incomplete
user caller stacks and unusable zero cache PMU counters limit attribution.

Final R2 allocation was 398,225,047,552 bytes (370.876 GiB); final routing after
measurement was 3,126,107,328 bytes / 8.01349 bits per physical entry, excluding
fences. Close/reopen/final close took 1.317/122.173/1.259 seconds. Different
committed-write counts and final maintenance states prevent a compression-ratio
claim from the final database sizes. The R2 database and accepted baseline are
retained; raw permissions are restored and the service is inactive.

Reproducible analysis: `analyze-axiom-index-only-repeat.py`, output
`comparison-axiom-index-only-repeat.json`, and `regression-repeat-assessment.json`
in `/mnt/nvme1/axiom-relational-fk-orders.20261030`. The original and repeated
trials and diagnostic evidence are preserved together in the separate EBS
archive `/home/ubuntu/axiom-regression-evidence-20261030.tar.gz`.
SQLite's representative run has not started; the user's regression-first
priority remains recorded while the precise historical cause is unresolved.

## Disk-backed SQLite with native FKs: completed

SQLite 3.54.1 (private upstream build), on-disk file on NVMe1, WAL with
`synchronous=FULL`, native `foreign_keys=ON`, the same nine FKs and four secondary
indexes, native page cache (`cache_size=-2000`), no memory cap. The first attempt
was stopped because passive checkpoints never reset the WAL (176 GiB WAL at 13%
loaded). The author approved the RESTART checkpoint hook at SQLite's own 1,000-page
threshold; that is the only change from the native profile. The repaired run
(`axiom-ycsb-eval-relational-fk-sqlite-r2-20261030.service`, invocation
`5127081c51a849b497f62eaa8305360f`) finished PASS at 2026-10-30T21:54Z, including
initial/updated validation and a new-process reopen (1.0 s). The WAL stayed at
about 2.3 GiB.

| Metric | Axiom | PostgreSQL | InnoDB | MyRocks (no FKs) | SQLite |
|---|---:|---:|---:|---:|---:|
| Load seconds | 1,855.0 | 4,630.5 | 3,279.6 | 1,610.0 | 3,815.2 |
| Base rows loaded/s | 507,759 | 203,412 | 287,200 | 585,022 | 246,882 |
| Measured commits/s | **47,208.7** | 14,101.5 | 6,773.8 | 13,539.1 | 4,767.2 |
| Committed p50 / p99 / p99.9, ms | 1.51 / 8.91 / 18.9 | 3.87 / 36.7 / 69.2 | 11.8 / 53.5 / 102.8 | 6.29 / 41.9 / 62.9 | 0.14 / 5.37 / 3,557 |
| Failed attempts (conflict/busy) | 328,382 | 183,755 | 57,388 | 133,978 | 11,013 |
| Service CPU, cores | 23.80 | 13.74 | 14.79 | 24.24 | 0.57 |
| CPU us/commit | 504 | 974 | 2,183 | 1,791 | 120 |
| Mean / peak service memory, GiB | 5.37 / 6.90 | 6.00 / 6.00 (cap) | 1.55 / 2.04 | 12.66 / 18.92 | 128.6 / 130.7 |
| Device read / write bytes per commit | 35,725 / 21,550 | 49,339 / 129,295 | 136,846 / 120,611 | 108,681 / 23,549 | 4 / 74,327 |

Axiom's measured throughput is 9.90x SQLite's; its load is 2.06x faster. SQLite's
mean service memory is almost entirely filesystem cache (128.1 GiB of 128.6): the
whole 140.6 GB database stayed cached, so it read essentially nothing from the
device. Its limit is the single WAL write lock: during measurement 94 of 96 client
threads were asleep in the busy handler, exactly one thread held the lock in 92%
of 447 samples over 3 s, and all clients were asleep in only 1.6% of samples.
Each write transaction held the lock for about 210 us (about 120 us of CPU plus
the FULL WAL fsync and periodic RESTART checkpoints). The busy handler's backoff
produces the 3.6 s p99.9 and 5.4 s maximum, and 11,013 attempts exceeded the
5 s busy timeout. The RESTART hook's cost cannot be separated: the passive
checkpoint attempt never reached measurement.

The prepared 6 GiB-capped SQLite arm was cancelled by the author after this
result (single-writer engine; a cap can only add device reads). It was never
launched; `representative-sqlite-6g-r1/cancelled.json` records the decision.

Evidence: `comparison-axiom-postgresql-innodb-myrocks-sqlite.json` (from
`compare-engines-v2.py`, which takes explicit packets), packet
`representative-sqlite-r2`, EBS copy `/home/ubuntu/axiom-sqlite-r2-packet-20261030.tar.gz`.
The SQLite database (140.6 GB) is retained on NVMe1 for now. One run per engine;
no confidence interval.
