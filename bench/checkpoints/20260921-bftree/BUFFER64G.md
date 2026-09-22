# Bf-Tree 64 GiB replacement, 2026-09-21

## FINAL: completed normally00:07:55Z, full authorized validation PASS00:07:58Z

5B load6461.85s =773,773 inserts/s. 1B A972.616s =1,028,160txn/s.
Normal native cleanup1074.08s (17m54s), whole-process HWM73,915,232KiB
(70.490GiB), zero missing/failed operations. Full frozen validated result:
`/home/ubuntu/axiom-bftree-5b.20260921.cvdblfnf/rss80-result/WORKLOAD-VALIDATION.json`.
completed-results.sha256 verified PASS. Original frozen worker's FAILED
state is solely its superseded67.3GiB RSS check; native exited0 and the full
80GiB validator passed. Do not label as an engine failure or partial result.

User asked to kill cleanup; first tool observation00:08:38Z found it ALREADY
finished. NO stop/kill was issued. Non-executed request receipt in original
arm STOP-REQUEST-20260922T000838Z-NOT-EXECUTED.md; stop authority cannot carry
to Axiom. User notified. Conditional1-2hour cleanup scale estimate assumed
far more disk-only pages than were actually reread; actual17m54 supersedes it.
Do not preserve that conditional estimate as a measured result.

Successor USER queue o50rm_7z/PID187101 is active; Axiom WAL-off5B/1B-A has
launched, service189509/ticks44609312, native189712/ticks44616124,
root `/home/ubuntu/axiom-wal-off-A-5b.20260921.iqbcm8b3`. Continuous monitoring
of this parent comparison remains requested. Next Rocks then Splinter6GiB.
Current and old mgp3eryx disposable DB retirement still UNAPPROVED, not implied
by the cleanup-only stop request. All payloads retained. Current handoff in
WAL-OFF-CAMPAIGN.md top. No native-capacity/teardown change approved or made.

### 2026-09-22 00:08Z: cleanup stop proposed, NOT authorized yet

User asked how long cleanup takes. At00:07:18Z:1037.4s since close,
145.81GiB host reads,146MiB/s recent. Explained conditional1-2hour total
scale if700GiB-1TiB cold leaves must be reread, NOT measured remaining ETA.
Two brief read-only GDB attachments (~0.09s combined tool wall time, exact
inferior-pause overhead not separately measured) confirmed native Drop ->
dealloc_self assertion -> load_base_page -> io_uring read/wait. Both detached;
cleanup timing includes that instrumentation. Optimized frame has no locals/
arguments, so remaining node count is unavailable from that check. This
supersedes the earlier no-debugger observation, not load/A timing.

Asked ordinary chat whether to stop ONLY cleanup, retain completed phase
rates, explicitly mark interrupted cleanup/not a full validated BF result,
and proceed to Axiom. NO reply/stop request yet. If approved, bind NEW request
UTC to exact arm tracked status/unit/service134604/ticks43756866 and native
134612/ticks43756876; use tracked stop helper, never a bare systemctl stop.
Current queue o50rm_7z requires full BF validation and must halt on this stop;
it cannot silently accept incomplete cleanup. An explicitly approved
stopped-predecessor successor requires a NEW identity-bound queue/receipt.
Older two-file disk-retirement question also remains UNAPPROVED; a yes to
the newer cleanup-stop question does not by itself authorize deleting files.

## 2026-09-22 00:03Z parent ordering and active successor

User now requests WAL-off Axiom -> Rocks -> Splinter5B/1B-A next, superseding
the immediate paper-ratio Bf-Tree ordering below. New detached USER queue
`/home/ubuntu/axiom-wal-off-followups.20260921.o50rm_7z`, unit
`axiom-ycsb-wal-off-followups-20260921-o50rm-7z.service`, PID187101/ticks44571736,
started00:01:55Z. It waits for this exact native run AND the full authorized
headroom validation, then serially runs the existing settings with WAL OFF.
36 tooling tests PASS. User explicitly renewed ongoing monitoring/reporting.
No stop/native change/deletion. Proposed exact two-file retirement for Rocks
space still UNAPPROVED; see current WAL-OFF-CAMPAIGN.md top for targets.
At00:02:49Z cleanup~12m49s,107.94GiB host reads since23:50:01Z close marker,
143.3MiB/s recent, one thread, native134612, guard/finalizer unchanged.

## 23:54Z CURRENT PHASE: workload A complete, native cleanup still running

Exactly 1B A transactions completed 23:50:01Z in972.616s, reported
1,028,160 txn/s. Counts499,982,101 reads /500,017,899 updates. This is the
workload-phase result, not a fully validated whole run yet. Best recorded
60s window690-750s:1,254,562.25 txn/s; best10s720-730s:1,313,621.1/s.
Late-window rates around1.2M/s are observed performance, NOT an architectural
ceiling. Initial1.2-1.4M late-rate forecast was trend-based, not a capacity
model. Matched100M workload intervals100-200M vs500-600M improved from
883,629 to1,171,748 txn/s; host readB/txn3223.16->2633.29, writeB/txn
534.27->373.51, CPUus/txn6.928->5.861. Nearest-sample/heartbeat interpolation,
host-device counters, no I/O-time/await/queue-depth saturation inference.

Cleanup began23:50:01Z; at23:53:04Z still native134612, one thread,
~145MiB/s host reads, essentially no writes, RSS66.83GiB and sampled
VmHWM73,915,232KiB (~70.49GiB). Guard80GiB active, finalizer awaiting exit.
Kernel stack read shows io_cqring_wait; no debugger pause/profile was used.
Source explanation: BfTree::drop (tree.rs:78) uses BfsVisitor::new_all_nodes
and invokes LeafEntryXLocked::dealloc_self (mini_page_op.rs:450). Base-only
leaf branch executes assert!(self.load_base_page(offset).next_level.is_null())
before deallocating the offset. load_base_page reads the full page through
the VFS (same file:388). Thus native destructor serially rereads disk-only
leaves for a release-build assertion; snapshot and WAL are OFF. This is
not ongoing workload A, a checkpoint, or proof of a stuck database.
At145MiB/s each100GiB reread costs~12min, but remaining cold-page count is
not measured, so do NOT state that as an ETA. Preserve normal cleanup;
no native teardown patch/skip/stop is authorized by the user's question.
Pinned source under/mnt/nvme1/axiom-bftree-build.jFlyw8dI/bf-tree/src.

## 23:34Z CURRENT PHASE: full load complete, workload A running

Load finished 2026-09-21T23:33:48Z: exactly 5,000,000,000 inserts,
6461.85 seconds, reported 773,773 inserts/s. Startup fallocate remains
included. At workload A 40 seconds: 25,761,986/1B transactions, 644,050/s
cumulative, 726,422/s latest10s; sampled VmHWM 72,331,808 KiB (68.98 GiB).
Same native PID134612/arm134604. No full-run result yet: continue through
1B A, normal cleanup and the separate authorized80GiB postprocessor.
Original67.3GiB post-exit rejection remains expected; see below.

User's repeated WT/Lean preallocation question answered read-only. Important
qualification: Lean's77.97% completion-poll CPU measures how it waited, not
why the underlying I/O was slow. Physical preallocation/prewriting could
shorten those waits; the profile does NOT exclude a substantial improvement.
Sparse presizing alone was already used. Neither engine was restarted or
modified, and no native-capacity modification was approved by that question.

## 22:21Z CURRENT WATCHDOG: authorized 80 GiB RSS ceiling

22:56Z update: passed4B, now4,023,440,318/5B at4230s,951,168/s cumulative,
487,517/s last60s,RSS/HWM67.53GiB. Native134612,arm134604,guard145958 and
postprocessor147309 unchanged/active. Still load;1B workload A follows.
Do not end monitoring on a provisional update. No native errors/swap.

22:50Z live checkpoint:3,825,676,553/5B at3850s,993,682/s cumulative,
518,372/s last60s. Native RSS/HWM70,572,412KiB (~67.303GiB), now ABOVE the
superseded67.3GiB ceiling. Same native/arm/guard/finalizer identities; the80GiB
guard remains RUNNING, no swap/errors. This makes the separate authorized
postprocessor important: the frozen original worker will likely reject its
old cap ONLY AFTER native load/A/cleanup completes. Do not misreport that
known policy-only post-exit rejection as a database failure, or stop/restart.
User explicitly renewed continuous monitoring after a turn interruption.

User explicitly approved more watchdog headroom; first tool observation
2026-09-21T22:17:24Z. Native buffer stays 64 GiB. Total RSS safety ceiling
is now 80 GiB, NOT a claim that this much memory is used. All benchmark
inputs, native PID 134612/ticks43756876, arm service 134604/ticks43756866,
binary, timing and database are unchanged; NO native restart or deletion.

New SYSTEM watchdog unit:
`axiom-ycsb-native-calibration-bftree-watch80-cvdblfnf.service`,
PID145958/ticks43965806, ready 22:20:56Z. Its LIVE status is
`/home/ubuntu/axiom-bftree-5b.20260921.cvdblfnf/watchdog80g/campaign-status.json`.
Use that path for guard observations, NOT the old root campaign-status.json.
Root/watchdog80g also retains authorization.json, READY.json, HANDOFF.json,
frozen Python guard sources and watchdog-inputs.sha256. Original root and
arm input hashes still PASS. 18 controller/headroom tests PASS.

Old controller134597 was stopped at22:21:29Z ONLY AFTER the new watchdog
was active. Used exact tracked stop helper and22:17:24Z authorization;
verified separate cgroups/no stop dependencies and native PID alive before
and after. Old root controller status is now HISTORICAL/stale, not a stopped
benchmark. The 80 GiB guard retains swap, disk/root, observer and original
seven-day deadline guards; it never launches a replacement or deletes data.

At handoff:2,766,754,299/5B at2120s,1.305M/s cumulative,783k/s last60s,
RSS/HWM66.55GiB. Continue monitoring. Still no approval to modify native
capacity handling for the later paper-ratio run: the newest yes applies
specifically to watchdog headroom ONLY.

IMPORTANT completion work: the frozen original arm worker has a post-exit
67.3GiB check too. It does not stop a live native process, but may report
RuntimeError('process RSS/HWM exceeded budget') AFTER successful native
completion. Preserve that original policy result and fully revalidate under
the authorized80GiB ceiling with unchanged correctness/5B/1B/cleanup checks;
do not call it a database failure or silently bypass other validation.
The new guard ends COMPLETE_REQUIRES_VALIDATION. The authorized postprocessor
below handles that completion; no active frozen inputs may be rewritten.

22:25Z UPDATE: postprocessor IMPLEMENTED, TESTED and RUNNING. System unit
`axiom-ycsb-native-calibration-bftree-final80-cvdblfnf.service`,
PID147309/ticks43989847, started22:24:56Z. Root:
`/home/ubuntu/axiom-bftree-5b.20260921.cvdblfnf/rss80-result`.
Currently WAITING_FOR_NATIVE_COMPLETION. Frozen scripts/authorization bound
in finalizer-inputs.sha256. It never launches/stops a native process or
deletes payloads; it only waits and validates the completed original run.
Only original-spec fields changed in its DERIVED validation bundle are
memory_profile and rss_limit_bytes; original frozen arm files are untouched.
The original runner's final status, including any superseded67.3GiB rejection,
is preserved as original-runner.status. Requires native/time exit0 and either
original PASS or ONLY the exact post-exit old-RSS rejection, then reruns the
entire 5B/1B/errors/mix/cleanup/native-config/DIO/HWM validator under80GiB.
Final WORKLOAD-VALIDATION.json/summary/hash bundle will be under rss80-result.
32 tooling tests PASS, including successful70GiB synthetic result and rejection
of >80GiB, other native failures, changed IDs, changed buffer and other guards;
git diff --check PASS. No native rebuild, data mutation, restart or deletion.

### 22:28Z load progress and scaling curve

At2510s:3,036,955,922/5B,1,209,943/s cumulative,683,201/s last60s,
RSS/HWM66.78GiB. Native and both new monitoring/finalizer identities unchanged,
80GiB guard RUNNING, no swap/errors. No approved native-capacity patch.

Selected 100M-key intervals, using the SAME heartbeat/resource interpolation
and host-device byte accounting described below (not kernel I/O-time counters):

| Interval | Inserts/s | Host read B/insert | Host write B/insert | Native CPU us/insert |
| --- | ---: | ---: | ---: | ---: |
| 1.9-2.0B | 1,045,455 | 948.048 | 1107.439 | 9.1535 |
| 2.4-2.5B | 805,789 | 1290.760 | 1425.829 | 10.3557 |
| 2.9-3.0B | 692,476 | 1598.579 | 1716.726 | 11.2623 |

Interpolated time to3B:2455.486s (40m55.5s), cumulative1.222M/s,
RSS66.7526GiB. At3B cache/raw-logical-data=16.1313%. Amplification and CPU
per insertion continue growing; do not extrapolate an early2.5M/s full-load
rate. No matched8GiB control exists at these counts; keep comparison partial.

## Current live run (21:47Z)

ACTIVE root: `/home/ubuntu/axiom-bftree-5b.20260921.cvdblfnf`.

- System controller unit: `axiom-ycsb-native-calibration-bftree-sweep-cvdblfnf.service`.
  Started 21:46:06Z; PID 134597, start ticks 43756856.
- Arm: `runs/A`, system unit `axiom-ycsb-postload-native-bftree-a-5b-cvdblfnf.service`.
  Started 21:46:06Z; service PID 134604, start ticks 43756866.
- Native PID 134612 / ticks 43756876; wrapper 134611 / same ticks.
- Database: `/mnt/nvme1/axiom-bftree-5b-cvdblfnf-A.n04k1qbx/database`.
- NO stop request applies to this replacement. The p5ygpuju request is consumed.
- 5B load / 1B A, 96 load and workload clients, original 142-byte pairs,
  hashed inserts, 16 KiB leaf pages, min4/max2048, IoUringBlocking,
  WAL OFF, snapshots OFF, normal end cleanup required for a full result.
- Native buffer 68,719,476,736 B (64 GiB); explicit profile
  `buffer64g_rss67p3g_20260921`. Process RSS/HWM watchdog 72,262,824,755 B
  (67.3 GiB), preserving the prior 3.3 GiB non-buffer allowance. This is
  NOT a prediction of HWM and not an equal-memory tier against other engines.
- Same native binary SHA256:
  `7471f8a43b03676293047ec2d4714c3074b49ab158bacdcd626b8732bcefc17f`.
  No native/adapter/harness rebuild or algorithm modification.
- Plan diff versus 8 GiB verified to contain only buffer, RSS guard, explicit
  memory profile, identities and preparation time. Same native patch set.
- Startup-only adapter fallocate 1.25 TiB (1,374,389,534,720 B), included in
  load timing; actual allocation 0.266763 s. No prewrite/zero-fill shortcut.
- Live descriptor/native config checks PASS: O_DIRECT data fd, WAL absent,
  no data mapping. Sampled data-file and WAL page-cache residency zero.
- No swap, 64 GiB NVMe floor, 384 MiB root floor, seven-day deadline.
  No whole-service MemoryMax/MemoryHigh cap.
- At 80 s: 204,188,040 loaded, 2,552,351/s cumulative, 2,559,593/s last60s;
  current RSS/HWM 13,355,036 KiB (~12.74 GiB). The buffer is still filling;
  these are NOT steady-state or full-load performance claims.

### 21:55Z: first post-fill matched interval

At 520 s: 1,205,737,371 loaded; 2,318,726/s cumulative, 1,609,103/s last60s;
RSS/HWM 67,894,952 KiB (~64.75 GiB). Same identities/healthy guard; no swap
or errors. Rate fell as the 64 GiB buffer filled around 1B; unlike the early
2.5M/s samples, the 1.1-1.2B interval begins with the buffer fully resident.

| 1.1-1.2B load interval | 8 GiB p5ygpuju | 64 GiB cvdblfnf |
| --- | ---: | ---: |
| Inserts/s | 325,983 | 1,600,124 |
| Host read B/insert | 4,763.811 | 413.793 |
| Host write B/insert | 4,408.370 | 486.643 |
| Native CPU us/insert | 17.5645 | 5.9583 |
| Sampled RSS at 1.2B, GiB | 9.2815 | 64.7404 |

4.909x interval throughput; 88.96% fewer host-write bytes and 66.08% less
native CPU per insert. Matched-key-count 10 s interpolation, nearest resource
samples; host-device traffic, not per-file/NAND. Unreliable kernel I/O-time
counters omitted. These are partial-load observations at much higher RSS,
not a completed/cleanup-inclusive 5B result, steady-state promise or exact
decomposition of native mechanisms. Stopped 8 GiB control covers full matched
intervals only through 1.5B. No extra control/profile/native changes made.

### 22:02Z: end of matched 8 GiB coverage / early-rate transition

Current sample: 1,729,836,863 loaded at 960 s, 1,801,913/s cumulative,
1,118,417/s last60s, RSS/HWM 68,541,052 KiB (~65.37 GiB). Same live
identities; still loading, not a completed 5B/A result.

All remaining complete matched intervals against stopped p5ygpuju:

| Load interval | 8 GiB inserts/s | 64 GiB inserts/s | Ratio | 8 / 64 GiB host-write B/insert | 8 / 64 GiB CPU us/insert |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1.2-1.3B | 313,007 | 1,347,929 | 4.306x | 4748.830 / 559.266 | 17.8383 / 6.3414 |
| 1.3-1.4B | 292,100 | 1,239,132 | 4.242x | 4953.341 / 634.476 | 18.4648 / 6.7497 |
| 1.4-1.5B | 285,023 | 1,158,921 | 4.066x | 5151.755 / 712.460 | 18.3778 / 6.9433 |

Same interpolation/device-counter caveats as above. Final matched full
100M interval ends at 1.5B, with sampled RSS 9.4594 vs 65.0654 GiB.
The 64 GiB rate and per-insert work are still worsening with growth; this
does not establish a steady rate or a completed-load speedup.

User asked when ~2.5M/s ended and the cache/data ratio there. Raw heartbeat
counts: at 400s 995,247,803 (last10s 2,548,797/s); at 410s 1,018,968,864
(2,372,106/s); at 420s 1,037,613,450 (1,864,459/s). Thus around 1B keys,
6m40-50s into load. 1B * 142 B = 142 GB decimal = 132.2478 GiB logical
payload; 64 GiB / logical bytes = 48.394%, or data/cache = 2.0664x.
This excludes tree overhead and preallocated unused space. The transition
coincides with buffer fill, but is not a universal cache-ratio threshold.

## Current parent objective and ordering

### 22:37Z side question: would preallocation have rescued WT/LeanStore?

Read-only review only; NO WT/Lean restart, build, allocation or native change.
Distinguished ftruncate sparse logical sizing, fallocate physical reservation
(possibly unwritten extents), and actual prewriting. For WT, saved no-WAL
capture ckpDXv9O found ~74.7 concurrent native block-manager-lock waiters;
allocation/free/extent recycling share that lock, ordinary page pwrite is
outside it. Owner hold-time breakdown remains unresolved: preallocation may
help filesystem costs but does not remove native allocator bookkeeping, and
its possible magnitude is not ruled out. Native11.3.1 file_extend is a real
knob; official docs also warn some extension paths require costly locking.
https://source.wiredtiger.com/11.3.1/tune_file_alloc.html

Lean v9Z9Ex7v ALREADY used a3TiB sparse ftruncate fixture, NOT physical
preallocation/prewriting. Its64GiB virtual capacity/1GiB physical pool are
different quantities. Saved CPU-RESULT.md found77.97% self sampled cycles
in completion poll/submit/peek, mostly eviction WritePages. Prewriting could
shorten I/O waits but does not itself repair polling policy or independent
idle-worker log-progress/recovery issues. No controlled physical-preallocation
rescue test exists for either engine. Answer: plausible untested WT candidate;
presizing alone already covered in Lean; neither proved unsalvageable.

Read evidence: /home/ubuntu/axiom-wt-nowal-thread-diagnostic.20260921.ckpDXv9O/RESULT.md,
/home/ubuntu/axiom-wt-adaptive-thread-diagnostic.20260921.waz2GxnS/RESULT.md,
/home/ubuntu/axiom-native-calibration.20260921.v9Z9Ex7v/CPU-RESULT.md and DECISION.md,
/home/ubuntu/axiom-lean-gsn-diagnostic.20260921.9zYaKfN7/RESULT.md.
PinnedWT05c56015 block_write.c checked; normal write releaseslive_lock before
checksum/pwrite, __block_extend may also drop it for nolock extension.
Do not claim file-growth causes were definitively excluded from WT.

At3090s BF remains active3.401838581B/5B,1.101M/s overall,635k/s last60s,
RSS/HWM66.97GiB. Same native134612,guard145958,finalizer147309;80GiBguard.
The side question does not end monitoring or authorize resurrecting those runs.

Latest 2B milestone, 22:06Z: 2,000,368,285 / 5B at 1,210 s (20m10s),
1,653,197/s cumulative, 1,003,724/s last60s, RSS/HWM 68,710,400 KiB
(65.53 GiB). Guard RUNNING, swap zero, ~200 GiB NVMe free. Buffer/logical
payload at 2B = 24.197%. No newer 8 GiB control exists beyond 1.584B;
do not fabricate a matched comparison for 2B or final 5B.

User explicitly: "Kill this, record the current results, and then run at
64gib... and then we can run at a much higher budget to match their paper".
User also explicitly requires CONTINUOUS active monitoring; do not end the
turn after an update or when answering a side question. Use interruptible
waits and report phase, count, cumulative/recent rate about every 40-50 s
(never intentionally more than 60 s). No subagents authorized.

Current order: 64 GiB Bf-Tree load/A -> larger paper-ratio Bf-Tree test ->
the unfinished WAL-off Axiom -> Splinter -> Rocks comparison. No new
other-engine successor queue was launched, to avoid bypassing the requested
higher-memory Bf-Tree test. The 64 GiB controller contains only ['A'] and
retains its final database. The prior queue 3g72540n is HALTED. Do not reuse
its identity or silently resume it against a replacement.

Paper ratio: default 2 GB / (200M * 32 B) ~30-31% logical memory/data.
At 5B * 142 B (~661 GiB logical data), buffers 8/64/128 GiB correspond to
1.2/9.7/19.4%. Matching the default ratio needs roughly 200-210 GiB native
buffer. Stock native/adapter require power-of-two capacity; full 256 GiB
would exceed this host's ~248 GiB usable total RAM. A native non-power-of-two
capacity change is not yet authorized/implemented; neither is a smaller
dataset, changed record width, or another machine. Resolve the exact
paper-ratio method without weakening the claimed comparison. This does not
block the active 64 GiB run. At 21:35Z MemAvailable was ~232 GiB (and rose
after the 8 GiB stop), so this 64 GiB tier fits with substantial host headroom.
At about 22:10Z asked the user in ordinary nonblocking chat for permission
to adapt and validate native capacity handling for an explicitly labeled
modified-build ~207 GiB experiment. No reply/approval yet as of 22:11Z;
do not implement or infer approval. Current 64 GiB run continues unchanged.
The paper ALSO tests 256 MB-4 GB caches (~4-63% logical data) in section 6.8,
but that sweep is read-only, not fresh load. Do not claim only high-cache
cases were evaluated or infer a minimum required budget from a few points.

Prepared Axiom packet iqbcm8b3 and qualified Rocks build 3bf400ox remain
retained and unused. Splinter WAL-off qualification remains pending. See
WAL-OFF-CAMPAIGN.md for exact packets and original comparison contracts.
Rocks' unchanged 1.5 TiB startup free-space requirement will need a future
explicit payload-retirement decision if retained data blocks launch.

## Retired 8 GiB run p5ygpuju/A

Stop request first observed 21:40:55Z and bound to exact service 115040,
native 115048, start 20:43:33Z. Receipt:
`/home/ubuntu/axiom-bftree-5b.20260921.p5ygpuju/runs/A/STOP-REQUEST-20260921T214055Z.json`.
Tracked stop helper completed by 21:41:26Z. Controller HALTED 21:41:27Z,
successor 3g72540n HALTED 21:41:29Z; no other engine launched. All old
service/native/wrapper/controller/successor processes verified absent.

Recorded partial result, explicitly NOT a full 5B/A score:

- Last heartbeat 21:41:23Z, 1,584,103,280 inserts / 3,470 s.
- Cumulative 456,513.914/s; last60s 277,789.233/s.
- Peak sampled native VmHWM 10,198,024,192 B = 9.49765 GiB.
- No workload A, no normal cleanup; peak is sampled, not final time -v HWM.
- Terminated by user-requested replacement, not a detected database error.

Only `/mnt/nvme1/axiom-bftree-5b-p5ygpuju-A.2mmdeg_c/database` was removed
at 21:45:15Z after exact identity/shutdown/no-owner checks. Directory device
66310/inode8372524233; file device66310/inode8372524235, uid1000, nlink1,
size1374389534720. Directory retained, all other payloads untouched.
Not recoverable, but reproducible. All root logs/source/binary/metrics retained.
XFS deferred reclaim finished by 21:45:41Z with ~1.589 TB available.

Old arm receipts: STOPPED-RESULT.json, SCRATCH-REMOVAL-INTENT.json,
SCRATCH-REMOVED.json. 20 old-arm artifacts frozen in stopped-results.sha256,
verification PASS. Do not edit those frozen files now. Full interval curves
remain in raw logs/samples and BUFFER8G.md; 4 vs 8 GiB matched evidence ends
at 1.1B because the 4 GiB run stopped at 1.116B.

## Implementation / verification

Only checkpoint runner/validator/tests changed: explicit 64 GiB / 67.3 GiB
tier, WAL-off-A-only restriction, propagation to plan/arm/native properties,
guard enforcement, rejection of missing/mismatched/unapproved tiers, old
4/8 GiB compatibility and whole-result validation. 28 tooling tests PASS;
git diff --check PASS. First test pass exposed an undersized synthetic
cgroup-peak fixture for the new high-RSS negative test; corrected the fixture,
not the validator. No benchmark failure or native code change involved.
No commit/push; unrelated dirty worktree changes preserved.

Next executable action: monitor cvdblfnf/A through buffer fill and later
matched-count intervals using the saved 8 GiB partial curve up to 1.5B,
then through full load/A. Early gains may defer work; account for final
cleanup. Keep filesystem timestamp-lock optimization separate and unchanged.
