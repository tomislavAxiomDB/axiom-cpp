# Concurrency fix performance review

The completed A/E measurements use the three concurrency corrections and the
unchanged representative profile: one billion initial records, raw nvme2, a
2 TiB logical pool, sixteen load callers and ninety-six run callers. Each
independent lifecycle has full physical-reset evidence and clean-reopen checks.
The later SST reader corrections are not included in these measurements.

| Measurement | A operations/s | E operations/s | E peak RSS, KiB |
|---|---:|---:|---:|
| Historical accepted executable | 1,560,850 | 182,071 | 2,103,376 |
| Current, first run | 1,548,470 | 172,498 | 2,231,696 |
| Current, repeat | — | 172,704 | 2,123,296 |
| Retained old executable, current control | — | 168,393 | 2,088,824 |

A throughput was 0.793% below the historical result and peak RSS was 3.175%
lower. Both current E runs were about 5.2% below the historical E throughput,
but the exact retained old executable also fell, by 7.5%. The current runs
exceeded that contemporary control. These observations do not isolate a
regression caused by the concurrency corrections; they also do not prove
equivalence across every metric or a speedup.

The first E run completed 29% more post-load compaction input and ended with
a different routing layout. The repeat returned to 9.265 routing bits per
entry, 6.0313% measured negative-query FPR and 4.847 pages per scan, close to
historical values. Its scan p99 and p99.9 remained 4.8% and 9.5% higher. The old
executable control read 5.604 pages per scan, 15.9% above its historical result.
Compaction timing and final layouts are supported contributors; the available
evidence does not establish a single exclusive cause.

The first A/E sequence's failed guards remain failed. The repeat and retained
control keep their original measurement records. No further rerun is queued:
continue production work using these bounded conclusions. Full latency, routing,
false-candidate, cleanup and I/O measurements remain in the three original
`measurement-review.json` files and the aggregate
`concurrency-ae-assessment-v1/assessment.json` under the production artifact root.
