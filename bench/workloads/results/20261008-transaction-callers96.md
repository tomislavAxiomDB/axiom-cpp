# Transactional throughput at 96 callers

Both fresh arms passed updated-state and reopen checks on 999,561,142 initial keys. Only the foreground transaction pool changed from 16 to the approved 96 callers; 16 loaders and the validated engine profiles were preserved. Each arm recorded 600 seconds of warmup and 1,800 seconds of measurement with the 45/43/4/4/4 NewOrder/Payment/OrderStatus/Delivery/StockLevel mix and batched independent reads.

Evidence: `/mnt/nvme1/axiom-relational-callers96.20261008.212852`. Frozen inputs, clean builds, libraries, process exits, observers and restored raw-device permissions passed completion verification.

| System metric | Axiom | Rocks |
|---|---:|---:|
| Load inserts/s | 3,450,567.577 | 1,792,847.349 |
| Warmup commits/s | 33,363.958 | 52,907.610 |
| Measured commits/s | 33,020.730 | 52,234.725 |
| All mixed commits/s | 33,106.729 | 52,403.191 |
| Mixed CPU cores | 14.852 | 17.229 |
| Mixed CPU ms/commit | 0.449 | 0.329 |
| Peak process RSS GiB | 3.911 | 10.530 |
| Physical process read B/commit | 33,750.411 | 36,670.533 |
| Physical process write B/commit | 9,077.972 | 16,554.999 |
| close seconds | 1.013 | 0.159 |
| reopen seconds | 50.312 | 0.840 |
| final-close seconds | 0.646 | 0.165 |
| Minimum sampled commits/s | 13,298.597 | 8,189.752 |
| Zero-throughput samples | 0 | 0 |

| Transaction | Axiom mean ms | Rocks mean ms | Axiom p99 ms | Rocks p99 ms | Axiom p99.9 ms | Rocks p99.9 ms |
|---|---:|---:|---:|---:|---:|---:|
| delivery | 3.876095 | 6.914049 | 12.582911 | 21.495807 | 18.350079 | 27.787263 |
| new-order | 2.938317 | 1.696752 | 11.534335 | 5.767167 | 17.301503 | 8.650751 |
| order-status | 1.378176 | 3.953217 | 4.456447 | 12.845055 | 9.699327 | 17.301503 |
| payment | 2.637540 | 0.613991 | 11.534335 | 2.293759 | 17.301503 | 3.735551 |
| stock-level | 5.553092 | 9.129044 | 13.107199 | 28.311551 | 19.398655 | 36.700159 |

Axiom delivered 0.6322 times Rocks measured throughput at 96 callers. Its own throughput was 1.3508 times the accepted 16-caller result. The earlier 16-caller comparison did not establish system saturation or performance at 96 callers. The modifying-transaction gap remains unresolved; this benchmark does not finish the parent optimization task.

Next: the prepared 120-second all-five CPU and scheduler-wait continuation on the completed Axiom population, with exact ordinal continuity and before/after/reopen checks. Attribute common costs and releasing owners, implement the supported change, then evaluate a fresh 96-caller Axiom candidate against this retained control.

Attempt latencies include conflicts; histogram quantiles are upper bounds. Per-type commit rates under the fixed mix are not isolated type capacities. CPU coverage gaps are explicit in paired-comparison.json. Process I/O includes maintenance. These are independent closed-loop histories and one paired trial. Axiom uses raw nvme2 and Rocks uses its established filesystem/allocator profile. This is an ordered-KV relational workload, not SQL or a certified TPC-C result.
