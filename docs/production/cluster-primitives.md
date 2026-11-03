# Cluster primitives: restart cost, range export, range size estimates

Status: 2026-11-03, branch `feat/cluster-primitives-20261103`. First pieces for
running Axiom as one instance per node holding many key ranges
(`docs/deployment_platform_plan.md`, ENG-P2, ENG-P3, ENG-P6). Measurements on
the benchmark machine (32 cores, NVMe); one run each, no confidence interval.

## 1. Where reopen time goes (ENG-P6)

From the index-build r4 arm's own log (`/mnt/nvme1/axiom-index-build.20261030/
representative-axiom-r4/run.stderr`), a reopen of the ~1.1B-row relational
database: 101.33 s in total. Rebuilding the in-memory routing map from the
runs' routing witnesses took 87.55 s of it (86%):

| Step | Seconds |
|---|---|
| Validate 5,559 run files | 9.51 |
| Read 2,944,242,025 routing records | 10.01 |
| Sort | 15.66 |
| Merge into the map | 51.75 |
| Trim | 0.62 |

The rebuild used four lanes: `ReplayWorkers::kLanes = 4` in
`include/replay_batch.h`, a constant, on a 32-core machine. The other ~14 s of
the reopen is not broken down by the log.

**Change:** replay uses one lane per hardware thread, derived at open (the
author: "the rebuild needs to use as many threads as there are cores"); per-lane
bookkeeping is sized from that count. Each file reader keeps the established 1 MiB input span and
its decoder; the replay workspace ceiling, unchanged, limits how many readers
run (9 validation and 6 input readers at the default 637 MB loan). Sort, merge
and trim use every lane. The workspace ceiling and batch size are identical:
`workspace-ceiling=762534208 batch-records=43097633` in both arms below.

Reopen A/B on one database (`bench/reopen_bench.cpp`; 1B keys, 100-byte values,
default Options, WAL off; loaded once in 405.6 s, 133.5 GB; reopened alternately;
every reopen replayed the same 1,979 files and 1,000,000,000 routes):

| Reopen | Open | Validate | Read | Sort | Merge | Trim |
|---|---|---|---|---|---|---|
| 4 lanes, 1st | 22.80 s | 2.68 s | 2.80 s | 5.19 s | 11.05 s | 0.20 s |
| 32 lanes, 1st | 8.21 s | 1.17 s | 2.15 s | 1.62 s | 2.28 s | 0.13 s |
| 4 lanes, 2nd | 22.71 s | 2.68 s | 2.80 s | 5.02 s | 11.13 s | 0.21 s |
| 32 lanes, 2nd | 8.01 s | 1.17 s | 1.94 s | 1.62 s | 2.28 s | 0.12 s |

Open time dropped from 22.7–22.8 s to 8.0–8.2 s (−64%). The r4 database
(2.94B routes) was not reopened with the change.

## 2. Range export (ENG-P3)

`DB::ExportRange(family, begin, end, directory, options, info)` writes the
visible keys of `[begin, end)`, as of one snapshot (the caller's or one taken by
the call), into a new `SstFileWriter` bundle. `IngestExternalFile` on another
database imports it; `DeleteRange` then drops the range from the source.

- Reads only: writers and compaction continue during the export.
- Only live values are written, never tombstones: the destination range must
  be empty or deleted first.
- The bundle names the family it will be ingested into
  (`ExportRangeOptions::destination_family_id`); ingest rejects a mismatch.
- TTL families return NotSupported.
- Test: `tests/test_range_export.cpp` (`range_export`): data on disk and in
  memory, changes after the snapshot excluded, a destination family with a
  different id, source delete, destination reopen and the rejections.

Timing (`bench/range_move_bench.cpp`; default Options, WAL off, 16-byte keys,
100-byte values, directory storage on `/mnt/nvme1`):

| Keys | Load (writes) | Export | Ingest | Count destination | Source DeleteRange |
|---|---|---|---|---|---|
| 1M | 0.57 s (1.74M keys/s) | 1.15 s (871k keys/s) | 0.81 s (1.23M keys/s) | 0.92 s | 0.001 s |
| 100M (12.9 GB bundle) | 33.8 s (2.96M keys/s) | 135.6 s (737k keys/s) | 182.2 s (549k keys/s) | 86.3 s | 0.039 s |

Peak RSS 1.6 GB for the 100M run. Moving a range as files is today slower than
writing the same keys: export runs at ~95 MB/s and ingest at ~71 MB/s, against
2.96M keys/s for the load. Neither path has been profiled. `IngestExternalFile`
also pauses writers and takes a family-wide range lock for the import, which a
range move on a live node cannot do; changing that is an engine change for the
author.

### Ingest speed (11-03)

A CPU profile of the 100M ingest showed 91% of samples on one thread: ~47% in
routing-entry insertion and ~17% in per-record validation. Two changes:

- **Route batches.** `PutHashBatch` rebuilds every routing chunk a batch
  touches once; ingest fed it 4,096 hashes at a time, so the same chunks were
  rebuilt over and over. Batches now span the run's witness files, bounded at
  1M hashes (8 MiB). 20M-key sweep: 34.0 s at 4,096, 11.8 s at 1M, 11.5 s at 8M.
- **Parallel validation.** Each SST file of the bundle is validated on its own
  thread with the same per-record checks (family, sequence, type, order, TTL,
  page location, witness hash); a file's reader starts at the file's fixed
  16,384-page slot and owns the records starting in it; key order across files
  is checked from each file's first and last key.

100M keys, same bench: ingest **186.3 s → 19.96 s (5.01M keys/s)**, now faster
than writing the same keys (2.84M keys/s).

### Export speed (11-03)

Export ran on one thread: an iterator merging the runs feeding one bundle
writer (141.4 s for 100M keys). Now:

- `SstFileWriter::WriteParallel` writes one bundle from several ordered,
  disjoint sources at once. Each lane writes its own block of SST ids through
  the flush range writer; afterwards the lanes' metadata is stitched with the
  same code parallel flush uses (`StitchFlushRangeLanes`, moved out of
  `parallel_flush.cpp` unchanged) and the lane files are renamed to dense ids.
  `Write` is the one-lane case.
- `ExportRange` uses one lane per 64 MiB (one SST) of data on disk, up to the
  hardware thread count. Split keys are inter-chunk separators of all runs,
  chosen so each lane gets an equal share of `ApproximateDiskBytes`; the first
  version took them from one run and left one lane with nearly all the work
  (93.2 s; one lane thread had 12,682 perf samples, the other 31 about 700).
- Ingest validation compares fence pages with the reader's slot page
  (`GetLastRecordSlotPage`): a stitched run has short SSTs mid-run, where the
  dense physical page differs from the fixed 16,384-page slot numbering.

100M keys: export **141.4 s → 29.3 s (3.42M keys/s)**; ingest 19.9 s. A whole
range move (export + ingest) takes about 49 s, from 317.8 s this morning.

## 3. Range size estimates (ENG-P2)

`DB::GetApproximateSize(family, begin, end, &bytes)` reports the record pages
between begin and end in every published run: from each run's candidate page
for begin up to end's candidate page, counting only pages inside chunk data
regions (a run's page numbers span its files with unused gaps between them).

- In-memory page indexes and chunk lists only: no I/O and no memory that grows
  with the data.
- Page granular, like RocksDB's offset-based estimate: a range inside one 4 KiB
  page, or below every key, reports 0.
- Counts older versions not yet merged away; memtable contents are not counted.
- Test fixture (20,000 records, 207 bytes each, incompressible values): whole
  family 4,304,896 B against 4,140,000 B written and 4,488,729 B exported; half
  the keys 2,154,496 B (50.0%).

## 4. WAL recovery refused valid logs after short page padding (fixed 11-03)

Found by the whole-suite sanitizer run (`relational_layer` crash recovery). An
fsync point zero-pads the WAL to the next 4 KiB boundary, which can be 1–7 bytes
away. The reader recognised padding by testing 8 bytes for zero; with less than
8 bytes left in the page that test reached the next frame's magic, so it parsed
padding as a frame header, failed its checksum, found a later valid frame and
refused recovery as corruption. The evidence log (`wal-17.wal`) had a frame
ending at byte 176,124 and the next frame at 176,128. Expected incidence: about
7 in 4,096 fsync points leave such padding; any crash after one made the
database unopenable. The reader now tests zeros only up to the page boundary (a
frame's first byte, its magic, is never zero). Regression test
`SmallPagePadding` (`tests/test_wal_durability.cpp`) fails on the old reader with
the same error and passes with the fix. Present on main.
