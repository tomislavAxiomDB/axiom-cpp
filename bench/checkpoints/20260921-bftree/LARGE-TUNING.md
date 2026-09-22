# Active Bf-Tree large-scale supported-settings tuning

SUPERSEDING 18:46Z: [WAL-OFF-CAMPAIGN.md](WAL-OFF-CAMPAIGN.md). User explicitly
authorized WAL OFF, first Bf-Tree, then 5B workload A for Axiom/Rocks/Splinter.
`kwdgcms6` completed and validated; new WAL-off correctness gate is active.
All WAL-on-only restrictions and active-run statements below are historical.

Updated 2026-09-21 18:37Z. Parent objective: find a strong, memory-budgeted
Bf-Tree configuration, then complete fresh 5B A-F with the unchanged shared
harness. A subtest is not completion of that objective. No new Axiom/Rocks
controls, WAL-off, buffered data, increased RSS budget, or native algorithm
rewrite is authorized/introduced.

## Superseding active state, 18:37Z: requested 32-byte diagnostic

Latest user asks for a quick test at the authors' 32-byte total record size.
This is a separate diagnostic, NOT a new scored comparison format. Keep the
shared harness and existing 8-byte keys: field payload 10 bytes plus the same
14-byte framing gives a 24-byte engine value, total 32. Explicitly disclosed
8+24 split differs from the authors' 16+16; WAL remains ON, data O_DIRECT,
native buffer 4 GiB, process RSS <=7.3 GiB, snapshots OFF and normal cleanup.

Adapter now requires explicit `bftree.diagnostic_pair_bytes=32` alongside
fieldlength=10; normal defaults still require 120-byte payload / 142-byte pair.
Runner only permits this profile in gate/screen; result validation rejects
scored diagnostic data or mismatched native size. C++ build and 20 focused
tests PASS. Native Rust/archive and its two disclosed patches are unchanged.
Frozen build packet:
`/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ/build-explicit-32-byte-diagnostic-20260921`.

32 KiB / min32,max142 correctness gate `pf0aikrw` FAILED during insert at
18:33:46Z: upstream `mini_page_op.rs:1383` merge/split assertion, counts
813,6,838. No throughput claim. Service failed/MainPID0 verified before next
gate. Retain logs/data; do not patch native code just to force this diagnostic.
Potential cause to investigate separately: merge-size arithmetic is u16 and
includes uncompressed keys; not yet a proven runtime attribution.

Completed correctness gate (PASS, finished 18:35:42Z):
- Root `/home/ubuntu/axiom-bftree-gate.20260921.2gvcb63n`.
- Unit `axiom-ycsb-native-calibration-bftree-gate-2gvcb63n.service`.
- Started 18:35:14Z; private scratch
  `/mnt/nvme1/axiom-bftree-gate.htzz0t0p/database`.
- 16 KiB pages, min4/max2048, IoUringBlocking, explicit 32-byte profile,
  2M-record / 32 MiB correctness fixture, create/recover/create_no_snapshot.

Gate service inactive/MainPID0/exit0 checked before launching CURRENT screen:
- Root `/home/ubuntu/axiom-bftree-screen.20260921.kwdgcms6`.
- Unit `axiom-ycsb-native-calibration-bftree-screen-kwdgcms6.service`, plus
  independent same-stem `-guard.service`.
- Started 18:36:21Z; service70330/ticks42618274,
  native70341/ticks42618282, wrapper70340/same ticks. NO stop request applies.
- Scratch `/mnt/nvme1/axiom-bftree-screen.hkgizrva/database`.

200M load / 20M A with this profile at 96 clients, Std WAL32KiB/10us,
50us timer slack, matching the existing
16 KiB `cukjr15s` control (371,605 load / 482,029 A ops/s). This changes only
record size plus the explicit adapter selector; no fresh performance control.
The prior plan to compare to 32 KiB `q4b1atjw` is superseded because that small-
record geometry failed correctness. Disclosed this change to the user.
At30s12,823,377 inserts / 427,446/s; early buffer-filling period, not final.
NEXT: finish this detached screen, strict validation including normal cleanup,
then compare throughput/latency/HWM and matched-count resource deltas to
`cukjr15s`. Do not re-run a new control. Continue parent supported-settings
tuning afterward; this diagnostic alone does not complete the 5B objective.

Previous candidates now terminal:
- `5hebwpac` completed normally: 419,827 load / 476,801 A ops/s, cleanup
  7.86015s, HWM4,318,988KiB; strict/hash PASS. 0us did not improve over 1us.
  Its usable systemwide 5s CPU capture: 2,454 samples; top40 stacks include
  WAL in 1,430 and futex in 1,437 (overlapping views, not additive).
- `j8uuteic` (50us delay) STOPPED for the new user diagnostic. Exact fresh
  request18:25:04Z bound service66500/ticks42527870, native66511/ticks42527878;
  tracked helper completed18:25:21Z, both services inactive/MainPID0 verified.
  Last full beat65,136,360/240s=271,401.5 inserts/s; INCOMPLETE, not a score.
  Stop receipt consumed; all payloads retained. No old stop request applies.

Pending deletion approval is still NOT granted. Full 5B sweep needs reclaimed
space; current small diagnostic has ample NVMe space (~1.7 TiB free).
Parent tuning / final 5B objective remains unfinished.

## Historical active state, 18:11Z (superseded)

`q4b1atjw` completed normally, strict validator/hash PASS and both services
inactive/MainPID0/exit0 checked before replacement18:10:14Z. Final200M load
473.656s/422,248/s;20M A40.7099s/491,281/s;cleanup8.1039s;HWM4,319,232KiB.
Read/updatep99 763.39/411.90us;CPU1,496.91user+4,041.43system seconds.
Against existing32-client control: load+11.7%,A+10.5%,aboutunchangedHWM/cleanup;
readp99higher, updatep99lower. Throughput improvement, not a5B result.
100-200M interval401,796 vs356,188 inserts/s;device read1146 vs1144B/insert,
write1652 vs1683B/insert. Mostly faster execution of similar data work, not
an algorithmic reduction in data amplification. Profile intervals disclosed.

CURRENT no-intentional-WAL-delay candidate:
- Root `/home/ubuntu/axiom-bftree-screen.20260921.5hebwpac`.
- Unit `axiom-ycsb-native-calibration-bftree-screen-5hebwpac.service`, plus
  independent same-stem `-guard.service`.
- Started18:10:14Z;service63353/ticks42461618,native63364/ticks42461626,
  wrapper63363/same ticks. NO stop request applies.
- Scratch `/mnt/nvme1/axiom-bftree-screen.0bbyj03p/database`.
- Same200M/20M A,32clients,4GiB buffer,32KiB/142bounds,IoUringBlocking data,
  Std WAL16KiB,1ns slack,snapshots OFF,normal cleanup. **Only flush interval
  changes1us->0us**. Samegatedbinary,same7.3GiB RSS/space/swapguard.
- At30s13,699,947/456,665/s, early and approximately like1us;not a proven win.

Next: finish currentcandidate, compare whole throughput/latency/cleanup with
alreadycompleted1us control. CPU costalone is not rejection perlatestuser.
Parent objective remains unfinished. All payloads retained, pendingcleanup
approval not granted; no stop receipt from prior runs applies.

## Previous decision, 18:09Z

Latest user clarifies higherCPU is fine; lack of useful disk work and lock
stalls are the issue. Do not reject a throughput win just because CPU rises.
Retain CPU as attribution, with correctness/RSS/I/O contract hard requirements.
Current `q4b1atjw` completed load at422,248/s (200M, about473.66s), +11.7% over
completed32-client `vhj2a30u`377,993/s; mixed20M A now running. Not final until
normal cleanup/strict validation. No new stop applies.

Exact-live5s WALfd5 capture in `q4b1atjw/diagnosis-wal-writes.{bt,txt}`:
366,199 pwrite calls/366,180 returns,5,999,804,416 requestedbytes,
331,273 consecutive same-offset calls (90.46%), mean returned-call latency
1.633us. No short/error returns observed. Aggregate, no event-loss report;
19 boundary calls excluded from return timing. This is API traffic, not SSD
bytes, and repeated offsets do not prove unchanged contents. Buffered WAL
device latency is not the dominant synchronous part of this measured path.

Exact-live5s post-buffer-fill page-policy capture in
`q4b1atjw/diagnosis-page-policy.{bt,txt}`:66,337datareads/78,800datawrites;
605full-promotion attempts,100,473mini-move attempts, zero full-move entries.
Merge attempts/record counts by class retained in file; these may include
retry/split and cache records, not unique dirty updates or whole-buffer census.
Thus simply disabling full-page promotion cannot address most measured I/O.
Second-chance mini-page relocation is a real path worth considering afterward.

NEXT after current normal completion: same32-client/16KiB WAL candidate but
set supported native interval to0us (no intentional timed wait). User accepts
extraCPU for useful throughput. This leaves append-and-wait/LSN publication,
data O_DIRECT, WAL ON, row format, memory and client count unchanged. Native
flusher still releases/reacquires its mutex through wait_timeout; this is NOT
lock elimination or a durability change. It may instead increase contention
or useless rewrites; the existing1us screen is the control, and reject0us if
end-to-end useful throughput falls. Do not make a fresh control. If settings
cannot reduce measured serialization, state that limitation honestly rather
than quietly rewriting the comparison engine's native WAL.

## Previous active state, 18:01Z (identity remains valid)

16-client `pm3b8l16` completed normally17:59:42Z, no stop. Strict validator and
result hashes PASS; both benchmark/guard inactive/MainPID0/exit0 verified before
replacement. Final200M load698.572s/286,298 inserts/s,20M A101.452s/197,138/s,
cleanup6.89045s, HWM4,318,364KiB (~4.118GiB). CPU1,352.21user+1,362.91system.
Read/updatep99 562.69/540.67us. It loses throughput to32; reject as selected
configuration. Late100-200M interval240,498/s vs32's356,188/s, with similar
device bytes/insert (read1168 vs1144;write1695 vs1683), CPU12.97 vs14.95us/ins.
Thus not materially less page work. Payload retained, no deletion authority.

CURRENT supported-WAL-settings candidate:
- Root `/home/ubuntu/axiom-bftree-screen.20260921.q4b1atjw`.
- Unit `axiom-ycsb-native-calibration-bftree-screen-q4b1atjw.service` and
  independent same-stem `-guard.service`.
- Started18:00:57Z; service60351/ticks42405932, native60362/ticks42405941,
  wrapper60361/same ticks. NO stop request applies.
- Scratch `/mnt/nvme1/axiom-bftree-screen.rdb31m_2/database`.
- 200M/20M A,32/32 clients,1ns slack,32KiB leaves,142/142 bounds,4GiB buffer,
  IoUringBlocking data, **Std WAL16KiB/1us**, snapshots OFF and normal cleanup.
  Same7.3GiB RSS/swap/space/deadline guard; exact gated binary `zt58cyng`.
- At30s:13,560,299 inserts/452,010/s, early only. Compare against completed
  32-client `vhj2a30u`, not a new control or16-client stream.

16-client `/proc/io` observed~923GB call-level wchar,28M syscw, not SSD traffic
or proven all-WAL attribution. A5s WALfd9 trace was attached18:00:11Z after
the native process had already exited: ZERO samples, REJECTED, not evidence
of no WAL activity. Its files are retained for transparency. Correct any next
capture by verifying a live native identity immediately before attaching.

Next executable action: monitor this WAL candidate through full-buffer load
and A/cleanup. One exact-live WALfd syscall capture can distinguish repeated
segment overwrites/copying from device traffic. No fresh control; choose next
supported policy from page-work evidence if WAL tuning fails. Pending655GB
retired-payload cleanup question remains UNAPPROVED. Parent unfinished.

## Previous decision, 17:56Z (run state superseded above)

Latest user redirects away from further client-count sweeps toward better
supported settings. Parent tuning and eventual fresh 5B A-F remain unfinished.
No new stop request: the explicitly requested 16-client `pm3b8l16` screen is
still active (identity below), at 164,731,759/550s, mean299,512/s and recent60s
234,689/s. Sampled HWM4,284,672KiB. Let this bounded screen finish normally;
do not borrow the consumed64-client stop receipt for it.

Compact decision record:
- Observed: native WAL append/wait and futex wake/reacquire account for more
  than half the usable 96-client on-CPU capture. Fewer clients lower CPU cost,
  not enough absolute throughput. Existing32-client completed control is
  `vhj2a30u` (200M/20M-A, WAL32KiB/10us, timer1ns, 377,993/444,800 ops/s).
- Chain: leaf exclusive lock -> WAL mutex append -> condvar wait (leaf remains
  held) -> timed flusher takes WAL mutex -> full-segment buffered write ->
  LSN publication/broadcast -> clients compete to reacquire -> leaf release.
  Data remains O_DIRECT. WAL write completion is not fsync-per-commit.
- Competing explanations: timed wake delay/full-segment rewriting versus
  broadcast/lock contention versus synchronous data-page merge/eviction.
- NEXT candidate after16-client normal exit: same32-client geometry,1ns slack,
  WAL segment16KiB and interval1us, using current gated binary. This changes
  two related supported WAL knobs, not native algorithms or durability mode.
  A fixed log record is171B. A16KiB segment holds95; sub-half retained prefix
  holds at most47, plus32 in-flight clients fits79. Do not use8KiB at32 clients
  or16KiB at96: those can hit the known bad full-buffer retry predicate.
- Acceptance: complete200M load/20M A, zero errors, normal cleanup, strict
  accounting and HWM<=7.3GiB; compare useful throughput, CPU, bytes and latency
  against existing32-client control, without a fresh control. A screen is not
  a5B score. If interval/segment do not help, reject them and choose the next
  supported policy using measured page work, not another client-count sweep.
- `write_load_full_page` is an actual supported post-merge promotion knob;
  `max_mini_page_size` is deprecated/inert, so not a tuning candidate. Allocator
  and LTO differ from authors but were not the dominant measured CPU path.

Side question answered: paper Fig6 approx1M reads/s,2M updates/s,270K scans/s;
Fig7 approx1.5M mixed50/50 at31 clients, NOT fresh-load rates. Default200M
32B records/6.4GB logical,2GB cache, logging/snapshot/checkpoint off. Our200M
142B screen is28.4GB with4GiB buffer and WALon, completed A438-482K/s; eventual
5B710GB is~111x paper logical data. Different workload/cache/durability details
prevent a like-for-like reproduction claim; they do not establish a ceiling.
Source https://www.vldb.org/pvldb/vol17/p3442-hao.pdf sections6/Figs6-7.

No reply approving655GB retired-payload deletion. No payload deleted.

## Current run identity and stop history, 17:47Z

User explicitly stopped the 64-client candidate and requested 16 clients.
NEW stop bound at 17:45:22Z to `2yw_r9rn`, service PID52692/ticks42258503;
exact helper succeeded 17:45:49Z. Both benchmark/guard inactive/MainPID0 and
no ycsb process verified17:45:57Z, before the replacement launch. Receipt
`2yw_r9rn/STOPPED-RESULT.md` is consumed. Last complete beat200,342,617/560s,
357,755 inserts/s; no A, normal cleanup, or final HWM. Sampled HWM4,306,396KiB.
Status STOPPED / INCOMPLETE_NOT_A_SCORE. Payloads retained. That stop does not
apply to the replacement and does not authorize deleting any files.

CURRENT explicitly requested 16-client screen:
- Root `/home/ubuntu/axiom-bftree-screen.20260921.pm3b8l16`.
- Unit `axiom-ycsb-native-calibration-bftree-screen-pm3b8l16.service`, plus
  independent same-stem `-guard.service`.
- Started17:46:15Z; service PID55804/ticks42317688.
- Native PID55815/ticks42317696; wrapper55814/same ticks.
- Scratch `/mnt/nvme1/axiom-bftree-screen.mz9nn9u_/database`.
- 200M load /20M A, **16/16 clients**; all other settings match completed32
  screen `vhj2a30u`: 1ns timer slack,32KiB leaves,142/142 record bounds,
  4GiB buffer,IoUringBlocking data,Std WAL32K/10us,snapshots OFF,normal close,
  unchanged7.3GiB RSS guard. NO stop request applies.
- At40s:15,023,829 inserts,375,596/s mean,~4.45CPU cores; not full-buffer yet.

Next executable action: monitor/finish this current-config16-client screen and
compare with existing32-client screen; do not confuse it with the older16
direct-WAL pilot (which changed segment/timer too). Answered user's WAL query:
one mutex/buffer, native append-and-wait retains leaf lock, flusher broadcasts
and awakened clients contend to reacquire WAL mutex. Do not characterize this
as fsync-per-commit or disk bandwidth alone. No native WAL rewrite authorized.
No deletion approval has arrived for the separate655GB retired-payload request.
Do not infer it from the later stop instruction. Parent objective unfinished.

## Previous state (historical, superseded above)

The 32-client / 1ns screen `vhj2a30u` finished normally; benchmark and guard
inactive/MainPID0/success, strict validation and checksums verified 17:36:06Z.
Complete 200M load: 529.11s / 377,993 inserts/s; 20M A: 44.9641s / 444,800/s;
normal cleanup 8.09895s; HWM 4,318,336 KiB (4.118 GiB). CPU user+system
3,065.71s versus 9,038.52s for the 96-client / 50us geometry screen: -66.1%.
Read/update p99 0.620/0.482ms versus 1.967/5.386ms. Load -8.16%; A +1.60%
(treat as essentially matched throughput, not a proven small speedup).
This is an efficiency/latency gain with a load-throughput tradeoff. No stop.

CURRENT 64-client longer-scale candidate; no stop request applies:
- Root `/home/ubuntu/axiom-bftree-tuning.20260921.2yw_r9rn`.
- Unit `axiom-ycsb-native-calibration-bftree-tuning-2yw_r9rn.service`, plus
  same-stem `-guard.service`.
- Started 17:36:23Z; service PID 52692 / ticks 42258503.
- Native PID 52703 / ticks 42258512; wrapper 52702 / same ticks.
- Scratch `/mnt/nvme1/axiom-bftree-tuning.q5yaoe17/database`.
- 500M load / 50M A, 64/64 clients, 1ns timer slack, 32 KiB leaves,
  142/142 record bounds, 4 GiB buffer, IoUringBlocking data, Std WAL32K/10us,
  snapshots OFF, measured normal cleanup and same 7.3 GiB RSS safety guard.
- At 50s: 18,906,294 inserts, 378,126/s average, ~6.26 CPU cores; still early.

Next: follow this run through buffer pressure and compare matched load-key
counts with existing 32/96-client screens and old larger partial controls.
Do not mistake a higher-scale A result for a matched 200M A comparison.
The user asked to continue and then about degradation; both were answered,
neither was a stop request. Do not silently change the scored 96-client
contract. Parent tuning / fresh 5B A-F objective remains unresolved.

At 17:28Z, explicitly ASKED permission to remove just database/WAL payloads
from the TWO stopped runs and TWO completed screens (`pg7e3vdx/A`, `5g18zf0t`,
`cukjr15s`, `pl4eu29x`), about 655 GB, keeping all root evidence/source. No
reply granting this has arrived. Active or later calibration payloads are NOT
covered by that request. Do not delete anything based on the old "kill" requests.

## Previous screen state (historical, superseded above)

Geometry screen `pl4eu29x` finished normally, strict validation/hashes PASS;
benchmark and guard inactive/MainPID0/success verified17:25:35Z. Complete200M
load485.944s /411,570 inserts/s;20M A45.6814s /437,815 transactions/s; normal
cleanup7.49286s; HWM4,327,800KiB (4.127GiB). Loadp99 0.670ms, read/updatep99
1.967/5.386ms. Compared with `cukjr15s`: load+10.8%, A-9.2%, lower HWM and
cleanup, NOT an across-the-board win. Both use96clients and200M/20M, with same
WAL/timer/backend/binary; data geometry is the changed setting. No stop issued.

CURRENT active convoy screen (new identity, NO stop request):
- Root `/home/ubuntu/axiom-bftree-screen.20260921.vhj2a30u`.
- Unit `axiom-ycsb-native-calibration-bftree-screen-vhj2a30u.service`, plus
  independent same-stem `-guard.service`.
- Started17:25:48Z; servicePID48988/ticks42195067.
- NativePID48999/ticks42195075; wrapper48998/same ticks.
- Scratch `/mnt/nvme1/axiom-bftree-screen._l1u4be6/database`.
- 200M/20M-A, **32/32clients**, **1ns per-service timer slack**,32KiB pages,
  142/142record bounds,4GiB buffer,IoUringBlocking data,Std WAL32K/10us,
  snapshots OFF, normal cleanup, same7.3GiB process RSS/space/swap guard.
- Same gated binary and geometry from `zt58cyng`; prior96-client stress gate.
  Native `/proc/48999/timerslack_ns` independently verified1 at17:27:10Z.
- At80s:33,132,568 inserts,414,157/s average,417,257/s recent60s,~5.50CPUcores.
  RSS1,963,280KiB (still pre-full). Early96-client comparison~420k/s /19cores:
  possible CPU-efficiency gain, NOT yet representative throughput improvement.
- User asked how it goes/continue at17:27Z; this is a monitoring continuation,
  not a stop request, new workload permission, or authorization to delete data.

Next executable action: complete and validate the32-client/timer screen, compare
effective work,CPU,latency,HWM and normal cleanup with the existing96-client
geometry screen. Do not rerun a control. If fewer clients only saveCPU but lose
material I/O throughput, choose the next setting from that evidence rather than
calling the optimization finished. Do not present32clients as a96-client score.
Current 5B runner stillrequires96 and startfree2.8TB. Last scratchfree2.352TB;
two stopped payloads total465GB, completed two screens190GB, all retained.
No deletion authority for those has been requested/granted yet. Resolve exact
retired-payload cleanup authority before needing space for5B, without touching
the active database,build,root evidence,WT/Lean fixtures or rawNVMe2.

## Previous completed screens and evidence (historical live states below)

The IoUringBlocking / 16 KiB screen `cukjr15s` completed normally at 17:15:20Z.
Both benchmark and guard inactive/MainPID0/success verified 17:15:36Z. Strict
validator and input/result checksums PASS. 200M load: 538.206s / 371,605 inserts/s;
20M A: 41.4913s / 482,029 transactions/s; normal cleanup 28.4245s; process HWM
4,442,392 KiB (4.237 GiB), including cleanup. Read/update p99 3.115/3.158ms.
No missing keys or failed operations. Data remains direct/uncached. Native
buffered WAL kernel residency ~56.7GB is separately reported, not RSS.
This is a completed SCREEN, not 5B. At matched 200M count, prior snapshot-off
StdDirect took 722.50s (~276,815/s): ~34% cumulative throughput gain. 100-200M
interval: 337,811 vs 214,607/s; device read bytes/insert 1251 vs 1275; write
1655 vs 1676; CPU 37.66 vs 26.48us/insert. Thus more useful throughput but
NOT a CPU-efficiency improvement; brief profiles and historical stream-size
differences remain caveats. All screen data/results retained, no stop receipt.

32 KiB / 142/142 bounds / IoUringBlocking exact-build gate `zt58cyng` PASS at
17:15:58Z; inactive/MainPID0/exit0 and hashes checked before next launch.
All prior full-byte CRUD/scans/thread-turnover/snapshot/reopen/no-snapshot
coverage retained. Root `/home/ubuntu/axiom-bftree-gate.20260921.zt58cyng`.

ACTIVE replacement geometry screen (no stop request applies):
- Root `/home/ubuntu/axiom-bftree-screen.20260921.pl4eu29x`.
- Unit `axiom-ycsb-native-calibration-bftree-screen-pl4eu29x.service`;
  independent same-stem `-guard.service` also active.
- Started 17:16:16Z, service PID 45700 / ticks 42137784.
- Native PID 45711 / ticks 42137792; wrapper 45710 / same ticks.
- Scratch `/mnt/nvme1/axiom-bftree-screen.n9pv5yb3/database`.
- 200M/20M-A, 96/96 clients, 4 GiB buffer, 32 KiB leaves, 142/142 bounds,
  IoUringBlocking data, Std WAL32K/10us/50us slack, snapshots OFF, normal close.
  Same 7.3 GiB RSS/swap/space/deadline guard; no cgroup RAM cap.
- At100s: 41,923,570 inserts, 419,236/s mean, 2,602,712 KiB RSS; still pre-full.

Next: finish geometry screen and compare with completed `cukjr15s`, including
normal close/HWM. This is the new reference for future matching-scale changes;
do NOT rerun a fresh control. The targeted CPU capture below selects a lower
client-count / per-service 1ns timer-slack candidate (native flush interval
unchanged), not WAL-off, a larger segment, or an unmeasured WAL algorithm patch.
The user previously explicitly authorized testing fewer clients/settings;
calibration can do so, while the existing scored controller still requires96.
Do not silently change the scored client contract or present a32-client result
as a96-client score. Published
runner also uses Rust MiMalloc and fat LTO; our FFI currently uses Rust System
allocator/default release LTO. NUMA binding adds nothing on this single-node
host. Hugepage recommendations are NOT silently applied: explicit hugetlb can
escape conventional RSS accounting; hardware NVMe polling is also disabled.
Allocator/compiler differences merit evaluation only after attributing current
CPU cost, not as an assumed explanation for dependency waits. Parent unfinished.

17:22Z CPU evidence: `pl4eu29x/diagnosis-cpu-systemwide.txt`, five seconds at
49Hz, systemwide sampling with exact TGID filter. 3,864 samples across load
clients, WAL flusher and some io_uring workers; usable kernel stacks and many
user WAL stacks. Top20 kernel stacks alone include >half the total samples in
futex spin-lock paths. Top20 user stacks alone directly identify >half in
native WAL append/wait/condvar reacquisition. These are overlapping views of
the SAME samples, never added. Many user stacks truncate at syscall; the
printed top20 omit less frequent frames, so no precise whole-engine allocation
percentage is claimed. No streamed sample-loss report. The preceding capture
with bpftrace `-p` sampled only the sleeping leader and got ZERO samples;
`diagnosis-cpu.txt` is explicitly rejected, not evidence of idle workers. The
one corrected capture removes `-p` while retaining exact TGID filtering.
This supports reducing the 96-way wake/lock convoy and shortening oversized
timer slack together in a disclosed supported-settings candidate, close to
the authors'31 workload threads. It does NOT justify an allocator rewrite.

## Historical backend-screen progress (superseded by completion above)

17:14Z update: screen `cukjr15s` remains active, no stop request. At 530s:
197,696,065 load inserts, 373,011/s mean, 312,381/s last minute, 4,401,472 KiB
RSS/HWM. The previous snapshot-off candidate reached 200M at interpolated
722.50s; wait for final load accounting/cleanup before calling this complete.
The short `diagnosis-dependencies.bt/.txt` capture sampled the exact native
PID/binary, with aggregate entry/return timings, no streamed stack events.
Mean inclusive latencies: WAL append/wait ~187us, data read ~554us, data write
~576us. About 1.745M/143k/152k completed calls respectively. These are perturbed
diagnostic timings, not scored latency or additive critical-path fractions;
entry/return counts differ by up to ~1% at attachment/exit boundaries. No event
loss report, no stack attribution required for these exact functions. The
full-WAL-buffer retry probe had ZERO hits. Thus do not enlarge segments or
patch that branch as an alleged measured bottleneck. WAL batching/wakeup and
page I/O are the relevant remaining paths. Earlier default/1ns timer tests
used direct WAL and do not establish the best buffered-WAL setting.

Next after normal screen completion: re-gate 32 KiB pages and 142/142-byte
record bounds on this exact repaired IoUringBlocking binary, then test that
supported geometry. It addresses measured mini-page slack and the projected
5B metadata RSS risk. WAL settings remain fixed to isolate this change;
consider per-service timer scheduling afterward if measured WAL waits still
dominate. No new control is needed. Campaign tooling now propagates the
selected gated data backend into plan/properties/per-arm spec; polling is
rejected in this host's campaign (hardware polling is disabled). 18 pure
controller/validator/guard/comparison tests pass; no full sweep launched.

The user stopped candidate 1 and explicitly requested further tuning informed
by the authors' benchmark path. NEW stop bound at 16:51:08Z to candidate 1
unit/PID 22258; exact helper succeeded, both benchmark/guard inactive at
16:51:58Z. See its `STOPPED-RESULT.md`; final beat 430,401,118 inserts / 2300s
(187,131/s). No A or normal cleanup. Receipt consumed; no newer run is covered.

The prepared 32 KiB / 142-byte-bounds configuration passed the 1M byte-correct
runtime gate `_g2zp4bc` at 16:53:11Z, using StdDirect and the prior one-patch
binary. It has NOT been performance-tested; do not reuse its gate for the new
two-patch binary.

The native io_uring collision has now been repaired as an explicitly disclosed
correctness patch `0002-thread-local-io-rings.patch`. It replaces hashed-ID
modulo selection of shared RefCells with per-instance ThreadLocal<RefCell>.
Existing thread_local dependency; no added shared hot-path lock. Rings and
polling anchor are freed with the VFS, after synchronous calls finish. The
unsafe Send/Sync declarations are removed; auto traits now establish safety.
The regression keeps 129 threads concurrently alive, using only addresses to
reject the original aliasing without racing contents: old 79 distinct rings
FAIL, repaired 129 PASS. Exact native test is in the patch. Native algorithms,
WAL and layout are unchanged. This is a patched-native, not pristine baseline.

This host reports NVMe `queue/io_poll=0` and `nvme.poll_queues=0`; no host storage
change is authorized or made. Native IoUringPolling requires hardware polling;
the runner rejects it here rather than silently changing semantics. Test the
published runner's IoUringBlocking path first. The paper's polling result is
not being claimed as reproduced.

New frozen build packet: `/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ/build-thread-local-io-rings-20260921`.
New gate `/home/ubuntu/axiom-bftree-gate.20260921.cui_e861` PASS at 17:03:37Z:
all 96-client CRUD/full-byte/scans/thread-turnover/reopen steps, O_DIRECT data.

Active screen:
- Root `/home/ubuntu/axiom-bftree-screen.20260921.cukjr15s`.
- Unit `axiom-ycsb-native-calibration-bftree-screen-cukjr15s.service`.
- Started 17:05:11Z, service PID 40107 / ticks 42071329.
- Native PID 40118 / ticks 42071338; wrapper 40117 / same ticks.
- Independent guard has the same unit stem with `-guard.service`.
- Scratch `/mnt/nvme1/axiom-bftree-screen.983p50r7/database`.
- 200M hashed load + 20M A; same 96 clients, 4 GiB buffer, 16 KiB pages,
  record bounds 4..2048, Std WAL 32 KiB / 10us / 50us slack, snapshots OFF.
  ONLY active data backend changes to repaired IoUringBlocking.
- 7.3 GiB native process RSS/HWM guard, no cgroup memory cap, one-hour limit,
  same disk/root/swap guards; all normal cleanup remains measured.
- At 30s: 12,525,066 inserts, 417,502/s mean (early/partly unfilled buffer).
- No stop request applies to this run. Do not carry the candidate-1 request.

Next executable action: finish/check this backend screen against the existing
same-key-count partial controls, with brief wait/I/O attribution if needed to
select the next setting. Native retry predicate is suspicious, but for our
fixed 171-byte log entry, 32 KiB holds 191 entries and a retained sub-half
segment holds at most 95; 96 new wait-for-write clients still fit. Do not
blindly enlarge WAL or claim this branch dominates the current fixed-row run.
If backend alone is insufficient, evaluate the already byte-gated 32 KiB /
fixed-record geometry on the selected backend, re-gating the exact new build.
Do not launch a fresh control, omit WAL, hide cleanup, or raise RSS to get a win.
`campaign_bftree.py` still needs selected non-StdDirect backend propagation
before any full sweep; geometry propagation already exists. Parent unresolved.

The material below records the historical snapshot-off candidate; superseded
live-state statements must not be used as termination authority.

The user explicitly requested best tuning and then stopped the current run.
At 16:05:38Z that stop was bound to the exact controller/child status, units,
and PIDs. Both old services were stopped through the exact guard; see
`/home/ubuntu/axiom-bftree-5b.20260921.pg7e3vdx/STOPPED-RESULT.md`.
Last old load heartbeat: 507,633,112 / 5B at 3850s, ~131,853 inserts/s.
No A result/normal cleanup. It is a partial control, NOT a 5B score. All old
root artifacts and its NVMe database/WAL payload remain. Its stop request is
consumed and applies to no newer run.

## Candidate 1: eliminate unused snapshot machinery

Implemented supported native `use_snapshot(snapshot_on_close)` in the thin
bridge. Default normal snapshot/reopen path stays enabled. The disposable
profile disables support, not only the final archive. Native WAL, direct data,
leaf locks, row format and memory budget are unchanged. No new native patch.

Correctness gate `/home/ubuntu/axiom-bftree-gate.20260921.o73zt6w4` completed
16:10:29Z, PASS for 1M byte-complete CRUD/scans, normal snapshot, fresh-process
snapshot readback, and another 1M CRUD/scans with native snapshot support OFF.
Data/WAL descriptor flags passed. No stop request exists for this completed gate.

Frozen source/binary packet:
`/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ/build-native-snapshot-disabled-20260921`.

Active tuning run:

- Root `/home/ubuntu/axiom-bftree-tuning.20260921.5g18zf0t`.
- Unit `axiom-ycsb-native-calibration-bftree-tuning-5g18zf0t.service`.
- Started 16:12:56Z; service PID 22258 / ticks 41757832.
- Native PID 22272 / ticks 41757841; wrapper 22271 / same ticks.
- Independent guard unit with suffix `-guard.service`, PID 22262.
- Scratch `/mnt/nvme1/axiom-bftree-tuning.sp_qsbzs/database`.
- 500M fresh hashed inserts + 50M A transactions, 96/96 clients.
- 4 GiB buffer, 16 KiB pages, legacy native record-size bounds 4..2048 bytes,
  StdDirect data / Std WAL, 32 KiB WAL segments / 10us / 50us timer slack.
- Whole native process RSS/HWM budget 7.3 GiB; NO whole-service memory cap.
- Both services active; no stop request exists for this run.

At 1860s: 371,888,508 inserts, 199,940/s cumulative, 136,248/s last minute,
4,581,916 KiB RSS/HWM (4.370 GiB). Data-file cached residency remains zero.
`compare_tuning.py OLD_ROOT NEW_ROOT` compares matching completed-key counts,
interpolating 10-second heartbeats and using nearby CPU/device samples.
At 300M the candidate took 1345.99s versus 1687.15s for the old control.
For 200M -> 300M, candidate/control were 160,389/121,399 inserts/s,
2346/4734 device-read bytes/insert, 2558/5012 device-write bytes/insert,
and 27.61/33.25 CPU microseconds/insert. These are partial-load observations,
not final scores; host-device counters, briefly interfering diagnostics/build,
and different requested total loads/key streams are comparison caveats.

Guard checks process HWM/swap, 64 GiB NVMe reserve and 384 MiB root reserve.
On violation it creates a new identity/time-bound stop receipt and uses the
exact helper. Tuning has a three-hour deadline; strict validation checks row
counts, I/O policy, normal cleanup and whole-process HWM. Failed/stopped tests
are not successful scores. Results/source are on root; data alone is NVMe.

One five-second diagnostic is in `diagnosis-buffer.bt/.txt` under the run root.
Offsets, PID and PIE base are specific to its frozen binary. Snapshot-admission
probe had ZERO hits; 75,480 of 78,330 observed data reads came from mini merges.
71,933 merge attempts averaged 17.02 records, with 21.55% node-space slack in
these merged mini-pages. This is not a census of all resident memory. Full-page
promotions occurred here (1,884), unlike the old ~480M window; do not generalize
the earlier no-promotion finding to all scales. Diagnostic rates include probe
overhead and are not scored throughput. The old lossy perf capture is rejected.

## Candidate 2 prepared in worktree, not running yet

Use supported native 32 KiB leaf pages with min/max record bounds both 142:
the unchanged row is 8-byte key + 134-byte framed value. Bounds change native
mini-page size classes; they do not change encoded bytes, add caching, or batch
operations in the adapter. The native default permits 4..2048-byte rows.
Candidate keeps the 4 GiB buffer and 7.3 GiB RSS/HWM acceptance budget.

Decision evidence:

- Measured old post-buffer native RSS at 100/200/300/400/500M:
  4.099 / 4.198 / 4.324 / 4.386 / 4.485 GiB. Linear fit is
  4.010 GiB + 0.959 GiB per billion keys: ~8.80 GiB at 5B. This is a risk
  projection, not a measured bound, and excludes potential cleanup peak.
- Larger leaves should reduce page-table/inner-node count, at the cost of
  larger I/O transfers. 32 KiB is supported natively. Smaller pages worsen
  the metadata/capacity risk and are not the next experiment.
- Native size classes have measurable unused space; fixed row bounds are a
  relevant supported knob. A throughput benefit is NOT assumed.
- Source confirms delete bypasses the insert min-size check; it still uses
  native mini-pages. Full byte readback/deletion/scan tests must pass with the
  candidate geometry before any performance launch.
- Cleanup remains native and measured. Native BFS teardown uses a node queue;
  its peak RSS and duration must remain in acceptance, not hidden by skipping it.

Thin adapter, runtime gate CLI, runner and validator now expose min/max record
bounds and 16/32 KiB pages. Native source remains only the prior 5-line range
scan correctness patch. No compiled or frozen active-run input is changed.
Current pure tests: 17 pass, including unsupported geometry rejection,
RSS guards, old result compatibility, the new tuning result schema and
same-completed-key-count comparison. The build completed and was frozen at
16:32Z in `/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ/build-fixed-record-32k-supported-20260921`.
The new binary has NOT passed its geometry-specific runtime gate yet.
The worktree 5B controller now derives page/record geometry from its accepted
gate and carries native snapshot-support=false into the campaign, per-arm
specification and properties. Tests validate legacy and new 16/32 KiB result
schemas for all A-F profiles; workload generation and operation counts are
unchanged. No frozen controller was modified and no new full sweep launched.

Next executable actions:

1. Finish/validate candidate 1 at 500M/50M-A; reuse old partial control, do not
   launch another control. Keep concise progress updates while it runs.
2. Once no benchmark is active, gate the already-built next adapter with
   `run_bftree.py gate --min-record 142 --max-record 142 --page-bytes 32768`.
3. If gate passes, run the same bounded 500M/50M-A candidate using that gate
   and those three options. Compare effective throughput, actual I/O per
   insert, RSS growth, and cleanup. Choose further WAL/client/cache settings
   only from the remaining measured cost. Direct-WAL timer/client trials do
   not prove the best settings for the now-buffered WAL path.
4. Select a supported configuration using complete evidence before replacing
   the 5B campaign. The controller now carries gate geometry; recheck that its
   gate/binary/settings are exactly the selected completed tuning candidate
   before any new full launch. Non-default WAL settings still require explicit
   propagation and tests, if later measurements select them.

No second performance run or full replacement sweep is queued yet. Stopped
old A and current tuning payloads consume NVMe capacity; final fresh 5B launch
must honor space guards and exact ownership. Do not delete unrelated old
WT/Lean/Bf fixtures or raw NVMe2. No payload was deleted in this retuning turn.

## Paper comparison requested while tuning continues

The user asked how the paper's measurements compare; this did not stop or
replace the running tuning task. PDF and rendered plots are preserved at
`/home/ubuntu/bftree-paper.20260921.y5GIJPx2`. Primary references:
https://www.vldb.org/pvldb/vol17/p3442-hao.pdf (sections 6.1, 6.3, 6.4, 6.8),
and the pinned upstream `benchmark/bench_e2e.toml` / `src/bench_e2e.rs`.
Do not compare the paper's update throughput with fresh-load inserts, or its
configured cache size with whole-process HWM. The current no-WAL-off and
direct-data contract is unchanged. The previous 96-client IoUringBlocking
correctness failure is recorded in README and gate `s3c1msw_`; it must not be
forgotten/retried as an untested tuning idea. Native 4 KiB leaf capacity also
cannot hold the actual 5B framed records (fixed mapping-table page count).
