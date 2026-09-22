# Splinter 5B A--F, 5 GiB unified pool, 96 clients

The user authorized this new full sweep on 2026-09-20, explicitly **after the
current 6 GiB campaign completes F**. Parent acceptance includes both that
unfinished campaign and this new sweep. Do not stop, alter, overlap, or restart
the existing E/F. Do not reuse its old cancellation request.

## Fixed experiment

The only engine-setting change from the qualified 6 GiB run is the unified
cache: **5120 MiB = 5,368,709,120 bytes** instead of 6144 MiB. Keep the exact
128-slot executable and library; there are no engine or shared harness edits.
This is not a total-RSS cap, and not a data-only microcache.

Fresh 5B records per A/B/C/D/E/F. A/B/D/F have 1B transactions, C has 500M,
E has 200M. F scores transactions, not its approximately 1.5B engine calls.
Workload clients 96; load clients 20. Normal/memtable workers: load 32/2,
run 16/2 except C 4/2. Keep 1128 GiB arena, 192 MiB memtable, 4352 MiB checkpoint,
4 KiB pages, 128 KiB extents, fanout 8, I/O depth 256, filter hash bits 26,
direct I/O and logging on, scan prefetch off. Same keys, values, distributions,
scan lengths and stock separately timed load/run close/reopen.

Compare full-load throughput, full-workload throughput, latency, cleanup and
whole-process peak RSS/HWM against the existing 6 GiB Splinter A--F and the
existing Axiom/Rocks results. Include transition time in Splinter total phases.
Disclose 20 versus 16 load clients and unified-pool versus 64 KiB data-cache
plus separate metadata differences. No new competitor controls.

## Queue and lifecycle

queue_sweep.py freezes this tooling and the unchanged runtime helpers on root EBS,
binds the exact current 6 GiB controller PID/start ticks/unit and input hashes,
and waits without launching a database or touching raw storage. It will only
prepare the new campaign after that controller is COMPLETE and inactive,
with B--F validated. The new controller rechecks completed 6 GiB A--F, all
result hashes, exact F process identities, restored ownership, and absent PIDs.

After the predecessor has finished, six correctness-only checks use 1M loads
and 100K transactions at the real 5 GiB/resource/thread settings, under the
benchmark lock on private NVMe files. They are not scored performance pilots.
No qualification runs concurrently with the current campaign.

Then the detached new controller runs A--F serially. Each fresh raw reuse
requires its exact validated inactive predecessor, no competing process,
benchmark lock, device serial/size/unmounted/no-open-user/no-inflight checks,
and root:disk 0660 before the guarded 1128 GiB discard. Restore ownership at
completion and ExecStopPost. Inputs, exact commands/PIDs, logs, telemetry,
summaries, source archives and comparisons stay on root EBS.

Any failure halts without automatic retry, cache increase, reduced counts,
parameter changes, or destructive cleanup of evidence. A failure at 5 GiB is
an experimental result, not permission to change other settings. The final F
raw synthetic payload remains until another authorized reuse.

STOP_AFTER_CURRENT prevents new children without signalling a running one.
Actual stops require a new request bound to that exact run and the existing
stop_tracked_ycsb_run.sh safeguard.

## Checks and launch

Run test_gates.py and test_queue.py (no database/device access), bash -n
runner.sh, and Python compilation checks. Stage queue_sweep.py --prepare into a new
empty /home/ubuntu/axiom-splinter-5g-queue.20260920.XXXXXXXX directory.
Launch its recorded systemd user queue unit; it will qualify and launch the
separate recorded campaign unit after the prerequisite completes.

Read queue-status.json, then campaign-status.json, across connection resets.
Continue monitoring through all six verified full-scale outcomes. Do not
declare completion merely because staging or qualification passed. No commit
or push is authorized.
