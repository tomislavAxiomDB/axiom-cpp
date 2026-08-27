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
