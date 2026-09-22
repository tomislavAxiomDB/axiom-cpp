# WAL-off comparison, explicitly authorized 2026-09-21

## 2026-09-22 03:04Z FINAL: all three WAL-off runs COMPLETE/PASS

Parent request (fresh5B load/1B-A, WAL off for Axiom/Rocks/Splinter) is complete.
Final report: WAL-OFF-RESULTS.md in this directory. Queue o50rm_7z COMPLETE
03:04:05Z; results.json retains all three summaries. All individual completed
hash manifests rechecked PASS; queue and final arm units inactive/dead,
MainPID0, Result=success. No active successor, stop or further deletion needed.

Final load/A throughput and whole-process HWM:
Axiom3503450/1588540 per sec,7.398827GiB, cleanup8.19129s;
Rocks1100040/731550 per sec,10.384304GiB, cleanup15.9759s;
Splinter4424720/841046 per sec,8.365383GiB, cleanup1.29726s.
Splinter transition2.56258s; full load1130.02s/A1189s; native exit0/PASS
03:03:51Z. No incomplete scores in this final three-engine table.
Single-run WAL-enabled comparisons and timing/memory definitions in report.
Earlier LIVE sections below are historical. No commit/push performed.

## 2026-09-22 02:26Z LIVE: Rocks COMPLETE/PASS; Splinter loading

Rocks fvi6h1c2/rocks-A.Y8E3XO74 finished02:23:54Z native exit0/validation
PASS; all6 completed-results hashes PASS.5B load4545.29s/1100040 inserts/s;
1B A1366.96s/731550txn/s; cleanup15.9759s. Whole-process GNU-time
HWM10888732KiB (10.384GiB). READ500002898/UPDATE499997102. Axiom's saved
WAL-off result is3.18x its load throughput and2.17x its A throughput.

ACTIVE SPLINTER root `/home/ubuntu/axiom-splinter-wal-off-A-5b.20260921.0jmn41s8`,
USER unit `axiom-ycsb-postload-splinter-wal-off-a-5b-20260921-0jmn41s8.service`,
started02:24:04Z, service299904/ticks45424555; native300142/ticks45431073,
wrapper300139. Fresh rawNVMe2,5B/1B-A,20load/96run,6GiB unified cache,
1128GiB arena, WAL OFF confirmed native use_log=0, direct io_flags16450.
Same pinned binary382e17/libraryf78eaf... as original6GiB comparison.
1M/100k-A serial qualification PASS including normal close/reopen,
qualification/fresh-result.json and all6 qualification hashes checked by
runner. No qualification result is a5B score. Full load began02:25:08Z;
181118021 records/30s=6037267 inserts/s, sampled current RSS7.790GiB,
EARLY only. No final load, workload, cleanup or process HWM yet.

Queue o50rm_7z active_engine=splinter, completed={axiom,rocks}. No stop
authority applies. Continue40-50s reports through full completion/validation;
then deliver the WAL-off comparison including final HWM and cleanup.
Root free1253785600 bytes, NVMe1 free911347896320 at02:22Z. Two approved
BF payloads remain deleted with all evidence retained; no further deletion
approved. Latest side question "how goes it" answered; monitoring continues.

## 2026-09-22 00:45Z LIVE: Axiom COMPLETE/PASS; Rocks loading

Axiom iqbcm8b3 finished5B load1427.16s/3503450 inserts/s;1B A
629.509s/1588540txn/s; cleanup8.19129s. Whole-process GNU-time HWM7758232KiB
(7.399GiB). READ499997565/UPDATE500002435. Native exit0, validation PASS,
completed-results.sha256 all6 PASS. Queue records the validated summary.
Compared with saved logged A, load+10.7%, A+3.1%; single-run variability caveat.

ACTIVE ROCKS root
`/home/ubuntu/axiom-rocks-wal-off-5b.20260921.fvi6h1c2/runs/rocks-A.Y8E3XO74`.
USER unit `axiom-ycsb-range-e-waloff5b-rocks-A-20260922T004357Z-Y8E3XO74.service`,
started00:43:57Z, service237619/ticks44823963; native237748/ticks44830685,
wrapper237745. Fresh5B/1B-A,16load/96run,64KiB cache, unlimited FDs, direct
reads and flush/compaction. Native log ROCKS_WAL enabled=0 sync=0. At10s
14251039 loaded,1425104/s, early only. No stop authority applies.

NVMe1 retirement finished with1704642498560 bytes free (1.550TiB), satisfying
the unchanged1.5TiB guard; both exact approved payloads gone, all results kept.
Older trial retained-results-20260922.sha256 all9 PASS. No other deletion is
approved. Root free1267855360 bytes before Rocks load; continue monitoring.

Read-only helper in queue o50rm_7z, `read_only_progress.py RESULT_ROOT`, is a
copy of the proven Axiom helper with only ROOT changed to explicit argv[1].
It reads run.log/tracked status/sampler files only, never database files;
reports phase counts and recent/cumulative rates plus sampled current RSS.
Frozen runner/queue scripts unchanged. Splinter6GiB qualification and full
5B/1B-A remain queued after Rocks. Continue40-50s updates; don't end for side
questions or treat this intermediate completion as finishing the campaign.

## 2026-09-22 00:37Z LIVE: Axiom workload A; two-file retirement approved/done

User explicitly approved the two exact Bf-Tree payload deletions requested
below. Both unlinked00:36:49Z after terminal-state, identity and no-owner
checks. All root results/logs retained; complete BF bundle hashes PASS before
and after. Receipt in queue o50rm_7z:
`BFTREE-DATABASE-RETIREMENT-20260922T003649Z.md`. Earlier pending-approval
notes are historical; no further deletion is approved. Space reclamation was
still advancing00:36:59Z; Rocks1.5TiB guard unchanged.

Same Axiom iqbcm8b3/native189712.5B load finished1427.16s at3503450 inserts/s;
A353248505/1B at220s,1605675/s cumulative,1609629/s last60s, RSS6.853GiB.
Workload/cleanup/full validation still pending. Load showed an active
compaction/flush low-insert interval around3.956B before resuming; no engine
change or stop. Continue monitoring/reporting through A and serial Rocks,
Splinter successors. No new stop request applies to any of these.

## 2026-09-22 00:10Z LIVE: WAL-off Axiom loading; Bf-Tree fully complete

BF native finished normally00:07:55Z; authorized80GiB full validation/hash
PASS00:07:58Z. Final load773,773 inserts/s (6461.85s), A1,028,160txn/s
(972.616s), cleanup1074.08s (17m54s), whole-process HWM73,915,232KiB
(70.490GiB). No missing/failed ops. Source:
`/home/ubuntu/axiom-bftree-5b.20260921.cvdblfnf/rss80-result/WORKLOAD-VALIDATION.json`.
Old arm's FAILED flag is ONLY superseded67.3GiB post-exit RSS rejection,
not engine failure. Native exit0. Stop request first tool observed00:08:38Z
arrived after completion; NO stop issued. Exact target/receipt retained as
`runs/A/STOP-REQUEST-20260922T000838Z-NOT-EXECUTED.md`. This request does NOT
apply to successor Axiom or authorize file deletion. User notified clearly.

USER queue o50rm_7z/PID187101 active RUNNING/engineaxiom. It verified the
frozen80GiB bundle and reran full validation before launching the successor.
Active root `/home/ubuntu/axiom-wal-off-A-5b.20260921.iqbcm8b3`, USER unit
`axiom-ycsb-postload-wal-off-axiom-a-5b-iqbcm8b3.service`, systemd start
00:08:11Z/tracked start00:08:12Z, service189509/ticks44609312,
native189712/ticks44616124, wrapper189709. RawNVMe2 fresh5B/1B-A,
WAL OFF,16load/96run,64KiBmicrocache, exact latest-policy binary52ef27...
At10s75,124,870 loaded,7,512,487/s; EARLY only, not final/steady rate.
Monitor via this root's progress.py and queue campaign-status.json.

Rocks then Splinter still pending; two-file NVMe1 retirement permission
remains UNAPPROVED. The cleanup-only stop instruction does not grant it.
No payload has been deleted. Disk targets/space condition are recorded below.

## 2026-09-22 00:03Z CURRENT: new detached Axiom -> Rocks -> Splinter queue

User explicitly redirected next runs to Axiom, Rocks and Splinter, each fresh
5B load /1B workload A, WAL OFF. This supersedes the prior immediate
paper-ratio Bf-Tree ordering below; no larger native-capacity patch is approved
or underway. User explicitly renewed continuous monitoring/throughput reports.

ACTIVE USER queue `/home/ubuntu/axiom-wal-off-followups.20260921.o50rm_7z`,
unit `axiom-ycsb-wal-off-followups-20260921-o50rm-7z.service`, started
2026-09-22T00:01:55Z, PID187101/ticks44571736. Tracked-service.status recorded;
campaign-status.json WAITING_FOR_BFTREE. Bound to exact cvdblfnf arm134604,
native134612 and headroom finalizer147309. Frozen hashes PASS. New source
supports separately authorized80GiB validation bundle while rejecting other
native failures/replacements; reruns full frozen validator after successful
native cleanup. Explicit order Axiom -> Rocks -> Splinter. 36 tooling tests
PASS, including both serial orders, unchanged native failure rejection,
counts/cache/WAL and headroom checks. No heavy build or benchmark overlap.

BF load completed23:33:48Z:5B/6461.85s=773,773 inserts/s. A completed
23:50:01Z:1B/972.616s=1,028,160txn/s, reads499,982,101/updates500,017,899.
Best recorded60s1,254,562.25/s; best10s1,313,621.1/s. NOT a whole-run
validated result yet. Native destructor still running. At00:02:49Z cleanup
~768.6s,107.94GiB host reads since close,143.3MiB/s recent; one thread.
Native Drop serially reads disk-only leaves for an assert before deallocation
(tree.rs:78 -> mini_page_op.rs:450/388). Not WAL/checkpoint activity.
Sampled HWM70.49GiB; authorized80GiB guard RUNNING, finalizer waiting.
Full details/live paths in BUFFER64G.md. No stop request applies.

Successors reuse Axiom packet iqbcm8b3 and qualified Rocks build3bf400ox;
Axiom/Rocks64KiB microcaches,16load/96run; Splinter6GiB,20load/96run.
Splinter bounded WAL-off correctness/reopen qualification runs serially
before its5B arm, not while BF is timed. No competitor payload was touched.

DISK AUTHORITY PENDING: only~200GiB free onNVMe1; Rocks requires1.5TiB.
Asked ordinary-chat permission to remove ONLY these two files, keeping all
root artifacts: current `/mnt/nvme1/axiom-bftree-5b-cvdblfnf-A.n04k1qbx/database`
AFTER full cleanup/validation, plus stopped trial
`/mnt/nvme1/axiom-bftree-5b-mgp3eryx-A.791pw_w9/database`.
No approval yet as of00:03Z. The request to continue monitoring is NOT deletion
approval. Queue contains NO deletion/retry/stop logic and will halt before
Rocks if space is still unavailable. Axiom can run first on rawNVMe2.
Read-only stat: both dev66310,owner1000,nlink1. Current inode8372524236,
size1374389534720; old inode5641661268,size115570069504,allocated115353092096.
Old tracked status STOPPED19:33:33Z by19:32:52Z request, incomplete/no score;
these facts do not independently authorize deletion. Recheck exact identities,
terminal state/no owners and retain hashed results before any approved removal.

22:50Z latest: cvdblfnf native still loading3.825676553B/5B at3850s,
993,682/s overall,518,372/s last60s,RSS/HWM67.303GiB. It has crossed the
old67.3GiB cap and continues normally under explicitly authorized80GiB guard.
Same native134612,arm134604,guard145958,postprocessor147309; no restart/errors.
Expect old frozen worker's post-exit RSS rejection, with full authorized
validation in rss80-result afterwards; this is NOT an engine failure.
Continuous monitoring explicitly renewed; no other engine or capacity patch
authorized/started. See BUFFER64G.md for live status paths and next actions.

22:25Z headroom finalization now detached/tracked too: system unit
axiom-ycsb-native-calibration-bftree-final80-cvdblfnf.service,
PID147309/ticks43989847, start22:24:56Z, root cvdblfnf/rss80-result.
WAITING_FOR_NATIVE_COMPLETION; no benchmark control/data writes. It retains
original frozen results and any old67.3GiB post-exit policy rejection, requires
successful native/time exit0, and performs full5B/1B correctness/cleanup/DIO/HWM
validation with only the authorized RSS ceiling/profile changed in a separate
derived bundle.32 tests PASS. Active native/guard unchanged. See BUFFER64G.md.

22:21Z CURRENT: cvdblfnf native run UNCHANGED, but user explicitly authorized
more RSS watchdog headroom at22:17:24Z. New effective ceiling80GiB, buffer64GiB.
New guard axiom-ycsb-native-calibration-bftree-watch80-cvdblfnf.service,
PID145958/ticks43965806, ready22:20:56Z. Live guard status now under
/home/ubuntu/axiom-bftree-5b.20260921.cvdblfnf/watchdog80g/campaign-status.json.
Old controller134597 stopped with tracked helper22:21:29Z after guard-ready
and cgroup isolation checks. Native134612/ticks43756876 and arm134604 unchanged;
NO benchmark stop/restart. At2120s2.766754299B,1.305M/s cumulative,783k/s recent,
66.55GiB RSS/HWM. All original frozen inputs intact. Need authorized post-run
validation because original worker still has superseded67.3GiB post-exit check;
see BUFFER64G.md. Paper-ratio native-capacity modification NOT approved.

22:02Z latest cvdblfnf/A: 1.729836863B/5B at960s,1.802M/s cumulative,
1.118M/s last60s,RSS/HWM65.37GiB; same live IDs, no new stop request.
Final full matched interval 1.4-1.5B: 64GiB1.159M/s vs8GiB285k/s
(4.066x), host-write712.460 vs5151.755 B/insert, CPU6.9433 vs18.3778us.
Partial higher-memory load, not final5B/A. Initial~2.5M/s held until~1B
keys/400-410s; logical142GB=132.248GiB, cache/logical48.394%. Buffer-fill
transition, not universal threshold. BUFFER64G.md contains exact evidence.
Continuous monitoring and 64 -> higher-paper-ratio -> other-engine order
unchanged; exact higher-capacity method still unresolved.

21:55Z latest cvdblfnf/A: 1.205737371B/5B at520s,2.319M/s cumulative,
1.609M/s last60s,RSS/HWM64.75GiB; buffer filled, guards healthy. Matched
1.1-1.2B after fill:1.600M/s vs326k/s with8GiB (4.909x), host-write B/insert
486.643 vs4408.370 (89% lower), CPU5.9583 vs17.5645us (66% lower). Larger
memory partial load only; no completed5B/cleanup claim. Active identities
unchanged. Continue monitoring; higher paper-ratio test still next, with its
exact capacity method unresolved. See BUFFER64G.md for full current state.

21:47Z CURRENT STATE supersedes earlier live/pending identities below:
ACTIVE 64 GiB root /home/ubuntu/axiom-bftree-5b.20260921.cvdblfnf, start
21:46:06Z, controller134597/ticks43756856, service134604/ticks43756866,
native134612/ticks43756876, wrapper134611/same. System arm unit
axiom-ycsb-postload-native-bftree-a-5b-cvdblfnf.service. No stop authority
applies. Same binary/5B-load/1B-A/96clients/142B/WAL-off/DIO/preallocation;
only buffer64GiB and RSS guard67.3GiB changed. At80s204.188M loaded,
2.552M/s overall,2.560M/s last60s,RSS/HWM12.74GiB; still filling buffer.
User explicitly requests another higher paper-ratio Bf-Tree run after64,
before other engines. No new other-engine successor queue launched.
Old8GiB p5ygpuju/A stopped by21:41:26Z under request21:40:55Z; partial
1.58410328B/3470s=456514/s,last60s277789/s,sampledHWM9.49765GiB;
noA/cleanup. Its exact1.25TiB disposable file retired21:45:15Z; allresults
retained,20artifacts hashed/PASS. Oldqueue3g72540n HALTEDasexpected.
Continuous monitoring remains requested: do not end for a side question or
provisional update. Full current handoff/ratio-method issue: BUFFER64G.md.

21:36Z current: p5ygpuju/A still loading, 1.503538575B/5B at 3,180s,
472,811/s cumulative, 289,527/s last60s, RSS/HWM 9.4617 GiB. Same active
identities/guards/queue3g72540n; no errors or swap. User asks about much more
cache. Recommended 64 GiB native and asked whether to replace this run while
preserving results and retiring only its disposable database. NO approval
received yet; no stop, deletion, config change or replacement has occurred.
Continue active monitoring of the unchanged 8 GiB run; a side question never
ends monitoring. Full proposal/ratio/authority detail in BUFFER8G.md.

21:19Z latest: user explicitly requires ongoing active monitoring, not ending
the turn after a provisional status; side questions do not cancel it.
p5ygpuju/A 1.188010815B at 2,120s, 560,382/s cumulative, 312,845/s last60s,
RSS/HWM 9.2694 GiB; exact identities unchanged, guards healthy, no errors or
swap. Successor 3g72540n WAITING_FOR_BFTREE. Last full matched old-control
interval 1.0-1.1B is 355,602 vs 227,298/s (1.5645x); 39.6% fewer host writes,
26.1% less CPU/insert. Full evidence/monitoring instructions in BUFFER8G.md.
Continue interruptible waiting/polling through load/A and the authorized
serial queue; no new stop, retry, deletion or configuration authority.

21:10Z latest read-only monitoring: p5ygpuju/A 1.008766224B/5B at 1,590 s,
634,444/s overall, 402,746/s last60s, RSS/HWM 8.97 GiB. Still loading with
the same identities and configuration; no stop/retry/deletion. Time to 1B
26m05.1s versus 41m31.6s in saved partial 4 GiB run. 900M-1B interval
391,605 vs 250,731/s (1.562x), host writes 41.2% lower and CPU/insert
26.0% lower. Amplification still grows; partial larger-memory load only.
User's update/fixed-width/cache-ratio questions were checked against native
code and paper; evidence and limitations recorded in BUFFER8G.md. Current
fixed-width run unchanged. Full 5B/A comparison remains unfinished; active
guard/controller and successor 3g72540n continue the authorized serial queue.

20:57Z latest read-only monitoring: p5ygpuju/A 670.660458M/5B at 790 s,
848,937/s overall, 487,769/s last60s, RSS/HWM 8.70 GiB. Same live identities.
Matched 500-600M interval: 583,441/s with 8 GiB vs 346,068/s with 4 GiB
(1.686x); host-write bytes 2,433.670 vs 4,423.499 per insert (45.0% lower),
CPU 13.1777 vs 18.9868 us/insert (30.6% lower). Rate still declining with
scale; this is a larger-memory partial load, not a completed 5B/A score.
Controller/arm are SYSTEM units; successor 3g72540n is a USER unit, active
WAITING_FOR_BFTREE. Guards healthy, no swap, ~200 GiB NVMe and 1.30 GiB root
free. No run/config change, stop, retry or deletion. Next matched checks:
700M and 1B; all prior limitations and unfinished parent objective persist.
See BUFFER8G.md for interval evidence and current exact identities.

20:46:57Z latest measurement: p5ygpuju/A301.064M/5B at200s,1.505M/s overall,
887k/s last60s,HWM8.29GiB. Matched200-300M after buffers full:1.006M/s vs622k/s
with4GiB;host-write bytes1138vs2266/insert;CPU8.60vs14.24us/insert. Promising
interval evidence, still degrading with scale; not a completed5B/cleanup score.
Same active run/queue identities and no new stop authority. See BUFFER8G.md.

20:45Z CURRENT STATE supersedes all older live identities below. User approved
exact bwy6tded/A stop + single-database retirement at20:39:56Z. Stopped, logs
retained/hashed,1.25TiB disposable file removed after identity/shutdown checks.
Old result1.116654037B/3010s,370981/s; incomplete, no A/cleanup score.
NEW ACTIVE8GiB run `/home/ubuntu/axiom-bftree-5b.20260921.p5ygpuju`, start20:43:33Z,
service115040/ticks43381539,native115048/ticks43381550; controller115033/ticks43381528.
Unit `axiom-ycsb-postload-native-bftree-a-5b-p5ygpuju.service`. No stop approval
applies. Same binary/workload/preallocation; only buffer4->8GiB and RSS guard
7.3->11.3GiB changed. Live O_DIRECT/WAL-off check PASS. At110s214.26M loaded,
1.948M/s overall,1.332M/s last60s,HWM8.19GiB. Not a steady/full-score claim.
NEW ACTIVE successor queue3g72540n,PID115676/ticks43386993,start20:44:28Z,
WAITING_FOR_BFTREE; exact new identities then Axiom->Splinter->Rocks. Old queue
izya36vk HALTED as expected. Full current handoff/receipts/early matched-count
evidence: BUFFER8G.md. Parent comparison remains unfinished; no other deletion.

20:38Z newest state: user authorized an8GiB buffer. Repository runner/validator
support is implemented,27tooling tests PASS; same binary/workload, explicit
`buffer8g_rss11p3g_20260921` profile with old3.3GiB non-buffer allowance.
NO replacement started. Stop + retirement of bwy6tded/A's exact private1.25TiB
test database was requested in chat and still awaits response; no old approval
applies. Active4GiB arm and its follower remain unchanged. Only~200GiB free.
New settled3s metadata-owner capture is usable:88.81%exclusive acquisitions
are timestamps;~3.6us holds vs~1ms acquisition waits. Earlier unguarded owner
captures failed consistency checks and are not used. See latest section in
PREALLOCATION-SCALE-DIAGNOSIS.md for evidence, caveats, IDs and executable next
action. No engine patch, mount/file-flag change or payload deletion this turn.

20:18Z read-only scale update: bwy6tded/A remains RUNNING, exact identities
unchanged; 774.15M/5B loaded at1620s,477.9k/s cumulative,285.9k/s last60s,
RSS/HWM4.76GiB. Queue izya36vk remains WAITING_FOR_BFTREE. No new stop or
native-buffer change authorized. See PREALLOCATION-SCALE-DIAGNOSIS.md:
600-700M interval35.52x host writes /74.44x total R+W versus142B records;
4GiB is the largest stock power-of-two buffer below the total RSS target.
New5s capture has no exclusive IOLOCK acquisitions but substantial metadata
ILOCK acquisition time; not all owners captured. Do not call all degradation
unavoidable or pure device saturation. Parent comparison still unfinished.

Updated19:54Z. NEW CURRENT STATE supersedes the historical details below:
user approved stopping mgp3eryx/A at19:32:52Z; tracked helper stopped it19:33:33Z.
Last heartbeat554,878,696/2440s,~227,409/s; incomplete, not a5B/A score. Its
controller and exact-bound follower queue muzv0jm6 are now HALTED, as expected;
no follow-up engine ran. All payloads retained. No old stop request applies
to a replacement. See PREALLOCATION.md for evidence/implementation/tests.

Startup-only adapter preallocation is implemented. Gate lybt516o PASS19:40:57Z
for CRUD/scans/deletes/snapshot reopen/no-snapshot close,512MiB reservation,
32MiB buffer,96clients. Native build frozen on root.
COMPLETED bounded screen2l7o3knw:200M/20M-A,64GiB disk reservation,4GiB buffer,
original142-byte records/96clients/16KiB/4..2048/IoUringBlocking/WALOFF.
PASS19:46:14Z:load1,377,680/s;A708,896/s;cleanup30.4411s;HWM4.239GiB.
Matched control load0..200M speedup4.472x and100..200M4.206x;CPU/insert and
device bytes/insert almost unchanged.5s capture:602,171 shared acquisitions,
zero exclusive;4.734341 summed seconds in acquisition versus~373 previously.
Different capture scale/I/O rate; instrumentation disclosed. Details and
caveats:PREALLOCATION-RESULT.json. Not a5B result or matched WAL-off A speedup.

ACTIVE full5B root `/home/ubuntu/axiom-bftree-5b.20260921.bwy6tded`:
controller `axiom-ycsb-native-calibration-bftree-sweep-bwy6tded.service`,
started19:50:24Z,PID97643/ticks43062626.
Arm `runs/A`,unit `axiom-ycsb-postload-native-bftree-a-5b-bwy6tded.service`,
same startUTC,service97650/ticks43062637,native97658/ticks43062647,
wrapper97657/ticks43062647. No stop request applies.
Scratch `/mnt/nvme1/axiom-bftree-5b-bwy6tded-A.ty6_l6k8/database`.
5B/1B-A,142B,96clients,4GiBbuffer,16KiB/4..2048/IoUringBlocking,WALOFF,
snapshotsOFF,RSS7.3GiBguard. Adapter-only startup reservation1.25TiB;
allocation0.29585s INCLUDED in load timing. Native algorithms unchanged.
At200s234,241,184 inserts,1,171,206/s overall,776,827/s last60s,4.23GiB RSS.
Label "Bf-Tree with startup preallocation"; no documented upstream
preallocated-file recommendation was found. Reserved bytes are not RAM or
written-data footprint. Current native backend uses one leaf data file.

ACTIVE successor queue `/home/ubuntu/axiom-wal-off-followups.20260921.izya36vk`,
user unit `axiom-ycsb-wal-off-followups-20260921-izya36vk.service`,
started19:52:22Z,PID98673/ticks43074455,WAITING_FOR_BFTREE confirmed19:52:52Z.
Bound to bwy6tded's exact identities; validated completion only, then
Axiom -> Splinter -> Rocks. Reuses prepared Axiom packet iqbcm8b3.
No retries/stops/deletions. Failed/stopped/replaced BF halts this queue.

Rocks thin WAL-off adapter BUILT/TESTED between benchmarks:
`/home/ubuntu/axiom-rocks-wal-off-build.20260921.3bf400ox`,statePASS,
ycsb SHAd474b371c4184ccbcb5624cb856555506aee170f33cf1bf89d91dcad41dc4656.
Same native archive/core,65536-byte microcache; native/core not rebuilt.
WAL bytes0->0 when off and0->272470 when on;CRUD/flush/reopen PASS.
New queue hashes/reuses this build. Splinter qualification remains scheduled.
Rocks1.5TiB startup-space rule remains: retained BF/old payloads mean explicit
payload-retirement approval will be needed; queue HALTs rather than deletes.
Future variable-size evaluation recorded in PREALLOCATION.md; do not change
the current fixed-size comparison. No commits/pushes or payload deletions.

Latest campaign user: "let's disable WAL everywhere, starting with
them... and then we can run wal-disabled workload A at 5B for axiom, rocks,
and splinter as well". This supersedes older WAL-on-only restrictions.

Parent objective: verify native WAL-off Bf-Tree, then obtain separate fresh
5B workload-A results for Bf-Tree, Axiom, RocksDB and Splinter. Original
142-byte engine records, 1B A transactions, 96 workload clients, existing
engine-specific load clients/cache/memory configuration. Keep Axiom/Rocks
64 KiB microcache and Splinter 6 GiB cache for the existing comparison tier.
Do not silently replace logged historical results or claim equal durability.
The earlier Bf-Tree A-F objective is unfinished; this new A comparison is the
immediate authorized priority. No WT/Lean or fresh logged control requested.

Small WAL-off diagnostic and standard-record correctness gate are complete.
The diagnostic is a causal WAL test, NOT a 5B score or exact paper reproduction.
Current full5B Bf-Tree A load is running; see new live XFS diagnosis below. Keep all
workload runs detached, identity-bound, resource-monitored and non-overlapping.
No heavy rebuilds during timed benchmarks. Sources/results on root;
only reproducible database/build payloads on ephemeral NVMe.

## Current exact state

WAL-off C++/Rust adapter build PASS; 20 tooling tests PASS, including new
reject-WAL-file/descriptor checks. Upstream native tree/WAL source unchanged
beyond the two previously disclosed scan/ring correctness patches. Default
adapter logging remains true; new runs explicitly set bftree.wal_enabled=false.
Frozen build:
`/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ/build-explicit-wal-off-20260921`.

Completed PASS gate `/home/ubuntu/axiom-bftree-gate.20260921.ke8v0jbc`, unit
`axiom-ycsb-native-calibration-bftree-gate-ke8v0jbc.service`, launched18:46:32Z,
scratch `/mnt/nvme1/axiom-bftree-gate.57nunimc/database`.
32-byte profile, 16 KiB pages, min4/max2048, IoUringBlocking, WAL OFF,
2M records / 32 MiB buffer; create/recover/create_no_snapshot.
Finished18:46:50Z, inactive/MainPID0/exit0 verified before replacement.

COMPLETED WAL-off screen `/home/ubuntu/axiom-bftree-screen.20260921._hx0p4o9`,
unit `axiom-ycsb-native-calibration-bftree-screen-_hx0p4o9.service`, plus
same-stem `-guard.service`. Started18:47:49Z; service75915/ticks42687127,
native75930/ticks42687136, wrapper75929/same ticks. NO stop request applies.
Scratch `/mnt/nvme1/axiom-bftree-screen._4exll5d/database`.
200M/20M A,32-byte profile,96 clients,16KiB/min4/max2048,4GiB buffer,
IoUringBlocking, snapshots OFF, normal cleanup; only WAL enabled->disabled
versus `kwdgcms6`. At40s88,105,480 inserts/2,202,637/s (recent3,094,611/s).
Direct data/no WAL descriptor check PASS; data and WAL cached bytes zero.
Finished18:50:40Z, strict/hash PASS; both services inactive/MainPID0/exit0.
Final load148.252s/1,349,050 inserts/s (3.316x logged); A21.2712s/940,239
transactions/s (2.570x); normal cleanup0.535478s; HWM4,246,676KiB.
CPU730.67user+188.78system=919.45s versus logged5959.49s (-84.57%).
Read/updatep99 985.09/19.57us. Zero failures/missing keys/major faults.
Data6,681,534,464B; no WAL file or WAL cache. Retained payload, no deletion.
Matched100-200M:1,041,159 vs378,591/s; CPU4.296 vs28.592us/insert;
data-device reads76.6 vs75.5B/insert; all-device writes90.7 vs210.6B/insert.
Small-record32KiB leaf assertion remains separate; no tree algorithm changes.

5B controller now supports an explicit `wal_off_5b_A_20260921` profile:
A only, original142-byte records,5B load/1B A,96 clients,4GiB buffer,
7.3GiB process RSS cap,64GiB disk floor,1.25TB initial no-WAL headroom.
Legacy logged A-F remains separately validated. Standard-record gate required
before 5B; small-record diagnostic gate explicitly rejected.

Standard142-byte WAL-off gate `qz9go_wq` PASS18:51:44Z, including fresh
CRUD/scans, no-WAL descriptors, clean snapshot/reopen and snapshot-free close.
Service inactive/MainPID0 and hashes verified before campaign preparation.

CURRENT full5B A:
- Root `/home/ubuntu/axiom-bftree-5b.20260921.mgp3eryx`.
- Controller `axiom-ycsb-native-calibration-bftree-sweep-mgp3eryx.service`,
  started18:52:52Z, PID79188/ticks42717467.
- Arm root `runs/A`, unit `axiom-ycsb-postload-native-bftree-a-5b-mgp3eryx.service`,
  started18:52:53Z, service79195/ticks42717477,
  native79203/ticks42717488, wrapper79202/same ticks.
- Scratch `/mnt/nvme1/axiom-bftree-5b-mgp3eryx-A.791pw_w9/database`.
- 5B load/1B A,142-byte pairs,96/96clients,4GiB buffer,16KiB/min4/max2048,
  IoUringBlocking data, WAL OFF, native snapshots OFF, normal cleanup.
- No stop request applies. Controller enforces RSS7.3GiB, no swap,64GiB free
  NVMe and384MiB root floor. All artifacts/source frozen on root.
- At20s10,328,350 inserts/516,418/s, still early; not comparable to32-byte load.

## Live WAL-off large-record slowdown: XFS growing-file IOLOCK

User asked why performance was rising, then whether a prewritten file or bare
device was needed. Latest at510s166,650,415 loaded,326,766/s cumulative,
241,511/s last60s,4.18GiB RSS,2.69CPU cores. Initial small rise was NOT sustained.
Matched live20-80s:547,026/s,290read/348written device bytes per insert,
RSS2.54GiB at80s. At120sRSS3.89GiB; after buffer fills290-350s:244,989/s,
887read/1,078written bytes per insert,2.35CPU cores,device avgqueue4.99.
Device metrics are all-device traffic, not native logical bytes.

Two /proc thread snapshots:80-83 io_uring workers at xfs_ilock;94-95 clients
at io_cqring_wait. Sample blocked kernel stack is xfs_file_dio_read -> xfs_ilock.
5-second identity-bound capture `runs/A/diagnosis-xfs-locks.{bt,txt}`:
11,261 IOLOCK_EXCL acquisitions, all from xfs_file_dio_write_aligned;
11,100 matched releases/demotions,2.323 summed seconds holding exclusive.
Summed thread wait:38.949s exclusive write,159.322s shared read,
174.529s shared write (~372.8 thread-seconds in5s; not wall-time share).
No lost-event report. This short diagnostic perturbed timing and is disclosed.

Specific3s discriminating capture `diagnosis-xfs-eof.{bt,txt}`:
8,577 exclusive acquisitions with captured write context: ALL start beyond
live i_size; zero within EOF.18 contextless acquisitions (coverage caveat).
Inode5641661268 matches the exact live database. Typical gaps64-256KiB.
This identifies growing-file exclusive IOLOCK, not merely a generic waitsite.
Native IoUringVfs opens O_DIRECT ordinary file, no preallocation; OffsetAlloc
reserves offsets with fetch_add and initializes next offset from file length.
Concurrent writes beyond EOF therefore generate XFS zero-gap/EOF barriers.
Linux xfs_file_write_zero_eof confirms upgrade to exclusive on ki_pos>i_size.

Candidate: reserve/size the data file while keeping the native logical allocation
cursor at the true start. Naively precreating a large file is WRONG: native opens
it with cursor at its length, and our safe adapter refuses existing databases.
Raw device is not required to eliminate EOF growth; cannot just change path.
No file growth/preallocation mutation was made to current live benchmark.
At19:02Z asked user plain chat for permission to stop this exact current arm and
replace it after a bounded preallocation correctness/performance check.
NO APPROVAL RECEIVED YET; no stop receipt applies. Continue other-engine prep.

At19:25Z current5B arm still running,467,272,836 loaded at1940s;
240,862/s cumulative,187,348/s last60s,HWM4,650,380KiB(~4.44GiB).
User subsequently said "Good fucking lord... this is so bad"; that is NOT an
explicit stop authorization. Do not carry earlier stop receipts forward.
No Bf-Tree preallocation mutation/build/test has happened. A clean candidate
could reserve the data file AFTER BfTree::with_config initializes its offset
allocator and BEFORE returning the handle to client threads. This can live in
the adapter startup rather than change native tree/allocator algorithms.
Snapshot recovery uses the independent snapshot file, not the reserved data
file; still require existing byte-readback/scans/delete/reopen correctness gate.
If approved: stop exact current arm with tracked stop helper, let its controller
and the bound follow-up queue become terminal; prepare/gate preallocation and
compare against current normal142-byte WAL-off load progression. Never mutate
this live data file to combine two provisioning regimes in one score.

## Follow-up engines: implemented preparation, active detached queue

ACTIVE user service `axiom-ycsb-wal-off-followups-20260921-muzv0jm6.service`,
root `/home/ubuntu/axiom-wal-off-followups.20260921.muzv0jm6`,
started19:25:32Z, PID90240/startticks42913466. Confirmed active and
`campaign-status.json` WAITING_FOR_BFTREE19:25:47Z. It binds the exact current
Bf-Tree identity; a failed/stopped/replaced run halts the queue and cannot
authorize successors. No stop/retry/payload-delete logic in this controller.

After full validated Bf-Tree completion, queue builds/tests thin Rocks adapter,
then runs Axiom -> Splinter -> Rocks, serially. Raw-device arms precede Rocks
so they can complete even if retaining Bf-Tree data leaves insufficient NVMe1
space. Rocks retains original1.5TiB free-space admission; that will likely
require explicit payload-retirement approval. Nothing is deleted automatically.

Axiom prepared (not launched):
`/home/ubuntu/axiom-wal-off-A-5b.20260921.iqbcm8b3`,
unit `axiom-ycsb-postload-wal-off-axiom-a-5b-iqbcm8b3.service`.
Exact latest-policy ycsb SHA52ef27aac6134816ad9bab58a547c0afc8c42307cfcd62532ce32f5577dfadfd,
16/96clients,64KiBcache,original environment/properties +axiom.disable_wal=true.
Adapted previously proven raw runner; only campaign identity/WAL and root
artifact startup floor2GiB->1GiB changed (root has~1.5GiB; no DB data on root).
Actual latest raw owner is completed Splinter5GiB F:
`/home/ubuntu/axiom-splinter-5g-af-5b.20260920.zrzhi2FM/runs/F`,
exit0/validationPASS/permissionsrestored04:57:26Z; do not mistake parent
controller's old E HALTED status for the manually launched successful F.

Rocks adapter source edits only in `/home/ubuntu/axiom-cpp`:
`third_party/YCSB-cpp/rocksdb/rocksdb_db.cc` adds strict
rocksdb.disable_wal=true|false(defaultfalse), native WriteOptions.disableWAL,
rejects mixed shared policies and off+sync, resets per-database write options,
prints effective ROCKS_WAL. Existing microcache changes remain preserved.
`bench/test_rocks_microcache.cc` tests off/on, invalid/conflicting properties,
unchanged65536cache, actual WAL byte-growth, put/update/delete, flush/reopen.
SOURCE WRITTEN, NOT YET COMPILED/RUNTIME-TESTED while Bf-Tree is timed.
`build_rocks_wal_off.py` will relink only adapter/test with exact archived core
objects, native jemalloc/O3 library and Hdr archive; no native/core rebuild.
Archived microcache source/core provenance root:
`/home/ubuntu/axiom-5b-af-microcache64.20260918.owWgH9vN/provenance`.

New checkpoint tools: build_rocks_wal_off.py, prepare_wal_off_axiom.py,
prepare_wal_off_rocks.py, prepare_wal_off_splinter.py,
qualify_splinter_wal_off.py, follow_wal_off.py, test_wal_off_followups.py.
Splinter preparation retains exact6GiBcache/20load/96run/1128GiBarena/native
binary/library; native use_log=false in both phases. New bounded1M/100k-A
same-settings file-backed gate checks normal close/reopen and zero errors
before raw5B launch. Gate is not run yet, and is not a performance score.

`bench/validate_ycsb_5b.py` and checkpoint20260920-splinter-96-bf/validate.py
now expose explicit WAL-off acceptance while default logged checks stay intact.
Axiom off requires native config disabled, zero sync counters, no WAL pipeline
activity. Rocks off requires effective ROCKS_WAL enabled=0 sync=0. Splinter off
requires use_log=0 in BOTH native phase profiles. Frozen historical copies
are unchanged. Validator regressions2+8PASS and follower identity/count/cache/
durability gating2PASS. Bash syntax/Python syntax checks PASS. No commit/push.

NEXT: continue monitoring5B Bf-Tree. Prepare (do not concurrently benchmark)
WAL-off Axiom/Rocks/Splinter5B A using original caches and builds. No heavy
compiles during timed runs. Rebuild Rocks only between benchmark arms.
Rocks source in axiom-main is NOT the previous microcache adapter; the actual
microcache source is in `/home/ubuntu/axiom-cpp/third_party/YCSB-cpp`, with native
`rocksdb-jemalloc-o3-install/lib/librocksdb.a`. Preserve64KiB microcache;
do not silently compile the older main-tree adapter/preset. Need freeze exact
previous core/binding provenance and add only explicit disableWAL exposure.

Previous `kwdgcms6` completed normally18:45:28Z, hashes and strict validator
PASS; benchmark/guard inactive/MainPID0/exit0 verified before rebuild.
- 200M load491.597s =406,838 inserts/s.
- 20M A54.6666s =365,854 transactions/s.
- cleanup0.593271s; HWM4,247,616KiB (~4.05 GiB).
- User/system CPU1,298.53/4,660.96s; zero major faults, failed/missing ops.
- Data6,664,077,312B; WAL23,188,013,056B, both retained.
- Against matched 142-byte16KiB control `cukjr15s`: load+9.48%, A-24.10%.
  Smaller records alone did NOT fix this configuration.
- Exact-live5s49Hz CPU capture2378samples: top40 user stacks include WAL in
  1412 (59.38%), top40 kernel stacks include futex in1715 (72.12%). These
  overlap, are lower bounds from reported top40, and are not wall-time shares.
  621 user samples resolve only syscall; do not assign their parent.

## Why this is the next discriminating change

Pinned authors' benchmark never enables Bf-Tree WAL; Config default is None.
Their Rocks wrapper explicitly disables WAL. Paper section6.1 explicitly
disables logging/snapshotting/checkpointing for all baselines. Our previous
Axiom/Rocks/Splinter comparisons had logging on; native Bf-Tree was also on.

Native dependency: hold leaf exclusive guard -> shared WAL mutex -> append ->
condition-variable wait -> one background flusher writes under the same mutex
-> notify_all -> writers re-contend -> update/publication and leaf unlock.
Earlier live buffered WAL syscall capture averaged1.63us; coordination,
not the data-record byte copy alone, is the leading remaining load bottleneck.
Published supported WAL knobs are backend, segment bytes and interval only;
no async-ack/sharded/group-leader setting. Numeric tuning improved throughput
modestly but retained this dependency. WAL OFF now explicitly authorized and
removes the whole path using upstream's supported default configuration.
The next run measures actual speedup rather than assumes it from CPU shares.

## Safety / remaining work

- No stop request applies to the new gate or subsequent launches. All prior
  stopped runs' receipts are consumed; normal completions need no stop.
- Small-record 32 KiB-page gate `pf0aikrw` failed native merge/split correctness.
  Use16KiB for this diagnostic; do not disable assertions or silently patch it.
- Existing pending deletion question for four older Bf-Tree payloads is still
  UNAPPROVED. Nothing was deleted by enabling WAL-off.
- NVMe1 had ~1.7TiB free; no-WAL 5B Bf-Tree data estimate~1TB, so old2.8TB
  logged-run start reserve must be adapted transparently, retaining64GiB floor.
- Axiom and Splinter already have supported disable_wal/use_log properties.
  Verify frozen binaries/configs. Current Rocks binding lacks an exposed
  disableWAL property; add a thin explicit binding, preserve engine/harness,
  verify actual WAL absence and native option. No old payload overwrite without
  exact device/directory ownership and terminal-state checks.
