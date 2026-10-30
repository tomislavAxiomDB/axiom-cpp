# Foreign-key contract and qualification

The embedded relational API supports immediate `MATCH SIMPLE` / `RESTRICT`
foreign keys. Qualification completed on 2026-10-30 after fixing a transaction
that deleted and restored a referenced key before adding its child. This is
correctness evidence; representative FK throughput and the separate index-heavy
performance matrix remain open.

The accepted FK-free performance point is committed as `614087f`. The next
measurement uses an explicit `foreign_keys: true` order-workload variant; its
default remains FK-free. This variant adds nine immediate RESTRICT relationships
and three supporting indexes (`stocks_by_item`, `lines_by_stock`,
`histories_by_customer`). It retains 941,901,142 initial base rows and every
validated resource setting. Including indexes, initial entries become
1,768,361,142. Measurements include constraint checks and index maintenance
together; they do not isolate FK probe cost. NewOrder inserts its order before
its lines. Loaders claim bounded shared chunks only after their referenced
parents have committed; independent ready tables share the existing workers.

Order-workload qualification passed release and ASan/UBSan dependency tests,
complete base-row/index checks, 1,000 deterministic business operations per
engine, 2,000 concurrent attempts per fixture arm, rollback and reopen/server
restart. Axiom, PostgreSQL and InnoDB with FKs match the original business trace
`4ba13b2f1f7919df15ee31843a0107ea0829cebbd9ce8e47a2956e1d68677d6e`.
FK-free Axiom/PostgreSQL/MyRocks/InnoDB regression fixtures also pass. Startup
and reopen validate the actual constraint/index catalog; deliberately mismatched
FK labels are rejected. MyRocks is excluded from the enforced-FK arm.
These small fixtures establish semantics, not representative throughput.

Evidence: `/mnt/nvme1/axiom-relational-fk-orders.20261030`, with an archive alias.
The next gate is full representative FK performance. Parent-delete throughput
and the separate index-heavy/online-build matrix remain unmeasured.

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
that accepted progress point. No commit or push has been performed.
