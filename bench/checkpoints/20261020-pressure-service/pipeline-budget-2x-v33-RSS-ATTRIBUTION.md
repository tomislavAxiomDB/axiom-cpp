The current 5B workload A peak RSS increase is real. It combines newly enabled cache residency, a different distribution of routes across disk levels, and increased metadata/allocator residency. The evidence explains its scale; it does not reconstruct object ownership at the exact instant of the kernel high-water mark.

Comparison uses September 22's closest 5% FPR, rolling-bottom, WAL-off, 608 MiB run. Its cache sharing was absent. Today's two runs use the same frozen v32 binary, 608 MiB budget, 5% target, WAL off, and sharing on. Both use 5B initial entries and 1B A operations, 16 load and 96 workload clients. The earlier September 18–19 A–F runs had WAL on and older tree geometry; their 7.735–7.821 GiB peaks are not the closest control.

| Measurement | September 22 | Current gate A | Current full-series A |
|---|---:|---:|---:|
| Native peak RSS, GiB | 7.891380 | 8.388702 | 8.347988 |
| Increase, MiB | — | 509.258 | 467.566 |
| Settled physical RSS, KiB | 7,887,872 | 8,059,184 | 8,043,192 |
| Settled increase, MiB | — | 167.313 | 151.680 |

The separate reopen process is not included in those native peak measurements. Current full-series A passed native checks, reopen, memory validation, archive verification, namespace retirement, and permission restoration. Its load was 3,547,680 inserts/s and A 1,586,200 ops/s. The parent sequence is paused after A; B–F remain pending.

**Shared cache accounts for the main temporary anonymous-memory increase.** At the latest run's largest captured physical working set, the increase in anonymous/stack-classified mappings is 242.512 MiB, compared with a 242.8125 MiB cache charge. This is supported independently by operation-progress-aligned windows: added physical mappings average 131.56, 132.21, and 135.76 MiB across the first 20%, middle 60%, and last 20% of A, while cache charges average 130.38, 135.00, and 135.96 MiB. The preceding current run agrees within 3.24 MiB. Load has zero cache charge; this anonymous increase is absent there.

The charge contains 240 MiB of page payload plus 2.8125 MiB of indexing, in direct anonymous mappings. Indexing is already included; there is no hidden per-page heap node. The separate cache control object is 9,336 bytes. Charge is capacity, not a direct RSS measurement, so the 308 KiB closeness at one snapshot is supporting evidence rather than an exact ownership assertion. After cleanup the cache charge is zero and the other-mapping residual returns to within 300 KiB of September. The cache is not responsible for the settled increase.

The existing memory labels can misidentify cache as thread stacks. Stack naming labels the entire VMA containing the stack pointer, including adjacent anonymous allocations that merged with it. Retained maps contain implausibly large stack-labelled mappings. Cache growth coincides with resident-byte growth while thread counts and virtual mappings stay constant. Both settled runs have 91 threads and about 4 MiB in the stack category. The physical totals are still useful; the stack ownership label is not reliable. No code was changed in this investigation.

**The routing topology increase is exactly determined by live segments.** Compared with September, the first current run has 241 extra segments of 557,056 bytes each: 128.03125 MiB. The repeat has one further segment: 128.5625 MiB above September. Segments and the 136-byte chunk structure did not grow. No staging, migration, retiring, empty-table or segment-slack allocation remains in these settled snapshots.

The largest change is in physical disk tier 3 (routing level L6), not the bottom. It retains five runs instead of three, with 1.334B routes versus 956.6M. That crosses the existing 1.149B-route threshold for increasing the bucket-index width from 30 to 31 bits. This doubles that level's chunk skeleton, but removes one packed bit per route. Under the unchanged sizing model, the larger index saves about 22.07 MiB versus forcing the old width at the current population and fingerprint precision. Other levels shrink. Packed routing-buffer capacity is about 77.4 MiB lower in the first current run, and 80.1 MiB lower in the repeat.

The different distribution is visible in actual surviving runs and formed principally during load: fewer routes reached disk tier 4 and the bottom, leaving more in tier 3. Total physical routes fell by about 20.7M; the distinct-hash estimate and FPR precision are unchanged. This establishes the structural cause. It does not isolate a particular scheduler revision as the cause of the changed load history.

**Metadata and allocator residency contribute as well.** After cleanup, the first current run has 22.16 MiB more tracked bucket metadata. Of that, 20.64 MiB is additional fence-image allocation; fence images increase from 180,848 to 186,953. Existing measurements show typed records changed data-page density from 28 to 27 records per 4 KiB page, even in WAL-off KV mode. That is consistent with the additional page/fence metadata, although these records do not provide an exact per-SST causal partition.

Allocator counters show both increased allocated chunks and increased free retained capacity. In the latest repeat, allocated chunks increase by 39,194,144 bytes: 23,918,960 bytes are attributed metadata/topology/other tracked allocations; 15,275,184 bytes (14.57 MiB) remain unassigned by existing heap counters. Free arena capacity increases by 39,064,032 bytes. These are allocator counters, not resident-page ownership. September's arena mapping classifier has a virtual-size mismatch, so its physical arena category cannot be treated as exact object attribution. The residual is not explained by cache metadata or retained memtables.

The additive physical-category differences at each run's largest captured working set are:

| Category | Latest current minus September, MiB |
|---|---:|
| Other mappings, predominantly the added cache | +242.512 |
| Named routing topology | +136.000 |
| Rinne routing allocator | +98.754 |
| Glibc-classified mappings | +78.805 |
| Other named working buffers | −74.113 |
| File mappings | +1.043 |
| Total captured difference | **+483.000** |

This table uses whole captured snapshots, not sums of independent component maxima. Its 483 MiB difference is close to the 467.566 MiB difference in native peaks. The 15.434 MiB difference is the difference between each run's sampled-peak-to-native-peak gaps; it is not an exact per-category error bound. Physical scans occur over time and the old sample has substantial physical/kernel skew. September's native peak occurred near the end of load; both current native peaks occur around 78% through A. Consequently these rows explain the observed scale, not exact simultaneous ownership at native peaks.

At settled full-smaps snapshots the latest physical gap is only 151.680 MiB: topology +128.563 MiB, glibc-classified mappings +79.871 MiB, Rinne −57.504 MiB, and remaining categories +0.750 MiB. The routing payload is smaller while its chunk skeleton is larger; temporary cache and working-set overlap explain why the native-peak difference is much larger than the settled difference.

Remaining precision limits are explicit: 14.57 MiB of additional allocated heap chunks lacks an owner in existing counters; exact native-peak page ownership was not captured; and the final tree distribution does not isolate a single scheduler change. If those finer distinctions are needed, the smallest additional measurement is range-aware cache/stack residency plus attribution of the residual heap allocations during an already authorized run, rather than another aggregate RSS capture.

Evidence and reproduction are in `september5-v32-rss-cause-report.json`, `september5-v32-phase-rss-data.json`, `analyze_phase_rss.py`, `routing-topology-attribution.json`, and `cache-allocator-attribution.json`, with source paths and hashes. This investigation changed no engine, memory, allocator, worker, FPR, cache or compaction settings and launched no new benchmark.
