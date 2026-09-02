# Shared compaction range executor

Logical compaction coordination, merge-range decomposition, route mutation,
and source retirement are independent bounds.

Each eligible non-interacting tier may be claimed by its own coordinator. An
external route epoch uses the greater of its configured per-job range count
and the aggregate range executor width. Every range still enters the same
bounded least-active executor. There is no database-size threshold which
changes that shape.

The database-wide route executor is likewise work-conserving. It selects work
from the batch with the fewest active workers, and a lone route batch may use
every configured route worker.

Every transfer computes the unique physical TRL population it touches. For
`N` packed entries, the scaled transient allowance is `ceil(N / 8)` bytes: one
bit per involved entry. External epochs retain the explicit 8 MiB small-fold
floor. The journal, scheduler state, producer buffers, consumer workspaces,
allocator-visible destination growth, and map replacement overlap all share
one admission gate.

## Adaptive external route geometry

An external epoch has one logical mutation radix and a potentially coarser
source-retirement radix. Neither radix has a fixed 64/256/512-domain policy or
a database-population threshold.

The planner receives the current epoch's conservative record bound, exact
memory gate, provenance width, destination bits and chunk count, mutation and
source chunk geometry, producer count, and route-worker count. It enumerates
every power-of-two mutation radix allowed by the chunks which relocation can
actually modify. For each candidate it computes:

- page-exact mapped scheduler arrays;
- all per-producer staging payload and allocator slack;
- one aligned producer block per logical domain;
- a bounded extent index for every possible full block and domain tail;
- one consumer bounce buffer and relocation workspace per lane; and
- allocator-visible destination growth held until source retirement.

Producer-block bytes are the remainder of that same gate after staging,
scheduler metadata, and the extent index reach a fixed point. There is no
throughput-derived block target or minimum qualifying block size. The only
ceilings are the O_DIRECT alignment and the scratch format's 32-bit block
length/count representation.

The selected radix is the least fine candidate which can make every configured
route worker memory-admissible. If current geometry or memory cannot do that,
the planner selects the candidate with the greatest admissible lane count.
This makes the result a function of live ownership and geometry rather than an
anticipated database scale.

## One physical direct-I/O container

Logical domains do not own files. Every epoch writes disjoint aligned extents
to one `O_DIRECT` scratch container through atomic `pwrite` offsets. A bounded
in-memory extent index links those extents by logical domain, and consumers use
`pread`; no shared file-position lock exists. Thus a radix of thousands of
logical mutation domains still owns one descriptor and one disposable
`.route` file.

Merge ranges do not synchronously execute those writes. A completed direct
block is submitted to the database-owned route executor while the range keeps
merging. The maximum number of queued-plus-active write tasks for one transfer
is exactly that executor's current worker count; there is no separately tuned
I/O queue depth. The planner charges one allocator page of queue/control slack
per possible task to the same route gate.

Each logical domain still owns only one aligned block. If a staged batch fills
that block and has a suffix, the producer submits the block and leaves the
suffix in its already-accounted per-domain stage instead of immediately waiting
for the block to return. Only a second fill of that same stage, or the final
producer drain, applies backpressure. Extents are published in domain order
after their writes complete. Once every range has closed, the final producer
drains the bounded write batch before it publishes any extent chain to route
consumers. The producer and consumer phases therefore remain memory-disjoint
even though producer I/O is concurrent.

All merge ranges stage 128 coupled hash/provenance records per logical domain
before taking that domain's writer lock. The staging payload and allocator
slack are charged to the gate. Once every producer has arrived, tail blocks
are sealed, producer mappings are unmapped, and route consumers become
runnable. Partial tails use the smallest 4 KiB-aligned physical extent which
can hold their records.

The scratch file stays named until the complete route batch joins. A crash can
therefore discard it with the uncommitted output. On success it is closed and
unlinked only after every `pread` has completed, and both scratch-byte and
route-memory ledgers must return to exact zero.

## Mutation and retirement ownership

Relocation ignores the deferred source level when choosing mutation geometry:
that level is population-counted but not modified by the relocation kernel.
Destination and any non-deferred input chunks therefore determine mutation
width. This removes the old serialization in which a coarse source chunk
artificially capped independent destination work.

Source retirement keeps its own chunk-aligned radix. When mutation domains are
finer, contiguous mutation children are grouped under exactly one source
domain. Every child must commit its complete journal before the parent can be
population-checked and cleared. The scheduler finishes already-open sibling
groups before opening unrelated groups, while destination debt remains charged
until the parent clear succeeds. Source chunks are still retired exactly once,
and disjoint source domains can retire in parallel behind one epoch-wide RCU
reclamation join.

Route work advances an extent cursor only after the complete relocation slice
commits. Work which cannot fit remains on disk and occupies no executor thread.
A complete domain is preferred; block-boundary slicing occurs only when the
hard gate makes a whole domain impossible. Every mapped scheduler array is
unmapped at epoch completion, avoiding persistent ptmalloc arena debt.

## Historical checkpoints

The batched 2B checkpoint
(`ycsb-postload-2000000000-aligned-routecohortwriters-batched-2b-20260830T083413Z`)
completed load in 1088 seconds, foreground run in 1331.9 seconds, and cleanup
in 7.7168 seconds. Its 992,051,136-entry bottom fold completed in 91.23 seconds.
The staged writers reduced contention to 30,197 acquisitions (0.3895 percent)
and 37.30 aggregate wait-seconds. During the 80.47-second route activity
window, workers were idle for 58.21 seconds but averaged 23.86 of 24 lanes
whenever work existed. The idle portion is therefore the producer/cohort
release barrier, not a route-executor serialization limit.

The adaptive-domain 1B checkpoint below predates the current geometry planner.
That checkpoint
(`ycsb-postload-1000000000-aligned-routecohortwriters-batched-dom512-1b-20260830T092807Z`)
used 512 domains for its 1,002,338,322-entry final fold. Against the adjacent
256-domain 1B run, fused chunk rebuilds fell from 21,966,481 to 11,250,704,
rebuild amplification from 17.3771 to 8.95305, and fused lock hold from 459.865
to 288.607 aggregate seconds. The fold fell from 121.84 to 109.49 seconds;
settled throughput rose from 1.37122 to 1.39121 million operations per second.
The remaining cost was physical: pre-funding both cohort matrices from only
half the gate forced 48 KiB blocks, 183,586 writes, and 279.925 aggregate
write-seconds.

The subsequent full-producer 1B checkpoint
(`ycsb-postload-1000000000-aligned-routecohortwriters-batched-dom512-fullgate-1b-20260830T095857Z`)
kept the 512-domain shape but funded 108 KiB blocks from the complete gate.
Writes fell to 81,920, aggregate producer-write time to 103.485 seconds, lock
wait to 14.095 seconds, and final-fold wall time to 93.37 seconds. Consumer
slices rose from 5,495 to 7,976 and rebuild amplification from 8.95305 to
12.5393, but the physical-I/O reduction won by 16.12 wall seconds. Applying
that checkpoint's policy to 256-domain folds was counterproductive: their
smaller gate left too little overlap memory and increased slice counts. Its
256/512 qualification was a scale-specific policy; the current planner removes
it and derives both radix and producer funding from the live gate, record
representation, worker count, and published chunk geometry described above.

The large-upper 2B checkpoint
(`ycsb-postload-2000000000-aligned-route-upper-parallel-adaptive-2b-20260830T121500Z`)
completed successfully in 2379.20216 seconds: 1033.36 seconds of load, 1338.01
seconds of foreground run, and 7.83216 seconds of cleanup. Against the adjacent
selective-full-gate 2B run, end-to-end time fell by 105.28923 seconds (4.238
percent). Load fell by 110.78 seconds while run rose by 4.58 seconds.

The ten upper epochs at or above the 32 MiB population threshold processed
1.522 percent more involved entries than their matched predecessors. Their
combined wall time fell from 240.29 to 154.74 seconds, insertion CPU from
1914.43 to 855.03 aggregate seconds, and chunk rebuilds from 135,968,760 to
45,060,489. Load-phase iostat bandwidth rose from 2634.46 to 2913.70 MiB/s
combined while the sampled device traffic remained 2.877 versus 2.873 TiB.
The reduced load time therefore came from issuing the same physical work more
quickly, not from a smaller workload.

The deepest upper windows show where that bandwidth returned. The 693.58M
epoch's 40-second bracketing window averaged 3385.05 MiB/s and 76.43 percent
device utilization; its prior 675.81M epoch's 70-second window averaged
1930.43 MiB/s and 55.22 percent. The 949.97M and 1.114B upper windows averaged
2918.38 and 2991.15 MiB/s, versus 2360.24 and 2448.13 MiB/s for their matched
predecessors. Their wall times fell from 57.31, 46.91, and 28.30 seconds to
31.82, 30.47, and 17.62 seconds respectively.

This policy does not remove the bottom producer/cohort tail. The 1.005B bottom
fold took 77.44 seconds versus 72.92 seconds for the adjacent 1.008B fold. Its
50-second routing core averaged 5662.49 MiB/s at 98.28 percent utilization,
but the complete 80-second bracketing window averaged 4464.60 MiB/s at 86.80
percent and recorded 48.84 zero-active seconds. That remaining loss is bottom
production and cohort release, not the fixed-four-range upper policy addressed
by this checkpoint.

The route-memory invariant held throughout. The largest epoch peak was
125,604,620 bytes under a 125,604,728-byte gate. Route scratch peaked at
6,165,630,976 bytes; it wrote and read 81,639,411,712 bytes in each direction,
152.065 GiB total. Process maximum RSS was 4,533,404 KiB, 87.8 MiB above the
adjacent run. The final topology retained 0.622 percent more physical routes;
logged routing memory including fences was 68.2 MiB higher while active plus
immutable memtables were 143.3 MiB lower. The RSS delta was therefore not an
expanded route-admission cap.
