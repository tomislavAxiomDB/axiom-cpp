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
- Drain (single WAL thread): consume cells in ring order, feed the existing
  `WAL::Append` (now uncontended; the file format and recovery replay are
  untouched). Batches drain continuously; the thread parks on a short sleep
  when idle.

Rotation: memtable-set rotation (in Put or ForceFlush, under the existing
locks) PRE-GENERATES the next WAL path and updates
`current_wal_file_path_` synchronously — the flush queue's {set, wal file}
pairing is decided exactly as before. A ROTATE marker enters the ring; the
drainer closes the old file and opens the pre-generated one when it
consumes the marker. Ring order guarantees every pre-rotation entry lands
in its set's file.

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
   Size-triggered flushes write() without fsync; the drainer fsyncs every
   5 ms whenever bytes are pending (and always on rotation, shutdown, and
   explicit Flush). Power-failure loss window ~= 5 ms of acknowledged
   writes; the OLD behavior was one fsync per 64KB batch, i.e. a loss
   window of up to 64KB of acknowledged writes — comparable in magnitude,
   now bounded by time instead of bytes.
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
