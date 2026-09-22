# Authorized V39 1x / 4x / 8x memory sweep

User requested these fresh measurements and a commit on 2026-09-22. Interpret
the multipliers as BOTH per-shard memtable and total pipeline budgets, matching
the previous all-around sweep. Each arm loads 5B records and runs 1B workload A,
16/96 clients, WAL off, 64KiB micro-cache, raw direct I/O, oversized-incoming policy
on. Run serially in order 1x, 4x, 8x; retain the completed qg94hep9 2x point.

| Arm | Memtable bytes per shard | Pipeline bytes |
|---|---:|---:|
| 1x | 11,960,320 | 637,534,208 |
| 2x (existing) | 23,920,640 | 1,275,068,416 |
| 4x | 47,841,280 | 2,550,136,832 |
| 8x | 95,682,560 | 5,100,273,664 |

No new engine build, harness changes, profilers, host tuning, or new control.
Reuse the measured executable 3d1b151679abe9ce436c44e9112275d87b868891b82e231d8287280d4148fc74.
V39 implementation commit: e27b36054ff116625be8439878b0e88d2f77d7bb.
The new tools are separately versioned; do not confuse tool-only commits with
an engine change or new performance version.

The detached controller launches separately tracked child services. It advances
only after exact identity, completion, validation, inactive processes, restored
permissions and manifest checks. No retries or implicit restart. Failed or
ambiguous children retain evidence and halt the queue; no successor is launched.
Only the existing guarded child runner can replace its exact predecessor's raw
scratch. No stop request carries across launches. All results and frozen inputs
remain on root, and immutable binaries are hardlinked to avoid duplicate copies.

At different multipliers, an oversized pair might never occur. The gate requires
the policy to be enabled and every admitted claim to satisfy the ratio and commit;
zero folds is a legitimate measured geometry outcome. It does not claim zero
fingerprint lag in advance. Report actual live-run fingerprint K vs K_GLOBAL,
FPR, BPE, RSS HWM, CPU, actual I/O, load/A/cleanup and latency for every arm.

Root headroom preparation: an unused, closed old build archive at
/home/ubuntu/axiom-cpp/third_party/rocksdb-jemalloc-build/librocksdb.a was losslessly
gzip-compressed; its original SHA256 is
a15a10c029b6576e26a9f748e779e0c0a20971581aac8950798fb1684d9f3374.
The .a.gz retains it for recovery; no result or source file was deleted.
