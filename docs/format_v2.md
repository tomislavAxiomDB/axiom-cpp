# Typed records for the semantics implementation

Status: implementation specification, 2026-10-05. The author authorized continued
M3-M8 implementation after reviewing the semantics-first plan and explicitly
required bottom-level tombstone reclamation.

The first slice carries Put/Delete types and per-record sequences from the
32-byte memtable slot through flush, compaction and every read decoder. The
existing user-key hash remains the routing key. There is no per-key side map.

Memtable slots pack type in the high eight bits of the existing sequence field,
leaving 56 sequence bits. Put is type zero so its stored sequence is unchanged.
All comparisons mask off type bits. A late-arriving older write must not replace
a newer record for the same key.

Run format 1 is unchanged. Format 2 encodes `[varint64(key_length + 1)][key]`
`[varint64((sequence - run_base_sequence) << 3 | disk_type)]`
`[varint32(value_length)][value]`, with disk types Put=1, Delete=2,
SingleDelete=3 and Merge=4. Empty keys become representable without changing
the zero padding sentinel. Only Put and Delete are initially exposed.

Run metadata v4 appends the record format (u32), minimum and maximum sequence
(u64 each), and record flags (u32) before its checksum. Bit 0 records point
deletions; bit 1 records retained versions of the same key. Unknown bits, or
history on a legacy record codec, reject open. Old readers reject bit 1 rather
than interpreting history as a unique-key run. Ordinary-run bytes are unchanged.
All fragments
of one run use the same format and sequence bounds; their deletion flags are
combined. Readers still accept metadata versions 1-3. Legacy input records
inherit their run's sequence frontier;
typed records retain their own sequence. Compaction can copy encoded records
only when input and output formats and bases agree. The checksummed page layer
is specified below; broader M2 upgrade qualification remains separate.

Run metadata v5 adds the range-tombstone sidecar reference; v6 adds the immutable
physical file number. Version 7 appends a u64 point-only sequence upper bound
after that file number, covered by the same checksum. The complete sequence
envelope still includes range markers and remains authoritative for conflict
validation. Scans may skip a covered interval only when its visible marker is
strictly newer than the point bound. Including the marker itself in that bound
would defeat the skip after compaction. The bound is zero for range-only output;
point emissions set it, fragment assembly takes the maximum, and prefix trimming
may keep a conservative overestimate. Ingestion rebases it with the point records.
Versions 1–6 have an unknown point bound and scans use the complete envelope.
Legacy physical names retain their v4/v5 encoding. Older readers reject v7;
full backward/forward upgrade qualification remains M2 work.

Typed page headers use bit 15 to mark a first fresh record that continues the
previous valid page's key group. Bits 0-11 still encode its byte offset; zero
means continuation payload only. Bits 12-14 and offset 1 are invalid. Equal-key
fences carry the complete key, including an empty key. A point/scan seek walks
the existing valid-page bitmap backward only when this marker and the queried
key require it. Compaction rewinds before selecting a partition's SST subset.
Each group has one routing witness regardless of retained version count.

Typed runs commit their authoritative metadata image before publishing the
legacy `.vpmeta` bitmap. The allocator recognizes either file at recovery, but
only the authoritative image identifies the typed codec and its sequence base.
A bitmap published first could make a crash-interrupted typed flush look like
a committed legacy run. Serial flush and the shared parallel-flush/compaction
writer use this ordering. Deterministic process-crash tests stop before and
after the format-image rename, during bitmap writes, and around bitmap rename;
legacy-format recovery remains tested separately.

Delete uses a zero value-length varint and has no value bytes. The type tag
distinguishes it from a Put of an empty value. The legacy WAL codec uses the same
high-eight-bit type packing as the memtable. Database WALs now use checksummed
version-3 scalar and atomic-batch frames with replay and synchronous
acknowledgements; see [the current WAL contract](wal_design.md). That work does
not add checksums to SST pages.

Delete remains a record and route until reclamation is
safe. Get stops at a winning deletion; Scan suppresses it. A bottom compaction
covering all possible older live versions omits the deletion, covered records,
and their output routes. Partial bottom folds cannot infer coverage merely
from their destination tier. A per-writer reservation domain announces before
sequence allocation and clears after publication. Compaction captures its
completed boundary, then memtables, then outside run metadata, so delayed writes
and flush handoffs cannot invalidate its coverage proof. Only tombstones strictly
older than every possible outside version may be reclaimed. Snapshots will
additionally retain needed history before the snapshot API is enabled.

The bounded relocation journal uses one extra mask bit to retire a deleted key's
input provenance without emitting a destination route. It uses the existing
action byte and reduces journal capacity as necessary to preserve its memory
budget. Epoch and streaming publication support this; legacy/direct fallback
retirement currently keeps tombstones conservatively.

A completely deleted partition still publishes its consumed key range as an
empty fragment. It has no fences or valid record pages, and emits no witness
hashes. Terminal metadata retains an empty physical run and sequence bounds
until normal later compaction so clean reopen never reuses old sequences. This
fixed run overhead retains no deleted keys. Empty fragments between nonempty
ones must not introduce spurious separators.

Tests cover codec boundaries, malformed tags, fixed slot size, late sequence
arrival, mixed legacy/typed runs, tombstone propagation, physical bottom
reclamation, Put/Delete/Put, and clean reopen. These establish semantics;
crash replay and sync-write guarantees have separate M1 tests and limits.

## Checksummed pages (run metadata v8)

Implemented and benchmarked on 2026-10-27. All 107 selected release checks and
107 ASan/UBSan checks passed, along with old/new binary compatibility on raw/public
APIs and directory/pool storage. Results and unchanged representative profiles
are recorded in `bench/checkpoints/20261027-page-checksums/README.md` and
`bench/checkpoints/20261027-page-checksums/status.json`.

Page layout is independent of the legacy/typed record codec:

| Page format | Checksum kind | Header | Payload | Trailer |
| --- | --- | --- | --- | --- |
| 1 | 0 (none) | 2 bytes | 4094 bytes | none |
| 2 | 1 (XXH3 low 32 bits) | 2 bytes | 4090 bytes | 4 bytes |

All pages remain 4096 bytes. The existing header and continuation-group flag
retain their meaning. Format 2 stores the low 32 bits of the existing XXH3-64
hash of bytes `[0, 4092)` in a little-endian trailer. This covers the header,
record bytes and deterministic zero padding. Even continuation-only and empty
terminal pages carry a checksum. The checksum detects byte damage; it is not
an authentication mechanism or a page identity. Four payload bytes per page
are reserved (about 0.098%); packing and runtime costs require measurement.

Run metadata v8 includes all v5-v7 fields, followed by a uint32 page format and
uint32 checksum kind before its existing metadata checksum. Zero file number
is allowed for external/legacy physical filenames; UINT64_MAX point sequence
means the bound is unknown. Versions 1-7 imply page format 1, checksum kind 0.
Only the two pairs above are supported. Unknown values reject metadata loading
and database opening. Fragment assembly requires both fields to agree; trimming,
checkpoint, backup and ingest retain them. No page or key sidecar is added.

All new flush, compaction and external SST output uses format 2. Existing runs
remain readable in mixed databases and acquire checksums when normal compaction
rewrites them. Opening does not force a full SST rewrite. A record-byte copy
between codecs remains valid after the reader has stripped page framing and
verified its input; copying physical pages requires preserving their layout.

The durable database capability barrier reuses `file-numbers.meta`: magic
`AXFNUM02` replaces `AXFNUM01` on the existing file-number reservation before
new run creation. Both versions retain the 24-byte high-water/checksum layout.
New readers accept either; old readers reject version 2 before routing recovery
or orphan cleanup. This avoids an additional FORMAT file, fsync or page-path
branch. Checkpoint/backup already capture this control record. Compatibility
qualification checks refusal against preserved pre-change binaries and verifies
that every database file remains unchanged, on directory and pool storage.

Writers finalize each page once before asynchronous I/O owns it. Point and
batched/scan readers verify each storage-read page before decoding or cache
admission. Cache hits reuse verified immutable pages identified by physical
incarnation, without rehashing or per-page verification state. Compaction verifies
in its existing page-stripping loop. There is no verification bypass option.
Read and ingest failures return Corruption; compaction stops immediately through
the existing terminal-error unwind so a failed cursor cannot masquerade as EOF.
Previously published verified prefixes remain valid; unconsumed sources and WAL
remain available for recovery, and a terminally failed DB requires reopening.

A bounded comparison selected XXH3 over optimized Abseil CRC32C: approximately
57 ns versus 143 ns for a hot 4092-byte body, and 116-125 ns versus 169 ns over a
64 MiB working set on the qualification host. This is algorithm-selection
evidence, not an end-to-end throughput claim. Full transaction, A-5B and E-5B
profiles retain their established allocator, workers, memory/cache limits,
routing, compaction, storage and shared harness settings.

The completed representative measurements were 62,494.75 synchronous commits/s
for TX, 2,208,880 ops/s for A (fresh 5B + 1B operations), and 179,365 ops/s for E
(fresh 5B + 200M operations). Relative to the accepted pre-checksum TX/A runs and
E repeat, these are +0.09%, -2.85% and +0.61%. All validation, reopen, transient
memory and namespace-retirement gates passed. The A slowdown, longer TX
validation/close/reopen tail and longer E cleanup remain in the report. Independent
runs do not establish zero overhead or isolate checksums from run variation.
The established cache floors are 69,614 MiB for A and 82,202 MiB for E; these
measurements do not establish performance with small caches.
