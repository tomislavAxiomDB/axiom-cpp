# Growing mixed workload: historical in-progress comparison

**Superseded by [FINAL.md](FINAL.md)**: candidate2 is complete and reviewed.
The table below is retained as the 08:09Z observation, not the final result.

Updated 2026-09-28T08:09Z. Same fresh5B, growing variable-KV,
six1200s offered phases. Values below are completed-request response latency
(producer lag + queue wait + execution), **mean / p99 in milliseconds**.
Means use exact latency-nanosecond sums/counts; reference p99 uses final HDR.
Candidate p99 ranges use live log2-us histogram bounds, NOT exact percentiles.
Rejected arrivals are separate outcomes, not included in completion latency.

| Offered rate | Axiom candidate | Axiom baseline | RocksDB | Splinter6GiB |
|---|---:|---:|---:|---:|
| 100k/s | 0.471 / 2.048..4.095 | 0.984 / 6.643 | 12.209 / 728.063 | 1.353 / 1.361 |
| 200k/s | 0.371 / 0.512..1.023 | 4.669 / 201.855 | 8.326 / 270.335 | 15.774 / 365.311 |
| 350k/s | 31.631 / 131.072..262.143 | 17.012 / 394.239 | 264.201 / 389.887 | 311.267 / 364.543 |
| 500k/s | 183.753 / 262.144..524.287 | 184.521 / 430.335 | 266.565 / 372.479 | 322.973 / 381.951 |
| Return350k/s | 30.374 / 131.072..262.143 | 24.238 / 495.871 | 263.263 / 369.407 | 330.252 / 404.991 |
| Return200k/s | Running | 11.828 / 485.631 | 7.373 / 246.399 | 310.857 / 410.879 |

Source: `offered_final` in each immutable `phases.jsonl`:

- /home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k/growth.growth-x0nnr9-k/runs/axiom-on-growth-x0nnr9-k
- /home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k/growth.growth-x0nnr9-k/runs/rocks-growth-x0nnr9-k
- /home/ubuntu/axiom-growth-splinter.20260927.ogp8nabu/growth.growth-ogp8nabu/runs/splinter-growth-ogp8nabu

New candidate g5uh29i0 is NOT yet complete. Its drained100k phase Get mean
0.470601954ms, live histogram p99 bounds2.048..4.095ms; drained200k phase mean
0.370896473ms, p99 bounds0.512..1.023ms. Exact final HDR percentiles and overall
validation remain pending. First350k drained413,622,179completed with6,413,224
rejected (1.526829%); Get mean31.631159826ms and p99 bounds131.072..262.143ms.
Baseline410,262,344completed/9,773,059rejected (2.326723%): candidate useful
completions+0.819%, improved p99 but worse mean. The500k phase then drained
428,470,651completed/171,509,987rejected (28.585920%), versus baseline
426,554,483completed. Useful completions+0.449%, essentially matched capacity
in a singletrial. Get mean183.752508ms vs184.521219ms; livep99bounds cannot
rank the candidate against baseline430.335ms precisely. Return350k drained
414,215,921completed/5,778,307rejected(1.375806%), +2.1864%useful completions
versusbaseline405,353,304. Getmean30.374043144ms, livep99bounds131.072..262.143ms.
Final200k and cleanup remain outstanding; do not claim whole-run acceptance.

Interpretation: higher-rate competitor mean latency is dominated by persistent
queueing; Axiom baseline has a lower mean but sometimes worse extreme tails.
Neither p99 alone nor accepted-only latency establishes overall superiority.
Keep throughput, rejected fractions, phase history, memory and cleanup visible.
