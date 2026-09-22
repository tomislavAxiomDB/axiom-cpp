# Remaining 5B prerequisite: scratch space, 2026-09-21 14:37Z

Superseded at 15:01Z: user approved omitting the final snapshot while retaining
WAL. See [DISPOSABLE-5B.md](DISPOSABLE-5B.md) for the prepared full 5B runner,
completed close-policy tests and RSS/disk safeguards. No further snapshot or
Rocks F cleanup decision is pending. Other old fixtures remain untouched.

## Latest: Rocks F payload removed with explicit authorization, 14:44Z

The user explicitly authorized removing Rocks F. Only
`/mnt/nvme1/axiom-5b-af64-data.rocks-F.hGE2ythu/db` was permanently removed,
after exact identity/terminal-state/no-open-process checks. The parent
owner.env and all root results, metadata, logs and source are preserved;
completed-result checksums passed both before and after deletion. Receipt:
`/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm/runs/rocks-F.hGE2ythu/SCRATCH-DELETION.md`.

Current NVMe1 free: **3,019,639,328,768 bytes (3.02 TB)**. No other fixture
was removed. No benchmark is active and no snapshot/WAL policy was changed.

The 3.2-3.6 TB estimate is NOT an intrinsic 5B database requirement: it
includes the adapter's explicit final full CPR snapshot. The buffered pilot
projects to about 0.806 TB data + 1.536 TB WAL + 0.992 TB final snapshot for
5B/A, or 3.334 TB total. Omitting that final snapshot gives about 2.341 TB
for A by the same extrapolation, not a guaranteed bound at 5B. Snapshotting
is an adapter cleanup choice used to retain a clean-reopenable fixture; it
is not required to execute the workload. Omitting it must be disclosed as
discarding that final checkpoint, while keeping logging ON and data direct.
Latest user instruction explicitly covered Rocks F deletion; do not silently
extend it to other fixtures, disable logging or claim completed 5B results.

Correction to earlier inventory: frozen workload F is 50% plain reads and
50% read-modify-write transactions, not one update per transaction. The
completed Rocks F summary verifies 1B reads and 499,976,834 updates. Use
the actual unchanged harness proportions when projecting WAL space.

## Historical pre-deletion inventory (14:37Z)

Parent: fresh logged Bf-Tree 5B A-F, original operation counts and 96 workload
clients, process-RSS budget. Buffered native Std WAL + StdDirect data is
already authorized and passed the 100M/10M-A pilot. Do not rerun the pilot
or reintroduce a whole-service RAM cap. No benchmark is active.

Read-only inventory: NVMe1 has 2,226,509,078,528 bytes free. Recorded planning
envelope including retained WAL and final snapshot is about 3.2-3.6 TB;
this is an estimate, not a measured 5B upper bound. A-F have different write
counts. A future runner needs disk-headroom
checks throughout and must not assume the pilot guarantees 5B capacity/RSS.

Largest identified retired payloads (authorization/status superseded above):

| Scratch parent | Allocated bytes | Durable evidence |
|---|---:|---|
| `/mnt/nvme1/axiom-5b-af64-data.rocks-F.hGE2ythu` | 793,127,329,792 | `/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm/runs/rocks-F.hGE2ythu` |
| `/mnt/nvme1/axiom-native-pilot.54fQAzHU` | 193,142,665,216 | `/home/ubuntu/axiom-native-calibration.20260921.Jr3uUTlc` |
| `/mnt/nvme1/axiom-bftree-pilot.1djb2_35` | 65,652,387,840 | `/home/ubuntu/axiom-bftree-pilot.20260921.k1wgm7mx` |
| `/mnt/nvme1/axiom-bftree-pilot.8uq91zwx` | 62,995,423,232 | `/home/ubuntu/axiom-bftree-pilot.20260921.k5gd2r8i` |
| `/mnt/nvme1/axiom-bftree-pilot.9x33r9fy` | 65,274,703,872 | `/home/ubuntu/axiom-bftree-pilot.20260921.xnzc3_yr` |
| `/mnt/nvme1/axiom-bftree-pilot.pf20iwt0` | 18,343,305,216 | `/home/ubuntu/axiom-bftree-pilot.20260921.i5hhszjc` |

All retired native-pilot parents together occupy 284,080,828,416 bytes; all
Bf-Tree gate/pilot/trial parents together occupy 237,116,325,888 bytes. With
the retired Rocks F payload, these total 1,314,324,484,096 bytes. Reclaiming
all would leave approximately 3.54 TB free, still not a guarantee against
the upper planning estimate. Do not promise sufficient capacity prematurely.

Rocks F has root summary, completed-result hashes, metadata archive, timing,
RSS and I/O telemetry. The old WT log-heavy pilot's exact 06:35:32Z stop
receipt, STOPPED-RESULT.md and terminal status are on root. Completed Bf-Tree
pilots have validation, hashes and measurements on root; the wrong-budget
diagnostic has its own consumed 14:30:25Z receipt. A historical stop receipt
does not authorize deleting any fixture or stopping a replacement.

Next executable action requires user direction: permission to reclaim the
retired synthetic database payloads while retaining source, logs, evidence
and build packets, or additional scratch capacity. Before any authorized
cleanup, resolve exact leaf payload paths, verify owner/result identity,
terminal service state and absent processes, and preserve metadata on root.
Never run a destructive command against a workspace root, unresolved glob,
NVMe mount root or raw NVMe2. No cleanup has occurred in this turn.

After capacity is resolved, prepare and run the fresh detached 5B A-F runner
with RSS/HWM acceptance and direct-data checks. Keep buffered WAL cache as
supplemental accounting, logging ON, the existing gates/build, and original
workload counts. Stop on operation errors/bounds failure; no automatic retries
or new Axiom/Rocks control runs. Parent task is not complete.
