# Validated KV CPU changes — 2026-11-09

Foreground reads allocated route vectors, copied competing memtable values, and
entered the file-descriptor cache even though immutable metadata already owned
the physical files. This change keeps common routing results inline, copies only
the winning memory value, and opens published SST handles before metadata becomes
visible. Reads borrow those handles from their existing metadata lease. Scan I/O
preparation builds one list containing only requests that reach the device.

The accumulated validated work also preserves balanced young-run fold eligibility,
skips already-resolved version groups, reuses scan cursor storage, uses a custom
scan merge heap, and avoids repeated preparation in compaction route cohorts.
Snapshot visibility, exact routing multiplicity, failed-publication ownership,
I/O completion drain, physical retirement and memory limits remain covered by tests.

## Recorded comparison

Both arms use 5B loaded records, 96 mixed clients, the original 1x memtable/pipeline
budget, rolling-bottom off, 512 KiB RAID0 over both local NVMes and a 2 TiB logical
raw pool. Allocator, routing/FPR, cache, worker and I/O-pressure settings are
unchanged. Exact configuration/environment/commands are in each arm's plan.
Both complete physical members were discarded between independent lifecycles.
Logs, binaries and reports reside on EBS or temporary build storage.

The control completed 1,290,948,086 operations in 1,800.006098 measured seconds:
717,190.951 ops/s, with 7,816,220 KiB peak mixed RSS. Final reopen passed.
The candidate load passed in 1,191.367 seconds versus 1,231.592 seconds (-3.27%);
load CPU fell 1.99%, while peak load RSS rose 0.38%.
At 838 measured seconds the candidate averaged 740,912 ops/s versus 667,340 for
the control at the same time (+11.02%). Candidate peak mixed RSS was 7,905,936 KiB
(+1.15% versus the control's peak). The attached interim result is a later sample.
**The candidate's 30-minute measurement and final reopen were still running when
this snapshot was committed; this is not final throughput acceptance.**
The initial merge timing differed between arms. Final review must include the
complete measurement, CPU per operation, phase mix, resource bounds and cleanup.

## Validation and reproduction

The focused checks passed before the candidate benchmark: inline route allocation
and spill/unwind; routing visibility/lazy widening; physical-file lifetime on
native and raw storage; point and scan owner release; record corruption and
transport failures; invariant failure ownership; completion identity/drain;
snapshots and sequence ordering; metadata-publication failure/reopen; scan sessions,
bounds, mixed cache waves, and reads while the old descriptor-cache mutex is held.
Earlier scan heap, version-group, scan-coverage and route-cohort gates also passed.

`tested-source-files.json` records exact SHA256s of the candidate sources/tests.
The saved build scripts and command files reproduce the frozen O3 build on this
machine from preserved inputs under `/tmp/axiom-cpu-repair-20261109/inputs`.
They intentionally require the prior benchmark to be complete and refuse an
existing candidate directory; they are recorded tools, not a portable installer.
Use the repository CMake test targets for a normal fresh checkout/build.
The sealed execution bundles, device-clear receipts, complete logs and captures
are retained under `/mnt/axiom-artifacts/cpu-repair-20261109/` in the two named arms.
The analysis scripts calculate CPU per operation with capture windows excluded
and report device layers separately. Do not compile or process profiles during
a representative run.

## Next work

The user authorized committing these validated changes while measurement continues,
then prioritizing substantially faster ingestion. Preserve the I/O-pressure
scheduler and improve CPU work, lock duration and overlap of independent work.
The packed-routing-count experiment is separate, unbuilt and untested at this
snapshot; its implementation is deliberately absent from this commit.
