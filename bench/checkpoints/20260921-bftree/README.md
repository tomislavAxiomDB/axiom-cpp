# Bf-Tree: supported-settings tuning before replacement 5B A-F sweep

Current 18:46Z: [WAL-OFF-CAMPAIGN.md](WAL-OFF-CAMPAIGN.md) supersedes earlier
WAL-on-only restrictions. User explicitly requests WAL-off Bf-Tree, followed
by fresh WAL-off 5B workload A for Axiom, RocksDB and Splinter. Logged results
stay separate. The 32-byte logged diagnostic completed; WAL-off gate is active.

Current 2026-09-21 18:35Z: [LARGE-TUNING.md](LARGE-TUNING.md) owns current
identities, results, stop receipts and next actions. Latest user requests a
separate 32-byte record-size diagnostic; standard 142-byte scored format stays
unchanged. Correctness gate is active after the small-record 32 KiB-page gate
failed a native merge assertion; using 16 KiB pages with an existing matched
142-byte control, not a fresh control or native algorithm rewrite. Native WAL,
direct data, 4 GiB benchmark buffer and 7.3 GiB process RSS budget remain.
The old recommendation to avoid ring repair is superseded by the disclosed
thread-local-ring correctness fix. Parent 5B tuning/sweep is still unfinished.
All older active-run statements below are historical, not stop authority.

2026-09-21 16:02Z diagnosis: [MEMORY-IO-DIAGNOSIS.md](MEMORY-IO-DIAGNOSIS.md).
At 488M inserts A is ~85k/s recent, 135k/s cumulative, 4.465 GiB RSS/HWM.
Targeted live counters identify unused native snapshot admission as about
half of data reads, with unchanged snapshot versions and avoidable writeback.
The final archive is off but the adapter still forces native snapshot support
on. No full-page promotions were observed in that capture. Recommend disabling
the unused native machinery for the disposable profile; no implementation,
stop or replacement launch has occurred. Current detached campaign continues.

Current (2026-09-21 15:03Z): the detached 5B A-F campaign is RUNNING at
`/home/ubuntu/axiom-bftree-5b.20260921.pg7e3vdx`. A's fresh 5B load started
15:01:35Z at 96 clients; at 80s, 32.3M inserts / 404k inserts/s cumulative,
2.02 GiB provisional RSS. Data direct-I/O and buffered-WAL descriptor checks
PASS; data cached residency zero. WAL remains ON, final snapshot OFF by user
approval, process RSS budget 7.3 GiB, native buffer 4 GiB. No cgroup RAM cap.
See [DISPOSABLE-5B.md](DISPOSABLE-5B.md) for exact identities and safety rules.
No stop request applies to this campaign. Older blocked/storage notes below
are historical; do not ask again for the already-approved snapshot omission.

Latest (2026-09-21 15:01Z): user approved skipping the final full snapshot,
with WAL enabled and data direct. The rebuilt snapshot/no-snapshot correctness
gate passed; the full 5B A-F runner is ready for detached launch. Current
checkpoint: [DISPOSABLE-5B.md](DISPOSABLE-5B.md). Do not repeat the earlier
snapshot-policy or Rocks F deletion questions. Historical storage estimates
below include a final full snapshot that the new campaign deliberately omits.

Latest (2026-09-21 14:44Z): user authorized removing retired Rocks F. Its
793 GB database payload alone was permanently deleted after identity and
terminal-state checks; source/results/logs/metadata remain intact and hashes
pass. NVMe1 now has **3.02 TB free**. See [STORAGE-NEXT.md](STORAGE-NEXT.md).
No benchmark is active; no snapshot/WAL policy change was made by this cleanup.
The earlier 3.2-3.6 TB estimate includes the adapter's optional final full
snapshot, not just the live database plus WAL. Without that final checkpoint,
the pilot-based A estimate is about 2.34 TB; final 5B size/RSS remain unmeasured.

Latest (2026-09-21 14:34Z): user approved native buffered WAL with direct data
I/O and clarified that the budget is PROCESS RSS, not RSS plus kernel cache.
[BUFFERED-WAL.md](BUFFERED-WAL.md) is the current checkpoint. The corrected
100M/10M-A pilot passed at 371,311 / 404,143 ops/s and 4.223 GiB process HWM.
Kernel WAL/snapshot cache is reported separately. The agent's wrongly imposed
whole-service-capped follow-up was stopped through its exact guard and that
limit option removed. No benchmark is active. Native WAL remains enabled;
5B still needs scratch capacity. The older tuning summary below is historical.

Exact space inventory and next required authority: [STORAGE-NEXT.md](STORAGE-NEXT.md).

Latest (2026-09-21 10:15Z): client-count/settings tuning completed a matched
100M/10M-A confirmation: 16 clients delivered 112,388 inserts/s and
53,028.7 A transactions/s, versus original 96-client 114,911/69,013.5.
No throughput improvement; lower latency and CPU cost. See [TUNING.md](TUNING.md)
for full/partial results and the newly identified native buffered-WAL option
(distinct from WAL-off). No benchmark is active. WAL remains enabled and
direct; no logging/cache-policy change or fixture deletion was made.

Parent objective: run the same fresh 5B YCSB A-F comparison with 96 workload
clients, A/B/D/F = 1B transactions, C = 500M, E = 200M. Target approximately
7.3 and 10.2 GiB total process HWM, not merely configured buffer capacity.
No new Axiom/RocksDB controls, WT/LeanStore restart, or TurtleKV run authorized.

Native source: Microsoft bf-tree 0.5.6, commit
`ca6130715eeba872682747852b5da2cde32838aa`, retrieved 2026-09-21.
Persistent source packet: `/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ`.
Native archive SHA256: `d822ef3e46413b14edf56531d92c28c9eda5db876e1877d9f2ba90c0f8b15934`.
Private build/toolchain: `/mnt/nvme1/axiom-bftree-build.jFlyw8dI`.
Rust 1.98.1, minimal private install; no global compiler or shell-path change.
Shared YCSB archive SHA256:
`81afa865e4197d51d8e00a5ecebb9e3b3a063509e50820bd87c6356b0fb0f9f9`.
The shared workload generation, row framing, phase timing, and measurement code
are unchanged. The C++ adapter and thin Rust C ABI retain native operations.
One recorded native scan correctness patch is required (details below).

## Compact decision record

Question: does the published engine run the actual workload beyond
its data buffer at useful throughput, and what memory/storage geometry does it
have? Next action: one small byte-correct CRUD/scan/snapshot-reopen check, then
one actual 100M hashed-load/10M-A pilot. Avoid a separate recovery repair project.

Native configuration choices established from code:

- Active data uses native StdDirect (O_DIRECT pread/pwrite); the selected WAL
  uses native Std after the user's later authorization. Earlier pilots used
  StdDirect for both. The first
  96-client test of IoUringBlocking aborted after two seconds: native ring
  selection hashes thread IDs modulo 128 and shares RefCells without locking.
  Hash collisions violate its exclusive ring ownership assumption. Do not
  patch the engine or use fewer clients to hide this correctness failure;
  use its supported direct backend. Later client tuning uses StdDirect too.
  StdDirect propagates syscall errors but does not check returned byte counts;
  retain the full byte readback test and explicit space/error checks.
- Native mapping capacity is 128 * 1,048,576 leaf pages. 4 KiB pages cannot
  accommodate even the logical 5B row bytes. Use the supported 16 KiB leaf size
  for this campaign; this is a disclosed configuration, not an engine patch.
- Circular buffer capacity must be a power of two. Begin the actual pilot at
  4 GiB; final total-HWM tier requires measured page-table/inner-node overhead.
- Retain native WAL. Explicit segment size and flush interval avoid relying on
  its inconsistent 1 GiB implementation / 1 MiB comment default. Native writes
  wait for their WAL write, unlike the existing asynchronous RocksDB profile;
  report that distinction, do not silently remove logging or implement a new WAL.
- Native snapshot support is optional and has 64 simultaneous snapshot-guard
  slots. Guard lifetimes are operation-scoped, not permanent client slots.
  Verify normal 96-client operation in the small test. No native cap patch yet.
- Native WAL replay is explicitly incomplete (split replay TODO). Clean CPR
  snapshot reopen is a separate capability, not a crash-recovery claim.
- Native snapshots use buffered I/O and copy data; account for final snapshot
  time, space, process HWM and page-cache caveat separately. Active workload
  data must be O_DIRECT and not database-mapped; native WAL is buffered under
  the authorized correction. Check available space
  before committing to a 5B run plus its final snapshot.

## Runtime evidence

First gate (IoUringBlocking) FAILED at 2026-09-21T09:10:06Z, native exit 134,
`RefCell already borrowed` in `IoUringVfs::read`, called from leaf merge/insert.
Root: `/home/ubuntu/axiom-bftree-gate.20260921.s3c1msw_`.
Unit: `axiom-ycsb-native-calibration-bftree-gate-s3c1msw_.service`.
Service PID 4171974, native PID 4171979; systemd MainPID=0 afterward.
No stop was requested or carried across this native failure.
Evidence is an I/O backend concurrency failure, not a throughput measurement.
Second gate (StdDirect) passed the million-record insert/update/delete and full
byte-readback stages, then FAILED in scans at `mini_page_op.rs:379` (missing
temporary base-page buffer). Root:
`/home/ubuntu/axiom-bftree-gate.20260921.1xo5ldap`; unit
`axiom-ycsb-native-calibration-bftree-gate-1xo5ldap.service`, service PID 4172380,
native PID 4172385. The engine has exited; no stop request is carried forward.

Cause: `try_merge_mini_page` returns NoSplit without loading disk data for a
clean read-cached mini-page. Both scan continuations unconditionally access
that missing buffer. The scoped patch `0001-scan-clean-mini-base.patch` ensures
it is loaded under the existing exclusive leaf lock before either continuation.
Already-loaded dirty merges are unchanged; default caching/promotion remains
enabled. This is explicitly a patched-native baseline, not unmodified upstream.
The byte-complete test that found the failure is retained as regression coverage.
Third gate, patched StdDirect, PASSED at 2026-09-21T09:14:27Z:
`/home/ubuntu/axiom-bftree-gate.20260921.4fyu21fl`.
One million inserts, 134,454 updates, 58,824 deletes, complete byte readback,
9,505 ordered scans, snapshot and full fresh-process snapshot readback.
Native data 247,816,192 bytes exceeded the 32 MiB buffer; native exits both 0.
Create HWM 69,216 KiB; snapshot-reopen HWM 44,100 KiB.
This is clean-snapshot recovery, NOT native WAL crash replay.

## Completed actual pilot (not a scored 5B result)

Started 2026-09-21T09:14:50Z; 100M hashed inserts then 10M A transactions,
96 load clients / 96 workload clients, 4 GiB circular buffer, 16 KiB pages,
native WAL 32 KiB segments / 10 microsecond flush interval, StdDirect data/WAL.
Root: `/home/ubuntu/axiom-bftree-pilot.20260921.k1wgm7mx`.
Status: root `/tracked-service.status`.
Unit: `axiom-ycsb-native-calibration-bftree-pilot-k1wgm7mx.service` (SYSTEM scope).
Service PID 4173720, start ticks 39249200.
Native PID 4173726, start ticks 39249208; time-wrapper PID 4173725.
Scratch: `/mnt/nvme1/axiom-bftree-pilot.1djb2_35/database`.
Bounded runtime: 1800 seconds; all child lifetimes bound to the service.
Finished normally 2026-09-21T09:33:44Z; native exit 0, system service inactive,
MainPID=0, Result=success verified 09:34Z. No benchmark is active. No stop was
requested or applied; old gate failures authorize no future stop.

Final, complete results:

| Phase | Operations | Seconds | Throughput |
|---|---:|---:|---:|
| Fresh load | 100,000,000 | 870.241 | 114,911 inserts/s |
| Workload A | 10,000,000 | 144.899 | 69,013.5 transactions/s |
| Final cleanup | — | 118.702 | — |

Whole-process HWM 4,427,144 KiB = 4.222 GiB, including final snapshot/close.
Snapshot alone took 113.543 seconds. All 100M load operations succeeded;
A had 4,999,420 reads and 5,000,580 updates, no missing keys/errors.
Read p99 2.548 ms; update p99 64.127 ms. Native data/WAL descriptor
flags/statx/maps passed in both load and workload phases. Final checksum,
exact operation accounting, configuration, throughput arithmetic and cleanup
checks passed via `validate_bftree.py`; result is `PILOT-VALIDATION.json`.

Final allocated bytes: data 15,981,887,488; WAL 29,886,779,392;
snapshot 19,783,720,960. All are new private Bf-Tree scratch files; retained.
The clean-reopen byte check was the preceding 1M gate, not a 100M WAL-recovery
claim. Active workload I/O was direct; final snapshot used the native buffered
backend and therefore its OS page-cache usage is not included in process HWM.

One six-second 99 Hz CPU-clock capture has only 124 samples, all from WAL
thread 4173737 (no reported lost samples). It shows that thread doing WAL
direct writes and futex wakes but is NOT representative whole-process CPU
coverage. No CPU-percentage bottleneck claim or native WAL patch follows from
it. Process telemetry is about 3.2 CPU cores; one wait-site snapshot had 81
sleeping futex waiters. Native code has a single locked WAL buffer, synchronous
append-and-wait, full-segment writes and wake-all after each flush.

The upstream benchmark wrapper does not enable Bf-Tree WAL and explicitly
disables RocksDB WAL. Our prior Rocks comparison is WAL-enabled asynchronous,
so native wait-for-write Bf-Tree is a disclosed different commit policy, not a
claim of matched durability. Do not silently switch WAL off.

Exact build/source/patch packet is durable at
`/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ/build-scan-clean-mini-base`.
`build.json` and `build.sha256` bind binaries, official source archive,
adapter, actual native diff, compiler/profile and unchanged harness archive.
Native dependency patch uses Cargo's explicit source override to the patched
checkout; Cargo.lock is included. No algorithm/caching-policy changes.

## Pending parent objective and decision

Update after tuning: native buffered WAL is now authorized and validated;
see [BUFFERED-WAL.md](BUFFERED-WAL.md). Data stays direct, logging stays ON,
and kernel WAL cache is separately reported, not part of the RSS budget.
This does not solve the retained-log disk-space issue described below.

The 5B A-F sweep and memory-tier selection remain unfinished; the pilot is not
a substitute. No 5B result or matched 7.3/10.2 GiB tier has been claimed.

Observed free space at 09:34Z is 2,396,513,185,792 bytes (2.40 TB). Simply
scaling final data/snapshot by 50 and WAL by 5.5B/105,000,580 operations gives
3.355 TB for 5B A; accounting for the fixed-size buffer and uncertain 5B page
occupancy gives a rough planning envelope 3.2-3.6 TB, not a measured 5B size.
Either way this does not provide safe capacity with existing retained fixtures.
The retained Rocks F directory is 793,127,329,792 allocated bytes and one
older native pilot is 193,142,665,216; neither was deleted or placed in scope
for deletion. Raw NVMe2 remains untouched.

At 14:34Z remaining free space is 2,226,509,078,528 bytes. Need authority to
free precisely identified retained fixtures, or additional scratch capacity,
before expanding to logged 5B. Native buffered WAL is already selected;
do not ask for that decision again or silently disable logging. Complete
native WAL recovery remains absent; do not turn this into a recovery project.
Next executable action: resolve exact space targets/authority, then prepare
the fresh 5B runner with 96 workload clients, the specified A-F counts and
process-RSS (not whole-service RAM) acceptance. Reuse completed build/gates.

All artifacts and new source live on root. Scratch database/builds on NVMe are
ephemeral. The actual pilot above completed normally; no stop receipt
applies to a future run. Never delete unrelated fixtures or overwrite
either raw NVMe device. Use a bound tracked service and guarded stop helper.
