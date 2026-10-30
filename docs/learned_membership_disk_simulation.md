# Cold FK I/O simulations — 2026-10-28

These simulations compare direct cold foreign-key probes with the actual retained learned model, charging its training and rebuild reads. They use actual certified/UNKNOWN answers for each query. They do not substitute a fixed coverage percentage, perform native database I/O, or establish transaction throughput.

Evidence root: `/mnt/ebs-archive/axiom-relational-constraints.20261028/research/learned-disk-simulation/`.

## Workloads and controls

The exporter reuses the qualified model and key/mutation generator without changing them. Initial population is 8,000 keys, degree 3, 64-entry model blocks, candidate radius 2, 4 KiB maximum key length, and rebuild every 250 mutations. Three seeds (42001–42003) run each of the nonlinear byte-string, Public Suffix List, and length-clustered random-byte fixtures for 1,000 mutations. Three further nonlinear traces run 16,000 mutations. The mutation counts split equally between actual additions and deletions and include reinsertions.

Each trace produces two independent query alternatives, with nine FK probes after each mutation:

- **Uniform live:** choose a currently present parent uniformly.
- **Recent hot:** choose 80% of probes from currently live keys inserted or reinserted in the last 250 mutations, and 20% uniformly. When the recent set is empty, use uniform selection.

All queries target present keys. The model's actual exact-positive decision determines whether each probe falls back. Every accepted query and every rebuild population is checked against the authoritative fixture. The query RNGs are separate from the mutation RNG. Each I/O alternative replays exactly the same query decisions and physical key footprints. This is not a persistent-child workload: parent mutations and membership requests do not simulate a complete relational constraint graph.

There are 12 exported histories, 24 query alternatives and 32 storage/policy combinations per history. The two query alternatives are not combined into one workload. Each short alternative has 9,000 probes; each sustained alternative has 144,000.

## What a disk hit means here

All data probes are forced cold; routing metadata and the learned model are assumed resident. A point probe issues one 4 KiB read request per page spanned by the record. No page cache benefits are credited, even when a previous query or rebuild touched the same page. This directly addresses the requested comparison against performing every cold FK probe.

Maintenance reads deduplicate requested pages within a rebuild and combine adjacent pages into requests of at most four pages. Four 4 KiB pages matches the current native scan request bound, but the simulator is not executing that path. Consequently **read requests, pages and bytes are distinct metrics**: fewer sequential requests can still transfer more bytes. No device latency, queueing or concurrency model converts these counts into throughput.

The illustrative layout packs initially sorted records into pages with two header bytes. Each record uses its actual exported key length, an explicitly assumed 16-byte record overhead, and either zero value bytes or 128 co-located value bytes. Genuinely new keys append to the file; reinsertion reuses its old slot; deleted slots remain. A full scan reads the whole allocated file. This is a single-version addressing model, not Axiom's actual run placement, canonical encoding, tombstone layout or compaction history.

Four explicit sensitivities are replayed:

1. Key-only storage, an optimistic footprint bound.
2. Co-located 128-byte values. The value size comes from the existing relational fixture; the hypothetical storage encoding remains an assumption.
3. The same records with four times the maintenance-read pages/requests, representing worse scan amplification.
4. The same records with twice the point-read pages/requests, representing more expensive cold probes.

These assumptions do not alter allocator, cache, worker, FPR, compaction or device settings of any engine.

## Compared policies

| Policy | FK work | Initial training | Rebuild work |
|---|---|---|---|
| Direct cold | Every probe reads its record pages | None | None |
| Full-scan rebuild | Read only uncertified probes | Full cold scan | Full allocated-file scan each rebuild |
| Selective capture bound | Same uncertified probes | Full cold scan | Regenerate certified keys, reuse captured live insertions, read pages containing every remaining unsupported key |
| Selective bound with spill | Same uncertified probes | Full cold scan | Same selective reads, plus read and write a private sequential update log |

**The selective cases have an unimplemented locator assumption.** The trace oracle supplies exact unsupported key identities and their physical extents. Discovering and maintaining that information, invalidating it during compaction, and storing its metadata are not charged. These cases are optimistic bounds on an eventual selective source-retrieval mechanism, not measured achievable native gains. Without that mechanism, finding unsupported keys may itself require the full scan.

The simulator still fetches every unsupported key that is absent from the current captured insertions. It therefore supplies exactly the full rebuild population used by the real model. It does not borrow the measured coverage for an insertion-only training algorithm that was never run.

The capture-memory figure includes actual live pending key bytes plus an explicitly assumed 32 bytes per captured key. A batch lasts 250 mutations; bytes are not treated as free or represented solely by harness IDs. The spill case writes every update's key plus 16 metadata bytes and rereads that log at the rebuild boundary, with separate page rounding per batch. These are extra writes beyond the shared database writes. Both strategies retain the actual model memory from the exporter.

Ordinary parent writes and their WAL cancel between alternatives and are excluded equally. No model checkpoint is persisted; initial training is charged again after any restart. Using an existing WAL or piggybacking on an existing storage pass could change the incremental cost, but neither benefit is assumed here. Transactional publication, concurrent deletion safety and recovery integration remain unqualified.

## Accounting and validation

For each layout and query alternative:

`accelerated reads = uncertified FK reads + initial training + rebuild source reads + optional spill reads`

`net read pages saved = avoided certified FK pages − initial/maintenance/spill pages`

Savings are weighted by each queried key's actual page footprint. Query coverage multiplied by average record size would be wrong if the model covers different key lengths unevenly.

The report separates startup-inclusive costs from subsequent maintenance. The break-even FK-probes-per-parent-mutation calculation holds the observed query mix, certification behavior and rebuild cadence fixed; it is an accounting projection, not a tested higher-rate concurrency workload. Spill read/write totals are also reported, so a reduction in reads cannot conceal new writes.

The exporter passed optimized and ASan/UBSan self-tests. Eight independent hand-calculated Python tests check page boundaries, duplicate-page accounting, sequential batching, startup and fallback balances, captured-key exclusions, spill rounding and writes, zero-coverage losses, and malformed traces. Three bounded smoke traces passed. Configuration, source/binary/corpus hashes, event counts and query/mutation digests are sealed and checked by the runner.

## Completed results

All 12 main traces and three smoke traces passed. The main exporter produced **1,026,000 FK probes, 57,000 parent mutations and 228 rebuilds**. The initial 384 cost scenarios passed independent page/request reconstruction and accounting checks. A subsequent replay of the exact same frozen traces adds three buffer controls, giving 672 scenarios; all 384 original scenario results remain exactly unchanged. Twelve independent accounting tests pass. This adds no training run, new query population or native engine measurement.

Tables below use 128-byte co-located values and the one-run read-amplification assumption unless stated otherwise. Every number includes cold initial training. Each column is a three-seed median; percentages are medians of paired per-seed ratios, so they need not equal ratios of separately rounded median counts. Positive savings mean fewer reads.

### Learned model with its original query behavior

| Dataset / mutations | FK profile | Full scans: request savings | Full scans: page/byte savings | Selective capture bound: page/byte savings |
|---|---|---:|---:|---:|
| nonlinear_bytes / 1,000 | uniform_live | 68.12% | -12.06% | 69.68% |
| nonlinear_bytes / 1,000 | recent_hot | -6.97% | -87.43% | -5.31% |
| nonlinear_bytes / 16,000 | uniform_live | 39.80% | -47.34% | 19.66% |
| nonlinear_bytes / 16,000 | recent_hot | -11.03% | -98.19% | -31.14% |
| psl / 1,000 | uniform_live | -4.22% | -16.81% | -16.66% |
| psl / 1,000 | recent_hot | -4.22% | -16.82% | -16.66% |
| random_bytes / 1,000 | uniform_live | -26.77% | -107.00% | -105.93% |
| random_bytes / 1,000 | recent_hot | -26.97% | -107.81% | -106.67% |

The current full-scan policy saves requests on uniform structured-key probes, but increases bytes read. The selective scenario saves bytes there, conditional on its missing locator mechanism. Recent-insert-heavy probes have much lower learned certification; the same source-maintenance work buys far fewer avoided reads. All three seeds have the same direction of result. Near-zero certification on PSL and random strings makes repeated training scans pure overhead for those controls.

### Exact answers from the already-charged insertion buffer

The capture policy already keeps the full bytes of live insertions until the next rebuild. A supplemental policy allows exact equality against that buffer to certify a query. Deletion invalidates it; rebuild expiry removes it. These are **additional exact-key proofs, not improved learned-model coverage**. Trace IDs are replay labels for exporter-validated unique bytes, not a compact identity encoding. An implementable lookup would compare the retained bytes; its CPU cost and transactional publication are not measured.

The `buffer_only` control uses the same capture lifetime and memory but no learned model, initial training or source rereads. It distinguishes model benefit from the benefit of a small exact cache. The forced-cold comparison includes recently written keys; **a native database may already serve these keys from its memtables**, reducing or eliminating the buffer’s incremental disk benefit. Neither warm-memtable behavior nor the actual native cache is simulated.

| Mutations | FK profile | Learned-only query coverage | Model + buffer coverage | Selective + buffer page savings | Buffer alone page savings |
|---:|---|---:|---:|---:|---:|
| 1,000 | uniform_live | 94.59% | 95.27% | 70.39% | 0.71% |
| 1,000 | recent_hot | 19.89% | 69.24% | 44.20% | 49.86% |
| 16,000 | uniform_live | 68.18% | 68.94% | 20.41% | 0.77% |
| 16,000 | recent_hot | 16.57% | 57.50% | 9.77% | 40.88% |

For recent-hot structured queries, buffer alone avoids more read pages than model plus selective reconstruction: training/source maintenance exceeds the model’s additional benefit. Uniform queries show the opposite: the small insertion buffer covers under 1% of requests, so most savings depend on existing learned certificates. The illustrative capture peak is about 145 KiB in the short structured traces and 154 KiB in sustained traces, including assumed per-key metadata. The growing retained models are charged separately and retain their previously reported memory problem.

### Actual simulated counts: sustained uniform structured queries

Each alternative has **144,000 cold FK probes and 16,000 parent mutations**. One read page is 4 KiB. Sequential maintenance may combine up to four pages per request.

| Policy | Read requests | Read pages | Read MiB | Extra write pages |
|---|---:|---:|---:|---:|
| Direct cold FK | 187,893 | 187,893 | 734.0 | 0 |
| Full-scan rebuild | 112,796 | 276,384 | 1,079.6 | 0 |
| Full scan + exact buffer answers | 111,403 | 274,991 | 1,074.2 | 0 |
| Selective capture bound | 87,944 | 150,522 | 588.0 | 0 |
| Selective bound + exact buffer answers | 86,551 | 149,129 | 582.5 | 0 |
| Selective bound + private delta spill | 89,079 | 154,965 | 605.3 | 4,442 |
| Exact buffer alone | 186,452 | 186,452 | 728.3 | 0 |

The private spill policy uses only model certificates for query avoidance; disk-spilled keys are not assumed to be a free resident exact buffer. Counting both its reads and writes reduces the sustained uniform original selective-capture saving from 19.66% of pages to 14.92% of total read/write pages. No model persistence writes or fsync latency benefit is assumed.

### Startup and break-even

| Mutations | FK profile | Policy | Page savings including startup | Page savings after startup | Break-even FK probes per parent mutation, including startup |
|---:|---|---|---:|---:|---:|
| 1,000 | uniform_live | Full-scan rebuild | -12.06% | 8.83% | 10.14 |
| 1,000 | uniform_live | Selective capture bound | 69.68% | 90.64% | 2.41 |
| 1,000 | uniform_live | Selective bound + exact buffer answers | 70.39% | 91.28% | 2.39 |
| 1,000 | recent_hot | Full-scan rebuild | -87.43% | -66.72% | 48.42 |
| 1,000 | recent_hot | Selective capture bound | -5.31% | 15.86% | 11.37 |
| 1,000 | recent_hot | Selective bound + exact buffer answers | 44.20% | 64.91% | 3.27 |
| 16,000 | uniform_live | Full-scan rebuild | -47.34% | -46.04% | 15.20 |
| 16,000 | uniform_live | Selective capture bound | 19.66% | 20.97% | 6.43 |
| 16,000 | uniform_live | Selective bound + exact buffer answers | 20.41% | 21.71% | 6.36 |
| 16,000 | recent_hot | Full-scan rebuild | -98.19% | -96.89% | 57.99 |
| 16,000 | recent_hot | Selective capture bound | -31.14% | -29.83% | 24.53 |
| 16,000 | recent_hot | Selective bound + exact buffer answers | 9.77% | 11.07% | 7.51 |

The tested ratio is nine FK probes per parent mutation. Full scans need roughly 10.14 probes/mutation for the short uniform trace and 15.20 for sustained uniform traffic to break even in bytes, holding the observed certification and maintenance fixed. Request-count break-even is lower because scans combine pages. These are different resource constraints; neither metric alone establishes a throughput win.

### Layout/read-amplification sensitivity

| Mutations / uniform FK | Storage model | Full scan + buffer page savings | Selective + buffer page savings |
|---|---|---:|---:|
| 1,000 | key_only_lower_bound | -2.61% | 72.51% |
| 1,000 | inline_128 | -11.42% | 70.39% |
| 1,000 | inline_128_scan_4x | -332.19% | -5.80% |
| 1,000 | inline_128_point_2x | 42.27% | 82.94% |
| 16,000 | key_only_lower_bound | -37.23% | 26.03% |
| 16,000 | inline_128 | -46.54% | 20.41% |
| 16,000 | inline_128_scan_4x | -394.70% | -126.89% |
| 16,000 | inline_128_point_2x | 11.49% | 45.04% |

The choice of source-reading mechanism materially changes the result. A selective lower bound is not a prediction that the native engine will attain it. Real overlapping runs, page residency, visibility checks, compaction changes, scan admission and source-locator maintenance must be measured before deployment claims.

## Decision

The simulations answer the requested cold-read accounting question: existing learned certificates can remove many FK probes, but frequent full source scans can consume more bandwidth than those probes saved. Selective source retrieval has useful headroom for uniform structured keys, with much less headroom after sustained turnover. Exact capture-buffer answers help recent inserts, but the buffer-only control is better for that hot workload under the forced-cold premise.

This does not qualify the candidate for production. General string coverage and sustained model memory remain unresolved. The selective locator, bounded-generation implementation, native transaction validity and real device performance are still unimplemented or unmeasured. No native engine or validated resource configuration was changed. No benchmark remains active.

Reproduction: `research_learned_disk_trace.cpp` exports actual decisions; `research_learned_disk_simulation.py` performs page accounting; `test_learned_disk_simulation.py` provides independent accounting tests; `run_learned_disk_simulation.py` freezes and runs the initial matrix; `replay_learned_disk_simulation.py` reuses its immutable traces. Exact CLI/build/source identities are in the packets. `all_scenarios.csv` contains every final per-seed result; `full-v1/analysis/membership-codec-review.json` and the capture-replay analysis contain independent arithmetic checks. Prior CPU-harness digests include additional pure-query samples, so the exporter’s prefix digest is not falsely claimed to be an identical whole-run digest from that older harness.
