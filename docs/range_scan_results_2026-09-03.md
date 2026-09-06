# Range scans: implementation and measured ladder (2026-09-03)

Companion to `range_scan_plan_2026-09-03.md` (design) and
`range_scan_postmortem_2026-09-03.md` (the discarded attempt). Every number
here is MEASURED on this box on 2026-09-03; result directories are listed at
the end. All Workload E runs: 8-byte keys, 120-byte values, 95% scans of
uniform length 1..100 (mean 50.5), 5% inserts, Zipfian starts, 96 threads,
size-tiered Axiom, direct I/O, `/mnt/nvme1`.

## What was built

- `Database::Scan` (`src/database_scan.cpp`): one cursor per published run
  positioned by the in-memory fences, one io_uring submission for every run's
  first page group, refill waves that also prefetch the standby slab of any
  run on its last buffered page, page decoding in place, and a heap merge
  that keeps the newest version per key. Leases and memtable registration
  reuse Get's protocol exactly.
- `Memtable::OrderIndex` (`include/memtable.h`, `src/memtable.cpp`): a
  reader-built, log-structured sorted view over the memtable's existing
  insertion-ordered record log, with an 8-byte key prefix inline beside each
  record id. Built by whichever scan needs it, under a try-lock, incrementally
  (records since the last build), and cached. The write path gains one plain
  release store per Put and nothing else.
- Allocation-free result form `Database::ScanBuffer`; the YCSB adapter's
  `Scan` fills it from a per-thread buffer and reports `[axiom-scan]` with
  items, pages, bytes, runs, memtable work and errors per scan.
- `UringRead::PreadBatch` (`include/uring_read.h`): batch issue and harvest on
  the calling thread's ring, pread fallback, `AXIOM_SCAN_URING=0` arm.
- Adapter governor-settle wait is bounded (`axiom.governor_settle_timeout_ms`,
  default 120000) so a completed benchmark exits.
- `bench/run_ycsb_range_e.sh`: tracked systemd unit, fio brackets, iostat,
  `/usr/bin/time -v`, RSS sampler, correct adapter property names, and a
  RocksDB engine mode with the matrix script's RocksDB treatment.
- Tests: `tests/test_database_scan.cpp` (aligned and unaligned pages,
  straddling records, memtable and run versions, compaction, restart).

## Load: not degraded

| arm | load seconds | records/s | peak RSS |
|---|---:|---:|---:|
| untouched tree 110fac9 (load only, 2 arenas) | 70.03 | 1.428M | 876 MB |
| first 100M E run (16 arenas) | 61.17 | 1.635M | 833 MB |
| final 100M E run (16 arenas) | 67.90 | 1.473M | 1,445 MB (see RSS note) |
| discarded branch, best | 77.62 | 1.288M | 997 MB |
| discarded branch, later | 88.62 | 1.128M | 1,003 MB |

Load is within device variance of the untouched tree (fio brackets differed
by up to 10% between these sessions) and 14 to 30 percent faster than the
discarded branch. This is by construction: no write-path work was added.

## Workload E ladder at 10M records, 500K transactions (96 threads)

Adjacent arms, one binary per pair, same shape. `sched` = scan waves enter
IoScheduler admission; `arenas` = `MALLOC_ARENA_MAX`.

| arm | tx/s | mean / p99 scan latency | kernel CPU s | note |
|---|---:|---:|---:|---|
| first correct build, sched, 2 arenas (200K tx) | 8,492 | 10.5 / 95 ms | 215 | 12,352 tail records/scan |
| + inline prefix index, sched, 2 arenas (200K tx) | 7,902 | 11.2 / 111 ms | 307 | tail 967/scan; scheduler now dominant |
| + one permit per wave, sched, 2 arenas | 11,912 | 6.9 / 62 ms | 792 | learned depth 12, 1.96 ms wait per wave |
| no sched, 2 arenas | 16,582 | 4.0 / 9.0 ms | 861 | 30.5M voluntary context switches |
| no sched, 16 arenas | **73,915** | 0.84 / 1.9 ms | 66 | 190K IOPS |
| sched, 16 arenas | 24,372 | 4.0 / 56 ms | 49 | scheduler alone costs 3x |
| allocation-free buffer, no sched, 2 arenas | 27,896 | 1.7 / 3.9 ms | 482 | YCSB's own strings remain |
| + tail partial-sort and release, no sched, 16 arenas | **124,059** | 0.77 / 1.57 ms | 30 | RSS peak 1.36 GB (burst still materialised) |
| RocksDB 10M, 200K tx (earlier session) | 37,425 | 0.43 / 1.8 ms | | leveled |
| discarded branch, best 10M probe | 8,650 | 1.9 / 3.7 ms | | |

Two root causes, both measured rather than inferred:

1. IoScheduler admission per read from one thread deadlocks at depth one and,
   per wave, learned a productive depth of 12 while 664K waves waited 1,300 s
   in aggregate (1.96 ms each) against 174 us of device service. Scan waves
   now bypass admission by default; `AXIOM_SCAN_IO_SCHED=1` restores it.
   Whether scans should re-enter the scheduler under compaction pressure is
   the author's policy decision.
2. glibc pinned to two arenas serialised 96 allocating threads: 861 s of
   kernel time and 30.5M voluntary context switches in a 34 s run. Axiom's
   own per-scan allocations are gone (`ScanBuffer`); YCSB's result vectors
   and strings remain and every engine pays them. The E launcher now uses 16
   arenas; the 100M run showed no RSS penalty from that setting.

## Workload E at 100M records, 10M transactions (96 threads)

| metric | RocksDB | Axiom first run | Axiom final run | discarded branch best |
|---|---:|---:|---:|---:|
| throughput | **82,430 tx/s** | 67,847 | 60,285 | 9,955 |
| mean / p99 / p99.9 latency | 1.22 / 2.39 / 3.50 ms | 1.45 / 4.18 / 11.3 | 1.66 / 3.68 / 5.39 | 8.16 / 16.7 / 19.0 |
| visible runs per scan | ~4 files | 6.58 | 7.42 | 6 to 8 |
| pages per scan | | 10.73 | 12.11 | ~27 |
| bytes per scan | 22 KB | 44.0 KB | 49.6 KB | 112 KB |
| device during scans | 459K IOPS, 1.82 GB/s | 585K IOPS, 2.72 GB/s | 601K IOPS, 2.71 GB/s | ~0.9 GiB/s |
| load | 103.8 s, 963K/s | 61.2 s, 1.635M/s | 67.9 s, 1.473M/s | 77.6 s, 1.288M/s |
| peak RSS | 1,025 MB | 833 MB | 1,445 MB (note) | 997 MB |
| errors | 0 | 0 | 0 | 0 |

Reading: both engines run at the device's read ceiling (fio QD128 raw 4 KiB
read ceiling is about 556K IOPS on this device). Throughput is therefore set
by bytes per scan, and bytes per scan is set by how many runs a scan must
touch: one page group per visible run, because a fence can name a run's page
but cannot prove the run holds nothing in the range. Axiom's two runs prove
the law internally: 13 percent more bytes per scan (7.42 versus 6.58 runs)
cost 11 percent of throughput at identical device rates. RocksDB's leveled
layout overlaps about four files and reads 1.8 to 2.3x fewer bytes per scan,
which is the whole of its 18 to 27 percent advantage here. Axiom loads 1.5
to 1.7x faster and, in the first run, used 19 percent less memory.

Against the starting point: 6.1 to 6.8x the discarded branch's throughput,
4.9 to 5.6x lower mean latency, 2.3 to 2.5x fewer bytes per scan, no load
regression, zero errors.

### Bounded-tail binary at 100M (`axiom-e-100m-final2.*`)

65,777 tx/s whole-run, **~77K tx/s steady from 40 s to 140 s**, mean 1.52
ms, p99 8.99 ms (the tail is the start-up ramp), 6.45 runs / 10.75 pages /
44.0 KB per scan, device 568K IOPS and 2.64 GB/s, load 67.7 s at 1.477M/s,
**peak RSS 887 MB** with 16 MB of malloc in use at that peak, zero errors.
Steady state is within 7 percent of RocksDB's 82.4K. The first 30 s ran at
18K, 14K, then 51K tx/s: the one-time build of the ordered index over the
memtables the load left behind. Its bulk path carved blocks with a pass over
all remaining entries per block (quadratic on a whole unindexed shard); it is
now built block by block in index order, and the rerun is recorded below.

### Block-wise index build at 100M (`axiom-e-100m-final3.*`), the current binary

The start-up ramp is gone: 58K tx/s in the first 10 s (was 18K), whole-run
57,630 tx/s, mean 1.74 ms, p99 3.92 ms, p99.9 5.84 ms, load 64.1 s at
1.560M/s, peak RSS 808 MB, zero errors. The whole-run average is lower than
final2 for the reason every 100M difference has had: this layout left 7.64
visible runs per scan against 6.45, so 12.6 pages and 51.6 KB per scan
against 10.75 and 44.0 KB, at the same saturated device (601K IOPS, 2.70
GB/s). Within the run, the plateau moved from 65K to 54.5K tx/s at second 70
when the visible run count changed. Bytes per scan is the whole story at the
device ceiling, and bytes per scan is the run count.

Per-run summary of the three current-binary 100M runs:

| run | runs/scan | KB/scan | steady tx/s | whole-run tx/s | p99 | peak RSS |
|---|---:|---:|---:|---:|---:|---:|
| first (arena16) | 6.58 | 44.0 | ~70K | 67,847 | 4.18 ms | 833 MB |
| final2 (bounded tail) | 6.45 | 44.0 | ~77K | 65,777 | 8.99 ms (ramp) | 887 MB |
| final3 (block build) | 7.64 | 51.6 | 54.5K to 65K | 57,630 | 3.92 ms | 808 MB |
| RocksDB | ~4 files | 22 | ~82K | 82,430 | 2.39 ms | 1,025 MB |

### Prefetch gate at 100M (`axiom-e-100m-prefetchgate.*`), the current binary

A pages-decoded counter was added beside pages-read, and standby prefetch
for a run now fires only when that run's expected remaining contribution
(records still wanted times its share of resident pages) is at least half a
page. Result: **96,696 tx/s whole-run, 107.8K tx/s steady** (every 10 s
interval from 30 s to 100 s), mean 1.03 ms, p99 5.37 ms (start-up), 5.36
runs / 7.56 pages read / 7.27 pages decoded / 31.0 KB per scan, 1.53 waves
per scan, device 538K IOPS and 2.71 GB/s, load 61.4 s at 1.628M/s, peak RSS
912 MB, zero errors. RocksDB on the same shape: 82,430 tx/s.

Attribution, since this run also drew a lighter layout: pages read per run
fell from 1.67 (final2) and 1.65 (final3) to 1.41, i.e. the gate removed
about 15 percent of bytes per run; wasted pages fell from about 3 per scan
to 0.29. The run count (5.36 versus 6.45 and 7.64) contributed the rest.
Both effects act through the same law: at the device ceiling, throughput is
the inverse of bytes per scan.

| run | runs/scan | pages/run | KB/scan | steady tx/s | whole-run tx/s |
|---|---:|---:|---:|---:|---:|
| final2 | 6.45 | 1.67 | 44.0 | ~77K | 65,777 |
| final3 | 7.64 | 1.65 | 51.6 | 54.5K to 65K | 57,630 |
| prefetch gate | 5.36 | 1.41 | 31.0 | **107.8K** | **96,696** |
| RocksDB | ~4 files | | 22 | ~82K | 82,430 |

### Bounded-tail binary at 10M (`axiom-e-smoke-10m-boundedtail.*`)

110,180 tx/s whole-run (4.5 s of scans), mean 896 us, **peak RSS 686 MB**
(was 1.36 GB), zero errors.

## RSS note (final 100M run)

The final run's 1,445 MB peak versus 833 MB was traced through the memory
ledger to glibc non-main arenas rising from 31 MB to 714 MB the moment scans
began and staying flat. Cause: per-thread tail buffers in the scan workspace
retained the capacity of the one-time burst that the first scans after a load
see (whole shards not yet indexed, ~47K matching entries per shard, 12 bytes
each); the first run showed the same retention at 245 MB with 4-byte entries.
Fixed by selecting only the `limit` smallest tail entries (partial sort) and
releasing any tail buffer that grew beyond 4,096 entries after the scan. The
10M confirmation run is recorded below when complete.

## What moves Axiom past the tiering tax

All software costs measured here are now below the device: the memtable side
is 217 cursors and 4 to 13 tail records per scan, kernel time is 20 percent
of CPU, and the disk is saturated. Reading fewer pages per scan is the only
remaining lever, and each option is a design decision rather than a tuning:

1. A bounded page cache. The working agreement defers it until saturation is
   demonstrated; it now is, in every 100M Workload E arm. Zipfian starts
   revisit the same pages, so a small cache attacks exactly the repeated
   reads.
2. Run pruning by range membership (a per-run range filter). Costs per-item
   memory; author's call.
3. Fewer visible runs at scan time, i.e. a geometry with lower run count in
   the upper tiers when scans matter.

At 1B and beyond the run count roughly doubles with geometric deepening, so
the tiering tax on scans grows while RocksDB's leveled overlap stays near
flat. That is the number the 1B run will measure.

## Open items

- `trl_governor_freeze` is flaky independent of this work (passes 6 of 8
  standalone; failed on the untouched tree's first gate) on its progressive
  segment-reclaim timing assertion.
- Scheduler policy for scan reads, and the arena count for scan-heavy runs
  versus the load-phase RSS reasoning behind `MALLOC_ARENA_MAX=2`.
- RocksDB 100M run used 16 load threads (the matrix script's RocksDB
  treatment) and 96 run threads; Axiom used 96 for both.

## Result directories (`/mnt/nvme1`)

- `axiom-baseline-load-110fac9.20260903T164202Z.ddumAM` (untouched tree load)
- `axiom-e-smoke-10m-phase1.20260903T180425Z.RW1VIx` .. `phase3`,
  `axiom-e-smoke-10m-nosched.*`, `axiom-e-smoke-10m-nosched-arena16.*`,
  `axiom-e-smoke-10m-sched-arena16.*`, `axiom-e-smoke-10m-scanbuf-arena2.*`,
  `axiom-e-smoke-10m-tailfix.*`
- `axiom-e-100m-nosched-arena16.20260903T185656Z.H5oUZM` (Axiom first 100M)
- `axiom-e-100m-final.20260903T191849Z.lCM375` (Axiom final 100M)
- `axiom-rocks-e-100m.*` (RocksDB 100M)

## 1B Workload E (2026-09-04): 1B x 128 B, 100M transactions, 96 threads

Same binary as the 100M final (683443b), launcher `bench/run_ycsb_range_e.sh` with
`LimitNOFILE=1048576` (the first 1B attempt failed every scan with EMFILE at 2,351 SSTs
against the default 1,024 descriptors; the fix is uncommitted). Serial: RocksDB
first (`/mnt/nvme1/axiom-rocks-e-1b.20260904T155626Z.V6FJ0i`), Axiom after
(`/mnt/nvme1/axiom-e-1b.20260904T164302Z.rGYD5w`). Zero errors in both.

| | Axiom | RocksDB |
|---|---|---|
| Load time / rate | 687.7 s / 1.454M rec/s | 1,055 s / 948K rec/s |
| Run throughput (whole run) | 48,792 tx/s | 64,166 tx/s |
| Scan mean / p99 / p99.9 / max | 2.06 / 5.11 / 7.39 / 78.5 ms | 1.57 / 3.14 / 4.95 / 16.1 ms |
| Peak RSS (whole process) | 2.16 GB (1.88 GB run phase) | 3.33 GB |
| Device during run | 600K r/s, 2.52 GB/s, 4.3 KB/read, r_await 0.74 ms, 100% util | 454K r/s, 1.78 GB/s, 4.0 KB/read, r_await 0.18 ms |
| Reads per scan (device) | 13.9 | 7.1 |
| Bytes per scan | 56.9 KB | 28.4 KB |
| Files on disk at end | 2,229 SSTs / 144 GB | 1,298 SSTs / ~150 GB |
| CPU (user+sys, load+run) | 37,415 s | 35,716 s |

Axiom `[axiom-scan]`: pages_per_scan 13.90, pages_decoded 13.68, waves 2.34,
runs_per_scan 11.51, items 50.50 (memtable 0.03), memtable_cursors_per_scan 245,
tail_records 0.52, index_builds 12.8M.

Axiom is at the fio device ceiling for the entire run phase; RocksDB is not
(r_await 0.18 ms, 454K IOPS), so RocksDB's limit is CPU/software while Axiom's is
bytes per scan. Timeline: minute 1 at ~25K tx/s while two leftover load merges wrote
0.9-1.3 GB/s onto the saturated device; minutes 2-12 steady at 55.7K tx/s with 10 runs;
then each of three memtable flushes (Workload E's 5% inserts) added one visible run and
stepped throughput down (51K, 47K, 43.5K) because no merge fired to absorb them. RSS
sawtooth 1.47-1.78 GB is the active memtable fill/flush; scan-side allocations grew
~10 MB over the run.

### Where the run count comes from (tier attribution)

Final layout (bucket = one sorted run partitioned into non-overlapping SSTs; a scan
reads about one page per run):

| Tier | Runs live at end | Run size | Share of the 11.5 runs/scan |
|---|---|---|---|
| L0 (flushes during run phase) | 5 (buckets 19-23) | 0.02-0.24 GB | ~1.5-2 avg (13-17%) |
| L1 (8 flushes merged) | 1 (bucket 59) | 0.9 GB | 1 (9%) |
| L2 (8 L1 runs merged) | 8 (buckets 35, 52-58) | 7.4-9.3 GB | 8 (70%) |
| L3 bottom | 1 (bucket 50) | 72 GB | 1 (9%) |

L2 sat at exactly its trigger K=8 for the whole run phase: the load left it one run
short of a cascade, the minute-1 merge of L1 filled it, and 4.75M inserts cannot
produce another L1 run to trigger the L2->L3 cascade. This is the size-tiered
steady state by design (`RunsPerMergeForTier`: merge fires only when a tier is FULL,
runs <= K invariant), so a read-heavy phase after a load runs at the worst-case
run count. RocksDB's leveled tree (L0 empty, L4-L7 = 4 runs) reads 7.1 blocks/scan of
which ~3 are index blocks (meta_direct_nocache), i.e. RocksDB pays 1.75 reads per
run vs Axiom's 1.21, but has 2.9x fewer runs.

Pages beyond runs (13.9 vs 11.5): the 72 GB bottom holds 48% of keys, so a 50-record
scan takes ~24 records (3 KB) from it and straddles a 4 KB page ~75% of the time; the
eight L2 runs add ~0.1 straddles each; standby prefetch ~0.8. Larger pages would trade
IOPS for bytes on a device saturated on both.

Levers (author decisions, none implemented):
1. Idle-time merge settle: lower the effective trigger when the flush queue has been
   empty for N s (e.g. merge at >= K/2). Would have collapsed L2 into L3 in ~100 s of
   the run phase and taken runs/scan from 11.5 to ~4-5, i.e. ~90-100K tx/s at the
   device ceiling. Costs nothing on ingest rate; costs bounded early-merge WA in mixed
   workloads. Compatible with the runs <= K invariant.
2. K=4 for the tiers between L0 and the bottom (k_general): expected runs/scan
   ~13 -> ~9 in steady state; WA grows from log_8 to log_4 tiers (roughly 4 -> 6); also
   saves one TRLMap value bit per entry at those tiers. Load-rate cost must be measured
   (load device writes peaked 0.9-1.3 GB/s of 2.7).
3. Memtable/L0: only ~2 runs of 11.5; not worth memory.
4. Read-side skipping of non-contributing small runs would need per-run key filters
   (memory scaling with items) -- rejected under the standing rule.

Follow-ups: bound FdCache descriptors in code; the 245 memtable cursors per scan are
free while device-bound but become CPU once run count drops.

### k_general=4 arm (2026-09-04), same binary, same launcher, `-p axiom.k_general=4`

Result dir `/mnt/nvme1/axiom-e-1b-k4.20260904T174442Z.ZJwt4k`. Tree grew 8,4,4,2,1 ->
8,4,4,4,2,1 (one tier deeper than the k=8 tree's 8,8,8,4,2,1).

| | k=8 baseline | k_general=4 |
|---|---|---|
| Load | 687.7 s / 1.454M rec/s | 763.5 s / 1.310M rec/s (+11% time) |
| Load stalls (10 s bins < 0.8M/s) | ~60 s | ~110 s, two 30-50 s cascades |
| Run throughput | 48,792 tx/s | 53,082 tx/s (+8.8%) |
| Scan mean / p99 / p99.9 | 2.06 / 5.11 / 7.39 ms | 1.89 / 4.23 / 5.58 ms |
| Steady windows (before/after run-phase flushes) | 55.7K -> 51K -> 47K -> 43.5K | 62.6K -> 56.6K -> 51.8K -> 47.8K |
| pages / decoded / bytes / runs per scan | 13.90 / 13.68 / 56.9 KB / 11.51 | 13.19 / 12.86 / 54.0 KB / 10.73 |
| Device | 600K r/s, 2.52 GB/s | 601K r/s, 2.60 GB/s |
| Peak RSS | 2.16 GB | 2.17 GB |
| Errors | 0 | 0 |

Verdict: a wash (+9% scans for +11% load). Narrowing K bought ~0.8 runs/scan because
the tree gained a tier and the load stopped with the newest K=4 tier full (layout at
run start: L0 2, T1 4, T2 1, T3 2, T4 1, bottom 1 = 11 runs vs baseline 10-15). The
late step-downs are identical in both: each run-phase memtable flush (~1.8M records)
adds an L0 run that never merges because a generation needs 8 flushes (~14M inserts)
and Workload E supplies 4.75M. Not adopted. Points at an age/idle-triggered fold
(author's TTL idea) rather than K.

## SplinterDB, 100M Workload E (2026-09-04)

Adapter `third_party/YCSB-cpp/splinterdb` had no Scan; implemented on
`splinterdb_iterator_init(greater_than_or_equal)` with the adapter's field
encoding. Vendored library patched with a 4-line `disable_scan_prefetch`
config flag: range iterators otherwise read ahead >= 2 extents (256 KB) per
compacted branch regardless of `prefetch_budget`, and the first arm read
640 KB per 50-record scan. Compaction read-ahead is untouched. SplinterDB's
compile-time MAX_THREADS is 64 shared with its background workers, so client
threads are 20-48, not the 96 the other engines used. Cache is its buffer
pool and holds trunk and index pages; 1 GB = the other engines' RSS at 100M.

| Arm | Threads / normal bg / memtable bg | Store | Load | Scans | Mean / p99 | Reads per scan | RSS |
|---|---|---|---|---|---|---|---|
| 1: as previously used, read-ahead on, file grows | 48 / 6 / 2 | 160 GB, grown | 689 s, 145K/s | ~6.3K tx/s (stopped at 360 s) | 7.9 ms / 19 ms | 16 at 40 KB = 640 KB | 1.31 GB |
| 2: header thread guidance, read-ahead off, file grows | 20 / 32 / 2 | 160 GB, grown | ~157K/s (stopped in load) | | | | |
| 3: + data file pre-written | 20 / 32 / 2 | 96 GB pre-written | 33.9 s, 2.95M/s | 59,587 tx/s | 0.35 / 1.36 ms | 5.9 at 4 KB | 1.32 GB |
| 4: client-heavy thread split | 40 / 16 / 2 | 96 GB pre-written | 57.4 s, 1.74M/s | 88,686 tx/s | 0.47 / 1.52 ms | 5.6 at 4 KB | 1.30 GB |
| 5: tight store, 1.5x data | 20 / 32 / 2 | 20 GB pre-written | 36.7 s, 2.72M/s | 58,701 tx/s | 0.35 / 1.38 ms | ~5.9 | 1.23 GB |

Load bottleneck (arms 1-2): SplinterDB fallocates only its first 128 KiB extent
and grows the file by extending O_DIRECT writes; XFS takes the inode lock
exclusively for those, and 84 of 285 thread samples sat in xfs_ilock /
inode_dio_wait. 10M x 128 B, 20 threads: as-is 165K/s, fallocated 325K/s,
fully pre-written 4.6M/s. The launcher now pre-writes the store (default on,
`RANGE_E_SPLINTER_PREWRITE`). This is how SplinterDB is meant to be deployed
(fixed-size store / raw device), so arms 3-5 are the fair ones. Axiom's load
was sampled the same way: zero xfs_ilock samples (one writer per SST file);
its load waits are its own pacing (hrtimer_nanosleep) and flush handoffs.

Space: arm 1's file reached 64 GB for 12.8 GB of data because the extent
allocator's clock hand sweeps the configured capacity before reusing freed
extents; arm 5 at 20 GB completed with zero "Out of Space" messages, so live
footprint is <= 1.5x. `reclaim_threshold` is a dead knob in this vendored tree.

Side finding: arm 1 showed the device sustaining 4.07 GB/s at 40 KB reads
vs 2.6 GB/s at 4 KB, i.e. large-extent reads buy ~1.6x more bytes/s on top of
the IOPS saving (relevant to the interleaved-tier layout discussion).

100M three-way (best arms): Axiom 96,696 tx/s @ 96 thr, 1.03 ms, 7.56 reads,
0.91 GB; RocksDB 82,430 @ 96 thr, 1.22 ms, 7.1 reads, 1.03 GB; SplinterDB
88,686 @ 40 thr, 0.47 ms, 5.6 reads, 1.30 GB. SplinterDB is not device-bound
in arm 4 (499K IOPS, r_await 0.16 ms); it is bound by the thread cap.

## SplinterDB, 1B Workload E (2026-09-04): deadlocked

Config: 40 clients / 16 normal / 2 memtable workers, cache 2 GB (Axiom's 1B
peak RSS), store 256 GB pre-written (91 s), scan read-ahead off. Result dir
`/mnt/nvme1/axiom-splinter-e-1b.20260904T211323Z.X5fqnd`.

Load: 629.6 s, 1.588M rec/s (Axiom 687.7 s, RocksDB 1,055 s), 1.55-1.9M/s
throughout with no cascade stalls (16 workers compact continuously; device
writes 0.8-1.8 GB/s). RSS 2.44 -> 2.69 GB.

Scan phase: 51.6K tx/s steady for 85 s, 0.81 ms mean, p99 2.5 ms, 569K
reads/s at 4 KB = 11.0 reads per scan (5.6 at 100M), device 100% busy. At 1B
its scan working set no longer fits the 2 GB cache and it is IOPS-bound like
Axiom (12.3 reads/scan, 48.8K) while RocksDB (7.1 reads, 64.2K) is not.

Then it deadlocked: 0 ops and 0 device I/O for 80+ s with 32 cores spinning.
gdb backtraces (hang-backtraces.txt in the result dir): 39 threads spin in
clockcache_get_read on cache entry 25108, flagged CC_WRITELOCKED, reached from
btree_lookup_node_async in the range/lookup path; thread 5 holds a write lock
and is in clockcache_get_write(entry 19571) via btree_split_child_leaf <-
btree_insert, waiting for readers of 19571 to drain; ~20 threads in condvar
waits. A lock-order inversion between leaf split and async lookup inside the
vendored SplinterDB. Not reproduced at 100M (five arms, one with the same
config). Whether the disable_scan_prefetch patch (which only zeroes the
range iterator's read-ahead lookahead) affects lock ordering is not ruled out;
a repeat with read-ahead on would separate that.

### SplinterDB cache-to-data ratio (100M, 40/16/2, read-ahead off)

| Cache | Cache / data | Scans | Mean | Reads per scan | RSS |
|---|---|---|---|---|---|
| 1 GB | 8% | 88,686 tx/s | 0.47 ms | 5.6 | 1.30 GB |
| 256 MB | 2% | 48,266 tx/s | 0.87 ms | 10.7 | 0.43 GB |
| 2 GB at 1B (1.6%) | 1.6% | 51.6K tx/s | 0.81 ms | 11.0 | 2.69 GB |

Reads per scan track the cache-to-data ratio, not the absolute cache: at ~2%
SplinterDB reads as many pages per scan as Axiom does with no cache at all.
Result dir `/mnt/nvme1/axiom-splinter-e-100m-cache256.20260904T213132Z.JKm0zT`.

### SplinterDB cache floor (100M, 40 clients / 16 normal / 2 memtable workers)

The cache is the only path between the engine and the disk (memtable flush,
branch packing, compaction, filters and every read all pin cache pages), it is
allocated once at open, and it cannot grow. Below a floor the engine does not
slow down, it deadlocks:

| Cache | Outcome |
|---|---|
| 64 MB | deadlocked during load at 1.85M records |
| 128 MB | deadlocked during load at 23.3M records; 57 threads in clockcache_move_hand / clockcache_get_free_page / clockcache_try_evict: the eviction sweep finds no unpinned page |
| 256 MB | load and 10M-op E completed (48.3K tx/s, 10.7 reads/scan) |
| 1 GB | completed (88.7K tx/s zipfian; 54.8K tx/s / 9.6 reads per scan with uniform scan starts) |

Uniform vs zipfian at 1 GB shows ~40% of SplinterDB's zipfian scan edge at
100M was hot-page hits in the buffer pool; Axiom and RocksDB (meta_direct_nocache)
cache no data. The 1B hang at 2 GB (85 s into E on a freshly loaded store) has
the same clock-cache signature. Result dirs: axiom-splinter-e-100m-cache64.*,
-cache128.* (hang-backtraces.txt), -cache256.*, -uniform.*.

### SplinterDB 1B cache floor, scan phase on a settled store (in progress)

Method: load 1B once with a 4 GB cache (base store, 607.6 s at 1.646M rec/s,
peak RSS 4.93 GB), then reopen it with a candidate cache and run 30M Workload E
operations (40 clients / 16 normal / 2 memtable workers, read-ahead off). PASS =
YCSB finishes; HANG = ops counter frozen 150 s (gdb stacks captured, run stopped
via the tracked stop script). Driver: `bench/splinter_cache_floor_probe.sh`.

| Cache | Result | Throughput | Mean / p99 scan | Reads per scan | Peak RSS |
|---|---|---|---|---|---|
| 2,560 MB | PASS (30M ops, 536 s) | 55,920 tx/s | 0.75 / 2.31 ms (max 384 ms) | 10.0 | 2.84 GB |
| 2,048 MB | HANG after 25.1M ops (~500 s) | ~53K until the wedge | 0.79 / 2.40 ms | | |

The 2,048 MB hang has the same signature as the first 1B hang (39 threads in
clockcache_get_read on a write-locked entry from btree_lookup_node_async), so the
freshly-loaded store was not required; a passing 30M-op probe is therefore a
weak guarantee for a 100M-op run. Fixed overhead above the cache in the run
phase: 0.28-0.34 GB.

Also observed: after the hung process at 2,048 MB was stopped (SIGTERM via the
tracked stop script), the store could no longer be opened
("Failed to mount existing SplinterDB instance: Invalid argument", exit 134),
despite use_log=true. The base store had to be reloaded, and the bisection now
probes a per-probe XFS reflink clone of a pristine base so a hang cannot poison
later probes.

Bisection result (2026-09-04 23:40Z, pristine base
`/mnt/nvme1/axiom-splinter-1b-base2.20260904T225953Z.OjFVqB/db`, reflink clone per
probe, driver `bench/splinter_cache_floor_probe.sh`):

| Cache | Result | Throughput | Mean / p99 scan | Reads per scan | Peak RSS |
|---|---|---|---|---|---|
| 2,560 MB | PASS | 55,920 tx/s | 0.75 / 2.31 ms | 10.0 | 2.84 GB |
| 2,304 MB | PASS | 50,620 tx/s | 0.83 / 2.83 ms | 10.5 | 2.58 GB |
| 2,176 MB | PASS | 49,764 tx/s | 0.84 / 2.85 ms | 10.7 | 2.45 GB |
| 2,048 MB | HANG at 25.1M ops | | | | |

Floor for a 30M-op Workload E run phase at 1B with 40/16/2 threads: cache
between 2,048 and 2,176 MB, i.e. about 2.45 GB of process memory, 1.7% of the
128 GB dataset. At that floor SplinterDB scans at 49.8K tx/s with 10.7 reads per
scan; Axiom at 2.16 GB peak RSS scans at 48.8K with 12.3 reads per scan and no
cache. Lower bound only: 2,048 MB survived 25M operations before wedging.

Load at the floor cache (2,176 MB, 40/16/2, 256 GB store), 2026-09-05: 1B records in
629.4 s at 1.589M rec/s (4 GB cache: 591.9-607.6 s), no stall, peak RSS 2.61 GiB (2,736,200 kB)
(`/mnt/nvme1/axiom-splinter-1b-load-c2176.20260905T210809Z.1D23VX`). Memory above
the cache, measured from /proc/<pid>/smaps: fixed 0.31 GB (256 MB extent refcount
table = 4 B per 4 KB page of the declared 256 GB store, 34 MB cache entry table,
12 MB pin/thread refcounts) plus load-only compaction scratch that grows from
~0.1 GiB early to ~0.18 GiB late (3 MB blocks per worker). Run phase: 2.45 GiB peak.
UNITS: RSS figures in this section are GiB = kB/1048576 (the probe scripts' convention);
earlier sections quoted time -v kB divided by 1e6. Axiom 1B peak 2,155,760 kB = 2.06 GiB;
RocksDB 1B 3,333,236 kB = 3.18 GiB.

SplinterDB memory-parity summary at 1B (peak RSS, 40 client threads):
| | load peak | run peak | E scans |
|---|---|---|---|
| SplinterDB, cache 2,176 MiB (floor) | 2.61 GiB | 2.45 GiB | 49.8K tx/s, 10.7 reads/scan |
| Axiom, no cache, 96 threads | 2.06 GiB | ~1.8 GiB | 48.8K tx/s, 12.3 reads/scan |
Note: bench/sample_process_rss.sh was not executable, so the launcher's 250 ms RSS
sampler never ran in these sessions; peaks come from /usr/bin/time -v. Fixed 2026-09-05.

## Axiom page cache (2026-09-05)

`include/page_cache.h`: fixed-budget, 64-shard, CLOCK-evicted cache of 4 KiB
SSTable pages, consulted by Get (ReadBucketPage) and Scan (ReadScanPages,
all-or-nothing per page group), populated from successful device reads, keyed
by (bucket fd-cache incarnation, sstable id, page offset) = the FdCache's file
identity plus offset, dropped by incarnation at bucket retirement. Copy-in /
copy-out under a shard mutex; no pins. Off by default
(`DatabaseConfig::page_cache_bytes = 0`; adapter `axiom.page_cache_bytes`;
launcher `RANGE_E_AXIOM_PAGE_CACHE_MB`). Compaction reads bypass it. It is a
comparison instrument: engines that cache data (SplinterDB) were measured
serving ~40% of their zipfian scan edge from the buffer pool; this lets Axiom
be compared at equal memory with and without data caching.

10M smoke, 256 MiB cache (20% of data), 96 threads: 178,914 tx/s (no cache at
10M: ~110K), hit rate 0.60, 2.24 of 5.04 pages/scan from cache, peak RSS 795 MB.
Tests: test_database_scan runs every model check with a 16 MiB cache across
flush / compaction / reopen and asserts hits > 0 (546-66,813 hits per case).

Reopen cost at 1B (2026-09-05): reopening the 1B store for a run-only phase
rebuilt the TRLMap from the .trl witnesses single-threaded (one core at 100%,
6.2 GB of .trl read in the first minutes, then CPU-bound insertion); after
620 s RSS had reached 482 MB of the ~1.2 GiB map and no scan had started. The
run was abandoned in favour of load+run in one process. Relevant to any
campaign that reuses an Axiom store across run phases: at 1B the reopen costs
more than the load (668 s). RocksDB and SplinterDB reopen in seconds.

1B, 512 MiB cache, load+run (`/mnt/nvme1/axiom-e-1b-cache512-v2.20260905T230802Z.PZQuUg`):
load 657.3 s at 1.521M rec/s (cache idle during load). The load ended with the
tree at its worst legal shape: L0 7 flush runs, T1 full at 8, T2 7, T3 1,
bottom 1 = 24 runs (the uncached baseline's run phase saw 10-15). Early scan
phase: 35.1K tx/s at 601K device reads/s = 17.1 device reads per scan against
~29 expected uncached for 24 runs (1.21 pages per run), i.e. the cache is
absorbing roughly 40% of page reads, but the layout makes whole-run throughput
incomparable with the uncached run; the L0 generation completes after ~1 more
run-phase flush and cascades T1->T2->T3, so the run is bimodal. Compare on
pages served from cache per scan ([axiom-scan] cache_pages_per_scan) and on
matched-layout windows, not on the whole-run mean.

## Idle fold (2026-09-05)

`DatabaseConfig::fold_idle_ms` (adapter `axiom.fold_idle_ms`, launcher
`RANGE_E_AXIOM_FOLD_IDLE_MS`; 0 = off, default). Demand-driven merging leaves a
tier resting at any run count up to K until an upstream arrival forces it, so a
read-heavy phase after a load runs at whatever shape the load stopped in
(measured 2026-09-05: 24 live runs after one 1B load vs 10-15 after an adjacent
one; 2.4x in Workload E). When the write path has been idle for fold_idle_ms (no
flush published, no merge committed, flush queue empty, nothing in flight, no L0
generation ready) the scheduler adds fold candidates: tiers 1..(bottom-3) with
>= fold_min_runs (default 2) complete runs merge ALL of them into the next tier
as one output, partial cohort allowed. L0 keeps its generation rule (a partial
generation cannot be merged without retiring the routing level a later slot
still needs) and the penultimate tier keeps the bottom-fold/deepening rules.
Implementation: `IdleFoldEligible()`, `NoteWriteActivity()` at flush completion
and merge commit, `Cand::fold` in TryCompactOneTier, two relaxed claim checks;
`RunsPerTier()` and `IdleFolds()` exposed; the adapter prints `[axiom-tiers]`.
Test `tests/test_idle_fold.cpp`: builds a 4-tier tree with 2 runs resting in
tier 1, waits idle, asserts a fold fired and live runs fell (2 -> 1), then
model-checks scans before, after, and after reopen. Suite: 43/43.

### 1B Workload E, idle fold on (fold_idle_ms=3000), cache off (2026-09-06)

`/mnt/nvme1/axiom-e-1b-fold.20260905T234349Z.5yyPK6`. Load 679.2 s at 1.472M rec/s,
zero folds during the load (write path never idle). Scan phase started at
18 runs (L0 4, T1 5, T2 7, T3 1, bottom 1). Three idle folds fired in the
first ~6 minutes of the run phase: T2 7->1 (53 GB), T1 5->1 (5 GB), T3 2->1
(61 GB, 164 s), taking the layout to 8 runs (L0 5, T2 1, T4 1, bottom 1).
While folds ran, scans dropped to 14-21K tx/s (device shared with 1 GB/s of
merge writes and the route-build reads). After the last fold: 73.9-75.2K tx/s
steady at 600K device reads/s = 8.1 reads per scan, no cache, 96 threads.
Cumulative at the 630 s stop: 46.6K tx/s (folds inside the measured window).
Per-minute: 21.5, 17.1, 14.2, 48.3, 36.0, 26.3, 75.2, 73.9, 73.9, 73.9K/s.
Uncached baseline (same binary lineage, 10-15 runs): 48.8K; RocksDB 1B: 64.2K.
The folds would have been free had they run before the scan phase: the
adapter's settle window (governor only) does not wait for them. Stopped by the
author at 630 s to start the fold + cache arm.

### 1B Workload E, idle fold + 512 MiB page cache (2026-09-06)

`/mnt/nvme1/axiom-e-1b-fold-cache512.20260906T000721Z.COGBcN`. 1B records,
100M transactions, 96 threads, fold_idle_ms=3000, page_cache_bytes=512 MiB.

| | Value |
|---|---|
| Load | 663.8 s at 1.506M rec/s (no folds during the load) |
| Run, whole 100M | **114,371 tx/s** (874 s), folds inside the window |
| Scan mean / p90 / p99 / p99.9 | 0.84 / 1.50 / 3.81 / 9.35 ms |
| Per minute | 29, 60, 118, 121, 116, 114, 110, 109, 170, 138, 150, 130, 156, 146 K/s |
| Folds | 3 (T2 7->1, T1 3->1, T3 2->1) in the first ~2.5 min of the run phase |
| Layout | 18 runs at run start -> 9 after folds -> 4 after the L0 generation merged (~min 9) -> 6 at end (run-phase flushes) |
| Pages per scan | 9.38 read, 3.84 from cache, 5.5 from the device (avg over the run) |
| Cache | hit rate 0.47, 364M hits, 526M inserts, 29K drops at retirements |
| Device, run phase | 480K reads/s average; below the 600K ceiling from minute 9 on |
| Peak RSS | 2.24 GiB (2,345,800 kB) |
| Errors | 0 |

Steady windows: 114-121K tx/s on 9 runs (4.7 device reads/scan), 141-170K on 4
runs (2.6-3.3 device reads/scan, device at 380-490K reads/s, process at 30
cores: CPU-bound, the first Axiom scan regime below the device ceiling).

1B Workload E summary, all at 96 threads unless noted:
| Configuration | tx/s | dev reads/scan | peak RSS |
|---|---|---|---|
| Axiom, 2026-09-04 (no fold, no cache) | 48.8K | 12.3 | 2.06 GiB |
| RocksDB | 64.2K | 7.1 | 3.18 GiB |
| SplinterDB, floor cache, 40 thr | 49.8K | 10.7 | 2.45 GiB |
| Axiom, fold (steady, 8 runs) | 73.9K | 8.1 | ~2.0 GiB |
| Axiom, fold + 512 MiB cache, whole run | 114.4K | 5.5 | 2.24 GiB |
| Axiom, fold + cache, steady on 4 runs | 141-170K | 2.6-3.3 | 2.24 GiB |

### Scan CPU: memtable cursor consolidation (2026-09-06)

perf on the 30-core phase of the fold+cache 1B run (12 s, 499 Hz): Database::Scan
self + memcmp 55% (27% memtable order-index probing: 245 cursors/scan for 0.03
records and 61M index rebuilds over 100M scans; 13% fence page search), kernel
19% (io_uring), malloc/free 7%. Fix (reader side only; Put path untouched):
`kOrderBuildMinRecords=8` (skip rebuilds below 8 unindexed records per shard,
the linear tail filter covers them), per-shard consolidation into one run when
the index holds <= 65,536 entries (sentinel level 0xFF), and
`MemtableSet::MergedOrder()`: one merged cursor per immutable set (16 B per
record, bounded by the memtable budget), with per-shard fallback while a build
is in progress or the set is still writable.

10M Workload E, 96 threads, 256 MiB cache, like-for-like:
| | before | after |
|---|---|---|
| tx/s | 178,914 | 252,292 |
| mean / p99 scan | 0.51 / 1.65 ms | 0.35 / 0.96 ms |
| memtable cursors per scan | 316 | 51 |
| index builds per 1M scans | 1.0M | 90K |
| peak RSS | 795 MB | 853 MB |
Tests: 43/43 (test_database_scan model-checks memtable/flushed/mixed phases).

1B fold + 512 MiB cache with the consolidated memtable index
(`/mnt/nvme1/axiom-e-1b-fold-cache512-memidx.20260906T005322Z.MiP4PP`):
load 664.7 s at 1.504M rec/s (write path unchanged); run 111,763 tx/s whole
(894.7 s), mean 0.89 / p99 3.75 ms; memtable cursors per scan 52.8 (was 244.6),
index builds 2.8M (was 61M), tail records 112; cache hit rate 0.46, 4.47 of
10.84 pages per scan from cache; peak RSS 2.31 GiB (2,420,800 kB, +70 MB for
the merged set indices); zero errors. Per minute: 32, 68, 146, 130, 130, 130,
116, 116, 116, 112, 105, 105, 104, 185K. The whole-run mean is BELOW the
previous run's 114.4K only because this load's L0 generation completed at
minute 14 instead of minute 9, so 12 minutes ran on 8-10 runs (device-bound at
600K reads/s) and one on 4 runs. Like-for-like by phase: 9 runs 130K vs
114-121K before; 4 runs 158-188K at 24-26 cores vs 141-170K at 30 cores. The
device-bound phases do not move with CPU work, as expected; the CPU-bound phase
gained ~12-25%. Remaining CPU: fence page search ~13%, io_uring ~19%, malloc
~7%. Remaining structural item: L0's partial generation (4-7 flush runs) cannot
fold, so the tree sits at 8-10 runs until the 8th run-phase flush lands.

### Idle L0 close (2026-09-06)

`DatabaseConfig::fold_l0_min_runs` (default 4; adapter `axiom.fold_l0_min_runs`).
With the idle fold active and the write path quiet, an OPEN L0 generation
holding >= fold_l0_min_runs logical slots is completed by sealing the non-empty
active set (ForceFlush-style: lock, drain writer slots, enqueue) with
`MemtableSet::L0SpanOverride = k_l0 - slot`, so its flush covers the remaining
slots; `next_l0_set_ordinal_` is bumped to the next generation boundary so the
successor set opens generation+1 at slot 0; the ordinary L0 merge then promotes
the generation. No routing level is retired early: the generation's level is
retired by the same merge that always retired it, once every logical slot is
covered. An empty active set leaves the generation open (nothing to flush).
`Database::TryCloseL0GenerationIdle()`, called first in TryCompactOneTier when
IdleFoldEligible(). Test: test_idle_fold leaves 2 flushed runs + 500 unflushed
records in an open generation, goes idle, and asserts L0 drains to 0 runs
with the model intact and after reopen. Suite 43/43.

### 1B Workload E: idle fold + idle L0 close + 512 MiB cache (2026-09-06)

`/mnt/nvme1/axiom-e-1b-fold-l0close-cache512-v2.20260906T075040Z.nwsFLm` (the
first attempt died of ENOSPC at 621M records; every earlier store's db dir was
deleted with the author's approval and the launcher now refuses to start below
400 GB free).

| | Value |
|---|---|
| Load | 655.5 s at 1.526M rec/s (no folds/closes during the load) |
| Run, whole 100M | **155,850 tx/s** (641.6 s), folds inside the window |
| Scan mean / p90 / p99 / p99.9 | 0.62 / 1.07 / 3.74 / 9.26 ms |
| Per minute | 36, 66, 168, 167, 166, 167, 220, 216, 215, 193 K/s |
| Folds / closes | 3 idle folds (T2 8->1 at run start, T3 2->1, T1 2->1), 1 idle L0 close (generation 139, 4 slots filled, sealed slot 4 span 4) |
| Layout | 28 runs at run start -> 6 by minute 3 -> 3 at minute 6.5 -> 6 at end (run-phase flushes) |
| Pages per scan | 7.29 read, 2.97 from cache (hit rate 0.48), device 474K reads/s avg |
| Steady windows | 6 runs: 166-168K tx/s; 3 runs: 208-220K tx/s at 27-28 cores, 2.1 device reads/scan |
| Peak RSS | 2.46 GiB (2,582,016 kB) |
| Errors | 0 |

1B Workload E, whole-run history (same binary lineage, same workload, 96 threads):
| Configuration | tx/s | mean | peak RSS |
|---|---|---|---|
| Axiom 2026-09-04, no fold, no cache | 48,792 | 2.06 ms | 2.06 GiB |
| RocksDB | 64,166 | 1.57 ms | 3.18 GiB |
| SplinterDB, floor cache, 40 thr | 49,764 | 0.84 ms | 2.45 GiB |
| Axiom, fold + cache | 114,371 | 0.84 ms | 2.24 GiB |
| Axiom, fold + cache + memtable index | 111,763 | 0.89 ms | 2.31 GiB |
| Axiom, fold + L0 close + cache + memtable index | **155,850** | **0.62 ms** | 2.46 GiB |
Remaining: the first two minutes pay for ~120 GB of folds under the scans (settle
wait does not cover folds); on 3 runs the process is at 27-28 cores with the
device at 440-470K reads/s, so CPU (fence search ~13%, io_uring ~19%, malloc
~7%) and client concurrency are the next limits.

## 1B fold + L0 close + memtable index, NO page cache (2026-09-06): run invalidated, reader bug found and fixed

Result dir `/mnt/nvme1/axiom-e-1b-fold-l0close-nocache.20260906T153838Z.FUcV2D`
(`RANGE_E_AXIOM_PAGE_CACHE_MB=0`, `fold_idle_ms=3000`, memtable index on). Load
662.4 s at 1.510M rec/s, no folds or closes during the load, 20-24 live runs at
the end, peak RSS 2.05 GiB. Same binary lineage as the 155,850 tx/s cached run.

**Run phase before the incident (0-430 s, valid):**

| Minute | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|
| tx/s | 26.7K | 24.1K | 26.2K | 19.8K | 16.9K | 56.5K | 20.3K |
| live runs | 15 | 15 | 10 | 10 | 10 -> 6 | 6 | 7 |

Folds: T2 7->1 (144 s, ran under the scans from run start), T1 4->1 (151 s) and
T3 2->1 (~380 s, the two 447M-key runs) concurrently from 160 s. Uncached, a scan
costs one device page per live run (17 device reads/scan at 15 runs, 6.5 at 7),
and while a fold is writing (1.0-1.6 GB/s) or contending for the device the scan
rate halves again. This arm is the uncached lower bound for this layout timing;
the fold-only arm's 73.9K steady on 8 runs came after its folds finished.

**Why the folds crawled (measured, not fixed yet).** `/proc/<tid>/wchan` showed 23
of the 24 `axiom-route` workers in `xfs_ilock` at every sample, all on ONE file:
`bucket-40-bottom-epoch-c0.route`, the 3.9 GB route scratch file, opened
`O_CREAT|O_TRUNC|O_DIRECT` and grown by concurrent direct writes. XFS serialises
extent allocation on the inode lock, the same bug that capped SplinterDB's load
at 145K/s until its store was pre-written. The T2 fold's partitions spent
74-88% of their loop in `routeio` waits with route lanes "zero-active" 90% of
the time (`route-epoch bottleneck ... zero-active=116.25s` of 128.6 s). The
extent capacity is known at open (`extent-capacity=61924` x 64 KiB = the 3.9 GB
observed), so the file can be pre-sized and pre-written like the SplinterDB
store. Open item.

**The incident (run 430 s = 15:58:22 UTC): 1,164,094 `[scan] read failure on
leased run` lines in 110 s, on every live bucket including brand-new L0 runs,
at arbitrary valid pages; 4,332 `entry-page-header` failures = garbage page
bytes. Run stopped at 620 s; results invalid.** Root cause, established from the
run log, `/proc`, and a reproduction:

1. At 15:58:1x I attached gdb to the live process to sample eight client threads.
   94 of the 96 client threads were blocked in `io_uring_enter(GETEVENTS)`
   (wchan `io_cqring_wait`); a ptrace attach makes that syscall return `-EINTR`,
   and the kernel does not restart it.
2. `UringRead::PreadBatch` treated the `-EINTR` from `io_uring_wait_cqe` as
   fatal and returned with the group's completions still queued. Every later
   batch on that thread harvested one stale completion (whose index landed on
   one of its own requests) and left one of its own behind, so one request per
   wave failed for the rest of the run and page bytes landed in the wrong slab.
   `UringRead::Pread` (Get path) had the same hole. Zero failures were logged in
   every 10 s interval before the attach; the burst starts in the interval
   containing it. The earlier 1B runs (0 failures) were never attached to.
3. Reproduction: `tests/test_uring_eintr.cpp` runs 8 scan threads against a
   model and storms them with SIGUSR1 (handler without SA_RESTART) for 3 s.
   Unfixed reader: 364,087 of 372,200 scans bad during the storm and 247,929 of
   252,929 bad AFTER it (permanent poisoning). Fixed reader: 0 bad of 638,421
   during 89,064 signals and 0 of 423,459 after.

Fix (`include/uring_read.h`): waits retry `-EINTR`/`-EAGAIN`; every SQE's
user_data carries the issuing batch's generation and is checked on harvest (a
foreign completion is fatal, never silently delivered); a batch never returns
before all of its completions are consumed; a refused submit resets the ring
(nothing in flight at that point by construction) and serves the group with
`pread`. Same for `Pread`.

Rule adopted: no ptrace attach (gdb/strace) to a live benchmark; passive
observation only (`/proc`, iostat, the run's own logs).

## I/O scheduler depth unit (2026-09-06): `AXIOM_IO_SCHED_MODE`, scan class, A/B ladder

Question from the author: the wave path bypasses admission because admission cost
74K -> 24K tx/s at 10M; do Gets, which are still admitted one 4 KiB read at a
time, pay the same? And can scans re-enter the scheduler as whole units with
their own class so they can push back on compaction I/O?

Mechanism, all flag-gated, defaults unchanged (`include/io_account.h`):

| Flag | Effect |
|---|---|
| `AXIOM_IO_SCHED_MODE=ops` (default) | one admitted operation = one unit of issue depth (every result before this date) |
| `AXIOM_IO_SCHED_MODE=units` | an operation occupies as many depth units as device requests it issues; an operation wider than the limit is admitted on an idle device; the depth controller samples the grant that filled the limit as far as the width allows and steps exploration to the next width boundary (a 6-wide wave under a limit of 7 is the sample for 7, and the next probe after 12 is 18, not 13) |
| `AXIOM_IO_SCHED_MODE=off` | `Acquire` returns an invalid ticket without the mutex: no admission at all (the control arm) |
| `AXIOM_SCAN_IO_SCHED=1` | scan waves enter admission as ONE operation of the new class `scan-rd` (`IoAccount::kScanRead`), charged as `issue.size()` requests; without it (default) waves bypass admission and are accounted under `scan-rd` |

`test_io_scheduler_units` covers fixed-depth packing (3+1 fits in 4, a third
waits, a 16-wide op is admitted when idle), ops-mode indifference to width, the
off mode, and adaptive learning with 6-wide operations (the first cut stalled
at depth 1 because it probed 2..7 one at a time and every probe measured the
same single wave in flight; fixed by the width-boundary step and by rating
against the measured depth instead of the nominal limit). Suite 47/47.
`trl_governor_freeze` failed 4/4 at 16:1x (segment not reclaimed within its
window) and passed at 16:44 with no TRLMap change in between: timing-flaky,
untouched.

Ladder: `bench/run_io_sched_ab.sh`, 10M records, 96 threads, one binary,
adjacent arms, fio-bracketed by the launcher, summary in `<AB_OUT>/summary.tsv`.

### Ladder results (10M records, 96 threads, one binary, adjacent arms, 2026-09-06 16:44-17:02Z)

Summary: `/mnt/nvme1/axiom-io-sched-ab.20260906T164437Z/summary.tsv`. C = 5M Gets,
E = 2M transactions (95% scans of 1-100 records). No page cache, no idle fold.

| Arm | Admission | ops/s | mean | p99 | learned depth | runs at run phase | pages/scan | kernel time |
|---|---|---|---|---|---|---|---|---|
| C-ops | on, 1 op = 1 depth unit | 251,049 | 0.38 ms | 1.09 ms | 90 ops | | | 79.7 s |
| C-off | none | **449,475** | 0.21 ms | 2.39 ms | | | | 35.8 s |
| E-bypass | scan waves bypass (2026-09-03 default) | **154,481** | 0.64 ms | 1.34 ms | | 3 (2,1) | 5.10 | 57.5 s |
| E-units | wave = N requests | 50,224 | 2.00 ms | 19.0 ms | 280 requests | 4 (3,1) | 6.21 | 104.3 s |
| E-ops | wave = 1 op | 82,964 | 1.21 ms | 19.6 ms | 91 ops | 3 (2,1) | 5.07 | 97.7 s |

Wave queueing under admission: E-units 2.78M grants waited 2,495 s total (0.90 ms
each) against 1,067 s of service; E-ops 2.53M grants waited 1,301 s (0.51 ms) against
763 s. Load phases: 4.17 s admitted vs 2.89 s off on C (flush/compaction writes are
admitted too). E-units sat on a 4-run layout, E-ops and E-bypass on 3; that explains
at most a fifth of E-units' gap and none of E-ops'.

Conclusions: (1) Gets pay 44% of their throughput to admission; the learned depth of
90 was the mutex convoy's ceiling, not the drive's. (2) Charging waves in device
requests fixed the controller's currency (280 requests instead of 12 waves) and did
not matter: the admission path itself is the cost. (3) The tail is the one thing
admission bought (Get p99 1.09 vs 2.39 ms). Redesign written up in
`docs/io_scheduler_redesign_2026-09-06.md` and implemented as `AXIOM_IO_SCHED_MODE=latency`
(new default): foreground never waits, background yields to a latency-steered budget
with a floor. Legacy engine selectable as `legacy-ops` / `legacy-units`; `off` unchanged.
`test_io_scheduler_latency` (foreground never blocks behind a full budget; throttle,
release, floor, idle open; 96+8-thread soak) passes.

### Latency engine verification, 100M (2026-09-06 17:09-17:30Z, one binary, adjacent, fio-bracketed)

`AXIOM_IO_SCHED_MODE=latency` (new default) vs `off`. C = 20M Gets, E = 10M
transactions; no cache, no fold (fold-under-load is the 1B pair below).

| Arm | ops/s | mean | p99 | load | layout | engine counters |
|---|---|---|---|---|---|---|
| C-latency | 448,338 | 0.213 ms | 0.64 ms | 62.1 s | 2,1,1,1 | base 84 us, 825 throttles / 2,040 releases, bg waited 124 s over 45K acquisitions |
| C-off | 449,235 | 0.213 ms | 0.67 ms | 59.0 s | 1,1,1,1 | |
| E-latency | 92,275 | 1.08 ms | 5.37 ms | 59.3 s | 3,1,1,1 (6 runs) | base 524 us, 125 throttles / 297 releases, 4 idle opens |
| E-off | 76,583 | 1.31 ms | 3.10 ms | 61.4 s | 5,1,1,1 (8 runs) | |

Foreground under the latency engine equals no-admission on throughput and mean
(C within 0.2%); the E difference is layout (6 vs 8 runs), not the engine. Load
times 62.1/59.0/59.3/61.4 s across on/off/on/off: the 3 s seen on the C pair is
inside the spread. Versus the legacy engine on the same box: Gets 251K -> 448K.
Author asked for the load-cost question to be settled at 1B; that pair (E, 1B,
100M tx, fold 3000 ms, cache 512 MiB, latency then off) launched 17:30Z.

### 1B Workload E pair (2026-09-06 17:30-18:35Z): latency engine vs no admission

1B x 128 B, 100M tx, 96 threads, fold 3000 ms, L0 close, memtable index, page
cache 512 MiB, same binary, adjacent, fio-bracketed. Result dirs
`/mnt/nvme1/axiom-iosched-E-latency.20260906T173051Z.lBvOal` and
`/mnt/nvme1/axiom-iosched-E-off.20260906T18*`.

| | latency engine | admission off |
|---|---|---|
| tx/s whole run | 151,318 | **158,469** |
| scan mean / p99 | 0.64 / 3.35 ms | 0.61 / 3.13 ms |
| load | 694.4 s (1.44M/s) | 634.5 s (1.58M/s) |
| tier 2 fold body (7 runs, 447M keys) | 111 s | 65 s |
| tier 3 fold body (2 big runs) | 82 s | 61 s |
| final layout | 0,1,1,0,1,1 (4 runs), 5.15 runs/scan | 0,1,1,0,1,1 (4 runs), 4.82 runs/scan |
| peak RSS | 2.32 GiB | 2.63 GiB |
| per minute | 55,61,123,172,208,193,179,178,178,163,150K | 40,98,176,208,200,186,178,178,173,156K |
| engine counters | base 231 us, target 347, 1,205 throttles / 2,902 releases, bg waited 2,815 s over 785K acquisitions | |

Reference (legacy engine, same config, 2026-09-06 07:50Z): 155,850 tx/s, 0.62 ms, load 655.5 s.

Conclusions. (1) The load cost is real: +9.4% with WAL latency steering the budget
(merges under the load 517 s of body vs 474; extra dips in the cascade minutes).
Fixed in code: only reads steer (`IoScheduler::Steers`); WAL stays foreground and
unadmitted. Not yet re-measured at 1B. (2) Protecting scans from folds cost more
than it bought: the engine won minute 1 (55K vs 40K) and lost minutes 2-4 because
throttled folds took twice as long and the tree stayed wide. On this drive a fold
at full speed under 96 scanning threads finishes in ~1 min. (3) The fold
starvation in the no-cache run (144 s / 380 s) was the LEGACY scheduler admitting
compaction I/O (plus the scratch-file inode lock), not scans: with no admission the
same folds took 65 s / 61 s. Recommendation to the author: default to no admission
(keep accounting), keep the latency engine behind its flag for slower devices,
delete the legacy engine.

### 1B Workload E, NO cache, fold + L0 close + memtable index, admission off (2026-09-06 18:21-18:56Z)

Result dir `/mnt/nvme1/axiom-iosched-E-off.20260906T182106Z.TFYQSD`
(`AXIOM_IO_SCHED_MODE=off`, fold 3000 ms, cache 0, 100M tx, 96 threads). The
valid replacement for the run invalidated by the debugger attach.

| | Value |
|---|---|
| Load | 640.2 s at 1.562M rec/s (cached off arm: 634.5 s; latency engine: 694.4 s) |
| Run, whole 100M | **82,376 tx/s** (1,213.9 s) |
| Scan mean / p99 | 1.21 / 6.73 ms |
| Per minute | 26, 23, 20, 20, 23, 32, 59, 63, 156, 130, 130, 129, 110, 110, 110, 104, 96, 96, 95, 95 K/s |
| Folds / closes | idle-l0-close (gen 138), fold T1 8->1, fold T2 8->1 (300 s body), fold T3 2->1 (100 s), idle-l0-close (gen 139), fold T1 2->1 |
| Layout | wide at run start -> 3 runs (0,0,1,0,1,1) at end; 5.27 runs and 7.46 pages per scan whole-run |
| Device | 453K reads/s avg over the run; 545-587K (ceiling) from minute 9 on |
| Peak RSS | 2.06 GiB |
| Errors | 0 |

Reading. Minutes 1-8 (20-63K/s) are the fold under the scans: the T2 fold's
second partition took 211 s with 7 of 24 route workers in `xfs_ilock` on the
growing route scratch file (first partition 55 s), and the drive itself served
only 121K reads/s at 0.95 ms for ~2 min after the eight inputs were freed.
Minutes 9-20 are the uncached steady state: 156K on 3 runs, decaying to 95K as
run-phase flushes add L0 runs, device-capped at 585K reads/s the whole way.
Whole-run history, uncached: baseline 48,792 -> fold-only 73.9K steady (legacy
engine) -> **82,376 whole-run / 95-156K steady** here; RocksDB 64,166. Cached
same config: 158,469.

Two levers remain, both measured here, neither touching the TRLMap or the tiering:
(1) pre-size/pre-write the route scratch file (partition 55 s vs 211 s is the
inode lock); (2) continuation waves in uncached scans are single reads issued
serially (queue depth ~150 for 96 threads with ~10 runs = 1.5 reads outstanding
per thread while the drive idles at 250K/s), so a deeper per-cursor prefetch
would cut scan latency on wide layouts.
