# Growing mixed workload: final comparison

Updated 2026-09-28 after candidate2 completion and separate wrapper revalidation.
Same fresh 5B, variable-key/value growing workload, six 1200-second offered
phases: 100k / 200k / 350k / 500k / 350k / 200k. All four arms passed the native,
accounting and six generator gates. Identical 64-bit offered stream hash:
8670319918756205816. Accepted histories/topologies differ because rejection
fractions differ. Single trials: these are not statistical significance claims.

## Get response latency

**Mean / p99 in milliseconds**, including producer lag + queue wait + execution.
Means use exact latency-nanosecond sums/counts. P99 values use final HDR, not
live log2 histogram bounds. Rejected arrivals are NOT included in these latencies.

| Offered rate | Axiom original | Axiom candidate2 (paced) | RocksDB | Splinter 6 GiB |
|---|---:|---:|---:|---:|
| 100k/s | 0.984 / 6.643 | 0.471 / 2.953 | 12.209 / 728.063 | 1.353 / 1.361 |
| 200k/s | 4.669 / 201.855 | 0.371 / 0.582 | 8.326 / 270.335 | 15.774 / 365.311 |
| 350k/s | 17.012 / 394.239 | 31.631 / 239.615 | 264.201 / 389.887 | 311.267 / 364.543 |
| 500k/s | 184.521 / 430.335 | 183.753 / 278.015 | 266.565 / 372.479 | 322.973 / 381.951 |
| Return 350k/s | 24.238 / 495.871 | 30.374 / 243.071 | 263.263 / 369.407 | 330.252 / 404.991 |
| Return 200k/s | 11.828 / 485.631 | 0.447 / 0.554 | 7.373 / 246.399 | 310.857 / 410.879 |

## Useful throughput and rejection

**Completed within the phase deadline, tx/s / rejected percent**. This excludes
late completions from throughput; latency follows the phase of admission.

| Offered rate | Axiom original | Axiom candidate2 | RocksDB | Splinter 6 GiB |
|---|---:|---:|---:|---:|
| 100k/s | 99,993 / 0% | 99,993 / 0% | 99,721 / 0.272% | 99,993 / 0% |
| 200k/s | 199,790 / 0.118% | 200,027 / 0% | 199,652 / 0.187% | 199,383 / 0.322% |
| 350k/s | 341,885 / 2.327% | 344,631 / 1.527% | 248,125 / 29.098% | 210,687 / 39.793% |
| 500k/s | 355,407 / 28.905% | 357,004 / 28.586% | 245,993 / 50.789% | 203,067 / 59.374% |
| Return 350k/s | 337,794 / 3.486% | 345,158 / 1.376% | 249,075 / 28.819% | 198,591 / 43.243% |
| Return 200k/s | 198,135 / 0.928% | 199,991 / 0% | 199,840 / 0.076% | 195,995 / 1.971% |

Candidate2 completed 1,856,322,322 and rejected 183,701,518 of 2,040,023,840
arrivals. Original completed 1,839,671,951 and rejected 200,351,889. Final queues
drained. Candidate final 200k completed all 239,989,670 arrivals without rejection.

## Load, memory and close

| Arm | Load inserts/s | Whole-process peak RSS GiB | Cleanup s |
|---|---:|---:|---:|
| Axiom original | 2,635,825 | 9.456 | 8.223 |
| Axiom candidate2 | 2,538,813 | 9.532 | 8.425 |
| RocksDB | 958,848 | 11.975 | 0.277 |
| Splinter 6 GiB | 3,448,654 | 9.373 | 1.338 |

Peak RSS is the completed process's `/usr/bin/time` HWM, not final RSS.
Axiom configuration: WAL off, sharing on, 608 MiB pipeline, 64 KiB obligatory
microcache, 2.5% target FPR, 16 load clients, 96 workload clients. Candidate
sampled joint cache/pipeline peak remains 637,534,208 bytes; terminal cache and
memtable reservations are zero. Load is 3.68% lower in this single candidate
trial; no claim of load improvement. Cleanup did not grow materially or become
an hours-long drain. Memory HWM is 0.8% higher, not established as a regression.

Decision: preserve candidate2 as a selectable incremental mode. It improves Get
p99 in every phase, eliminates the low-rate rejection episodes, and preserves
high-rate useful work. It is NOT a universal latency win: both 350k means are
worse. Continue improving those means without surrendering tails/useful work.

`final_resources.py` additionally checks the nearest phase-boundary scan/I/O
samples (offsets at most 0.372s). Candidate/original workload compaction bytes
read+written are 2,511,742,029,824 / 3,107,190,714,368 (19.16% less); scan-read
bytes are 7,757,133,836,288 / 7,171,593,273,344 (8.16% more). Pages/scan are
34.370 / 31.934, runs/scan 6.883 / 4.696. The accepted scan counts differ, so
both aggregate traffic and per-scan work matter. These costs are not hidden.

Both cleanups performed ZERO compaction reads/writes and left zero outstanding
I/O, routing scratch, map-debt and transient reservations. Candidate cleanup
flushed 101,343,232 bytes versus 5,066,752 original. Close times remain above.
Terminal routing footprint excluding fences is 7,461,331,872 / 7,420,814,208
bytes, or 11.54565 / 11.49484 bits per physical entry. Fences add 0.99265 /
0.99126 bits per entry. One-million-negative-query FPR is 1.8575% / 1.8576%,
mean false candidates 0.018916 / 0.018903. No FPR win/regression is established.
Retained terminal run topology is not the same thing as outstanding cleanup debt.

## Evidence and completion caveat

Read the final `summary.json` and `offered_final` event in these packets:

- Original: `/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k/growth.growth-x0nnr9-k/runs/axiom-on-growth-x0nnr9-k`
- Candidate: `/home/ubuntu/axiom-merge-isolated-run.20260928.g5uh29i0/growth.growth-g5uh29i0/runs/axiom-on-growth-g5uh29i0`
- RocksDB: `/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k/growth.growth-x0nnr9-k/runs/rocks-growth-x0nnr9-k`
- Splinter: `/home/ubuntu/axiom-growth-splinter.20260927.ogp8nabu/growth.growth-ogp8nabu/runs/splinter-growth-ogp8nabu`

Candidate native exit was 0; run was valid and cleanup completed. The original
wrapper then failed a stale log-label assertion (`optional_io=prequeue_workspace_share`
instead of the measured `isolated_ranges_and_mixed_byte_rate`). Its FAILED/1
tracked status and original runner are preserved. `revalidate_completion.py`
reran the native/accounting/generator/fold/workspace/cache checks against the
immutable output and verified all inputs. Separate receipt:
`/home/ubuntu/axiom-merge-isolated-run.20260928.g5uh29i0/reviewed-completion/receipt.json`.
No workload rerun and no status rewriting were used to obtain these results.

The same directory's `resource-comparison.json` contains original/candidate
phase-aligned CPU/device measurements. Device counters are interpolated at
phase boundaries (maximum sample gap <0.265s); they are whole-device totals,
not causal attribution or a foreground/compaction classification.

Root-space cleanup on 2026-09-28 archived older large logs losslessly, compared
their contents and SHA256s, and left original paths as symlinks to expanded
NVMe copies. Their durable root copy and restoration instructions are at
`/home/ubuntu/axiom-root-cleanup.20260928.swXHjlx5/README.md`. Candidate output
was not part of that relocation.
