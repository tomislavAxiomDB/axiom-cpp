# Axiom comprehensive evaluation plan

Status: AUTHORIZED, IN PROGRESS. Created 2026-09-23.

Direction received 2026-10-21: implement production-style crash durability for
transactions without a dramatic transaction-performance loss, before the
production-system comparisons. Atomic WAL/replay and synchronous acknowledgement
are now explicitly authorized; other validated configuration stays unchanged.
The earlier pending implementation decision below is superseded.

Extension requested 2026-10-21: include PostgreSQL and high-performance relational
engines on datasets larger than memory, and evaluate the real-world document
and relational workload claims in the supplied Medium article. This explicitly
extends the original ordered-KV scope below. Preparation is authorized;
established Axiom configuration remains unchanged. The concrete comparison
contract is `bench/workloads/relational_comparison_contract.json`.

The initial engine order is PostgreSQL, a high-performance relational system
from the Umbra/CedarDB family subject to full-scale availability, then the
article-specific MongoDB and SQLite/libSQL/Turso comparisons. DuckDB is relevant
for joins and aggregation. Supabase and Neon use PostgreSQL; their hosted
deployment, storage and network behavior need separate end-to-end measurements.
They must not be counted as independent local storage engines or represented
by a local PostgreSQL result. No paid service, license, or external contact is
authorized by this preparation.

Start from the existing five-transaction order-processing workload: native SQL
tables, secondary indexes, joins, scans and updates must implement the same
business operations and final-state checks. Preserve the existing 999,561,142
initial entries, 96 mixed callers, 600-second warmup, 1,800-second measurement,
and Axiom resource profile. The transaction workload uses rolling-bottom ON;
the YCSB setting must not be copied into it. It is TPC-C-style, not compliant
TPC-C. Add a content/catalog document workload and analytical queries over
operational data only with explicit semantic contracts and resource profiles.

Concrete capability gap verified on 2026-10-21: the current public transaction
path rejects WAL-enabled atomic batches and synchronous acknowledgement in
`src/database_write_batch.cpp:237`. Existing relational results use WAL OFF,
optimistic transactions and `serializable=false`. They establish useful
performance and clean-reopen evidence, but cannot establish equivalence to
crash-durable PostgreSQL commits. Durable transaction logging/replay and its
crash tests are required before claiming that equivalence. Do not turn off a
competitor's durability and describe that result as a production ACID win.
Changing this implementation milestone requires the user's direction rather
than silently inserting it ahead of requested comparisons.

The article's claims are hypotheses. MongoDB supports server-side schema
validation, multi-document transactions, and data/index compression. The
Guardian migration is a documented 2018 event, not evidence by itself of a
2026 industry-wide exodus. Test malformed writes, orphan references, joins,
index selectivity, document updates, storage and total resident memory instead
of adopting the article's categorical conclusions. References and exact
claim-to-workload mappings are in the comparison contract.

Before representative launch, resolve the common total-memory allowance,
including OS page cache and all server/client processes, without silently
changing Axiom's established profile. Summing PostgreSQL backend RSS would
double-count shared mappings; record process-group/cgroup memory and shared
memory correctly. The current filesystem has only about 5 GiB free, while the
raw device retains the completed F database. No large SQL dataset can be
placed there until an explicit scratch-storage plan is ready. CedarDB
Community Edition is limited to a 64 GiB database, so it cannot be silently
substituted for a full-scale licensed run by shrinking the workload.

User objective: write a durable, comprehensive evaluation plan, then execute it.
The user wants to establish how strong Axiom really is across mixed traffic,
memory budgets, realistic data, changing demand, sustained operation and
correctness, not merely extend a favorable YCSB throughput table.

Execution checkpoint: `bench/checkpoints/20260923-comprehensive-evaluation/ACTIVE.md`.
This plan is the parent task. One completed run, failed candidate, or finished
measurement tool does not complete it. Every checkpoint must preserve the
unfinished matrix, current exact run identity, conclusions, rejected comparisons,
and the next executable action. Do not wait for another prompt after a subtask.

## 1. Questions and claim boundaries

Core algorithmic claim (user articulation, 2026-09-24): TRLMap's compact global
maplets decouple lookup routing from the tiered-versus-leveled data layout,
enabling leveled-style point-read performance with tiered-style write behavior
and a lower memory footprint than the measured competitors. Make that specific
coupling the center of the paper, rather than presenting Axiom as a collection
of tuning improvements. Establish the read, write and memory claims together,
including routing maintenance costs and the conditions where they hold. Evaluate
range-scan behavior separately; point routing alone is not proof of equal scan
cost. Engineering-mechanism ablations support, but do not isolate, this core claim.

The level decomposition is part of the succinct representation, not just a
compaction policy. TRLMap acts logically as one global quotient maplet with a
unified hash output space, physically/logically segmented to follow tier layout.
Level identity is implicit in the segment; the stored routing value names a run
within that level's routable-ID namespace rather than every run in the tree.
At a common effective fingerprint width H, different levels can choose distinct
quotient/remainder splits q_i+r_i=H. H is hash precision, not tier fanout or run
count. Account separately for routing tags, remainders, bitmap/metadata and
allocator overhead, and report effective per-run widths during regeneration.
Logical unity does not imply a lookup makes only one physical in-memory probe.
The negative-query FPR target belongs to the unified fingerprint universe, not
independently to each level. For common effective width H and uniform query
hashes, the collision probability is the fraction of that universe occupied by
distinct represented fingerprints. Partitioning those same fingerprints among
levels does not multiply this probability by level count. Physical duplicate
routes can increase candidate work without creating new distinct fingerprints;
keep FPR, candidate count, and physical lookup work separate in the explanation.

1. At comparable total memory and guarantees, how do Axiom, RocksDB and
   SplinterDB compare in useful throughput and latency?
2. Under mixed Gets, overwrites, new inserts, scans and read-modify-writes, do
   individual operation classes retain good service or interfere badly?
3. Do adaptive cache sharing, write admission and scan-sensitive folding follow
   changing demand without prolonged underuse, excessive reclamation or convoys?
4. Which improvements come from routing precision, pipeline capacity, cache
   capacity, scan policy and compaction geometry? What are their actual costs?
5. Do results hold with variable-sized records, missing keys, changing hot sets,
   different memory/data ratios, and sustained database aging?
6. What happens during cleanup, reopen, process crashes and failures near
   flush/merge publication? Which acknowledged writes are guaranteed durable?

A successful evaluation answers these questions honestly with reproducible
evidence. A speedup is not an acceptance requirement imposed on the data. Do not
manufacture wins, suppress failures, relabel unsupported features as implemented,
or weaken correctness/memory requirements to obtain better rates.

## 2. Authority and scope

The user's 2026-09-23 instruction authorizes this plan and its execution,
including the previously explained missing matched controls and shared benchmark
instrumentation. It does not authorize unrelated infrastructure changes,
commits/pushes, destructive fault injection against non-scratch storage, or
changing engine guarantees silently.

Primary comparison engines: Axiom, RocksDB, SplinterDB. Reuse prior competitor
tuning and configurations after inspecting provenance; do not start tuning from
scratch. Preserve BF-Tree results as a separately labeled high-memory comparison.
Do not resurrect the abandoned WiredTiger/LeanStore campaigns as an incidental
interpretation of "everything". Record their actual attempted configurations and
failures without claiming all designs or implementations of that class cannot
work. SQL/distributed transaction benchmarks are outside this ordered-KV study.

Database files are disposable with the user's standing permission. Source,
logs, profiles, manifests and results are not disposable. Never run `git remote -v`.
Persistence-only TRL files are not an alternative live routing representation.

## 3. Starting point and valid prior evidence

Repository: `/home/ubuntu/axiom-rolling-oversized`, branch
`perf/rolling-oversized-incoming`, base HEAD
`a2de03af10930fe208f1beaa5939a3ff6b76b1ae` plus existing uncommitted implementation.
Preserve all existing changes. The qualified shared-cache engine binary has SHA256
`124572f07efedae7ad9dc9fa1d5a1d0cb050d850b3aa493011151fe618674174`.

Completed repaired A/B/C/D report:
`/home/ubuntu/axiom-shared-cache-idle.20260923.tdwb42h0/RESULTS.md`.
Completed E/F report:
`/home/ubuntu/axiom-shared-cache-ef.20260923.3pt1_wi1/RESULTS.md`.
All six arms used fresh 5B loads, 16 load/96 workload clients, 608 MiB pipeline,
11,960,320 bytes per memtable shard, a separately funded 64 KiB obligatory cache
floor plus sharing, WAL off, target FPR 2.5%, rolling bottom and oversized-incoming
folds. Preserve exact property files rather than reconstructing unspecified
record encoding or value serialization from memory.

| Arm | Transactions | Load inserts/s | Workload tx/s | Whole-process RSS HWM GiB |
|---|---:|---:|---:|---:|
| A | 1B | 3,474,080 | 1,621,390 | 8.649551 |
| B | 1B | 3,430,500 | 922,971 | 8.495937 |
| C | 500M | 3,453,460 | 786,100 | 8.444183 |
| D | 1B | 3,441,970 | 1,176,240 | 8.483482 |
| E | 200M | 3,358,560 | 169,158 | 8.488361 |
| F | 1B | 3,425,440 | 837,992 | 8.656441 |

Historical no-sharing E=130,950 tx/s and F=803,087 tx/s used older loaders/tree
policies and different WAL/FPR settings. They are NOT matched sharing controls.
The user explicitly rejected the provisional roughly-5% F gain framing; it was
withdrawn. Matching elapsed time does not repair this confound. Prior B/C/D
no-sharing comparisons have analogous caveats. Prior sharing-policy on/on
comparisons answer a different question from sharing versus no sharing.

No benchmark from the completed E/F campaign remains active. Its last exact
predecessor was F, unit
`axiom-ycsb-postload-shared-cache-bcd-idle-ef-3pt1-wi1-f.service`, runner PID
1590634/start ticks 59748900, native PID 1591059/ticks 59755914, wrapper 1591056,
started 18:11:28Z and finished 18:57:03Z on 2026-09-23. Coordinator COMPLETE
18:57:10Z. Recheck archived manifests, inactive identities and device state before
reusing its scratch; this paragraph is not permission to terminate anything.

## 4. Common comparison contract

- Use one common logical workload definition and the same serialized key/value
  bytes, scan bounds, successful/missing-key expectations, seeds and client model.
  Share measurement changes across adapters; never optimize the harness for Axiom.
  Initial frozen-driver static trials have independently random-seeded streams:
  `utils/utils.h` and `core/uniform_generator.h` initialize thread-local generators
  from `std::random_device`. They match distributions, not exact requests or
  controlled seeds. Do not claim paired identical streams for these trials.
  The later common-driver stages must add explicit reproducible seeds/streams
  and record how concurrent insert visibility affects key selection.
- A benchmark RMW is a client Read followed by Update and counts as one logical
  transaction. Atomic RMW is not required or implied. Report its two engine calls
  separately as well as end-to-end RMW latency once instrumented. Do not give one
  engine an atomic merge/update primitive while the others perform two calls.
- Report requested and completed logical operations, successful engine calls,
  failures, scan records/bytes returned and useful payload bytes. Scan tx/s alone
  does not establish equivalent work. No failures count as successful throughput.
- Deletes are not in the current Axiom YCSB adapter (NotImplemented). Do not label
  the five-operation mix complete CRUD. Missing Gets require a deliberate expected-
  absence workload and separate status accounting, not disabling error checks.
- Separate maximum-throughput closed-loop tests from offered-rate tests. A rate
  limiter inside synchronous clients alone does not establish open-loop arrivals.
- Distinguish WAL-off, WAL-enabled asynchronous acknowledgement, and durable
  acknowledgement/group commit. Record exactly what survives a process crash
  versus power loss. Do not infer durability from a WAL checkbox.
- Use comparable direct-I/O/page-cache policies and verify actual flags. Record
  compression, preallocation/prewriting, allocation units, filesystem/raw layout,
  background workers and checkpoint policies. Charge preparatory I/O/time openly.
- Compare total measured RSS/HWM, not just buffer settings; separately account for
  OS cache, kernel I/O memory and any memory-limit mechanism. Keep device, CPU and
  NUMA placement fixed. Report configured limits and achieved footprints together.
- Same Axiom loader/build and settings except the feature under test for ablations.
  Across different engines use the same logical load/workload history, not forced
  identical tree layouts or privileged full compaction for one engine.
- Report post-load behavior and aged behavior separately. Record topology and
  outstanding work at measurement boundaries. Include cleanup/resource tails.
- Reuse valid controls. New missing controls and repetitions are now authorized,
  but do not create a gratuitous full Cartesian product of every parameter.

## 5. Metrics required in each applicable result

Throughput: load inserts/s, successful logical tx/s, per-class rates, scan rows/s,
payload bytes/s, workload time and workload-plus-cleanup time. Report full-run
averages and time series; do not replace them with the best interval.

Latency: per-operation p50/p95/p99/p99.9, full RMW latency when instrumented,
and interval histograms. Offered-rate tests include arrival-to-completion delay,
queueing, late submissions, rejected requests and timeouts. Keep service time
separate. Do not hide overloaded intervals through coordinated omission.

Resources: RSS HWM and timeline, memory components, cache floor/loans/useful
payload/hits/reclaims, user/system CPU seconds and CPU/op, page faults, scheduler
waits when needed, device read/write bytes/IOPS/utilization/inflight, disk allocated
and logical bytes. Host writes are not NAND writes unless measured as such.

Engine state: memtable/flush backlog, compaction jobs and their work, live run
topology, scan fan-in, cache-hit denominators, routing bytes/bits per physical
entry excluding fences, fence bytes, effective TRLMap K (not level run-count K),
measured negative-query FPR, false candidates, temporary routing/workspace peaks.

Lifecycle: load, workload, cleanup, close and reopen time; unfinished maintenance
at boundaries; correctness status and exact failure reason. Report coverage gaps
in sampled telemetry and reconstructed geometry, never assume unobserved peaks.

## 6. Execution matrix and order

User ordering update2026-09-25: finish the missing F sharing comparison, then
go directly to the continuous-workload transition experiment ("target3" in
the presented schedule; Stage2 below). Defer the standalone scan-mix sweep.
Use the current close-fixed policy for F OFF/ON since the old F ON predates
the compaction changes. The explicitly explained comparability gap and user
approval are recorded in20260925-f-and-transitions/README.md.

### Stage 0 — freeze, qualify, preserve

Inventory existing baselines and competitor recipes. Freeze source/binary/config
provenance. Reuse the qualified current engine for initial static tests where
possible. Add common-driver instrumentation only when the next question needs it.
Qualify each new profile/driver with deterministic count/error tests and a short
native run before 5B. Build outside measured benchmark intervals.

Preserve artifacts on root EBS. Root initially has only about 1.5 GiB free, so
expand usable evidence capacity by verified lossless compression/deduplication
of inactive artifacts before committing to a long queue. Never move the only
copy of evidence onto ephemeral NVMe. If safe measures cannot provide enough
capacity, request storage expansion; do not silently erase evidence or fill root.

### Stage 1 — mixed traffic and missing sharing controls

Define M1: 50% Get, 20% overwrite, 10% new insert, 10% client RMW, 10% scan;
Zipfian selection and uniform scan length 1..100. This is a synthetic study
profile, not an official YCSB letter. Start from fresh 5B records and run 1B
logical transactions, 16/96 clients, baseline record format and current loader.

Provenance clarification: the exact percentages are an investigator-chosen
synthetic interference test, not trace-derived or established by prior empirical
investigation. They exercise the five supported operation types concurrently;
they do not establish production representativeness. Do not call this mix
"canonical". Use "mixed workload" in user-facing updates; M1 is only its stable
artifact identifier. General claims require the sensitivity and production-
derived experiments below.

First campaign: Axiom M1 sharing on/off, E200M sharing off, F1B sharing off,
and M1 on RocksDB and SplinterDB using the matched common workload. Prior E/F
sharing-on runs can supply initial controls with run-variation caveats; repeated
headline trials below test robustness. Do not turn an initial single pair into a
statistical claim. Record existing RMW latency instrumentation limitations.

September25 checkpoint: the user's requested latest-build E-off -> M1-off
sequence is complete and validated, using frozen v10 ac433c1d...2796 on both
sides. E on/off=141,750/110,050tx/s; M1 on/off=491,350/431,692tx/s, or
489,565/417,175 including cleanup. M1 off admitted an additional penultimate
same-tier merge after foreground completion (80.614s cleanup versus7.421s on).
Independent streams/topologies and that cleanup difference remain explicit.
See ACTIVE.md and the exact run RESULTS.md files; this closes these requested
engineering-mechanism ablations, not all missing controls or Stage1 sensitivity.

Subsequent close-admission correction was verified on fresh5B +1B mixed/OFF
(`axiom-close-m1-off.20260925.0ci6i5wg`): 440,241tx/s, 7.69942s cleanup,
438,754.400476tx/s including cleanup, HWM7.914658GiB. Zero new optional
admissions after close, zero cleanup compaction I/O, required final flush
completed, native/results validation PASS. Compare previousOFF431,692tx/s and
80.6138s cleanup with independent-stream/topology caveats. This completes the
requested representative lifecycle check, not the remaining evaluation matrix.

Scan interference: M1 variants at 1%, 5%, 10%, 25% scans, with the remaining
operation proportions scaled from M1's non-scan mix. Use the no-scan endpoint
as well. Keep scan length fixed initially; then vary scan length with short,
medium and long ranges (1..10, 1..100, 1..1000). Screening trials identify the
important transitions; representative 5B runs validate those transitions.

### Stage 2 — adaptation on one continuously running database

Implement shared-driver phases without closing/reloading the database:
read-only -> write-heavy -> scan-heavy -> M1 -> read-only. Run a second schedule
with short write bursts and moving hot sets. Preserve queued/background work
across phase boundaries; report phase durations and all transition intervals.

Initial phase definitions: C-like 100% Get; A-like 50% Get/50% update; E-like
95% scans/5% inserts; M1; C-like again. Use fixed wall-clock phase durations and
report completed work. Start with 5 minutes per phase for qualification, then
extend phases if observed flush/compaction cycles or adaptation do not fit.
Run at 5B on all three primary engines, plus Axiom sharing-off as an ablation.

Measure time to grow/reclaim cache, writer progress and tail latency during
reclamation, scan/point-read interference, optional fold admission, backlog and
recovery after each burst. A rising throughput alone is not proof of adaptation.

September25 checkpoint: the first5B continuous sequence is complete on all
three engines plus AxiomOFF, with the separately requested fixed-build AxiomON
sequence also complete. Full initial comparison and status-only Splinter artifact
incident disclosure are in20260925-f-and-transitions/initial-transition-comparison.md.
The short-burst campaign is complete and validated at
/home/ubuntu/axiom-burst-phases.20260925.lqc1bp_g: C300/A30/C150/A30/C150/A30/
mixed300/C300 seconds, after small native shape qualification. It reuses the
qualified frozen engines, fixes only future runner restoration bookkeeping, and
does not implement or claim moving-hot-set coverage. See BURSTS.md and ACTIVE.md.

User September25 next-stage authorization: run moving-hot-set evaluation using
a published basis if available. Selected Orthus FAST2021 Section6.3.2: read-only
YCSB-C with Zipfian theta0.8 and abruptly reversed popularity. Our scaled
adaptation uses fresh5B,96workload clients, three300s phases forward/reverse/return,
retaining hashed uint64be keys (scattered popularity, not physical hot ranges).
Exact distribution, invariants, differences and recovery criteria are in
20260925-f-and-transitions/LOCALITY.md. Common-driver implementation and directed
gates passed; detached queue0kljrx8r qualifies all native bindings before5B
AxiomON/OFF, Rocks and Splinter. No engine-library changes. See ACTIVE.md for
current identities/results; this paragraph is not a completion claim.

### Stage 3 — latency/throughput curves and concurrency

Add a common independently scheduled request generator with bounded queueing,
explicit overload outcomes, per-class arrival/service/completion timestamps,
and complete accounting. Test scheduling and accounting before engine trials.
Use identical arrival streams/rates across engines. Check the generator itself
is not the throughput ceiling and disclose its CPU/memory.

For M1 and one read-dominant profile, measure a common offered-rate grid around
each engine's sustainable range. Predeclare per-class latency targets from the
application scenario or present the complete curves without an arbitrary winner.
Report p99/p99.9 and maximum sustainable throughput at common targets. Sweep
client/worker counts (16, 32, 64, 96 as supported) separately from arrival rate.

Priority override2026-09-26T17:23Z: user prioritizes MixGraph over remaining
worker/cache/ablation/sensitivity sweeps. Preserve the active Rocks32 mixed arm;
after it, build/qualify the shared MixGraph driver and run three fresh5B arms.
The five old coordinators were deferred with exact identity receipts in
/home/ubuntu/axiom-mixgraph-priority.20260926.19uswmyx; no active DB process
was stopped.46 remaining trials (7worker,12cache,12variable,9scan-cache,6missing)
are deferred, not canceled or completed. Their older queue descriptions below
are historical; ACTIVE.md and the new MixGraph service determine live order.
Worker coverage:16and96 C/mixed complete on all3;32C complete on all3;
32mixed Axiom complete, Rocks active, Splinter deferred;64 all deferred.
See20260926-frontier-and-realism/MIXGRAPH.md for frozen model adaptations,
generator/native gates and the initial six-step100/200/350/500/350/200k demand.

September26 checkpoint: initial96-worker C/mixed six-step curves complete and
validated on all3engines. Reports:20260926-offered-load/c-results.md and
mixed-results.md. First low-rate step includes post-load debt; keep it distinct
from settled capacity. Worker-only16/32/64 extension is a tracked serial queue
with native shape gates, using the same frozen binaries and schedules and
reusing96-worker controls. WORKERS.md and ACTIVE.md hold exact launch/state.
This is not completion of concurrency scaling or the broader evaluation.

### Stage 4 — memory/data frontier and variable records

September26: a tracked larger-cache successor is queued behind the worker
sweep, rootaxiom-cache-frontier.20260926.mrcqggdj. It first builds/qualifies the
explicit cache settings, then runs12fresh5B C/mixed curves at two larger
capacities per engine, reusing the completed96-worker low-memory points.
Actual HWM, not nominal cache capacity, defines the plotted memory point.
Rocks uses size-appropriate sharding, an explicitly coupled tuning change;
do not call its capacity comparison a pure byte-only ablation. This initial
slice leaves scan endpoints and all realism/aging/correctness stages open.

September26 continuation: equal-mean variable-value study is also genuinely
queued, behind that cache frontier, rootaxiom-variable-records.20260926.pnlth5cv.
Its guarded successor first compiles/qualifies the shared driver, native content/
grow-shrink/reopen behavior and generator headroom, then12fresh5B C/mixed curves:
uniform16..224 and discrete long-tail40..1032, each mean120field bytes, all3engines.
Original low-memory settings and96workers retained. Per-client size distributions,
byte conservation and size-grouped native latency added; old constant controls
reused with instrumentation caveat. See20260926-frontier-and-realism/VARIABLE-RECORDS.md
and ACTIVE.md. No variable native test or5B arm has run at queue submission.

The scan-heavy cache endpoint is also queued afterward, root
axiom-scan-frontier.20260926.wycutoc4: nine fresh5B E curves across the same
three cache points and engines,25k–200k offeredtx/s, constant records and existing
cache-frontier binaries. One short native E-shape qualification per engine;
no new engine compilation or adjacent C/mixed control. SeeSCAN-FRONTIER.md.
This queues coverage; it is not a measurement-completion claim.

A missing-Get successor is queued after scan-cache, root
axiom-missing-gets.20260926.hupxcxe5: six fresh5B C curves at10%/50% expected
absence on three engines. New common status bookkeeping requires deferred
directed/native/reopen/generator gates. Stored/hit keys stay8bytes; negative
queries append one byte for proven absence, an explicit query-width confound.
Reuse0% controls with driver caveat, do not claim native qualification or
completed measurements from submission. SeeMISSING-GETS.md and ACTIVE.md.

At 5B, obtain at least three feasible total-memory points spanning the existing
tight budget and larger budgets. Calibrate full-process memory, not merely cache
sizes. Use M1 plus point-heavy and scan-heavy endpoints. Expose configurations
that cannot satisfy a budget instead of counting them as equivalent.

For Axiom separate: fixed pipeline with varying index FPR; fixed FPR with varying
pipeline; fixed obligatory read cache; shared versus static capacity under the
same total-memory allowance. Reuse the existing 1x/2x/4x/8x/etc and FPR sweeps
where valid; do not relabel their pipeline budget as a whole-process memory cap.

Use dataset sizes around observed topology transitions, including 5B; vary byte
size as well as record count. Variable-size suite: constant versus bounded
uniform and bounded heavy-tail values at the same mean, then larger mean values;
variable key lengths and shared prefixes; size-growing/shrinking updates.
Record actual serialized lengths, mean, percentiles, maximum and compressibility.
Do not assume generator field length equals engine KV length.

Locality suite: uniform, Zipfian, latest-key and moving-hot-range traffic, plus
intentional missing-Get fractions 0%, 10%, 50%. Preserve request correctness for
new inserts. Compare FPR as a function of physical population/topology, not just
the requested target. Unsupported length/range limits must be measured/reported.

### Stage 5 — production-derived workload

September27 checkpoint: initial MixGraph-derived Prefix_dist comparison is
complete on fresh5B AxiomON/Rocks/Splinter, all native/output/generator gates
PASS, identical offered stream. Report:
`bench/checkpoints/20260926-frontier-and-realism/mixgraph-results.md`.
Six180s stepped100/200/350/500/350/200k demand; not a literal paper diurnal
profile. At500k offered, deadline-completed420,214/325,429/291,782tx/s, with
15.889%/34.845%/41.574%rejections and lifetimeHWM7.988/9.899/8.644GiB.
Splinter wins load; Axiom does not win every p99 tail. No unqualified claim of
rejection-free sustainability or statistical significance. Coordinatorotas8dp2
is inactive/complete, no successor queued. Broader profile coverage, repetitions,
aging and correctness/durability remain open;46 older sensitivities stay deferred.

Implement MixGraph-style common-driver profiles from the published FAST '20
model: Get/Put/Seek mix, key-range locality, variable value and iterator lengths,
and time-varying offered load. Preserve the cited parameter set and all changes
used to scale it to this study. Distinguish model-generated data from real traces.
Do not present our synthetic mix as an actual Facebook production trace.

Use the same generated logical operations/semantics through each engine adapter.
Do not compare a highly optimized native db_bench path for one engine with the
YCSB binding for another. Verify seeks/scans return equivalent records/bytes.
Run a small fidelity qualification, then representative 5B trials.

### Stage 6 — sustained aging, cleanup and restart

September27 completion23:43Z: the growth/variable-KV extension below is now
complete/PASS on all three engines. All 18 generator gates pass, identical
offered stream8670319918756205816. Final report:
20260926-frontier-and-realism/growth-variable-results.md. Splinter needed a
guarded continuation after a pre-native capacity-metadata mismatch; the refusal,
fix, unchanged qualified engine and preserved original results are disclosed.
At500k offered, deadline tx/s355,407/245,993/203,067 for Axiom/Rocks/Splinter;
process-exit HWM9.456/11.975/9.373GiB (Splinter observed live peak9.381GiB).
Splinter wins load. Axiom's intermittent final-step queueing is an unresolved
latency weakness; current post-hoc resource analysis must not assume compaction
causality. This completes the requested extended sweep, not repetitions,
post-aging reopen, new-key point locality, or the comprehensive evaluation.

September27 continuation15:12Z: the requested new-insert/variable-KV extension
is implemented in the shared driver and qualified on all3 native adapters,
including ordered content, interleaved scans, grow/shrink, clean reopen, exact
accounting and750k/s generator headroom. Actual fresh5B Axiom launched15:11:39Z
underaxiom-growth-variable.20260927.x0nnr9_k; Rocks/Splinter serial successors.
Contract:GROWTH-VARIABLE-KV.md. Synthetic83/7/7/3Get/overwrite/insert/scan,
16..256B keys and40..1032B initial/updated fields. Point selection remains on
initial keys; scans see successful inserts. Same memory budgets, Splinter's
disk-only arena2048GiB for the larger dataset. No5B completion claim yet.

September27 completion: the two-hour MixGraph overwrite-aging reference below
is complete/PASS on all three engines; coordinatorzhmxri2x inactive/exited0.
Final report:20260926-frontier-and-realism/aging-mixgraph-results.md. Identical
offered stream and all18 generator gatesPASS. At500k offered, deadline throughput
420,198/312,767/284,462tx/s for Axiom/Rocks/Splinter; process-exit HWM
8.037/9.919/8.841GiB. Preserve Splinter's slightly higher live proc/status reading
and Axiom's worse500k Get p99. Extended growth/variableKV remains next work;
this reference does not establish new inserts, variable keys or post-aging reopen.

User override2026-09-27: initial horizon is TWO hours per engine, not six.
User then selected MixGraph directly rather than the older mixed profile.
Actual detached launch06:56:53Z:
`/home/ubuntu/axiom-mixgraph-aging.20260927.zhmxri2x`, coordinator
`axiom-ycsb-mixgraph-aging-zhmxri2x.service`. AxiomON -> Rocks -> Splinter,
fresh5B, exact qualified MixGraph binaries, six1200s100/200/350/500/350/200k
offered steps. `20260926-frontier-and-realism/AGING-MIXGRAPH.md` freezes this
duration-only overwrite-aging reference. No growing-keyspace claim.
User additionally requested new inserts and highly variable KV sizes. Preserve
this as the immediate extended-realism follow-up: variable key lengths AND
initial/updated value sizes, growing/shrinking overwrites, new inserts. Qualify
shared generation, order/content/native limits before5B; do not silently change
the published MixGraph model or call fixed48-byte keys variable-key coverage.

Run overwrite-heavy and M1 histories long enough to cross multiple substantial
compaction events and observe backlog/space trends. Use a six-hour initial
observation horizon for the selected representative history; extend if no major
transition occurs, or report the coverage limit. Keep both bounded-keyspace
overwrite aging and growing-keyspace behavior distinct.

Measure sustained useful throughput, lower-throughput intervals, per-class tail
latency, host read/write amplification, disk space amplification, CPU/op, RSS,
topology and routing/FPR evolution. Show whether background work is bounded.
Measure normal cleanup and reopen, including work remaining after foreground
clients stop. Do not force bottom-level unification to improve only one result.

### Stage 7 — correctness, crash recovery and durability

Use deterministic small-state model checking and larger content verification
for inserts/overwrites/scans, concurrent readers/writers and cache reclamation.
Test publication/lifetime/budget invariants with directed concurrency schedules.
Verify unsupported operations are reported, not treated as successful no-ops.

Fault qualification uses disposable databases and exact tracked identities.
Inject process crashes near write/WAL/flush/merge/publication boundaries, then
verify allowed recovered states and measure recovery time/memory. Explicitly
record the crash-test subprocess authorization/identity; ordinary benchmark stop
safeguards remain in force. A process kill is not a power-loss test.

Match acknowledgement guarantees across engines for durable performance tests.
Use mock/fault-injected persistence or a dedicated disposable environment for
power-loss ordering tests; never crash this host or its root filesystem without
separate authorization. If a guarantee is unsupported, show the gap rather than
quietly relaxing the common contract.

### Stage 8 — causal ablations, repetitions and final report

Keep core-algorithm evidence separate from engineering-mechanism evidence.
TRLMap is the central algorithmic contribution; pipeline/cache sharing is an
engineering mechanism that exploits the engine's available memory budget.
Its on/off comparison measures that mechanism's incremental benefit, not
TRLMap's novelty or algorithmic contribution. Label it accordingly in results
and the claim-to-evidence map; parameter sweeps alone do not isolate TRLMap.

Feature ablations: cache sharing; scan-aware optional folding; rolling-bottom
and oversized-incoming policy; FPR/index density; pipeline size. Only use an
existing safe configuration switch or a qualified explicit implementation; do
not resurrect rejected sibling balancing or persistence-only routing paths.

Run at least three independent trials for headline comparisons, varying seeds
and rotating engine/order where practical. Report every trial, median and spread;
use paired differences when justified. Add repetitions if variation obscures the
claim rather than selecting the best run. Screening points may remain single
runs if clearly labeled exploratory and not used for statistical claims.

Publish source hashes/build flags, hardware/kernel/filesystem/device identity,
all configuration files, generator tests, exact run commands, counts/latencies,
raw resource samples, failed/stopped runs and reason, and analysis scripts.
Produce comparison tables, latency curves, memory frontiers, transition timelines,
amplification/resource breakdowns and a claim-to-evidence map. State limitations.

## 7. Operational safety and resource scheduling

Only one measured storage workload at a time on the shared device. Avoid builds,
compression, unrelated profiling and other heavy work during measured intervals.
Do lightweight monitoring/analysis only. Use targeted profiling in separately
labeled runs to answer a specific unresolved bottleneck, not to bias headline
throughput. Every new run uses a detached tracked service and immutable manifest.

Existing raw scratch: `/dev/nvme2n1`, serial `AWS648C7147E0B6DA632`, device size
3,750,000,000,000 bytes, authorized extent offset 0 / length 2,199,023,255,552.
Verify identity, mount state, holders, open users, inflight I/O, global benchmark
lock, exact predecessor completion and permissions before any reuse. Restore
root:disk 0660 at completion. Never infer an old stop request applies to a new run.

Keep source/results/logs on root EBS. Ephemeral NVMe may hold disposable database
and build scratch, not the only copy of evidence. Before deleting DB files,
resolve the exact inactive target and preserve all results separately. Bound
queued artifact growth with preflight free-space checks and lossless archiving.
An external storage limit is a concrete blocker only after safe alternatives
are exhausted; state what remains and request the needed decision.

## 8. Acceptance and completion checklist

- [x] Durable plan and active checkpoint exist and are referenced from AGENTS.md.
- [x] M1 qualified and evaluated at 5B on Axiom/RocksDB/SplinterDB (single initial trials; repetitions still open).
- [ ] Missing current-loader sharing controls completed and analyzed.
- [ ] Scan interference and range-length sensitivity characterized.
- [ ] Continuous workload transitions and moving locality evaluated.
- [ ] Common offered-rate/latency curves and concurrency scaling evaluated.
- [ ] Comparable total-memory frontiers and component ablations evaluated.
- [ ] Variable records, size-changing updates and missing-key tests evaluated.
- [ ] Production-derived MixGraph-style profiles verified and evaluated.
- [ ] Sustained aging, cleanup and reopen behavior characterized.
- [ ] Correctness/crash/durability qualification and guarantee matrix complete.
- [ ] Headline repetitions, reproducible artifacts and final claim map complete.

Completion requires all applicable items to be verified, or explicit user scope
changes for genuinely blocked/unsupported items. Document every unresolved item.
Never mark the parent task complete merely because a run or this document is done.

## References

- [YCSB workload properties](https://github.com/brianfrankcooper/YCSB/wiki/Core-Properties)
- [Cao et al., FAST '20: production RocksDB workload characterization](https://www.usenix.org/conference/fast20/presentation/cao-zhichao)
- [RocksDB tracing and MixGraph workload generation](https://github.com/facebook/rocksdb/wiki/RocksDB-Trace,-Replay,-Analyzer,-and-Workload-Generation)
- [Schroeder et al., NSDI '06: Open Versus Closed](https://www.usenix.org/conference/nsdi-06/open-versus-closed-cautionary-tale)

References were inspected before writing this plan. Proposed mixes, ordering,
durations and acceptance criteria above are this study's design decisions, not
claims that the cited sources prescribe this exact evaluation.
