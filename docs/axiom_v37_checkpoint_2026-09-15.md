# V37: verified four-lane raw-storage checkpoint

This checkpoint preserves the exact Axiom implementation and tests captured by
the completed FOUR-lane run, not the subsequent eight-lane experiment. The
previous repository checkpoint was V36 (`f24cce9`). Consequently this commit
also includes the intervening raw/prewritten storage backend, bounded WAL write
pipeline, small page cache, routing/publication improvements, reader-buffer
reuse and resident-memory sampling changes required to reproduce this result.
The percentages below compare completed raw-device runs, **not V36 versus V37**.

## Measured result

| Metric | Previous completed coalesced run | V37 four-lane run |
|---|---:|---:|
| 5B load time | 1981.740 s | 1878.080 s |
| Load throughput | 2.52304 M/s | 2.66229 M/s |
| 1B workload A time | 660.704 s | 648.143 s |
| A throughput | 1.51354 M/s | 1.54287 M/s |
| Cleanup | 9.03483 s | 9.30436 s |
| Total measured phases | 2651.47883 s | 2535.52736 s |
| Peak RSS | 8,114,528 KiB | 8,279,956 KiB |
| Read / update p99 | 416.77 / 12.85 us | 402.69 / 12.20 us |
| Query FPR | 3.5683% | 3.5683% |
| Final routing BPE, excluding fences | 10.580890 | 10.353869 |
| Final routing BPE, including fences | 11.475700 | 11.248821 |
| Segpeak BPE, excluding / including fences | 10.587122 / 11.482043 | 10.527240 / 11.417863 |
| Segworst BPE, excluding / including fences | 11.228506 / 12.143605 | 10.896831 / 11.817545 |
| Settled raw allocated bytes | 796,905,177,088 | 789,479,161,856 |
| Peak raw allocated bytes | 1,245,177,708,544 | 1,321,375,629,312 |

Load throughput improves **5.52%**, A improves **1.94%**, and total elapsed time
falls **115.95147 seconds (4.37%)**. Peak RSS increases 2.04%, peak raw allocation
6.12%, and cleanup 0.270 seconds. This is a retained package, not an isolated
four-lane ablation. No failed operations, read-failure categories or WAL errors
were reported. The tracked run exited 0 with validation and permission
restoration PASS at 2026-09-15T06:05:57Z.

Final BPE uses settled smaps accounting in both runs. Segpeak/segworst are
sampled at different geometries, not synchronized global maxima; V37 interim
residency uses pagemap-scan and the earlier run uses smaps. One V37 interim
sample was invalid. Neither the TRLMap representation nor its transient routing
allowance was enlarged.

## Provenance and reproduction

- Completed result: `/mnt/nvme1/axiom-raw-nvme2-5b-A1b.fourlane.iJCE1kuK`.
- Previous result: `/mnt/nvme1/axiom-raw-nvme2-5b-A1b.coalesced-flush.CaF8Nhh6`.
- Evidence: `/mnt/nvme1/axiom-fourlane-queue.XsVzTWbs/final-comparison.json`
  and adjacent phase/work-count reports.
- Frozen executable SHA256:
  `84440dc1a4785628e4ba8ffd01bada5a3dfe4ece7459868d90284583201f5ea5`.
- Terminal status SHA256:
  `d550491fa732c1b1fd64af0239cc9eca25698d1eb8d510b7d87094835d8880cf`.
- Source is reconstructed from that run's `source-head.tar`, `source.diff`,
  `untracked-source.list`, and `untracked-source.tar`. Axiom source/test blobs
  are staged from those artifacts; unrelated RocksDB/Splinter edits are excluded.
  Current eight-lane and stage-diagnostic edits remain uncommitted.
- Exact properties: `tests/storage_pool_ycsb.properties`, overridden by
  `bench/run_axiom_raw_nvme_5b_a_route_cpu.sh`: 5B load / 1B A, 16 / 96 clients,
  64 KiB cache, 637,534,208-byte pipeline, FPR target 0.05, WAL enabled and
  5 ms fsync cadence, 2 TiB raw pool on `/dev/nvme2n1`.
- Runner freezes source, executable, parameters and samplers, records PID/start
  identities, and validates counts, failures, WAL completion and telemetry.
  Preparation is separate and destructive only to an explicitly checked target;
  the measured run used bounded pre-load discard of the first 2 TiB. Never trim
  between load and workload. Its historical preparation included a 60-second
  quiet interval; this is not an engine requirement or a general recommendation.
- Before launch, the four-lane candidate passed focused producer, coordinator,
  witness, range-writer and crash-recovery gates under `AXIOM_TRLMAP_VALIDATE=1`.
  No perf/BPF/debugger/build/test ran concurrently with its benchmark.

## Still unresolved

At 250 ms sampling, load time below 1 GiB/s fell 237.368 to 146.768 seconds,
but 1-3 GiB/s time changed only 569.502 to 563.124 seconds. The checkpoint is a
verified improvement, **not a claim that all low-bandwidth windows are fixed**.

A concrete pipeline stall is preserved in the same run: bucket-74's 5.637-second
producer interval spent 5.30 seconds in output-read enablement, while other
producers accumulated 36.87 overlapping seconds of publication-cohort waiting.
All eight range tasks had started within 198 us; ordinary per-partition I/O
waits were only 0.03-0.07 seconds. `SetValueReadSuppressed(false)` publishes a
levels-vector change under the layout-writer mutex and waits for an RCU grace
period. Which portion is lock queueing versus grace-period delay remains to be
measured. Fix that dependency without weakening route/read visibility or merely
moving the wait to another pipeline stage. Raw shared-sync and final retirement
dependencies remain additional investigation targets, not established causes.
