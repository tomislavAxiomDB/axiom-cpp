# Reserved parallel-flush workspace candidate

User explicitly requested implementing the fix and launching it after stopping
the unchanged32x run. The old stop is exhausted and applies only to old unit
axiom-ycsb-postload-v39-32x-axiom-a-5b-20260923-d59cd6c1.service,
main941853/native942033, started01:44:21Z and stopped02:02:22Z. The old queue is
inactive;64x never launched. Preserve all original evidence.

## Decision and invariants

Observed cause: the fixed512KiB extra metadata allowance rejected parallel
production for every completed large32x flush near the first billion inserts.
Sorting was much shorter than serial production. Details remain in
../20260923-v39-large-pipeline/FLUSH-SLOWDOWN.md.

Implementation: carve page-rounded-down1/1024 of each actual memtable-set grant
out BEFORE assigning resident capacity to shards. The shared pipeline bound
does not increase. Preserve original logical shard/lookup sizing; only resident
entry capacity shrinks by the charged slice. MemtableSet owns that allowance
through publication, reader drain and destruction. A coalesced flush borrows
only its own contributing sets' slices. This introduces NO new Reserve call,
mutex, queue, release order, worker pool or flush-time wait.

Retain the existing512KiB staging saving and add the funded slice to it. Check
the same conservative extra-lane and assembly allocation estimates against
that total. Wide arithmetic protects the now-scalable estimate from overflow.
The tiny-batch / unusual-key / malformed-geometry fallback remains safe.
Standalone callers without a set allowance keep the old limit.

Persistent formats, duplicates/sequence winners, witness association, metadata
durability, route publication, WAL retirement and TRLMap algorithms are unchanged.
The 8N hash array is unchanged; this patch does not claim it was already charged
to the generation reservation or silently reclassify its accounting.

## Acceptance / run

Compile the shared engine and YCSB executable. Test exact large-batch estimates,
overflow, saturated-budget borrowing, accounting/release and preserved lookup
geometry. Exercise a funded over512KiB assembly through serial/2/4-lane output,
byte/duplicate correctness, sparse SST IDs and database recovery. Reuse existing
executor/witness concurrency, metadata-crash, budget, rotation, coalescing and
rolling-recovery gates. Launch a fresh detached32x5B load +1B workloadA:
382730240 bytes/shard,20401094656 pipeline bytes,16/96 clients,WALoff,64KiB cache,
rawdirect /dev/nvme2n1, same harness/environment. Do not rerun an unchanged control.

Verify live executable/config and charged-workspace telemetry; require large
flushes actually use parallel lanes within the allowance. Then assess complete
load/A/cleanup, CPU/device work,HWM,FPR and live fingerprintK. The old32x control
is PARTIAL (3.557649B in1010s,3.522425M/s); compare only matched partial progress
and resources to it. Completed16x/8x are useful but have different memory sizes.
No claimed speedup until measured. Parent task is not complete at compilation
or launch. No new stop authority and no commit/push requested.
