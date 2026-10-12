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
only when input and output formats and bases agree. Page checksums and the
complete M2 upgrade qualification remain deferred.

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
distinguishes it from a Put of an empty value. The existing WAL's sequence field
uses the same high-eight-bit type packing as the memtable, while WAL sequence
range headers and footers retain untagged logical sequences. WAL replay and
atomic batch framing are deferred requirements, not existing guarantees.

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
crash replay and sync-write guarantees remain the separate M1 work.
