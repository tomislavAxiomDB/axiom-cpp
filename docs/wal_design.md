# Transaction WAL and durable acknowledgement

Database WALs use version 3 framing. Standalone WAL serialization tests retain
version 2 support; an uncovered legacy log is refused because that format has
no supported atomic transaction recovery contract.

A 4 KiB file header identifies the format. Each frame has a 32-byte checksummed
header containing its type, payload length and first sequence number, followed
by a serialized WriteBatch (or a typed scalar record) and an 8-byte payload
checksum. The complete ordered batch is one recovery unit. Recovery bounds
lengths by the configured write capacity before allocating.

Recovery determines the newest WAL by its numeric segment id, independent of
directory order. Only that file may have a physically incomplete or
checksum-damaged terminal suffix. An error-path scan with a fixed page-sized
workspace refuses repair if any later valid frame header is recognizable,
including across read boundaries. Older truncated logs, corrupt file headers,
unknown checksummed frame types and invalid checksummed payloads fail Open.
The standalone frame reader remains strict about checksum failures by default.

Validation records the valid byte boundary without changing a file. After all
logs and other startup metadata pass, recovery truncates the newest suffix and
syncs it through the existing directory/pool storage interface before replay or
retirement. A repair I/O error fails Open and leaves the good prefix replayable.
This is the DUR-4 torn-tail policy: a checksum failure alone cannot distinguish
an interrupted append from arbitrary post-sync corruption of the final frame.
There is no mode that skips an interior corrupt record and resumes afterward.

Writers reserve contiguous positions in the existing 8 MiB ring. Large frames
stream through those positions without growing the ring. A rotation marker
cannot split a frame. The serializer may return cells to writers while a frame
is in progress, but submits a durability boundary only after its final cell.
The existing pool executor still has four 64 KiB jobs and one packing stage.

With WriteOptions.sync=true, a writer publishes its prepared memtable changes,
releases publication/shard/key/snapshot ownership, and waits for a shared WAL
completion position. A request triggers the next eligible barrier immediately;
it does not wait for the 5 ms asynchronous-logging timer. Independent writers
continue publishing while the barrier worker waits for disk. There is one
active barrier, at most one prepared successor, and one maximum requested
position. The successor's WAL data write can finish while the active barrier
persists its metadata. The worker copies the descriptor, data-completion mark,
retired-file dependency and acknowledgement position before releasing that
pending slot; finishing an older barrier cannot acknowledge the successor.
While the request is pending, later complete frames accumulate in the existing
packing buffer, and full buffers continue reaching the device independently of
the active barrier. Immediately before taking the request, the sync worker
seals its remaining short tail and refreshes the descriptor, completion mark,
retired-file dependency and acknowledgement prefix under the WAL mutex. The
pending slot stays occupied during this preparation; after it is released,
the worker's dependency snapshot is immutable. The latest retirement dependency
covers earlier files because retirement is FIFO, and rotation publishes that
dependency together with the new file and complete-frame prefix under the same
mutex. Thus late arrivals join the next sync without padding a separate page
for every arrival or forcing another sync solely because a successor existed.
The existing four write jobs and packing stage remain the data-buffer bound.
Clients waiting for durability count as active engine callers for pressure
accounting. A ready ring cell wakes the drainer without waiting for its idle poll.
Read-only synchronous commits also wait for the prefix containing their reads.

Every barrier closes the current 4 KiB page with zero padding. Subsequent
appends start on a new page and cannot rewrite a page containing an acknowledged
transaction. Pool jobs before the captured completion mark must finish before
sync; rotated predecessor logs must also finish retirement. The worker then
synchronizes the file and directory, or the pool's data and catalog transaction,
before advancing the durable position and waking covered callers. An I/O error
cannot advance that position. Errors are sticky; a failed commit has an
uncertain outcome and must not be interpreted as a rollback.

Flush coverage is an exclusive global sequence prefix derived from outstanding
writers and every active, queued or flushing memory owner. Persisting an SST is
not by itself permission to delete its apparent associated WAL: an early scalar
append can belong to a later memory owner. Logs retire only after all their
sequences fall below the durable coverage proof. Compaction and flush retain
uncovered versions unchanged, so a crash between SST publication and that proof
can replay original sequence identities without applying a merge twice.
Recovery validates retained logs, replays uncovered complete batches, flushes
those versions, persists coverage, and only then removes the logs.

An empty current WAL stays linked while its descriptor can receive writes.
Shutdown drains all producers and helpers and wakes all covered synchronous
waiters. Async writes retain their existing acknowledgement semantics: return
after publication, with durability provided later by a barrier or flush.

Qualification lives in test_wal_durability: held-barrier concurrency, transaction
key ownership and read dependencies, error injection, every byte truncation of
a final frame, corruption, repeated abrupt exits, WAL rotation, the SST/coverage
crash gap, and transactions larger than the ring. These checks establish
correctness properties, not representative throughput or power-cut certification.
`test_wal_tail_recovery` covers newest/older/interior damage, two successive
opens and repair failures on directory and pool backends. WAL-on variants of
the family, transaction, merge, TTL, filter, manual-compaction and backup suites
exercise their existing feature contracts without changing benchmark profiles.

## Historical measurements and design context

The following records describe the earlier buffered-acknowledgement path. The
version-3 contract above supersedes their recovery, oversized-write and barrier
details.


## Problem (measured)

The original Put path serialized every writer through the WAL twice —
`wal_mutex_` around `WAL::Append`, which internally takes its own buffer
lock and, on the 64 KB threshold, performs the file write while holding it.
Measured on the 20M churn-harness load (24B key, value U[16,128], 8 cores):

  writers:      1       2       4       8
  with WAL:     185.7k  191.6k  195.0k  176.0k   puts/s (flat -> degrading)
  without WAL:  449k    -       -       439k     (pipeline-paced)

Two conclusions: the WAL hop cost ~60% of every Put (186k vs 449k single
writer), and it was the entire multi-writer wall (8-writer process at 211%
CPU on 8 cores — writers blocked, not compute-bound). Post-WAL, the
sustainable ceiling is flush+compaction throughput (~450k), where the
backpressure paces any writer count identically.

## Design survey

- LevelDB / RocksDB: leader-based group commit (writers queue; leader
  merges and writes the batch; followers wait on condvars). Amortizes the
  syscall but followers still block behind the leader's I/O; RocksDB added
  pipelined writes to mitigate exactly that stall.
- Aether (VLDB'10), Border-Collie (SIGMOD'19), X-Engine (SIGMOD'19):
  decoupled logging — lock-free buffer reservation (atomic fetch-add),
  parallel fill by producers, dedicated thread(s) drain to storage.
  Producers never wait on I/O. This is the research state of the art for
  buffered-durability logs.

We adopt the decoupled design: it strictly dominates group commit under our
durability contract (buffered, no per-commit fsync — unchanged from the
previous implementation).

## Design

Bounded MPSC ring (Vyukov cells), fixed size (kWalRingCells x 256 B = 8 MB):

- Enqueue (any writer): `pos = enqueue_pos.fetch_add(1)`; wait for the
  cell's sequence to mark it free (spin+yield only when the ring is FULL —
  the WAL thread is behind; this is deliberate, bounded backpressure and
  the ring can never grow); fill {kind, seq, key, value}; publish with a
  release store of the cell sequence. Wait-free in the common case; the
  Put-path WAL cost is one fetch_add + one memcpy.
- Drain (single serializer thread): consume cells in ring order, feed the
  existing `WAL::Append` (now uncontended; the file format and recovery replay
  are untouched). Batches drain continuously; the thread parks on a short
  sleep when idle.
- Sync (single-flight durability worker): when the group-commit interval is
  due, the drainer writes its flat staging bytes without a barrier, duplicates
  the current WAL descriptor, and hands that stable inode reference to the
  sync worker. The drainer immediately resumes serialization and ring
  reclamation while the worker executes `fsync`. At most one periodic barrier
  is queued or active, so a slow device cannot create an unbounded sync queue.
  Rotation and shutdown retain synchronous barriers.

This second stage is not optional plumbing. On the local XFS device, 9,973
foreground WAL barriers averaged 9.41 ms. Running each one on the only drainer
left the ring without a consumer and accumulated 1,374.75 writer-seconds of
ring blocking in a 141.57-second load. Moving only the barrier execution to the
single-flight worker reduced ring blocking to 209.07 writer-seconds (-84.8%)
and raised raw 100M/16-writer throughput from 706,375 to 856,877 ops/s (+21.3%).
The unchanged settled rate exposed flush/compaction writeback as the next
sustained-throughput limit; it is not evidence for putting barriers back on the
serializer.

Rotation: memtable-set rotation (in Put or ForceFlush, under the existing
locks) PRE-GENERATES the next WAL path and updates
`current_wal_file_path_` synchronously — the flush queue's {set, wal file}
pairing is decided exactly as before. A ROTATE marker enters the ring; the
drainer closes the old file and opens the pre-generated one when it
consumes the marker. Ring order guarantees every pre-rotation entry lands
in its set's file.

## Pool-backed WAL write pipeline

For a prewritten-file or raw-device pool, the serializer feeds four write
workers through four 64 KiB slots, counting queued and in-flight jobs together.
One additional 64 KiB packing stage makes **320 KiB (327,680 bytes) of fixed
payload per active WAL**. This is additional to the existing ring and flat
serialization buffer; thread stacks and executor metadata are not included in
that payload figure. Directory-backed WALs retain their normal filesystem
write path and do not construct this executor. This does not enable the
separate `AXIOM_WAL_DIRECT` format-changing mode.

Full stages transfer ownership to a free slot by swapping buffer pointers.
Workers issue explicit-offset, page-aligned 64 KiB writes without holding the
queue mutex or serializer's buffer lock. Up to four disjoint writes can execute
concurrently. When all four slots and the packing stage are occupied, the
serializer waits for a slot; pressure propagates into the fixed ring rather
than allocating more buffers. This removes the single physical-write consumer,
not serialization of the WAL byte stream or bounded backpressure.

Size-triggered raw appends may return with full jobs outstanding and a partial
stage retained. Explicit `FlushRaw(false)` first drains every full job, then
writes the exact partial suffix. Only the last partial 4 KiB page is carried
forward, avoiding rewrites of already-completed whole pages. Header, entry,
footer bytes and logical length remain unchanged. Reopen reconstructs that
partial prefix from the existing end of file.

Write **completion is not durability**: out-of-order jobs must all complete
before an explicit publication boundary, and `FlushRaw(false)` adds no storage
barrier. `Flush`, synchronous raw flush, and the asynchronous sync worker's
barrier provide durability after the required writes complete. Descriptor
duplication drains the pipeline and requires the caller to have already flushed
the flat serialization buffer. Rotation/shutdown close drains and joins the
workers; successful close writes the footer and synchronizes it. A write or
barrier failure stays sticky and cannot produce a successful later flush or a
success-looking footer after failed data writes.

## What the old Append actually cost (correcting an earlier draft claim)

The original path was NOT merely buffered: per entry it heap-allocated two
std::vectors into a staging array, and each 64KB flush issued FOUR write()
syscalls per entry (length varints and payloads written separately) plus one
fsync per batch. Amortized ~4.7 us per Put. The rewrite serializes each
entry straight into one flat reserved buffer (no per-entry allocation), a
flush is ONE write(), and fsync moves to a policy interval (below).

## Wire format v2

Entry: [seq: 8B little-endian][key_len varint][key][value_len varint][value].
The explicit per-entry sequence number replaces the old positional contract
(header first_seq + file order), which the decoupled path cannot honor —
writers fetch their seq and enqueue in two steps, so file order may
interleave slightly out of sequence order. Replay must resolve by the
embedded seq. The only pre-existing reader (ReadSequenceNumberRange:
header + footer) is unaffected; the footer's last_seq is now the MAX seq
seen (range semantics), not the positionally-last.

## Documented semantics

1. Durability: group fsync. Put returns when the entry is in the ring.
   Size-triggered flushes write or queue bytes without fsync; every 5 ms, when
   bytes are pending and no earlier barrier remains active, the drainer publishes its
   staging bytes and schedules one barrier on the sync worker. A duplicate fd
   keeps the selected inode valid across WAL rotation. Rotation, shutdown, and
   explicit Flush remain synchronous durability boundaries, and shutdown joins
   the sync worker before returning. The 5 ms interval is a scheduling target,
   not an upper bound on power-failure exposure: acknowledged entries may also
   wait in the ring, for write-pipeline capacity/completion, for CPU scheduling,
   or for an earlier barrier and the next barrier's service time. Slow barriers
   do not accumulate in an unbounded queue. The OLD behavior was one fsync per
   64KB batch; the current policy is interval-driven and completion-dependent,
   not a fixed acknowledged-byte loss bound.
2. Sequence order within a file: may interleave slightly (see wire format
   v2). Order-independence is a format property now — asserted here so
   nobody "fixes" it into a serialization point later.
3. Oversized entries (payload > cell capacity) use the synchronous Append
   (same serialization, fsync-on-flush semantics preserved). Interleaving
   with ring entries is order-irrelevant per (2).
4. Shutdown / ForceFlush drain the ring fully before closing files;
   rotation always generates a fresh WAL path (the old "reuse empty file"
   branch is unsound with asynchronous open/close against the flush
   worker's post-flush delete).
5. The ring is fixed-size by design (never allocates after startup):
   memory-minimal and self-backpressuring.
