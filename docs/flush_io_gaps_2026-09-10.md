# Remaining low/medium I/O windows after V26

Parent objective: improve elapsed load throughput and reduce avoidable low-I/O
windows, without changing TRLMap structure, witness quality, routing memory or
transient bounds. V27 is a verified intermediate baseline; V28b supersedes it
as described in `aggregate_flush_service_2026-09-10.md`.
Do not substitute a local CPU reduction for an end-to-end improvement.

## Existing-run evidence, no new control

`bench/analyze_axiom_io_phases.py` integrates existing 250 ms interval-average
disk and process CPU samples. It clips intervals at trace boundaries, counts
overlapping merges once, and includes directly timed metadata/retirement records.
Priority is producer, drain, metadata, retirement, width rewrite, then none.
The whole-load boundary uses the memory-ledger epoch plus measured load runtime;
this is approximate and the sampler misses roughly the first second. Short
phase slices inherit the enclosing sample's average, not a finer observation.

| Disjoint sampled phase seconds | V24 | V26 |
|---|---:|---:|
| Merge producer active | 344.798 | 324.758 |
| Routing drain without producer | 67.030 | 60.499 |
| Metadata | 6.294 | 6.040 |
| Retirement | 18.324 | 16.438 |
| TRL width rewrite | 3.762 | 3.418 |
| None of these phases | 405.845 | 420.270 |

V26 producer-active intervals average 5.503 GiB/s combined read/write and
15.42 CPU cores. All intervals with neither a producer nor a routing drain
(446.166 s, including metadata/retirement/width rewrites) average 1.034 GiB/s
and 9.42 cores. This is not a claim that no useful work happens there: clients
and memtable flushes are active outside the listed compaction phases.

V26's final large merge is bucket35, output426,192,336/residents913,273,648.
Bucket IDs recycle, so population and the particular trace occurrence matter.

| Phase | Seconds | Combined GiB/s | CPU cores | Disk busy |
|---|---:|---:|---:|---:|
| Producers | 22.502261 | 5.698 | 12.12 | 95.1% |
| Routing drain | 2.263757 | .831 | 17.21 | 47.0% |
| Metadata | .453185 | .100 | 1.54 | 80.4% |
| Retirement | .964319 | .056 | .20 | 86.9% |

The producer has only .048 s of sampled time below3GiB/s. Adding read-preparation
concurrency would not directly fix this merge's post-producer gap. Its partial
hash-domain batches depend on the last lexicographic producers; admitting them
earlier trades against extra chunk repacks. It is not an unexplained idle pool.

A representative nonproducer gap at Unix1789036306.97..1789036308.22 averages
.196GiB/s,7.84cores,7.5%busy. At1789036307.416 all24 routing workers and all8
range workers are asleep, and the read owner is polling without work. Clients
are pacing; flush primary/temporary workers are active. Memory samples show
immutable sets still resident and the608MiB pipeline filling, not a demonstrated
empty flush queue. Do not label this evidence as proof of flush starvation.

Reference runs/profiles:

- V24 `/mnt/nvme1/axiom-streaming-v24-elastic-2b.20260910T073028Z.EEjx4W`,
  `/home/ubuntu/axiom-profiles/axiom-streaming-v24-elastic-2b.0zmaWO1f`.
- V26 `/mnt/nvme1/axiom-streaming-v26-read-wake-2b.20260910T101829Z.u78vc3`,
  `/home/ubuntu/axiom-profiles/axiom-streaming-v26-read-wake-2b.X2VsmytY`.

## Selected candidate: flush packed insertion kernel

`PutHashBatchSection`, used by memtable flushing, still discovers each old
runend and separately copies each old run with `CopyBitsAcross`. Published
compaction insertion already coalesces unchanged intervals and uses the bounded
`CopyPackedRouteRuns` word-copy helper. Bring that approach into ordinary flush
insertion, retaining sort, fanout, section slicing, deferred migration fallback,
all allocations/pins/locks, exact entry ordering and publication boundaries.
No new per-record workspace or simultaneous replacement chunk is permitted.

V26 reports151.225 s of aggregate flush routing wall time across2392 flushes;
this is opportunity evidence, not independently additive CPU or a promised
wall-time saving. Validate independently decoded packed bytes, migration,
concurrent readers, memory accounting, recovery and scans before the100M gate
and one candidate2B load with the existing250ms profile and unchanged parameters.

## Other candidates, not implemented

- Global write pacing takes a per-flush EWMA, not aggregate concurrent drain
  capacity. A completion/busy-time estimator could remove an unjustified
  conservative throttle. The sampled gap does not establish that this is the
  only bottleneck. Keep hard memory, immutable-set and physical-run gates.
- Flush insertion still uses four-way temporary-thread fanout and at most two
  simultaneous splits, chosen on an older8-core host. Increasing this is not
  automatically memory-neutral: each extra section can own another replacement
  chunk and a deferred migration vector. Any higher fanout needs exact funding.
- Cohort-level source invalidation can replace repeated directory fsyncs and
  fragment scans, but eliminating all retirement time is only a roughly2% upper
  bound. Preserve durable invalidation before deleting any source SST.

## Candidate implementation and observability

V27 changes only the prepend/default resident-copy kernel in
`PutHashBatchSection`, plus a bounded word store for newcomers. Append retains
its existing run loop, and entries wider than64 bits retain field-wise stores
and scalar copies. First-touch replacement still clears the bitmap and reads
zero old entries; later replacement batches retain earlier newcomers. Exactly
the existing allocations, section/fanout limits, migration deferral, old/new
pins and atomic chunk publication remain.

Six optional cold-path `PhaseTrace` marks in `FlushMemtables` distinguish sort,
prepare, production, pre-route tail, routing and final commit. They use the
existing opt-in trace mechanism and do not change I/O or durability order.
Default old-run analysis remains unchanged; optional flush classification can
subdivide V27's otherwise-unclassified time. This extra timing is an observation
difference from V26 and its overhead must not be described as zero.

Before the candidate, V26's completed286GiB `db` directory was removed under
the user's standing old-store cleanup authorization. Latest status was EXIT0
at10:35:33UTC; the unit was inactive/MainPID0/success and PIDs1075866/1076154
absent before deletion. Free space641GiB afterwards. Logs, profiles, frozen
binary and source patch remain; the removed store is not recoverable there.

## V27 validation and active representative run

Release engine build passed. The24 migration, recovery, scan, reader, route,
memory and flush CTests passed (8.66s); the independent `trl_flush_packed`
byte oracle and `trl_governor_freeze` then passed with
`AXIOM_TRLMAP_VALIDATE=1`. CMake needed regeneration for the newly added
target; the initial missing-target invocation was not a test failure.

Frozen packet `/mnt/nvme1/axiom-streaming-v27-flush-packed-engine.Z2fNHhUC`:
binary SHA256 `280024afa85eed248f1d7662a70de327aabe9ed887f3aea3dcdf878b09e70dc7`;
source patch SHA256 `c17f68b392385742406f686230d4a1886f398a540e66fa85a36b597f51d17068`.
Includes base commit, tracked and untracked source changes, and build/test logs.

Gate `/mnt/nvme1/axiom-streaming-v27-flush-packed-gate.20260910T135951Z.8ltPiA`
completed EXIT0 at14:00:53UTC. Load100M in34.6713s (2.88423M/s), workloadE1M
in25.6162s (39,037.9/s), cleanup1.39263s. Scans949,948 /47,992,395items,
scan/database/decode errors0. RSS822,460KiB, CPU432.15+120.43=552.58s.
226 complete305-column ledger rows; final logical=physical100,050,052,
duplicate/staging/retiring/migration0, memtable/workspace reservations0,
RSS/VA reconciliation0, route stability1.17 streaming merges,0 cap violations,
max gate8,388,388B. Load improved2.7% versus V26 gate but scans were slower;
the gate is correctness evidence, not an across-the-board performance claim.

Representative candidate launched14:01:29UTC:
`/mnt/nvme1/axiom-streaming-v27-flush-packed-2b.20260910T140129Z.GSnFwV`;
unit `axiom-ycsb-range-e-streaming-v27-flush-packed-2b-20260910T140129Z.service`,
runner1120038. Same16clients, no cache,608MiB pipeline, routing geometry,
exact-K and250ms light profiling as V26; full pre/post calibration retained.
No new control. Source/build/test activity was frozen for the representative run.

V27 YCSB PID1120421; profile
`/home/ubuntu/axiom-profiles/axiom-streaming-v27-flush-packed-2b.QY8FHAQk`.
Load began14:03:01UTC. Pre calibration R357.5/W3323.7MiB/s;
mixed134.8R+3258.9W=3393.7MiB/s (not a sequential-compaction ceiling).

### Matched first400s, interim observation

V26 ledger epoch1789035601.190; V27 epoch1789048981.235. Sampled398.968s
and398.964s respectively. V26 keys981,181,792; V27 keys1,005,551,875 (+2.48%).

| Bandwidth bin | V26 seconds | V27 seconds |
|---|---:|---:|
| Below1GiB/s |119.470|106.504|
|1–3GiB/s|105.746|116.711|
|At least3GiB/s|173.752|175.749|

Severe low bandwidth decreases13s, but most of it moves to medium bandwidth:
combined time below3GiB/s decreases only2s. Do not claim continuous saturation.
V27 optional flush-priority classification attributes79.47/82.14 low/medium
seconds to flush production,4.97/4.52 to flush routing,.94/2.40 to sorting,
and5.24/2.11 remain unclassified. These are classifications under overlapping
phase precedence, not exclusive CPU/I/O ownership or a completed-run result.

Representative V27 production window1789049106.688470..1789049108.089069
(load125.453..126.854s) is1.401s entirely flush-production precedence:
.910GiB/s,9.34cores,42%busy. Direct trace overlap establishes1–2 simultaneous
flush producers, mean1.50. Two snapshots show2 runnable primary flush threads,
6 sleeping primaries, and all24routing/8range/4coordinator workers asleep.
Two temporary writer threads are present, one waiting for work and one in
disk wait. Nearest one-second sample attributes6.03cores to foreground/client
threads,1.57 to primary flush threads,.57 to sorting,.28 to routing. Sampling
does not resolve all buffer-acquisition/fsync time within production.
Do not infer job counts from382MiB immutable ownership: different memtable sets
can have different sizes, and8 configured workers are not8 simultaneously
funded large sets within the608MiB cap.

The source confirms a global `write_pace_ns_` consuming an EWMA of individual
flush bytes/duration (`database.cpp`, `ApplyWriteBackpressure` and
`FlushMemtableSets`). This semantic mismatch is a candidate for increasing
useful concurrency; it is not by itself proof of aggregate throughput gain.
Any correction must use union busy time, successful retired bytes, bounded
constant state, burst-safe smoothing and an aggregate-appropriate stale period;
all hard gates stay unchanged. A separate same-page serialization fast path
can avoid the five-slice page-spanning state machine for most145-byte benchmark
records without any new buffer. Neither follow-up is implemented during V27.

### V27 completed load: end-to-end bandwidth-window evidence

V27 completed 2B inserts in815.185s (2.45343M/s), cleanup7.13271s,
process exit0. V26 took832.455s plus7.90549s cleanup. V27 therefore saves
17.270s of foreground load time and18.04278s including cleanup; respective
throughput gains are2.1185% and2.1941%. Full-service post-calibration was still
running when this analysis was recorded; these are database-process results.

Whole-load integration uses the ledger epochs and measured load runtimes:
V26 Unix1789035601.190..1789036433.645;
V27 Unix1789048981.235..1789049796.420. The initial approximately1.03s
of each run precedes the sampler. The remaining831.422951s and814.148592s
are covered, respectively. Same thresholds and default phase precedence:

| Combined read/write bandwidth | V26 seconds | V27 seconds | V27 minus V26 |
|---|---:|---:|---:|
| Below1GiB/s |306.675710|273.652862|-33.022848|
|1–3GiB/s|197.241476|211.739667|+14.498191|
|At least3GiB/s|327.505765|328.756063|+1.250298|
|Combined below3GiB/s|503.917186|485.392529|-18.524657|

V27 reduces both elapsed load time and low/medium-bandwidth duration; this is
not merely a CPU-only kernel result. It still does not continuously saturate
the disk: much of the below1GiB/s reduction moves into1–3GiB/s. Average combined
bandwidth rises2.821695→2.881696GiB/s; process cores12.253789→12.419771 and
busy percentage62.334172→63.326999. Rates and work attribution are not
controlled independently, so this is not proof of one isolated causal path.

| Default disjoint category | V26 seconds | V27 seconds |
|---|---:|---:|
|Merge producer|324.757581|324.713718|
|Drain without producer|60.499038|59.697035|
|Metadata|6.040427|6.255627|
|Retirement|16.437559|15.735823|
|TRL width rewrite|3.418249|3.407889|
|None of these categories|420.270097|404.338500|

Optional V27 flush classification subdivides only the final category above.
Priority inside it is production, routing, sorting, pre-route preparation,
preparation, commit, then none. Concurrent flushes may be doing different
things; this is disjoint classification, not exclusive CPU/I/O attribution.

| V27 flush category | Total seconds | Below1GiB/s |1–3GiB/s |
|---|---:|---:|---:|
|Produce|345.421844|198.620896|138.700759|
|Route|28.319978|18.451780|8.599784|
|Sort|9.389371|3.632060|4.903037|
|Prepare-route|0.091747|0.042339|0.042171|
|Prepare|1.603657|0.954142|0.484927|
|Commit|1.685497|0.971709|0.586689|
|Remaining none|17.826405|11.921873|4.719809|

Flush production remains the largest classified opportunity, averaging
1.061968GiB/s,9.383822cores and43.651142%busy. Its category includes overlapping
foreground activity and does not identify the serializing instruction or
prove that more flush jobs can be funded inside the existing memory cap.

The final large V27 merge is identified by output428,356,144 and resident
910,275,376 entries, not by a globally unique bucket ID. Its particular
bucket-32 occurrence is run.log30579–30616, with128 batches,1024 inner tasks,
8 mutation lanes and4 fill lanes. Whole merge26.74s; split-demand worker-wall
69.87s and insertion worker-wall89.65s are overlapping summed timers.

| Final V27 merge phase | Exact seconds | Combined GiB/s | CPU cores | Busy percent |
|---|---:|---:|---:|---:|
|Producer|21.599995|5.925925|12.016947|94.160276|
|Drain|2.471730|0.812108|17.247095|46.606506|
|Metadata|0.487624|0.107447|1.380153|79.493198|
|Retirement|1.073184|0.283985|1.116398|80.300559|

Exact windows in Unix seconds: producer1789049702.264725..1789049723.864720;
drain1789049723.864727..1789049726.336457;
metadata1789049726.341437..1789049726.829061;
retirement1789049726.833386..1789049727.906570. Producer time below3GiB/s
is0.099944s; the drain spends2.314966s below1GiB/s. The final producer is
faster than V26's22.502261s, but drain is longer than V26's2.263757s;
populations differ slightly. Sample interval averages include all activity
on the measured device, including other jobs during retirement.

Reproduce default comparison by passing each run/profile pair above to
`python3 bench/analyze_axiom_io_phases.py RUN PROFILE`; add `--flush-phases`
only for the optional flush breakdown. Add `--window NAME:START:END` for
the exact phase windows above. Analysis touched existing files only and did
not run another benchmark, build, or executable-source change.
