# Write admission and observable pressure

M3 implementation in progress, 2026-10-06. Point-write admission passed the 11
selected tests in tests-33 (18.83 seconds), including WAL pipeline checks.
Batch admission and deferred empty-owner reclamation passed tests-37 in all
three flush modes (3/3, 5.59 seconds). The other 16 focused gates passed in
tests-36. That earlier run's three new fixtures crashed when PinEmpty assumed
ForceFlush always left an active generation; the GDB trace identified the null
fixture pointer, and PinEmpty now explicitly acquires the generation it needs.
Build-34 also reported a nonexistent target name after compiling its valid
targets; the corrected build-35 and subsequent test rebuilds passed.

Broader legacy/paced engine and frozen-adapter qualification passed at
02:08:32Z in `/mnt/nvme1/axiom-write-stalls-qual.20261006.hnww138z`: 68 tests
per policy, native content/grow-shrink/six-reopen checks, and the existing
10M-load offered-accounting/generator gate. See
`../../bench/checkpoints/20261006-write-stalls/RESULT.md` for hashes and scope.
This is functional qualification, not a performance control or 5B measurement.
This does not establish synchronous durability, WAL replay or a performance win.

`WriteOptions::no_slowdown` requests refusal of engine admission waits. A Busy
result must precede any record or WAL publication for that call. Allocation and
ordinary execution have no real-time deadline. Retrying may be necessary even
if another caller merely won a concurrent admission race. Existing pointer/size
Put and Delete calls retain their waiting behavior; the new Status overloads
accept WriteOptions and Slice arguments. `sync=true` is explicitly unsupported
until synchronous WAL acknowledgement and recovery are implemented.

## Point writes

Admission checks pressure, a batch publication fence, rotation ownership,
outstanding writers of a sealed predecessor, immutable capacity and prepared
generation availability. The memtable tries its write lock and establishes
capacity before attempting WAL admission. A bounded ring enqueue claims a free
cell with CAS; refusal leaves the enqueue position and record history unchanged.
The ordinary point path retains its existing enqueue and memtable operations.
WAL records larger than one ring cell explicitly reject no_slowdown mode rather
than silently entering the synchronous oversized-record path.

A refused call may rotate and flush previously accepted data. It never installs
the refused record. Rotation must remain possible with only no_slowdown callers:
queue an eligible full predecessor, request its prepared successor and return
Busy if the successor is not yet available. A WAL rotation marker is admitted
before that ownership transfer; refusal rolls back the private queue entry.
The marker and subsequent record preserve the existing asynchronous WAL model.
Busy is not used to conceal allocation failure after successful WAL admission.

## Atomic batches

The same option tries batch serialization, rotation ownership, prepared capacity
and immutable admission. Private copying remains invisible; any refusal discards
the complete private image. The final sequence/publication interval retains the
existing complete-image handoff. Unsupported WAL-enabled batches still return
NotSupported before effects.

A successful nonblocking batch must not wait for readers of an empty active
predecessor that its publication replaced. One database-owned retired generation
retains that predecessor and its existing pipeline reservation. It remains in
memory accounting. The flush worker reclaims it only after both hazard slots
and registered readers have drained. A subsequent batch reaps that owner or
returns Busy before preparing another image; owner count and memory remain
bounded. Waiting reclamation releases the accounting lock before draining
readers, preserving the queue/accounting/read lock order. Shutdown also drains
this owner before reserving its final flush generation.

## Properties

`Database::GetIntProperty(name, &value)` returns false for unknown names or null
output, preserving an existing output value on failure. These gauges use relaxed
observations, so concurrent progress can change them immediately.

| Name | Meaning |
|---|---|
| `axiom.write-pressure-percent` | Maximum normalized queue/tier pressure; 100 is slowdown, 200 is stop |
| `axiom.is-write-slowed` | Pressure is at least 100 |
| `axiom.is-write-stopped` | Pressure is at least 200; does not mean every active-set insertion must wait |
| `axiom.immutable-memtable-sets` | All charged queued/in-flight immutable owners |
| `axiom.retired-empty-memtable-sets` | Zero or one empty predecessor awaiting safe reclamation |
| `axiom.no-slowdown-rejections` | Busy refusals of calls requesting no_slowdown |
| `axiom.stall-timers-enabled` | Whether this binary enables diagnostic stall timing |

The pressure and rejection properties work without timing instrumentation.
Existing zero-valued timer fields in an uninstrumented binary do not prove the
absence of waits. No per-key memory or ordinary successful-write counter is added.

## Required checks

Deliberately hold pressure, a memtable lock, a rotation lock, a publication fence,
a writer hazard and a WAL ring cell. Calls must return Busy without waiting for
the held resource; rejected keys and rejected Deletes must leave the model
unchanged. Release resources and require progress through repeated rotations
using only no_slowdown callers. Check exact bytes and rejected-key absence after
flush and clean reopen with WAL both enabled and disabled. Hold a reader on an
empty batch predecessor and require successful batch publication before releasing
it; isolate its remaining admission bound from flush pressure, release the reader
and require worker reclamation without another batch call. Refuse a batch after
private preparation behind an admitted writer, then prove ordinary writes can
reuse the reopened active generation. Cover ordinary, coalesced and fused modes.
