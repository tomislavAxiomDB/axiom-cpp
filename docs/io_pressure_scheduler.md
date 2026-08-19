# Pressure-balanced I/O scheduler

## Contract

Every primary point read, compaction read, compaction write, memtable-flush
write, WAL write, and WAL durability barrier enters one scheduler. Requests
are never rejected or dropped. If capacity is unavailable, the submitting
thread remains queued until its request is issued.

The scheduler has a machine-derived global issuance capacity. It does not
expose workload-specific per-class queue-depth controls. Instead, each class
measures normalized service time by observed concurrency and periodically
explores the next depth. It retains a deeper depth only when measured aggregate
completion rate rises, and it continues to revisit a shallower result with
geometrically decreasing measurement overhead.

## Pressure balance

Queued bytes are converted to 4 KiB work units and then to estimated service
time using completed operations from the same I/O class. Request age is added
so every non-empty class eventually progresses. Dynamic weighted virtual time
allocates completions among classes while retaining FIFO order within a class.

The database publishes continuous flush-queue and tier occupancy pressure.
Flush writes receive flush pressure; compaction output writes receive tier
pressure. Compaction reads use an upstream-minus-downstream service-work
differential: pending compaction-output work reduces the pressure to issue more
input reads, but the head request and its increasing age remain, so reads are
never disabled. This is pipeline backpressure, not a hard read/write priority.

## Validation

Deterministic tests cover global capacity, pressure ordering, compaction
read-to-write balance, and completion of every submitted request. The scheduler
also builds when `AXIOM_INSTRUMENT=0`; scheduling is product behavior rather
than a diagnostic side effect.

Local 100M validation on 2026-08-19 completed with no gate failures:

- tag: `local-axiom-pressure-pipeline-100m-20260819T224732Z-2`
- foreground: 112.735 seconds, 887,040 ops/s
- cleanup: 36.6796 seconds
- settled: 669,278.64 ops/s
- maximum RSS: 929,924 KiB

This is not a demonstrated local throughput win over the adjacent fixed-cap
reference (916,618 raw and 673,868.98 settled ops/s). The local virtual disk was
already writing approximately 395 MB/s, matching its measured mixed-I/O write
ceiling. AWS NVMe validation is required because that device has materially
more unused write bandwidth.
