# TRLMap and the LSM Pareto Frontier

Status: research and paper-framing note, 2026-08-19. Performance statements in
this document are hypotheses or interpretations until supported by the matched
experiments described below.

## Central thesis

TRLMap is not merely a memory-efficient replacement for a Bloom filter. Its
systems significance is that compact global routing can decouple lookup
amplification from physical run multiplicity. That decoupling permits Axiom to
use more write-efficient size-tiered or hybrid organization at levels where a
conventional LSM is pushed toward leveling to bound read amplification.

A candidate paper claim is:

> Axiom expands the read--write--memory amplification frontier by replacing
> per-run probabilistic membership filters with a compact global routing map.
> Global routing weakens the dependence of lookup cost on physical run
> multiplicity, allowing write-efficient tiered organization without the
> conventional read- and routing-memory penalties.

The claim is intentionally about a frontier over a declared operating
envelope. It is not a claim of unconditional dominance over every workload,
hardware platform, consistency model, or database API.

## Why conventional filtering encourages leveling

Suppose a lookup can overlap `R` physical runs and each run has an independent
filter with false-positive probability `p`.

The probability that an absent lookup produces at least one false candidate is

```
1 - (1 - p)^R ~= R p
```

for small `p`. Holding the aggregate false-candidate probability below
`epsilon` therefore requires approximately `p <= epsilon / R`. For a Bloom
filter, the required bits per key consequently grow approximately with

```
log2(R / epsilon).
```

The query also performs `R` filter probes even when none produces a false data
read. More overlapping runs therefore cost filter CPU, filter memory when the
aggregate false-positive target is held fixed, and false data I/O when it is
not. Leveling reduces the number of overlapping candidates but obtains that
read behavior by repeatedly rewriting overlapping data.

Size tiering normally chooses the opposite point: fewer rewrites and greater
run multiplicity, with corresponding read, filter-probe, and space costs.

## What TRLMap changes

TRLMap answers a global location question rather than asking an independent
membership question of every run. If its memory and candidate-generation costs
grow materially more slowly than the number of physical runs, then the number
of runs no longer directly determines lookup work.

The resulting causal chain is:

```
better routing memory / FPR / lookup frontier
    -> affordable global location information
    -> weaker coupling between reads and run count
    -> viable tiering deeper in the hierarchy
    -> fewer data rewrites
    -> lower write amplification
    -> improved end-to-end read / write / memory frontier
```

TRLMap substitutes costs of its own. The complete accounting must include
route insertion, route transfer and exact retirement, temporary duplicates
during migration, routing-table construction CPU, false candidates, and peak
transient memory. Range scans can also remain sensitive to physical run
multiplicity even when point lookups are routed efficiently. These costs do not
invalidate the mechanism; they define what must be measured to establish the
net frontier movement.

## Initial cross-layer evidence

A local 100M-insert experiment illustrates the mechanism without yet
establishing the complete frontier. Increasing only L0 run fanout from 8 to 16
avoided a final full-dataset compaction at this scale. Two K=16 repetitions
averaged 810,245 fully-settled ops/s, 20.2% above the clean K=8 reference, while
total compaction reads and writes each fell by about 38%. Final routing memory
increased by 5.76%, but the measured absent-key query FPR remained exactly
0.045317 under the same governor target. A one-million present-key reopen test
used 1.012087 bucket probes per query with no missing reads or fallback passes.

This is the kind of cross-layer point the paper should turn into a frontier:
TRLMap pays a modest routing-memory increment for greater run multiplicity,
which reduces physical rewrites without increasing the governed absent-key
FPR. The current evidence is one device and one dataset boundary, so it should
be presented as motivation until the full matched sweep below is complete.

## Two levels of contribution

1. **Data-structure contribution.** A compact approximate map from keys to
   physical locations with a favorable memory, false-positive, construction,
   and query-cost frontier.
2. **Systems contribution.** The routing map makes a previously unattractive
   LSM organization practical: low-write-amplification tiering with bounded
   point-read amplification and substantially lower routing memory.

The second contribution is what distinguishes TRLMap from an isolated filter
improvement. It changes which global storage-engine designs are viable.

Dynamic memtable assignment, pacing, I/O scheduling, and similar mechanisms
are supporting engineering. They should prevent unrelated bottlenecks from
obscuring the contribution, but workload adaptation should not replace TRLMap
as the paper's scientific center.

## What can and cannot be quantified

The complete database Pareto frontier cannot be measured globally. It depends
on an effectively unbounded set of workloads, hardware, resource budgets,
semantics, implementations, and future optimizations. A defensible paper can
quantify frontier movement over a declared envelope with matched durability,
API, hardware, dataset, memory, and settling conditions.

One useful definition is

```
WA*(M, Q) = minimum achievable write amplification
            subject to routing memory <= M
            and lookup cost <= Q.
```

The conditioned improvement is then

```
WA*_conventional(M, Q) / WA*_TRLMap(M, Q).
```

Equivalent slices can ask for:

- minimum routing memory at matched lookup cost and write amplification;
- minimum false data I/O at matched memory and physical write amplification;
- maximum settled throughput at matched peak RSS and durability;
- maximum viable physical run multiplicity under a lookup-latency constraint.

There is no single context-free scalar for frontier movement. Hypervolume can
summarize a normalized, bounded region, but its value depends on the axes,
normalization, and reference point. Constraint-conditioned curves and ratios
are more interpretable.

## Required experimental construction

Do not compare one favored Axiom configuration against one default baseline.
Generate nondominated configuration sets under matched resources.

At minimum, compare this matrix:

| Routing | Physical organization | Purpose |
| --- | --- | --- |
| Per-run Bloom | Leveled | Conventional bounded-read point |
| Per-run Bloom | Size-tiered or hybrid | Exposes the conventional probe/read penalty |
| TRLMap | Leveled | Isolates the routing-data-structure effect |
| TRLMap | Size-tiered or hybrid | Tests the full cross-layer frontier claim |

Sweep compaction geometry, run multiplicity, and routing-memory/FPR budgets.
For each valid point, measure:

- host and device physical bytes written;
- logical data bytes and write amplification;
- bytes rewritten by level or tier;
- positive, negative, and range-query throughput and latency;
- candidate runs, filter/routing probes, and actual data reads per lookup;
- query false-positive rate and mean false candidates;
- routing bytes and bits per physical route and distinct key;
- peak routing migration memory and total process RSS;
- foreground throughput, cleanup time, and settled throughput;
- space amplification after the same quiescence condition;
- recovery correctness and time under the same durability contract.

Retain every nondominated point rather than selecting only the best point for
one metric. Useful reported quantities include dominance coverage, conditioned
improvement ratios, maximum viable run multiplicity, and normalized
hypervolume with an explicitly declared reference point. Repeats and
confidence intervals are required around configurations close enough for
run-to-run variance to change dominance.

## Appropriate paper language

Strong but supportable wording:

> We analytically characterize how global routing changes the scaling of
> lookup cost with run multiplicity, and empirically quantify the resulting
> Pareto-frontier expansion over the evaluated workload, hardware, semantics,
> and resource envelope.

Avoid claiming to have measured the frontier's "complete extent." The desired
result is stronger and more precise: over a broad declared region, the old
frontier is dominated, and the cross-layer mechanism explains why.

## Related research context

The recent database literature has increasingly emphasized workload-aware
selection within unified design spaces. *Design Continuums and the Path Toward
Self-Designing Key-Value Stores* explicitly develops that agenda while also
arguing that a continuum can reveal previously infeasible designs:

- <https://www.cidrdb.org/cidr2019/papers/p143-idreos-cidr19.pdf>

The RUM conjecture is a useful warning about competing read, update, and memory
costs, not a reason to treat existing implementation frontiers as fundamental:

- <https://research.ibm.com/publications/designing-access-methods-the-rum-conjecture>

Examples of work that introduces a new structure or architecture rather than
only choosing an existing operating point include:

- SplinterDB and the STB-epsilon tree:
  <https://www.usenix.org/conference/atc20/presentation/conway>
- TreeLine's update-in-place design for modern NVMe:
  <https://www.vldb.org/pvldb/vol16/p99-yu.pdf>
- WiscKey's key--value separation:
  <https://www.usenix.org/conference/fast16/technical-sessions/presentation/lu>
- FASTER's hybrid-log architecture:
  <https://www.microsoft.com/en-us/research/?p=501413>
- REMIX's global sorted view across LSM files:
  <https://www.usenix.org/conference/fast21/presentation/zhong>
- SuRF's succinct range-filtering structure:
  <https://www.pdl.cmu.edu/PDL-FTP/Storage/surf_sigmod18_abs.shtml>
- Ribbon filters' practical movement toward the information-theoretic
  approximate-membership bound:
  <https://engineering.fb.com/2021/07/09/data-infrastructure/ribbon-filter/>

These examples reinforce the intended framing: TRLMap should be evaluated as
an enabling structure that changes an achievable systems trade-off, not merely
as another workload-conditioned configuration mechanism.
