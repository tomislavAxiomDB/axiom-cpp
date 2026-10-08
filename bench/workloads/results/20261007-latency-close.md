# Latency and Close candidate

Representative comparison PASS. Committed baseline: `7b391e8`.
Baseline mixed pair: `/mnt/nvme1/axiom-relational-mixed-progress.20261007.194650`.
Candidate: `/mnt/nvme1/axiom-relational-mixed-latency.20261007.224243`.
The candidate reuses the completed RocksDB control with recorded output and
receipt hashes; no replacement control was launched. All validated engine,
allocator, storage, worker, routing, memory and cache settings are unchanged.

## Changes and qualification

Bounded scans reject keys outside their end bound before unindexed memtable
heap selection, including refills. Snapshot visibility, duplicate resolution,
tombstones and existing workspace capacities are preserved. A fixture holds
ordered-index builder locks to exercise the fallback and checks both directions,
versions, deletes and refills. It also exposed a fresh legacy Open ENOENT guard
bug, corrected with a separate default-layout assertion.

Terminal routing destruction orders exclusively owned entry buffers by physical
allocation position. It clears each owning reference before the ordinary free,
preserving pins, unrelated allocations and ordinary/migration retirement.
Workspace must fit the established one-bit-per-entry transient allowance.
Insufficient budget or unavailable mapping uses the original cleanup path.

Core gate `axiom-latency-core-gate.20261007.190saeyj` passes all 27 checks.
Workload gate `axiom-latency-workload-gate.20261007.fednf14m` passes equivalent
engine models/histories/reopen, production preflights and runner safeguards.

## Existing-population lifecycle diagnostic

The ~1B population continuation `axiom-close-latency-candidate.20261007.8dzamn0d`
passes all state checks and clean reopen. It uses only one second of mixed
traffic and is explicitly diagnostic, not fresh-load performance acceptance.

| Quiet teardown | Baseline seconds | Candidate seconds | Reduction |
|---|---:|---:|---:|
| Close | 0.646019240 | 0.472477597 | 26.86% |
| Final close | 0.641273852 | 0.424744074 | 33.77% |

Candidate scratch 32,440,320 B for 1,351,680 handles fits 168,936,575 B transient
allowance. Reopen 41.963482960 s; reopen reconstruction is outside this change.
The rejected segment-local sort measured 0.687/0.671 s; it is not retained.

The original 22.732 s close overlapped an active 85.07 GB optional fold for about
20.86 s. This quiet cleanup improvement does not remove that active-compaction
cost. Inline/progressive compactions cannot simply discard output after source
prefixes have retired. See `docs/production/latency-close-decision.md` for the
measured dependency and separate unresolved terminal-pause/error protocol.

## Representative comparison

PASS at 2026-10-07T23:30Z: fresh 999,561,142 entries, 16 mixed callers, 600 s recorded
warmup plus 1800 s measurement. All exact aggregate counters and 10,000 sampled
relational checks pass after load, after updates and after clean reopen. This
is a TPC-C-style workload, not TPC-C compliance or a full billion-record scan.
Native runner, validator, permission restoration and process/sampler drain pass.

| Rate | Prior Axiom | Candidate Axiom | Retained RocksDB |
|---|---:|---:|---:|
| Load inserts/s | 2,714,805.1 | 2,800,215.2 | 1,856,978.0 |
| Warmup commits/s | 19,561.5 | 20,560.3 | 10,725.2 |
| Measurement commits/s | 18,419.3 | 19,464.7 | 9,654.1 |

Candidate measurement 35,036,505 commits/1800.006 s is 5.675% above prior Axiom
and 2.016× RocksDB. Warmup 12,336,257 commits; all 2400 s total 47,372,762 commits.
Measurement 35,063,446 attempts includes 26,941 conflicts. No warmup/reset flush.

All-attempt latency; p99 values are histogram upper bounds. Throughput follows
the fixed 45/43/4/4/4 mix, not isolated transaction-type rates.

| Type | Prior mean ms | Candidate mean ms | Rocks mean ms | Prior p99 ms | Candidate p99 ms | Rocks p99 ms |
|---|---:|---:|---:|---:|---:|---:|
| new-order | 0.666 | 0.662 | 2.523 | 1.999 | 1.999 | 7.340 |
| payment | 0.247 | 0.243 | 0.295 | 0.967 | 0.967 | 1.049 |
| order-status | 1.526 | 1.528 | 1.770 | 4.588 | 4.588 | 4.981 |
| delivery | 1.559 | 1.589 | 1.940 | 4.588 | 4.588 | 5.243 |
| stock-level | 8.455 | 7.349 | 6.117 | 33.030 | 18.874 | 29.884 |
| All | 0.868 | 0.821 | 1.656 | 9.175 | 8.389 | 7.733 |

StockLevel mean improves 13.08% and p99 improves 42.86%; overall p99 improves 8.57%.
StockLevel mean still trails RocksDB, while its candidate p99 is lower. Overall
p99 remains above RocksDB. Delivery mean rises 1.91%; OrderStatus mean rises 0.11%.
The other four p99 bounds are unchanged from prior Axiom. Their rare maxima
also rise: NewOrder 19.93→64.46 ms, Payment 16.43→63.25 ms, OrderStatus 23.27→51.72 ms,
Delivery 36.76→66.33 ms. Overall maximum falls 92.33→79.78 ms because StockLevel
previously supplied the largest outlier. These maxima prevent a uniform-tail
improvement claim. This capture does not timestamp individual outliers, so it
does not establish the owner of each maximum or causality for those increases.

### Windows, resources and cost boundaries

Candidate minimum one-second commits/s 5443.91, no zero intervals; prior 5594.94.
Minimum rolling 60 s measurement 8722.12/s vs prior 8367.55/s and Rocks 8829.53/s.
Rolling measurement median 19984.89/s vs prior 18891.04/s and Rocks 9617.75/s.
The candidate early slow window overlaps a large required merge; its late dip
overlaps bucket 49, a 33.94 s producer. Every interval, including warmup, is retained.

Peak native RSS 3.48354 GiB vs prior 3.49072 GiB and Rocks 5.60353 GiB. Sampled mixed
CPU 8.70577 cores vs prior 8.93305 and Rocks 3.65395, covering almost the full 2400 s.
Mixed physical reads/writes are 1,703,550,398,464/535,768,240,128 B versus prior
1,497,744,039,936/467,922,337,792 B. Reads/writes per mixed commit increase 7.78%/
8.50%; this is not an I/O-efficiency win. The full process through final close
reads 2,681,305,792,512 B/writes 1,199,186,399,232 B, versus prior 2,563,115,864,064/
1,176,216,412,160 B. Maintenance timing differs; the former mixed-window boundary
excludes work that ran during the prior close. Do not attribute every cost
difference to the scan predicate in this single evolving-history comparison.

Routing before→after: 999,561,142→1,360,904,529 physical entries,
1,362,900,000→1,535,028,176 B excluding fences; 10.90799→9.02358 bits/entry.
Final duplicates/stale routes, snapshots, obsolete bytes and reclamation errors
are zero. Target FPR remains 5%; negative-query FPR was not measured in this
hit-focused traffic. False probes 37,097,666 across 837,909,094 Gets are a separate
positive-query candidate-work count. Shared raw pool peaks 1,441,308,606,464 B
within its unchanged 2 TiB capacity; this includes retained unrelated databases.

### Lifecycle

| Seconds | Prior Axiom | Candidate Axiom | RocksDB |
|---|---:|---:|---:|
| close | 22.731852 | 0.601174 | 0.151472 |
| reopen | 43.537071 | 43.839964 | 0.540538 |
| final-close | 0.705051 | 0.534456 | 0.143903 |

The candidate main close has no producer-body overlap in the estimated phase
window: bucket 49 completed about 30.33 s before it. Prior close overlapped an
active fold for 20.86 s. The 22.73→0.60 s difference therefore is not a causal
cleanup speedup. The existing-population diagnostic above is the stronger
quiet-teardown comparison. Candidate scratch 38,830,080/38,731,776 B fits
170,170,519/170,131,980 B allowances at the two closes. Reopen cost is unchanged.

### Reclamation and provenance

Four scoped obsolete raw SST populations reclaimed 676,740,464,640 B; completed
Rocks control SST retirement reclaimed 162,440,600,924 filesystem bytes.
All unrelated catalog entries/extents and all evidence remain; retired payloads
are explicitly marked non-reopenable. Generated perf symbols moved intact
from root to NVME1, preserving their original path by symlink.

Profile SHA256 bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234.
Axiom keeps glibc, raw first 2 TiB of /dev/nvme2n1, 608 MiB pipeline, 32 adaptive
shards, 8 flush workers, 4 compaction coordinators, 2 merge partitions, K=8, 5% FPR,
64 KiB cache floor with pipeline sharing enabled, and WAL off. RocksDB keeps
its existing jemalloc/filesystem NVME1 profile. This is an established-profile
system comparison, not a matched-device, matched-RSS or isolated algorithm study.
Rocks results and its filesystem calibration are reused with explicit provenance;
no fresh competitor or filesystem calibration was launched for this Axiom arm.

Evidence in candidate packet: comparison.json, axiom-validation.json, both
native outputs, frozen source/binaries/configuration, retained-rocksdb-provenance.json,
latency-comparison.json, mixed-analysis.json, mixed-timeline.csv and bound telemetry.
The original manifest remains unchanged; analysis artifacts have separate hashes.

![All mixed windows, rolling 60 s](latency-close-throughput.svg)

The active-fold terminal pause and M7 persistent-I/O-error cancellation protocol
remain unresolved. Quiet teardown and bounded-tail improvements are retained on
this evidence; the M3–M8 parent objective is not declared complete. Current
changes remain uncommitted.
