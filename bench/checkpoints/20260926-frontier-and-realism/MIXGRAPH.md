# Production-derived evaluation: implementation decision

Update2026-09-27T00:27Z: initial fresh5B Axiom/Rocks/Splinter comparison is
COMPLETE/PASS under /home/ubuntu/axiom-mixgraph.20260926.otas8dp2. All services
are inactive; no automatic successor is queued. See `mixgraph-results.md` for
final throughput, rejection, latency, HWM and limitations. The comprehensive
evaluation, repetitions and deferred sensitivity studies remain unfinished.

Qualification2026-09-26T21:46Z: shared driver BUILT/QUALIFIED. All six native
content/offered gates passed; exact content, variable updates, scans and seven
clean reopens verified. Full5B model1.59967Mdraws/s; integrated750k/s gate
zero rejection and26us producerp99. Build evidence:
/home/ubuntu/axiom-mixgraph-build.otas8dp2. These qualify the harness, not a
database performance win or crash/durability claim.
Read `mixgraph-launch.json` and the referenced durable `status.json` for actual
submission/liveness; source preparation alone is not a queued benchmark.

Priority2026-09-26: user moved MixGraph ahead of remaining sensitivity studies.
The current Rocks32-worker mixed run is preserved. The five coordinator-only
processes for worker/cache/variable/scan-cache/missing studies were deferred;
their packets/logs are intact and their old status files are historical, not
liveness evidence. Receipt: `/home/ubuntu/axiom-mixgraph-priority.20260926.19uswmyx`.
No measured database process was signaled.46 remaining trials are deferred.

Question: do the throughput, tail-latency, memory and I/O conclusions survive
spatial key-range locality, heterogeneous records/ranges and changing demand?
Use one shared driver for all three engines. Never substitute native db_bench
for one competitor or call model-generated operations a real production trace.

Published basis: [FAST2020 Appendix A.3 Prefix_dist](https://www.usenix.org/system/files/fast20-cao_zhichao.pdf).
It specifies83/14/3 Get/Put/Seek,48-byte keys,30 ranges, exponential range
coefficients(14.18,-2.917,.0164,-.08082), power coefficients(.002312,.3467),
and generalized-Pareto value/scan coefficients(.2615,25.45)/(2.517,14.236).
Its original recipe loads50M records with43-byte values. The
[official wiki example](https://github.com/facebook/rocksdb/wiki/RocksDB-Trace,-Replay,-Analyzer,-and-Workload-Generation)
uses a different85/14/1 mix; do not combine their parameter sets silently.

Implementation reference: local Rocks source at commit
006b382910fe11f1046dc0343f92060081660420, `tools/db_bench_tool.cc`:
`GenerateTwoTermExpKeys`, `QueryDecider`, `MixGraph`, and `GenerateKeyFromInt`;
`util/random.h` defines its std::mt19937_64 engine. Pin source digests before
qualification. This is compatibility with the inspected implementation, not
proof it is byte-identical to the authors'2020 artifact.

Decisions for the shared adaptation:

- Preserve integer range weights, deterministic range shuffle, power-derived
  key seeds and within-range pseudo-random placement. Keep numeric key order:
  first8bytes big-endian rank, followed by40ASCII zero bytes. Do NOT hash that
  complete key across the whole database, which would erase spatial locality.
- Preserve shared input variate for operation/range/key/value/scan selection,
  including modulo length reduction. Published default maximums in the inspected
  code are1024value bytes and10,000scan rows. Check all overflow/endpoints.
- Map Put to one full-value Update of an existing key, not client RMW. Fresh load
  must contain every rank exactly once; load in a documented deterministic
  shuffled order. The native fillrandom recipe may revisit ranks; our complete
  keyspace intentionally removes unexpected missing reads as a confound.
- Load field payload43bytes; keep the common14-byte YCSB value envelope. Thus
  actual loaded KV size is105bytes, NOT the paper's91raw bytes. Generated value
  sizes refer to field payload here. Report this common encoding adaptation.
- Map a zero-length generated Seek to Scan(1), explicitly: current Axiom's
  Scan(0) exits before engine traversal while Splinter creates an iterator.
  Counting those as equivalent seek work would be misleading. Quantify how often
  this correction occurs; do not silently claim literal iterator compatibility.
- Scale population to5B. Integer partitioning leaves at most29 tail ranks outside
  the queried ranges; load them and report this. The original absolute power
  parameters are retained, so population scaling can change the hotset/data ratio.
- Use independent offered arrivals, not a client-side synchronous rate limiter.
  First schedule is six180-second Poisson steps at100k/200k/350k/500k/350k/200k
  offered operations/s, identical for all engines. This is our stepped rise/fall
  adaptation, NOT the paper's sine/diurnal demand or a production trace replay.
  Freeze before qualification; retain rejection/queue/late-work accounting.
  Internal phase labels M1 identify schedule slots only: the explicit
  `offered.workload_model=mixgraph-prefix` selects83/14/3, not our old M1 mix.

The common offered driver now includes the model,48-byte key dispatch, variable
payload/scan lengths and exact per-phase/per-range offered/accepted/rejected
counts. Value/scan histograms and byte totals must conserve work; native scan
requested-row totals must equal accepted generated lengths. Zero-Seek corrections
are counted explicitly. Queue entries and telemetry allocations are charged at
their actual sizes; process HWM includes these costs. Native libraries and
adapter objects are unchanged. This is not a fixed-record instrumentation ablation.

Next build the reference-equivalence/bounds/shape tests and all common objects,
retain legacy driver tests, and qualify generator headroom at750k/s against the
500k/s maximum demand. Test the5B model directly as well as the integrated
small fake-DB producer; do not treat synthetic fake service as engine performance.
Require producer p99 lag<=100us and no fake-DB admission rejection. Native gates
verify48-byte ordered keys, exact variable content, grow/shrink updates, scans
and clean reopens on all three engines, then10M shared-driver shape/accounting
tests. These are not crash/durability proofs.

After all gates pass: fresh5B Axiom sharing-ON, Rocks, then Splinter;96service/
16load workers, seed2026092601, WALoff/directIO. Original low-cache settings:
Axiom608MiB pipeline+64KiB obligatory cache with sharing and FPRtarget.025;
Rocks64KiB block cache; Splinter6GiB unified cache. Report actual HWM, not a
nominal whole-process memory cap. All three must have identical offered streams;
accepted histories can differ because admission rejections are explicit.
Compile/calibrate only between measured campaigns. If per-request generator
work underfeeds arrival rates, measure it and optimize without changing the
reference stream, then repeat that qualification; do not hide generator stalls.

Offline runner/source/predecessor guards and existing offered-tool tests pass.
First deferred build(vb2s30l7) stopped on the existing queue-size invariant:
producer-only range/reference-Seek metadata had expanded Request56->64bytes.
Corrected before any native trial: keep that shape on the producer stack, pass
it directly to admission accounting, and retain the unchanged56-byte queued
request plus the original compile-time size assertion. Failed packet preserved;
the corrected packet explicitly supersedes only that inactive qualification.
The C++ directed/model/generator tests and native gates now PASS in otas8dp2.
The first corrected packet also caught a C++17 aggregate-initialization error
in the test harness; fixed to ReleaseHeld{held} before native qualification.
Both failed qualification packets remain intact, explicitly superseded.
The guarded runner waits for the exact current Rocks32 mixed arm to validate,
then builds, qualifies and launches serially. A failed gate halts submission
with evidence; investigate it and create an explicit corrected successor, never
silently retry or mutate a frozen packet. This is not a completed evaluation.
