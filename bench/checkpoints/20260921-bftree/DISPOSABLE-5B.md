# Authorized snapshot-free, logged 5B A-F campaign (2026-09-21)

User explicitly approved omitting the final full snapshot after authorizing
removal of the retired Rocks F database. Do not ask for these decisions again.
Only Rocks F was removed from the older fixtures; its complete results and
metadata remain on root. About 3.02 TB is available on NVMe1.

Parent objective: fresh Bf-Tree 5B load for every A-F arm, 96 load and workload
clients, A/B/D/F 1B transactions, C 500M, E 200M. Same frozen shared YCSB
harness and row/workload profiles as existing controls. First tier is the
4 GiB native buffer with a 7.3 GiB whole-process RSS/HWM acceptance budget.
The broader 10.2 GiB tier remains subsequent work; no result is claimed yet.

Data remains native StdDirect/O_DIRECT. WAL remains native Std/buffered and
enabled, 32 KiB segments, 10 us native flush interval, default 50 us OS timer
slack. Native WAL implementation and write completion are unchanged. Kernel
WAL cache is measured separately, not charged against the process-RSS budget.
No MemoryMax/MemoryHigh limit is imposed. Leaf pages remain 16 KiB.

The adapter's explicit `bftree.snapshot_on_close=false` skips only the final
full CPR archive. Native snapshot support during operations is unchanged;
native destruction remains measured in cleanup and process HWM. This is a
disposable benchmark with no final clean-reopenable snapshot; native WAL
crash replay is still incomplete. Never claim durability equivalence from this.
The default snapshot-on-close behavior is retained for earlier tests/profiles.

Focused compiled gate root:
`/home/ubuntu/axiom-bftree-gate.20260921.xhkm_ixi`.
Unit `axiom-ycsb-native-calibration-bftree-gate-xhkm_ixi.service`, system scope.
Started 14:52:04Z, service PID 4193678 / ticks 41272576. Completed normally
14:52:26Z, all three native exits 0 / PASS: 1M CRUD/byte readback/scans with
snapshot, fresh-process byte-complete reopen, and another 1M CRUD/readback/scans
with the new no-final-snapshot close. That branch verified retained WAL,
absent snapshot, invalid-boolean rejection and shared-handle policy consistency.
No stop receipt exists. No new performance calibration/control was run.

Python tests: nine campaign/validator tests, three memory/configuration tests,
three exact-stop-helper tests pass. Full synthetic A-F log validation covers
actual transaction versus call counting (F has one read per transaction and
about one update per two transactions), all profiles, no-snapshot accounting,
and RSS rejection. Existing buffered-WAL pilot revalidates without changes.
Native source still differs only by the recorded five-line range-scan fix;
shared harness archive SHA256 is unchanged.

Detached runner: `campaign_bftree.py`. It freezes source, binaries, gate
evidence, workload properties, hashes, and per-arm identities on root. Only
the database/WAL payload is on NVMe1. Each arm is an independent tracked
system service with a 7-day safety deadline and no automatic retry. The
controller checks native RSS/HWM and swap each second, plus NVMe/root free
space. A boundary violation uses the exact status/unit/PID/time stop guard,
records an incomplete result, and halts the queue. The disk reserve is 64 GiB.
Final /usr/bin/time HWM must also pass; sampling is not represented as a
kernel-enforced hard RSS cap.

Before each successor, validate predecessor exit, whole result hashes, exact
operation counts, byte/I/O/backend evidence and absent owned processes. Only
the current campaign's exact verified data and WAL files may then be removed,
using a verified private directory descriptor and file identities. Retain all
root evidence and record each removal. Never touch earlier WT/Lean/Bf-Tree
fixtures or raw NVMe2. Failed/stopped payloads remain; final F payload remains.

No periodic checkpoints, WAL recycling patches, new controls or algorithmic
changes were introduced. The 5B run must establish actual scale behavior and
RSS/disk geometry; the earlier 100M results are not scored 5B evidence.

## Active detached campaign, started 15:01:35Z

Root: `/home/ubuntu/axiom-bftree-5b.20260921.pg7e3vdx`.
Controller unit `axiom-ycsb-native-calibration-bftree-sweep-pg7e3vdx.service`,
system scope; PID 883, start ticks 41329715. Its persistent controller launches
A -> B -> C -> D -> E -> F, each with a fresh 5B load. Internet/session loss
does not terminate this queue. `campaign-status.json` identifies the actual
active child and completed results; inspect it before acting on a later turn.

Current child at 15:03Z: A.
Result/status root: `/home/ubuntu/axiom-bftree-5b.20260921.pg7e3vdx/runs/A`.
Unit `axiom-ycsb-postload-native-bftree-a-5b-pg7e3vdx.service`, system scope.
Started 2026-09-21T15:01:35Z, service PID 894 / ticks 41329726;
native PID 902 / ticks 41329737; wrapper PID 901 / ticks 41329737.
Scratch: `/mnt/nvme1/axiom-bftree-5b-pg7e3vdx-A.nqy3ru6w/database`.
No stop request exists for controller or child; historical receipts authorize
no action here. Both services verified active, native MemoryMax=infinity.

At 80 seconds: 32,328,901 / 5B inserts, cumulative 404,111/s, last 60s
402,662/s. Native RSS/HWM 2,120,780 KiB (buffer still filling), no swap.
Live load descriptor validation PASS at 15:01:45Z: direct data, buffered WAL,
no database mappings. Latest sampled data-file cached residency is zero.
These are early provisional observations, not a completed 5B result.

Exact persistent build/source packet:
`/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ/build-disposable-5b-20260921`.
The campaign's own frozen source/binary/gate provenance is under its root;
do not edit the running frozen packet. Worktree checkpoints can be updated.

Read-only progress command:
`python3 /home/ubuntu/axiom-bftree-5b.20260921.pg7e3vdx/progress.py /home/ubuntu/axiom-bftree-5b.20260921.pg7e3vdx/runs/A`

Next: monitor the exact active arm, report genuine throughput/RSS progression,
and let the tracked controller validate and advance. If a guard or engine
failure halts the campaign, preserve its partial evidence, diagnose the
specific failure and continue the authorized parent task; never restart or
delete a failed arm implicitly. No 5B score or final memory tier is claimed.
