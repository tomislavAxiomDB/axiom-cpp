# TTL

`Options::ttl_seconds["default"]` sets TTL when creating a database.
`ColumnFamilyOptions::ttl_seconds` sets it when creating another family; zero
disables TTL. Registry v4 persists the duration and reads older registries as
TTL-disabled. Reopen loads persisted durations when omitted from Options;
explicit mismatches and enabling TTL over an existing family's raw values fail.
No representative profile enables TTL.

TTL values and operands carry a 24-byte versioned envelope with first-write
time, expiration and merge-reset state. Callers and user callbacks receive only
their original payload bytes. Expiration uses UTC microseconds and is inclusive:
at the expiry timestamp, reads return NotFound. Clock defaults to the system;
an optional thread-safe Clock implementation must retain its epoch on reopen.
Timestamp arithmetic rejects overflow. As with wall-clock TTL generally, a
clock moving backwards can change visibility until compaction reclaims a value.

Get uses the current read time; a snapshot fixes both its sequence boundary and
read time. MultiGet and iterators use one captured view. Transactions retain
their start time, including private reads and iterator copies. Private writes
start their TTL at commit. A committed Merge resolves against a base still live
at that commit time; its transaction's earlier private read may have seen a base
that expired before commit. Batches use one preparation time for all records.

Merge composition keeps the suffix after the last expiration gap. A later
operand refreshes expiry, but cannot revive a base or operand segment which had
already expired when it was added. The constant-size summary composes
associatively, preserving user operand order without an operand list.

TTL wraps the normal compaction filter. Expired winning values are removed;
non-bottom removal emits the existing tombstone representation. A user filter's
value change preserves the original expiry. Snapshot protection follows the
normal filter publication gate, so old snapshots retain their values. Once pins
are released, manual or automatic compaction can reclaim expired records.

Gate114 passed TTL in both routing modes and ten related family, manual,
transaction, merge and filter tests (12/12,11.66s). It includes exact timestamp
boundaries, empty values, shadowing, both iterator directions, MultiGet,
associative expiry-gap composition, private merges/savepoints, callback values,
physical reclamation and reopen. Representative TTL performance and the later
WAL durability proof remain open.
