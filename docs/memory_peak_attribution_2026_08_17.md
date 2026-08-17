# 100M YCSB memory peak attribution (2026-08-17)

Population and phase: fresh 100M-key YCSB load, 24-byte keys and one encoded
72-byte field, 16 clients, 8 x 48 MiB memtable shards, one immutable set,
8 flush threads, 4 compaction threads, 2 merge partitions, WAL enabled.  Both
arms were adjacent, used the same diagnostic binary, and sampled the internal
ledger every 100 ms.

## Configuration regression

The 100M matrix omitted the project's previously validated
`MALLOC_ARENA_MAX=2`.  Adjacent results:

| arm | load throughput | sampled peak RSS |
|---|---:|---:|
| default glibc arenas | 599,853/s | 1,984,004 KiB (1.892 GiB) |
| `MALLOC_ARENA_MAX=2` | 604,188/s | 1,591,132 KiB (1.517 GiB) |

The arena bound saved 392,872 KiB (383.7 MiB, 19.8%) and did not trade away
throughput.  Peak `smaps` changed from 41 anonymous mappings in the 32--64 MiB
class holding 1,348,292 KiB to 11 holding 677,000 KiB; `[heap]` grew, but total
anonymous RSS fell.  Future benchmark entry points set the bound explicitly and
the YCSB Axiom adapter prints `malloc_arena_max` in `AXIOM_CONFIG`.

## Live ledger at the corrected peak

| owner | bytes | MiB |
|---|---:|---:|
| active set | 34,786,560 | 33.18 |
| immutable set | 580,406,528 | 553.52 |
| recycled arena slabs | 401,604,608 | 383.00 |
| **memtable machinery subtotal** | **1,016,797,696** | **969.69** |
| routing at that instant (fences excluded) | 84,983,776 | 81.05 |
| fences | 8,883,615 | 8.47 |

The nominal "384 MiB set" counts only the byte budget.  A full immutable set
also held 144,179,200 bytes (137.5 MiB) of 40-byte `MemtableSlot` records and
33,554,432 bytes (32 MiB) of fixed slot arrays, making it 553.5 MiB.  The slab
recycler concurrently retained another 383 MiB payload generation while the new
active set had already reserved its 32 MiB slot arrays.  That is why memtables
alone reached 969.7 MiB despite a nominal 384 MiB configuration.

At the corrected peak glibc also reported 270,215,088 bytes (257.7 MiB) in free
bins.  Its other live allocations above the explicitly counted memtables and
fences were about 107 MiB in aggregate; that aggregate includes routing tables,
the pointer-sized flush snapshot, the fixed 8 MiB WAL ring, compaction/async-I/O
buffers, metadata, and harness allocations.  Rinne reported zero ghost debt;
its final committed routing pool was 123.4 MiB.

## Recycler correction

After shutdown there were no active or immutable sets, but the two independent
recyclers simultaneously retained:

- `MemtablePool`: about 456 MiB (including about 310 MiB arena payload, 112.5 MiB
  record blocks, and 32 MiB slot arrays);
- `SlabPool`: 384 MiB.

This was about 840 MiB of quiescent memtable retention.  Dead memtables now shed
their arena and record blocks before entering `MemtablePool`.  The adjacent
100M control ended with exactly 33,574,144 bytes retained by eight pooled fixed
lookup structures: `pooled_arena=0`, `pooled_records=0`, and 32 MiB of slot
arrays.  It loaded at 620,165/s, versus 604,188/s before the cleanup; this is not
a throughput regression.

Discarding every cached 1 MiB slab with `MADV_DONTNEED` was measured and
rejected: 567,819/s versus the 620,165/s adjacent control (-8.44%), with no
external peak-RSS improvement.  That mechanism is not in the shipped path.

## Hard 512 MiB pipeline budget

The count bound (`max_immutable_memtable_sets=1`) was not a byte bound: it still
allowed a full active and full immutable generation, and the application-owned
slab cache sat outside both.  The new `memtable_pipeline_budget_bytes` is an
aggregate physical-generation budget.  It is split across the active generation
and the maximum immutable generations, and each shard admits a row only if its
post-insert arena allocation, record-block allocation, fixed lookup structures,
and reserved flush-snapshot pointer remain within its share.  A failed admission
seals the generation and retries the same already-WALed sequence after rotation.
An entry too large for an empty share returns `value_too_large` rather than
looping.  Both application recyclers are disabled under the hard budget, so
neither can retain memory outside it.

The production comparison uses a 512 MiB aggregate budget, the same WAL/direct
I/O/TRL parameters, and `MALLOC_ARENA_MAX=2`:

| arm | load throughput | external peak RSS |
|---|---:|---:|
| payload-only sizing + 384 MiB slab cache | 632,809/s | 1,508,744 KiB (1.439 GiB) |
| hard 512 MiB pipeline budget | 522,498/s | 869,532 KiB (849.2 MiB) |

The hard bound removed 639,212 KiB (624.2 MiB, 42.4%) from peak RSS, at a 17.4%
load-throughput cost.  At the bounded run's internally sampled peak, live
allocated memtable structures were 424,811,008 bytes (405.1 MiB), with zero
pooled objects and zero recycled slabs.  Snapshot capacity is reserved at insert
time; current ledgers print `active_budgeted`, `immutable_budgeted`, their
snapshot reservations, and `pipeline_budget_bytes` so this accounting cannot be
silently confused with the old payload-only `set_capacity_bytes` again.

The bounded 100M run finished with query FPR 4.5317%, routing 9.5422 bpe with
fences excluded, and zero routing duplicates.  A clean restart followed by
100,000 successful reads completed with 1.04416 page reads/get, 0 stale probes,
and 0 fallback passes.

## Deterministic ownership of phase-sized buffers

The hard budget fixed application-owned memtable capacity, but the first
demand-paged byte-arena run still peaked at 892,132 KiB externally and 917,472
KiB in the 100 ms internal sampler.  At the internal peak, glibc owned
502,353,920 bytes of arena memory, of which 307,637,296 bytes were free.  This
was retained allocator capacity, not live TRLMap payload.

An allocation trace over a 20M load identified the producers rather than
assigning the gap generically to fragmentation.  The pre-fix trace contained
13,135 large-allocation events.  Cumulative allocations included TRL batch
sorting workspaces, memtable record blocks and fixed slots, flush snapshots and
hash batches, per-SST `.trl` segment buffers, route-removal workspaces, and
compaction provenance buffers.  These buffers have explicit phase lifetimes and
do not benefit from remaining in ptmalloc arenas after the phase ends.

Selected arrays of at least 64 KiB now use an anonymous-mmap allocator and
return their pages with `munmap`.  Memtable records use one demand-paged extent
per shard generation, publishing stable 4,096-record block addresses through
the existing atomic directory; this avoids both ptmalloc retention and hundreds
of 160 KiB mappings per generation.  Sorted-run O_DIRECT buffers, WAL staging,
flush snapshots and hash buffers, TRL batch/removal workspaces, `.trl` segment
I/O, and compaction provenance buffers use the same explicit ownership rule.
Small, irregular metadata stays on the general allocator.  This is deliberately
not a process-wide allocator replacement and adds no O(N) retained cache.

After that change, the same 20M trace contained 19 allocations (38 records
including frees) totalling 13.6 MiB.  The only material remaining batch was
eight approximately 1 MiB exact-retirement vectors, bounded by source-run count
and destroyed at the end of the 3.17-second transfer phase.  Instrumented glibc
free capacity at peak was 19,014,768 bytes.

The clean, uninstrumented 100M result, with the same 512 MiB pipeline budget,
`MALLOC_ARENA_MAX=2`, lazy segments, and 1000 ms trim interval, is:

| arm | load throughput | external peak RSS | internal peak RSS | glibc arena/free at internal peak |
|---|---:|---:|---:|---:|
| hard budget + byte extent | 559,629/s | 892,132 KiB | 917,472 KiB | 502,353,920 / 307,637,296 B |
| first selective-mmap pass | 536,484/s | 806,824 KiB | 815,692 KiB | 121,663,488 / 75,915,056 B |
| record extent + complete phase ownership | 551,344/s | 779,792 KiB | 809,852 KiB | 70,000,640 / 31,764,928 B |

Relative to the original extent arm, external peak fell 112,340 KiB (12.59%),
internal peak fell 107,620 KiB (11.73%), and load throughput is 1.48% lower.
Relative to the first selective-mmap pass, the record extent recovered 2.77%
throughput while reducing external peak by another 27,032 KiB.

The final routing state is 118,211,600 bytes for 100,000,000 physical routes,
or 9.456928 bpe; fences are excluded and duplicate entries are zero.  Segpeak is
118,649,264 bytes at 96,341,329 routes (9.85 bpe), and segworst is 118,586,688
bytes at 96,155,800 routes (9.87 bpe).  Query FPR is 4.5317% and mean false
candidates are 0.046402/query.  A clean reopen replayed the `.trl` witnesses and
completed 100,000 reads with 1.03728 page reads/get, zero stale probes, and zero
fallback passes.  Its drain report was sampled while a post-replay geometry
migration was still active, so that transient 11.0827 bpe is not used as the
completed-load routing result.

Raw artifacts:

- `bench/results/ycsb/memory-ledger-100m-20260817/`
- `bench/results/ycsb/memory-ledger-100m-20260817-arena2/`
- `bench/results/ycsb/memory-ledger-100m-20260817-poolclean-control/`
- `bench/results/ycsb/memory-ledger-100m-20260817-poolclean-decommit/`
- `bench/results/ycsb/memory-ledger-100m-20260817-cache384-control/`
- `bench/results/ycsb/memory-ledger-100m-20260817-hardbudget512-v1/`
- `bench/results/ycsb/memory-ledger-100m-20260817-hardbudget512-extent-v1/`
- `bench/results/ycsb/memory-ledger-100m-20260817-hardbudget512-mmaplarge-v1/`
- `bench/results/ycsb/memory-ledger-100m-20260817-hardbudget512-mmaplarge-recordextent-v1/`
- `bench/results/profiles/largealloc-stack-recordextent-20m-20260817/`
