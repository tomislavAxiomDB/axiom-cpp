# Validated mixed transaction throughput checkpoint

This checkpoint preserves the exact ordinary engine source used by the completed
ScanEmptyOwnerRelease233500 run. All 425 inventoried files match the frozen source
manifest. It descends from `d4e7018` (the transactional implementation lineage).

The source includes independent level-local routing migrations, the continuous
Put-family lease/validation improvement, batched latest-version memory probes,
and earlier release of memory-reader ownership before point and eligible range
reads wait for disk. Range scans cull cursors outside their end bound; live or
range-bearing owners remain protected. Snapshot, merge, publication, persistence,
and physical-run lifetime rules remain enforced by the existing paths and tests.

| Completed full run | Put reference | This checkpoint |
| --- | ---: | ---: |
| Load, records/s | 4,041,937.561586 | 3,955,996.582675 |
| 1,800-second measurement, committed transactions/s | 52,259.184641 | 58,761.199117 |
| Full 600-second warmup + 1,800-second measurement, committed transactions/s | 54,435.461322 | 59,680.384982 |

Whole-workload throughput was 9.635123% higher than the retained Put reference;
measurement throughput was 12.441860% higher. Load was 2.126232% lower.
StockLevel measurement mean attempt latency was 11.851555 ms, 18.012242% lower
than Put; p95/p99 upper bounds were 20.447231/26.738687 ms. These are complete,
single-run observations. Reproducibility, code-specific causality, and an
explanation for variation between loads are not established by this comparison.

The fresh load inserted 999,561,142 records. The mixed phases lasted
600.013138068 and 1800.008110601 seconds; their union lasted 2400.008110601 seconds.
The validated benchmark configuration was preserved, including raw NVMe2 storage,
16 load callers, 96 transaction callers, allocator, memory/cache, routing and
compaction settings. The shared workload harness is unchanged from the Put run.

Qualification passed: 42 Release checks, 39 selected sanitizer checks plus the
isolated sanitizer flush fixture, 14 native workload checks, and separate
history/batch (3), point-owner (2), and scan-owner (2) smokes in each build.
Updated and reopened model validation, normal native/passive/sampler completion,
and permission restoration passed. The completed packet was archived and
byte-compared before database DATA reclamation; all logs were preserved.

`source-manifest.json` binds the source bytes. `full-run-result.json` contains
full rates, latency/resource comparisons and claim limits. `qualification.json`
binds actual successful receipts and the native binary. `normal-closure.json`
and `profile-status.json` preserve normal completion and archive/reclamation
provenance. Absolute paths identify preserved local evidence; the completed
archive is on `/mnt/ebs-archive`.

The later final-route-alias diagnostic and rejected experimental candidates are
not included. This commit preserves the strongest observed version; the parent
throughput and latency optimization work remains active.
