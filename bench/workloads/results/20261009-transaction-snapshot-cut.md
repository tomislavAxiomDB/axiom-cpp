# Capture protected-history snapshots without gating later publication

Fresh999,561,142seed keys; approved96transaction callers/16loaders;600seconds recorded warmup and1800seconds measured mixed workload. Preserved engine profiles, seed, dimensions, transaction mix and independent point/update batches. Retained completed96 Rocks control; no new representative Rocks run. Independent histories and one trial per implementation; no statistical significance claim.

| Metric | Candidate | Best preceding Axiom000018 | Original Axiom96 | Batched Rocks96 |
|---|---:|---:|---:|---:|
| Load inserts/s | 3248870.689613 | 3415604.606108 | 3450567.577138 | 1792847.349216 |
| Recorded warmup commits/s | 53973.300840 | 47364.958183 | 33363.958486 | 52907.610274 |
| Measured commits/s | 52663.949024 | 47144.641597 | 33020.730426 | 52234.724766 |
| All40-minute commits/s | 52991.669142 | 47199.885454 | 33106.729066 | 52403.190514 |
| Mixed CPU cores | 29.601961 | 24.619997 | 14.852221 | 17.229269 |
| CPU ms/commit | 0.558615 | 0.521611 | 0.448616 | 0.328783 |
| Peak RSS GiB | 5.040401 | 4.846840 | 3.910820 | 10.529701 |
| Read B/commit | 33895.525 | 39810.402 | 33750.411 | 36670.533 |
| Write B/commit | 8338.983 | 11458.467 | 9077.972 | 16554.999 |
| close seconds | 1.159906 | 1.093243 | 1.012511 | 0.158801 |
| reopen seconds | 64.419043 | 58.174200 | 50.311860 | 0.840487 |
| final-close seconds | 1.124565 | 0.736218 | 0.645614 | 0.165464 |

All-attempt measured latency, ms; histogram upper-bound quantiles. Fixed-mix class rates are not isolated capacities.

| Type | Candidate mean/p99/p99.9/max | Best preceding Axiom mean/p99/p99.9/max | Original Axiom96 mean/p99/p99.9/max | Rocks96 mean/p99/p99.9/max |
|---|---:|---:|---:|---:|
| all attempts | 1.813647 / 17.825791 / 33.030143 / 164.328195 | 2.023826 / 11.010047 / 22.020095 / 156.506178 | 2.888524 / 11.534335 / 17.301503 / 84.956912 | 1.827350 / 12.845055 / 25.165823 / 68.621092 |
| new-order | 1.600944 / 6.422527 / 14.417919 / 127.340697 | 1.977160 / 6.553599 / 10.485759 / 97.530250 | 2.938317 / 11.534335 / 17.301503 / 71.090922 | 1.696752 / 5.767167 / 8.650751 / 68.621092 |
| payment | 0.569006 / 4.587519 / 10.223615 / 116.574496 | 1.324519 / 5.636095 / 8.126463 / 94.928164 | 2.637540 / 11.534335 / 17.301503 / 84.956912 | 0.613991 / 2.293759 / 3.735551 / 58.065123 |
| order-status | 3.241545 / 10.485759 / 17.825791 / 115.365666 | 2.095375 / 8.650751 / 15.728639 / 97.356591 | 1.378176 / 4.456447 / 9.699327 / 31.395126 | 3.953217 / 12.845055 / 17.301503 / 52.843581 |
| delivery | 3.634032 / 11.010047 / 23.068671 / 111.966695 | 3.457560 / 10.485759 / 17.301503 / 123.536094 | 3.876095 / 12.582911 / 18.350079 / 70.816012 | 6.914049 / 21.495807 / 27.787263 / 44.416690 |
| stock-level | 14.336761 / 33.030143 / 46.137343 / 164.328195 | 8.563926 / 26.738687 / 42.991615 / 156.506178 | 5.553092 / 13.107199 / 19.398655 / 84.652720 | 9.129044 / 28.311551 / 36.700159 / 56.610885 |

| Mean latency change | Versus best preceding Axiom | Versus original Axiom96 | Versus Rocks96 |
|---|---:|---:|---:|
| new-order | -19.028% | -45.515% | -5.647% |
| payment | -57.041% | -78.427% | -7.327% |
| order-status | +54.700% | +135.205% | -18.002% |
| delivery | +5.104% | -6.245% | -47.440% |
| stock-level | +67.409% | +158.176% | +57.046% |

Implementation: pin an already history-protected active owner, capture a zero-length read cut with a retention slot, validate owner identity, and drain earlier images without publication ownership. Later writers can publish. Snapshot grouping checks the captured clock under membership ownership; a newer reservation forces subsequent callers into a fresh group. Initial history protection, owner-change fallback and TTL keep the guarded path. Existing atomicity, exact-key ownership, latest-read epoch and bounded narrowing remain. No configuration, tunable capacity or workload change.

Qualification: deliberately hold an earlier prepared image and prove a later independent image fully publishes before release. A second snapshot started after that commit captures a later cut; the first excludes the later image while including the earlier one after drain. Ordinals, deletes, retained reads after flush and pipeline bounds remain checked. The frozen prior library fails exactly the independent-publication assertion. A sequence-aware private-preparation fixture passes both prior and candidate engines in normal/coalesced/fused modes; initial expectation failures are preserved. Clean66 core checks, disabled-uring fallback and four finite async-pwrite EIO, consistent full ASan/UBSan with leak detection, both bounded adapter models/history/reopen and unchanged production preflights precede this proof.

Performance acceptance, sampled slow windows, resource bounds, routing and the unfinished parent objective are recorded separately. A completed run does not establish acceptance.

Native packet: `/mnt/nvme1/axiom-relational-snapshot-cut.20261009.162114`.

Performance decision: MEASURED_IMPROVEMENT_PARENT_ACTIVE; parent remains active pending acceptance review.
Representative total throughput improved against strongest preceding Axiom; exceeds retained Rocks. Remaining all-five mean/tail gaps are reported explicitly. Review semantics, bounds, warmup, resources and maintenance before parent acceptance.
Measured throughput changed +11.707%
versus strongest preceding Axiom and +0.822%
versus retained Rocks. CPU/commit changed
+7.094% locally.
No isolated component contribution or causal significance is assigned to one
independent trial; the ordinary loader path also differed in throughput.

Minimum sampled interval: 1954.513297 commits/s at
712.701108–713.701357 mixed seconds;
zero-commit intervals: 0.
Final routing: 2,467,010,320 bytes over
1,959,839,221 physical entries,
10.070256 bits/entry excluding fences.
Gets/probes/false probes: 140,373,580/150,642,283/8,269,344.
These totals do not establish independent negative-query FPR. Duplicate entries,
stale probes, migration flips, reclamation errors and obsolete file bytes at
the mixed boundary are all zero. Updated/reopened exact counters and 10,000
sampled relations passed. Frozen 1434 files,
403 qualified sources and 14
DSOs matched. All native/service/sampler/supervisor processes drained, with raw
permissions restored to root:disk0660.

Remaining Rocks mean gaps: stock-level.
Aggregate tail gaps: p99_upper_us, p999_upper_us.
Per-type tail gaps: {"delivery": [], "new-order": ["p99_upper_us", "p999_upper_us"], "order-status": ["p999_upper_us"], "payment": ["p99_upper_us", "p999_upper_us"], "stock-level": ["p99_upper_us", "p999_upper_us"]}.

Review full all-five comparison and resource/maintenance evidence. If parent criteria remain unmet, use the retained common CPU/wait attribution to choose the next supported correction; obtain only a specifically missing observation if changed-path evidence is necessary, then implement and qualify a fresh Axiom-only proof. No new Rocks control or configuration change.
