# Shared transactional write contention

Fresh999,561,142initialkeys; approved96transaction callers/16loaders, 600seconds recorded warmup+1800measurement. Compare the completed matched 212852 Axiom and batched Rocks arms, with all established engine profiles preserved. Independent histories, one trial, no significance claim.

| Metric | Candidate | Prior Axiom96 | Batched Rocks96 |
|---|---:|---:|---:|
| Load inserts/s | 3415604.606108 | 3450567.577138 | 1792847.349216 |
| Recorded warmup commits/s | 47364.958183 | 33363.958486 | 52907.610274 |
| Measured commits/s | 47144.641597 | 33020.730426 | 52234.724766 |
| All 40-minute commits/s | 47199.885454 | 33106.729066 | 52403.190514 |
| Mixed CPU cores | 24.619997 | 14.852221 | 17.229269 |
| CPU ms/commit | 0.521611 | 0.448616 | 0.328783 |
| Peak RSS GiB | 4.846840 | 3.910820 | 10.529701 |
| Read B/commit | 39810.402 | 33750.411 | 36670.533 |
| Write B/commit | 11458.467 | 9077.972 | 16554.999 |
| close seconds | 1.093243 | 1.012511 | 0.158801 |
| reopen seconds | 58.174200 | 50.311860 | 0.840487 |
| final-close seconds | 0.736218 | 0.645614 | 0.165464 |

All-attempt measured latencies, ms. Quantiles are histogram upper bounds. Fixed-mix class rates are not isolated capacities.

| Type | Candidate mean/p99/p99.9/max | Prior Axiom96 mean/p99/p99.9/max | Rocks96 mean/p99/p99.9/max |
|---|---:|---:|---:|
| all attempts | 2.023826 / 11.010047 / 22.020095 / 156.506178 | 2.888524 / 11.534335 / 17.301503 / 84.956912 | 1.827350 / 12.845055 / 25.165823 / 68.621092 |
| new-order | 1.977160 / 6.553599 / 10.485759 / 97.530250 | 2.938317 / 11.534335 / 17.301503 / 71.090922 | 1.696752 / 5.767167 / 8.650751 / 68.621092 |
| payment | 1.324519 / 5.636095 / 8.126463 / 94.928164 | 2.637540 / 11.534335 / 17.301503 / 84.956912 | 0.613991 / 2.293759 / 3.735551 / 58.065123 |
| order-status | 2.095375 / 8.650751 / 15.728639 / 97.356591 | 1.378176 / 4.456447 / 9.699327 / 31.395126 | 3.953217 / 12.845055 / 17.301503 / 52.843581 |
| delivery | 3.457560 / 10.485759 / 17.301503 / 123.536094 | 3.876095 / 12.582911 / 18.350079 / 70.816012 | 6.914049 / 21.495807 / 27.787263 / 44.416690 |
| stock-level | 8.563926 / 26.738687 / 42.991615 / 156.506178 | 5.553092 / 13.107199 / 19.398655 / 84.652720 | 9.129044 / 28.311551 / 36.700159 / 56.610885 |

| Mean latency change | Versus prior Axiom96 | Versus Rocks96 |
|---|---:|---:|
| new-order | -32.711% | +16.526% |
| payment | -49.782% | +115.723% |
| order-status | +52.040% | -46.996% |
| delivery | -10.798% | -49.992% |
| stock-level | +54.219% | -6.190% |

Negative mean changes are improvements. Each comparison names its baseline; aggregate means and individual operation means are separate.

Implementation: point batches use the existing common pacing clock before acquiring preparation locks, then use shared preparation even under pressure. Capacity/rotation and multi-shard ownership remain exclusive, and atomic publication remains fenced. The exact-key manager stages nodes and temporary-owner descriptor capacity before its global mutex, transfers ownership under the mutex, extracts released nodes and reclaims them afterwards. Full-key/range conflicts, deadlocks, shutdown, all-or-none failures, stable rehash references and memory bounds remain.

Qualification: deterministic pressured-batch overlap and allocator/reclamation overlap, expected failure against the old key manager, allocation-failure rollback for temporary and persistent owners, batch/history/transaction/range/recovery gates and four finite async-pwrite failures; both relational models/history/reopen and unchanged production preflights. Frozen inputs/libraries and all tracked process/observer exits are verified before comparison.

Performance acceptance and the remaining parent objective are recorded separately after inspecting slow windows, all five means/tails, resource costs, routing and both closes/reopen. A completed benchmark alone is not acceptance.

Native packet: `/mnt/nvme1/axiom-relational-write-contention.20261009.000018`.

Status: functional/frozen-input checks PASS; performance improvement is partial and the parent objective remains active. CPU per commit rose16.3%; OrderStatus and StockLevel regress against prior Axiom, and NewOrder/Payment still trail Rocks. Residual common CPU/wait attribution is the next executable action. No resource configuration changes or new competitor run.
