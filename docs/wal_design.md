# WAL write path: decoupled logging (ring + drainer)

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
