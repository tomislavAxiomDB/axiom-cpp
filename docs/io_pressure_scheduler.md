# Pressure-balanced I/O scheduler

## Contract

Every primary point read, compaction read, compaction write, memtable-flush
write, WAL write, and WAL durability barrier enters one scheduler. Requests
are never rejected or dropped. If capacity is unavailable, the submitting
thread remains queued until its request is issued.

The scheduler has no CPU-derived or workload-supplied issuance capacity.
Production starts at depth one and measures 4 KiB-equivalent aggregate service
rate at the current device depth. It probes geometrically deeper depths,
bisects a rejected interval, and retains a deeper point only when completion
rate rises by more than measurement noise. An adjacent rejected point is
revisited indefinitely so the controller can follow a changed device or I/O
mix. There is no static maximum; live queued demand is the natural bound.

Capacity is claimed only by a runnable submitting thread immediately before
its operation begins. Returning capacity never preassigns a permit to a
condition-variable waiter. Consequently the scheduler's `inflight` count
cannot include nominal operations whose owning threads are still asleep.

## Pressure balance

Dynamic weighted virtual time selects the class allowed to claim returned
capacity. A class's weight is its number of waiting operations, so a deep queue
receives a larger share without starving a shallower queue. Ordering within a
class remains the caller's responsibility; for example, WAL serialization is
owned by the WAL mutex rather than by device admission. Flush and tier pressure
remain telemetry and cannot silently become workload-specific scheduling
policy.

The compaction `io_uring` request ring is a separate resource. Its capacity is
bounded by `range workers * maximum merge fan-in`, the structural maximum
number of live input cursors. Those requests still pass through adaptive device
admission. CPU worker count, cursor memory bounds, and NVMe issue depth therefore
have distinct owners.

## Validation

Deterministic tests cover fixed-capacity behavior, pressure ordering,
completion of every submitted request, adaptive growth on a rising service
curve, and rollback at a measured throughput maximum. The scheduler also builds
when `AXIOM_INSTRUMENT=0`; scheduling is product behavior rather than a
diagnostic side effect.

An i7i direct-I/O validation on 2026-08-21 wrapped random 4 KiB `O_DIRECT`
`pread` calls in the production scheduler. At 64 clients, the old fixed-32
scheduler produced approximately 215k IOPS, 139 microseconds of scheduler wait,
and only 19 actual reads in service. The adaptive claim-on-run scheduler's
10-million-operation run produced 370,883 IOPS, 13.0 microseconds of scheduler
wait, and 57.0 actual reads in service. It learned productive depth 60 and then
probed beyond the 64-client demand boundary. The companion 32-client run
produced 235,485 IOPS with 6.35 microseconds of scheduler wait.

At 128 clients the direct probe reached 492,514 IOPS, 12.1 microseconds of
scheduler wait, and 115.2 reads actually in service. A representative fresh
400-million-record YCSB C run (8-byte binary keys, 120-byte values, 20 million
Zipfian reads, 608 MiB memtable-pipeline budget) reached 460,920 foreground
Gets/s and 492,481 steady physical read IOPS at 99.91% device utilization.

After replacing the old modulo-64 reader/writer hazard arrays with dynamically
registered per-thread slots, a valid 192-client run on the same image sustained
501,467 logical Gets/s over its stable 20-second window. The device held about
522k physical read IOPS and peaked at 526,426, versus 556,174 raw 4 KiB IOPS at
fio QD128. Increasing a blocking direct probe from 192 to 256 callers regressed,
so application threads are not a useful substitute for a batched asynchronous
foreground submission path. The YCSB run-only headline is intentionally not
used for this comparison because that harness includes 590 seconds of cold
route replay in `Run runtime`.
