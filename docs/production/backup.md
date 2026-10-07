# Incremental backups

`BackupEngine::Open(repository)` creates or opens a Directory repository.
`CreateNewBackup(db)` uses the checkpoint capture gate: accepted writes are
flushed, committed physical run incarnations and matching controls are pinned,
then source writes and compaction resume before copying begins. Each public DB
has a persisted random 128-bit `IDENTITY`; checkpoint and restore preserve it.

Immutable SST and witness objects are addressed by database identity, physical
filename (including file number), byte length and checksum. New objects are
private copies, synced before publication. Unchanged objects are checksum
verified and hard-linked into subsequent backups. Controls and run metadata are
private to each backup. This saves copy/write volume and repository space, but
still reads unchanged data to calculate and verify checksums; no incremental
read-volume or backup performance claim is made.

A repository-wide nonblocking file lock serializes operations across threads,
instances and processes. Competing calls return `Busy`. A synced sequence record
reserves IDs before copying, and deleted IDs are never recycled. A backup becomes
visible under `backups/ID` only after its sealed manifest is durable. Failed
pre-publication work cannot appear in enumeration. An error after rename may
have published the backup; enumerate before retrying.

`VerifyBackup` checks the manifest and every file. `RestoreDBFromBackup` requires
a nonexistent destination outside the repository, copies and verifies all files,
and seals the destination only after success. Restores never share writable
inodes with backups. A failed restore retains `CHECKPOINT.pending` and refuses
to open. `DeleteBackup` removes a published backup; `GarbageCollect` validates
all remaining manifests before reclaiming unused objects and abandoned work.

Repositories must not be opened as writable databases or modified externally.
Use restore to obtain a writable database. Checksums detect accidental damage;
they are not authentication against malicious repository edits. A single damaged
shared object can affect several backups and is reported by verification.

Gate122 passed backup/checkpoint tests on both routing modes on 2026-10-07:
`/mnt/nvme1/axiom-semantic-ops-gate122.20261007.tmqnrq0y` (4/4, 7.53 seconds).
Coverage includes directory and private pool sources, incremental sharing,
restored values after point/range deletes, private restore writes, concurrent
source mutation/compaction/close, repository exclusion, monotonic IDs, retention,
corruption, failed publication and process exits at publication boundaries.
These bounded fixtures do not establish representative backup throughput or
power-loss qualification.

Gate130 also passed the current backup/checkpoint tests on both routing paths,
including rejecting a DB/checkpoint as a backup repository before creating a
lock file. Packet: `/mnt/nvme1/axiom-semantic-ops-gate130.20261007.bvmqkx75`.
