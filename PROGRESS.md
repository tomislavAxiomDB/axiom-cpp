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
│   └── wal.h               # WAL class definition
├── src/
│   ├── database.cpp        # Database implementation
│   ├── flush.cpp           # FlushMemtables implementation
│   ├── memtable.cpp        # Memtable and MemtableSet implementation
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

---

*Last Updated: Current session - WAL metadata management implementation*

