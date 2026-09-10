# Exact-K weighted reader buffers

This candidate is based on the verified V18 production implementation: in-place
memtable snapshot sorting, exact byte-key ordering, and cached compaction/flush
cursor prefixes are all retained, together with their tests. Exact-K remains
separately enabled by `AXIOM_EXACT_COHORT_CARRY=1`; ordinary merges and old
full+full fusion do not select weighted buffers. No TRL representation, BPE,
fingerprint contract, route admission, or transient limit changes.

## Measured motivation (not a throughput claim)

V19's exact-K fan-in is often seven large runs plus eight small L0 runs. The
previous uniform policy gave every cursor 557,056 bytes, conserving the ordinary
eight-reader allowance after the existing tournament control reservation.
At L0 generation 56 the actual cohort byte totals were 7,135,072,256 lower bytes
and 956,948,480 upper bytes: 88.17% of the input traffic shared 46.67% of the buffers.
Using equal sizes *within* each measured cohort, the continuous weighted model
predicts approximately 20.3% fewer refills; this is not a measured request-count
or database-throughput gain. The approximately 8:1 per-input shape predicts 19.5%.

A closely matched 54M-key job had V19 summed partition-loop elapsed 23.42s versus
V14's 21.84s, including refill elapsed 4.97s versus 3.77s. The extra 1.20s in refills
accounts for much of the 1.58s loop difference. These are summed elapsed times,
not CPU measurements. The V19 full-run timing is invalid after ENOSPC at roughly
1.916B keys; do not use its eventual throughput as a valid baseline. V18 is the
implementation and comparison baseline for the next candidate.

## Policy and memory authority

For per-input estimated physical pages N_i, minimize the continuous model
`sum(max(1,N_i)/buffer_pages_i)` with a one-page minimum, the existing ordinary
reader maximum, and exactly the old uniform payload sum. The solution is
`clamp(lambda*sqrt(max(1,N_i)))`. A bounded 96-iteration search followed by at most
64 page-rounding corrections produces a page-aligned near-optimum. An exact
integer sum check and modeled-nonregression guard return the old uniform plan
if arguments or numerical rounding cannot support the candidate.

For the common 15-input case the conserved total is precisely 8,355,840 bytes,
not the slightly larger nominal 8MiB allowance. Current+spare prefetch therefore
still reserves 16,711,680 bytes per active range. The existing tournament control
page remains outside that payload. Admission, active-worker workspace
reservation, and the final pre-Open actual-size sum use one checked resident-byte
calculation. Open receives those same per-cursor sizes; no partial mutation or
allocation occurs before the equality check.

Weights use immutable metadata chunk intersections with the already chosen
range's lower seek page and upper fence page. Physical gaps between sparse SST
slots are not counted. This adds no prefix-sum array or per-page/per-record
allocation: the existing per-input descriptor gains one scalar. Whole-run
weights reuse the existing input-page counting pass. Per-range intersections
start with a binary search and inspect only overlapping chunks; one upper-fence
lookup is added per input/range. Weights never select, omit, or truncate records.
The existing lower-inclusive/upper-exclusive comparisons, spill format, reader
borrow lifetimes, source claims, publication, and retirement order are unchanged.

The production planner fills its result in place, without relying on return-value
elision. Its fixed arrays are bounded by 64 cursors and die before the parsing
tournament is created. A compile-time bound covers the 536-byte plan, 512-byte
local weights, 1,024-byte square-root workspace, 1,024 bytes for both coordinator
and worker descriptor-weight fields, and a 512-byte scalar/padding allowance:
3,608 bytes, below the existing 4,096-byte fused-reader control reservation.
The separate 512-byte telemetry buffer is used only after the square-root
workspace dies. No route memory is borrowed.
The per-range `weighted-reader-plan` line reports the actual chosen min/max sizes,
payload, prefetch state, and resident sum. Its weighted-range counter is updated
once per range, not per key.

## Validation and evaluation

The standalone planner test covers exact accounting, skew, page/max clamps,
zero/equal weights, unsupported/overflow inputs, permutation, and no allocation.
The real exact-K fixture requires the weighted-range counter to advance, then
checks overwritten values, concurrent Get/Scan, route conservation, both source
retirements and reopen. Existing exact-K durable-seal crash/recovery tests run
with this policy as well. Full+full explicitly verifies that it does not select
the new policy. V18 byte-key and mixed disk/memory merge tests remain registered.

No validation or benchmark has been run for this source-only draft. Wait for
the coordinator's active-run/post-calibration clearance, then build the isolated
tree and run the focused/regression gates. A future 2B launch requires at least
600GiB free capacity, incorporating the observed 442GiB peak plus headroom; a
fresh control is not required. Compare against existing V18 and report cleanup,
memory, routing quality and physical work alongside load throughput.
