# Trained function-space membership experiment — 2026-10-28

This experiment trains functions from the actual key bytes and checks whether their outputs can act as exact-positive foreign-key certificates. It is separate from the earlier supplied-domain occupancy and front-coded dictionary experiments. No generator parameters, natural key IDs, or external key-to-coordinate mapping are given to the learner.

The tested generator learns a real relationship on the nonlinear control. That result does not establish a general-purpose accelerator for arbitrary strings. The real-string and random-byte controls are essential to interpreting the results.

## Reproducible inputs and scope

- Initial population: 8,000 distinct keys. Trace: 500 actual deletions and 500 actual additions, including both reinsertion and new content. Nine queries follow each mutation; periodic rebuild every 250 mutations.
- Pure lookup phases: 100,000 present and 100,000 absent queries before mutations and again after the final rebuild.
- Seeds: 42001, 42002, 42003. Paired variants use byte-for-byte identical key/operation/query traces, checked by the runner.
- Four string lengths in the binary fixtures: 16, 64, 256, and 4,096 bytes, equally represented. Length classes have different first bytes, so the random control deliberately clusters lengths. Other random-control bytes are random.
- Nonlinear fixture: random literal context plus a quadratic numeric field. Only the fixture knows the generating function; the trained representation receives sorted strings.
- Real strings: 8,000 initial literal rules selected from the installed Public Suffix List, including UTF-8, wildcard and exception bytes. No rule expansion or normalization. Corpus and MPL-2.0 notice are sealed with SHA-256 hashes in each packet.
- Block size 64; inverse search radius 2. The main 39-case matrix compares constant, linear and cubic models on the nonlinear control, cubic on the other datasets, and plain-key controls.
- Standalone serial C++17 CPU experiment. glibc, `MALLOC_ARENA_MAX=16`, `-O3 -DNDEBUG -march=native`. Builds and runs hold `/mnt/nvme1/.axiom-benchmark.lock`.
- Native Axiom settings and execution paths are unchanged. This measures representation ownership, CPU costs and logical certificate coverage; it does not measure physical disk reads or native FK transaction throughput.

Evidence root: `/mnt/ebs-archive/axiom-relational-constraints.20261028/research/learned-function-membership-bench/`.

## Mechanism and exactness

Each block removes its common literal prefix and fits least-squares degree 0, 1 or 3 functions from normalized sorted position to suffix length and 32-bit byte chunks. The stored double coefficients, rather than higher-precision training temporaries, are used for certification and queries.

**Residual mode** stores exact signed bit-packed corrections, selecting raw components when they are smaller. It reconstructs every base key exactly.

**Model-only mode** retains no residual or raw component payload. Training reconstructs each coordinate and compares its entire length and bytes to the actual source key. A validity bit is set only on equality. A query can be certified only by exact equality with a verified output. Otherwise it returns UNKNOWN and requires the authoritative database check. Thus low certificate coverage cannot be presented as correct rejection of present foreign keys.

The inverse fits a query-byte feature to position. Its first eight variable bytes are a deliberately simple feature, which misses late distinguishing bytes in long keys. A radius-bounded probe is followed by exact binary search over certified coordinates; partial validity uses a charged rank/select directory. The result separately reports inverse hits and fallback decodes. Good forward-model coverage is not evidence that this inverse is effective.

Deletion revokes a stable coordinate. Insertions and reinsertions remain UNKNOWN until a subsequent authoritative rebuild certifies them. Old snapshots predating a model generation return UNKNOWN. The first strategy replaces the whole model using the current densely sorted ranks; the follow-up retains previous generators and adds new ones without renumbering old coordinates.

## Validation and measurement boundaries

Release and ASan/UBSan self-tests cover binary boundaries, empty strings, embedded NULs, strict prefixes, 4 KiB strings, changed-byte/changed-length nonmembers, sparse certificate selection, inverse collisions, delete/reinsert behavior, source floors, and randomized historical snapshots. The quadratic test requires over 90% cubic certification and improvement over the constant control. All 39 main cases and four smoke cases passed, with no observed false positives. These checks supplement the exact-certification construction; a finite test is not a universal correctness proof.

Reported resident bytes include representation objects, vector capacities, prefix literals, model parameters, residual/raw payloads, validity/revocation bits, inverse metadata, rank/select and decode scratch. Resident requested capacities are the headline; allocator-usable sizes are also exposed. Top-level stack object sizes are counted as their object sizes.

Rebuild timing includes actual full-key source materialization and sorting. Rebuild peaks include old/new representations, training workspace and the materialized source. Unmatched-key copies in the retained strategy must also be charged. The fixture's entire corpus and oracle are excluded from representation ownership. Process RSS includes those fixtures and two representations during the independent mutation-only replay, so it is not a substitute for the ownership measurement.

Pure lookup timers exclude oracle validation. Mixed timers include updates and nine queries per update, plus rebuild time; fresh replay separately measures update/rebuild cost. Per-update clock overhead remains in the microbenchmark. Four rebuilds are far too few to characterize tail latency. Three-seed medians and ranges are descriptive, not significance tests.

## Interpretation of the first matrix

Initial nonlinear model-only coverage is **97.6% with cubic fits and 0% with constant or linear fits**. This is direct evidence that training learned an exact key relationship. Replacing the whole model after churn reduces cubic coverage to **2.4125–8.8%**: random gaps change the rank-to-key relationship. This failure motivated the retained-coordinate follow-up, rather than rejecting the whole function-space hypothesis.

Prefix preprocessing supplies most of the residual mode's compression. The constant control already uses about 92.92 resident bytes per entry, compared with 1,116.19 for plain keys; cubic starts at 91.90. Its smaller final allocated capacity is not a demonstrated reduction in encoded information: cubic's used parameter/residual/raw/prefix payload is slightly larger than the constant control. The clear learning result is the model-only certification ablation.

The real public-suffix corpus has essentially zero model-only coverage, and the random-byte corpus has zero. Residual mode handles both exactly, but is larger and slower than plain keys in these fixtures. This establishes a limitation of the tested polynomial features and partitioning, not a theorem about every learned representation.

## First matrix: three-seed medians

Bytes are requested resident capacity per live table entry, including unused capacity. Coverage is the percentage of authoritative present keys certified by the model. Zero-coverage lookups do no useful positive certification. Positive-query latency includes UNKNOWN outcomes.

| Dataset | Method / degree | Initial B/entry | Final B/live | Initial → final coverage | Initial → final positive query, µs |
|---|---|---:|---:|---:|---:|
| nonlinear_bytes | certificate / 0 | 28.53 | 28.53 | 0.000% → 0.000% | 0.029 → 0.030 |
| nonlinear_bytes | certificate / 1 | 30.58 | 30.58 | 0.000% → 0.000% | 0.034 → 0.034 |
| nonlinear_bytes | certificate / 3 | 34.74 | 34.74 | 97.600% → 8.800% | 1.671 → 0.899 |
| nonlinear_bytes | plain / 0 | 1116.19 | 1113.35 | 100.000% → 100.000% | 0.601 → 0.570 |
| nonlinear_bytes | residual / 0 | 92.92 | 92.92 | 100.000% → 100.000% | 8.423 → 2.243 |
| nonlinear_bytes | residual / 1 | 92.92 | 92.92 | 100.000% → 100.000% | 6.565 → 1.823 |
| nonlinear_bytes | residual / 3 | 91.90 | 83.71 | 100.000% → 100.000% | 6.419 → 1.789 |
| psl | certificate / 3 | 8.71 | 8.76 | 0.000% → 0.025% | 0.033 → 0.114 |
| psl | plain / 0 | 21.09 | 21.06 | 100.000% → 100.000% | 0.152 → 0.152 |
| psl | residual / 3 | 45.43 | 45.45 | 100.000% → 100.000% | 1.403 → 1.366 |
| random_bytes | certificate / 3 | 370.24 | 370.24 | 0.000% → 0.000% | 0.037 → 0.037 |
| random_bytes | plain / 0 | 1116.19 | 1116.76 | 100.000% → 100.000% | 0.307 → 0.306 |
| random_bytes | residual / 3 | 1944.00 | 1944.00 | 100.000% → 100.000% | 37.639 → 37.031 |

The full per-seed results, allocated/used payload attribution and paired ratios are in `full-v1/summary.json` and `full-v1/analysis/membership-codec-review.json`.

## Preserve trained coordinates through mutation

The follow-up keeps each admitted generator and its original coordinates. A deletion revokes the key in every layer. At rebuild, currently certified keys are matched against the authoritative source; missing deletion hooks cause rejection. Only unmatched current keys train a new model. A model with zero valid outputs is discarded, with its training time and transient memory still charged. Global snapshot floors prevent an appended generation from certifying an earlier snapshot. No full-key insertion overlay is retained.

All nine matched cases and three smoke cases passed, together with release and sanitizer tests. The runner verified each main trace against both the original certificate and plain controls. The following are three-seed medians.

| Dataset | Final coverage | Final resident B/live | Positive query, µs | Mixed ops/s including rebuild | Rebuild peak B/live | Largest of four rebuilds, ms |
|---|---:|---:|---:|---:|---:|---:|
| nonlinear_bytes | 92.000% | 48.111 | 1.657 | 114,781 | 1269.07 | 18.22 |
| psl | 0.050% | 26.276 | 0.253 | 445,770 | 105.96 | 5.50 |
| random_bytes | 0.000% | 0.022 | 0.002 | 39,096 | 2793.11 | 65.52 |

Nonlinear final coverage is **91.7–92.8875%**, compared with **2.4125–8.8%** after replacing and renumbering the whole model. Resident memory is **34.764–48.210 B/live**. The benefit is preservation of original certificates; only one or two layers survive, and three or four attempted new models certify no keys. This motivates the larger turnover check below.

Random data discards every learned model and returns UNKNOWN for every query. Its 0.022 B/entry retained shell and very fast lookup are therefore **not an acceleration win**. Public-suffix coverage remains negligible despite multiple training attempts.

## Sustained turnover: the short-run gain is insufficient

The qualified retained-model binary was then run unchanged on three longer nonlinear traces: **8,000 additions plus 8,000 deletions**, still 8,000 initial entries, rebuild every 250 mutations, and the same block size, degree, query counts, seeds and allocator. This is a scale extension, not a different engine configuration. All three cases passed, including all exact-positive checks. The larger corpus changes the positive fraction of mixed queries, so throughput is not a paired comparison against the shorter trace.

| Seed | Final coverage | Resident B/live | Layers | Positive query, µs | Rebuild peak B/live | Largest of 64 rebuilds, ms |
|---|---:|---:|---:|---:|---:|---:|
| 42001 | 50.4000% | 902.52 | 43 | 12.834 | 2637.90 | 108.25 |
| 42002 | 46.6500% | 701.90 | 35 | 10.932 | 2410.65 | 97.37 |
| 42003 | 48.0625% | 826.11 | 40 | 12.327 | 2533.75 | 108.02 |

Median final coverage is **48.0625%**, resident ownership **826.11 B/live**, and positive-query time **12.33 µs**. The initial state had 97.6% coverage at 34.76 B/entry. Retaining old coordinates avoids destroying old certificates, but this implementation adds layers faster than it certifies new identities efficiently. It neither maintains coverage nor stays compact under sustained turnover. At least 53.4–63.6% of the final certified members still belong to the initial generation, based on the number of later admitted coordinates; later admissions can include reinsertions, so they are not a count of newly learned unique keys.

The first sustained launch stopped in preflight before any benchmark process: the runner incorrectly required enough public-suffix rows for this synthetic-only trace. The corrected guard applies corpus cardinality to PSL cases only; existing PSL requirements remain unchanged. `sustained-v1` preserves that refusal and `sustained-v2` contains the three accepted runs. No binary or model setting changed.

## Decision and remaining limits

**Testing completed: 51 measured cases, seven smoke cases, and optimized plus ASan/UBSan self-tests passed. No false positives were observed.** The fitted functions demonstrably learn a compact exact-positive representation on structured keys. The deletion overlay materially preserves those learned certificates. Both are useful experimental results.

**This implementation does not meet the general arbitrary-string, compact-memory and sustained-mutation requirements.** Public-suffix and random-byte coverage is negligible, and the retained version accumulates too much state under turnover. Exact residual fallback preserves identity but does not fix the unfavorable CPU/space tradeoff on the unstructured fixtures. More expressive coordinate features or partitions are hypotheses, not measured improvements in this packet.

No native foreign-key path was changed, and this experiment does not measure native performance regressions or speedups. Production integration, concurrency/MVCC ownership, recovery and disk-backed end-to-end comparison remain unqualified. The broader relational production-readiness objective remains open.

## Implementation and receipts

- `bench/relational/research_learned_key_model.h`: fitted forward decoder, exact residual/raw controls and exhaustive model-only certification.
- `bench/relational/research_learned_membership.h`: trained inverse, exact fallback and revocations.
- `bench/relational/research_retained_learned_membership.h`: retained generations, authoritative-source validation and append/discard policy.
- Corresponding `*_tests.h` and `*.cpp` files contain qualification and measurement harnesses. The three `run_*learned_membership_research.py` scripts seal inputs, reject configuration/trace drift and record per-process resources.
- Evidence: `build/manifest.json`, `build-retained/manifest.json`, `full-v1/summary.json`, `retained-v1/summary.json`, `sustained-v2/summary.json`; each packet includes the source/binary/corpus identities and individual results. Analysis notes retain paired ratios, coverage attribution and provenance details.

To reproduce, compile the relevant harness with the flags in its build manifest, run `--self-test` under the exclusive benchmark lock, then run its corresponding runner with `--binary`, a fresh `--output-root`, and `--mode full`. The retained nine-case runner additionally accepts `--baseline-root` pointing at the completed first matrix; the sustained driver uses the unchanged retained binary and its explicit larger trace. Set `MALLOC_ARENA_MAX=16` for the standalone run.
