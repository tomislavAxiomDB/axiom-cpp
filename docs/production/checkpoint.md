# Checkpoints

Status: gate121 passed on 2026-10-06 and checkpoint regressions passed in gate122
on 2026-10-07. These changes are absent from the frozen billion-key comparison.

`DB::CreateCheckpoint(directory, info)` captures all column families into a new
directory. It briefly excludes mutations, flushes accepted writes, waits for
already claimed compactions, and captures immutable physical file leases plus
the matching registries, committed run identities and routing layout. Reads can
continue. Writes and compactions resume before files are linked or copied.

Directory files use hard links where supported. Pool/raw files and links crossing
filesystems use bounded copying through the storage abstraction. Control files
and run metadata are copied, so later source changes cannot alter them. Captured
metadata leases retain the exact SST and witness incarnations until copying
finishes; they do not reserve recycled routing ids. Closing the source during
copying must preserve those file lifetimes.

This implementation flushes before capture rather than depending on replay of a
WAL tail. It preserves persisted TTL timestamps and merge/operator registrations.
Opening a checkpoint still requires any operators that its registry requires.
The initial API exposes a Directory destination; an explicitly mounted pool
destination uses the existing storage abstraction.

An incomplete destination contains `CHECKPOINT.pending` and refuses to open.
Only after all files and checksums are available does a synced manifest replace
that marker. `Checkpoint::Verify(directory)` checks the sealed manifest, rejects
unlisted files, and verifies each file's length and checksum. Verify before
opening the checkpoint for writes: subsequent ordinary database changes make the
sealed manifest stale. Source and destination should otherwise be treated as
independent writable databases after the copy completes.

Passing tests cover empty databases, current data with historical snapshots,
point/range deletions, column families, hard links, private pool copies, writes
and compaction while copying is paused, source close during copying, TTL, a
WAL-enabled source, injected errors, corrupt manifests/control files, extra
files, and process exits immediately before/after publication. Process-exit
coverage does not establish a power-loss qualification, which remains deferred
with M1/M2.
