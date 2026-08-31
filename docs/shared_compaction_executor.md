# Shared compaction range executor

Logical compaction coordination, per-job range decomposition, and aggregate
range execution are separate bounds.

Each eligible non-interacting tier may be claimed by its own coordinator. A
normal job creates the configured number of merge ranges; an external upper
route transfer creates two waves of that size. A deep external bottom fold is
different: it creates two waves across the complete database-wide range pool,
because leaving half that pool idle was measured device starvation during the
most expensive fold. Every range still enters the same bounded executor. A
worker chooses a queued batch with the fewest active workers, so new jobs catch
up as ranges finish and idle capacity remains work-conserving.

On the 32-context benchmark host, four coordinators with two ranges per job
produce eight aggregate range workers and leave 24 contexts for independent
route regeneration. The aggregate bound is derived from coordinator demand
and at most half the hardware contexts; it is not a hardcoded machine count.

Correctness remains unchanged. Adjacent tiers cannot overlap because one
job's destination is the other's source. Non-adjacent tiers have disjoint
bucket and routing-level ownership and may proceed concurrently. Fragment
ordinal still defines publication order, and `Run` still waits for every
sibling before propagating an error.

The database-wide route executor follows the same work-conserving rule. It
selects queued work from the batch with the fewest active workers, so a bottom
fold cannot hide an upper-level route transfer behind a large FIFO backlog.
There is no fixed per-job cap: a lone route batch may use every route worker.

Every route transfer computes the TRL population it actually touches. The
source and destination values are mapped to physical levels, explicit consumed
levels are included, and each physical level is counted once. If those levels
contain `N` packed entries, the in-memory representation allowance is
`ceil(N / 8)` bytes: one transient bit per involved entry. The same quantity
decides when the complete exact journal must switch to external scratch and is
reported beside that representation's resident workspace.

For an in-memory transfer, the compact journal may consume at most half of the
allowance left after reserving the relocation primitive's fixed per-worker
arrays. The other half covers its variable workspace, whose conservative upper
bound is no larger than the admitted compact input plus those fixed arrays. An
upper transfer whose complete exact journal cannot satisfy that proof uses the
external epoch representation instead.

External routing does not replace the disk journal with a large resident
journal. Its complete resident workspace is `max(64 MiB, ceil(N / 8))`: the
same one-bit population allowance used above, with a fixed floor for small
folds. The complete merge-producer buffer population and every admitted route
batch share that single gate. Population above the admitted slice remains in
the O_DIRECT scratch files.

Buffer ownership is per routing cohort and physical hash domain, not per merge
range and domain. All ranges in one cohort stage 128 records per domain, then
append that batch under the shared sequential writer lock. The staging arrays
are fixed by configuration, charged to the same gate, and turn one lock
acquisition per record into approximately one per 128 records without moving
the journal into RAM.

Upper epochs and 256-domain bottom epochs retain the conservative half-gate
producer reservation. Population-large upper epochs may refine their domains,
but do not receive the bottom-only full-gate policy. A bottom epoch which
qualifies for 512 domains may use the complete one-bit gate for its two
producer matrices and range staging. No consumer can be queued until the first
cohort has sealed every writer, destroyed its aligned blocks, and released its
staging reservation. Consumer admission is sized from that exact post-release
frontier and every task remains charged to the unchanged gate. The previously
idle producer capacity is used earlier for larger O_DIRECT blocks, not for
more resident route records.

The block size divides the applicable producer allowance across only the two
cohort/domain matrices, aligns down to 4 KiB, and applies 1 MiB and
131,072-record ceilings. Range fan-out cannot multiply writer RAM. Once a
cohort becomes readable, its released writer population leaves room for
independently charged consumer bounce buffers and relocation vectors.

Bottom transfers normally use 256 physical hash domains. A population-large
fold may use 512 when the original half-gate calculation independently funds
at least a 48 KiB direct block; qualifying against the old shape prevents the
larger producer allowance from turning every small fold into 512 streams. The
stable-destination kernel rebuilds every TRL chunk touched by an admitted
slice, so the extra radix bit halves the repeated mutation span. A 64-domain
1B run made each slice span four times as many chunks and increased aggregate
fused-mutation time from 330.85 to 1302.83 seconds.

Insertion-only upper epochs whose real one-bit population budget is below 32
MiB retain the per-job two-wave decomposition (four ranges in the benchmark)
and 64 domains. That already exceeds the 24-worker route pool and avoids
hundreds of aligned tails for small frontiers. At 32 MiB (`268,435,456`
involved entries), an upper epoch instead borrows all aggregate range lanes in
two waves and begins domain selection at 512. Domain selection steps back
through 256 and 128 until the unchanged half-gate funds at least a 48 KiB
direct block. The threshold is based on the real population allowance, not the
external representation's 64 MiB minimum, and the policy never adds an
item-scaled RAM reservation.

Consumer transfer size remains decoupled from producer block size without
decoupling memory accounting. Each route task receives a separately charged
bounce buffer, funded from the consumer share of the same gate, and reads as
many consecutive physical producer blocks as fit in at most 1 MiB. Headers are
validated and compact records copied into the already admitted vectors before
relocation. This changes syscall granularity without admitting additional
route records or changing recovery semantics.

Route work reserves its exact input vectors, one read bounce block, and the
relocation primitive's conservative scratch upper bound before entering the
shared executor. Work that does not fit remains in the transfer-private domain
queue, backed by disk, and occupies no executor thread. Producer reservations
are released only after the cohort's last range is durable, every tail block
is written, all writer descriptors are closed, and the aligned blocks are
destroyed. That RAM then immediately admits consumers. Runtime accounting
aborts if the combined producer-and-consumer peak exceeds the shared gate.

The block shape is measured rather than inferred. On the benchmark NVMe, an
isolated six-second single-writer O_DIRECT measurement at queue depth one
delivered 1.60--1.62 GB/s with 64 KiB writes, 1.72 GB/s with 256 KiB writes,
and 3.41 GB/s with 1 MiB writes. That makes larger blocks useful when the
population-derived gate naturally funds them, but it does not justify buying
them with additional RAM. Tail blocks still use only their smallest 4
KiB-aligned extent.

The temporary route streams are disk scratch, but they must not become hidden
memory through the Linux page cache. Every `.route` stream, and the `.out` and
`.src` streams used by exact recovery retirement, is therefore written and
read through `O_DIRECT` with fixed 4 KiB-aligned blocks. There is no buffered
fallback. Partial blocks use the smallest 4 KiB-aligned extent which can hold
their records. The final alignment tail contributes to temporary disk space
and write amplification rather than cache residency; it does not force every
tail to the transfer's full direct-block size.

For an external transfer, the complete aligned producer-buffer population,
fixed range staging, and one aligned read bounce block per admitted route task
are all charged to the same shared gate described above. Persistent
bucket metadata and `.trl` recovery witnesses are separate durable metadata;
they are not route-transfer scratch and are not included in this scratch-I/O
claim.

Data-range count and route-mutation count are deliberately decoupled. The two
waves of merge ranges feed exactly two ordered routing cohorts. Records from
all ranges are already combined in each cohort's domain file as they are
produced. When every range in a cohort has durably published its covered
output, its 64--512 domain writers seal and become readable. One route task
owns each domain stream, while domains remain chunk-disjoint. Full-hash radix
sorting makes concurrent producer interleaving irrelevant and preserves every
exact provenance record and collision multiplicity.

This removes the former multiplication of index work by data parallelism. A
16-range bottom fold still performs at most two whole-domain route passes, not
16. Keeping one cohort would minimize route work further but release all route
work after the merge and recreate a pure tail; two cohorts allow the first
route pass to overlap the second merge wave. The complete source level remains
authoritative throughout both cohorts and is reset only after every
destination route is readable.

Granularity remains memory-adaptive inside a cohort. The scheduler targets
every hardware-derived route worker that can hold at least one indivisible
producer block. It first preserves every complete alias-closed physical hash
domain small enough to fit while reserving equal memory shares for missing
lanes. Only a domain too large for its exact share is split at a physical block
boundary.

This decision uses only state owned by the transfer: pending domain sizes,
exact scratch requirements, free bytes, indivisible block size, and the shared
executor's hardware-derived worker count. It has no sampled foreground signal,
elapsed-time threshold, throughput heuristic, or independently tuned lane
count. A prior pressure callback was discarded after a 1B run proved that L0
could fill after a giant fold had already admitted whole domains, leaving the
route epoch three-wide and the NVMe device idle for 47 seconds.

The aggregate gate never changes. Reservations are released after buffers
unmap and immediately admit round-robin successors. Other route batches use
every unoccupied worker. A cohort advances no file offset until its exact
relocation succeeds. Cohorts are released in key-range order even if a later
range finishes first, and crash recovery continues to discard the disposable
route scratch with any uncommitted output fragment.

The batched 2B checkpoint
(`ycsb-postload-2000000000-aligned-routecohortwriters-batched-2b-20260830T083413Z`)
completed load in 1088 seconds, foreground run in 1331.9 seconds, and cleanup
in 7.7168 seconds. Its 992,051,136-entry bottom fold completed in 91.23 seconds.
The staged writers reduced contention to 30,197 acquisitions (0.3895 percent)
and 37.30 aggregate wait-seconds. During the 80.47-second route activity
window, workers were idle for 58.21 seconds but averaged 23.86 of 24 lanes
whenever work existed. The idle portion is therefore the producer/cohort
release barrier, not a route-executor serialization limit.

The adaptive-domain 1B checkpoint
(`ycsb-postload-1000000000-aligned-routecohortwriters-batched-dom512-1b-20260830T092807Z`)
used 512 domains for its 1,002,338,322-entry final fold. Against the adjacent
256-domain 1B run, fused chunk rebuilds fell from 21,966,481 to 11,250,704,
rebuild amplification from 17.3771 to 8.95305, and fused lock hold from 459.865
to 288.607 aggregate seconds. The fold fell from 121.84 to 109.49 seconds;
settled throughput rose from 1.37122 to 1.39121 million operations per second.
The remaining cost was physical: pre-funding both cohort matrices from only
half the gate forced 48 KiB blocks, 183,586 writes, and 279.925 aggregate
write-seconds.

The full-producer 1B checkpoint
(`ycsb-postload-1000000000-aligned-routecohortwriters-batched-dom512-fullgate-1b-20260830T095857Z`)
kept the 512-domain shape but funded 108 KiB blocks from the complete gate.
Writes fell to 81,920, aggregate producer-write time to 103.485 seconds, lock
wait to 14.095 seconds, and final-fold wall time to 93.37 seconds. Consumer
slices rose from 5,495 to 7,976 and rebuild amplification from 8.95305 to
12.5393, but the physical-I/O reduction won by 16.12 wall seconds. Applying
the same policy to 256-domain folds was counterproductive: their smaller gate
left too little overlap memory and increased slice counts. The implementation
therefore uses full-gate producer funding only after the independent 512-domain
qualification, preserving the half-gate 256-domain behavior.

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
