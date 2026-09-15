# Prewritten-file and raw-device storage

Axiom can keep its logical files in a host directory (the unchanged default),
in one fixed-capacity prewritten file, or on one exclusively opened Linux block
device. Select the backend through `DatabaseConfig::storage` or the YCSB adapter.
The directory-to-pool change does **not** change the TRLMap representation,
packing, FPR policy, transient routing budget, merge geometry, or scan policy.

## Preparing a pool

Build `axiom-storage` along with the core library:

```sh
cmake --build build-storage --target axiom-storage
# New 8 GiB test pool; refuses an existing pathname.
build-storage/axiom-storage create-file /mnt/bench/axiom.pool 8589934592
```

`create-file` writes the **whole capacity**, not just `fallocate` reservations,
and then installs the pool metadata. Preparation is separate from database
load. The file never grows or shrinks during normal operation. Capacity must
be at least 64 MiB and a multiple of 1 MiB.

Existing-file reformat and raw-device initialization are deliberately separate,
destructive operations. The caller must identify an unused target first:

```sh
build-storage/axiom-storage format-file /mnt/bench/axiom.pool \
    --confirm-destroy=/mnt/bench/axiom.pool
# EXAMPLE ONLY: replace /dev/UNUSED_DEVICE with a verified disposable device.
sudo build-storage/axiom-storage format-raw /dev/UNUSED_DEVICE \
    --confirm-destroy=/dev/UNUSED_DEVICE
# Alternatively, bound the pool to the first 512 GiB of that unused device.
sudo build-storage/axiom-storage format-raw /dev/UNUSED_DEVICE \
    --confirm-destroy=/dev/UNUSED_DEVICE --capacity-bytes=549755813888
```

Confirmation must equal the target's canonical pathname. Raw mode requires a
block device, a logical sector size dividing 4096, and successful `O_EXCL`
block-device ownership (mounted/claimed targets are refused). File mode uses
an exclusive advisory owner lock. Both modes use `O_DIRECT`. Raw format clears
the bounded metadata banks; it does not prewrite the device's data area.
Do not access the same pool concurrently through a file and a loop-device alias.

The optional raw-only `--capacity-bytes` must be at least 64 MiB, a multiple of
1 MiB, and no larger than the physical device. It records a fixed prefix
capacity in the superblock; reopen uses that stored limit without needing the
option again. The allocator never uses bytes beyond the prefix, and formatting
does not resize the device. Omitting the option uses the whole device rounded
down to a MiB boundary. This is not a partition manager: formatting still
overwrites the beginning of the device and requires an unused, disposable
target. No automatic discard/TRIM or whole-device prewrite is performed.

Database open **never formats or truncates the backing target**. It refuses an
unformatted pool or mismatched backend type. It does not automatically migrate
an existing directory database. Keep that database and load a separate pool.

## Using the database

```cpp
axiom::DatabaseConfig config;
config.data_directory = "/logical/axiom-example";
config.storage = {axiom::storage::Backend::PrewrittenFile,
                  "/mnt/bench/axiom.pool"};
// For raw storage: {axiom::storage::Backend::RawDevice, "/dev/UNUSED_DEVICE"}.
axiom::Database db(config);
// Put / Get / Scan are unchanged.
db.Shutdown();
```

In pool mode `data_directory` is a logical namespace, not a directory populated
with host files. The pool stores SSTs, WALs, fences, run metadata, routing logs,
publication/recovery witnesses, and scratch files. Diagnostic output outside
the logical root remains ordinary host files. Logical paths may not overlap
another registered pool root or use `/` as the root.

Unpublished compatibility-metadata files coalesce scalar writes in a bounded
64 KiB aligned buffer before the existing fsync/close/rename publication steps.
For partial-page writes, each open description may retain one already-written
4 KiB tail page; all descriptions/pools together are capped at 1 MiB of payload
(object/allocator overhead is additional). This is write-through, not delayed
writeback, and never serves Get/read requests. Other writers, truncation, and
failed writes invalidate stale copies. Pool stats expose live per-pool payload
as `write_tail_bytes`; aligned disjoint writers remain parallel.

YCSB adds just two properties to an otherwise unchanged configuration:

```text
axiom.storage_backend=file
axiom.storage_path=/mnt/bench/axiom.pool
axiom.dbpath=/logical/axiom-example
```

Use `raw` and a block-device pathname for raw mode. `directory` is the default.
The adapter prints these choices in `AXIOM_CONFIG` and prints pool-space and
extent-map accounting at shutdown. The old CLI's standalone diagnostic/test
commands still default to directories; API/YCSB are the pool entry points.

## Allocation, concurrency, durability

- A 4 KiB superblock describes two alternating catalog banks and a data area
  allocated in 1 MiB units. Each bank is capacity/128, clamped to 4–128 MiB.
  The data area starts at the next MiB boundary after both banks.
- The free-space bitmap is next-fit/word-skipping. Logical inodes map file
  offsets to physical units; a validity bit per 4 KiB page makes recycled,
  unwritten pages read as zero without zero-writing newly allocated extents.
- Aligned disjoint writers to the **same** scratch file remain concurrent.
  Only append, partial-page read-modify-write and truncate need the exclusive
  per-file gate. Short map/catalog locks publish completed writes; no allocator
  or map lock spans data I/O. Unaligned I/O uses at most a 64 KiB bounce buffer.
- Scan batches and the compaction read service translate virtual descriptors
  into physical extents and continue fragmented requests asynchronously, with
  the existing bounded request credits. Reads of unwritten pages are zero-filled.
- Sync captures changed inode records, waits for data durability, writes a
  checksummed catalog frame body and header, then waits for catalog durability.
  These commit barriers serialize; ordinary data reads/writes do not hold the
  commit mutex. Catalog rotation keeps the previous checkpoint intact.
- Retirement is not physical reuse. Reuse requires a committed tombstone AND
  all open descriptions/read pins to be gone. Truncated extents retain the old
  inode's pins. Allocation pressure drains pending durable retirements once
  before reporting `ENOSPC`; live pins and fixed capacity are never bypassed.
- Recovery replays the newest valid checkpoint and complete frame prefix,
  checks bounds/extent overlap, and rotates before appending behind a torn tail.
  Explicit formatting clears both complete banks so old-format tails cannot
  reappear when the epoch counter starts again. `Shutdown()` reports pool sync
  errors explicitly rather than relying on a destructor's best-effort sync.

The pool format is version 2 and is independent of the unchanged database-file
formats. Experimental version-1 pools from development are not migrated.

## Memory and space accounting

`GetStorageStats()` reports physical capacity, usable space, allocated space,
retired/pinned space, logical bytes, file count, extent-map bytes and catalog
commit/checkpoint counts. `allocator_bytes` / `extent_map_bytes` covers the
free bitmap and allocation-vector capacities, **not total backend RAM**.

An allocation record is 40 bytes in memory per reserved 1 MiB unit on this
build (physical unit + 256 page-valid bits, including padding). Vector spare
capacity is included in the metric. Dense/prefix units use 8 bytes in the
catalog; sparse units add 32 bytes. The virtual-descriptor table has 65,536
slots (512 KiB addressable table). Inodes, names, namespace containers, stream
buffers, and transient catalog snapshots are additional RAM and included in
process RSS, not in routing BPE. They do not consume the TRLMap's transient
per-entry budget.

Final partial allocation units create internal slack (at most one MiB minus
one byte per nonempty logical file); retained input-reader pins still create
transient disk space. This backend does not promise to eliminate either.

## Reproducing qualification

```sh
cmake --build build-storage --target test_storage_pool test_database_pool
ctest --test-dir build-storage --output-on-failure -R '^(storage_pool|database_pool)$'
# The storage unit suite requires an empty, explicitly formatted 128 MiB pool.
# EXAMPLE ONLY: first verify that this is an unused, DISPOSABLE block device.
sudo build-storage/axiom-storage format-raw /dev/UNUSED_DEVICE \
    --confirm-destroy=/dev/UNUSED_DEVICE --capacity-bytes=134217728
sudo build-storage/test_storage_pool --formatted-raw /dev/UNUSED_DEVICE
# The independent database fixture needs more space; explicitly prepare 1 GiB.
sudo build-storage/axiom-storage format-raw /dev/UNUSED_DEVICE \
    --confirm-destroy=/dev/UNUSED_DEVICE --capacity-bytes=1073741824
sudo build-storage/test_database_pool --formatted-raw /dev/UNUSED_DEVICE
```

The storage test checks the raw superblock read-only and refuses any formatted
capacity other than 128 MiB before opening the pool. Its catalog-rollover and
exhaustion cases are deliberately sized to that fixture, not a full drive.
The test is destructive to its disposable fixture and reformats it at the end,
explicitly preserving the 128 MiB prefix even on a larger physical device.
It tests blocked-write independence, sparse and fragmented
async reads, namespace replacement, native directory-entry caching, descriptor
pinning, partial writes at `ENOSPC`, retirement drainage, catalog rollover,
reopen, process exit, interrupted catalog commits, and stale-tail rejection.
The database fixture checks all scan records and sampled point values across
load, full overwrite, compaction, reopen, and an unclean child exit.

For normal V36 resource/routing settings, prepare an empty pool of at least
8 GiB, build the canonical YCSB adapter with `BIND_AXIOM=ON`, and run:

```sh
bash bench/qualify_storage_pool.sh build-storage-ycsb/ycsb file \
    /mnt/bench/axiom.pool /logical/axiom-example /mnt/bench/new-qualification-logs
```

This loads 10M keys, verifies every key, reopens and verifies every key again,
then runs 200K scans. It never formats, trims, deletes stores, or changes mounts.
For raw mode, prepare an unused device explicitly and pass `raw` with its path.
These are correctness qualifications, **not** evidence of a 2B-scale speedup
or of production power-failure behavior on a specific SSD.
