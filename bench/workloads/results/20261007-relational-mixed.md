# Sustained relational comparison, 2026-10-07

Both full arms passed load, updated-state and clean-reopen validation. With the established production profiles unchanged, Axiom sustained **18,419 committed transactions/s versus RocksDB 9,654/s (1.908×)** over the 30-minute measurement interval. The earlier required-staging pacing collapse did not recur. StockLevel latency, overall p99 latency, shutdown and reopen still favor RocksDB. This is functionality and performance evidence, not crash-durability qualification.

## Workload and acceptance

Packet: `/mnt/nvme1/axiom-relational-mixed-progress.20261007.194650`. The tracked user service `axiom-ycsb-eval-relational-mixed-progress-194650.service` ran from 19:47:29Z to 21:27:38Z, exited zero, and is inactive with MainPID zero. Both native processes and telemetry samplers drained; raw-device permissions were restored to root:disk 0660. `comparison.json`, both native validators and both filesystem calibrations passed. The earlier stopped `mixed185142` attempt remains diagnostic-only.

The initial population is **999,561,142 entries: 941,901,142 table/queue rows plus 57,660,000 secondary-index entries**. There are 1,922 warehouses, 10 districts per warehouse, 3,000 customers and initial orders per district, 100,000 items, and 10 lines per order. Nonempty values contain 128 bytes; index and NewOrder queue values are empty. StockLevel examines the last 20 orders with threshold 20.

Both engines use one pool of **16 continuous callers**, attempted transaction weights NewOrder/Payment/OrderStatus/Delivery/StockLevel = **45/43/4/4/4**, seed 20261007, **600 seconds warmup plus 1,800 seconds measurement**, and one-second cumulative sampling. There is no restart, flush or reset at the interval boundary. Throughput counts committed transactions across the whole system. Latencies include conflicts and are measured around complete attempts; p99 values are histogram upper bounds. This is TPC-C-style, not a compliant TPC-C result; Delivery services one district.

Updated-state and reopen checks verify exact committed order/payment counters and sample 10,000 relations. They do not scan all billion entries or every production History row. Complete history/model checks passed in the bounded qualifications. A faster closed-loop arm commits more work and grows a different history; these are matched workload definitions, not identical ending database states.

## Aggregate results

| Interval | Axiom commits | RocksDB commits | Axiom commits/s | RocksDB commits/s | Ratio |
|---|---:|---:|---:|---:|---:|
| Warmup, 10 min | 11,737,034 | 6,435,168 | 19,561.540 | 10,725.184 | 1.8239× |
| Measurement, 30 min | 33,154,844 | 17,377,688 | 18,419.281 | 9,654.128 | 1.9079× |
| Both intervals, 40 min | 44,891,878 | 23,812,856 | 18,704.888 | 9,921.910 | 1.8852× |

| Measurement | Axiom | RocksDB |
|---|---:|---:|
| Attempts | 33,179,626 | 17,392,125 |
| Conflicts | 24,782 | 14,437 |
| Logical record reads | 671,235,664 | 351,885,413 |
| Attempted record writes | 432,608,171 | 226,799,530 |
| Records scanned | 268,118,485 | 140,562,830 |

Initial load: Axiom **2,714,805.145 entries/s** (368.189s); RocksDB **1,856,978.016/s** (538.273s), ratio **1.4619×**. Load and transaction rates count different work.

## Latency and slow windows

Per-type rates in a fixed mixed workload largely track the total-throughput ratio. The following complete-attempt latencies expose individual service costs instead.

| Measurement transaction | Axiom mean ms | RocksDB mean ms | Axiom p99 upper ms | RocksDB p99 upper ms |
|---|---:|---:|---:|---:|
| new-order | 0.666 | 2.523 | 1.999 | 7.340 |
| payment | 0.247 | 0.295 | 0.967 | 1.049 |
| order-status | 1.526 | 1.770 | 4.588 | 4.981 |
| delivery | 1.559 | 1.940 | 4.588 | 5.243 |
| stock-level | 8.455 | 6.117 | 33.030 | 29.884 |
| All types | 0.868 | 1.656 | 9.175 | 7.733 |

Axiom is slower on StockLevel and overall p99 despite its higher total throughput. Its maximum attempt latency was 218.572 ms in warmup and 92.335 ms in measurement, versus RocksDB 139.538 and 127.091 ms.

| Rolling 60-second commits/s | Axiom min / median / max | RocksDB min / median / max |
|---|---:|---:|
| Warmup | 18,507 / 19,358 / 21,341 | 9,567 / 10,489 / 12,854 |
| Measurement | 8,368 / 18,891 / 20,819 | 8,830 / 9,618 / 10,726 |

Rolling windows retain warmup and compaction overlap; windows immediately after the boundary can span both intervals. The shortest initial windows are excluded from the 60-second summary. Axiom had no zero-commit sample interval; its slowest full sampled second was **5,594.936/s**. The 8,367.548/s rolling-minute low remains a substantial compaction slowdown. Duration alone does not prove that all state has reached equilibrium.

## Engine-level staging progress

The regression gate forces optional pacing to zero while a real live TRLMap staging owner blocks required growth. Only the exact owner and affected output level receive progress; unrelated work and later ownership epochs do not. Capacity, workers, memory, publication and reclamation rules are unchanged. Gate186 passed this deterministic regression along with 54 other focused tests; gates187/188 passed both adapters, models, mixed/history fixtures, reopen and configuration preflights.

In production, required tier-1 growth waited for owner77 while an optional tier3→4 merge owned staging. The owner processed **285,217,181,696 payload bytes in 59.4525 seconds**, recording 101 required-staging admissions and 233 dependency samples. It released staging with no rate-limited waits. During the overlap the process used about 13.4 CPU cores and the device delivered about 5.9 GB/s reads plus 3.0 GB/s writes. This exercises the corrected dependency and distinguishes it from the earlier near-idle 21/s collapse. It is not a guarantee against every possible stall. See `staging-progress-proof.json` and `stall-progress-analysis.json`.

## Resources and lifecycle

| Resource | Axiom | RocksDB |
|---|---:|---:|
| Whole-native peak RSS, GiB | 3.491 | 5.604 |
| Mixed process reads, GiB | 1,394.883 | 1,041.503 |
| Mixed process writes, GiB | 435.787 | 364.400 |
| Mean mixed CPU cores, sampled | 8.933 | 3.654 |
| Mixed read bytes / commit | 33,363 | 46,962 |
| Mixed write bytes / commit | 10,423 | 16,431 |

Mixed I/O includes foreground and background work across all 40 minutes, including warmup. Process counters do not isolate payload write amplification. CPU telemetry covers approximately 2,398/2,399 seconds of the mixed intervals. Axiom sampling began about 13 seconds after native startup, so it does not cover the entire load. Whole-process peak RSS comes from each native completion record.

Axiom routing memory excluding fences grew from **1,362,359,808 to 1,520,127,648 bytes**, while physical routes grew from **999,561,142 to 1,341,591,352**, giving **10.904→9.065 routing bits per physical entry**. Duplicate routes, stale probes, snapshots, obsolete-file bytes and reclamation errors were zero at the reported endpoints. Runs per tier changed from `[8,6,4,2,1]` to `[1,2,4,1,2]`. False probes grew from 210 to 36,018,181 and total probes from 10,210 to 842,129,931; this mixed mostly-hit stream does not estimate negative-query FPR. The target remained 0.05.

The raw-pool allocation/peak properties include **all retained databases in the shared pool**. They are not this child database’s footprint. RocksDB pending compaction estimates fell from 31,708,198,331 to 6,193,999,740 bytes; background errors and snapshots were zero. Neither endpoint alone demonstrates a fully drained steady state.

| Maintenance seconds | Axiom | RocksDB |
|---|---:|---:|
| open | 0.328200 | 0.023996 |
| load-flush | 0.075742 | 0.131756 |
| close | 22.731852 | 0.151472 |
| reopen | 43.537071 | 0.540538 |
| final-close | 0.705051 | 0.143903 |

Updated-state validation took 15.811/11.067 seconds and reopened validation 6.663/8.183 seconds (Axiom/RocksDB), separately from open itself. RocksDB’s quick open does not mean that every data page was eagerly loaded. Axiom’s larger evolving physical history also differs because it completed more transactions. No crash/power-loss recovery claim follows from these clean-reopen checks.

## Configuration, calibration and reproduction

The frozen `validated-production-v1` profile SHA256 is `bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234`, matching the worktree byte for byte. Axiom uses glibc, the retained raw pool’s child namespace, 608 MiB pipeline, adaptive shards, flush8/sortauto, compaction4/partition2, K8, target FPR0.05, paced policy, **64 KiB cache floor with pipeline sharing ON**, and WAL off. RocksDB9.11.2 retains its jemalloc build, filesystem/direct I/O, 128 MiB×8 write buffers, background16/subcomp4, 64 KiB LRU, no compression, WAL off and OptimisticTransactionDB. The established profiles have different memory/storage settings; this is their system comparison, not an isolated hardware or algorithm experiment.

The Rocks filesystem calibration brackets returned no SUSPECT flag. Solo read bandwidth was 388.8→385.7 MiB/s, solo write 3,220.0→2,878.3 MiB/s, and concurrent write 2,271.2→2,768.3 MiB/s. Mixed read p99 was 922→856 μs. Device service varied, particularly writes; no mathematical normalization of transaction rates is justified. These calibrations do not measure Axiom’s separate raw device.

The packet retains commands, exact binaries/libraries, configuration preflights, source manifest, native JSONL/logs, calibration receipts and identity-bound telemetry. To regenerate rates and all sampled intervals without running another benchmark:

```sh
python3 bench/workloads/analyze_relational_mixed.py /mnt/nvme1/axiom-relational-mixed-progress.20261007.194650 --window-seconds 60
```

Native source hashes:

- Axiom JSONL: `6c178b6b19520e7957d9331ffa9d1a94a1cb29826ce871e63ad84e7b3d56552f`.
- RocksDB JSONL: `85eb4e3fdaec329d39648aae2f9595db5c22010737e937167eaccb34cb0709d8`.

This pair completes the sustained mixed comparison and verifies the owner-specific staging fix. The broader M3–M8 objective remains open, including below-Rocks operation classes, M7 storage-error shutdown/operability, and M8 binding and micro-workload coverage.
