# Larger-memtable flush slowdown: decision record

2026-09-23, unchanged V39 e27b360 binary. The user's question was whether the
active32x load was slower because of too much sorting. Scope: read existing
phase/resource telemetry and source; do not change or profile the live sweep.

## Finding

Large flush batches cross a fixed512KiB additional-workspace allowance in
`src/parallel_flush.cpp`, `FlushSortedRanges`. Its output-metadata assembly
estimate grows with input bytes; rejection of both4 and2 lanes returns with
`selected=false`. `src/flush.cpp:FlushMemtables` then executes the serial
producer. Sorting still uses the existing8-thread executor in both arms.

The cap was designed to fund additional lane/assembly workspaces from deleted
512KiB hash staging, preserving the old flush memory bound. It does not grow
with the memtable or pipeline budget. This is an implementation restriction,
not an inherent requirement that large memtables be serialized.

Dependency chain: sealed memtable set -> sorted snapshots -> lane selection ->
record merge/encoding and page production -> asynchronous page writes and
witness durability -> route installation -> metadata publication -> reader
drain/source destruction -> reservation release -> foreground admission.
The set remains charged while slow serial production runs. This can reduce
admission and device feeding even when the machine has available CPU capacity.
Separate flush jobs may overlap; "serial" means one producer per flush, NOT
that all flushes or all device requests are serialized.

## Discriminating evidence

From the first load heartbeat reaching1B operations in each saved run.log:

| Arm | Boundary | Completed serial producers | Completed parallel producers | Records in those producer events | Summed sort job-wall s | Summed production job-wall s |
|---|---|---:|---:|---:|---:|---:|
|16x|190s /1,061,393,015 inserts|10|77, two lanes each|1,025,384,304|85.878237|355.690347|
|32x|280s /1,008,373,760 inserts|36|0|940,842,608|68.433099|615.847036|

These are overlapping per-job durations, NOT elapsed-time contributions; the
boundaries and numbers of completed records differ. No percentage of total
runtime is attributed by adding these durations. In-flight jobs at the cut
are not production completions; sorting totals can include their sorts.

Concrete32x bucket6 early event,41,827,648 records:

- sort2.213914s;
- production23.646516s;
- primary producer22.212454 CPU seconds;
- page-buffer acquisition1.408591s; drain0.004810s;
- route installation1.412079s, INCLUDING hash sorting1.192925s.

Concrete16x bucket3 early event,10,467,296 records:
two producer lanes,2.013604s wall,3.788139 aggregate producer CPU seconds.
Some larger16x batches were also serial; this was not an all-parallel arm.

The32x bucket3 records20,935,520 and retirement bytes3,035,650,400 give a
direct lower-bound proof of rejection (GetSize returns encoded input bytes).
With align_small_records enabled, two lanes estimate:

    max_pages = ceil(2 * 3,035,650,400 / 4094) + 2
    assembly_lower_bound = 65536 + 3 * (ceil(max_pages / 8) + 2 * 2048)
                         = 633,943 bytes > 524,288 bytes

This already fails before the positive chunk/control-vector terms; the
four-lane bound is646,231 bytes, also too large. No sizeof/key-length guess is
needed. Relevant selectors are src/parallel_flush.cpp:94-118 and the fallback
is src/flush.cpp:304-333. The logs show the predicted serial producer path.

## Conclusion and remaining scope

Sorting is not the leading explanation supported by these measurements.
The size-triggered loss of production parallelism is concrete and materially
lengthens flush service. It does not alone establish the exact fraction of the
whole-run slowdown: merge geometry, admission, cache footprint and phase
timing still vary, and no counterfactual engine change has been measured.

If implementation is requested, target this cutoff first: assemble metadata
with bounded nonduplicating ownership/streaming, or explicitly charge a
size-dependent workspace to the existing shared budget. Do not merely delete
the memory guard. Preserve duplicate ownership, route visibility, witness and
metadata durability, source lifetimes, error handling and transient bounds.
Require a deterministic large-batch parallel-path test and existing recovery/
memory gates before an end-to-end candidate; reuse this completed sweep as
the control rather than silently rerunning one.

User follow-up: should the allowance scale with / be drawn from the pipeline
budget? Preferred design is a batch-sized allowance charged inside the set's
up-front reservation, before assigning the remaining capacity to shards.
The existing WouldExceedResidentLimit already admits the pointer snapshot
before writes fill a shard (include/memtable.h:754-771). AllocateMemtableSet
obtains the generation reservation before creating shards, and that ownership
outlives shard destruction. Extend that pattern; do NOT wait for a new shared
allocation at flush time, which could create hold-and-wait against memtables
whose own flush is needed to release memory. The current set calculation is
not proof that hash or new metadata workspaces are already included: account
each owner explicitly, without double counting or silently raising the cap.
This remains a design discussion, not an implemented or benchmarked change.

Current action remains finishing the authorized16x/32x/64x sweep unchanged,
including workloadA and cleanup. All evidence is on the root filesystem under
/home/ubuntu/axiom-v39-large-pipeline.20260923.haal62_q/runs/.
