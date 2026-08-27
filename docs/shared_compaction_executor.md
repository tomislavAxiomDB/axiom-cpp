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
transfer-private domain queue and occupies no executor thread. Normally one
task consumes one complete alias-closed physical hash domain, preserving one
TRL chunk rebuild per key epoch. Only a single domain that exceeds the entire
64 MiB gate is split at an exact producer-block boundary. Reservations are
released after buffers unmap and immediately admit round-robin successors.

This makes concurrency the number of complete domains that actually fit the
unchanged memory budget, rather than the number of executor workers that can
enter a condition-variable wait. Other route batches use every unoccupied
worker. File offsets and remaining record counts advance only after exact route
relocation succeeds; per-domain key-epoch order and route ownership are
unchanged.
