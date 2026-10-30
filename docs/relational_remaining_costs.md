# Remaining relational costs after the compact format

Follow-up implemented and benchmarked: [transaction read reuse and fused insertion](relational_read_reuse.md). Its full run reached 54,919.97 commits/s (+7.02%) with 9.24% less CPU per commit; the report retains memory, storage and tail-latency caveats. The analysis below describes the pre-reuse compact baseline.

Investigation: 2026-10-29. The compact format is implemented and qualified; see
[its results](relational_compact_format.md). This follow-up measures the remaining
gap and evaluates using negative membership information for strict insertion.

## The gap is now predominantly additional execution work

| Representative metric | Hand-managed | Compact relational |
|---|---:|---:|
| Commits/s | 62,494.75 | 51,318.01 |
| Process CPU per commit | 343.23 us | 471.09 us |
| Device read bytes per commit | 30,595.85 | 31,106.81 |
| Device write bytes per commit | 16,176.18 | 16,358.71 |
| Load duration | 279.60 s | 646.29 s |

Throughput remains 17.88% lower and CPU per commit 37.25% higher. Device read
bytes are only 1.67% higher and write bytes 1.13% higher. The representation
change substantially narrowed byte amplification; it did not remove repeated
reads, typed object construction, or the loader's transaction algorithm.

At the configured operation mix, NewOrder contributes 69.96% of the difference
between the observed per-operation mean latencies; Payment contributes 18.73%.
StockLevel contributes 5.69%, Delivery 2.92%, and OrderStatus 2.69%. These are
prioritization weights, not a causal allocation of CPU cycles. CPU measurements
include background maintenance and failed attempts.

## The same native core still executes substantially more work

A counter-enabled fixture compared both adapters against the native library
used by the completed compact benchmark. Relinking the saved representative
objects/libraries reproduced the measured binary byte-for-byte. Both adapters
used the unchanged archived correctness settings: 846 initial entries, five
lines/order, 1,000 deterministic operations and rollbacks every thirteenth
operation. All outcomes and initial/final contents of all nine tables matched.
This fixture provides counts, not representative timing.

| Operation | Native point-read keys, hand/compact | Foreground allocations, hand/compact |
|---|---:|---:|
| NewOrder, five lines | 12 / 25 | 219.0 / 387.6 |
| Payment | 3 / 7 | 76.1 / 110.0 |
| OrderStatus | 7 / 7 | 106.3 / 132.1 |
| Delivery | 8 / 16 | 190.7 / 323.5 |
| StockLevel | 41 / 41 | 409.3 / 810.8 |

Across the exact trace, compact executes 275,288 foreground allocations versus
161,177, or 1.708x. Requested allocation bytes are 1.854x. The original relational
fixture had ratios of 2.189x and 2.242x respectively. Compact helped, but left
17,037 point-read keys versus 8,929, exactly the previous counts. Native Put,
Delete and iterator counts match between adapters. Allocation accounting covers
operator new/new[] on the operation caller, including native foreground work;
it excludes direct malloc calls, background allocations, retained memory and RSS.

### Repeated update reads

`Transaction::Write` still unconditionally performs native GetForUpdate and
decodes the previous row. It does so after the business operation has already
fetched and modified that row. The native transaction retains pending writes
and read dependencies, but not prior returned values. A second call therefore
re-enters the engine even though its dependency-set insertion is redundant.

For the representative ten-line workload, NewOrder reads 45 keys versus 22:
11 repeated update reads and 12 insertion checks. Payment reads seven versus
three. Nonempty Delivery reads 26 versus 13: 12 repeated update reads and one
selected queue-row existence check. Weighted requests remain 32.82 versus 20.23.
Of the 12.59 extra requests, 6.72 are repeated update reads, 5.83 are strict
insertion checks, and 0.04 is the queue-row check. These are logical read requests,
not additional SSD operations.

Native commit deduplicates written keys against tracked read dependencies before
validation. The extra calls do not double the validation set or logical writes.
Commit also releases key ownership before waiting for WAL durability. Neither
fact makes the repeated pre-commit lookup/decoding work free.

### Full row construction and temporary containers

Cursor decoding still constructs a complete typed row, then selects projected
columns. StockLevel asks for one item identifier from each scanned order line,
but decoding constructs unused values and the padding string. MultiGet builds
encoded-key, slice, value-vector, table-owner and family-pointer containers.
Update also constructs/validates primary keys and, where applicable, old/new
index images. Immutable schemas can support more selective decoding and reused
bounded workspaces. Corruption checks must remain intact.

A suspected easy win in touched-table `std::map::emplace` is not supported:
the installed libstdc++ two-argument emplace path checks for an existing key
before allocating a node. Avoid treating every map call as an allocation.

### Loading performs stronger operations

The original loader issues direct DB::Put. Relational loading constructs typed
rows, performs strict Insert inside byte-bounded transactions, maintains indexes,
and builds private write/validation sets. There are 941,901,142 primary-row
absence checks at full scale. The fixture confirms 766 checks and 846 native
transactional Puts versus 846 direct Puts and zero checks in the old loader.
The 2.31x load time is a distinct algorithmic difference, not just the mixed
transaction penalty applied to more records.

## AMQ / TRLMap evaluation for duplicate rejection

A negative AMQ result can prove absence; a positive result requires exact
confirmation. That is appropriate for strict insertion. It does not eliminate
the repeated reads of known-present rows during Update.

TRLMap already supplies this negative filtering for persisted keys. Native Get
checks the transaction's private writes, then active/queued/flushing memtables,
then the shared routing map. An empty routed candidate list is a definitive
disk miss; it does not walk all runs. Owners and publication ordering protect
the memory-to-disk handoff.

The compact run made 941.9 million load absence checks. Load plus initial
validation issued 6,837,815 single-Get device requests: under 0.73 device reads
per 100 absence checks. Thus the overwhelming majority already avoid SSD reads.
This ratio includes validation and cache effects and is not a filter FPR.

The useful next design is a fused strict insertion/check path, with batching
where keys are independent. Reuse current memtable/TRLMap negative proofs while
encoding the key and building transaction state once. Confirm routed hits
exactly; distinguish live rows, tombstones and snapshot visibility. Pending
private inserts/deletes and duplicates within a batch must be respected.
Retain native write ownership and commit-time conflict validation so concurrent
inserts cannot both commit. An ordinary commit conflict check alone does not
detect a duplicate that existed before the snapshot.

Adding a separate Bloom/quotient structure might help only if its total CPU and
memory cost beats this existing path, including maintenance and recovery. No
additional filter memory is assumed or configured here. A prefilter followed
by the unchanged full lookup repeats routing work on hits.

## Recommended implementation order

1. Reuse transaction-owned evidence from GetForUpdate/MultiGetForUpdate for
   Update. Preserve exact transaction/snapshot/table-generation identity and
   index/FK before-images. For unindexed rows, a presence proof can be sufficient;
   retaining every full padded row is unnecessary. Own-write changes, failed
   operations, savepoints, rollback and delete/reinsert must update or invalidate
   the evidence. Bound state by the transaction's working set.
2. Fuse and batch strict primary-row insertion checks using existing routing
   metadata. Preserve immediate constraint/error behavior and the existing byte
   envelope; do not replace strict insertion with unchecked Put.
3. Decode projections without materializing unused columns, then remove
   remaining repeated temporary-container construction.

The first step targets 6.72 repeated reads per weighted business operation and
their associated decoding. These counts are not a predicted throughput gain.
The remaining implementations need their own correctness/recovery gates and
unchanged representative qualification. No new production optimization is
claimed by this investigation.

Evidence: `/mnt/ebs-archive/axiom-relational-remaining-cost.20261029/analysis.json`.
Fixture: `fixture-r1/counts.json`, `status.json`, build logs and launch/exit
identities under the same directory. All 23 recorded input hashes were verified.
Reproduce with `bench/relational/run_api_cost_diagnostic.py --implementation
compact`, fresh output/scratch paths and the established allocator environment.
The runner holds the benchmark lock and rejects configuration drift. The service
`axiom-api-cost-compact-20261029-r1.service` exited successfully at 04:07:24 UTC;
no benchmark remains active. Native/relational production source and settings
were not changed during this follow-up.
