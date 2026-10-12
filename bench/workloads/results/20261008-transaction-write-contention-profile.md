# Mixed transactional contention at 96 callers

The matched fresh 1B comparison measured Axiom 33,020.730426 commits/s and Rocks
52,234.724766/s. The 120-second all-five continuation passed exact model, history,
reopen and frozen-input checks. This capture diagnoses the gap; its instrumented
rate is not a representative performance acceptance result.

| Caller wait category | Summed seconds | Share |
|---|---:|---:|
| Batch preparation/publication | 298.792 | 31.18% |
| Exact-key ownership | 289.975 | 30.26% |
| Point, batched point and scan I/O | 336.685 | 35.13% |
| Other | 32.975 | 3.44% |

The 12.022662-second middle wait interval covers all 96 callers, totalling
958.426997 off-CPU seconds. It has zero lost records or negative intervals and
130 unmatched switch-ins. Off-CPU includes wake-to-running delay. The complete
120.226616-second CPU interval has 232,207 samples, including 169,153 callers;
the decoder reports 1,445 out-of-order events. Shares of summed blocked time are
not removable wall-time fractions.

The exclusive preparation lock accounts for 247.412023 seconds, before atomic
publication. Write pressure forces all fitting batches through that lock while
copying and pacing. Short publication accounts for 24.771604 seconds and shard
preparation for 23.145943 seconds. Snapshot admission contributes 3.098559 seconds.
The key-manager Acquire/Release mutex entries account for 284.939624 seconds;
actual conflicting-key condition waits account for only 3.907009 seconds.

The selected implementation keeps the common atomic pacing clock but waits
before taking preparation ownership, then allows pressured fitting batches to
prepare concurrently. It stages exact-key/owner/range allocations outside the
bookkeeping mutex and extracts released nodes before reclaiming them outside.
Capacity/rotation exclusion, atomic visibility, exact full-key conflicts,
ranges, deadlocks, shutdown and charged memory bounds remain required.

The deterministic dependency and failure tests, clean builds and a fresh
Axiom-only 1B/96/600+1800 run remain required. Reuse the completed 212852 Rocks
control. The parent throughput/latency objective remains active.

Evidence: /mnt/nvme1/axiom-callers96-model-profile.20261008.r92cpjya.
Decision: docs/production/transaction-write-contention-decision.md.
