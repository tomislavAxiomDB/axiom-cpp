# Axiom versus RocksDB: completed 2B C latency normalization

This is a rough inverse-latency normalization of the completed, no-discard
2B-key / 2B-read workload C runs. It is not a causal prediction of either
engine's performance under identical storage conditions.

## Inputs and coverage

Both calculations use the retained one-second `iostat -y -t -x -d -m 1`
samples for `nvme1n1`, plus the final workload operation counts and runtimes.
The load phase and cleanup are excluded. Background work overlapping the
workload remains included in the full-run calculation.

| Input | Axiom | RocksDB |
| --- | ---: | ---: |
| Completed reads | 2,000,000,000 | 2,000,000,000 |
| Workload runtime, seconds | 5064.93 | 5454.69 |
| Measured rate, reads/s | 394,872.19 | 366,656.95 |
| Workload timestamp boundaries, UTC | Sep 10 21:13:18–22:37:43 | Sep 11 02:15:37–03:46:31 |
| Retained device interval boundaries, UTC | Sep 10 21:13:19–22:37:42 | Sep 11 02:15:38–03:46:30 |
| Retained one-second device samples | 5063 | 5452 |

The logs timestamp to whole seconds. Only consecutive one-second device
intervals strictly inside the workload's reported boundaries are retained;
boundary-touching intervals are omitted rather than pretending fractional
timestamps are available. There were no non-one-second gaps. Unlike the
ten-second rate-band analysis, this calculation does not discard edges at
every heartbeat: it retains all interior full-run device samples.

Retained sources:

- [Axiom run log](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-C.20260910T210240Z.Ky8q38/run.log)
  and [Axiom iostat](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-C.20260910T210240Z.Ky8q38/iostat.log).
- [RocksDB run log](/mnt/nvme1/axiom-rocks-nodiscard-2b-c-followup-t96-C.20260911T014140Z.2Z0SHN/run.log)
  and [RocksDB iostat](/mnt/nvme1/axiom-rocks-nodiscard-2b-c-followup-t96-C.20260911T014140Z.2Z0SHN/iostat.log).

## Calculation

For device read completion rate `r_i`, sample duration `dt_i`, and reported
read await `L_i`, use completion weighting:

```
mean_read_latency = sum(r_i * dt_i * L_i) / sum(r_i * dt_i)
measured_rate = completed_workload_reads / workload_runtime
normalized_rate_at_200us = measured_rate * mean_read_latency_us / 200
```

| Full-run result | Axiom | RocksDB |
| --- | ---: | ---: |
| Completion-weighted Linux read await, microseconds | 215.7655 | 220.7497 |
| Illustrative normalized rate at 200 microseconds, reads/s | 425,999 | 404,697 |
| Mean device queue depth | 86.01 | 83.59 |
| Approximate device reads per workload Get | 1.0115 | 1.0309 |

The measured rate advantage is **7.70%**. This normalization gives Axiom
**5.26365%**, appropriately reported as **about 5.3%**, not as a precise
performance forecast. The extra digits above preserve calculation identity;
`iostat` prints await to only 0.01 ms.

## First-120-second exclusion sensitivity

Remove the first 120 workload seconds and their heartbeat operation counts
from both runs. This removes the substantial post-load write activity; it
does not imply that every remaining host write disappears.

| Sensitivity result | Axiom | RocksDB |
| --- | ---: | ---: |
| Remaining workload reads | 1,973,389,732 | 1,949,834,010 |
| Remaining workload runtime, seconds | 4944.93 | 5334.69 |
| Retained device seconds | 4943 | 5332 |
| Remaining measured rate, reads/s | 399,073.34 | 365,500.90 |
| Completion-weighted Linux read await, microseconds | 213.6481 | 221.4774 |
| Illustrative normalized rate at 200 microseconds, reads/s | 426,306 | 404,751 |

Retained device intervals begin at Sep 10 **21:15:19 UTC** for Axiom and
Sep 11 **02:17:38 UTC** for RocksDB; their end boundaries are unchanged.
The normalized Axiom advantage is **5.32558%**, again about **5.3%**.

## Limits

- This uses **Linux block-device read await**, not firmware-only latency,
  application Get latency, or an NVMe vendor-counter measurement.
- Averaging interval latencies with equal time weights is different from
  average latency per completed read. It yields 230.17 microseconds for
  Axiom and 258.16 for RocksDB, overrepresenting slow intervals relative to
  their read counts. Those means are not used in the normalization.
- The inverse-latency model assumes the throughput-limiting work scales
  with latency. CPU cost, queue occupancy, concurrency, read amplification,
  workload overlap and storage-history effects need not obey that model.
- By Little's law, throughput multiplied by completion-weighted latency
  largely reflects average outstanding read concurrency divided by reads
  per Get. Therefore the roughly 5.3% residual is not an isolated measure of
  intrinsic engine efficiency.
- Device samples include all host activity on `nvme1n1`; the full-run means
  include background compaction reads and writes overlapping foreground C.

This note records analysis of existing logs only. No benchmark, profiling,
engine configuration or implementation changed for this calculation.
