# Coalesced L0 Flush

## Purpose

A normal flush turns each sealed `MemtableSet` into one physical L0 run.
Co-flush rendezvouses consecutive completed sets, merges their shards once,
and writes one larger physical L0 run. It reduces flush setup, files, routing
values, and later L0 merge inputs without moving compaction onto the foreground
flush path.

This is separate from fused L0 promotion. Co-flush reads no existing SST and
never writes directly to tier 1. The old memory-plus-L0-to-tier1 mechanism
remains available behind the default-off `fused_l0_promotion` gate. Co-flush
is also experimental and default-off: it is a correct physical-layout option,
but it did not improve foreground or settled throughput on the local device.

## Policy

A flush worker moves completed sets from the public queue into a co-flush
rendezvous. The first set remains readable there; the next consecutive set
closes the cohort, and one worker claims every immediately available successor
that:

- belongs to the same L0 generation;
- has the next consecutive logical slot; and
- fits before that generation's `K_l0` boundary.

With co-flush disabled, a worker takes exactly one set. With it enabled, normal
background work starts with at least two sets; any further eligible sets already
at the rendezvous join that same run. This uses no timer and no arbitrary delay:
the second completed set is the state transition that starts the write. An
L0 generation boundary also drains an unpaired final slot (including odd
`K_l0`), and an explicit `ForceFlush`/shutdown boundary drains a final
singleton rather than waiting for a rotation that will never arrive.

The rendezvous is necessary with multiple flush workers. Merely claiming the
currently queued prefix was ineffective in the real eight-worker configuration:
every worker removed a singleton before the next rotation, so no co-flush ever
occurred. The separate rendezvous keeps worker count from changing the policy.

## Physical runs and logical slots

Size-tiered policy is defined over logical MemtableSet positions, not physical
file count. Each L0 run therefore persists:

```text
generation sequence, first logical slot, logical span
```

Old two-field `.l0gen` sidecars reopen with span one. New co-flushed runs use a
span greater than one. A generation becomes mergeable only when its runs cover
all `K_l0` slots. The L0 compactor may consequently consume fewer than `K_l0`
physical files, but they must cover exactly `K_l0` logical inputs. Allocation,
restart ordinal recovery, pressure accounting, demand propagation, compaction
selection, and generation-completeness checks all understand the span.

This changes neither the size-tiered promotion threshold nor its total logical
input volume. It merely makes L0's run-ID space fill more slowly and removes
redundant file boundaries.

## Visibility, deduplication, and WAL retirement

Every claimed input remains in `flushing_sets_`, so reads continue to search it
while the output is built. The existing flush winner merge receives all shards
from all claimed sets and resolves repeated keys by operation sequence. The
output marker covers the union of their operation-sequence ranges.

Publication order is:

1. Allocate the L0 bucket and persist its generation start/span.
2. Merge and write all input shards, including TRL witnesses.
3. Publish bucket metadata and mark the L0 run complete.
4. Retire every contributing WAL.
5. Remove all input sets from the readable list together, drain existing
   readers, and reclaim their memory.

TRLMap receives one output bucket value for every surviving key. No route is
created for an intermediate logical slot because no intermediate physical run
exists. Later promotion retires the one physical source value while charging
its persisted span as multiple logical size-tiered inputs.

## Controls and diagnostics

- Database config: `coalesced_l0_flush` (default `false`)
- YCSB property: `axiom.coalesced_l0_flush`
- Load-gate environment: `AXIOM_COALESCED_L0_FLUSH=true|false`
- Old fusion gate: `AXIOM_FUSED_L0_PROMOTION=false` by default

Cleanup emits:

```text
[axiom-coalesced-l0] flushes=N input_sets=N max_batch=N
```

The focused test covers multi-set newest-value selection, durable span replay,
append-after-reopen ordinal recovery, WAL-backed reopen, and promotion of a
complete logical generation represented by fewer physical L0 files. The old
fusion test explicitly disables co-flush so the mechanisms remain isolated.

## Local performance evidence

The real 16-writer/eight-flush-worker activation smoke emitted
`flushes=6 input_sets=12 max_batch=2`, proving that the rendezvous works under
the production worker count. A corrected adjacent 100M comparison then
measured:

| policy | raw ops/s | settled ops/s | cleanup s | physical flushes |
|---|---:|---:|---:|---:|
| ordinary flush | 726,587 | 609,659 | 26.396 | 111 |
| co-flush | 583,558 | 554,172 | 9.087 | 55 |

Co-flush halved physical flushes and reduced flush wall time from 283.29 to
191.51 seconds, but it held two reservations until one larger run published.
Reservation wait rose from 22.64 to 49.39 seconds, rotation allocation from
22.97 to 49.97 seconds, and aggregate writer wait on the active-set lock from
392.85 to 794.08 seconds. Raw throughput fell 19.7% and settled throughput fell
9.1%, so the cleanup win did not move the end-to-end frontier on this host.

A subsequent 35-second on-CPU/off-CPU/device profile of an independent 100M
co-flush run (`axiom-constraint-profile-20260819T191422Z-318656`) confirmed the
mechanism rather than merely repeating the timing result. It recorded 51.48
seconds of memtable-budget reservation wait inside 54.25 seconds of rotation,
which expanded to 819.34 aggregate writer-seconds waiting for the serialized
active-set transition. The process averaged only 263% CPU and the device only
63% utilization. This host also has a separate ext4 WAL constraint: 9,194
fsyncs consumed 70.34 seconds (7.65 ms each), versus 0.55 ms each in the
transferred AWS/XFS profile. The co-flush layout remains available for a
properly profiled AWS run, but neither gate is enabled by default.
