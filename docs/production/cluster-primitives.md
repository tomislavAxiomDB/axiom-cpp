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

The rebuild uses four lanes: `ReplayWorkers::kLanes = 4` in
`include/replay_batch.h`, a constant, on a 32-core machine. The other ~14 s of
the reopen is not broken down by the log. Whether the merge step speeds up with
more lanes is not measured; changing the lane count is an engine change and
waits for the author.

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
