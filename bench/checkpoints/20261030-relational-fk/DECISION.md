# Foreign-key correctness qualification

User direction: end the transaction performance campaign and move to the next production-readiness step. No additional optimization attempt was queued. Retain compact transaction storage and WAL/catalog overlap. Resume the previously authorized foreign-key/secondary-index qualification; positive-membership research stays deferred.

Observed gap: CheckChildren records an unconditional RequireEmptyRange after a parent deletion/unique-key change. If the same transaction restores that exact referenced key and then inserts a child, Commit rejects its own valid final child. Existing read-reuse fixtures cover basic FK checks but do not exercise this restore sequence or the full parent/child race matrix.

Change: allow an empty-range requirement to be waived only by a final staged Put of its exact referenced parent key in the same column family. The staged Put remains in ordinary commit key ownership and snapshot validation. If no such Put exists (including deletion, rollback or unresolved Merge), keep the existing exact child-range ownership and latest-view check. Conditional state is transaction-local and savepoint-scoped. No parent rewrites, new mutex, filter, item-count-scaled resident structure, configuration or format change. FK-free transactions allocate no predicate state.

Invariants: a committed child must have its referenced primary/unique key; snapshot absence alone cannot authorize a racing parent delete. Child checks retain point dependencies; parent removal retains exact child-range ownership through publication. A failed statement cannot commit private mutations without rollback to a savepoint. Restoring a key removes only the corresponding obsolete absence requirement. Referenced schema/index changes cannot evade catalog generation validation. Recovery restores rows, indexes and FK definitions atomically.

Checks: reproduce restore failure with the retained accepted native archives, then focused restored-key/savepoint/error tests; deterministic held native range validation proves conflicting inserts cannot publish and unrelated ranges can progress. Relational races cover both commit orders and simultaneous commits, optimistic/pessimistic modes, primary/unique targets, arbitrary/composite/nullable keys, self-reference, DDL and crash/reopen. Run existing relevant transaction/index/WAL regression gates and ASan/UBSan sequentially under the benchmark lock with the existing correctness-fixture profile. Cross-engine SQL semantics follow using existing PostgreSQL/SQLite fixtures. Full representative FK/index performance remains a separate feature acceptance gate, not another underfeeding optimization attempt.

All benchmark settings, TRLMap and shared harness remain unchanged. No commit/push or remote URL access. Completed overlap raw databases and evidence are retained.

## FK order-workload qualification, after accepted commit

Latest direction: continue FK work after committing accepted performance point 614087f.
The native restoration fix and 78-step SQL semantics fixture are already qualified.
Next acceptance gate is enforced FK throughput/RUM in the representative order workload.

The accepted workload has no declared FKs, and NewOrder inserts its lines before
their parent order. Add explicit `foreign_keys: true`, default false. Nine immediate
MATCH SIMPLE / RESTRICT constraints cover district/warehouse, customer/district,
stock/warehouse+item, order/customer, line/order+stock, new-order/order and
history/customer. Three additional explicit indexes support stock/item,
line/stock and history/customer. Native Axiom, PostgreSQL and InnoDB use the same
graph and index keys; MyRocks is rejected as an enforced-FK arm.

Keep 941,901,142 base rows and all established scale/resource/durability settings.
Initial entries rise from 999,561,142 to 1,768,361,142 because of the supporting
indexes. Report rows, index entries and full database bytes separately. This is
the total FK feature cost, not an isolated probe-cost or equal-physical-entry test.
Reuse the committed FK-free representative result; no new optimization/control run.

An FK-enabled loader must publish parents before another transaction reads them.
Use shared chunk claims bounded by each engine's existing byte envelope. A parent
table becomes ready only after every claimed chunk commits. Workers round-robin
across ready tables; independent descendants can proceed while unrelated tables
remain in flight. No per-row queue, disabled constraints, new memory budget, worker
change, or global wave barrier. Preserve the original FK-free loader. NewOrder
moves its existing parent insert before line inserts only in the FK arm.

Verify exact constraints/indexes on create and reopen. Bounded tests compare every
generated row, held-parent readiness and independent-table progress, cancellation,
complete native index contents, five business-operation outcomes, rollback and
reopen against SQL and the retained fixture oracle. Then run the unchanged full
representative profile and retain throughput, latency, CPU, memory, routing,
device I/O, storage and lifecycle evidence. Parent-delete throughput and arbitrary
key distributions are not covered by this order workload; their correctness is
covered by the prior FK suite. The broader index-heavy/online-build matrix remains open.
