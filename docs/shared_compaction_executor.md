# Shared compaction range executor

Logical compaction coordination, per-job range decomposition, and aggregate
range execution are separate bounds.

Each eligible non-interacting tier may be claimed by its own coordinator. A
job creates the configured number of merge ranges (twice that number for a
route-epoch pipeline), while every range from every job enters one bounded
database-wide executor. A worker chooses a queued batch with the fewest active
workers. New jobs therefore receive lanes as running tasks finish; empty
capacity remains work-conserving, and one large route fold is not subdivided
into extra publication epochs merely to consume idle lanes.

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

Bottom route transfers retain their exact 64 MiB per-transfer memory bound.
The complete merge-producer buffer population is reserved before range work
starts. Route work then reserves its exact conservative scratch bound before
it enters the shared executor; work that does not fit remains in the
transfer-private domain queue and occupies no executor thread.

Granularity is memory-adaptive. The scheduler targets every hardware-derived
route worker that can hold at least one indivisible producer block. It first
preserves every complete alias-closed physical hash domain small enough to fit
while reserving equal memory shares for the still-missing lanes. Only a domain
too large for its exact share is split at a producer-block boundary. Small
domains therefore retain one TRL chunk rebuild per key epoch without giving
up concurrency; large domains cannot silently collapse a whole-level fold to
two or three workers while most CPUs and the device sit idle.

This decision uses only state owned by the transfer: pending domain sizes,
exact scratch requirements, free bytes, indivisible block size, and the shared
executor's hardware-derived worker count. It has no sampled foreground signal,
elapsed-time threshold, throughput heuristic, or independently tuned lane
count. A prior pressure callback was discarded after a 1B run proved that L0
could fill after a giant fold had already admitted whole domains, leaving the
route epoch three-wide and the NVMe device idle for 47 seconds.

The aggregate gate never changes. Reservations are released after buffers
unmap and immediately admit round-robin successors. Other route batches use
every unoccupied worker. File offsets and remaining record counts advance only
after exact route relocation succeeds; per-domain key-epoch order and route
ownership are unchanged. Thus the policy spends extra mutations only when
complete-domain memory geometry would otherwise strand executor capacity; it
never adds memory debt.

The 1B workload-A validation (`memory-adaptive-f2-g8-1b-A-20260827T0613Z`)
kept the 64 MiB route bound exactly (67,108,860 bytes at the load peak and
67,108,734 bytes in the mixed phase). The mixed fold used all 24 route lanes,
omitted 674,192,164 stable routes, and completed without a zero-throughput
window. Foreground workload-A throughput was 1.46948 Mops/s (1.46118 Mops/s
settled), 9.25% above the clean control and 4.05% above fixed route lanes.
