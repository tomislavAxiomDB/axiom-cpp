# Deferred merge semantics

`DB::Merge`, ordered `WriteBatch::Merge`, and `Transaction::Merge` store typed
operands. Writes do not read the database to replace an operand with a full
value. They currently require WAL-off mode, consistently with the deferred
batch/WAL milestone; synchronous acknowledgement remains unsupported.

`Options::merge_operators` registers operators by column-family name, including
`default`. New families take a `ColumnFamilyOptions::merge_operator`. Registry
format `AXCFREG4` stores each family's stable operator/filter names and TTL,
and reads registry v1/v2/v3. Reopen requires matching names. A family without a binding may
be bound once; existing bindings cannot silently change interpretation.

`PartialMerge(key, older, newer)` produces an equivalent operand, preserving that
order. Composition must be associative, but need not commute. `FullMerge` applies
the composed operand to an optional existing value. A null base means absence or
deletion; an empty base/operand/value is valid and distinct from absence.
Callbacks receive the user key without its family prefix. They must be
deterministic, thread safe, and must not re-enter the database. Changing an
operator's interpretation requires a different stable `Name`.

Memtables retain the current base before the first operand overwrites it, using
the existing record arena and funded history-sort allowance. Flush and
compaction retain every selected chain through its base or deletion, including
chains selected by live snapshots. Typed run metadata records operand presence
in record_flags bit2; older readers reject that unsupported flag.

Reads resolve newest-to-oldest operands under one captured set of source
leases, stopping at a Put, point deletion, covering range deletion, or absence.
Get first uses the ordinary head lookup and invokes the captured point cursor
only for a Merge head. MultiGet and iterators resolve the same snapshot view.
Reverse cursors use an independent forward point workspace for merge values,
preserving the outer cursor's borrowed pages. Operator failures propagate through
read/iterator Status; an unresolved operand is never returned as a user value.

Compaction conservatively resolves chains only below its existing bound for
outside records, unfinished writers, and live snapshots. Other chains remain
deferred. This prevents an outside version from being skipped by a newly formed
Put. Partial/full callbacks may be refused or throw; compaction retains an
equivalent operand chain and base rather than failing publication. It also
supports growing callback output using disjoint full-width SST identifier ranges
for hook-enabled partitions. These are identifiers only; published metadata is
dense by actual file ordinal and has no allocation for identifier gaps. Growth
verification is tracked in `ACTIVE.md`. Broader partial resolution above the
safe boundary is not implemented.

Transactions compose private operands in order and read them against their
transaction snapshot. A private Put/Delete provides a known base and may be
resolved immediately within the private write set. Savepoints preserve pending
record types. Iterators own the private values present at creation. Conflict
validation reads sequence identity without invoking user operators, so a failing
operator cannot prevent a transaction from deleting its record.

Focused evidence is recorded in `ACTIVE.md`. Representative merge performance,
RocksDB comparison, WAL replay, and crash durability are not qualified yet.
Existing benchmark configuration and the retained raw 1B database are unchanged.
