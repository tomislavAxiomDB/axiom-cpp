# Page checksums: implementation and representative measurements

Completed 2026-10-27. The user accepted the observed variation: “Ok this all seems within noise - nice”. All measured negative and positive deltas are retained below. This completes the checksum implementation and requested benchmark sequence; the broader publishable-product objective remains open.

Each 4096-byte page carries a four-byte XXH3 trailer. Writers finalize it once; readers verify storage reads before decoding or cache admission. Verified cache hits do not rehash. There is no new per-page/per-key state, checksum allocation, lock, extra I/O or dependency. Existing runs remain readable; new output uses metadata v8/page format 2. The existing durable file-number reservation prevents old binaries from opening the new format unsafely.

## Throughput

The closest controls are the accepted deletion candidate’s TX and A runs and its accepted E repeat. These controls precede the subsequent durability hardening and checksum work. Settings and the shared harness are unchanged; request streams are independently seeded.

| Workload | With checksums | Closest control | Change |
| --- | ---: | ---: | ---: |
| TX, synchronous commits/s | 62,494.75 | 62,441.38 | +0.09% |
| A, ops/s | 2,208,880.00 | 2,273,650.00 | -2.85% |
| E, ops/s | 179,365.00 | 178,271.00 | +0.61% |

A is 2.85% slower than its closest control; the result is not discarded. TX and E throughput are essentially unchanged at this level of evidence. Independent single runs do not prove zero checksum overhead or establish that all differences are noise.

| Load | With checksums, inserts/s | Closest control | Change |
| --- | ---: | ---: | ---: |
| TX | 3,574,928 | 3,501,713 | +2.09% |
| A5B | 4,306,080 | 4,267,560 | +0.90% |
| E5B | 4,389,260 | 4,565,230 | -3.85% |

All retained E workload results are shown to avoid selecting a favorable control:

| E run | Ops/s | Cleanup, s |
| --- | ---: | ---: |
| historical_v37 | 182,686 | 20.9374 |
| pre_checksum_first | 165,777 | 18.8023 |
| fresh_v37_control | 175,002 | 19.3814 |
| accepted_pre_checksum_repeat | 178,271 | 20.6697 |
| Checksums | 179,365 | 22.0700 |

## Latency, cleanup and memory

| Metric | With checksums | Closest control | Change |
| --- | ---: | ---: | ---: |
| TX p99 upper bound, us | 8,650.751 | 8,650.751 | +0.00% |
| TX p99.9 upper bound, us | 18,350.079 | 18,350.079 | +0.00% |
| TX maximum, us | 150,441.412 | 97,930.216 | +53.62% |
| A read p99, us | 368.890 | 351.740 | +4.88% |
| A read p99.9, us | 2,629.630 | 2,308.090 | +13.93% |
| A update p99, us | 39.100 | 39.650 | -1.39% |
| E scan p99, us | 8,626.170 | 8,437.760 | +2.23% |
| E scan p99.9, us | 21,561.340 | 21,610.490 | -0.23% |
| E scan maximum, us | 607,125.500 | 1,669,332.990 | -63.63% |
| A cleanup, s | 19.449 | 19.177 | +1.42% |
| E cleanup, s | 22.070 | 20.670 | +6.77% |
| A including cleanup, ops/s | 2,117,894.279 | 2,178,654.459 | -2.79% |
| E including cleanup, ops/s | 175,882.932 | 175,045.558 | +0.48% |
| TX peak RSS, GiB | 5.184 | 5.228 | -0.85% |
| A5B peak RSS, GiB | 78.824 | 78.579 | +0.31% |
| E5B peak RSS, GiB | 91.349 | 91.008 | +0.37% |

TX’s post-measurement validation/close/reopen tail was 124.10s versus 101.70s (+22.03%). This includes validation and is not a pure cleanup timer. Sampled whole-native time was 2805.00s versus 2789.00s (+0.57%). Sampling granularity is approximately one second. The older v32 control also had a longer tail than the closest control; all three are preserved in the JSON report.

A whole-native elapsed time was 1634s versus 1631s, and reopen was 137s versus 135s. E whole-native elapsed time was 2277s versus 2239s, and reopen was 150s in both. Consequently the workload throughput table is not a claim that every phase became faster.

## Routing and configuration

| Metric | A | E |
| --- | ---: | ---: |
| Routing bytes, excluding fences | 6872364528.0 | 5616121184.0 |
| Routing bits per physical route, excluding fences | 10.655102584 | 8.967854936 |
| Measured negative-query FPR | 0.051234 | 0.046062 |
| Mean false candidates per negative query | 0.053697 | 0.047141 |

Both A/E routing-memory reports satisfy the unchanged transient bound in all 272 recorded profiles per arm. The analysis does not use known-discontinuous device timing counters to infer device latency.

A and E each use a fresh 5B load, 16 loader threads and 96 workload threads. A performs 1B operations (50% reads/50% updates); E performs 200M operations (95% scans/5% inserts, uniform scan lengths 1–100). Both are Zipfian with WAL off, the same raw NVMe pool, glibc/16 arenas, 2432 MiB pipeline, 32 shards at 45.625 MiB each, 8 flush workers, 4 compaction workers, 2 merge partitions, K=8, rolling bottom enabled and 5% target FPR. Page-cache floors are 69,614 MiB for A and 82,202 MiB for E, with existing pipeline sharing. These are large-cache results, not small-cache qualification.

TX retains its separate established profile: 999,561,142 initial entries, 16 loaders, 96 callers, 600s warmup and 1800s measurement, synchronous WAL and a 608 MiB pipeline. No A/E setting was copied into TX.

## Qualification and preservation

- 107/107 release checks and 107/107 ASan/UBSan checks passed.
- Four exact-final-core compatibility cases passed: raw/public APIs × directory/pool storage. Old SSTs remained unchanged on open; the old binary refused upgraded databases without modifying any file.
- Bit damage, continuation/empty pages, point/scan/MultiGet/iterator propagation, ingest, compaction failure and cache admission are covered. Cache-hit tests count zero additional checksum verifications. The preserved baseline fails the new corruption regression as expected.
- TX initial, updated and reopened models passed. A/E operation counts and 10,000-key reopen checks passed. A completed 499,980,944 reads and 500,019,056 updates; E completed 189,998,189 scans and 10,001,811 inserts.
- Every owned namespace was archived and retired. All 5,905 pre-existing pool entries and 184,707,710,976 allocated bytes were preserved. Device permissions were restored to root:disk 0660; no benchmark remains active.
- Source, binary and tooling identity was verified after the sequence. Only documentation was updated afterward, with a separate delta receipt. This qualification record preceded the [main integration](../20261027-main-integration/README.md).

A 32-bit checksum is probabilistic corruption detection, not authentication or page identity protection. Legacy pages remain unchecked until rewritten through normal compaction. Broader product readiness, packaging/CI, operations work and the remaining evaluation are still open.

## Evidence

- Full packet, logs, binaries, frozen source, configurations and preserved controls: `/mnt/ebs-archive/axiom-page-checksums.20261027`.
- [Complete machine-readable analysis](performance-analysis.json), [qualification](qualification-status.json), [status](status.json), and [user acceptance](user-acceptance.json).
- The packet’s `candidate-manifest.json`, `benchmark-build.json`, `tooling-manifest.json`, per-arm launch receipts and archived lifecycle records bind the exact evaluated implementation. Benchmark guards reject profile drift before execution.
- [Recorded scripts, profiles, qualification logs and comparison inputs](reproduction/README.md) are included with the integration.
