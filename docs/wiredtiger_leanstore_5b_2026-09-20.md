# WiredTiger and LeanStore evaluation: shelved with partial results

## Current: both engines shelved by user, 2026-09-21 08:25 UTC

The user redirected away from LeanStore and declined the proposed native
completion-wait patch. Exact stop receipt 08:22:43Z binds v9Z9Ex7v only:
SYSTEM unit `axiom-ycsb-native-calibration-lean-fresh-20260921-v9z9ex7v.service`,
service 4160550 / ticks 38893540, started 08:15:33Z. Guarded stop completed;
service/wrapper/native PIDs 4160550/4160563/4160564 were all absent and the
unit inactive/MainPID 0 by 08:25:46Z. No successor or native patch is queued.
All earlier active/current entries below are historical, not live work.

Last complete heartbeat: 22,956,559 inserts / 600 seconds, 38,260.93/s mean,
28,133.92/s final minute, 26,147.80/s final 10 seconds. This was a 100M-load
pilot with a 1 GiB physical data pool, not a completed 5B run. Last observed
VmHWM 1,291,452 KiB (1.231625 GiB) is NOT final whole-lifetime HWM. No A phase,
normal close, or final GNU-time result. Actual load direct-I/O/no-mmap PASS.
The fresh-only/recovery-failed limitation remains explicit. Persistent result:
`/home/ubuntu/axiom-native-calibration.20260921.v9Z9Ex7v/STOPPED-RESULT.md`;
stop identity and final retained log hashes are in the same directory.
All data retained; scratch NVMe is still ephemeral, logs/evidence are on root.

WiredTiger and LeanStore have NO completed 5B A-F scores or accepted two-tier
HWM comparison. The parent experiment was shelved, not successfully completed.
The polling-heavy CPU profile supports an implementation/configuration issue;
it does not establish a fundamental mostly-in-memory requirement. LeanStore's
[official project description](https://www.cs.cit.tum.de/en/dis/research/leanstore/)
explicitly targets larger-than-memory SSD datasets. Paper scope should state
the fixed memory/I/O regime and disclose discontinued configurations and
partial results, rather than infer architectural exclusion from poor pilots.

## Current: actual LeanStore hashed YCSB, 2026-09-21 08:15 UTC

08:21UTC progress:15,250,151/100M inserts at350s,43,571.9/s cumulative,
27,779.6/s last10s; observed HWM1,279,512KiB, NOT final. Actual load direct-I/O
snapshot PASS. One6.376s99Hz CPU capture at08:17:26--32 yielded20,512 samples,
zero lost;~77.97% self sampled cycles in native UringPoll/io_uring_submit/
peek_batch_cqe and their PLT calls, mostly eviction WritePages stacks.
Nearby device busy28--29%,queue~2.6. Synthetic extra lookup was NOT dominant.
Root CPU-DECISION.md/CPU-RESULT.md/data preserve exact scope and limitations.

Native completion loop busy-polls empty CQ then calls io_uring_submit with
zero SQEs; no wait-for-CQE. A possible native wait-policy patch using
io_uring_submit_and_wait(ring,1) was EXPLAINED and user ASKED whether to try it.
It is NOT implemented or authorized by a response yet. Keep monitoring the
current workload; do not carry the old qualification-stop into this live run.
No new engine changes, controls, recovery repairs, or replacement runs queued.

User explicitly redirected away from further qualification/audit work. Stop
receipt08:09:02Z bound ONLY Amk7eyfE/service4138129. Guard stopped it; all
service/driver/wrapper/native PIDs gone08:10:06Z. Fresh12M CRUD/ranges/full
readback/drain PASSED (445.40s total; inserts132.029s/~90.9K/s; HWM1,276,524KiB).
Large recovery FAILED: WAL replay finished, subsequent verification stalled
at1,402 records with both GSN floors0. Do not repair/retest recovery as a new
project; user asked to proceed with actual workloads. No full-qualified
result.json was fabricated. Explicit fresh-database evidence packet is in
IGxx0Ef0/fresh-database-evidence.json, with the failure/stop receipts preserved.

ACTUAL CURRENT RUN: `/home/ubuntu/axiom-native-calibration.20260921.v9Z9Ex7v`,
SYSTEM unit `axiom-ycsb-native-calibration-lean-fresh-20260921-v9z9ex7v.service`.
Started08:15:33Z; service4160550/ticks38893540; wrapper4160563/native4160564,
both ticks38893549. Normal frozen YCSB100M hashed load/10M A,96/96 clients,
1GiB data pool,64GiB virtual capacity,1MiB WAL/txn queues, native logged async
commits and actual direct-I/O/no-DB-mmap observations. Private sparse fixture
`/mnt/nvme1/axiom-native-pilot.OdmuN3c4/database`; logs/results durable on root.
1800s deadline,30s service teardown margin. NO previous stop applies.

This is FRESH_DATABASE_ONLY_RECOVERY_FAILED and a sizing/performance pilot,
NOT a5B score or accepted7.3GiB total-HWM tier. Use real hashed page/WAL growth
to size5B and check space before spending that run. No further correctness
qualification, new control, native rebuild or recovery repair is queued.
The original fresh5B A-F/7.3-and10.2GiB parent remains incomplete; WT shelved.

Zero-operation launch DP3D6Mrw failed before inserts at08:13:00Z: host
overcommit_memory=0 rejected the native3+TiB writable virtual reservation for
1536GiB data capacity. All PIDs gone; FAILED-RESULT.md retained. Current attempt
changes ONLY virtual capacity1536->64GiB (and fresh paths), no physical cache
or kernel-global setting.64GiB is sufficient for100M, not5B. A per-process
reservation correction remains needed before5B; it is not implemented yet.

## Current: LeanStore idle-worker qualification, 2026-09-21 07:56 UTC

Candidate build/gates ACTUALLY RUNNING since07:57:51Z: queue root
`/home/ubuntu/axiom-lean-idle-build.20260921.Amk7eyfE`, SYSTEM unit
`axiom-ycsb-native-calibration-lean-idle-20260921-amk7eyfe.service`, service
PID4138129/ticks38787320, build-driver4138130/ticks38787324. Result root
`/home/ubuntu/axiom-lean-qualified-build.20260921.IGxx0Ef0`, private scratch
`/mnt/nvme1/axiom-lean-build.rqmwje1t`. Frozen inputs never edited in flight.
Native I/O gates,96K CRUD/ranges/drain and fresh-process recovery PASS.12M
insert qualification in progress with16 deliberately early-finished clients;
6.50M records/62s and advancing floor. Remaining phases NOT YET PASSED.
600s per create/recover gate,40min service failsafe. No user stop applies.

User redirected to LeanStore only; WT remains shelved. Unchanged-engine
diagnostic `/home/ubuntu/axiom-lean-gsn-diagnostic.20260921.9zYaKfN7` reproduced
the larger-than-pool stall. First client exit92s; global flushed-GSN floor
froze at3,474,474 by93s; inserts stopped at10,915,831 by124s with15/96 clients
finished. Sync GSN4,529,987. Original180s deadline ended it07:52:09Z; both
bound PIDs4132230/4132231 gone and unit inactive/MainPID0 verified. No score,
successful gate, corruption claim or final HWM. Root RESULT.md preserves facts.

Candidate now implemented, not yet qualified: adapter idle-slot maintenance
using exclusive slot ownership and native empty transactions/real WAL flushes.
No native engine algorithm, WAL mode or shared harness changes. Deterministic
regression retires16 clients before80 clients exceed the1GiB pool; retain
byte-for-byte CRUD/ranges, new-thread handoff, final drain and fresh-process
recovery. A candidate passing only the insert phase is NOT a qualified engine.
Next executable action: build candidate against unchanged native archive and
run bounded96K and12M create/recover gates. Original fresh5B A-F, direct-I/O
verification and7.3/10.2GiB whole-process memory tiers remain unfinished.

## Current: WT abandoned by user, 2026-09-21 07:35 UTC

Runner lookup concluded07:40UTC: actual author WT driver and native build recipe
FOUND on GitLab (wiredtiger_vcr at ae1ee976, wiredtiger-conan at b3430e7c), via
the public keyvcr/ycsb-conan projects. Native recipe pins EXACTLY our upstream
WT11.3.1 revision05c56015a42154ac8145366678a4f8eb419b5933. Driver passes CLI
wt.config.* parameters to wiredtiger_open; it does not force direct I/O, but
can accept it. Paper-bound actual argv/config/SQL results were NOT found.
Therefore Linux page-cache use remains UNPROVED; no restart justified.
Full source copies, bounded lookup, limitations and hashes:
`/home/ubuntu/axiom-turtlekv-runner-review.20260921.7ezY9vjL/RESULT.md`.
This supersedes the earlier statement that the author WT runner was not found:
the DRIVER was found; the actual PAPER LAUNCH PARAMETERS remain missing.

WT tests are shelved. New stop receipt07:34:17Z bound VuCOirt3/service4128179
only. Guarded stop07:34:25Z; service/wrapper/native PIDs4128179/4128232/4128233
all absent and unit inactive/MainPID0 verified07:34:53Z. No successor, no WT
or Lean benchmark active. Older "active/current" entries below are historical.

Adaptive16 partial load56,518,777/100M at660s:85,634.51/s cumulative,
42,967.10/s final60s;4.26% more records than adaptive96 at the same elapsed
time. This is not a large win or complete calibration. Sampled peak RSS
7.583629608GiB, last observed VmHWM7,953,036KiB, NOT final HWM. No A phase,
normal close or GNU-time result. Input hashes and actual load direct-I/O/
no-mmap gate PASS, WAL absent. STOP-REQUEST.json and STOPPED-RESULT.md are
in `/home/ubuntu/axiom-native-calibration.20260921.VuCOirt3`; all data retained.

User permits a bounded search for TurtleKV's actual benchmark runner/WT
configuration before considering further WT work. Do not launch another WT
trial without concrete new evidence and authority. The paper's16/48GB cache
ratio does NOT explain our slower100M pilot:6GiB/(100M*142B)=45.37%, versus
about one-third raw bytes there. Paper uses Optane P4800X and explicitly
describes RocksDB direct I/O, but WT direct-I/O/mmap is unspecified. WT defaults
to buffered I/O; that is only a hypothesis about their experiment, NOT proof
of hidden cache or an invalid evaluation. Public generic run_bench.sh accepts
an externally supplied command; check paper-era history for actual WT setup.
LeanStore qualification and original5B comparison remain unfinished; the user
redirected away from WT, not a declaration that either parent goal succeeded.

## Active16-load-client trial,2026-09-21 07:23UTC

User explicitly stopped adaptive96 to test16. Receipt07:21:42Z bound ONLY
0IFSC8qK/service4124156; guarded stop07:22:02Z,all bound PIDs gone07:22:36Z.
55,185,646 inserts/690s,79,979.20/s mean,33,492.72/s final minute,+2.06% records
vs non-adaptive at690s. No A/normal close/final HWM; sampled peak7.076900482GiB.
STOP-REQUEST.json,STOPPED-RESULT.md and all data retained. Old stop is consumed.

Current root`/home/ubuntu/axiom-native-calibration.20260921.VuCOirt3`,SYSTEM unit
`axiom-ycsb-native-calibration-wt-adaptive16-20260921-vucoirt3.service`.
Started07:23:18Z;service4128179/ticks38579960,wrapper4128232/native4128233 both
ticks38579995. Deadline~07:43:18Z. Only load_clients96->16; workload clients96,
adaptive buildWISN9ccI,100M/10M A,cache/pages/dirty/WAL-off/checkpoints-off/direct
data I/O remain identical. Canonical argument comparison PASS; no rebuild.
At20s15.226M inserts: EARLY burst,not a performance conclusion. Compare against
retained adaptive96 primarily; no new control. This is still non-durable pilot
only,not a5B score or accepted memory tier. No stop applies to the current run.

## Active adaptive-mutex pilot, 2026-09-21 07:11 UTC

User authorized testing adaptive mutexes. Current root
`/home/ubuntu/axiom-native-calibration.20260921.0IFSC8qK`; SYSTEM unit
`axiom-ycsb-native-calibration-wt-adaptive-20260921-0ifsc8qk.service`.
Started07:10:22Z, service4124156/ticks38502420, wrapper4124209 and native4124210
both ticks38502454. Original1200s deadline~07:30:23Z. No prior stop applies.

Only engine build policy changes: upstream SPINLOCK_TYPE=pthread_adaptive.
New qualified buildWISN9ccI; queueBd8C5oiK/PID4121395/ticks38490938 completed
and exited07:09:19Z. All native concurrency/reopen/logged-recovery gates PASS;
generated cache/header prove adaptiveON/ordinaryOFF, Release/diagnosticsOFF.
55 offline tests PASS. Strict artifact/readiness hashes pin the new build.
An initial uncompiled candidateZ7MoTvTg was rejected because the verifier
expected STRING while the untyped CMake option remained UNINITIALIZED. Fixed
by explicit-DSPINLOCK_TYPE:STRING, not weakened verification; failure retained.

Same100M load/10M A,96/96 clients,6GiB cache,32KiB leaf,no WAL/no automatic
checkpoints,same dirty/update thresholds and1200s limit. Canonical command
comparison proves only binary/fresh DB paths differ. Actual load O_DIRECT/no
DB mmap/no-WAL snapshot PASS. At40s18.914M inserts/472.84K/s,6.52% fewer inserts
than retained TkcbvSAN at40s: EARLY, not a sustained performance conclusion.
Compare steady useful throughput, CPU cost, full close and memory; baseline's
brief intrusive profiles make small differences inconclusive. No new control.
Root evidence durable; fresh DB `/mnt/nvme1/axiom-native-pilot.Q1RiUaYM/database`
is ephemeral. Parent5B/memory-tier work remains unfinished, separately labeled
non-durable calibration only. No Lean process or workload is running.

## Latest: WAL-off pilot deadline, 2026-09-21 07:01 UTC

TkcbvSAN reached its frozen1200s limit at07:00:32Z, not an engine crash.
69,426,846/100M inserts;57,855.71/s cumulative,26,144.25/s final minute.
No A phase, normal close or final whole-life HWM. Peak sampled RSS7.408046722GiB
matches last observed VmHWM7,767,900KiB; not a completed calibration tier.
All three bound PIDs are absent; unit MainPID0, main exit07:00:33Z. No manual
stop applied. Input hashes PASS; WAL absent; all DB/evidence retained.
Run root contains FAILED-RESULT.md. No WT or Lean benchmark is now active.

Thread diagnosis below is complete for the latest user question. The four
background workers are not the only I/O issuers; the observed shared-block
mutex convoy is the next concrete target. Native adaptive mutexes are an
UNTESTED candidate, not an implemented fix or scheduled run. No engine code
or configuration changed during diagnosis. Parent5B comparison is unfinished;
the WAL-disabled partial pilot must not be reported as a logged-engine score.

## Current thread diagnosis, 2026-09-21 06:56 UTC

TkcbvSAN remains active with its original1200s deadline; no new stop or native
configuration change. At960s62,516,739 inserts:65,121.60/s average,30,305.45/s
last minute. Observed VmHWM7,767,900KiB is NOT final. No A phase; WAL absent.

Read-only diagnosis answers the user's thread-limit question: all96 clients
issue table reads AND writes; background eviction supplies only4.72% of writes.
One stack snapshot has78 clients plus3 eviction workers waiting on the same
block allocation/free mutex. A separate bounded aggregate gives244.517 summed
thread-seconds waiting in3.273s (~74.7 average concurrent waiters), not elapsed
critical-path time. CPU profile1002 samples/zero lost. Normal page pwrite is
outside this lock; extent allocation/reclamation bookkeeping is inside.
Owner-only snapshot later found the lock unlocked; exact hold/handoff costs
remain unseparated. No speedup claim or blanket engine ceiling established.

Actual Release build uses upstream-default non-adaptive pthread mutexes, not
debug code. Native pthread_adaptive is an evidence-backed UNTESTED candidate;
simply increasing the four-worker cap does not explain/fix the observed convoy.
Evidence and limitations: `/home/ubuntu/axiom-wt-nowal-thread-diagnostic.20260921.ckpDXv9O/RESULT.md`.
The latest request was diagnosis; no new native build/config change was made.
Parent WT/Lean5B comparison remains incomplete and WAL-off is separately labeled.

## Active WAL-disabled diagnostic, 2026-09-21 06:40 UTC

User explicitly requested disabling the WAL. Prior checkpoint-only Jr3uUTlc
was stopped through the guarded helper using receipt06:35:32Z, unit/PID4111586.
All bound processes were absent by06:37:27Z. Partial45,574,254 inserts/460s,
99,074.47/s average,57,215.13/s final minute;174.315GiB retained WAL. No cleanup,
A phase or final HWM. Data/WAL retained, stop receipt/result preserved on root.

**Current:** `/home/ubuntu/axiom-native-calibration.20260921.TkcbvSAN`, SYSTEM
unit `axiom-ycsb-native-calibration-wt-nowal-20260921-tkcbvsan.service`,
service4114025/ticks38323422; wrapper4114089 and native4114090/ticks38323457.
Started06:40:32Z. Same100Mload/10MA,1200s limit,6GiB cache,96/96,32KiB leaves,
no automatic checkpoints,dirty/update thresholds and data direct I/O. Only
native-setting delta is `log.enabled=true` -> `false`. The binary is unchanged.

This is explicitly **WAL_DISABLED_CHECKPOINT_ONLY** / non-durable between
checkpoints, NOT comparable as a logged-engine score. A separate explicit
wal_enabled=false plan marks status/results. Default logged plans still require
WAL; the diagnostic instead rejects WAL descriptors while retaining populated
table/O_DIRECT/no-mmap/count/error/final-close gates.52 offline tests and native
parser checks PASS. It cannot silently enter the original logged5B campaign.
No prior stop request applies. Root evidence survives instance stop, but the
fresh DB scratch `/mnt/nvme1/axiom-native-pilot.pNMNc8EI/database` does not.

At10s12.371M inserts/1.237M per second: an EARLY burst, not sustained or final.
Await later load, workload, close/checkpoint time and actual whole-process HWM.
Parent WT/Lean5B comparisons remain incomplete. No Lean process is running.

## Active checkpoint-policy trial, 2026-09-21 06:28 UTC

User authorized trying the checkpoint fix after reviewing TurtleKV's evaluation.
Fresh root `/home/ubuntu/axiom-native-calibration.20260921.Jr3uUTlc`, SYSTEM unit
`axiom-ycsb-native-calibration-wt-nockpt-20260921-jr3uutlc.service`, service
4111586/ticks38249932, wrapper4111652 and native4111653/ticks38249968.
Started06:28:17Z. Only native-setting change versus yu5VAMxe is
`checkpoint=(wait=10)` -> `checkpoint=(wait=0)`. All other engine settings,
6 GiB cache, 96/96 clients, 32 KiB leaves, dirty/update thresholds, WAL sync
mode and direct I/O remain identical. No older stop applies to this run.

Fresh100M load/10M A; a frozen1200s deadline allows final close/checkpoint work
to finish at about100K inserts/s. Deadline differs from the prior600s partial
trial; compare equal-time/record checkpoints explicitly. Native config parser
and49 offline tests PASS; actual artifact qualification is reused and rehashed.
Snapshot/log/count/whole-life memory gates remain required. Record retained WAL
and cleanup: disabling periodic checkpoints defers work, not WAL durability.
No full5B score or whole-RSS tier is accepted by this launch.

Paper review evidence: `/home/ubuntu/axiom-turtlekv-eval-review.20260921.Z2ozkXDl`.
The important actionable mismatch is automatic checkpoints disabled in their
WT profile versus our prior10s setting. Their larger400M dataset with16/48GB
caches and Optane hardware differs from this campaign; HOWEVER our bad pilot
was only100M, so the eventual5B memory ratio does not explain that observation.
Do not claim checkpoint causality or an intrinsic engine ceiling before results.

## Latest result: 32 KiB trial incomplete, 2026-09-21 06:10 UTC

Trial `axiom-native-calibration.20260921.yu5VAMxe` reached its frozen 600-second
deadline at 06:10:13Z: 45,945,187/100M load inserts, 76,575.31/s cumulative,
32,262.38/s over the last minute. No workload A phase began. All bound PIDs are
gone and the system unit has MainPID=0. This is a calibration timeout, not an
engine crash. No new user stop was applied and no successor is running.

Peak sampled RSS was 8.052864075 GiB with a 6 GiB configured cache; completed
whole-process HWM is unavailable because time.log is empty. This is NOT an
accepted 7.3 GiB tier or a scored 5B result. Equal-duration partial inserts were
9.70% above the prior 4 KiB/96-client trial, with lower observed memory, but
the prior intrusive diagnostics and incomplete runs preclude a clean speedup
claim. Larger pages alone did not resolve throughput decline.

The frozen root now contains FAILED-RESULT.md with counters, sampling limits,
exact identities and interpretation. All input hashes still pass. Evidence is
on root; private database scratch remains on NVMe and was not deleted.

The user is considering excluding WT from the campaign. That question has not
been treated as an instruction to discard results or launch another tuning run.
WT's ceiling is not established: eviction availability and checkpoint dependency
are not fully attributed, and the profile contains non-default tuning choices.
Parent comparison remains incomplete, including LeanStore's larger-than-pool
qualification. If WT is retained, resolve the eviction/checkpoint dependency
before another broad tuning trial; if deferred, the next Lean qualification
needs phase progress and flush-floor evidence for its stalled eviction path.

## Historical launch: 32 KiB leaf trial, 2026-09-21 06:00 UTC

User explicitly stopped initial WT calibration CePKIZDa05:45:15Z; guarded stop
05:45:54Z, all PIDs gone. Partial26.379M load/500s52.758K inserts/s; not a score.
Stop receipt/outcome are preserved in that root; it applies to NO successors.

Next candidate8XzYMfZF used the same6GiB cache with dirty50/80%, updates25/40%,
96 load clients instead of16 (96 workload unchanged). It expired at its frozen
600s deadline05:59:00Z:41.882M/100M load,69.804K/s cumulative,28.737K/s latest
minute,~11.045GiB observed peak. No workload phase, completed HWM or valid tier.
All native PIDs gone. Its FAILED-RESULT.md distinguishes deadline from crash.

**Current:** user-requested larger leaves, fresh root
`/home/ubuntu/axiom-native-calibration.20260921.yu5VAMxe`, system unit
`axiom-ycsb-native-calibration-wt-leaf32-20260921-yu5vamxe.service`,
service4107822/ticks38081444, native4107876/ticks38081478, started06:00:12Z.
Only leaf_page_max4->32KiB changes vs8XzYMfZF; internal/allocation remain4KiB,
6GiB cache,96/96 clients, identical logged/direct-I/O profile,100M load/10M A,
600s deadline. Actual parser and49 offline tests passed. No selected full5B tier.
At30s16.327M inserts,544K/s cumulative,380K/s last10s; EARLY not sustained.

Profiles establish table-page churn in the initial profile and an eviction
availability convoy in dirty96. Exact checkpoint/page eligibility dependency
is not fully established. One futex trace overloaded (95.85% lost) and cannot
support quantitative attribution; compressed lossless evidence and one later
successful all-thread stack snapshot are in
`axiom-wt-dirty96-diagnostic.20260921.DqsUSj2V`. Do not repeat bad capture.
No WT5B has launched. Keep working toward the requested comparison; no new
Axiom/Rocks control runs or inherited stop authorization.

## Active WT calibration, 2026-09-21 05:38 UTC

WiredTiger is running: `/home/ubuntu/axiom-native-calibration.20260921.CePKIZDa`.
System service `axiom-ycsb-native-calibration-wt-7g3-20260921-cepkizda.service`,
service PID4102164/ticks37944973; native PID4102218/ticks37945008;
started05:37:28Z. Fresh100M load,10M A transactions,16/96 clients,6144MiB cache.
This is memory/I/O calibration, not a scored5B result. Load snapshot confirms
O_DIRECT for real table/data/WAL descriptors and no database-file mappings.
At60s6,424,566 inserts completed. Full5B A--F remains next; actual whole-process
HWM, completed load/run gates and storage extrapolation still determine sizing.

The first pilot root `axiom-native-calibration.20260921.iXOUGbKF` failed BEFORE
launching any engine: the user service manager silently clamped NOFILE to524288
despite the unit requesting1048576. A separate system-managed service running
as ubuntu verifies1048576 actual soft/hard limits. No engine setting changed.
The temporary user-manager hard-limit experiment was restored to524288.
The runner now records actual limits and checks them before creating the DB.
All46 offline tests pass. Frozen failed inputs/logs remain untouched.

LeanStore no longer gates WT. Its real build and96K create/reopen gates passed,
but its12M larger-than-pool create test stopped advancing storage counters while
spinning in eviction. The agent aborted that OWN UNSCORED test05:32:02Z to
prioritize WT; all bound processes are gone. No benchmark result is claimed.
Queue `axiom-lean-build-queue.20260921.CpqFKBW3`, result
`axiom-lean-qualified-build.20260921.Fd4df44m`; preserved unqualified binaries,
profile and abort receipts under `axiom-lean-stalled-gate.20260921.pyFxSAn3`.
Exact eviction dependency/root cause remains unresolved. This was a throwaway
adapter test, NOT recovery of Axiom or any existing benchmark database.

## Latest execution, 2026-09-21 05:14 UTC

Splinter 5 GiB sweep is finished WITH FAILED E: A/B/C/D/F validated; F completed
04:57:26Z and its observer completed04:57:33Z. No result was relabeled successful.

**WT native build and binding gates PASS**, finished05:12:05Z. Source engine
11.3.1 is unmodified. Full-row no-preread call counts, byte framing/errors,
binary CRUD/ranges, partial updates, 16-to-96-client handoff, hot-key updates,
reopen, failed-init cleanup, and abrupt exit/recovery at an explicit flushed-WAL
boundary all pass. Inputs/artifacts and successful process exit rechecked.

- Accepted WT queue: `/home/ubuntu/axiom-wt-build-queue.20260921.CBFoIBVK`;
  unit `axiom-ycsb-wt-build-queue-20260921-cbfoibvk.service`, PID4086702,
  ticks37787329, launched05:11:11Z, now absent/inactive/success.
  Result: `/home/ubuntu/axiom-wt-qualified-build.20260921.wNbxDJgZ`.
- First actual Lean build: `/home/ubuntu/axiom-lean-build-queue.20260921.DEhVGBzV`;
  unit `axiom-ycsb-lean-build-queue-20260921-dehvgbzv.service`, PID4089473,
  ticks37800602, launched05:13:24Z. Configured and compiling; result root
  `/home/ubuntu/axiom-lean-qualified-build.20260921.ST4T03sX`.

Three rejected WT candidates remain preserved, each with logs and FAILED.md:
1. vh8zUUgN: configure required Python development headers even with bindings OFF.
   Added the exact matching, hash-pinned Ubuntu header package in private build
   scratch; no host package installation or native engine patch.
2. JDJsprvv: native engine built, but adapter helpers outside ycsbc incorrectly
   used utils::Exception. Fully qualify those names and runtime-test Properties.
   Same test namespace correction made before the first Lean compilation.
3. WPcPkE3t: fake-cursor tests passed; real create/CRUD worked but reopen failed.
   WT11.3.1 writes use_environment into basecfg yet rejects it in the basecfg
   schema. Use supported config_base=false with use_environment=false; every
   open gets the same explicit frozen settings. Table metadata, WAL/durability
   and direct I/O are unchanged. Added basecfg absence assertion; complete
   native reopen and logged-recovery tests now pass.

No WT/Lean memory tier or performance result exists yet. Actual PID-bound
load/run direct-I/O snapshots, memory calibration, storage-capacity extrapolation,
and both total7.3/10.2GiB fresh5B A--F sweeps remain required. Current readiness
binds the exact queues above. All41 offline test groups pass. Do not stop the
parent at a build or pilot; continue without new Axiom/Rocks controls.

## Current queue continuation, 2026-09-21 04:03 UTC

User explicitly instructed stopping E and proceeding to F at03:50:49Z. E was
stopped at03:51:04Z and remains FAILED / INCOMPLETE with its partial throughput.
F's separate detached service is now loading its fresh5B dataset. No engine
settings or native binding/gate behavior changed. The original all-PASS
Splinter controller remains HALTED; a new detached observer validates F and
will publish COMPLETE_WITH_FAILED_E only after F exits successfully.

The old WT3975940 and Lean3980072 waiters were verified childless, still waiting,
with empty result roots, then retired04:01:28Z. All old inputs/logs and explicit
retirement records are retained. No benchmark or native build was stopped by
this queue replacement. The frozen new queues now recognize ONLY the exact
authorized failed-E/F continuation, with PID, hash, success and failure evidence.

- WT queue `/home/ubuntu/axiom-wt-build-queue.20260921.3EjcjVrB`;
  unit `axiom-ycsb-wt-build-queue-20260921-3ejcjvrb.service`, PID4065615,
  ticks37372603, launched04:02:04Z. Future result
  `/home/ubuntu/axiom-wt-qualified-build.20260921.vh8zUUgN`.
- Lean queue `/home/ubuntu/axiom-lean-build-queue.20260921.xPpmO64D`;
  unit `axiom-ycsb-lean-build-queue-20260921-xppmo64d.service`, PID4065801,
  ticks37376216, launched04:02:40Z. Future result
  `/home/ubuntu/axiom-lean-qualified-build.20260921.KhTTyuQ0`.

Both wait during F. WT then builds/qualifies; Lean starts only after successful
WT exit, and calibration waits for BOTH. No native build/pilot/5B result yet.
The unlaunched pilot readiness helper now binds these new exact queues. All38
synthetic prep test groups pass; direct-I/O runtime gates remain mandatory.

## Execution blocker, 2026-09-21 03:48 UTC

The preceding Splinter5G E arm has stalled at 89,842,956 / 200M transactions
and is now explicitly recorded as FAILED / INCOMPLETE with partial throughput,
at the user's request. The process is still alive; no stop or retry was ordered.
Its frozen controller requires complete validated arms, so F and the original
WT/Lean queues cannot advance. Do not mark E successful or weaken those frozen
gates. Preserve all results; obtain direction for cancelling/recovering this
arm and explicitly re-stage successor gates if authorized. The direct-I/O
source checks and 37 synthetic prep test groups below remain valid; actual
native runtime verification and both 5B memory-tier sweeps are NOT complete.

## Direct-I/O verification request, 2026-09-21 03:36 UTC

User asked to verify O_DIRECT/allocation flags before cache-unassisted 5B
initialization. Both exact pinned sources and intended profiles were checked:
WT `direct_io=[data,log]`, `mmap=false`, 4 KiB allocation/pages; Lean data,
WAL and recovery descriptors explicitly O_DIRECT with 4 KiB pages/WAL blocks
and anonymous pool mappings. Allocation size/preallocation is NOT a substitute
for direct I/O, and sparse fixture capacity is not physical allocation or data.
Tiny WT bootstrap/config/lock files are an explicit non-bulk exception; the
accepted internal engine cache remains intentional, not an OS page-cache bypass.

The unlaunched calibration runner now requires real, identity-bound fdinfo/maps
and statx evidence after positive load and workload progress. It rejects buffered
data/WAL descriptors, missing actual YCSB table handles, incompatible alignment,
unclassified/oversized control files and database file-backed mappings. It records
logical and allocated file bytes separately. Source/tracing/runtime-coverage
details are in the checkpoint README and `inspect_native_io.py`.

Host metadata-only check: NVMe1 XFS, device sectors512/512; STATX_DIOALIGN on
the existing lock inode reports memory4 /offset512, compatible with4KiB I/O.
This is not native runtime proof. All37 offline helper test groups pass;
no new engine has built/run, and no pilot or 5B native campaign is launched.
Actual native runtime verification remains required before full5B; both original
build queues are unchanged. Splinter E continues with no new instrumentation.

## Latest tooling state, 2026-09-21 01:20 UTC

The exact WT and current Lean v2 build queues below are still waiting for the
complete Splinter 5 GiB sweep. That sweep has validated A/B and is loading C.
Neither native engine has compiled or run; no memory tier has been selected.

Future calibration tooling is now authored in the checkpoint directory:
`native_plan.py`, `native_ready.py`, `run_native_pilot.py` and their offline tests.
The planner preserves the existing row shape, A--F semantics and explicit
WT16/Lean96 load-client profiles. The readiness check binds both completed
native build results, required real gates, artifacts and exited queue identities.
The one-candidate pilot requires a frozen persistent root, own systemd service,
inherited benchmark lock and new private NVMe1 filesystem scratch. It cannot
touch raw devices, run scored 5B counts, retry, delete scratch or accept its own
memory tier. It records whole-process HWM/telemetry and validates native output.
All 28 synthetic guard/planner/log/resource test groups pass, plus diff checks.
No actual pilot has been staged, queued or executed; follow the checkpoint
README after BOTH native builds qualify. The current frozen queues are unchanged.

## User scope and parent objective

On 2026-09-20 the user requested evaluating Axiom against WiredTiger and
LeanStore at the current 5B scale. Bw-tree was explicitly removed from scope.
The user also explicitly requested that WiredTiger full-record updates avoid
the adapter's unnecessary preliminary read and follow the other bindings as
closely as possible. Do not change the shared workload/harness or remove F's
defined read-plus-update.

Existing 6 GiB Splinter E/F must continue unchanged, followed by the already
queued 5 GiB A--F sweep. No competing builds, database tests, full runs, raw
reuse or host changes during measured runs. Source inspection and lightweight
offline preparation can proceed. This new comparison is NOT yet launched or
an automatically runnable campaign; do not confuse the Splinter queue with it.
The larger parent objective includes these two engine evaluations after their
adapters/configurations have been qualified. No commit/push is authorized.

## Authorized memory tiers (2026-09-20, about 21:51 UTC)

The user resolved the memory-policy question: evaluate BOTH engines with
enough cache/buffer memory to approximately match Axiom's 7.3 GiB and RocksDB's
10.2 GiB whole-process HWM. These are two total-memory comparison tiers, NOT
7.3/10.2 GiB internal caches with uncounted overhead, and not hard cgroup caps.
Calibrate internal settings while the benchmark slot is idle, freeze them
before each full sweep, and report actual whole-process peaks. Small-scale
calibration cannot prove the 5B HWM; disclose deviations instead of treating
configured cache size as measured memory. No additional Axiom/Rocks control
runs are authorized or needed. Keep all workload definitions and operation
counts identical to the existing comparisons.

Stock WiredTiger uses cache_size for its mixed tree/data/update cache; stock
LeanStore uses dram_gib to size an mmap-backed buffer pool initialized at
startup. Leaving these unset does not produce the current Rocks metadata
allocation policy. Engine-internal structural residency and working memory
must be measured separately from cached values and total process RSS/HWM.

Primary references:
- https://source.wiredtiger.com/11.3.1/tune_cache.html
- https://source.wiredtiger.com/11.3.1/group__wt.html
- https://source.wiredtiger.com/11.3.1/struct_w_t___s_e_s_s_i_o_n.html
- https://github.com/leanstore/leanstore

## Existing evidence / next actions

Repository WiredTiger binding is third_party/YCSB-cpp/wiredtiger. Its complete
implementation/header were read. It already uses binary WT_ITEM keys/values,
key_format=u,value_format=u and overwrite=true. UpdateSingleEntry previously
always searched and deserialized the current value, even for
writeallfields=true. The minimal adapter patch now sends complete rows through
the existing InsertSingleEntry native overwrite path; partial-row merge
semantics are unchanged. A fake-cursor regression using the real adapter and
SDK cursor declarations was authored in
bench/checkpoints/20260920-wiredtiger-leanstore/test_wiredtiger_update.cc. It
checks call counts, binary round trips, multi-field partial preservation,
missing partial updates and native write errors. It has NOT been compiled or
run; diff whitespace checks pass. No new benchmark binary has been built.
Check actual logging, session limits, cleanup/reopen, cursor reset, binary
round trips, missing keys, ranges, failures and concurrent updates before 5B.
pkg-config did not find a installed WiredTiger package; library availability
and pinned release still require confirmation. No engine build started.

LeanStore has no binding in this YCSB checkout. Upstream master resolved to
90fcf185c1c8506344a7aa779928787d494348f4 (2025-09-11 commit). Read Config.cpp:
dram_gib defaults to 1; wal=true, but wal_pwrite=false, wal_fsync=false and
persist=false. Do not assume the default benchmark persists its WAL. Trace
actual write/recovery paths before declaring durability comparable.
BufferManager.cpp sizes, mmaps and initializes its pool from FLAGS_dram_gib.
Its keep_in_memory machinery needs inspection before any internal-page-only
residency claim. Worker ownership/TLS and the native transactional API need
reading to avoid adding a per-operation dispatch bottleneck in the adapter.

Use the already-frozen Splinter YCSB source as the lifecycle reference:
/mnt/nvme1/splinter-threads128.fQL9ixue/ycsb-source, with the durable source
archive under the 6 GiB campaign's provenance directory. Its interface has
ValidateConfiguration and PrepareForRun hooks absent from the older repository
core/db.h. Do not accidentally swap shared harness versions or hot-path work.
Serialized values contain the same field-name/length framing in Rocks and
Splinter; preserve that format rather than silently changing payload size.

Current monitoring identities are in the existing Splinter CHECKPOINT.md and
/home/ubuntu/axiom-splinter-5g-queue.20260920.anPXWfKH/CHECKPOINT.md.

## Updated candidate selection and gates (22:05 UTC)

Persistent source archives and SHA-256 manifest:
/home/ubuntu/axiom-wt-lean-prep.20260920.Vsnyc7WK.
WiredTiger 11.3.1 is pinned to 05c56015a42154ac8145366678a4f8eb419b5933.
Adapter preparation now also addresses cursor-position release, no extra
post-limit scan step, unaligned row framing/bounds, failed-init reference
accounting, idempotent cleanup/reopen, an explicit native connection-config
property, and uncompressed tables. The new runtime gate covers binary CRUD,
ranges, partial fields, the frozen harness's 16-to-96-client lifecycle, failed
initialization and recovery after an abrupt exit at an explicitly flushed log
boundary. CMake test targets are authored. NONE has been compiled or executed.

Do not finalize LeanStore's older default master merely because it is the
default branch. Its README marks recovery unimplemented. The newer latency
branch requires an exmap kernel module pinned to Linux 6.11; changing the
running machine's kernel/module stack is not authorized. A better candidate
was found: upstream no-exmap at 2907c6c5a220e7599fd9cdf1dcad798ef3ed75c5,
commit 2026-08-13, message "Fix for OOM workloads". Archive frozen locally.
It has 256 worker slots, 4 KiB pages, native fixed-size in-place overwrite,
three-phase redo/recovery tests, and native io_uring without exmap. It supports
only read-uncommitted transactions in the current StartTransaction code;
rollback/undo remains unimplemented. Do not claim general transactional or
crash-recovery equivalence from the presence of tests alone.

The candidate uses bm_physical_gb / bm_virtual_gb, NOT old master's dram_gib.
Its per-database-page resident state/frame arrays also grow with allocated
data pages. These, WAL buffers and transaction queues must count toward the
7.3/10.2 GiB total tiers. Extrapolate structural overhead from qualification
before choosing the internal pool; a tiny startup-only RSS check is insufficient.

Direct-client integration question: native worker startup creates per-worker
I/O rings and WAL backends; engine operations select them by a public TLS
worker_thread_id. Keep native pool workers idle during the YCSB phases and
bind one distinct slot to each frontend client, with no per-op dispatch queue.
Verify all TLS/lifetime ownership and the load-to-run handoff before using it.
At 22:10 UTC an initial LeanStore binding was authored under
third_party/YCSB-cpp/leanstore. It uses the native ID-indexed worker contexts
directly, identical row framing, one native in-place overwrite for full fixed
rows, bounded scans, and a proposed final WAL/commit drain. It deliberately
rejects unsupported variable/partial writes and in-process database reopen;
the actual A--F profiles have fixed full rows and each arm is a fresh process.
The binding has NOT been compiled, tested, benchmarked or frozen for launch.
The drain, worker handoff, actual I/O errors, recovery, storage capacity and
memory calibration are required gates. No LeanStore build or new full-scale
launch exists yet. Do not mistake authored code for an accepted adapter.

## Concrete integration constraints and prepared gates (22:31 UTC)

WiredTiger's exclusive-slot build script and five offline prerequisite test
groups are now authored; the offline tests pass. No engine compile occurred.
The build script rejects anything except the exact completed, six-arm PASS,
fully exited 5 GiB Splinter predecessor. It also holds the shared benchmark
exclusion lock throughout compilation and native correctness tests. It has
not yet been launched or queued.

LeanStore's direct handoff requires clearing the native SINGLE_ISSUER ring
flag before ring construction. The existing rings were created by native pool
threads, while YCSB performs operations on different load/run threads. The
binding now explicitly sets ring flags to zero (IOPOLL also disabled), keeping
each ID-indexed slot exclusively owned but allowing sequential OS-thread
handoff. This is an API-ownership fix, not a measured speedup. Primary API:
https://github.com/axboe/liburing/blob/master/man/io_uring_setup.2

A second source-level constraint is the native minimum flushed-GSN floor over
ALL registered worker slots, used by dirty-page eviction. Registering 96 slots
while only 16 load clients run leaves 80 never-active slots at zero. The
candidate binding rejects differing load/run client counts; the planned native
profile uses 96 for BOTH phases. This load-client difference must be explicit
in comparisons (Axiom/Rocks load 16; Splinter loads 20). No runtime result yet
proves that this candidate handles eviction/tails correctly: larger-than-pool
and fresh-thread qualification are mandatory before full scale.

The native Release I/O path also used assert/DEBUG-only error checks. A small,
explicit io_safety.patch now promotes full/failed/short I/O checks, annotates
expected completion lengths, checks synchronous page/master-record I/O, closes
the capacity-query descriptor, permits private regular-file qualification, and
rejects autonomous WAL allocation crossing the reserved data region. Patch
application was checked against the exact archive's six affected source files.
It is NOT compiled or runtime-tested, and is not an algorithmic optimization.
Prepared gates test short/failed I/O, descriptor lifetime, binary CRUD/ranges,
same-handle fresh-thread phases, every-record verification, WAL drain and
separate-process recovery. Native recovery/idle-tail behavior remains unproven.

An engine-only CMake build excludes unrelated SQL/competitor benchmark targets,
using the archive's bundled libraries and pinned private Ubuntu TBB/GTest
dependency packages. Downloads and hashes are on persistent storage at
/home/ubuntu/axiom-lean-deps.20260920.5cyOOATD. No packages were installed on
the host. Only the Lean binding/engine use C++20; the common harness stays C++17.

Primary candidate source:
https://github.com/leanstore/leanstore/tree/2907c6c5a220e7599fd9cdf1dcad798ef3ed75c5

## Detached WiredTiger build queue launched (22:33:38 UTC)

The earlier "not queued" notes are superseded FOR WIREDTIGER BUILD/GATES ONLY.
Queue root: /home/ubuntu/axiom-wt-build-queue.20260920.YxufNESS.
Unit axiom-ycsb-wt-build-queue-20260920-yxufness.service; PID 3975940,
start ticks 35402022. Waiting on the exact full 5 GiB Splinter A--F campaign.
Frozen inputs/hashes verified and scripts syntax-checked. No build has started.
Results will be /home/ubuntu/axiom-wt-qualified-build.20260920.sTBtosNP.
There is still NO calibrated memory configuration or full WT/Lean 5B launch.
After gates pass, calibration and full comparison sweeps remain parent work.

## Detached native LeanStore queue launched (22:40:42 UTC)

Queue /home/ubuntu/axiom-lean-build-queue.20260920.EeXdBAAx;
unit axiom-ycsb-lean-build-queue-20260920-eexdbaax.service, PID3978051,
start ticks35444416. It waits for the exact WT build queue to succeed and
fully exit, then rechecks the validated entire 5 GiB Splinter predecessor.
The native build uses private pinned dependencies, an unchanged common C++17
harness, and the explicit native safety patch. It holds the benchmark lock
through build and all gates. Both services use KillMode=control-group.
Future results: /home/ubuntu/axiom-lean-qualified-build.20260920.ZskuLQhL.

Prepared native gates: full/short/failed I/O, no capacity-query descriptor leak;
96K-record smoke and 12M-record larger-than-1-GiB-pool tests; every-record
verification after insert/update/delete, bounded ordered scans, same handles
on fresh OS threads, WAL drain and separate-process recovery. Each fixture
is a new private 32 GiB regular file on NVMe1, not the active raw database.
The guards have eight passing offline test groups and Python syntax checks;
these do not establish native correctness, recovery or performance.

Neither engine has compiled or run yet. Wait for BOTH build/gate jobs to
finish before calibration, so WT calibration cannot collide with the queued
Lean build. Calibrated memory settings and full 5B sweeps are NOT yet queued.
The parent comparison remains unfinished.

### Queue revision before execution, 22:47:37 UTC

The frozen harness names the field-length distribution `field_len_dist`.
Corrected the native binding and its configuration gates to validate that
actual property, then froze a new unstarted build snapshot. Current Lean queue:
/home/ubuntu/axiom-lean-build-queue.20260920.9faEnEpC,
unit axiom-ycsb-lean-build-queue-20260920-9faenepc.service, PID3980072,
ticks35485905. It retains the exact same WT/Splinter prerequisites and empty
future result root. Old EeXdBAAx waiter was proven childless/still waiting,
identity-checked and retired; all old inputs are retained. No measured run
or native build/test was stopped. Both new-engine queues are still waiting.
