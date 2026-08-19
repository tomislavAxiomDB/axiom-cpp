# Fused L0 Promotion

> Experimental legacy mechanism. It is retained behind an explicit gate and
> is default-off. The independent ordinary-flush optimization is documented in
> `docs/coalesced_l0_flush.md`.

## Purpose

A size-tiered L0 generation normally writes every sealed `MemtableSet` as an
L0 run, then immediately reads and rewrites all `K` runs into tier 1. Fused L0
promotion removes that intermediate write/read for a bounded tail of the same
generation. Existing complete L0 runs and sealed memory-resident sets become
inputs to one ordinary `K`-way tier-1 merge.

This is not a change to the size-tiered schedule. A promotion still consumes
exactly the slots of one complete L0 generation and produces exactly one run in
tier 1. Fusion is opportunistic: flush workers reserve a tail only after enough
disk runs have completed that the missing slots fit inside the configured
immutable-set bound. They do not idle an in-flight disk prefix to manufacture a
larger batch.

The disk-plus-memory completeness predicate is also the upstream-demand signal
for tier 1. If tier 1 is full while an L0 generation is logically complete, the
scheduler drains tier 1 before attempting the fused promotion. Counting only
physical L0 runs there would deadlock: the held memory tail cannot become a
physical run, while the fused generation cannot publish until tier 1 makes
room. L0 candidacy, downstream demand propagation, and cleanup quiescence all
therefore use the same logical-generation predicate.

## Ownership and visibility

The compaction worker claims the missing sets under `compacting_mutex_` and
`flush_queue_mutex_`, moves them from `flush_queue_` to `flushing_sets_`, and
charges them as in-flight flushes. `Get` therefore continues searching those
sets while the output is built.

Publication follows the existing compaction boundary:

1. Sort stable snapshots of every memory shard using the bounded flush-sort
   executor.
2. Merge disk cursors and memory cursors into the tier-1 output.
3. Persist the output SST metadata, marker, and per-SST TRL witnesses.
4. Publish output metadata and complete exact retirement of disk-source routes.
5. Remove the claimed memory sets from the readable list, drain their reader
   leases, delete them, and finally unlink their WALs.

Before step 4, inputs remain authoritative. After step 4, the output is
authoritative. There is no interval in which a key has neither owner.

## Recency and deduplication

Concurrent flush workers may complete L0 slots out of order. Consequently,
disk inputs cannot simply precede memory inputs in the winner order. Each disk
run and sealed memory set is ranked by its operation-sequence frontier. Shards
of one set share that rank; their per-record sequence numbers resolve duplicates
within the set. The highest rank, then highest record sequence, wins.

## TRLMap accounting

Memory records are output witnesses but are not route-retirement sources:

- every surviving memory key contributes its full stored hash to the output
  `.trl` witness and destination route;
- memory cursors are excluded from source-provenance masks because no L0 route
  was ever published for them;
- disk cursors retain normal exact provenance, including when a newer memory
  record wins the value;
- destination birth sizing and realized dedup accounting include the bounded
  memory-input population.

Thus physical route count continues to track durable disk records after the
commit rather than transient in-memory copies.

## Failure and recovery

- Before output publication, the disk inputs and memory WALs remain durable.
- A failed merge requeues the claimed memory sets and preserves their WALs.
- A crash before publication reconstructs disk routes from input witnesses and
  replays the memory WALs.
- A crash after publication reconstructs the output route from its witness; WAL
  deletion occurs only after that publication boundary.
- `ForceFlush` disables tail holding so shutdown, tests, and explicit durability
  boundaries always drain partial generations instead of waiting for a future
  slot.

Fused merges are not canceled during shutdown once they own memory inputs;
finishing the bounded merge preserves the single-owner lifecycle. Ordinary
disk-only compactions retain their existing cancellation behavior.

## Controls and diagnostics

YCSB exposes `axiom.fused_l0_promotion` (default `false`), and the load gate maps
`AXIOM_FUSED_L0_PROMOTION` to it. `AXIOM_CONFIG` records the selected value and
cleanup emits:

```text
[axiom-fused-l0] promotions=N
```

Each promotion also logs its disk-run and memory-set input counts. The focused
test verifies newest-value selection, crosses the first full-tier-1 demand
boundary, and checks durable TRL/WAL reconstruction after reopen.
