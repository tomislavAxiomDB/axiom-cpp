# M4 physical reader ownership

The current Get/Scan pins metadata but also increments a reference indexed by
the recycled 16-bit routing ID. Whole-input retirement and progressive prefix
retirement both wait for these references before unlinking SSTs. Long-lived
readers cannot use that protocol without holding up compaction.

Keep routing IDs and TRLMap representation unchanged. Give new physical runs a
separate monotonic 64-bit file number, persist it with run metadata and include
it in SST names. Legacy metadata retains its existing names. Metadata versions
sharing one physical run share its file identity; a newly compacted replacement
always gets a new one, even if it reuses the routing ID.

The first implementation component is a checksummed file-number allocator over
the existing Directory/pool storage boundary. It durably advances an exclusive
high-water mark before issuing IDs from a block of 1,024 numbers. This reserves
only names, no storage/memory capacity. Reopen skips any unused names. Allocation
failure issues no ID and poisons that allocator until reopen, so a failed final
directory sync cannot make an uncertain reservation reusable. Missing/corrupt
state in the presence of modern run identities rejects open. Allocation remains
per database/run, never per key or route.

Next integrate names into serial/parallel flush, compaction, metadata fragments,
recovery, witnesses and cached reads. Then transfer obsolete SSTs to an owner
retained by immutable reader views. Namespace/recovery invalidation precedes
routing-ID reuse; physical payload deletion follows the last view. Prefix
retirement must name exact SSTs, and an old release must not evict a new
incarnation's cache entries. Pinned obsolete bytes need an observable property.

Required checks: Directory and private pool round trips, legacy names, counter
corruption/failure/reopen, recycled routing IDs with old readers, progressive
prefix retirement, and a deliberately held reader while independent flush and
compaction finish. Full M4 also needs consistent snapshot boundaries, retained
versions and iterators; allocating file numbers alone does not provide these.

Build/tests-50 passed the counter component, including concurrent allocation,
abrupt exit, corruption, exhaustion, both sync failures and pool remount.
Metadata v6 now carries the physical number and an optional range reference;
legacy v4/v5 output is preserved when the number is zero. New SST names are
`bucket-N-f<16-hex-digit-number>-<sst-id>.sst`. Matching TRL names change only
the extension. The startup parser recognizes these names, including orphan
outputs, for counter validation. Metadata fragments reject inconsistent IDs,
and trimmed source views retain their original ID. Build/tests-52 passed
all four metadata/fragment/allocator gates after correcting the loader's SST
existence check. Database/flush/compaction wiring is awaiting integration gates.

Modern run markers include the physical number after the sequence range:
`bucket-ID-min-max.f<16hex>.marker`. The v2 replacement binding records physical
numbers for the output and every input; v1 remains readable and is still written
for all-legacy low-level callers. Recompaction can reuse a routing ID with an
identical sequence envelope, so the old ID/sequence tuple cannot authorize
retirement. Marker identity remains available after source metadata has been
invalidated by interrupted cleanup. Replay requires marker/metadata identity
agreement and replays only the live run's physical SST/witness names. Startup
also validates counter state against modern marker-only range runs.


## Physical ownership implementation

`PhysicalRunFiles` belongs to one physical run. Each immutable metadata image
has a ref-counted SST interval view. Its readers already share that metadata,
so point reads gain no per-key index or separate heap allocation. Publication
replaces a trimmed source's full-run view with the new suffix interval; the old
view remains alive only for its actual holders. Conservative interval bounds
cover sparse partition SST numbering safely.

Compaction first persists source invalidation or the new source suffix and
publishes the visibility change. Only then does it retire exact SST/TRL names.
Retirement queues numeric file IDs and their byte sizes when old views still
cover them; the final covering view's release drops that exact cached file and
unlinks it. A current published source never covers already-retired files, so
replacing current metadata under its lock cannot trigger its payload deletion.
Numeric routing slots can be reused while those old physical files remain.
Per-run/per-view ownership and obsolete-file vectors use the physical-files
heap ledger; `GetObsoleteFileStats` reports SST count, SST+witness bytes, reclaimed
SSTs and reclamation errors. No storage capacity is reserved by a pin.

The existing process-local cache incarnation remains a unique handle for each
physical run, including legacy names. All metadata images of that run share it;
retirement no longer evicts by the reused routing ID. A late reader can acquire
an old descriptor after the initial cache drop, and the eventual exact-file
callback removes that entry too. Cache callbacks hold weak cache owners and
retain the storage mount, without borrowing Database. Sequence authority also
travels with metadata: legacy Get and scan recency must not consult a slot's
marker after its physical reader lease has been acquired.

The post-CompactRuns duplicate ID-only metadata retirement was removed. Input
visibility already retired inside the short resolver boundary, before input
IDs were freed; the later cleanup could otherwise erase a fresh flush that had
reused a freed ID. Whole-run and physical-prefix read waits are removed. Fused
memtable readers still have the old memory-retirement protocol; Version and
snapshot integration must finish that remaining lifetime obligation.

Component build/tests-57 passed held-view prefix/whole-run deletion, routing ID
reuse, cross-thread release, byte accounting, heap reclamation and both storage
backends. Build/gate-58 passed all 17 integration gates. Its new lifetime test
passed on both backends: a pinned old metadata image remains byte-identical
through 24 flush generations and routing-slot reuse while compaction/shutdown
finish, then its last release removes the obsolete files. The nine scheduler and
recovery gates in tests-59 also passed. Tests-60 additionally verify partial and
immediate unlink exceptions retain exactly the unreclaimed files and charges
for retry. These are component results, not complete M4 qualification or
measured performance results.
