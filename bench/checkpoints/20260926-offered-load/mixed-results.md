# Initial 5B mixed offered-load comparison

All three arms completed and validated, 2026-09-26. Single chronological trials,
not repetitions or independent steady-state rate points. Parent evaluation is
unfinished. Read-only comparison: [c-results.md](c-results.md).

## Contract

Fresh 5B load, 16 load workers, 96 service workers; WAL off and direct I/O.
Six consecutive 180-second phases with independent Poisson arrivals, a bounded
65,536-request queue and explicit rejection. One open database; no settling,
reopen or reset between phases. Mixed traffic: 50% Get, 20% overwrite, 10% new
insert, 10% client Read+Update RMW, 10% scan (uniform length1..100). Standard
Zipfian on the initial loaded key domain, same serialized records and seed.

Axiom: sharing ON, default idle-tail drain, 608MiB pipeline, 64KiB obligatory
cache floor, target FPR2.5%. Rocks: tuned64KiB block cache. Splinter:6GiB unified
cache, qualified scan-lock fix. Memory settings are not whole-process RSS caps.

All arms generated387,006,770 arrivals, stream hash3052533623314549405.
Identical offered streams do not imply identical accepted mutations: rejection
changes subsequent database state. Load maintenance, cache history and accepted
writes carry forward. Later phases are not independent fresh-database points.

Initial load-to-workload preparation is not identical across engines: recorded
`prepare_for_run` time is5us Axiom,25us Rocks,2,589,159us Splinter. Splinter's
established load32/run16 background-worker recipe closes/reopens once during
this preparation; no reopen occurs between the six rate phases. This cost is
separate from load time and final cleanup, and its maintenance effects remain
part of the post-load comparison caveat.

## Completed throughput and rejection

Throughput counts successful transactions completed by their phase deadline.
Late accepted completions are retained separately in raw results, not credited
to per-window throughput. Rejected arrivals are not successful work.

| Offered tx/s | Axiom tx/s | Rocks tx/s | Splinter tx/s | Axiom rejected % | Rocks rejected % | Splinter rejected % |
|---:|---:|---:|---:|---:|---:|---:|
|100000|99618.094|100024.172|100024.222|0.406046|0|0|
|200000|199992.639|199992.572|199992.622|0|0|0|
|300000|285648.378|296748.778|298022.311|4.665872|1.087289|0.583641|
|400000|377701.633|332732.111|304470.472|5.574089|16.725432|23.790901|
|500000|480536.222|332979.550|300745.133|3.896942|33.334116|39.780721|
|650000|519087.006|331940.050|308962.172|20.083140|48.875359|52.410476|

Axiom completes more useful transactions at400k and above, with fewer rejected
arrivals. This is not a claim of rejection-free sustainable519k/s or universal
latency superiority. Small deviations around target reflect Poisson arrivals.

## Response latency

Response starts at scheduled arrival and includes producer delay, queue wait and
engine execution. Histograms below describe completed requests; rejections are
separate outcomes. Full per-class p50/p95/p99/p99.9 and execution/queue histograms
are preserved in each summary.json and OFFERED-RESULTS.md.

| Offered tx/s | Axiom Get p99 ms | Rocks Get p99 ms | Splinter Get p99 ms | Axiom Scan p99 ms | Rocks Scan p99 ms | Splinter Scan p99 ms |
|---:|---:|---:|---:|---:|---:|---:|
|100000|698.367|175.103|1.315|706.047|180.479|1.466|
|200000|101.311|0.753|1.267|103.167|3.771|1.626|
|300000|325.375|292.095|257.279|327.167|294.655|257.791|
|400000|311.039|310.783|281.087|312.575|313.855|282.111|
|500000|291.071|326.399|299.263|292.607|329.727|300.031|
|650000|335.359|306.431|282.111|337.151|309.247|282.879|

At500k offered, native Get execution p99 is615/580/1766us and Scan execution
p99 is4005/3829/2553us (Axiom/Rocks/Splinter). Overloaded response tails must not
be misreported as individual engine-call durations. Every generator point
qualified: maximum producer p99 across phases12/6/4us, below100us measurement
gate. That gate is not an application SLO; no arbitrary latency winner assigned.

## Post-load debt

The initial100k Axiom phase explicitly overlaps load compaction. Workload epoch
unix_us1790399603924762. Bucket49 merge producers began1790399598978003
(-4.946759s), completed1790399642899668 (+38.974906s), then routing drain took
1.916474s. This proves inherited work crosses the boundary, not that this one
merge explains every delay. Preserve the73,106 initial rejections and classify
the point as post-load transient; do not present it as settled100k capacity.
Later episodes require their own timeline attribution.

Aligned existing resource samples provide additional context: across the whole
first180s step, Axiom scan telemetry records107,473,723,392 compaction-read bytes
and105,682,477,056 compaction-write bytes (~100.09/98.42GiB). Mean runs visited
per scan fall from13.95 in that first step to6.81 in the second (roughly7 in
later phases). These are phase-wide counters, not solely the inherited bucket49
merge. Nearest scan samples differ from first-phase boundaries by-26.155/+94.758ms.

Process CPU during that first phase averages10.04 logical-core equivalents;
device reads/writes1.175/0.609GiB/s. At650k offered: Axiom21.20 cores and
2.281/0.219GiB/s; Rocks17.44 cores and1.745/0.218GiB/s; Splinter19.56 cores and
2.115/0.056GiB/s. This includes driver and background work and does not isolate
foreground CPU cost. Resource windows use nearest250ms samples, with maximum
absolute boundary error124ms across these trials; not full-process load+run
CPU totals. Reproduce using report_phases.resources on each summary, supplying
logical_transactions=completed to the compatibility input and discarding its
cpu_us_per_admitted_tx field (admission-cohort counts are not exact window
completion counts under open-loop backlog). Do not interpret these counters as
proof that one device or one CPU component alone is the bottleneck.

## Load, whole-process memory and cleanup

| Engine | Load inserts/s | Load seconds | GNU-time RSS HWM KiB | HWM GiB | Cleanup seconds |
|---|---:|---:|---:|---:|---:|
|Axiom|3583035.862172|1395.464682|8497136|8.103500|7.90323|
|Rocks|1181939.940221|4230.333395|10864856|10.361534|9.06326|
|Splinter|4222644.198752|1184.092186|8797584|8.390030|1.01692|

HWM is the whole-process high-water mark, not final RSS. Resource TSVs retain
timelines. CPU totals include load and cannot be divided by workload operations
to infer workload-only CPU/op.

## Evidence

Result prefix:
`/home/ubuntu/axiom-offered-curves.20260926.hh85prv6/m1.m1-hh85prv6/runs/`

- `axiom-on-m1-hh85prv6`
- `rocks-m1-hh85prv6`
- `splinter-m1-hh85prv6`

Each has native summary/validation, raw phases.jsonl, interval counts,
resource samples, command/config/provenance, completion and analysis SHA256
manifests. Authoritative six-arm comparison and manifest:
`/home/ubuntu/axiom-offered-resume.20260926.nvzgpgtk/comparison.json` and
`comparison-results.sha256`. Original coordinator's HALTED state is historical;
the explicit continuation completed all unlaunched arms without repeating Axiom C.
