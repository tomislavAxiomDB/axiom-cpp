# Axiom operations guide

This guide covers the implemented administrative paths and their current limits.
See [the user guide](user_guide.md) for API ownership and visibility, and
[the active checkpoint](production/ACTIVE.md) for unfinished qualification.

## Preserve the effective configuration

Public opens persist checksummed `OPTIONS-N` files through `CURRENT_OPTIONS`.
`LoadOptions` reads the selected record without opening or changing the database.
Runtime callback implementations and clocks must still be supplied by the
application. Reopen rejects incompatible persisted compaction geometry, damaged
records and unsupported versions. The options record currently covers public
fields; it is not a full export of internal/environment policy.

Record the effective allocator, storage/device, memory, worker, cache,
routing/FPR and compaction settings with a deployment or benchmark. A dataset-size
or functionality change does not establish that changing those settings is safe
or comparable. Preserve a validated configuration unless an explicit change is
authorized. Correctness-fixture settings are separate from representative
benchmark settings.

The public memory budget funds the memtable pipeline; it is not a total RSS cap.
Routing, fences, pinned versions and other engine ownership contribute additional
memory. Report measured RSS/HWM and the individual components. The current
representative profile is recorded in
[snapshot_production_profile.json](../bench/workloads/snapshot_production_profile.json).

## Checkpoints and backups

`DB::CreateCheckpoint(destination)` captures all families into a new Directory
destination. The capture briefly excludes mutations, flushes accepted writes and
pins the committed physical run incarnations and matching controls. Reads can
continue; writes and compaction resume before copying/linking finishes. Directory
SSTs use hard links where supported; pool/raw and cross-filesystem sources use
bounded copying through the storage abstraction.

An incomplete destination retains `CHECKPOINT.pending` and refuses to open.
`Checkpoint::Verify` checks the sealed manifest, file lengths and checksums,
including rejecting unlisted files. Verify before opening a checkpoint for
writes: later changes legitimately make its sealed manifest stale. A completed
checkpoint can be used as an independent database. See
[checkpoint details](production/checkpoint.md).

`BackupEngine` uses a Directory repository. Each source has a persistent
`IDENTITY`; unchanged immutable files can be shared across backups. Controls are
private to each backup, and restores make private writable copies. Reuse reduces
copy/write volume, but verification still reads unchanged files. Do not infer
incremental read cost or representative backup throughput from shared objects.

Repository operations take a nonblocking repository-wide lock; competitors
return `Busy`. Backup IDs are monotonic. A backup is enumerated only after
publication, but an error after publication can leave it visible: enumerate
before retrying. `VerifyBackup` checks every file. Restore requires a nonexistent
destination outside the repository. An incomplete restore keeps its pending
marker. Use `DeleteBackup` and `GarbageCollect` for retention. Do not open the
repository as a writable database. See [backup details](production/backup.md).

The implemented Directory administration commands are:

```text
axiom-tool backup DB REPOSITORY
axiom-tool list-backups REPOSITORY
axiom-tool verify-backup REPOSITORY ID
axiom-tool restore REPOSITORY ID DESTINATION
axiom-tool checkpoint DB DESTINATION
axiom-tool verify CHECKPOINT
axiom-tool get DB KEY
axiom-tool put DB KEY VALUE
axiom-tool scan DB [PREFIX]
axiom-tool properties DB NAME
```

The tool loads persisted options. It does not infer missing options, instantiate
application operators, format a raw device, or overwrite a restore destination.
Dump/repair commands are not implemented.

## Monitoring and interpreting progress

`GetProperty("axiom.stats")` returns a cold JSON state sample;
`axiom.runs-per-tier` returns a JSON array. Statistics include routing bytes and
entries, duplicate routes, snapshots, point probes/page reads, scan work,
obsolete-file bytes and reclamation errors. Pool accounting, when present,
describes the shared mount; do not assign all shared-pool bytes to one database.
Routing bits per entry exclude fences and use entries after duplicate
adjustment. A migration changing during a memory walk can prevent a meaningful
single BPE result.

`GetProperty("axiom.read-service")` returns this database's cumulative physical
Get/scan device operation counts and service nanoseconds. Deltas measure service
for issued reads, including failed reads. Cache hits add no device operation;
these are not end-to-end request latency counters. The sample reads four atomic
counters. `GetIntProperty` also exposes transaction count, active locks/waiters
and compaction-filter refusals. Unknown properties return false.

Use cumulative and interval throughput together with CPU, physical I/O,
maintenance state and transaction latency. A compaction consuming the device can
reduce foreground throughput. A near-idle system with required work waiting for
a throttled owner indicates a dependency/admission problem rather than ordinary
device saturation. The engine's required-staging progress path promotes the exact
live migration owner which blocks required work, until it releases staging,
while preserving resource capacities and publication rules.

The full Logger/Statistics interfaces, Prometheus exporter, background-error
property and production error-state/resume handling remain unfinished. Existing
diagnostic output should not be described as a completed production logging
framework.

## Shutdown, storage exhaustion and recovery limits

Graceful `Close()` flushes accepted writes, joins admitted background owners and
completes the storage boundary. After the final memory flush, unfinished disk
compactions can stop at recovery-safe boundaries with durable source files and
committed fragments preserved. Close need not finish the entire compaction
cascade. Submitted I/O and route callbacks still drain before their buffers or
credits are released. Include Close, reopen and any repeated maintenance in
performance results. Successful close/reopen is covered by functionality tests;
the full crash/power-loss qualification remains deferred. Call `Close()`
explicitly to inspect its status.

The healthy cancellation policy remains under evaluation: the representative
active-close draft discarded unfinished compaction output that could be repeated
after reopen. See [the measured tradeoff](../bench/workloads/results/20261008-terminal-close.md)
before treating the shorter Close as a net performance gain.

Environmental I/O failures retain the ordinary blocking retry policy. For the
flush/compaction writer, route-journal and WAL flush-coverage retry paths, explicit
Close wakes the owning database's retries, joins its work and returns the first
storage error. It does not cancel another database sharing the I/O workers.
Repeated Close retains that error; subsequent operations are rejected. This is
terminal failure handling, not a universal I/O deadline. General production
background-error/resume handling, `CancelAllBackgroundWork`, `Resume` and WAL's
remaining error hardening remain unfinished. WAL write/sync failures are sticky
and cannot produce a successful synchronous acknowledgement.

Failed close preserves unpublished WAL records. Recovery validates retained logs
against a durable, checksummed flush-coverage boundary before deleting any of
them. Complete version-3 frames above that boundary are replayed with their
original sequence identities, including when WAL is disabled for the new Open.
Recovery flushes the replayed data and persists coverage before retiring its
logs. An uncovered legacy log still returns `NotSupported`.

Only the newest numerically numbered WAL may have its damaged terminal suffix
truncated. Recovery validates every log and other startup metadata first, then
syncs the truncation before replay. A later recognizable frame, damage in an
older WAL, a corrupt file header, or invalid checksummed operations returns
`Corruption`; failed validation does not truncate or retire any log. Preserve
those files for diagnosis. There is no skip-corrupted-records recovery mode.

Plan transient free space for overlapping input/output files and reader pins.
Steady database size alone does not bound compaction peak usage. In a shared
pool, include every retained database and pinned retired extent. Representative
run admission receipts record their estimate and measured free space; an
estimate from one run must not become a hardcoded engine capacity.

Preserve metadata, witnesses, manifests and logs after a failed run. Do not treat
an incomplete destination as committed, discard a live input to make space, or
reinterpret a plain-key database through the public family format. General
repair, upgrade/downgrade and full corruption recovery procedures remain part of
the deferred hardening. The current code does not establish a production minor
version compatibility guarantee.

## Representative benchmark lifecycle

Keep original data and evidence separate from disposable run namespaces. The
repository's tracked runner freezes source/profile provenance and validates
effective configuration before execution. Benchmark and storage-administration
work is serialized by `/mnt/nvme1/.axiom-benchmark.lock`. Raw-device permissions
must be restored after the owned native process drains.

A stop request binds the exact service status, unit, main PID and request UTC
timestamp. Use `bench/stop_tracked_ycsb_run.sh`; do not carry an old stop request
across a replacement launch. A status question is not a stop request.

Report successful aggregate system throughput first, then attempts/conflicts,
per-type latency and useful work, interval curves, memory/I/O, maintenance and
close/reopen. The sustained mixed protocol keeps the 10-minute warmup and
30-minute measurement, including poor intervals, with the same callers and no
intervening reset/flush. A stopped diagnostic run or a completed single engine
arm is not a completed matching comparison. See
[the workload protocol](../bench/workloads/README.md).
