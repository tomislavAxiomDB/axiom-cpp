# Authorized V39 1x / 4x / 8x memory sweep

Completed: see [RESULTS.md](RESULTS.md), machine-readable [comparison.json](comparison.json),
and the completed lifecycle record in [ACTIVE-RUN.md](ACTIVE-RUN.md). Do not
relaunch the historical preparation/continuation commands.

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

## Postprocessor correction discovered during 1x

The frozen checker incorrectly assumed every printed fold claim must have its
own commit. The engine prints the claim before source-migration settling and
before `on_output_allocated` can defer an untouched attempt. In the measured 1x
log, eight identical claims precede ONE output allocation and ONE commit. These
are seven pre-allocation retries, not eight started merges or missing commits.

The corrected checker groups only identical claims with no intervening output
allocation. It still rejects changed payloads, post-allocation retries, missing
allocations, missing commits, duplicate commits and illegal ratios/tiers. The
full fold ledger additionally joins actual input populations to the output.
Eleven tool tests cover these checks, proof serialization, native-failure
rejection, and preservation of the runner guards.

The live frozen packet is not edited. It will retain the original postprocessor
failure even if the native benchmark and ordinary validator both succeed.
`continue_sweep.py --prepare OLD_ROOT` may prepare a separate 4x/8x continuation
ONLY after the original queue halts at 1x. It requires native exit 0, original
summary PASS, exact old-checker failure reproduction, unchanged manifests,
inactive exact identities and corrected policy PASS. A separate checksummed
attestation records original service exit 1 and corrected validation; it never
rewrites original results/status/manifests. The successor runner rechecks that
proof before replacing scratch. No engine change, rerun, stop or validation
override for any other failure is permitted by this path.
