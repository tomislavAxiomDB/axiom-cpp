# Next evaluation stages: memory frontier and workload realism

Authorization: comprehensive plan2026-09-23; user reinforced2026-09-26:
after the current sweep, continue investigating AND RUNNING varied evaluations.
Parent remains unfinished. This preparation does not replace actual runs.

Current measurement is the immutable worker-count queue qkfq2w78. Do not
change its packets, settings or engine binaries, run another storage workload,
build, compress, profile or calibrate concurrently. Lightweight source inspection
and preparation are permitted. All future trials use fresh tracked identities.

## First next question: where does additional cache memory help?

Reuse existing96-worker low-memory C/mixed offered curves. Add two larger
cache configurations, initially estimating roughly12–13GiB and16–17GiB total
process memory. These are targeting bands, NOT enforced RSS caps or established
matched-memory results. Freeze configurations before measurement, report achieved
HWM, cache residency and memory timelines; plot actual memory/performance points.
Do not silently relabel configured capacity as RSS or assume caches fill.

| Component | Existing point | Intermediate candidate | Larger candidate |
|---|---:|---:|---:|
| Axiom obligatory page-cache payload |64KiB|4GiB|8GiB|
| Axiom shared ingest pipeline |608MiB|608MiB|608MiB|
| Rocks data block-cache charge |64KiB|2GiB|6GiB|
| Splinter unified cache |6GiB|10GiB|14GiB|

Hold Axiom FPR target.025, pipeline/shard geometry, sharingON/default idle-tail
drain, all engine compaction settings, records/encoding,96service/16load workers,
WALoff and directI/O fixed. Other memory components are measured, not fixed by
the cache dial. This first slice isolates cache capacity, not pipeline scaling
or TRLMap precision. Those axes remain separate evaluations.

Rocks sharding is an explicitly coupled tuning change (1shard at64KiB,
64shards at multi-GiB), so its larger-cache comparison does not isolate byte
capacity from cache-lock parallelism. Preserve that caveat rather than claiming
a pure one-parameter Rocks ablation. No new microcache control for adjacency.

Keep the existing six increasing-rate phases as the prefix for comparability.
If higher cache points complete that prefix below saturation, append higher
rates under the already-qualified generator ceiling and keep qualification flags
explicit. Do not rerun96-worker low-memory controls merely for adjacency. Post-load
debt/history and accepted-mutation differences remain in all interpretations.
Add scan-heavy endpoint sensitivity after the first C/mixed frontier slice;
do not claim the broader frontier complete from two profiles alone.

### Implementation prerequisites found by code inspection

1. The qualified Rocks adapter intentionally creates a ONE-SHARD LRU for its
   64KiB microcache. Blindly raising it to multi-GiB would retain that unrelated
   contention constraint. Expose explicit/default size-appropriate cache
   sharding in a future adapter-only build, preserving64KiB default behavior.
   Inspect the linked Rocks version's exact API and native output; qualify
   capacity, shard count, metadata charging, pin overage and directI/O. Do not
   modify historical frozen source/binaries or claim this tuning already exists.
2. Native validation and shared-cache budget validators hard-code64KiB/16floor
   slots. Parameterize only the named expected capacity with strict defaults,
   retaining joint608MiB pipeline accounting, slab charges, terminal drain,
   lookup/error and exact recorded-configuration gates. Wrong capacities must
   still fail. Existing96-worker results must validate unchanged.
3. Axiom SharedPageCache inserts a page into both floor and elastic caches.
   With a large floor, resident-slot sums need not count unique pages. Report
   charged memory and observed hits honestly; do not call their sum unique
   useful cache payload. This observation alone does not authorize changing
   engine cache policy during a capacity study.
4. Evidence headroom must be resolved BETWEEN measured runs before the next
   long queue. Never move the sole durable copy of logs/source to local NVMe.

Next executable preparation: implement/test strict capacity validators and
Rocks adapter configuration without changing the active queue; build/qualify
only after it ends, then launch the larger-cache trials. Preserve accounting
and common-driver request semantics. Do not substitute more documentation for
running them.

## Variable records and negative lookups

Begin with same mean120-byte field and existing8-byte keys: constant versus
bounded uniform and bounded heavy-tail values. Include overwrites that grow
and shrink values, returned bytes/scan rows, per-size latency and RSS/I/O. The
current common offered generator explicitly rejects nonconstant field lengths;
it needs a shared deterministic extension and new native content tests, not
only a property-file edit. Length and content must be functions of request/key
identity, independent of worker assignment or rejection.

Then vary key length/prefixes and mean value size, checking all bindings'
record-size limits first. A source/model mismatch is a named limitation, not
permission to truncate records or substitute fixed sizes silently.

Missing-Get proportions0/10/50% need disjoint deterministic absent-key space
and expected-absence accounting. Unexpected misses/I/O/decode errors must still
fail. A successful negative query is not a successful positive Get; retain
separate counts/latencies and measured FPR/candidate/I/O costs. No inserts may
accidentally populate the absent domain.

## Production-derived model: inspected sources and fidelity traps

Use FAST2020 Cao et al., AppendixA.3 Prefix_dist as a documented starting
recipe, not an actual production trace. Its mix is83%Get/14%Put/3%Seek; the
wiki example uses85/14/1. Appendix parameters include48-byte keys,30ranges,
key_dist(a,b)=(.002312,.3467), range(a,b,c,d)=(14.18,-2.917,.0164,-.08082),
value GPD(k,sigma)=(.2615,25.45), and scan GPD(k,sigma)=(2.517,14.236).
The original example loads50M records;5B and compressed time/rate schedules
will be explicitly labeled adaptations. The paper emphasizes spatial key-range
locality, not merely changing the Get/Put percentages.

Sources inspected2026-09-26:

- [FAST2020 paper, sections7.2–7.3 and AppendixA.3](https://www.usenix.org/system/files/fast20-cao_zhichao.pdf)
- [Official workload-generation documentation](https://github.com/facebook/rocksdb/wiki/RocksDB-Trace,-Replay,-Analyzer,-and-Workload-Generation)
- Local Rocks source `/home/ubuntu/axiom-cpp/third_party/rocksdb-jemalloc-src/tools/db_bench_tool.cc`,
  repository HEAD006b382910fe11f1046dc0343f92060081660420; do not imply that local
  commit is an upstream release (raw upstream URL returned404).

Observed in that implementation, not yet a general claim about all releases:
`use_random_modeling` is checked before `use_prefix_modeling`; zero key_dist
parameters can bypass configured key-range weights. The sine limiter is gated
by a separate boolean. Extreme values/scans are reduced modulo configured
maxima, not simply clamped. A common random variate influences key, operation
and lengths. Therefore parameter names alone do not prove a faithful model.

Before native5B, verify empirical operation proportions, spatial range hit
frequencies, length distributions and bounds, time-varying arrivals, replay,
and equivalent scan rows/bytes across adapters. Select and disclose either
literal implementation compatibility or an explicitly corrected mathematical
model; do not silently mix them or label the result canonical. Preserve ordered
key locality instead of hashing selected rank across the entire keyspace.
Use the same common driver for every engine, not native db_bench for Rocks alone.

Still required afterward: sustained aging, restart/cleanup, crash/durability
qualification, core/engineering ablations and headline repetitions. Reuse the
parent plan rather than interpreting this file as a reduced completion scope.
