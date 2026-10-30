# Exact positive membership: additions, deletions and periodic merges

Measured 2026-10-28. The requested standalone experiment completed: **58/58 cases passed**. This simple compressed representation saves steady memory with very small overlays, but the bitmap controls are substantially faster. The reserved mutation overlay often costs more than the compressed base. No Axiom engine configuration or native database code was changed by this experiment.

## What was implemented

The accelerator receives a supplied, exact finite domain mapping keys to stable integer positions. Its base divides positions into 65,536-position blocks (the range of a uint16 coordinate). Each block stores either sorted uint16 minority positions, an occupancy bitmap, or a uniform-state marker, whichever payload is smaller. This is simple exact sparse coding, not Elias–Fano, a learned codec, or automatic domain discovery.

Updates enter an exact open-addressed table. Each occupied slot stores a position/state and last sequence number in 16 bytes; the table reserves a power-of-two capacity at no more than half occupancy. A positive answer must satisfy the supplied domain grammar and snapshot boundary. UNKNOWN requires the normal authoritative lookup; it must not be interpreted as proof of absence. Supported current snapshots have full positive coverage. Older snapshots can conservatively fall back.

Periodic merge strategy:

1. After the configured number of actual mutations, freeze the existing overlay and install an empty active overlay. Lookups give active entries precedence over frozen entries and the base.
2. Sort the frozen positions, fold them into affected blocks using one reusable 8 KiB bitmap workspace, and choose each replacement block's representation by payload size.
3. Advance the base source sequence and release the frozen overlay. Preserve the active overlay. Deterministic tests exercise writes to both generations, including deletion followed by reinsertion.

The timed implementation performs these merges synchronously and replaces blocks in place. It **does not** qualify concurrent publication, reader-grace reclamation, transaction commit validation, durability, or restart. Production immutable generations would require additional ownership and memory accounting.

## Workload and measurement

Single-thread C++17, GCC release build with `-O3 -DNDEBUG -march=native`, glibc and `MALLOC_ARENA_MAX=16`, on the existing Xeon Platinum 8559C host (32 logical CPUs, 320 MiB aggregate L3). The benchmark owns the established exclusive benchmark lock. These are explicit standalone fixture sizes, separate from the validated native benchmark profiles.

Most runs perform two million actual mutations, alternating random deletions of present keys with random additions of absent keys. Every mutation is followed by nine uniform in-domain lookups. Initial populations are exact, rather than Bernoulli estimates. Inputs are generated before timing and are identical across methods, merge intervals and matched seeds. Reinsertions are included. Separate one-way controls perform 100,000 actual additions or deletions starting from 900,000 live entries in a one-million-position domain.

The main matrix uses seeds 42001, 42002 and 42003. Results give medians and full ranges, not confidence intervals. The single-seed one-way controls are labeled. Mixed throughput counts one mutation plus nine lookups and includes all synchronous merges, including the final drain. A fresh, identical replay measures mutation-only cost including merges. Lookup-only phases measure empty-overlay in-domain access before and after mutation; table lookup values use the after-mutation in-domain phase, taking the median across seeds. The before-mutation phase remains separately available in the raw JSON. Separate 50%-outside-domain lookup results remain in the raw JSON and are not substituted for in-domain costs.

Trace construction, oracle work and final validation are outside timed kernels. Common trace reads, parser work and query-output stores are inside the corresponding kernels. Mixed wall time including memory-accounting instrumentation is also retained. The raw mutable bitmap is a current-state lower-cost baseline; the bitmap-with-overlay comparator retains the same timestamped overlay and merge protocol as the compressed candidate. The raw bitmap is not itself an MVCC/FK implementation.

## Principal result: ten million positions, 99% occupied

This means 9.9 million live table entries. Bytes below include object/model metadata, block descriptors and **all reserved overlay capacity**, not just populated payload. The throughput median includes merges. Worst pause is the largest observed merge across all three seeds.

| Representation / merge interval | Steady bytes/live | Steady bits/live | Merge peak bytes/live | Mixed million ops/s | Worst merge pause |
|---|---:|---:|---:|---:|---:|
| Compressed / 10,000 updates | 0.07405 | 0.5924 | 0.13601 | 12.82 | 1.77 ms |
| Compressed / 100,000 updates | 0.44476 | 3.5581 | 0.94168 | 13.93 | 7.98 ms |
| Compressed / 1,000,000 updates | 3.41043 | 27.2834 | 7.27509 | 13.98 | 58.02 ms |
| Bitmap with same overlay / 100,000 | 0.55082 | 4.4066 | 1.04840 | 48.95 | 7.03 ms |
| Direct mutable bitmap | 0.12627 | 1.0101 | 0.12627 | 452.39 | No merge |

The compressed base itself is only **208,568 bytes**: 100,000 holes at two bytes each plus 153 block descriptors at 56 bytes each. Total steady requested capacity is:

`base bytes + 248 object/model bytes + 16 × next_power_of_two(2 × merge_interval)`

At the smallest interval, this is 733,104 requested bytes and 734,232 allocator-usable bytes. At 100,000 updates the overlay alone reserves 4,194,304 bytes. The overlay accounts for approximately 71.5%, 95.3% and 99.4% of steady storage at the three intervals. The larger thresholds therefore do not preserve the attractive base-only space figure.

Increasing the interval from 100,000 to one million gives about 0.39% more mixed throughput while using 7.67 times the steady memory. The smallest compressed interval saves about 41% of steady memory relative to the raw bitmap, but its merge peak already slightly exceeds that bitmap's memory. The same-overlay control is about 3.5 times faster than the compressed candidate at the matching interval; raw bitmap throughput is about 35 times higher than the smallest-overlay candidate in this fixture. These are mechanism comparisons, not database throughput predictions.

## Additions, deletions and density

The one-way addition run ends with all one million positions present. Compressed steady capacity falls from **0.17657 to 0.03391 bytes/live** as blocks become uniform. Its mixed rate is 17.28 million ops/s; mutation-only cost including merges is 184.82 ns/update. The deletion run ends with 800,000 live entries: **0.17657 to 0.19864 bytes/live**, 70.48 million mixed ops/s and 57.73 ns/update including merges. These one-seed runs test different evolving densities; their different rates do not establish an inherent insertion/deletion asymmetry.

At 99.9% occupancy in a one-million-position domain, merging every 1,000 updates uses **0.03595 bytes/live (0.2876 bits/live)** steady and 0.08459 at the tracked merge peak, with 21.86 million mixed ops/s. No matching direct-bitmap timing arm was run at that exact size/density.

At 90% and 50% occupancy, the adaptive candidate chooses bitmap blocks, so its overlay and block metadata add memory and processing cost over a raw bitmap. At 100 million positions/99% occupancy with a one-million-update interval, the candidate uses 0.36000 bytes/live steady and 0.77115 peak, runs at 10.93 million mixed ops/s, and has a largest observed merge pause of 90.91 ms.

The variable-length string arm uses exact canonical `acct/<decimal-position>` keys, including prefix, length, digit and leading-zero validation. At ten million positions/99% occupancy and a 100,000-update interval it uses the same representation bytes as integers, delivers 12.33 million mixed ops/s and roughly 64 ns in-domain lookup-only access. Unsupported arbitrary byte strings return UNKNOWN with zero acceleration coverage. These results do not demonstrate compact mapping of general arbitrary strings.

## Accounting and correctness

The headline bytes are requested allocated capacities; allocator-usable capacities are also measured. Counts include reserved empty overlay slots, descriptors and supplied-domain metadata. Merge peaks include two overlays, sorted frozen changes, block workspace, tracked local descriptors and replacement payload alongside its predecessor. They cover serialized update/merge ownership, not a full process/lifecycle peak, construction workspace, allocator arenas or retained RCU generations. Maximum bytes/live uses the live count at the sampled boundary; one-way final values use the final live count.

The full process RSS high-water marks range from about 34 to 576 MiB and include input traces, reference arrays, query-output buffers and generation work. RSS is not the accelerator's footprint. All accelerator footprints fit within the host's aggregate L3 capacity; cache residency was not measured. No cold-DRAM or disk performance claim is supported.

Release and ASan/UBSan invariant tests passed. Final-source sanitizer smoke passed all four integer/string and certificate/bitmap fixtures. The full matrix checked 975.6 million interleaved lookup answers, 464 million lookup-only answers, 2.114 billion final domain positions across the mixed and mutation-only replays, and 600,000 unsupported byte keys. No observed false positives or current-supported false negatives occurred. Dedicated small tests cover old snapshots, deletion/reinsertion, active/frozen precedence, boundary domains, capacity rejection and merge-source validation. The deterministic handoff tests are serial, not concurrent race tests.

Independent review verified all 58 result configurations, paired traces, source/binary provenance and space-accounting formulas. The 10M experiments have 200, 20 or 2 merges per run at their respective thresholds; the largest-threshold p95 is effectively a maximum over two events, not a robust tail estimate.

## Reproduction and evidence

Implementation: [research_positive_membership.cpp](../bench/relational/research_positive_membership.cpp), [representation](../bench/relational/research_positive_membership.h), [correctness fixtures](../bench/relational/research_positive_membership_tests.h), [runner](../bench/relational/run_positive_membership_research.py).

Evidence root: `/mnt/ebs-archive/axiom-relational-constraints.20261028/research/positive-membership-bench`. `full-v1/manifest.json` seals the inputs and exact case matrix; every case retains command, result, GNU-time resource usage and acceptance record. `full-v1/summary.json` preserves per-metric median/min/max and seed values. `analysis.json` contains independently checked aggregation and provenance. `build/manifest.json`, `smoke-v2/` and `tracked-service.status` retain build, sanitizer and lifecycle evidence. Full service `axiom-membership-full-20261028-v1.service` completed successfully; no benchmark remains active.

Compile the standalone source with the release flags above under `/mnt/nvme1/.axiom-benchmark.lock`. Run `--self-test`, then use the Python runner with `--binary <absolute-binary> --output-root <new-empty-packet> --mode full` under the same exclusive lock and a tracked service. The packet contains exact argument lists; do not substitute these fixture settings into native Axiom configuration.

This completes the requested representation benchmark. Native FK integration, secondary-index qualification and relational API performance work remain open. No commit or push was performed.

## Complete measured matrix

All 58 cases passed; 22 parameter groups, 20 exact-trace groups, and 38 paired candidate/control cases were verified. Binary, sealed sources, build manifest, run manifests and effective configuration match. All supported current-snapshot checks had zero false positives and zero false negatives.

Values are three-seed medians except add/delete-only cases (one seed). Brackets show the full three-seed range. Mixed Mops/s counts nine lookups plus one actual mutation, including synchronous merges; update-only ns also includes merges. B/live includes reserved overlay capacity. Peak B/live includes tracked merge scratch but excludes construction and allocator arena metadata.

| Domain / keys / density / pattern | Method; merge interval | Initial → final B/live | Peak B/live | Mixed Mops/s [range] | Lookup ns [range] | Update ns [range] | Merge p50 / worst ms |
|---|---|---:|---:|---:|---:|---:|---:|
| 1M / integer / 90% / add | bitmap; 1,000 | 0.1390 → 0.1251 | 0.1390 | 771.43 | 0.74 | 2.37 | 0.000 / 0.000 |
| 1M / integer / 90% / add | certificate; 1,000 | 0.1766 → 0.0339 | 0.2399 | 17.28 | 2.81 | 184.82 | 0.153 / 0.293 |
| 1M / integer / 99.9% / balanced | certificate; 1,000 | 0.0359 → 0.0359 | 0.0846 | 21.86 [21.83–21.88] | 32.78 [32.67–32.96] | 107.59 [107.37–107.62] | 0.062 / 0.088 |
| 10M / integer / 99% / balanced | bitmap; 100,000 | 0.1263 → 0.1263 | 0.1263 | 452.39 [449.96–477.38] | 1.35 [1.30–1.38] | 4.61 [4.58–4.69] | 0.000 / 0.000 |
| 10M / integer / 99% / balanced | bitmap_overlay; 100,000 | 0.5508 → 0.5508 | 1.0484 | 48.95 [47.77–49.83] | 8.24 [7.93–8.95] | 79.28 [78.52–79.86] | 6.041 / 7.028 |
| 10M / integer / 99% / balanced | certificate; 10,000 | 0.0741 → 0.0741 | 0.1360 | 12.82 [12.81–12.83] | 54.20 [54.16–54.37] | 232.08 [231.67–232.23] | 1.632 / 1.771 |
| 10M / integer / 99% / balanced | certificate; 100,000 | 0.4448 → 0.4448 | 0.9417 | 13.93 [13.91–13.95] | 54.42 [54.25–54.52] | 138.13 [137.76–138.27] | 7.029 / 7.983 |
| 10M / integer / 99% / balanced | certificate; 1,000,000 | 3.4104 → 3.4104 | 7.2751 | 13.98 [13.94–13.98] | 54.68 [54.64–54.76] | 107.25 [106.40–107.28] | 55.728 / 58.015 |
| 10M / integer / 90% / balanced | bitmap; 100,000 | 0.1389 → 0.1389 | 0.1389 | 459.14 [414.11–469.91] | 1.38 [1.37–1.42] | 4.60 [4.52–4.66] | 0.000 / 0.000 |
| 10M / integer / 90% / balanced | certificate; 10,000 | 0.1981 → 0.1981 | 0.2671 | 63.26 [62.74–63.42] | 5.78 [5.76–6.07] | 77.52 [77.27–77.62] | 0.633 / 0.757 |
| 10M / integer / 90% / balanced | certificate; 100,000 | 0.6059 → 0.6059 | 1.1615 | 47.29 [47.00–47.79] | 8.03 [8.02–8.08] | 83.86 [83.79–84.09] | 6.617 / 7.620 |
| 10M / integer / 90% / balanced | certificate; 1,000,000 | 3.8681 → 3.8681 | 8.3802 | 35.70 [34.55–35.83] | 9.61 [9.44–9.92] | 100.75 [98.96–101.20] | 77.603 / 80.352 |
| 10M / integer / 50% / balanced | bitmap; 100,000 | 0.2500 → 0.2500 | 0.2500 | 438.32 [397.54–466.53] | 1.37 [1.32–1.45] | 4.66 [4.62–4.74] | 0.000 / 0.000 |
| 10M / integer / 50% / balanced | certificate; 10,000 | 0.3566 → 0.3566 | 0.4808 | 62.99 [62.90–63.16] | 5.94 [5.85–5.95] | 77.20 [77.15–77.27] | 0.633 / 0.783 |
| 10M / integer / 50% / balanced | certificate; 100,000 | 1.0906 → 1.0906 | 2.0921 | 46.56 [46.48–47.58] | 8.36 [8.12–8.84] | 84.49 [84.22–85.11] | 6.719 / 7.695 |
| 10M / integer / 50% / balanced | certificate; 1,000,000 | 6.9626 → 6.9626 | 15.1998 | 34.56 [34.46–34.77] | 9.37 [9.36–9.68] | 104.43 [103.44–106.48] | 81.116 / 84.954 |
| 10M / string / 99% / balanced | bitmap; 100,000 | 0.1263 → 0.1263 | 0.1263 | 68.47 [67.74–68.70] | 12.60 [12.33–12.76] | 15.10 [15.08–15.29] | 0.000 / 0.000 |
| 10M / string / 99% / balanced | certificate; 100,000 | 0.4448 → 0.4448 | 0.9417 | 12.33 [12.31–12.34] | 63.76 [63.63–63.79] | 148.35 [147.21–148.42] | 7.025 / 7.409 |
| 100M / integer / 99% / balanced | bitmap; 1,000,000 | 0.1263 → 0.1263 | 0.1263 | 163.85 [163.64–167.47] | 2.70 [2.63–2.75] | 7.70 [7.56–7.72] | 0.000 / 0.000 |
| 100M / integer / 99% / balanced | certificate; 1,000,000 | 0.3600 → 0.3600 | 0.7712 | 10.93 [10.91–10.99] | 67.11 [66.74–67.15] | 180.76 [180.59–181.28] | 88.709 / 90.905 |
| 1M / integer / 90% / delete | bitmap; 1,000 | 0.1390 → 0.1563 | 0.1563 | 838.14 | 0.74 | 1.54 | 0.000 / 0.000 |
| 1M / integer / 90% / delete | certificate; 1,000 | 0.1766 → 0.1986 | 0.2702 | 70.48 | 3.11 | 57.73 | 0.044 / 0.063 |

The exact finite domain is supplied. Structured string results cover the implemented canonical decimal-key grammar; 100,000 arbitrary unsupported byte strings per string run returned UNKNOWN (zero certified coverage). No database I/O, WAL, commit locks, automatic domain discovery, MVCC history or retained RCU generations were measured. Accelerator footprints are smaller than this host's 320 MiB last-level cache; actual cache residency was not measured. These are CPU/memory mechanism results, not a native FK or storage-engine speedup.

Full per-seed values, requested and allocator-usable capacities, process RSS, merge counts and trace/provenance checks are in `analysis.json`.
