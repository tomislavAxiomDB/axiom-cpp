# First 5B read-only offered-load curves

Completed 2026-09-26. Exploratory single trials, not repeated headline results.
The comprehensive evaluation remains open; initial mixed curves also completed.

## Contract and validity

Each engine receives a fresh 5B-record load, followed by six 180-second C phases
on one continuously open database: 100k, 200k, 350k, 500k, 650k, 800k arrivals/s.
Independent Poisson arrivals, seed 2026092601, standard Zipfian selection over
the initial loaded key domain, 96 service workers, bounded 65,536-request queue.
Queue-full requests are rejected and counted, not silently postponed or omitted.
All three generated 468,016,336 requests with stream hash 249813661087010690.
All native validations, permission restoration, and result/analysis manifests
passed. Every point passed the producer-p99 <=100us qualification rule. That
rule checks the generator; it is not an application response-time SLO.

All WAL off and direct I/O. Axiom: sharing ON, default idle-tail `drain`,
608 MiB pipeline, 64 KiB obligatory cache, FPR target .025. Rocks: tuned settings
and 64 KiB block cache. Splinter: tuned settings and 6 GiB unified cache. This is
not a bounded-tail-policy comparison or a durability-throughput comparison.

## Load and lifecycle

| Engine | Load inserts/s | Load seconds | GNU time RSS HWM GiB | Cleanup seconds |
|---|---:|---:|---:|---:|
| Axiom | 3,565,930.782 | 1,402.158456 | 8.073074 | 6.418660 |
| RocksDB | 1,179,411.317 | 4,239.403107 | 10.416885 | 19.827200 |
| SplinterDB | 4,161,710.105 | 1,201.429190 | 8.103069 | 0.690677 |

Splinter's highest live `/proc/PID/status` VmHWM observed by the agent was
8,504,436 KiB = 8.110462 GiB, slightly above GNU time's final 8,496,684 KiB.
Retain both sources; do not erase the higher observation or call either final RSS.
Whole-process CPU in summary.json includes load and workload, so it cannot be
divided by read count to claim workload-only CPU/read.

Load-to-workload preparation is separate from load and final cleanup. Recorded
`prepare_for_run` time is4us Axiom,27us Rocks,1,887,986us Splinter. Splinter's
established recipe closes/reopens once here to switch background workers32→16;
the six offered-rate phases themselves have no reopen. Do not claim identical
post-load maintenance history across engines or omit that preparation cost.

## Completed throughput

Reads completed by their admission-phase deadline, divided by 180 seconds.
Accepted requests completing after that deadline are retained separately in the
raw results and summary; do not count them as if completed inside the phase.

| Offered reads/s | Axiom completed/s | Rocks completed/s | Splinter completed/s |
|---:|---:|---:|---:|
| 100,000 | 100,024.256 | 100,024.261 | 100,024.222 |
| 200,000 | 199,992.639 | 199,992.572 | 199,992.583 |
| 350,000 | 350,011.211 | 350,011.139 | 348,343.083 |
| 500,000 | 500,029.722 | 399,129.572 | 348,143.189 |
| 650,000 | 650,013.639 | 399,113.250 | 348,268.056 |
| 800,000 | 790,589.317 | 399,063.972 | 348,184.211 |

Small differences above/below nominal offered rates reflect Poisson counts.

## Overload outcomes and response tails

Response is scheduled-arrival to completion, including generator and queue delay.
Percentiles cover completed accepted requests; rejected requests are explicitly
shown rather than mixed into a successful-response histogram.

| Offered/s | Axiom rejected % | Rocks rejected % | Splinter rejected % | Axiom p99 ms | Rocks p99 ms | Splinter p99 ms |
|---:|---:|---:|---:|---:|---:|---:|
| 100,000 | 0 | 0 | 0 | 1.291 | 1.811 | 1.190 |
| 200,000 | 0 | 0 | 0 | 0.427 | 0.514 | 0.881 |
| 350,000 | 0 | 0 | 0.3725 | 0.330 | 0.353 | 191.359 |
| 500,000 | 0 | 20.1059 | 30.3026 | 0.173 | 168.191 | 191.615 |
| 650,000 | 0 | 38.5432 | 46.3654 | 0.211 | 168.191 | 191.487 |
| 800,000 | 1.1331 | 50.0726 | 56.4324 | 87.039 | 168.319 | 191.487 |

At 500k offered/s, native-operation execution p99 is 169us Axiom, 574us Rocks,
and 1092us Splinter. The large competitor response tails are predominantly
queue waiting under overload, not 168–192ms native Get execution.

The highest tested zero-rejection point was 650k/s Axiom, 350k/s Rocks, and
200k/s Splinter. Splinter is close to 350k/s but did reject 234,712 requests
there; do not call it rejection-free. Saturated throughput on this grid is
roughly 791k/399k/348k respectively, with the rejection fractions above.

These are chronological increasing-rate trials. Cache warming, maintenance and
prior accepted backlog carry forward. In particular the falling early latency
does not establish that a higher offered rate intrinsically improves service.
Independent steady-state points, confidence intervals, latency-SLO capacity,
concurrency scaling, mixed traffic and headline repetitions remain separate work.

## Evidence

Root `/home/ubuntu/axiom-offered-curves.20260926.hh85prv6/c.c-hh85prv6/runs/`:

- `axiom-on-c-hh85prv6`: completed 02:35:55Z.
- `rocks-c-hh85prv6`: completed 04:09:03Z.
- `splinter-c-hh85prv6`: completed 04:48:37Z.

Each contains `summary.json` (full per-operation histograms, counts, timing and
resource evidence), `OFFERED-RESULTS.md`, `offered-intervals.jsonl`, original
configuration/binary provenance, and checked results/analysis manifests.
The completed continuation record is
`/home/ubuntu/axiom-offered-resume.20260926.nvzgpgtk/status.json`.
