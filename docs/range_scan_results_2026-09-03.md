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
