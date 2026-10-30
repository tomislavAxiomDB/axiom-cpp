# Arbitrary-content exact membership prototype

Measured 2026-10-28. This replaces the earlier experiment's supplied-domain assumption with actual lossless key-identity storage. The standalone implementation accepts **every byte-string content from zero through 4,096 bytes**, and provides a separate encoding for arbitrary 64-bit unsigned integers. It does not require numeric suffixes, dense IDs, a predefined grammar, UTF-8 or a corpus lookup during queries.

All 24 measured cases and the release/ASan/UBSan correctness gates passed. The result is useful compression on shared-prefix data, with processing and merge-workspace costs. Incompressible random data remains close to its original size; the earlier sub-byte finite-domain figures do not apply to it. This is still a memory-resident prototype, not an integrated foreign-key feature or a demonstrated database speedup.

## Representation and semantics

`Base` has three explicit encodings:

- **FrontCoded:** sorted binary keys encoded by common-prefix length, suffix length and exact suffix bytes. Restart anchors and their directory are owned and charged. Each block stops at the configured restart record count or an encoded-byte budget derived from the maximum key size. Long incompressible keys can form singleton blocks and retain their complete bytes; this cost is visible.
- **Uint64Delta:** sorted full-width integers, with a first value and subsequent deltas in each block. Blocks choose delta varints or raw 64-bit values according to payload size. Values include both zero and UINT64_MAX; there is no bounded numeric-universe assumption.
- **Plain:** packed exact bytes, with offsets for variable-length keys. When all keys have equal width, the width is inferred from the actual input and offsets are unnecessary. This is the comparison base, not the proposed compressed representation.

All equality decisions compare actual reconstructed bytes and length. Hashes select mutable-delta buckets only; a hash match never certifies membership. A query receives the bytes themselves. The benchmark's corpus IDs exist solely in its input/reference machinery and are never given to the representation as a substitute for key identity.

The mutable delta also stores its identities in front-coded dictionaries. It partitions entries into buckets, each with exact key identities, current state and last sequence. Updating an existing delta entry changes its state/sequence. Inserting a new delta key decodes and rebuilds just its bucket. Temporary decoded strings are fully counted in the update peak; there is no resident full-key hash cache. Both comparison methods deliberately use this same compressed delta, isolating the base representation.

The prototype returns an exact positive or UNKNOWN. Every current member within the key-size contract is represented. A query older than the base source boundary, or hidden by a later update to the same key, conservatively returns UNKNOWN. Native integration must route UNKNOWN to the authoritative index and couple accepted positives to the actual transaction/deletion protocol. Keys beyond the prototype size bound would also need fallback; no native key-size limit was changed here.

## Additions, deletions and merges

Updates identify keys by bytes, including newly introduced content. They do not use base ranks that become invalid after insertions. Freeze installs a new active delta; reads consult active, frozen, then base. A merge sorts the frozen changes, combines them with the base, and rebuilds the base while retaining active entries by key identity.

This first general merge is synchronous and rebuilds the whole base. It currently materializes decoded keys in temporary vectors. The measured peak includes those strings, their objects/capacities, sorted changes, old and replacement bases, decoding workspaces and both deltas. For shared-prefix data, a compressed resident footprint of about 65 bytes/live grows to about **724 bytes/live during this merge**. That is a real implementation cost, not an omitted expense or a production memory bound.

Tests cover empty strings, embedded NUL and 0xff bytes, strict prefixes, 4 KiB keys differing at the last byte, one-byte limits, one-record restart blocks, empty dictionaries, full-width integer boundaries, invalid integer widths, capacity rejection, deletion/reinsertion, frozen/active precedence and historical positive safety. They exercise serialized transitions, not concurrent publication or recovery.

## Benchmark contract

Each main case starts with 20,000 live keys and performs 4,000 actual mutations: 2,000 additions and 2,000 deletions. Some additions reinsert deleted keys; most introduce genuinely new content. A merge occurs every 1,000 mutations, with restart count 32 and maximum key size 4,096 bytes. Four data distributions, two base methods and seeds 42001/42002/42003 produce 24 runs. These are explicit mechanism-fixture parameters; all validated native engine profiles remain unchanged.

The distributions are equal initial strata of 16/64/256/4096-byte random strings, random fixed 4096-byte strings, variable-length strings with repeated binary prefixes and random suffixes, and integers spread across the full uint64 range. Shared prefixes are learned by comparing the actual supplied strings during encoding, not assumed by a grammar or domain mapper.

Mixed throughput counts nine lookups after each mutation and includes synchronous merges. Mutation-only replay measures the same changes and merges without those lookups. Lookup-only timings separately measure current positive and negative probes after updates, with empty deltas after the final merge. They should not be substituted for mixed-state lookup costs. Before-update and 50/50 query phases are also retained. Inputs and expected results are generated outside timing, while byte comparisons, hashing, decoding, bucket rewrites, ownership instrumentation and merges are inside it. Each matched compressed/plain pair receives exactly the same full-content trace.

Use these measurements as mechanism evidence at the stated sizes, not as a large-table capacity, cold-storage, scalability or foreign-key throughput result. The host and compiler match the previous experiment: Xeon Platinum 8559C, GCC C++17 `-O3 -DNDEBUG -march=native`, glibc, `MALLOC_ARENA_MAX=16`; the established exclusive benchmark lock prevented overlapping builds/runs. All actual dictionary work is in memory.

## Findings

The shared-prefix distribution averaged **545.53 raw bytes/key**. Compressed initial ownership is **51.14 bytes/live (409.12 bits/live)** versus 553.85 for the plain base with the same overlay. During updates the compressed resident peak is **64.89 bytes per initial live entry**, versus 567.25 for the control. Mixed throughput is 375,914 versus 430,676 operations/second, about 12.7% lower. Positive lookup-only time is 539 versus 464 ns. This is a substantial memory reduction with a processing cost, not a throughput win.

For random 4096-byte keys, the compressed format uses about **4131 bytes/live initially**, versus 4096 for the plain format; no compression advantage was observed. The random mixed-length and sparse-uint64 fixtures also favor the plain base in these simple codecs. Supporting arbitrary content therefore does not justify advertising universal sub-byte storage. More sophisticated encodings or partial positive coverage are separate candidates, not measured properties of this implementation.

## Integration boundary

The typed encoding API exists in the standalone research headers. It has not been wired into the relational catalog or transaction path. The eventual dispatch can use the relational schema's key type: integer encodings for suitable scalar integer keys, lossless byte-string encodings for text/bytes or canonical composite tuples. Signed integers and composite tuples must preserve the engine's existing canonical equality/encoding rules.

The current relational codec treats kBytes as arbitrary bytes and kText as validated UTF-8 that rejects NUL; this prototype supports the broader byte domain. No collation, normalization or native SQL semantics were changed. The production FK path still needs existence-only commit dependencies, parent-deletion exclusion, snapshot ownership, publication and restart qualification. The known partial native FK work and secondary-index/API performance objectives remain open.

## Evidence and reproduction

Source: [base encodings](../bench/relational/research_arbitrary_key_base.h), [mutable membership wrapper](../bench/relational/research_arbitrary_membership.h), [harness and tests](../bench/relational/research_arbitrary_membership.cpp), [tracked runner](../bench/relational/run_arbitrary_membership_research.py).

Evidence root: `/mnt/ebs-archive/axiom-relational-constraints.20261028/research/arbitrary-positive-membership-bench`. The `full-v1/` packet retains immutable manifests, executable/source hashes, exact argument lists, results, exit status and GNU-time RSS/CPU for every case. `analysis.json` independently verifies all twelve paired traces, all configurations, source/binary provenance and arithmetic. `smoke-v1/` contains the final-source sanitizer smoke results; `build/manifest.json` records compile settings and hashes. Release and ASan/UBSan self-tests passed. No native engine build or benchmark was run.

Rebuild with the recorded flags under `/mnt/nvme1/.axiom-benchmark.lock`, execute `--self-test`, and run `run_arbitrary_membership_research.py --binary <absolute-path> --output-root <new-empty-packet> --mode full` in a tracked service with that same external lock. The completed service is `axiom-arbitrary-membership-full-20261028-v1.service`, now inactive/success. No commit or push was performed.

Requested capacities below include complete identity data and metadata. Allocator-usable buffers are separately retained; their accounting excludes the top-level Certificate object's allocator rounding. Both exclude allocator arena overhead and the harness's corpus/oracle. Process RSS is separate. Resident peaks are sampled after every mutation; their denominators are the 20,000 initial live entries (live count briefly falls to 19,999 between paired delete/add operations). Update/merge peaks include the actual materialized workspace but no concurrent reader-retained generations. Four merges per replay are too few for a credible tail-latency distribution, so the table reports observed maxima.

## Full measurements

All 24 cases passed. Eight parameter groups each have three seeds; all 12 compressed/plain pairs have identical full-content mutation/query traces. Sealed binary/source/build identities, effective configurations, exit status, counts and memory/timing arithmetic were independently checked.

Both methods use the same compressed mutable overlay. `plain` means an uncompressed immutable base; `compressed` uses front coding for byte strings and delta coding for sparse uint64 values. Every query uses actual key bytes and exact equality; there is no supplied dense key domain.

| Dataset | Base | Raw mean B/key | Initial B/live | Between-merge resident peak B/live | Update/merge peak B/live |
|---|---|---:|---:|---:|---:|
| random_4096 | compressed | 4096.00 | 4131.31 [4131.31–4131.31] | 4333.12 [4332.50–4333.33] | 12796.26 [12795.01–12796.67] |
| random_4096 | plain | 4096.00 | 4096.31 [4096.31–4096.31] | 4298.12 [4297.50–4298.33] | 12726.26 [12725.01–12726.67] |
| random_mixed | compressed | 1108.00 | 1124.18 [1124.18–1124.23] | 1178.93 [1178.21–1181.46] | 3496.96 [3496.13–3503.52] |
| random_mixed | plain | 1108.00 | 1116.31 [1116.31–1116.31] | 1171.06 [1170.37–1173.58] | 3481.21 [3480.41–3487.78] |
| shared_prefix | compressed | 545.53 | 51.14 [51.04–51.17] | 64.89 [64.74–65.45] | 723.53 [723.38–725.12] |
| shared_prefix | plain | 545.53 | 553.85 [553.72–553.88] | 567.25 [567.15–568.62] | 1727.28 [1727.14–1730.68] |
| uint64_sparse | compressed | 8.00 | 8.62 [8.62–8.62] | 9.80 [9.79–9.80] | 53.70 [53.68–53.72] |
| uint64_sparse | plain | 8.00 | 8.31 [8.31–8.31] | 9.49 [9.49–9.50] | 53.09 [53.08–53.12] |

| Dataset | Base | Positive lookup ns | Negative lookup ns | Mixed ops/s | Update including merges ns | Worst merge ms |
|---|---|---:|---:|---:|---:|---:|
| random_4096 | compressed | 819.1 [794.1–821.8] | 581.2 [575.0–585.6] | 94348 [91240–95218] | 57617.5 [54641.9–63653.3] | 51.890 |
| random_4096 | plain | 593.9 [588.3–594.3] | 281.9 [280.2–282.0] | 100653 [98173–101219] | 51618.2 [51433.5–51769.8] | 43.953 |
| random_mixed | compressed | 484.5 [482.2–489.5] | 417.1 [411.6–417.9] | 304320 [292116–307197] | 13900.0 [12648.3–14492.0] | 14.797 |
| random_mixed | plain | 346.7 [345.5–350.5] | 213.6 [212.4–213.8] | 331287 [320715–339720] | 12621.3 [11665.1–13860.8] | 13.653 |
| shared_prefix | compressed | 538.8 [530.4–539.3] | 524.7 [515.3–526.1] | 375914 [373549–376773] | 15100.8 [14966.4–15160.2] | 10.216 |
| shared_prefix | plain | 463.7 [459.7–465.7] | 437.1 [434.5–440.2] | 430676 [429988–431204] | 10512.0 [10389.6–12362.5] | 7.911 |
| uint64_sparse | compressed | 171.4 [170.9–173.0] | 173.0 [171.1–177.1] | 1780979 [1754840–1792099] | 2841.4 [2814.0–2852.8] | 1.452 |
| uint64_sparse | plain | 144.1 [143.9–145.5] | 145.7 [144.5–146.9] | 2132343 [2119097–2158059] | 2098.9 [2092.4–2124.6] | 0.732 |

Values are medians [minimum–maximum] across all three seeds, except the last column, which is the worst merge across both replays and all seeds. Each case has 20,000 initial live keys, 2,000 actual additions and 2,000 actual deletions, four periodic merges per replay, and nine lookups per mutation. Both the mixed and update-only timings include their merges.

Across all cases: 864,000 mixed-query checks, 28,800,000 pure-query checks and 1,152,000 final-corpus checks; zero false positives or current-state false negatives. Case traces contain 35,978 new-content insertions and 12,022 reinsertions (each trace is replayed twice; paired methods repeat identical traces).

Memory figures are requested owned capacities, not just compressed payload bytes. Resident peaks are sampled after every mutation. Update/merge peaks include temporary full-key materialization and reconstruction; they exclude initial construction, allocator arena overhead, external trace/oracle storage and concurrent reader generations. The usable-byte fields omit top-level Certificate allocator padding. Process RSS is separately retained in `analysis.json`.

The random-mixed dataset has equal 16/64/256/4096-byte initial strata; the long-random dataset uses 4096-byte strings. Shared-prefix strings contain variable random binary suffixes and binary prefixes, and uint64 values span the full type range. This establishes behavior on the specified bounded-key fixtures, without claiming native FK/storage-engine performance or production snapshot/concurrency qualification.
