# Proposed graded two-run bottom: estimate, not implementation

User clarified the intended cascade: merge the full K=2 ultimate tier into one
run in a new ultimate tier; regrade the now-empty former bottom to K=4; after
the former K=4 tier merges into it, regrade that emptied tier to K=8. No separate
whole-tree rebuild. Keep old legal routing widths until the corresponding
tier actually empties. A new-mode layout must reserve widening room for every
tier, including its initial bottom; the current singleton has special identity,
generation mapping and recovery assumptions. No engine change is authorized or
implemented by this discussion/model.

## Measured inputs

Completed original WAL-off control:
`/home/ubuntu/axiom-wal-off-A-5b.20260921.iqbcm8b3`.
Load 5B *142 logical bytes; device writes3901.084983826GiB, approximately5.90x
logical input. Six singleton-resident rewrites cover2325721552 records,
330.252460384GB logical payload, or0.4651443104 record-writes per inserted key.
Seven bottom output plans (including initial creation) total709.943930880GB
of planned input. Their producer-start through retirement durations sum304.73s
of the1427.16s load. Durations overlap other work and are NOT additive stall time.
No bottom fold was observed during the subsequent1B workload A or cleanup.

The completed/PASS8x candidate's load took1195.27s. Its measured device
writes3306.149326324GiB are approximately5.00x logical input. Four bottom plans
total775.418974208GB, with347.05s summed producer-to-retirement time. Three
resident rewrites total2490379776 records. Larger memtables reduced upper-tier
work but did not eliminate these bottom jobs or their dependency stalls.

Device counters are sampled at250ms with second-resolution phase anchors;
load coverage99.96%. Planned merge input bytes are not exact device writes.

## Model and forecast

`model_two_run_bottom.py` replays actual logged flush sizes, accounting for the
small unflushed residue using median-sized leaves. All5B keys are distinct.
It charges every leaf flush and every materialized merge output, maintains
per-tier K caps, regrades only empty tiers and checks record conservation after
every insertion. It compares pressure-driven merging, eager merging, and eager
merging with ideal elimination of immediately remerged intermediate outputs.
The latter models an opportunity for existing exact-cohort carry machinery,
not proof that the actual scheduler will achieve it.

Predicted full-record write multiplicity, excluding page/metadata overhead:

| Memtable setting | Pressure-driven | Eager, no fusion | Eager, ideal fusion |
| --- | ---: | ---: | ---: |
| Original | 4.785 | 5.111 | 4.414 |
| 8x | 3.878 | 4.251 | 3.661 |

Do not compare these raw logical factors directly with device factors without
overhead. A useful working target for a well-scheduled/fused8x implementation is
approximately4.1-4.5x device write amplification, or10-20% less total load-write
traffic than the measured8x configuration. Combined with its already measured
memory-budget improvement, this would be24-31% less than the original5.90x.
These are deliberately approximate forecasts, not validated savings or limits.
Naive eager merging is materially worse in the model; trigger policy matters.

The model excludes concurrency, publication waits, route updates, metadata I/O,
page fill, scan demands, duplicate versions, and close-time compaction. It is
not calibrated against a simulation of the complete existing engine and does
not predict exact wall time. Byte savings and removal of critical-path convoys
must be measured separately; the347s cannot simply be subtracted from runtime.
The final candidate workload A also passed at1855680ops/s with8.82167s cleanup;
its whole-process HWM was11.83626GiB. The new bottom mode has NOT been built or
benchmarked, and there is no authorization to implement it in this discussion.

One additional routing bit over5B physical entries is625000000bytes,596.05MiB,
before allocator/chunk rounding. Additional retained physical versions, fences,
and regraded-level occupancy can change RSS beyond that simple bit calculation.
Keep fingerprint quality constant rather than paying for the run bit by weakening
FPR. Point routing need not probe both runs unconditionally; scans, stale versions,
reclamation and size-based depth growth need explicit policies and correctness tests.
