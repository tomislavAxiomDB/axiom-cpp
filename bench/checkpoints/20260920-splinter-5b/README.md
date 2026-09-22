# Splinter 5B A rerun, 96 workload clients, 2026-09-20

Parent objective was Splinter A--F at 5B. User corrected the workload client
count to 96, then explicitly cancelled the active legacy B and the old queue.
**This replacement runs A only; no B--F launches are queued.** Compare with
the existing latest Axiom and Rocks A results. User requested the tightest
settings manageable. No new Axiom/Rocks controls, engine optimization, commit,
or push is authorized. The initial configuration is the smallest existing
successful 5B load configuration, **not a proven minimum or a proven A--F floor**.

## Fixed initial run plan

Fresh 5B load and 1B A transactions. The validator also supports the original
counts (B/D/F 1B, C 500M, E 200M), but those are not queued. Identical
logical 8-byte hashed binary keys and 120-byte values; Zipfian except latest D;
E 95% scans/5% inserts, uniform scan lengths 1..100; F counts transactions,
not its approximately 1.5B database calls. No smaller scored pilots.

Reuse the checksum-verified qualified Splinter 128-slot binary and library:
`382e176cd5192a27bcaa2a44db7c095da3b234d3951d81051818be44b335095f`
and `f78eafea0a8fa8925b62d577f750e2d2a20217f494d72f74673ee3272d7c0cfe`.
6 GiB unified pool, 1128 GiB declared arena, 192 MiB memtable, 4352 MiB
checkpoint threshold, logging and direct I/O enabled, 4 KiB pages, 128 KiB
extents, fanout 8, queue depth 256, 26-bit filter hashes, scan prefetch off.
20 load clients/32 normal/2 memtable workers; A runs 96/16/2. With two reserved
coordinator slots, 116 slots fit the existing 128-slot build. The original
40-client A is retained as non-client-matched legacy evidence.
No artificial cgroup memory cap or host tuning; measure actual RSS.

Splinter has no separate 64 KiB data-cache setting: data, indexes, write working
pages and compaction share this mandatory pool. Do not claim cache parity with
Axiom/Rocks (16/96 clients, 64 KiB data cache plus metadata). Workload clients now
match at 96; load clients still differ (20 versus 16).
The shared workload, generators, measurement and operation paths match the
current harness. The inherited three core-file differences only add pre-open
configuration validation and a post-load pre-run hook. Splinter uses the latter
to close/reopen for the new background worker split; include this separately
timed transition in end-to-end totals, never hide it in a workload-only claim.
No new shared harness or engine changes are made for this campaign.

## Evidence and decisions

Earlier 5B raw load with exactly this pool/arena passed in 1419.46s at 3.52247M
records/s, no OOM. Evidence:
`/mnt/nvme1/axiom-splinter-cache6144-raw1128-fresh-nvme2-5b-load-l20n32.20260914T225526Z.Q4ZRj9`.
That load did not establish workload-phase stability. Smaller historical pools
have wedged in cache allocation/read-lock paths; a successful small smoke test
cannot establish the 5B floor. Preserve any failure, identify the blocking
resource before changing settings, and obtain any newly necessary stop authority
for the exact active unit. Never automatically enlarge the pool or mark a
partial/hung run as a completed throughput result.

The prior raw run used a bounded device-mapper view. This campaign uses the same
raw NVMe directly, with the identical 1128 GiB declared allocator arena; source
inspection confirms the allocator sizes/maps from this declaration and the
block I/O layer does not resize it from the physical device. This avoids creating
a persistent device mapping, without enlarging the allocation or memory budget.

## Lifecycle and preservation

Stage inputs, source archive, logs, exact process identities, 250ms CPU/I/O/RSS,
1s iostat, final summaries and comparisons on the persistent root filesystem.
Only synthetic raw database bytes are disposable. Each child holds the existing
benchmark lock, checks serial AWS648C7147E0B6DA632, size, no mount/holders/users/
inflight I/O, and exact predecessor plus hashes. The sole predecessor is legacy
B, stopped by the user's 16:51:12Z request, service PID 3891389, YCSB PID 3891532.
Its exit 143 is an intentional cancellation, never a scored result. Require the
stop receipt, exact identities, inactive child/controller, restored permissions,
and archived partial-result hashes before reuse. New A retains full success
gates. Discard only the 1128 GiB Splinter arena, not 2 TiB.
Rest 60 seconds outside measurement; no prewrite or interphase
trim/warmup. Restore root:disk 0660 after completion and in ExecStopPost.
No unrelated NVMe files are deleted. Final A payload remains until explicitly
reused by an authorized subsequent run.

Controller is a one-shot detached serial queue; fails closed on missing/failed
validation, identity or hashes. No restart, implicit retry, or automatic stop.
STOP_AFTER_CURRENT prevents new launches. For an explicit stop use the existing
copied stop_tracked_ycsb_run.sh with exact child status/unit/PID/request UTC;
an old stop request never transfers to another child. Monitoring a side question
does not end the parent task. Report final throughput, read/scan latency, RSS,
CPU/I/O, transition/cleanup and the cache/thread/storage differences.

Tests: `python3 test_gates.py`; `bash -n runner.sh`; inherited frozen library
correctness artifacts and `python3 qualify.py`: fresh correctness-only 1M load /
100K A transactions at the actual production pool/arena/thread
settings, private regular files on NVMe, logs on root. These are not scored
performance pilots or evidence of a 5B cache floor. `controller.py
--prepare /home/ubuntu/axiom-splinter-96-tight-5b.20260920.XXXXXXXX` stages into an
existing empty mktemp directory. Frozen controller `--check` is read-only.
Launch it under the exact campaign.json unit with systemd-run --user; it launches
each child only after completion of its exact predecessor.
