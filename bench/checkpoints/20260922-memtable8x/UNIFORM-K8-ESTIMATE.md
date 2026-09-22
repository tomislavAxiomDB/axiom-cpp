# Uniform K=8: conditional estimate, not an implementation or benchmark

User asked for the extra speedup and routing-memory cost while the matched-memory
Splinter candidate was loading. No Axiom engine change is authorized by this
estimate. Splinter monitoring continues independently.

The read-only model now also replays the observed flush cohorts through a pure
K=8 tree. It retains conservation/cap checks and adds arithmetic regression cases.
All prior limitations remain: unique-key load only; no concurrency, publication,
page overhead, duplicate retention, scans or forced final full-tree consolidation.

For the completed 8x-memtable 5B load:

| Policy | Graded K=2 ultimate | Uniform K=8 | Record-write reduction |
| --- | ---: | ---: | ---: |
| Pressure-triggered, materialized merges | 3.87767x | 3.54687x | 8.53% |
| Eager, ideal immediate-carry fusion | 3.66097x | 3.35531x | 8.35% |

The naive eager/no-fusion case is 4.25137x versus 3.54687x, a 16.57% reduction,
but that is not the preferred comparison against a well-scheduled K=2 design.
The original small-memtable replay gives 4.78474x versus 4.50147x under pressure
and 4.41356x versus 4.19138x with ideal fusion (about 5-6% less volume).

Applying the 8x replay's relative reduction to the previously forecast 4.1-4.5x
K=2 device WA yields roughly 3.8-4.2x for uniform K=8. This compounds two estimates,
not two measurements. The measured singleton-bottom 8x device WA was 5.00x.
Thus a useful working volume target is approximately 16-24% fewer load-write
bytes than the current 8x configuration, before measuring real page/metadata
costs and read traffic.

If fraction f of elapsed load time scales with this removed work and volume
falls by fraction r, the simple conditional throughput multiplier is
1 / (1 - f*r). Taking f roughly 0.5-0.8 gives approximately 10-25% more throughput
after rounding the uncertain inputs: about 4.6-5.2M/s versus measured 4.18315M/s.
Against K=2 alone, r about 0.084 and f between 0.5 and 1 gives about 4-9% additional
throughput. These are forecasts, not measured gains or an algorithmic ceiling;
critical-path stalls need not scale linearly with byte volume. They do not
establish the same speedup for workload A or scans.

For the 608 MiB pipeline, the quoted 3.9-4.4M/s conversational range was a
rough COMBINED singleton-elimination + uniform-K8 forecast applied to the
measured 3.50345M/s control. It must not be stacked again onto a bottom-only
speedup. The smaller-memtable replay's incremental 5-6% write-volume reduction
suggests about 3-6% additional throughput if sufficient runtime scales with it:
T_combined = T_bottom_only * approximately (1.03 to 1.06). For illustration,
4.2M/s bottom-only would become about 4.33-4.45M/s; 4.2M/s was an example,
NOT a measured result. Earlier byte-volume estimates are not interchangeable
with throughput estimates, and no exact bottom-only throughput is established.

## Selector memory, with fingerprint quality held constant

K=8 needs three selector bits TOTAL. Relative increases are +3 at K=1, +2 at
K=2, +1 at K=4 and zero at K=8. A full +3 bits across 5B physical entries is
1,875,000,000 bytes = 1.74623 GiB, before chunk/allocator rounding.

The completed 8x run's final route population was 5,164,145,595 physical entries.
Its K=4, K=2 and K=1 populations were respectively 912,829,696; 1,360,826,240;
and 2,810,318,928. Holding topology and fingerprint widths fixed, changing all
selectors to three bits therefore adds 12,065,438,960 bits: 2.336386 bits per
physical entry, or 1.404602 GiB. This is direct selector payload, NOT a forecast
of final RSS. A uniform tree has different populations/level counts, and less
frequent merges may retain more physical versions.

Point lookups still obtain the candidate run from TRLMap rather than blindly
reading eight files. Scans can face more run streams, and duplicate reclamation
and large carry scheduling remain design concerns. Do not pay for selectors by
reducing fingerprint quality or silently changing the memory-matched comparison.
