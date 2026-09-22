# Two-engine, two-memory-tier evaluation preparation

Parent acceptance: fresh 5B A--F for WiredTiger and LeanStore at approximately
7.3 and 10.2 GiB **whole-process HWM**, with the existing operation counts,
96 workload clients, identical binary key/row framing and workload generation.
Do not substitute configured cache capacity for measured process memory.

## Current outcome: shelved, 2026-09-21 08:25 UTC

User redirected away from LeanStore; both WT and LeanStore are now shelved,
not completed 5B comparisons. Proposed native CQE-wait patch was declined and
was NOT implemented. No replacement, recovery repair, or further trial queued.
Lean pilot v9Z9Ex7v was stopped through the exact-identity guard using receipt
08:22:43Z, SYSTEM unit
`axiom-ycsb-native-calibration-lean-fresh-20260921-v9z9ex7v.service`, service
4160550 / ticks 38893540, started 08:15:33Z. All service/wrapper/native PIDs
absent and unit inactive/MainPID 0 verified by 08:25:46Z.

Last partial heartbeat: 22,956,559 inserts / 600s, 38,260.93/s cumulative,
28,133.92/s final minute. Observed HWM 1.231625 GiB is NOT final whole-life HWM.
100M pilot, 1 GiB data pool, no A phase or normal close; NOT a 5B score or a
7.3/10.2 GiB tier. Actual load direct-I/O/no-mmap PASS; known recovery failure
remains disclosed. Final stop/evidence/result packet is on root at
`/home/ubuntu/axiom-native-calibration.20260921.v9Z9Ex7v/STOPPED-RESULT.md`.
All older current/active entries below are history. Poor pilot performance
and polling-heavy CPU are not proof that LeanStore inherently requires
mostly-in-memory data. Preserve this limitation in any paper exclusion note.

## Actual execution order

**CURRENT08:15UTC: actual LeanStore YCSB**, not qualification. User stopped the
recovery detour; Amk7eyfE fully exited with fresh12M PASS/restart FAILED.
Same binary, fresh-only explicitly disclosed. Active rootv9Z9Ex7v under
axiom-native-calibration, SYSTEM unit
`axiom-ycsb-native-calibration-lean-fresh-20260921-v9z9ex7v.service`, service
4160550/ticks38893540,native4160564/ticks38893549,started08:15:33Z.100M hashed
load/10M A,96/96,1GiB data pool,64GiB virtual capacity,1MiB WAL/txn queues,
1800s cap. Actual I/O gates and complete process telemetry retained. No old
stop applies. No new correctness runs, rebuild or recovery repair queued.
Before5B: measured hashed geometry/space and full-size virtual reservation
must be resolved;1536GiB virtual mapping failed under host overcommit0 before
any insert in DP3D6Mrw. No kernel setting changed. See latest project doc.

**Current07:56UTC: LeanStore only.** WT remains shelved. Unchanged-engine
diagnostic9zYaKfN7 hit its180s deadline07:52:09Z after reproducibly stalling
at10,915,831 inserts; flushed-GSN floor froze when clients began exiting.
No benchmark or correctness success. Next candidate adds exclusive idle-slot
maintenance to the adapter using native empty transactions and real WAL
flushes; qualification deliberately retires16/96 clients early. No native
algorithm/WAL-mode/shared-harness change. Rebuild and full96K/12M create/recover
gates are next, bounded600s per phase. See latest project-doc section. All
earlier 'current' entries are historical; original5B/two-HWM-tier parent is open.

Runner lookup07:40UTC found author wiredtiger_vcr adapter/build recipe on
GitLab and exact same native WT revision; it did NOT find paper-bound launch
parameters/results. Adapter accepts, but does not force, direct I/O. Linux
page-cache dependence remains unproven. WT stays shelved, no successor.
Persistent finding: `/home/ubuntu/axiom-turtlekv-runner-review.20260921.7ezY9vjL/RESULT.md`.

**Current07:35UTC: WT shelved by user.** New stop07:34:17Z bound VuCOirt3 only;
guarded stop07:34:25Z, all bound PIDs gone verified07:34:53Z. No active WT/Lean
benchmark and no successor. Final partial56.52M/660s,85.63K/s cumulative,
42.97K/s recent; sampled peak7.584GiB is NOT final HWM. Run-root
STOPPED-RESULT.md/STOP-REQUEST.json preserve results and lifecycle. All older
active/current entries below are history. Only bounded TurtleKV runner/config
lookup is requested for WT; do not assume the paper used hidden Linux cache.
Lean qualification/5B parent work remains incomplete.

**Current07:23UTC:** VuCOirt3 adaptive16 pilot,SYSTEM unit
`axiom-ycsb-native-calibration-wt-adaptive16-20260921-vucoirt3.service`.
Service4128179/ticks38579960,native4128233/ticks38579995,started07:23:18Z.
Only load96->16 changes; workload96 and all engine/build settings unchanged.
User-stop07:21:42Z applied ONLY0IFSC8qK; it is fully exited with55.19M partial
load/79.98K mean/33.49K final minute,not a score. Current1200s deadline remains
07:43:18Z. Exact evidence and comparison in latest project-doc section.

**Active07:11UTC:** user-authorized adaptive WT pilot0IFSC8qK, SYSTEM unit
`axiom-ycsb-native-calibration-wt-adaptive-20260921-0ifsc8qk.service`, service
4124156/ticks38502420, native4124210/ticks38502454. Started07:10:22Z,1200s cap.
Same no-WAL100M/10M A,96/96,6GiB cache,32KiB leaves; only native mutex option
changes. BuildWISN9ccI/queueBd8C5oiK passed all gates;55 offline tests PASS.
Live load O_DIRECT/no-mmap/no-WAL PASS. No previous stop applies. See latest
project-doc entry and frozen DECISION.md for provenance/comparison limits.

**Latest07:01UTC:** TkcbvSAN reached original1200s deadline (not engine crash).
69,426,846/100M inserts,57,855.71/s mean,26,144.25/s final minute. No A or normal
close.7.408GiB peak sampled RSS is NOT final whole-life HWM. All bound PIDs gone,
unit MainPID0; input hashes PASS. Run-root FAILED-RESULT.md records limitations.
No successor active/queued. Thread diagnosis answered; native adaptive-mutex
build is an UNTESTED candidate, not implemented. WT/Lean5B remains unfinished.

**06:56UTC thread diagnosis:** TkcbvSAN still active, unchanged1200s deadline.
62.52M inserts/960s,65.12K/s average,30.31K/s last minute. WAL remains absent.
All96 clients issue I/O; background eviction only4.72% of captured writes.
78 clients+3 workers shared block-allocation/free lock wait in one snapshot;
separate bounded aggregate ~74.7 average simultaneous lock waiters. This is a
block-manager convoy, not simply a four-thread I/O pipeline. Native adaptive
mutex build is an UNTESTED candidate; no new engine/config change made for the
user's diagnostic question. Detailed evidence/limits in project doc and
`/home/ubuntu/axiom-wt-nowal-thread-diagnostic.20260921.ckpDXv9O/RESULT.md`.

**Active06:40UTC:** explicitly authorized WAL-disabled diagnostic TkcbvSAN.
SYSTEM unit `axiom-ycsb-native-calibration-wt-nowal-20260921-tkcbvsan.service`,
service4114025/ticks38323422, native4114090/ticks38323457, started06:40:32Z.
100Mload/10MA,1200s cap. Only log.enabled true->false versus Jr3uUTlc;
cache/clients/pages/no-periodic-checkpoint/direct data I/O remain unchanged.
This is NON-DURABLE BETWEEN CHECKPOINTS and separately labeled, not a logged5B
score.52 tests/native parser PASS; actual I/O/count/close/HWM gates still apply.
Jr3uUTlc was scoped/guard-stopped for this replacement; its45.57M partial result
and174.315GiB retained WAL are preserved. Old stops never apply to this run.

**Active06:28UTC:** user-authorized no-periodic-checkpoint WT trial Jr3uUTlc,
SYSTEM unit `axiom-ycsb-native-calibration-wt-nockpt-20260921-jr3uutlc.service`,
service4111586/ticks38249932, native4111653/ticks38249968. Started06:28:17Z.
100M load/10M A,1200s deadline; only checkpoint.wait10->0 changes engine policy
from yu5VAMxe. Preserve WAL/direct I/O/cache/client/page/dirty settings. All49
tests/native config parser pass. Observe WAL retention and final close cost;
this is NOT a5B score or selected memory tier. Exact frozen root and rationale
are in the latest project-doc section and the run's DECISION.md. No old stop
request applies. The earlier consideration of shelving WT is superseded by
the user's explicit instruction to try this checkpoint-policy candidate.

**Latest 06:10 UTC:** yu5VAMxe reached its original 600-second deadline, with
45,945,187/100M load inserts: 76,575.31/s cumulative and 32,262.38/s last minute.
No A phase or completed 5B score; peak sampled RSS 8.052864075 GiB is NOT final
whole-life HWM. All bound PIDs exited; no benchmark currently runs. Its durable
FAILED-RESULT.md records timeout versus crash, sampling limitations and hashes.
Larger leaves did not resolve declining load speed. The user is asking whether
to exclude WT; no scope cancellation or new launch is inferred from that question.
Parent WT/Lean comparison is incomplete. See the latest project-doc section
for unresolved dependency questions and the next action for each scope choice.

The entries below are historical, not currently running services.

**Current06:00UTC:** fresh32KiB-leaf WT trial yu5VAMxe, system unit
`axiom-ycsb-native-calibration-wt-leaf32-20260921-yu5vamxe.service`, native
4107876/ticks38081478. Started06:00:12Z,100M/10M A,96/96 clients,6GiB cache.
This changes only4->32KiB leaves vs preceding dirty96 trial.49 tests/native
config parser PASS. Still NOT a scored5B or accepted memory tier.
CePKIZDa was explicitly user-stopped05:45:54Z.8XzYMfZF reached its original
deadline05:59:00Z with41.88M records/69.8K/s and~11GiB observed peak; rejected.
Both exited; NO stop request applies to the32KiB replacement. Latest doc section
has exact identities/results. Source default WT leaf size is32KiB; native4KiB
allocation alignment is unchanged. Do not confuse larger leaves with more RAM.

**Current05:38UTC: WT calibration ACTUALLY RUNNING**, superseding older entries.
Root `/home/ubuntu/axiom-native-calibration.20260921.CePKIZDa`, system service
`axiom-ycsb-native-calibration-wt-7g3-20260921-cepkizda.service`, native
PID4102218/ticks37945008.100M load/10M A,6144MiB cache,16/96 clients.
Actual load data/WAL O_DIRECT snapshot PASS. Not a5B score or accepted tier yet.
Use `systemctl show` (NOT --user) for this explicitly system-scoped service.
It runs as ubuntu with verified1048576 NOFILE; previous user-scope launch was
silently clamped524288 and failed before starting the engine. All46 tests PASS.
Lean12M private correctness test was aborted after flat I/O/CPU eviction spin;
all its PIDs exited. It is UNQUALIFIED and does not gate WT. Details and exact
receipts are in `docs/wiredtiger_leanstore_5b_2026-09-20.md` latest section.
Next: complete pilot, select memory/storage, launch detached fresh5B A--F WT
near7.3GiB then10.2GiB whole-process HWM. Lean follows, not ahead of WT.

Latest checkpoint **2026-09-21 05:14 UTC** supersedes historical queue identities
below. Splinter completed WITH FAILED E. WT native build/gates PASS at05:12:05Z:
queue `axiom-wt-build-queue.20260921.CBFoIBVK`, PID4086702/ticks37787329,
result `axiom-wt-qualified-build.20260921.wNbxDJgZ`. Fully exited and hashed.
Lean's first actual build is compiling: queue
`axiom-lean-build-queue.20260921.DEhVGBzV`, PID4089473/ticks37800602,
result `axiom-lean-qualified-build.20260921.ST4T03sX`, launched05:13:24Z.
`native_ready.py` binds these exact identities. No pilot/full sweep launched.

WT corrections established by actual failed gates: supply pinned private
Python headers (bindings remain OFF); qualify anonymous-namespace utils names;
use `config_base=false` with `use_environment=false` to avoid WT11.3.1 writing
an option its own basecfg schema rejects on reopen. Every open receives the
same explicit configuration. No engine change or reduced durability. The full
native reopen and abrupt flushed-WAL recovery tests now pass. Three rejected
candidate logs and FAILED.md records are preserved on root. Lean runtime-test
Properties namespace fixed before first native build; its assertions unchanged.
All **41** current offline guard/planner tests pass. Runtime PID-bound direct-I/O
snapshots and both measured whole-process memory tiers remain due.

Historical pre-build queue order:

1. Splinter5G F continuation after the explicitly stopped/recorded E failure.
2. Frozen WT build/native gates:
   `/home/ubuntu/axiom-wt-build-queue.20260921.3EjcjVrB`.
3. Frozen native Lean build/gates:
   `/home/ubuntu/axiom-lean-build-queue.20260921.xPpmO64D`.
4. Inspect gate evidence, calibrate both total-memory tiers, freeze settings,
   and stage full sweeps. This last step is NOT yet queued or performed.

The original childless native waiters were identity-checked and retired before
any build, because their frozen gate required six successful Splinter arms.
The new gate requires the exact F continuation to finish and validate while
retaining E as FAILED / INCOMPLETE. It verifies A–D, F, E's partial evidence and
timestamped user stop, all exited identities and hashes. No E success is invented.
F observer: `axiom-splinter-5g-af-5b.20260920.zrzhi2FM/f-continuation`,
PID4064537/ticks37351252. New WT queue PID4065615/ticks37372603; Lean queue
PID4065801/ticks37376216. Future result roots are `axiom-wt-qualified-build.20260921.vh8zUUgN`
and `axiom-lean-qualified-build.20260921.KhTTyuQ0`. Engine/adapters/native gates
are unchanged. The two native builds are still unstarted; actual runtime
direct-I/O verification, calibration and full 5B memory-tier sweeps remain due.

Only source preparation and lightweight offline guard tests have run so far.
Never edit the frozen inputs of a running queue. A failed gate closes that
candidate only: preserve its logs, fix the identified issue, qualify a new
frozen candidate, and continue the parent objective. No weakened gate, hidden
retry, alternate operation count, new Axiom/Rocks control, commit or push.

## Qualifications

WT: full overwrite has one native write and no adapter preread; partial rows
preserve fields. Test binary CRUD/ranges, cursor release, bounds, failed Init,
clean reopen, 16-load-to-96-run handle lifecycle, concurrent hot updates and
abrupt exit/recovery at an explicitly flushed WAL boundary.

Lean: native no-exmap commit 2907c6c5, fixed full rows, direct worker slots with
SINGLE_ISSUER disabled, 96 clients in BOTH phases, logged asynchronous native
transactions. The native all-worker eviction floor disallows registering idle
extra load slots. Check full/short/failed I/O, descriptors, binary CRUD/ranges,
every-record contents, separate OS-thread phases, final WAL drain and recovery
in a new process. A 12M-record qualification exceeds its 1 GiB data pool.
The engine's RU-only/no-undo limitations and explicit safety patch must remain
visible in results. These gates have not executed yet.

## Calibration decision record

Question: which native cache/pool settings approximate total 7.3/10.2 GiB at
5B without external memory caps or uncounted structural/logging overhead?

- Use the actual frozen YCSB hashed-key/fixed-row distribution for calibration.
  The ordered correctness fixture is NOT a valid predictor of random-insert
  leaf occupancy, structural memory or WAL bytes per record.
- WT: use a dataset larger than the candidate cache, exercise writes and
  reads/scans, measure the entire process including cleanup, and observe cache
  occupancy plus process HWM. Account for allocation/transient overhead. Pick
  budgets from measured data, not a guessed cache-size-to-RSS identity.
- Lean: native pool is only part of RSS. Record the compiled per-page state/
  frame sizes, allocated data pages, WAL/queue settings and process HWM. Estimate
  5B structural residency from actual hashed-key page occupancy; integer-GiB
  pool knobs may only approximate the targets. Startup RSS is insufficient.
  Pilot the intended full-scale virtual-capacity reservation too, not only the
  correctness fixture's 4 GiB reservation: distinguish capacity-dependent fixed
  residency from residency proportional to actually allocated data pages.
- Check Lean data-region demand and autonomous WAL growth against raw storage
  capacity BEFORE a 5B run. Reserved WAL blocks add a fixed per-worker term;
  do not extrapolate a tiny run's reserved-block overhead linearly to 5B.
- Freeze candidates before full sweeps. Report observed whole-process HWM for
  every arm, including deviations from the target. If the native minimum pool
  plus required metadata cannot fit a tier, establish that with evidence and
  seek the user's tradeoff instead of dropping metadata or changing durability.

No calibration measurements or candidate memory sizes have been accepted yet.
Native load-client differences must be explicit in the final load-throughput
table: planned WT16/Lean96 versus existing Axiom16/Rocks16/Splinter20.

`validate_native.py` is a read-only log sub-gate for future pilot/full runners.
It checks the frozen native configuration, phase ordering, operation counts,
failed calls, full-phase arithmetic, F transaction-versus-call accounting and
Lean final WAL drain/storage metrics. It returns `log_validation`, never an
overall campaign PASS: process exit, binary/input hashes, telemetry, memory and
storage-capacity evidence remain separate required gates. Small calibrations
cannot be labeled scored 5B runs. `python3 -B test_native_validation.py` passes
six synthetic test groups; no native engine is executed by those tests.
This helper has NOT been added to the already-frozen build queue inputs.

`native_plan.py` now generates the exact native properties, argument vector
and expected configuration lines for a future pilot or scored arm. It keeps
the frozen binary-key/row shape, A--F mixes, F read-plus-update semantics and
WT16/Lean96 load-client distinction explicit. WT cache budgets are emitted in
bytes; Lean's compiled metadata bytes/page must be supplied from actual gate
evidence. Sizes are candidates, not accepted total-RSS tiers. Mutating the
generated properties/configuration causes command generation to fail. This is
a pure planner: it neither launches engines nor validates storage ownership,
qualified binaries, exclusion or observed memory; those remain execution gates.
`python3 -B test_native_plan.py` passes five offline test groups, including all
engine/workload/scope combinations. Its synthetic sizes are not selected tiers.
It is not included in or changing either already-frozen build queue.

`native_ready.py` binds future pilots to the exact two queued services, their
successful exits, source/harness hashes, required native test steps and built
artifacts. `run_native_pilot.py` is now authored for ONE explicit calibration
candidate after those gates. It requires its own frozen persistent root,
systemd control-group ownership, both completed build-result hashes and the
shared benchmark lock; the native child inherits that lock through failure
cleanup. Only a new owned empty `axiom-native-pilot.*` directory on NVMe1 may
be used, never raw devices. The measured engine runs through the unchanged
harness with process HWM, PID-bound 250ms telemetry and final native-log checks.
No scratch deletion, automatic retry, scored 5B launch or tier acceptance.

The pilot runner has NOT executed or been queued. Actual process/loader/native
validation remains required once both builds qualify. To stage it later, use
a new `/home/ubuntu/axiom-native-calibration.*` root containing all imported
planner/validator/readiness/build helper modules (including the new exact
`splinter_after_failed_e.py` prerequisite adapter and `inspect_native_io.py`),
the sampler, a progress reader and `pilot.json`, then freeze `input.sha256`.
`pilot.json` specifies the candidate
native memory, actual compiled metadata size for Lean, full-scale virtual
capacity, private fixture bytes, workload/counts, target TOTAL 7.3/10.2 GiB,
bounded deadline, exact service and both accepted build-result hashes. Launch
only with NOFILE 1048576 and KillMode=control-group. Inspect the completed pilot
and storage/memory scaling before selecting a full-scale tier; a pilot PASS
explicitly does not accept a 5B memory budget.

All six offline suites currently pass **38 test groups**:
`python3 -B -m unittest test_build_gates test_native_validation test_native_plan test_native_ready test_native_pilot test_native_io`.
These are synthetic guards/planning/log checks, not compiled native evidence.

## Direct-I/O acceptance added 2026-09-21 03:36 UTC

The user explicitly requested verification of direct-I/O/allocation flags before
5B initialization. Exact pinned source inspection confirms the intended path:

- WT: `direct_io=[data,log]`, `mmap=false`, 4 KiB table allocation/internal/leaf
  sizes. Native `src/os_posix/os_fs.c` adds `O_DIRECT` for direct handles and
  returns an error on failed open; it does not retry using a buffered handle.
  Direct I/O defaults buffer alignment to 4 KiB. The bulk internal data files
  are covered too. Tiny bootstrap/config/lock files remain a documented exception.
- Lean: `BufferManager::Construction` opens data `O_RDWR|O_DIRECT`;
  `LogManager` opens WAL `O_WRONLY|O_DIRECT`; recovery opens `O_RDONLY|O_DIRECT`.
  Data pages and WAL blocks are both 4096 bytes. WAL buffers/lengths are aligned;
  the pool is `MAP_PRIVATE|MAP_ANONYMOUS`, not a file-backed database mapping.
  Clearing io_uring SINGLE_ISSUER changes thread ownership, not descriptor flags.
- Allocation is not cache bypass. WT allocation granularity is distinct from
  its native fallocate/ftruncate file-extension path. Lean's private regular-file
  fixtures use ftruncate (sparse logical capacity), not physical preallocation
  or a buffered zero-fill. Account separately for actual allocated bytes and
  populated records; do not count sparse capacity as loaded data or free space.

Host read-only check: NVMe1 is XFS on a 512-byte logical/physical-sector device.
`xfs_io -r -c 'statx -r -m +dioalign'` on the existing benchmark lock inode
reported STATX_DIOALIGN, memory alignment4 and offset alignment512, compatible
with 4096-byte engine I/O. This host check is NOT runtime engine evidence.

`inspect_native_io.py` and `test_native_io.py` now provide PID/start/executable-
bound, read-only proc fdinfo/maps and statx snapshots. `run_native_pilot.py`
requires successful snapshots after positive LOAD and RUN progress, records
actual open flags, file sizes/allocated bytes/alignment, requires real data and
WAL handles (including WT's actual ycsbc table), rejects buffered bulk handles,
unknown/oversized control files and database-file mappings. Empty preallocated
logs are permitted only with direct/aligned handles, never as populated-data
evidence. A disappearing/reused descriptor gets a bounded resample; it cannot
silently disappear from a passing report. No attach, stop or payload read.

Add `inspect_native_io.py` to every future frozen pilot/full-run input manifest;
the host `/usr/sbin/xfs_io` must be present. Scored runners must retain the same
load/run evidence requirement. A too-short pilot with no observable positive
progress window cannot pass this gate. Snapshot coverage is explicit: it is not
a trace of every syscall or an absolute claim of zero OS metadata caching.
No cache drop, prewarm, engine-cache disable, fsync-mode change or active-run
instrumentation was introduced. Both build queues remain frozen/unchanged.
Neither native engine has run, so actual runtime direct-I/O acceptance remains
REQUIRED after both build/correctness gates and BEFORE any full5B launch.

Primary WT documentation:
https://source.wiredtiger.com/11.3.1/tune_system_buffer_cache.html

Offline checks: `python3 -B test_build_gates.py` (eight test groups); Python
syntax checks; `git diff --check`; native patch applicability checked against
the exact pinned source. Those checks are not substitutes for native gates.
