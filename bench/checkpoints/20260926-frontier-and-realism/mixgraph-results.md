# Initial 5B MixGraph comparison — complete

Completed 2026-09-27T00:24:28Z. All three arms exited 0, passed native/output
validation, restored device permissions, and passed every generator-lag gate.
Coordinator `axiom-ycsb-mixgraph-otas8dp2.service` is inactive with durable state
`MIXGRAPH_INITIAL_COMPLETE`. This completes the initial MixGraph comparison,
not the comprehensive evaluation or its repetitions.

Evidence root: `/home/ubuntu/axiom-mixgraph.20260926.otas8dp2`.
Exact data: `comparison.json`, protected by `comparison-results.sha256`.
Per-engine roots under `mixgraph.mixgraph-otas8dp2/runs/`:
`axiom-on-mixgraph-otas8dp2`, `rocks-mixgraph-otas8dp2`,
`splinter-mixgraph-otas8dp2`. Each retains `summary.json`, `OFFERED-RESULTS.md`,
raw phase/resource logs and completed/analysis manifests. All three completed
and analysis manifests, plus the comparison manifest, were rechecked successfully.

## Contract and limits

One trial per engine: fresh 5B complete-keyspace load, 16 load workers, 96 service
workers, WAL off, direct I/O. MixGraph-derived Prefix_dist adaptation: 83% Get,
14% existing-key Put, 3% Seek/scan; 48-byte ordered keys, variable update sizes
and scan lengths, spatial locality. Initial serialized KV is 105 bytes, versus
142 bytes in the earlier fixed-record YCSB experiments; do not interpret this
load-rate difference as an engine optimization. See `MIXGRAPH.md` for all model,
population, serialization and zero-Seek adaptations.

Six chronological 180-second Poisson offered-rate steps, on each continuously
open workload database: 100k, 200k, 350k, 500k, 350k, 200k tx/s. These are our
stepped demand profile, not the paper's sine/diurnal demand. Front-end queue
capacity is 65,536; rejection means not admitted, not an engine failure or
timeout. Accepted operations can finish after their originating step. Histories
therefore differ after overload despite identical offered requests.

Every engine received 306,012,885 requests with exact integer stream hash
`5413969127121261316`. Earlier live checkpoint text printed
`5413969127121262000` after floating-point JSON conversion; that was a display
precision error, not a stream difference. Preserve 64-bit hashes as integers or
strings when extracting them.

Axiom: sharing on, 608MiB pipeline, 64KiB obligatory cache, target FPR 2.5%.
Rocks: 64KiB block cache. Splinter: 6GiB unified cache. These are not equal total
memory allocations; compare measured whole-process HWM below. Generator/native
telemetry memory is included. All generator p99 values were 4–9us, below the
predeclared 100us qualification limit. Qualification is not an application SLO.

## Throughput and memory

| Metric | Axiom sharing ON | RocksDB | SplinterDB 6GiB |
|---|---:|---:|---:|
| Load inserts/s | 4,003,571.586 | 1,314,598.857 | 4,829,236.810 |
| Load seconds | 1,248.884875 | 3,803.441614 | 1,035.360285 |
| Whole-process RSS HWM GiB | 7.988369 | 9.898849 | 8.644005 |
| Workload completed operations | 290,998,070 | 265,762,545 | 248,203,546 |
| Workload rejected arrivals | 15,014,815 | 40,250,340 | 57,809,339 |
| Whole-workload completed tx/s, including accepted tail | 269,441.088 | 246,070.933 | 229,813.385 |
| Workload elapsed seconds | 1,080.006291 | 1,080.024128 | 1,080.022150 |
| Cleanup seconds | 7.804540 | 9.598350 | 1.855770 |

HWM is process lifetime maximum, not final RSS and not just cache capacity.
Exact maxima in KiB: Axiom 8,376,412; Rocks 10,379,696; Splinter 9,063,896.

Each cell below is **originating-step requests completed by that step's deadline
per second / fraction of offered requests rejected (%)**. Accepted late tails
are excluded from that throughput metric but included in total completion above.
Lower-demand points are arrival-capped, not maximum-capacity measurements.

| Offered tx/s | Axiom tx/s / rejected % | Rocks tx/s / rejected % | Splinter tx/s / rejected % |
|---|---:|---:|---:|
| 100,000 | 100,024 / 0 | 100,024 / 0 | 100,024 / 0 |
| 200,000 | 199,993 / 0 | 199,992 / 0 | 199,993 / 0 |
| 350,000 | 349,801 / 0.060 | 325,134 / 7.003 | 293,675 / 15.991 |
| 500,000 | 420,214 / 15.889 | 325,429 / 34.845 | 291,782 / 41.574 |
| 350,000 return | 346,273 / 1.073 | 324,800 / 7.103 | 292,356 / 16.372 |
| 200,000 return | 199,985 / 0 | 199,985 / 0 | 199,985 / 0.000008334 |

The last Splinter step rejected exactly 3 arrivals, not zero. Slightly greater
than nominal rate at 100k is the realized Poisson arrival count, not over-serving.
At 500k offered, Axiom's deadline-completed throughput is 29.1% above Rocks and
44.0% above Splinter. This is not a rejection-free sustainable-rate claim.
Splinter loaded fastest; Axiom has the lowest measured HWM in this comparison.

## Latency and recovery

Arrival-to-completion p99 for accepted requests, milliseconds. Rejected requests
are separate outcomes and never count as fast successful responses.

| Step | Engine | Get p99 ms | Put p99 ms | Scan p99 ms |
|---|---|---:|---:|---:|
| 200k first | Axiom | 0.412 | 0.021 | 8.663 |
| 200k first | Rocks | 0.584 | 0.090 | 31.807 |
| 200k first | Splinter | 130.815 | 128.831 | 136.575 |
| 500k | Axiom | 176.255 | 178.047 | 186.879 |
| 500k | Rocks | 288.767 | 288.767 | 292.095 |
| 500k | Splinter | 253.695 | 253.439 | 279.807 |
| 350k return | Axiom | 310.015 | 310.015 | 314.111 |
| 350k return | Rocks | 292.095 | 291.839 | 295.167 |
| 350k return | Splinter | 249.727 | 249.471 | 278.527 |
| 200k return | Axiom | 0.414 | 0.021 | 9.223 |
| 200k return | Rocks | 0.598 | 0.126 | 33.695 |
| 200k return | Splinter | 0.951 | 0.027 | 33.247 |

Axiom does not win every tail metric: returning-350k p99 is higher than both
competitors despite better completion throughput and lower rejection fraction.
Splinter's first-200k p99 also exposes a transient that sparse empty-queue status
samples and zero rejection do not rule out; no root cause is established here.
Native execution versus queueing distributions are retained in each summary.

At 500k->350k, Axiom's sampled queue cleared by 2.16s, but later overload in that
same step still produced 675,845 rejections. Rocks and Splinter remained queued
at 350k and cleared after the 200k reduction. Splinter was sampled empty 8.20s
after that transition; that is an observation bound, not an exact drain time.

These single chronological trials do not establish statistical significance,
long-term aging behavior, or causal explanations for compaction/cache effects.
Repetitions, deferred sensitivities, aging and correctness/durability coverage
remain open in the comprehensive plan. No further campaign is automatically
queued behind this completed coordinator.
