# Axiom C++ Implementation Progress

## Overview

This document tracks the progress of the C++ key-value database implementation, including design decisions, implemented features, and current status.

## Completed Components

### 1. **Metadata Write-Out System**

**Status**: ✅ Complete

**Design**:
- Metadata split into three separate files:
  - `.bmeta`: Fence entries (prefix, depth, differentiating byte)
  - `.vpmeta`: Valid pages bitmap (1 bit per page)
  - `.plmeta`: Prefix lengths bitmap (2 bits per page)
- Metadata written incrementally alongside data writes
- Data uses `O_DIRECT`, metadata uses regular I/O with periodic sync
- Metadata files encoded with prefix length in filename (e.g., `<bucket-id>-<prefix-length>.vpmeta`)

**Key Features**:
- Incremental bit packing for `.vpmeta` and `.plmeta` files
- Fence entries accumulated and written at SSTable boundaries
- Final metadata dump at end of flush operation
- Zero-out of accumulators between buffer flushes

**Files**: `src/flush.cpp`, `include/flush.h`

---

### 2. **SSTable Management**

**Status**: ✅ Complete

**Design**:
- Fixed-size SSTables: 64MiB (16,384 pages) per SSTable
- Strict size boundaries: SSTables split on exact page boundaries
- KV pairs can span multiple SSTables if they exceed size limit
- Hex-based sequential naming: `0000`, `0001`, `0002`, etc. (4 hex digits = up to 65,536 SSTables per bucket)

**Key Features**:
- Automatic SSTable splitting when 16,384 pages written
- Metadata written at each SSTable boundary
- Final SSTable can be underfilled

**Files**: `src/flush.cpp`

---

### 3. **Error Handling**

**Status**: ✅ Complete

**Design**:
- Custom `std::error_code` with descriptive error messages
- `FlushErrorCategory` provides specific error codes:
  - Error 1: `pages_before_flush cannot be zero`
  - Error 2: `pages_before_flush exceeds SSTable size limit (16384 pages)`
  - Error 3: `pages_before_flush must be a power of 2`
  - Error 4: `pages_before_flush must be divisible by 8 for bitmap alignment`
  - Error 5: `pages_before_flush must divide evenly into 16384 for SSTable boundary alignment`

**Validation**:
- `pages_before_flush` must be power of 2
- `pages_before_flush` must be divisible by 8
- `pages_before_flush` must divide evenly into 16,384

**Files**: `src/flush.cpp`, `include/flush.h`

---

### 4. **Memtable Management**

**Status**: ✅ Complete

**Design**:
- `Memtable` class: In-memory storage using `std::unordered_map` (fast lookup) and `std::map` (sorted)
- `MemtableSet` class: Manages multiple memtables with round-robin selection
- Atomic locking mechanism for flush coordination
- Sequence numbers generated at `Database` level (not in `Memtable`)

**Key Features**:
- Round-robin memtable selection for load distribution
- Size tracking: `GetSize()`, `GetMaxSize()`, `IsFull()`
- Atomic `Lock()` and `IsLocked()` for flush coordination
- Removed per-memtable immutability flags (replaced with `MemtableSet` locking)

**Files**: `include/memtable.h`, `src/memtable.cpp`

---

### 5. **Database Class Scaffolding**

**Status**: ✅ Complete

**Design**:
- Top-level `Database` class with core operations
- Configuration via `DatabaseConfig` struct
- Active `MemtableSet` + flush queue architecture
- Background flush threads

**Key Features**:
- `Put()`: Generates global sequence numbers, writes to WAL, inserts into memtable
- `Shutdown()`: Graceful shutdown with WAL flush
- Atomic memtable set swapping when all memtables are full
- FIFO flush queue for memtable sets awaiting flush

**Files**: `include/database.h`, `src/database.cpp`

---

### 6. **WAL (Write-Ahead Log) System**

**Status**: ✅ Complete

**Design**:
- RocksDB-style synchronous group commit
- Batching: threads opportunistically batch writes
- Single leader thread performs `write()` and `fsync()`
- WAL file format: header (8 bytes first_seq) + entries + footer (16 bytes: first_seq + last_seq)

**Key Features**:
- `WALBuffer` for batching writes (stores pointers, no copying)
- Threshold-based flushing: `max_bytes_threshold` and `max_entries_threshold`
- Round-robin memtable index assignment
- Sequence number tracking: `first_sequence_number_` and `last_sequence_number_`
- Footer contains both first and last sequence numbers (16 bytes total)

**WAL File Format**:
```
[Header: 8 bytes - first_sequence_number (little-endian)]
[Entries: varint key_len + key + varint val_len + value ...]
[Footer: 16 bytes - first_sequence_number (8 bytes) + last_sequence_number (8 bytes)]
```

**Files**: `include/wal.h`, `src/wal.cpp`

---

### 7. **WAL Metadata Management**

**Status**: ✅ Complete

**Design**:
- In-memory metadata map: `wal_metadata_` (filename → (first_seq, last_seq))
- Loaded once on database startup by scanning `.wal` files
- Updated when WAL files are created/closed
- Enables efficient WAL file deletion logic

**Key Features**:
- `LoadWALMetadata()`: Scans data directory for `.wal` files, reads headers/footers
- `UpdateWALMetadata()`: Updates metadata map when WAL files change
- `ReadSequenceNumberRange()`: Static method to read sequence number range from any WAL file
- Footer-first reading: Reads footer (16 bytes) which contains both first and last sequence numbers

**Files**: `include/database.h`, `src/database.cpp`, `include/wal.h`, `src/wal.cpp`

---

### 8. **TRLMap L0 operation log and persistence**

**Status**: ✅ Complete (L0 path); compaction and checkpoint designed, not yet implemented

**Design**:
- **L0 operation log**: Single in-memory buffer on TRLMap (`l0_log_buffer_`). Every `Put()` (L0 path only) appends a compact entry via `AppendL0LogEntry(hash, value)` before the chunk is unlocked.
- **Entry format**: Bit-packed, minimal size. One byte `(num_bits - 1)` for hash width, then `num_bits` bits of hash, then `valueBits_` bits of value (no extra byte boundary between hash and value). Hash width = `bitSpacePower_ + lookaheadBits_`; value width from TRLMap config (`valueBits_`).
- **Write-out**: `WriteL0LogBuffer(int fd)` writes the buffer to fd, fsyncs, and clears the buffer on success. Caller (e.g. flush) opens the log file and calls this to persist.
- **File naming**: All TRLMap files live under `data_directory/trlmap/`. Filenames are 16 hex digits + extension: `XXXXXXXXXXXXXXXX.log` (L0), `.cmp` (compaction), `.chk` (checkpoint). Full 64-bit range; L0 and compaction use a sequential file number per type; checkpoint uses starting persistence sequence. Flush scans `trlmap/*.log` to choose the next L0 number.

**Key Features**:
- `AppendL0LogEntry`, `GetL0LogBufferSize()`, `WriteL0LogBuffer()` on TRLMap
- Put is L0-only; compaction will use a separate API and a separate compaction log
- Chunk serialization for checkpoints already present: `SerializeChunk` / `DeserializeChunk` (format: chunk_idx, bits_per_entry, element_count, bitmap 128, payload)

**Planned (designed, not yet implemented)**:
- **Compaction log**: Single log file `trlmap/XXXXXXXX.cmp`, mutex-serialized appends from multiple compaction threads (disk-bound work makes this acceptable).
- **Checkpoint**: One file per checkpoint run, `trlmap/XXXXXXXXXXXXXXXX.chk` where the 16 hex digits are the **starting** persistence sequence number (64-bit); ending sequence and chunk data read from file content.
- **In-memory file list**: At DB startup, scan `trlmap/` for `*.log`, `*.cmp`, `*.chk`; maintain list and mutate as files are created; after checkpoint, unlink obsolete logs and update the list.
- **Recovery**: Load latest checkpoint (or empty TRLMap), replay L0 then compaction logs in order, set persistence sequence; then determine “right” log file(s) for any incremental replay if needed.

**Files**: `include/trl_map.h`, `src/trl_map.cpp`, `src/flush.cpp` (L0 log file creation and naming)

---

## Current Architecture

### **Put Operation Workflow**

1. **Sequence Number Generation**: Atomically increment `next_sequence_number_` at `Database` level
2. **WAL Append**: 
   - Acquire WAL lock (short critical section)
   - Add entry to `WALBuffer` (pointers only, no copying)
   - Check thresholds, flush if needed
   - Release lock
   - Return memtable index (round-robin)
3. **Memtable Insertion**:
   - Select memtable (using index from WAL or round-robin)
   - If all memtables full: atomically swap `active_memtable_set_` to flush queue, create new set
   - Insert into memtable with sequence number

### **Flush Operation Workflow**

1. **Memtable Set Locking**: Lock `MemtableSet` to prevent new writes
2. **K-Way Merge**: Merge all memtables in set, resolving duplicates by sequence number
3. **Page Construction**: Build pages incrementally, handling overflow
4. **SSTable Writing**: Write pages to SSTable files, splitting at 16,384 page boundaries
5. **Metadata Writing**: Write fence entries, bitmaps incrementally
6. **Cleanup**: Clear memtable set after successful flush

---

## Design Decisions

### **Sequence Number Management**
- **Decision**: Global sequence numbers generated at `Database::Put()` level
- **Rationale**: Ensures global ordering across all operations, enables WAL and memtable consistency
- **Implementation**: `std::atomic<uint64_t> next_sequence_number_` in `Database` class

### **WAL File Format**
- **Decision**: Header (first_seq) + entries + footer (first_seq + last_seq)
- **Rationale**: Footer contains both sequence numbers for efficient metadata loading
- **Implementation**: 8-byte header, 16-byte footer (both little-endian)

### **Metadata File Organization**
- **Decision**: Three separate files (`.bmeta`, `.vpmeta`, `.plmeta`)
- **Rationale**: Allows independent access patterns, incremental writing
- **Implementation**: Prefix length encoded in filename, number of pages derived from file size

### **SSTable Sizing**
- **Decision**: Strict 64MiB (16,384 pages) boundaries
- **Rationale**: Enables efficient compaction, predictable file sizes
- **Implementation**: Hex-based sequential naming, KV pairs can span boundaries

### **Memtable Selection**
- **Decision**: Round-robin selection with skip-if-full logic
- **Rationale**: Simple, efficient, distributes load evenly
- **Implementation**: Atomic counter in `MemtableSet`, skip full memtables

### **TRLMap sequence and file numbering**
- **Database sequence**: Global `next_sequence_number_` per `Put()` (WAL/memtable ordering); documented above.
- **Persistence sequence**: `TRLMap::persistence_sequence_` is incremented only by the checkpoint process (e.g. before/after writing chunk snapshot). Flush and compaction do not change it; they use `GetPersistenceSequence()` when writing their logs.
- **TRLMap file naming**: All under `data_directory/trlmap/`. Filenames: 16 hex digits + extension (64-bit): `XXXXXXXXXXXXXXXX.log` (L0), `.cmp` (compaction), `.chk` (checkpoint). For `.log` and `.cmp` a sequential file number per type; for `.chk` the starting persistence sequence. Ending sequence and payload for checkpoint in file data.

### **TRLMap file types**
- **L0**: One log per flush run (or as rotated); `trlmap/XXXXXXXXXXXXXXXX.log`; written by single flush writer; compact bit-packed entries.
- **Compaction**: Single log `trlmap/XXXXXXXXXXXXXXXX.cmp` for all compaction threads; appends serialized under one mutex (acceptable while compaction is disk-bound).
- **Checkpoint**: One file per checkpoint run, `trlmap/XXXXXXXXXXXXXXXX.chk`; start sequence (64-bit) in filename; content = header (persistence seq, config) + serialized chunks for recovery.

### **Checkpoint file (.chk) internal structure**

All multi-byte values are little-endian. File type is identified by the `.chk` extension; no magic bytes.

**1. File header (fixed size; layout defined by version)**

First 2 bytes are the format version (little-endian). Version determines the exact fields that follow; no unused padding.

**Version 1 (current): 21 bytes total**

| Offset | Size | Field | Description |
|--------|------|--------|-------------|
| 0 | 2 | version | Format version (1 = this layout), LE |
| 2 | 8 | persistence_seq_start | Persistence sequence at checkpoint start (must match filename) |
| 10 | 8 | last_checkpoint_id | Persistence sequence through which this checkpoint file is valid. **When writing:** update this field after each *batch* of chunks (see below), so a crash leaves a consistent “valid through” bound. **When reading:** use as replay boundary (sequence after this checkpoint). |
| 18 | 1 | bitSpacePower | TRLMap bit-space size as power of 2 (e.g. 20 → size 2^20) |
| 19 | 1 | lookaheadBits | TRLMap lookahead bit count |
| 20 | 1 | valueBits | TRLMap value bit count |

**2. Body: batches, each with a prefix then k chunks**

The body is a sequence of **batches**. Each batch consists of:

**Batch prefix (9 bytes)** — written before the chunk records in that batch:

| Offset | Size | Field | Description |
|--------|------|--------|-------------|
| 0 | 8 | sequence | Persistence sequence for this batch (LE) |
| 8 | 1 | k_minus_1 | Stored as (k − 1); decode as k = byte + 1, so 1–256 chunks in one byte (0→1, 255→256) |

Then **k** chunk records in a row. Each chunk record is the existing **SerializeChunk** format:

| Part | Size | Content |
|------|------|--------|
| Chunk header | 13 | chunk_idx (8 LE), bits_per_entry (1), element_count (4 LE) |
| Bitmap | 128 | Slice of global bitmap for this chunk (1024 bits) |
| Payload | variable | Entry data: `ceil(RoundUpTo4(element_count) * bits_per_entry / 8)` bytes |

Payload size is determined by `element_count` and `bits_per_entry` from the chunk header (same as `CalculateAllocationSize(element_count, bits_per_entry)` in code). Empty chunks have `element_count == 0` and zero payload bytes. This per-batch prefix allows **k** to vary (e.g. a smaller last batch) in future designs.

**Recovery:** Read 2-byte version; if version != 1, reject or handle as needed. Read remaining 19 bytes of version-1 header; set bitSpaceSize = 1ULL << bitSpacePower; construct empty TRLMap(bitSpaceSize, lookaheadBits, valueBits). Then while not EOF: read 9-byte batch prefix (sequence, k_minus_1); set k = k_minus_1 + 1; then read k chunk records (each: 13-byte chunk header, compute payload size, read 128 + payload bytes, call `DeserializeChunk(chunk_idx, data, 13+128+payload)`). Set persistence sequence to the file header’s **last_checkpoint_id** (or to the last batch’s sequence if preferred).

**3. Checkpoint write procedure (sequence numbering and batching)**

A configurable parameter **chunks_per_sequence_step** (default 1) controls how many chunks are written per persistence-sequence step. For **k** = this value:

- Chunks are processed in batches of k (last batch may be smaller). For each batch:
  1. **IncrementPersistenceSequence** (once before the batch).
  2. Write **batch prefix**: sequence (8 bytes LE, current persistence sequence), k_minus_1 (1 byte, i.e. k − 1 so 1–256 chunks fit). Lock the k sequential chunks (chunk indices i .. i+k-1); serialize all k (existing SerializeChunk format); write all k to the checkpoint file; then unlock.
  3. **IncrementPersistenceSequence** (once after the batch).
  4. Seek to header offset 10 and write the new persistence sequence into **last_checkpoint_id** (so a crash leaves a valid “through” bound for the batches written so far).

So the sequence number advances once per batch of k chunks, not once per chunk. k=1 gives one increment before and after each chunk; k>1 reduces sequence consumption and can reduce lock churn. The per-batch prefix (sequence + k) makes each batch self-describing and allows variable k in future (e.g. a smaller last batch).

---

## Testing Considerations

See `FLUSH_TESTING.md` for detailed testing considerations for the flush functionality.

---

## Pending Tasks

### **High Priority**
1. Implement `FlushMemtableSet()` function body (currently empty)
2. Implement background flush worker thread logic
3. Implement WAL file rotation/deletion logic
4. Implement crash recovery from WAL files

### **Medium Priority**
1. Add unit tests for WAL operations
2. Add unit tests for memtable operations
3. Add integration tests for Put/Flush workflow
4. Performance benchmarking

### **Low Priority**
1. Optimize metadata file I/O patterns
2. Add metrics/monitoring hooks
3. Documentation improvements

---

## File Structure

```
axiom-cpp/
├── include/
│   ├── database.h          # Database class definition
│   ├── flush.h             # FlushMemtables function declaration
│   ├── memtable.h          # Memtable and MemtableSet classes
│   ├── trl_map.h           # TRLMap (chunked bitmap, L0/compaction log buffers, persistence)
│   └── wal.h               # WAL class definition
├── src/
│   ├── database.cpp        # Database implementation
│   ├── flush.cpp           # FlushMemtables implementation, TRLMap L0 log file creation
│   ├── memtable.cpp        # Memtable and MemtableSet implementation
│   ├── trl_map.cpp         # TRLMap implementation, L0 log buffer, WriteL0LogBuffer
│   └── wal.cpp             # WAL implementation
└── PROGRESS.md             # This file
```

---

## Key Insights

### **Performance Optimizations**
- WAL batching reduces I/O overhead
- Round-robin memtable selection distributes load
- Incremental metadata writing avoids large memory allocations
- Footer-first WAL reading enables efficient metadata loading

### **Concurrency Design**
- Short critical sections (WAL lock held only for memory operations)
- Atomic operations for sequence numbers and counters
- Lock-free memtable selection (with atomic skip logic)
- Background flush threads for non-blocking writes

### **Error Handling**
- Descriptive error codes with custom error category
- Validation at function entry points
- Graceful degradation (e.g., fallback to header-only reading if footer missing)

---

## Notes

- All sequence numbers are `uint64_t` (no truncation)
- WAL files use little-endian encoding for all numeric values
- Metadata files use bit packing for efficient storage
- SSTable boundaries are strict (no partial KV pairs at boundaries)
- Memtable sets are swapped atomically when all memtables are full
- TRLMap files in `trlmap/`: 16 hex digits + extension (64-bit); L0/cmp: file number; chk: start persistence sequence
- **SSTable fsync cadence**: SSTables are broken at 64 MiB (16,384 × 4 KiB pages); fsync currently happens at SSTable boundaries. We may want to support fsync at smaller intervals in the future (e.g. after each buffer flush) to improve durability in cloud/virtio environments, while still keeping the 64 MiB SSTable file-size boundary.

---

---

## TRLMap Strip-Down (File/Checkpoint/Replay Removed) - LATEST UPDATE!!

**Status**: ✅ Complete (as of last session)

This section is for a **new agent/instance** picking up the codebase. It describes a major simplification of TRLMap: all file-writing, checkpoint worker, persistence sequence, file list, replay, and retention were **removed** so TRLMap is now an in-memory map with an in-memory L0 log buffer and chunk serialization only. The goal was to "start over" on persistence: keep the code that serializes/deserializes chunks and appends to the L0 buffer, but remove everything that wrote to files or ran the checkpoint worker.

### What Was Removed (so a new design can be added later)

- **From `include/trl_map.h`** (already done before this session):
  - Constructor 4th argument `persistenceWriterCount`; constructor is now only `TRLMap(bitSpaceSize, lookaheadBits, valueBits)`.
  - All persistence sequence and writer-slot APIs: `GetPersistenceSequence`, `SetPersistenceSequence`, `AcquireWriterSlot`, `ReleaseWriterSlot`, `AcquireAllWriterSlots`, `ReleaseAllWriterSlots`, `IncrementPersistenceSequence`, `DecrementPersistenceSequence`.
  - File-writing and L0 flush: `WriteL0LogBuffer`, `SetInternalL0Flush`, `FlushL0LogBufferInternal`, `FlushAndCloseCurrentL0LogFile`, `OpenNewL0LogFileAtEndOfCheckpoint`.
  - File list: `LoadFileList`, `AddL0LogFile`, `AddCompactionLogFile`, `AddCheckpointFile`, `RemoveFile`, `GetL0LogFiles`, `GetCompactionLogFiles`, `GetCheckpointFiles`, `GetHighestSeqCheckpointPath`.
  - Checkpoint worker: `StartCheckpointWorker`, `StopCheckpointWorker`, `SetCheckpointWorkerEnabled`, `CheckpointThreadLoop`, `RunOneCheckpointRun`, `WriteOneCheckpointBatch`, `CheckpointKChunks`.
  - Checkpoint buffer and test helpers: `ClearCheckpointBuffer`, `AppendToCheckpointBuffer`, `GetCheckpointBufferData`, `GetCheckpointBufferSize`, `RunOneCheckpointRunForTest`, `FlushL0LogBufferForTest`, `CloseCurrentL0LogFileForTest`, `SetCheckpointMaxChunksPerBatch`, `InspectCheckpointFileSeqs`, `InspectCheckpointFile`.
  - Replay: `Replay()`, `ReplayL0Entry`, `ReplayL0EntryIfAfterCheckpoint`.
  - All related private members: `persistence_*`, file list vectors and mutex, `trlmap_dir_`, `current_l0_log_fd_` / `current_l0_log_path_`, checkpoint thread/cv/mutex, `checkpoint_*`, `internal_l0_flush_*`, `changes_since_last_checkpoint_`, etc.

- **From `src/trl_map.cpp`**:
  - Implementations of all of the above. The Replay block (anonymous namespace with `CheckpointStream`, `LogStream`, `ApplyCheckpointBatch`, `ApplyL0Block`, plus `Replay()`, `ReplayL0Entry`, `ReplayL0EntryIfAfterCheckpoint`) was removed in one go with a line-range delete (sed). That **accidentally removed two things that are still needed** (see below).
  - All `[LOCK]` std::cerr debug lines (e.g. in Get, InsertFromHash, GetSerializedChunkSize, SerializeChunk, DeserializeChunk, DumpChunk).
  - Commented-out checkpoint/replay blocks and the commented Put threshold code.

### What Was Kept (and is the current TRLMap surface)

- **Public API**: `Put`, `Get`, `DumpChunk`; chunk serialization `GetSerializedChunkSize`, `SerializeChunk`, `DeserializeChunk`; `GetL0LogBufferSize()`; static `ChunkIndex`, `BitOffset`. Constructor: `TRLMap(bitSpaceSize, lookaheadBits, valueBits)` only.
- **L0 buffer**: `l0_log_buffer_` and `l0_log_file_mutex_`. `AppendL0LogEntry(hash, value)` still appends the same bit-packed entry format to the buffer under the mutex; no file write, no checkpoint worker start, no persistence sequence.
- **Chunk serialization format**: Unchanged. Still used for potential future persistence (e.g. checkpoint design in PROGRESS). Helpers: `GetSerializedChunkSizeLocked`, `SerializeChunkLocked` (used by the public `SerializeChunk` which locks the chunk).
- **Core logic**: `InsertFromHash`, `LockChunk`/`UnlockChunk`, `HashKey`, `GenerateContinuationBitMask`, bitmap and chunk management, `HandleCompaction`, `CleanupChunk`, etc.
- **Helpers**: `UnpackBits`, `ShiftBitsRight` (required by `InsertFromHash` for shifting entry bits), `PopCount8`, `CalculateAllocationSize`, LE read/write helpers. Constants like `TRLMAP_CHUNK_HEADER_SIZE`, `CHECKPOINT_*` remain in the .cpp for possible future use; they are not in the header.

### Accidentally Removed and Restored from `legacy/trl_map.cpp`

When the Replay block was deleted (lines 328–1123 in the .cpp at that time), two pieces that **live outside** Replay in the legacy file were also in that range in the stripped file and got deleted:

1. **`ShiftBitsRight`** – Static helper that shifts bits right in the entry array when inserting a new entry. Used by `InsertFromHash`. It was re-added from `legacy/trl_map.cpp` (full implementation, with unused variable warnings fixed).
2. **`TRLMap::Get`** – The public `Get(const uint8_t* key, size_t keyLen)` implementation. It was re-added from legacy (without the `[LOCK]` debug line).

**Tip for future edits**: In `src/trl_map.cpp`, anything that is needed for **in-memory** Put/Get/InsertFromHash/chunk serialization (e.g. `ShiftBitsRight`, `Get`, `UnpackBits`) must stay. Only the **file/checkpoint/replay** block was intended for removal. The file `legacy/trl_map.cpp` is the full pre-strip implementation; use it as reference when something is missing.

### Call-Site and Test Changes

- **`src/database.cpp`**: TRLMap construction changed from 4 arguments to 3: `std::make_unique<TRLMap>(1ULL << 24, 8, 8)` (bitSpaceSize, lookaheadBits, valueBits). The previous 4th argument (persistence writer count) was removed.
- **`src/main.cpp`**: Removed the `--inspect-chk` mode (it called `TRLMap::InspectCheckpointFileSeqs`). Removed the call to `RunTRLMapReplayTests` from the `--test-trlmap-serialize` path; serialize and two-chunk tests still run.
- **`tests/test_trlmap_serialize.cpp`**: `RunTRLMapReplayTests` is now a stub that prints "TRLMap replay test skipped (file/checkpoint/replay removed)" and returns. The declaration in `test_trlmap_serialize.h` is unchanged so linking still works.
- **`include/trl_map.h`**: Already reflected the stripped API (no file list, no checkpoint worker, no Replay, 3-arg constructor only).

### Build and Tests

- Build: `cd axiom-cpp/build && make` (no `-j` required). Should succeed.
- Remaining warnings: Abseil shadow warning in btree.h; in main.cpp, unused return of `write`/`read` in PerfControl. None are from the TRLMap strip.
- Serialize tests: `RunTRLMapSerializeTests` and `RunTRLMapSerializeTwoChunkTests` still run via `--test-trlmap-serialize`; they use only Put, Get, chunk serialize/deserialize, and L0 buffer (no files).

### Decisions and Rationale

- **Why strip instead of refactor**: To avoid carrying the old file/checkpoint/replay design into a new persistence design. The old code was complex (worker thread, file list, retention, replay merge). Keeping only in-memory L0 buffer and chunk serialization gives a clear base to add a new persistence story later (e.g. as described in the "TRLMap L0 operation log and persistence" and checkpoint sections of this document).
- **Why keep `l0_log_buffer_` and `AppendL0LogEntry`**: The L0 entry format and the act of appending to a buffer are still the right abstraction for "what happened in L0"; an external component (e.g. flush) can read the buffer or a copy and write it to disk in a new way without TRLMap opening files or running a worker.
- **Why keep legacy/trl_map.cpp**: As a single reference for the previous full implementation (writer slots, file list, checkpoint worker, Replay, ShiftBitsRight, Get, etc.) so nothing is lost and a new agent can compare or restore pieces if needed.

### Where to Look Next

| Need | Location |
|------|----------|
| Current TRLMap API and members | `include/trl_map.h` |
| Current TRLMap implementation | `src/trl_map.cpp` |
| Full old implementation (reference) | `legacy/trl_map.cpp` |
| TRLMap usage in flush | `src/flush.cpp` (L0 log buffer; log file creation is in flush, not TRLMap) |
| TRLMap construction | `src/database.cpp` (3-arg constructor only) |
| Serialize / replay test entrypoints | `tests/test_trlmap_serialize.cpp`, `tests/test_trlmap_serialize.h`; main `--test-trlmap-serialize` in `src/main.cpp` |

---

## Bucket ID Allocator, Compaction, and Compaction Worker

**Status**: Allocator and compaction ✅ complete; compaction worker 📋 design only.

### Bucket ID Allocator (done)

- **Single pool** of bucket IDs `0 .. (2^trlmap_value_bits - 1)`; no separate “L0 vs compacted” IDs.
- **Recency** is seq-based: marker files `bucket-<id>-<min_seq>-<max_seq>.marker`; `GetRecencyOrder()` sorts by `max_seq` descending (newest first).
- **L0 path**: `AllocateForL0(ec)` reserves an ID and creates a marker; caller calls `NotifyL0Complete()` when the run is done.
- **Compaction path**: `AllocateBucket(ec)` reserves an ID (no marker yet); after the run is written, caller calls `RegisterCompactedRun(id, min_seq, max_seq)`. On failure before that, `ReleaseBucket(id)` returns the ID to the pool. `RemoveRun(id)` frees an ID (e.g. inputs after compaction).
- **Files**: `include/bucket_id_allocator.h`, `src/bucket_id_allocator.cpp`. Database uses one allocator; `trlmap_value_bits` drives both TRLMap value width and max bucket ID (one config knob).

### Compaction (done)

- **CompactRuns** takes `BucketIdAllocator*`: it allocates the output bucket ID **before** touching inputs, runs the merge, and only on success calls `RemoveRun` for each input and `RegisterCompactedRun` for the output, then deletes input run files. On any failure it releases the reserved ID (no input runs freed).
- **Merge loop** is **order-based**: winner = last cursor that has the key (`winner_idx = i`). It does **not** read age/seq inside the loop; the **caller** must pass `input_bucket_ids` in the order that implies “newest wins” (e.g. **oldest first** so the last cursor is newest).
- **Get** and **recency**: `GetBucketsByRecency()` uses the allocator’s `GetRecencyOrder()` (seq-based). Database::Get iterates buckets in that order (newest first) and returns the first value found → age-based reads. Compaction test gets `buckets = GetBucketsByRecency()`, then builds `input_bucket_ids = { older_bucket, newer_bucket }` so compaction merge does newest-wins.

### WAL fix (done)

- **ForceFlush** used to delete the active memtable set after the flush completed. That set is the **new** empty set created for the next phase; deleting it caused the next Put() to call `EnsureActiveMemtableSet()`, which created another set and called `CreateNewWAL()` again → wal-2 instead of reusing wal-1. **Fix**: removed the “clean up active memtable set” block at the end of ForceFlush so the new set (and its WAL) are kept for the next inserts.

### Compaction worker – design (not implemented)

- **Trigger**: Run when `num_live_runs >= N` (e.g. 4–8); optional size-based trigger later. Config: `compaction_check_interval_ms`, `max_runs_before_compaction`, maybe `target_run_count_after_compaction`.
- **Which runs to compact**: Use **age order**. Get `buckets = GetBucketsByRecency()` (newest first); take the **oldest K** (e.g. last K in that list), pass them to CompactRuns as `input_bucket_ids` in **oldest-first** order so “last cursor wins” = newest wins. No explicit leveled or size-tiered policy; just “compact oldest N runs”.
- **Worker**: Single background compaction thread (separate from flush threads). Loop: sleep `compaction_check_interval_ms`; snapshot `GetBucketsByRecency()`; if `buckets.size() < max_runs_before_compaction`, continue; select oldest K buckets; call `CompactRuns(..., bucket_id_allocator_, ...)`; optionally repeat without sleeping if still over threshold. One compaction at a time (e.g. mutex or atomic flag).
- **Concurrency**: Compaction only reads existing SSTs and writes a new run; input files are deleted only after success and allocator update. Get() sees updated recency from allocator. No change to WAL or flush path.

---

*Last Updated: Bucket allocator, compaction, WAL fix, and compaction-worker design documented*

