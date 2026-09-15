# Storage-backend implementation / validation, September 13–14, 2026

Parent objective: checkpoint the accepted Axiom engine, then support both a
prewritten regular file and a raw device without changing TRLMap structure or
routing-memory bounds. The baseline checkpoint is `f24cce9`; the measured V36
engine remains `dbbaa7a8055ff64cedb94e24f1509a47c9eff8e6`. This implementation is
in the canonical `/home/ubuntu/axiom-cpp` worktree. Unrelated Splinter changes
and historical prototypes were not incorporated or discarded.

## Why the earlier test reported a routing failure

No routing algorithm, bit packing, or width guard was changed. The edits in
`src/trl_map.cpp` only redirect persistence operations into the storage boundary.
Temporary diagnostics have been removed.

A newly constructed 262,144-key fixture used four 256 KiB memtables, a 32 MiB
pipeline, a 96 MiB resident cap, K=8, initial BSP=24/lookahead=8, and the 5% FPR
governor. Both directory and prewritten-file modes hit the same existing guard:
level 4 needed BSP 21→22 (one promoted bit), while a live value had width zero.
Each stopped at bound 241,506 and K=23. This establishes that the storage pool
is not necessary to reproduce that tiny-configuration failure; it does not
establish its underlying routing cause or claim to fix it. No guard was relaxed.

Reproducer retained explicitly (not registered as a passing CTest):

```sh
build-storage/test_database_pool --routing-fixture directory
build-storage/test_database_pool --routing-fixture file
```

The tiny database storage fixture uses fixed K, like the existing small scan
fixtures. Separately, the normal 608 MiB pipeline and 5% FPR configuration was
qualified below, including every key and persisted reopen.

## Resolved backend defects found by tests

1. Per-file exclusive data writes would serialize independent scratch
   producers. Aligned disjoint writes now share the gate; validity bits avoid
   gap-zeroing another producer's output. A blocked-write test requires an
   independent write to the same file to complete first.
2. Raw reformat originally cleared only catalog heads. Old epoch/sequence tails
   could be replayed behind a shorter new log. Explicit format now clears both
   complete metadata banks; repeated raw reformat/reopen is a regression test.
3. Raw `flock` could reject immediate child reopen even after a successful
   exclusive block-device open. Raw mode now relies on the kernel `O_EXCL`
   claim; a second owner must fail specifically with `EBUSY`. Regular files
   retain advisory exclusive locks. Raw restart/crash tests pass.
4. The directory wrapper originally discarded native directory-entry type
   caching. Concurrent removal of a temporary compaction file could then turn
   a type query into an exception. The wrapper now retains native entries, and
   the cached-type-after-unlink regression and bottom-epoch recovery pass.
5. Pool shutdown now explicitly propagates its last catalog-sync failure.

## Completed correctness gates

- 15 selected CTests: storage pool, pool database, database scans/coverage/gaps,
  bottom-epoch crash recovery, asynchronous compaction reads, io_uring EINTR,
  WAL serialization/sync, run metadata, streaming journal and descriptor epochs.
  All passed; 10.66 seconds for the final group.
- Two additional streaming compaction crash/recovery CTests: both passed,
  5.68 seconds for the group.
- Raw storage suite on a disposable 128 MiB loop device: concurrent same-file
  writes, sparse/fragmented asynchronous reads, pinned extents, partial ENOSPC,
  automatic retirement drain, zeroed reuse, catalog rollover/crash points,
  reopen and repeated reformat all passed.
- Raw database suite on a disposable 1 GiB loop device: load, full ordered
  scans, updates/compaction, reopen and recovery after unclean exit all passed.
- `git diff --check` and qualification script shell syntax passed.
- The storage suite also passed with AddressSanitizer and
  UndefinedBehaviorSanitizer (`-fsanitize=address,undefined`, leak checking on).

## Normal-routing qualification (not a performance comparison)

Record shape: 8-byte binary keys, 120-byte values. Load 16 clients; reads/scans
96 clients; 608 MiB pipeline; normal adaptive shard policy; FPR target 0.05;
no Axiom page cache. The complete properties are in
`tests/storage_pool_ycsb.properties`, and the repeatable three-phase procedure
is `bench/qualify_storage_pool.sh`.

The fresh 8 GiB prewritten pool on NVMe1 completed:

- 10,000,000 inserts, then 10,000,000 sequential-generator reads, visiting every
  loaded key once. Process exit 0; missing keys/Get errors/decode errors all 0.
- Reopen and 200,000 uniform range scans of 1–100 records: 10,097,124 records
  returned; scan/database/decode errors all 0; exit 0.
- The same pool was then attached as a disposable direct-I/O loop device and
  reopened through `Backend::RawDevice`. All 10,000,000 keys were read again
  with zero missing-key/Get/decode errors and exit 0.

Final pool allocation was 1,541,406,720 bytes, logical bytes 1,519,912,500,
55 logical files, 65,888 bytes of extent-map capacity, and zero retired/pinned
bytes. Extent-map bytes are not total backend RAM. Final routing checks reported
`K_FIELD_DRIFT_LEVELS=0`, `K_FIELD_PENDING_LEVELS=0`, and estimated `FC_NOW=0.037`.
TRLMap allocation/BPE accounting has not been redefined to hide pool metadata.

The file load/read rates were 3.35434M / 451,969 ops/s; raw-loop reopen reads
were 300,099 ops/s. These runs differ in load/reopen state, go through different
I/O stacks, and were correctness tests overlapping other validation work.
They do **not** establish a performance advantage or regression, nor predict
2B behavior. No fresh 2B control or comparator run was launched.

Raw validation used loop devices backed by disposable files, not a real NVMe
device. No real NVMe database, mount configuration, or retained Splinter store
was reformatted. Actual SSD power-failure testing and a full-scale backend
performance comparison remain future qualification, not claims made here.

## Artifacts and cleanup

Accepted test logs, normal-routing qualification logs, sanitizer output, and
the relevant failed-test evidence are preserved under
`bench/results/storage-backends-20260914.G3UmulYZ/` (ignored generated artifacts).
The disposable 128 MiB, 1 GiB and 8 GiB pools were deleted and their loop devices
detached after all tests finished. Those synthetic data can be regenerated;
no real NVMe device was formatted and no comparator store was removed.
The failed tiny-fixture stores under `/tmp/axiom-database-pool.*` and
`/tmp/axiom-pool-test.JK1JbH` were also resolved individually and removed after
their logs were saved (about 6.2 GiB). Their data were synthetic and regenerable.
