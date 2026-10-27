# Column families: implementation contract

The public `axiom::DB` facade owns one internal Database. It encodes every key,
including the default family's keys, as an MSB-first varint family id followed
by the user bytes. The existing internal Database/frozen adapter key format
stays unchanged. A persistent key-space marker prevents either interface from
silently opening the other's files. Existing plain-key databases require an
explicit import into the public format; there is no in-place reinterpretation.

Family ids never repeat. Each prefix is self-delimiting, and its entire key
interval ends at the bytewise successor of the prefix, rather than the numeric
next id (MSB-first varints are not globally ordered by numeric value). Empty
and binary user keys are supported. Iterator bounds stay inside one family;
the facade removes only that family's prefix from returned keys.

`CFREGISTRY` stores checksummed names, ids, drop state, and the next id. The
default family is id zero and cannot be dropped. Atomic file replacement uses
the storage shim, file fsync, rename, and directory fsync. A dropped name may be
created again with a new id. Handles belong to one opened DB instance; foreign
and dropped handles are rejected. Registry state is per family, not per key.

A cross-family batch validates every id before encoding or publication, then
uses the engine's existing single atomic batch. The facade's family lock
prevents a concurrent Drop from passing a write's validation and racing its
publication. Family creation/drop is serialized; independent ordinary writes
share the family lock and retain independent acknowledgements.

Drop first persists an intent that makes the id unavailable, then installs a
range tombstone for the prefix and flushes it before marking the intent done.
With WAL enabled, the tombstone also receives a synchronous WAL acknowledgement
before the drop is marked done. A failed barrier leaves the durable intent for
recovery and returns an error. WAL-off drops retain the flush-based boundary.
Open completes any interrupted intent before returning a usable DB. The
existing compaction coverage and snapshot-retention rules govern reclamation.
An already-created iterator retains its snapshot after Drop; creating new
operations with the dropped handle fails. Replaying an interrupted drop uses
the original family id; creating the same name later never reuses that id.

Acceptance: isolation of identical/empty/binary keys, copied and foreign
handles, cross-family atomic batch visibility, bounded forward/reverse scans,
MultiGet, drop/recreate with an older snapshot, clean reopen, unknown ids,
corrupt registry, and recovery of a durable drop intent. The same feature suite
is registered in WAL-off and WAL-on modes, on both routing paths. Additional
directory/pool tests cover abrupt exit after the intent, after an acknowledged
drop, and after an injected tombstone-sync failure. Performance remains a
separate M5/M8 obligation; functional tests do not establish it.
