# Upper-tier zero-dup route transfer

Status: implementation contract, 2026-08-05

## Objective

Remove the generation-sized upper-tier routing overlap.  At the measured 100M
steady-state peak this overlap is 68.20 MB (33.48% of routing memory); at the
worst bits/entry sample it is 55.74 MB (31.64%, 3.236 b/e).

The replacement must not pay the same debt under another name.  In particular:

* no destination-sized entry buffer or chunk-table staging;
* no item-scaled hash, provenance, or generation buffer;
* no runtime `.trl` reread;
* no permanent generation bit;
* no interval in which a key has no route to readable data;
* no unreported memory.  Source, destination, temporary successor chunks and
  redirect metadata are all included in `SEG` accounting.

## Why seal-frontier insert/remove is insufficient

An old route contains a truncated fingerprint.  Removing the route requested by
a sealed key can consume an indistinguishable route belonging to an unsealed
key in the same value.  Therefore `publish sealed prefix; insert prefix; remove
prefix` is not safe.  The existing eager path is safe only because it inserts
the complete output generation before it removes any possible alias victim.

This is an alias-class invariant, not a batching problem.  Smaller eager
quanta reduce lag but cannot remove the generation-sized destination.

## Commit protocol

The compacted output is written without inserting output routes.  Input routes
remain authoritative during the merge body.

After the complete output is durable:

1. Publish the output metadata.
2. Publish a bounded redirect map from every consumed input value to the output
   value.  A route carrying an old value now probes the output.  Input metadata
   remains pinned until the transfer commits, so an implementation may retain
   output-then-input fallback during the redirect window.
3. Transfer the consumed source level into the destination level chunk by
   chunk.  Decode each source fingerprint, convert its quotient/remainder split
   to the destination geometry, replace its value with the output value, and
   merge it with the destination chunk.  Equal destination fingerprints collapse
   because they now name the same output; multiplicity is unnecessary once all
   represented keys resolve to that run.
4. For each source chunk, publish the destination successor before clearing the
   source chunk.  The only duplicate physical representation is the chunk being
   committed.
5. After all source chunks are empty, remove redirects, retire input metadata and
   files, release the source skeleton, and return input IDs to the allocator.

The irreversible ordering is:

```
durable output
  -> publish output
  -> publish old-value redirects
  -> [publish destination chunk -> clear source chunk]...
  -> remove redirects
  -> retire inputs
```

Crashes before input retirement recover from the registered input `.trl` files.
Environmental failure after the first source chunk clears is handled by the
project's blocking-retry rule; the transfer does not expose a fallible operation
after that point.

## Fingerprint geometry gate

For a source entry with source quotient width `bsp_s` and effective lookahead
width `w_s`, the transfer knows `bsp_s + w_s` high hash bits.  A destination
requiring quotient width `bsp_d` and effective lookahead width `w_d` is exactly
expressible only when:

```
bsp_d + w_d <= bsp_s + w_s
```

and the destination entry field can store `w_d`.

The gate is evaluated for every live source value width, before publication or
mutation.  Refusal is atomic and increments an explicit transfer-refusal
counter.  There is no partial transfer followed by fallback.

When `bsp_d > bsp_s`, the top `bsp_d - bsp_s` valid source-lookahead bits become
destination quotient bits.  When `bsp_d < bsp_s`, the demoted source quotient
bits become the high destination-lookahead bits.  This is the same information
conversion already used by widen/narrow migrations; it does not require the
full hash.

## Chunk transfer bound

The primitive uses:

* one pinned source chunk;
* the destination chunk(s) addressed by that source chunk;
* one successor buffer per destination chunk being rewritten;
* bounded scratch proportional to entries in those chunks.

It must never allocate a second level skeleton.  Destination chunks are locked
in ascending global-index order.  A source chunk is cleared only after all of
its destination successors are installed.  Reader-visible redirect state is
published before the first chunk mutation and removed after the last.

Peak transfer debt is reported separately as successor bytes and entries.  The
acceptance target is less than 0.05 b/e at 100M, rather than merely "smaller than
a generation."

## Accounting and acceptance gates

Add counters for:

* transfer active/refused;
* source entries remaining;
* successor bytes and entries in flight;
* fingerprints collapsed;
* geometry/refusal reason;
* redirect count.

Required gates:

1. Structural unit tests for equal geometry, widen, narrow, collisions,
   multiplicity collapse, empty/detached chunks, and refusal without mutation.
2. Concurrent readers during every publication boundary: zero misses and zero
   retry-recovered misses.
3. 20M load/churn: `dup_e=0`, transfer debt bounded to chunks, throughput no
   worse than the point-refresh baseline.
4. 100M load + 100M churn with one-second `SEG`: compare `SEGPEAK`, `SEGWORST`,
   final b/e, load throughput and churn throughput to the established baseline.

Baseline (point refresh, 100M + 100M): peak 203.684 MB / 9.49505 b/e,
worst 10.2257 b/e / 176.156 MB, final 9.43512 b/e, load 547,519/s,
churn 543,697/s, concurrent misses 0.
