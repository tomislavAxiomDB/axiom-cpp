# Shared pipeline cache

Opt in with `DatabaseConfig::page_cache_share_pipeline = true` and a nonzero
`memtable_pipeline_budget_bytes`. The YCSB adapter exposes the same switch as
`axiom.page_cache_share_pipeline=true`. Existing configurations default to off.

`page_cache_bytes` keeps its existing fixed-cache meaning and becomes the
obligatory floor: for example, 65536 bytes provides 16 replaceable 4KiB pages
that write pressure cannot reclaim. Capacity is protected, not individual
contents. Legacy page/shard rounding still applies to other floor sizes.
The floor is separately funded; it is **not** subtracted from the pipeline.

The elastic part borrows only unreserved pipeline capacity. A live generation
already owns a promise covering its maximum footprint; its currently unused
allocation is not offered to the cache. Active, prepared, queued and flushing
generations keep those promises until the ownership protocol releases them.
After four seconds without writes or allocation growth, the sampler releases an
unused prepared successor and seals the remaining dirty active set through the
normal flush queue. Partial flush batches drain at this boundary. Once published
and reader-drained, that set releases its reservation; no empty successor is
allocated until another write arrives. An unused empty active set returns its
unconsumed L0 ordinal, preventing generation holes. Thus essentially the whole
pipeline can serve cache during sustained read-only operation (slab rounding
still applies). Fold workspace is a separate, non-borrowable partition.

An experimental alternative is `axiom.page_cache_idle_tail_policy=retain-bounded`
(`DatabaseConfig::page_cache_idle_tail_policy`, default `drain`). It retains one
nonempty, still-writable active tail only if its **full reservation** leaves at
least one viable successor's capacity. It still releases unused prepared sets
and unblocks partial immutable/co-flush batches. Full tails, empty tails and
explicit flush/close boundaries retain normal draining behavior. Returning writes
reuse the retained tail; the sampler rearms background successor preparation,
and ordinary rotation remains an independent slow-path fallback. No new per-Put
counter, lock or allocation is introduced.

This first candidate does not shrink a live generation's growth promise and
is not a KV/row cache. It can therefore lend less memory than the `drain` policy;
that is visible in the memory ledger, not hidden as free capacity. Keeping the
promise avoids allowing a returning writer to allocate against already-lent
bytes. Unused reservations can only become shareable through a separately
qualified shrink/readmission design. A retained dirty WAL-off tail has no new
abrupt-exit durability guarantee: graceful Shutdown/ForceFlush still publishes
it, while WAL-enabled operation retains the existing WAL recovery contract.

The invariant, under the admission lock, is:

```
live memtable reservations + elastic cache charges <= memtable pipeline budget
compaction workspace <= resident pipeline budget - memtable pipeline budget
```

Each elastic slab charges 1,060,864 bytes: 256 data pages plus 12KiB of fixed
index/CLOCK metadata. There are no per-page heap allocations. A separate fixed
control object (9,336 bytes on the qualified x86-64 build), controller/thread
overhead, and the existing floor bookkeeping are not part of those slab charges.
As with the existing pipeline budget, this is not a whole-process RSS limit:
routing, fences, WAL and other engine allocations retain their own accounting.
Virtual address reservations for the maximum elastic capacity do not eagerly
populate page data; pages are touched as entries are inserted. THP is disabled
on these mappings to preserve slab-granular discard. This implementation requires
Linux with 4KiB pages.

The sampler runs every 250ms. It compares increases in arena allocations,
record blocks and flush-snapshot reservations with retirement of those same
bytes. Obsolete update versions are included. These rates are diagnostic:
growth already covered by a generation reservation is not charged a second
time as forecast headroom. Four consecutive demand samples precede growth,
which is limited per tick; hits alone do not cause growth. Actual write
admission reclaims precisely the capacity needed before granting it. Pending
writers prevent growth but do not cause wholesale eviction, and quiet reads
alone do not discard useful contents. A write reclaim resets growth confirmation.
Idle detection observes the existing operation sequence, so overwrites inside
already-allocated arenas still count as writes. These are initial policy constants,
not claimed optimal tuning or a throughput guarantee.

Memtable admission does not wait for a timer. It computes the same grant as in
off mode, bars new cache loans, unlocks the controller, and reclaims any missing
bytes. A slab is hidden under one shard mutex; this waits only for copy-in/out,
never disk I/O. `MADV_DONTNEED` releases its pages before the loan is returned.
Other cache shards and compaction admission remain independent. If discard
fails, the whole charge remains and all keys in that slab are invalidated
before it becomes reachable again, so even partial discard cannot yield a
false cache hit. Admission can report the error and retry; it never fabricates
free memory.

The floor retains the existing CLOCK cache. Elastic slabs use four-way CLOCK
sets and linear hashing across slabs, so growing one bank splits only one old
bank's mapping. Both use the existing `(incarnation, SST id, page offset)`
identity. Cache locks are released before read I/O. Compaction reads bypass
the cache. No on-disk format, routing algorithm, WAL order, recovery protocol,
or cache-dependent visibility is introduced. Shutdown stops sampling and returns
all elastic charges before draining the existing database shutdown sequence.

`GetPageCacheStats()` reports the floor, live/peak elastic charge, fixed control
size, growth/shrink counts and pressure estimates. `GetMemtablePipelineStats()`
reports cache loans in the same snapshot as live memtable reservations, plus
forced-reclaim count/time. YCSB logs these and appends coherent loan samples to
the memory TSV. Results with borrowing enabled must **not** be described as
64KiB-cache-only runs, even though the protected floor remains 64KiB.

Verification and reproducible qualification artifacts are recorded under
`bench/checkpoints/20260923-shared-pipeline-cache/`. Correctness qualification is
separate from a representative 5B-scale performance comparison; no speedup is
claimed by this implementation alone.
