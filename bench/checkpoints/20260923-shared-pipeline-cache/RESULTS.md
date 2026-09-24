# Shared pipeline cache qualification — 2026-09-23

Implemented as an opt-in feature on `perf/rolling-oversized-incoming`, preserving
the already-dirty reserved-flush-workspace changes. No commit or push performed.
Behavior/defaults, invariants and limitations are in docs/shared_pipeline_cache.md.

## Verification

- 24 selected cache, budget, concurrent flush, metadata publication, rolling
  compaction and crash/recovery tests PASS (`qualified-gates.log`, 16.79s).
- New live database integration PASS with WAL off and on: variable-width
  records, automatic read-driven borrowing, forced write-burst reclamation,
  concurrent point reads/scans/overwrites, update-only allocation pressure,
  flush/compaction, shutdown, and reopen with borrowing disabled.
- Deterministic held-copy test: independent shard reads and fold workspace
  admission proceed; writer receives no returned charge until the copy ends
  and mincore confirms physical page discard.
- Failed-discard test injects a partially successful MADV_DONTNEED: invalidates
  all affected keys, retains the entire charge, clears pending writer priority,
  and successfully retries. No false hit on discarded payload.
- Optional zero-floor mode and ordinary 64KiB floor mode both covered.
- Cache unit: ASan/UBSan with leak detection PASS; ThreadSanitizer PASS. These
  sanitizer runs cover the cache/budget/policy tests, not the whole engine.
- Native YCSB binding built; `git diff --check` clean.

The initial multi-target build completed ycsb but could not find a newly added
test target in the already-running generated Makefile. Explicit reconfiguration
resolved that build invocation issue; original build.log is preserved. No
compiler error or failed engine correctness test was encountered. The first
smoke packet predates final failed-discard/floor-allocation hardening; the final
packet below contains the hardened binary and complete source additions.

## Final native harness qualification (not a 5B comparison)

Packet: `/home/ubuntu/axiom-shared-cache-smoke.20260923.v0EEjrLf`

Binary SHA256:
`b157e5b9b7b47359316821c2007b7d92a5edf06cf366745defeba4a4399bccd4`

10M inserts + 20M pure point reads, Zipfian, 16 load/96 run clients, WAL off,
608MiB pipeline, 64KiB obligatory floor, borrowing on, rolling bottom on,
5% FPR target. Directory-backed SSTs opened with O_DIRECT on nvme1, **not**
the 5B raw-nvme2 comparison device. Same shared YCSB workload semantics/record
encoding; no fresh unchanged control. Tiny-load throughput is not comparable
with the full-scale load rates.

| Measurement | Result |
|---|---:|
| Load | 7,071,140 inserts/s; 1.4142s |
| Point-read phase | 938,746 ops/s; 21.305s |
| Cleanup | 1.46639s |
| Whole-process CPU | 233.73s user + 69.18s system |
| Peak RSS/HWM (`time -v`) | 661,552 KiB (646.05MiB), not final RSS |
| Read not-found / Get error / decode error | 0 / 0 / 0 |
| Peak sampled elastic charge | 365,998,080 bytes (349.04MiB) |
| Peak sampled memtable + elastic charge | 620,802,048 bytes |
| Hard pipeline limit | 637,534,208 bytes (608MiB) |
| Protected floor | 65,536 bytes; 16 pages |
| Elastic fixed control object | 9,336 bytes, outside slab charges |
| Foreground page-cache hits / misses | 9,504,231 / 9,942,601 |
| Terminal memtable / elastic reservations | 0 / 0 |
| Exit / qualification validator | 0 / PASS |

All 28 memory telemetry samples satisfy the joint reservation bound. The slab
charge includes metadata: 345MiB payload + about 4.04MiB indexing metadata.
The floor's fixed bookkeeping and other engine allocations are separately
accounted; the 608MiB invariant is not presented as a whole-process RSS cap.
The native cache hit rate is over cache lookups, not all workload Get calls.

Service `axiom-ycsb-native-calibration-shared-cache-v0EEjrLf.service` started
06:45:18Z and finished 06:45:42Z. Runner1122353/ticks55632034,
wrapper1122378/ticks55632047, native1122380/ticks55632047. Verified inactive,
MainPID0, Result=success, ExecMainStatus0 and all tracked PIDs absent.
Input/results checksums PASS. Logs, executable, config and source patch/additions
are on the root filesystem. Disposable DB scratch remains at
`/mnt/nvme1/axiom-shared-cache-smoke-db.20260923.7bXcGt6c`.

Earlier nominal-path smoke retained at
`/home/ubuntu/axiom-shared-cache-smoke.20260923.1FpaJPG2` (PASS, complete).
Its disposable scratch is
`/mnt/nvme1/axiom-shared-cache-smoke-db.20260923.UD86ghVK`.

## Scope and remaining evaluation

The requested feature is built and correctness-qualified. It does not lend
unused space inside existing generation promises, alter the TRLMap, change
durability or change the default fixed-cache configuration. The representative
5B load+1B A candidate now completed after the user correctly objected to
stopping at qualification. See FULL-RESULTS.md for measurements and the
identified pressure-policy limitation; ACTIVE-RUN.md preserves terminal
identities and unresolved work. No active run or B/C/D sweep. Enabled runs are
elastic-cache runs, not64KiB-only.
