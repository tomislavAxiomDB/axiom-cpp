# V33: scan coverage during streaming compaction

Status: implemented; 15 relevant correctness/recovery gates passed with
`AXIOM_TRLMAP_VALIDATE=1`. Candidate 100M-load/1M-E gate, then fresh
2B-load/200M-E verification launched 2026-09-11 04:28:55 UTC. Not yet a
performance claim. Baseline remains the completed V32 E result (45,307.9
transactions/s). No new control run is being performed.

## Evidence and mechanism

V32 E's bucket-40 upper-tier idle fold (`tier=3 inputs=4`) spent 1,970.224s
producing output, versus 2.146s route drain and 4.566s retirement. The long
overlap is not primarily its final retirement barrier.

Continuous scan counters in the completed E result show:

| Window UTC | scans/s | cursors/scan | pages/scan | I/O waves/scan | deferred/resumed |
|---|---:|---:|---:|---:|---:|
| Sep 10 23:40:01–23:41:01 | 18,688 | 11.00 | 17.592 | 5.867 | 0/0 |
| Sep 11 00:14:01–00:15:01 | 100,317 | 5.00 | 7.195 | 1.535 | 0/0 |

Returned items average 50.46 and 50.50 respectively. Device read await in
these windows is about 465us and 407us: scan work amplification is much
larger than that latency difference. Scan-counted page bytes nearly account
for all device read bytes in each window. These are observed different
phases, not a controlled causal speedup estimate.

Streaming route transfer enables inline route transfer, which disables
`progressive_fragments`. Its output therefore advances through
`on_seal_publish`, bypassing `on_fragment_commit`. The latter installed
source-range coverage; the former published output metadata but did not
install coverage for upper inputs. Consequently scans visited both retained
inputs and the progressively materialized replacement, even where the
replacement already held the complete merge of all inputs.

## Change and invariants

`PublishCompactionSealLocked` publishes output metadata and one scan-only
source-to-output binding per upper merge input under the existing metadata
lock. The scan uses the destination's existing immutable published ranges;
it does not copy ranges or introduce per-key state. The already-supported
boundary/resumption logic reads an input again if a scan leaves covered
space. Chained transitions conservatively use the ordinary read path.

Point lookup routing does not consult this map. TRLMap structure, memory
geometry and transient bounds are unchanged. No input is freed early.
Closed output SSTs retain existing drain/fsync/publication ordering, and
scan leases retain the same immutable metadata and files. Both incoming and
outgoing bindings are removed at retirement; failed builds clear their
bindings. Recovery need not restore this optional optimization and falls
back conservatively to retained sources.

The production-helper regression checks one versus three page reads with
coverage enabled/disabled, exact results, boundary/gap handling, newer
versions, concurrent publication, conservative chains, point-routing
isolation and retirement/id reuse. The selected 15 CTests include ordinary
scan, coverage, pending recency, idle fold, run metadata, reader lifetime,
geometric/carry behavior and all three bottom/streaming crash-recovery gates.
All passed in 28.79s.

## Frozen candidate and execution

- Source baseline: `8007c24806270fbb39111ea91af0ef95650ea4ba` plus saved patch.
- Packet: `/mnt/nvme1/axiom-v33-seal-scan-engine.EkAfCOdw`.
- Binary SHA256: `8144bea9a152d895e7eac7c75df08a0361e2906b67ab90ef552ba1d1034ae1c1`.
- Patch SHA256: `eabe6f8d995c668ebea09184ba4a27a7fb3af3b23b7f2bab7ed66958168c9425`.
- Queue: `/mnt/nvme1/axiom-v33-seal-scan-e-queue.8aQQzqTy`.
- Controller: `axiom-ycsb-v33-seal-scan-e-controller-20260911T042832Z.service`.
- Gate: `/mnt/nvme1/axiom-v33-seal-scan-e-gate-t96-E.20260911T042855Z.YeCzAC`.
- Baseline: `/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-E.20260910T232109Z.JaXRJR`.

Same V32 E geometry/memory limits, no explicit data cache, 16 load clients,
96 workload clients, proactive folds enabled, XFS without online discard,
I/O scheduler off. Existing light 250ms monitoring and scan counters retained;
no perf/BPF capture or fio calibration. Both candidate stores retained.
Controller advances only after exact successful operation counts, zero
adapter/WAL errors, memory checks, successful profile and process exit.

## Remaining candidate, not yet implemented

Bucket-40 producer wall time is 41.97% scatter excluding measured lock wait
and 49.24% scatter-lock wait. Hash-domain append holds a mutex across a
synchronous 64KiB O_DIRECT journal pwrite, outside the I/O scheduler. These
are wall times containing I/O, not CPU consumption. After reducing redundant
scan work, compare the same existing timers. If the stall remains, examine
a bounded gate-funded handoff that retains disk fallback, per-domain order
and mutation progress capacity without introducing a global writer queue.
Do not claim the coverage fix alone resolves that separate dependency.

## V33 early result and V34 follow-up

V33's small gate completed successfully: load 100M in 26.0326s
(3.84134M/s), then 1M E transactions in 16.9157s (59,116.8/s), exit zero.
The fresh 2B candidate loaded in 660.348s (3.02871M/s). Source deferral
became active, but the large fold still showed 23.442 pages and 12.921 waves
per scan over 04:41:35–04:42:05. Device read await was about 308us and
device reads 1.662GiB/s; writes were only 0.0061GiB/s. This remained a
scan-work amplification problem despite the corrected coverage binding.

At 04:42:15 UTC, root bound a superseding stop decision to the exact V33
2B unit/main PID1980579 and status path; the guarded stop completed and both
runner/YCSB1980589 were confirmed absent. The controller subsequently
reported FAILED because the child was deliberately stopped, not because
the database reported an operational error. This is an incomplete candidate,
not a final E rate. Evidence and store are retained; no deletion occurred.

The next defect is in entry-page traversal: streaming snapshots intentionally
publish only closed fence chunks but copy bitmap bits for all sealed pages.
`LoadEntryPage` tested the bitmap before chunk membership, so a gap seek could
decode a partition's unpublished tail (up to a1024-page chunk) in many small
serial reads. The second patch validates published chunk membership before
accepting a new entry page and reuses that logic for initial batched reads.
A borrowed immutable chunk pointer avoids repeat binary searches while
advancing within the same chunk.

Continuation reads retain their existing wider readable extent. A separate
per-cursor flag prevents finishing a published record on an unpublished
continuation page from authorizing the next record on that page. A new
9000-byte-value regression compiled against the unchanged V33 core fails
on the intentionally distinct unpublished value at key1, as expected.
The separate page-count regression initially failed its fixture-layout
precondition and is being corrected before combined-build validation.

The aligned fixture was corrected to allow the format's trailing header-only
page24. Against the unchanged V33 core it then failed at the intended check:
9 pages decoded/read in8 waves, versus the required3 pages/2 waves.

V34 combines both changes. All17 selected tests passed with
`AXIOM_TRLMAP_VALIDATE=1` in29.13s, including both new regressions. Independent
review checked the immutable chunk-pointer lifetime, forward/backward seek
cache invalidation, deferred cursor resumption, legacy metadata and entry
versus continuation extents. No point-path, format or TRLMap changes.

Frozen V34 packet: `/mnt/nvme1/axiom-v34-seal-gap-engine.wJidSU7I`.
Binary SHA256: `a691679f7316aa06c4a81c77154b50d3384f23847a86ec4e7b9f7c2963b93e1b`.
Patch SHA256: `c00f1c13cb9ec4775c2c1c46deff00a3febaad5be6fbc626ebdcf4b8ab6b6f84`.
Queue: `/mnt/nvme1/axiom-v34-seal-scan-e-queue.VLZ35Oyy`.
Controller: `axiom-ycsb-v34-seal-gap-e-controller-20260911T044600Z.service`.
Gate: `/mnt/nvme1/axiom-v34-seal-scan-e-gate-t96-E.20260911T044618Z.ldr0E4`.
The gate-to-full controller launched04:46:18 UTC with unchanged configuration
and telemetry; full performance outcome is pending.

V34 gate passed exact operation/error/memory/profile/exit checks:100M load
in24.5788s (4.06855M/s),1M E in20.7741s (48,136.9/s), cleanup2.83798s.
This short mixed post-load gate was slower than V33's gate; it is a
correctness gate, not evidence of end-to-end performance improvement.

The V34 full run launched04:47:09 UTC:
`/mnt/nvme1/axiom-v34-seal-scan-e-2b-t96-E.20260911T044709Z.Gmccp2`.
Unit: `axiom-ycsb-range-e-v34-seal-scan-e-2b-t96-E-20260911T044709Z.service`.
Runner PID2018801, YCSB PID2018811, respective start ticks210095660/210095662.
At04:52:40 UTC:1.024165039B loaded in330s,3.10353M/s; no workload verdict
yet. Root continues monitoring at roughly50-second intervals using the
read-only `bench/summarize_scan_candidate.py` helper. No concurrent builds
or expensive profiling. V33's timestamped stop must never apply to V34.
