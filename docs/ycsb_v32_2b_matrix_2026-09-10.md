# V32 A-F 2B-key workload matrix

Requested after commit 8007c24806270fbb39111ea91af0ef95650ea4ba. The subsequent
user adjustment reduces workload E to 200M transactions; its initial load stays
at 2B keys. This is a workload measurement queue, not another control campaign
or an engine-tuning experiment.

Latest transition, September 11: Axiom A-F and the separate Rocks C run are
complete. Rocks exited successfully at 03:46:32Z; its controller verified
completion at 03:46:36Z. No benchmark remains active. See
[the final Rocks result and comparison below](#rocks-c-complete-september-11-0346-utc).
The planned Axiom C repeat was canceled before launch after Rocks reproduced
the read-latency valleys. Both authorized implementation follow-ups remain
open; completing these measurements does not mean they are implemented.

## Frozen engine and workload definitions

Engine: /mnt/nvme1/axiom-streaming-v32-lazy-batch-engine.Mfrczku4/ycsb

SHA256: 73e2b0c9c965d797b03b0ae56ba49d7736d3def90eb218f30ca1f74995cca0dc

The executable is the exact V32 binary validated by the 36-test selection,
100M-load/1M-E gate, and completed 2B load documented in
flush_lazy_batch_2026-09-10.md. No rebuild or engine change is required.

Every arm freshly loads 2,000,000,000 keys and then runs its workload in the
same process. This follows the earlier independent-arm matrix methodology;
there is no intervening cleanup, reopen, forced cache warming or extra settling
barrier. Record shape: hashed 8-byte binary key plus 120-byte value, 128 logical
bytes per record. Axiom's framing/alignment adds physical bytes on disk.

| Arm | Workload transactions | Mix | Distribution |
|---|---:|---|---|
| A | 2,000,000,000 | 50% read / 50% update | Zipfian |
| B | 2,000,000,000 | 95% read / 5% update | Zipfian |
| C | 2,000,000,000 | 100% read | Zipfian |
| D | 2,000,000,000 | 95% read / 5% insert | Latest |
| E | 200,000,000 | 95% scan / 5% insert | Zipfian |
| F | 2,000,000,000 | 50% read / 50% read-modify-write | Zipfian |

E's scan lengths are uniform from 1 to 100, so it performs approximately 190M
scans and 10M inserts, not 200M returned rows. D adds approximately 100M keys;
E adds approximately 10M keys. F's read-modify-write is the client's sequential
read then update, not an atomic transaction. The top-level operation totals
count transactions, not the number of individual engine calls.

## Engine settings and observation

- Corrected configuration: 16 load clients and 96 workload clients; no explicit
  page cache. The launcher sets `loadthreadcount=16` and `runthreadcount=96`
  explicitly, with `RANGE_E_THREADS=96`; corrected arm tags include `t96`.
- Unchanged V32 608 MiB memtable pipeline, adaptive shard count but fixed
  memtable sizing policy, eight flush threads, four compaction coordinators,
  configured merge partitions two, k_l0/k_general eight.
- Exact-K carry on; upper-cohort fusion off. Direct-I/O behavior, WAL and
  publication/durability ordering are unchanged; 5ms WAL sync interval,
  MALLOC_ARENA_MAX=16, fold-idle 3000ms and fold_l0_min_runs=1.
- Same V32 scan, coalesced pacing, streaming routing, range writer and funded
  journal reader behavior. Do not use the old matrix's 96-byte records or memory
  settings; do not inherit the load-only wrapper's forced Zipfian for D.
- Pre/post disk calibration; 10-second YCSB status, 250ms memory/RSS and light
  I/O sampling. No perf CPU capture, builds or engine edits during the matrix.
- Profile files live on NVMe1 alongside queue evidence, avoiding the root
  filesystem's limited remaining capacity.

## Lifecycle and storage

The persistent user-systemd controller launches A through F sequentially using
the existing tracked runner. Each child has its own immutable runner copy,
unit, status path, PID identities, launch settings, command and result logs.
Never overlap device-heavy arms.

A successful arm requires a tracked EXIT0, completed load/workload counts and
rates, complete zero-error read/scan/WAL summaries, an inactive unit with no
main PID, and absent bound processes. Top-level YCSB counts alone are not a
success oracle: ClientThread counts attempted operations, so the adapter's
failure summaries must also be checked. Unexpected or failed state halts the
queue and preserves the database for diagnosis.

Only a validated successful arm's exact database directory can be reclaimed
before the next arm. Preserve all telemetry/results; retain the final F store.
A STOP_AFTER_CURRENT marker in the queue directory prevents further launches
without signalling the running database. Any immediate stop request must bind
to the exact current child's status/unit/main PID/request timestamp and use
bench/stop_tracked_ycsb_run.sh. Stopping the controller alone is not a command to
terminate its independently tracked child.

Before the matrix, these three old stores were verified EXIT0, inactive with
MainPID0 and absent bound processes, then deleted under the standing old-store
cleanup authorization:

- /mnt/nvme1/axiom-streaming-v32-lazy-batch-2b.20260910T173006Z.PaAfnP/db
- /mnt/nvme1/axiom-streaming-v32-lazy-batch-gate.20260910T172835Z.2GWJo7/db
- /mnt/nvme1/axiom-streaming-v30-parallel-flush-gate.20260910T160909Z.uE2aJd/db

Logs, source/executable snapshots and result evidence remain. Deleted database
files are not recoverable. Free space afterward was approximately 640 GiB;
the queue retains the 600-GiB launch guard for compaction headroom.

## Superseded launch identity: intentionally canceled

The original queue below was intentionally canceled at
2026-09-10T18:20:45Z to correct its workload thread count. This was a
configuration correction requested by the user, not an engine failure. Its
partial A workload used 16 clients and is not comparable with the historical
96-client workload results. No completed A workload result is claimed.

Started 2026-09-10 at 17:58:11 UTC.

- Controller unit: axiom-ycsb-range-e-v32-abcdef-2b-queue-20260910T175811Z.service
- Controller PID: 1399997.
- Queue directory: /mnt/nvme1/axiom-v32-abcdef-2b-queue.gklwoaDR
- Current/terminal state: queue.status in that directory; history: manifest.tsv.
- Frozen controller: /mnt/nvme1/axiom-v32-abcdef-2b-launch.hU1jompD/controller.sh
- Controller SHA256: 841b0e1742f8d0321aa1148939f91efc5398b0b2d3f701cfccedd9e6811ba64c
- Source controller: bench/run_axiom_v32_2b_matrix.sh. Queue tooling and this
  new document are not yet committed; engine commit remains 8007c24.

Initial A child:

- Unit: axiom-ycsb-range-e-v32-abcdef-2b-A-20260910T175811Z.service
- Runner PID: 1400044.
- Result directory: /mnt/nvme1/axiom-v32-abcdef-2b-A.20260910T175811Z.gxNdLM
- Its tracked-service.status and launch.env independently confirm 2B load,
  2B workload, A's 50/50 read/update mixture, 16 clients, no cache, V32 engine
  checksum and exact-K carry enabled.

Prelaunch validation: bash syntax check passed. The controller's actual final
summary predicate was tested against the retained gate log transformed in
memory: correct A/2B and E/200M accepted; wrong arm count, nonzero not-found,
get/decode/scan/database/WAL errors, and a missing read summary rejected. No
benchmark or store was created by these checks. Controller lifecycle review
also covered bounded startup readiness, pinned PID/start identity, collected
successful units, and bounded terminal deactivation. User-manager Linger=yes
was verified, so the queue is not owned by the interactive connection.

These are historical, canceled identities, not the replacement launch.
Consult the replacement queue's own status before acting: it must never
inherit this queue's stop request or PID identity.

A entered its load at approximately 17:59:42 UTC, YCSB PID 1400481. At its
20-second heartbeat it had inserted 78,724,298 records. The controller had
observed and pinned that YCSB PID and remained RUNNING. A's lightweight profile:
/mnt/nvme1/axiom-v32-abcdef-2b-queue.gklwoaDR/profiles/axiom-v32-abcdef-2b-A.3JUAJaHo
Pre-calibration mixed throughput was 3399.8 MiB/s. No arm completed before
the intentional cancellation; this controller will not advance to B-F.

## Superseded A: completed load, canceled workload

The user requested continuous live monitoring after launch. At approximately
18:10:47 UTC, A completed all 2B load operations in 664.271 seconds at
3.01082M inserts/s and entered its 2B-operation 50/50 read/update phase.
Sampled process HWM at transition was 3.4537 GiB. There were no observed
pipeline-cap or RSS-reconciliation violations, and no fatal log markers.
This is a load-phase result, not a completed A arm; there is no separate load
cleanup in the combined load/run methodology.

The completed 16-client load remains a recorded load measurement, but the
subsequent partial 16-client workload must not be presented as a corrected
96-client A result. The replacement matrix starts fresh 2B-key loads for every
arm, retains E's 200M workload operations (2B for A-D/F), and uses the same
frozen engine and memory settings.

## Replacement launch: 16 load / 96 workload clients

The corrected matrix launched at 2026-09-10T18:25:46Z. At this identity
handoff, A was in pre-load disk calibration; no replacement load or workload
result had completed.

- Queue directory: /mnt/nvme1/axiom-v32-abcdef-2b-queue.wRnF1LEn
- Controller unit: axiom-ycsb-range-e-v32-abcdef-2b-queue-t96-20260910T182546Z.service
- Controller PID: 1434828.
- Frozen controller: /mnt/nvme1/axiom-v32-abcdef-2b-launch.xse4IhOt/controller.sh
- Controller SHA256: 463f6a90e453c401ea611eb57fa9edfa4069ba493e390201538f2c5ec2050da8
- Live/terminal state: queue.status; arm history: manifest.tsv, both under
  this replacement queue directory.

Replacement A child:

- Unit: axiom-ycsb-range-e-v32-abcdef-2b-t96-A-20260910T182546Z.service
- Result directory: /mnt/nvme1/axiom-v32-abcdef-2b-t96-A.20260910T182546Z.dsD7eI
- Service PID: 1434875; started_utc: 2026-09-10T18:25:47Z.
- Tracked identity and terminal outcome: tracked-service.status under that
  result directory.

All arms load 2B keys using 16 clients, then run with 96 clients. A-D and F
run 2B operations each; E runs 200M. The earlier cancellation applies only to
the superseded queue and child; it does not authorize stopping this replacement.

### Corrected A progress through 2026-09-10T18:42:52Z

The connection reset did not interrupt the persistent queue. Controller PID
1434828, runner PID 1434875 and A's YCSB PID 1435617 remained active at this
checkpoint. B-F had not launched.

- Verified phase counts: 16 load threads and 96 workload threads.
- Completed load: exactly 2B inserts in 627.974 seconds, 3.18485M inserts/s.
- Workload at 300 seconds: 492,474,618 operations, averaging 1,641,582 ops/s;
  read p99 428.80 microseconds and update p99 11.18 microseconds.
- Sampled process HWM: 3.416 GiB. No fatal log markers or sampled pipeline-cap
  or accounting violations were observed.

The historical 96-client A run had completed 475,032,713 operations at the same
300-second point (1,583,442 ops/s). Corrected V32 A was provisionally 3.67%
ahead at this checkpoint; this is not a final workload result or a completed
arm. The queue retains ownership of continued A execution and subsequent
validated A-F advancement.

### Corrected A: completed process, service verification pending

By 2026-09-10T18:59:59Z, A's YCSB process had completed successfully with
exit 0. Its service was still performing post-run disk calibration; terminal
service verification and advancement to B were pending at this checkpoint.

| Measurement | Corrected V32 A |
|---|---:|
| Load, 16 clients | 2B inserts; 627.974 s; 3.18485M inserts/s |
| Workload, 96 clients | 2B operations; 1302.46 s; 1.53556M ops/s |
| Cleanup | 6.65302 s |
| Process HWM | 4,066,164 KiB / 3.877796 GiB |
| Reads | 1,000,003,672; mean 118.14 us; p99 574.46 us |
| Updates | 999,996,328; mean 5.28 us; p99 60.09 us |

The complete read, scan and WAL error summaries were all zero. Sampled
pipeline-cap and RSS-accounting-gap violations were also zero. These completed
process measurements supersede the earlier sampled HWM and provisional rate.
Evidence remains in the replacement A result directory's run.log and time.log.

Historical A completed at 1.50799M ops/s in 1326.27 seconds, with 7.25186
seconds of cleanup. V32's final workload rate is 1.828% higher; the rate
including workload plus cleanup is 1.865% higher. Process HWM increased by
210.406 MiB (5.595%). This is a modest single-run workload gain, not a
statistically established improvement. Later slowdowns narrowed the early
checkpoint advantage, reinforcing why the 300/450-second comparisons were
provisional.

Load throughput is 87.003% above the historical 1.7031M inserts/s, but that
historical load used 96 clients versus 16 here, alongside engine/environment
differences. It is not a controlled attribution of the load gain to V32 alone.

### A memory accounting and settled routing quality

At A's RSS peak, 272 MiB of whole source/destination `Chunk`-table overlap
was present and subsequently released at source retirement. This allocation
is outside the narrow enforced one-bit budget: that gate covers routing
scratch, packed duplications and packed-chunk replacements, not whole `Chunk`
tables. Passing the gate therefore does not establish that total TRL transient
memory is at most one bit per key.

All 416 in-band cap checks, 425 lazy-widen cap checks and 129 flush-lazy
summaries passed. For bucket 40, the gate covered 1,301,433,600 physical
routes: its limit was 162,679,200 bytes and its recorded peak 162,678,820 bytes.

| Settled measurement | Corrected V32 A | Historical A |
|---|---:|---:|
| Raw map bytes | 2,555,822,928 | 2,729,592,896 |
| Physical map bytes, excluding fences | 2,864,458,096 | 2,896,881,536 |
| Physical route entries | 2,228,373,027 | 2,328,614,813 |
| Unique keys | 2,000,000,000 | 2,000,000,000 |
| Measured FPR | 4.8859% | 5.0562% |

Final physical map bytes were 1.119% lower; fences are accounted separately.
All settled debts, migration, staging, duplicate and retiring counters were
zero. Physical route counts are not unique-key counts, so their difference
must not be described as a change in the 2B-key dataset size.

The logged segment-summary BPE comparison is:

| Logged metric | Corrected V32 A | Historical A |
|---|---:|---:|
| Segment peak BPE | 10.66 | 10.02 |
| Segment worst BPE | 11.01 | 10.84 |
| Final settled physical BPE, excluding fences | 10.283585598256 | 9.952291018085 |
| Final settled physical BPE, including fences | 11.188356772369 | 10.840498453876 |

These are the logged segment-summary metrics, not whole-process RSS. They
must not be substituted for total map bytes divided by the 2B unique-key count.

### A terminal verification and B launch

A's tracked service completed with exit 0 at 2026-09-10T19:01:07Z. The queue
recorded SUCCESS at 19:01:13Z, then removed only A's validated result-directory
`db` at 19:01:20Z. That database deletion is not recoverable; its logs and
result evidence were retained.

B launched sequentially after that cleanup:

- Unit: axiom-ycsb-range-e-v32-abcdef-2b-t96-B-20260910T190120Z.service
- Result directory: /mnt/nvme1/axiom-v32-abcdef-2b-t96-B.20260910T190120Z.98LCFw
- Runner PID: 1483494; YCSB PID: 1484047.
- Service started: 2026-09-10T19:01:21Z; load started: 19:02:52Z.
- Confirmed configuration: fresh 2B-key load with 16 clients, then 2B workload
  operations with 96 clients, 95% reads / 5% updates, and explicit cache 0.

This records B's launch, not a completed B result. Its own tracked-service.status
and the replacement queue's status/manifest remain the lifecycle authority.

### B completed load and initial workload progress

B completed exactly 2B load operations in 633.953 seconds at 3.15481M
inserts/s. Its workload started at approximately 2026-09-10T19:13:26Z,
with 96 run threads confirmed. At 20 seconds it had completed 9,802,150
operations, averaging 490,108 ops/s, while early compaction was active.
This is an initial workload checkpoint, not a final performance comparison;
B's service continues.

At the later 1850-second checkpoint, B had completed 1,371,814,572 operations
(68.59%), averaging 741,521 ops/s with a recent interval rate of 838,740 ops/s.
Sampled HWM was 3.6907 GiB; the observed checks showed no errors. This remains
an in-progress measurement, not B's final result.

### B completed; C launched

B completed with exit 0 and zero reported read/WAL errors:

| Measurement | Corrected V32 B |
|---|---:|
| Load, 16 clients | 2B inserts; 633.953 s; 3.15481M inserts/s |
| Workload, 96 clients | 2B operations; 2671.55 s; 748,628 ops/s |
| Cleanup | 4.50946 s |
| Process HWM | 3,870,012 KiB / 3.690731 GiB |
| Reads | 1,900,010,336; p99 692.22 us |
| Updates | 99,989,664; p99 7.29 us |

Historical Axiom B in the older point-workload queue completed at 754,101
ops/s in 2652.16 seconds, with 5.2922 seconds of cleanup and a process HWM
of 3,836,184 KiB. V32's workload rate is approximately 0.726% lower: a modest
single-run difference, not definitive evidence of a regression. Historical
loads used 96 clients versus 16 here, so load comparisons retain that caveat.

The queue has completed A and B. C launched into pre-load calibration:

- Unit: axiom-ycsb-range-e-v32-abcdef-2b-t96-C-20260910T195950Z.service
- Result directory: /mnt/nvme1/axiom-v32-abcdef-2b-t96-C.20260910T195950Z.oWp2vT
- Runner PID: 1545629; started_utc: 2026-09-10T19:59:50Z.

This is C's launch identity, not a completed C result. The matrix remains
unchanged, and its tracked statuses govern subsequent advancement.

At 2026-09-10T20:04:41Z, C's 200-second load checkpoint was 671,012,177
of 2B keys, approximately 3.355M inserts/s cumulatively, with sampled HWM
1.694 GiB and no observed errors.

C subsequently completed exactly 2B load operations in 616.305 seconds at
3.24515M inserts/s. Its read-only workload began at 2026-09-10T20:11:38Z;
run.log:88716 confirms 96 run threads. At 20:11:41Z, C's YCSB PID 1546099
was active, sampled peak RSS was 3.4757 GiB, and sampled pipeline-cap and
RSS-reconciliation violations were zero. The live process command line
independently confirmed final `loadthreadcount=16` / `runthreadcount=96`,
read proportion 1.0 with all mutation proportions zero, 2B records and 2B
workload operations, and explicit `page_cache_bytes=0`. This is a workload
start checkpoint, not C's completed workload result.

### C read-rate dip: confirmed physical retirement tail

The observed drop from approximately 422K to 335K reads/s occurred after
bucket 40's producers finished at 20:13:21.311957Z, routing drained at
20:13:22.907906Z, and metadata/registration completed at 20:14:15.808093Z.
There was still no completed free-inputs/retire-delete phase at 20:18:40Z.

All 59 sampled thread snapshots from 20:16:08-20:17:08Z placed compactor
TID 1546171 in uninterruptible sleep: 41 in `flush_work`, 18 in
`xlog_wait_on_iclog`. All 24 routing, eight range, eight flush and eight sort
workers were asleep; 4,849 of 5,664 reader-thread samples waited in
`blk_io_schedule`. A read-only kernel-stack inspection confirmed the path
`unlink → iput/evict → xfs_fs_destroy_inode → xfs_inode_mark_reclaimable →
xfs_inodegc_queue → flush_delayed_work → __flush_work`. The XFS mount includes
`rw,noatime,discard`.

Thirty-second device samples showed the following correlation; timestamps
are UTC on 2026-09-10:

| Sample | Read IOPS | Read latency | Discard GiB/s | Discard latency |
|---|---:|---:|---:|---:|
| 20:15:30 | 427,070 | 201 us | 0.822 | 7,217 ms |
| 20:16:00 | 351,152 | 249 us | 0.436 | 16,890 ms |
| 20:16:30 | 340,120 | 258 us | 0.110 | 17,661 ms |
| 20:17:00 | 347,600 | 252 us | 0.175 | 36,597 ms |

Writes were only 0.20 MiB/s in the first sample, and CPU use fell from roughly
eight to 6.6 cores. The physical unlink/inode-GC tail is confirmed; active
CPU merging or routing does not explain this interval. Retirement/TRIM
interference is the leading explanation for the read dip, but this passive
evidence does not isolate TRIM from other internal device work. No remount or
other runtime mutation was made. This evidence informs the deferred
progressive-reclamation task without establishing that spreading deletions
alone will eliminate the interference.

Bucket 40's `merge-retire-delete` subsequently completed: exact phase timestamps
1789071255808107-1789071557957484 us correspond to
20:14:15.808107-20:19:17.957484Z, an elapsed 302,149,377 us
(302.149377 seconds, just over five minutes). The next idle fold began at
20:19:23.694470Z: tier 2, five inputs, K=8, output bucket 32, logged input
work 36,229,984,256 bytes. Its retirement completed at 20:20:15.970899Z;
that fold's retirement phase took 0.145999 seconds.

C's recent read rate recovered to approximately 462K/s at 20:20:28Z and
467,836/s at 20:21:08Z. At the latter 570-second checkpoint it had completed
203,338,802 reads (356,735/s cumulatively), with sampled HWM 3.4757 GiB,
354.05 GiB free disk space, and zero observed errors or budget violations.
The recovery supports retirement/fold contention as the explanation for this
interval, but still does not isolate TRIM's contribution from other device
work. These are in-progress checkpoints, not C's final workload result.

Later C dips at approximately 20:23Z and 20:27-20:28Z were different: they
occurred after the last retirement at 20:20:15.971Z, with no engine background
phases. Routing/range/sort workers were asleep, compactors waited on idle
futexes and compaction I/O was idle. Reader samples instead showed roughly
91-92% in `blk_io_schedule`, versus 88% in a stable interval, with no sampled
reader-futex waits.

| Later 30-second sample | Read IOPS | Read latency | Writes | Discard |
|---|---:|---:|---:|---:|
| 20:21:00 | 472,686 | 177 us | 0.04 MiB/s | 0 |
| 20:23:00 | 303,213 | 295 us | 0.05 MiB/s | 0 |
| 20:27:30 | 340,661 | 258 us | 0.05 MiB/s | 0 |

Outstanding queue depth increased from approximately 84 to 88-89, while CPU
use fell from 8.7 to 5.6-6.5 cores. No ancestor CPU quota, enabled user-branch
I/O controller, memory-pressure event, kernel storage error or CPU steal was
observed. These are block/device read-latency swings, not continued physical
unlink or issued TRIM; the precise backend cause remains unresolved. A later
stable prospective NVMe-counter interval, 20:32:43-20:34:45Z, measured 156 us
device latency and zero IOPS/throughput-exceeded counter increments, but did
not catch a dip and therefore does not rule out a dip-specific limit.

The requested first post-matrix `nodiscard` experiment remains recorded in
`xfs_nodiscard_followup_2026-09-10.md`; it is not a proven remedy for these
later read-only dips. The active matrix stays unchanged, and both deferred
implementation tasks below remain required.

The device's own AWS NVMe detailed counters subsequently captured a large
read-only dip, confirming slower device read service rather than hidden
compaction. Exact derived intervals and the source command are retained in
[the seven-window evidence artifact](axiom_v32_c_nvme_read_windows_2026-09-10.json):

| Device-counter interval, UTC | Read IOPS | Device read latency |
|---|---:|---:|
| 20:33:21-20:34:45 | 471,170 | 155.988 us |
| 20:37:13-20:37:51 | 394,753 | 198.110 us |
| 20:37:51-20:38:45 | 341,038 | 241.050 us |

All performance-exceeded counter deltas were zero. The counter definitions
and nvme-cli v2.16 field mappings were checked against
[AWS's detailed-statistics documentation](https://docs.aws.amazon.com/AWSEC2/latest/UserGuide/nvme-detailed-performance-stats.html)
and the [v2.16 formatter source](https://raw.githubusercontent.com/linux-nvme/nvme-cli/v2.16/plugins/amzn/amzn-nvme.c).
The JSON formatter's EBS-oriented labels do not change the verified mapping
of this local device's counters. The data establish a substantial device-service
slowdown; they do not reveal its internal cause. No claim of garbage
collection, thermal effects, throttling or neighboring workload interference
is supported by these observations.

At 20:38:38Z, C had completed 646,264,379 reads in 1620 seconds, averaging
398,929/s with a recent interval rate of 297,638/s. Sampled HWM remained
3.4757 GiB, with zero observed errors or cap violations. `nodiscard` remains
the requested first post-matrix experiment, not a claimed fix for all later
read-only dips; this checkpoint does not change the matrix or either deferred
implementation objective.

### Streaming compaction's current transient disk limitation

The user's disk-space question exposed a distinction between progressive
routing retirement and physical source-file reclamation. In the current
implementation, streaming route transfer enables `inline_route_transfer`
(`src/compaction.cpp:7416`), while `progressive_fragments` requires that flag
to be false (`:8601`). Thus streaming compaction bypasses the existing durable
fragment/source-prefix reclamation path.

Routing entries can retire progressively, but all source SST and `.trl` files
remain until the terminal durable commit, reader-lease drain and synced source
invalidation, followed by unlink (`src/compaction.cpp:10686`). Live
`on_seal_publish` is not a restart checkpoint: recovery discards uncommitted
outputs and scratch. Streaming compaction must not be described as already
freeing source disk space progressively.

B saw approximately 54/62/65 GiB free-space lows; free space recovered to
approximately 353 GiB after terminal retirement. There were no emergency
old-store deletions. The legacy durable-fragment paths (`src/compaction.cpp:8664`
and `:8833`) could guide a future integration. The user has now explicitly
requested this deferred follow-up: "we're going to need to figure that out
eventually. It must be possible to do both." The objective is progressive
physical input reclamation alongside streaming routing, with durable
output-range/source-suffix checkpoints and reader drain before unlink.
It is not implemented; engine work remains deferred until the requested
measured runs finish, including the subsequently authorized separate Rocks C
follow-up documented below. No order between this task and adaptive optional
folding has been fixed.

## User-authorized stale-payload cleanup during C

Cleanup started at 2026-09-10T20:54:27Z under the user's explicit request to
clear stale database payloads while retaining logs and other evidence. The
exact manifest, log and README are retained under
/mnt/nvme1/stale-payload-cleanup.20260910T2053.SYna6ln4/.

The first wave covered 71 stale direct `db` directories and 18 known probe/trash
targets and finished at 20:58:36Z (89 targets). The second wave removed 32
extra test files and finished at 20:58:40Z. Available space at
the start was 380,037,251,072 bytes (353.94 GiB), with the filesystem 90% used.
Deleted payloads are not recoverable; retained run evidence is outside the
cleanup targets.

At cleanup start C remained alive and unchanged; its preceding checkpoint was
954,057,724 reads at 20:53:28Z. Cleanup and resulting TRIM could interfere with
its measurements. Subsequent C aggregate results include this maintenance
interval, and later matrix arms inherit changed device occupancy: they must
not be described as unchanged-device-state controls. No engine, configuration
or queue change accompanies this cleanup. The deferred experiment and both
implementation objectives below remain pending.

### User-directed C stop and fresh `nodiscard` mount

The user subsequently requested the `nodiscard` test immediately and stopping
the contaminated C run. C was stopped through its bound tracked-run identity
at 2026-09-10T20:58:54Z. Its last checkpoint was 1,080,786,805 reads at
20:58:48Z: the workload is incomplete, not a completed 2B C result. The old
queue was prevented from advancing; no old stop request applies to a replacement.

The 20:58:18Z remount attempt returned success without changing `discard`.
A fresh unmount/mount was then completed and verified at 20:59:51Z, with no
remaining file-descriptor users and no forced unmount. Effective XFS options
were `rw,noatime,inode64,logbufs=8,logbsize=32k,noquota`, with `discard` absent
(the `nodiscard` default). Journaling, durability behavior and fstab were
not changed.

The stopped C database alone was removed from 21:00:46Z to 21:00:55Z
(8.42 seconds); all four `/sys/block` discard counters stayed unchanged.
Its logs and telemetry remain, but deleted database payloads are not
recoverable. Available space afterward was 3,629,421,236,224 bytes.

Fresh-load C/D/E/F runs using the same frozen engine are the requested
continuation, with replacement identities recorded below. This combines a
major device-occupancy reduction with disabling online discard; any result
must not be attributed solely to `nodiscard`. Both deferred engine
implementation tasks remain pending, and no engine changes are part of this
configuration experiment.

### Current resume identity: `nodiscard` C/D/E/F

The replacement queue launched C at 2026-09-10T21:02:40Z. Resume monitoring
from these identities, not the stopped 19:59:50Z C service:

- Queue: /mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj
- Controller unit: axiom-ycsb-range-e-v32-nodiscard-cdef-2b-queue-t96-20260910T210220Z.service
- Controller PID: 1609064.
- Launch/configuration handoff: /mnt/nvme1/axiom-v32-nodiscard-cdef-2b-launch.6hj0AIEn/README.md
- Frozen controller SHA256: c3a21825a33f22bae8982ff0842c6c779a92beead7f20bbaf8fcd61489f58118
- C unit: axiom-ycsb-range-e-v32-nodiscard-cdef-2b-t96-C-20260910T210240Z.service
- C result directory: /mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-C.20260910T210240Z.Ky8q38
- C main PID: 1609129; YCSB PID: 1609139.

The old stop request at 20:58:38Z binds only to the old C service, never
this replacement. This controller runs C/D/E/F only: completed A/B are
retained and not rerun. The frozen V32 engine and memory settings remain
unchanged, with 2B fresh-load records per arm, 16 load / 96 workload clients,
2B workload operations for C/D/F and 200M for E, and no explicit page cache.
Each arm checks mount identity/no-discard status and records free space;
free bytes before C were 3,656,585,916,416.

Optional pre/post fio calibration is skipped because authorized cleanup
removed `/mnt/nvme1/fio_frontier_test`; the runner reports `fiocal disabled`.
No replacement calibration traffic was introduced during active C.
The 250ms workload I/O/CPU/memory profiles remain enabled. Combined mount
and occupancy changes remain a comparison caveat, not isolated TRIM evidence.

At the replacement C load's 230-second checkpoint, 760,690,197 keys were
inserted (approximately 3.307M/s cumulatively), versus 795,123,175 keys at
230 seconds in old C: 4.33% fewer keys at this point. This early checkpoint
is not a final load win or loss.

The user's instrumentation-overhead question is recorded separately in
[the profiling note](v32_instrumentation_overhead_2026-09-10.md). Measured
external sampler CPU was small in the observed interval, but excludes
substantial internal snapshot work and does not establish total overhead.
No instrumentation settings changed; the queue continues as configured.

### Replacement C load: no improvement; post-load fold tail much shorter

Replacement C completed exactly 2B load operations in 638.289 seconds at
3.13338M inserts/s, 3.44% below old C's 3.24515M/s in 616.305 seconds.
Sampled load HWM was 3.4664 GiB, with zero observed errors or gate violations.
There is no load win.

Matched load-profile measurements, old C followed by replacement C:

| Measurement | Old C, discard | Replacement C, nodiscard |
|---|---:|---:|
| Average read bandwidth, GiB/s | 1.405685 | 1.372971 |
| Average write bandwidth, GiB/s | 2.350817 | 2.285381 |
| Total reads, GiB | 864.870 | 874.934 |
| Total writes, GiB | 1446.378 | 1456.373 |
| Time below 1 GiB/s combined I/O | 40.249 s | 42.497 s |
| Load retirement time | 17.789 s | 13.221 s |
| Device discard operations / GiB | 27,711 / approximately 1143.984 | 0 / 0 |

The large post-load bucket 40 merge showed a different result. Both used
source buckets 35/34/33/32 and 128 range partitions. Input route counts were
1,285,626,768 old versus 1,298,136,656 new (approximately 0.97% more new):

| Post-load bucket 40 phase | Old C | Replacement C |
|---|---:|---:|
| Body | 94.22 s | 85.97 s |
| Metadata | 52.8766 s | 0.420323 s |
| Registration | approximately 0.01 s | 0.131096 s |
| Physical retirement | 302.149377 s | 1.851678 s |
| Total | 452.36 s | 91.06 s |

New retirement timestamps were 1789074892419365-1789074894271043 us,
or 21:14:52.419365-21:14:54.271043Z. This is a strong observed phase gain,
but reduced device occupancy and disabled online discard changed together:
the difference is not isolated evidence of TRIM's causal contribution.
The following bucket 32 fold processed 211,463,952 keys in 14.67 seconds;
its 0.103398-second retirement ended at 21:15:11.954596Z.

At the 120-second workload checkpoint, replacement C had completed
approximately 26.61M reads, with a current interval rate around 395K/s and
sampled HWM approximately 3.533 GiB. Reads remain active; this is not a
completed C workload comparison. Phase/count evidence remains in the
[old C run log](/mnt/nvme1/axiom-v32-abcdef-2b-t96-C.20260910T195950Z.oWp2vT/run.log)
and [replacement C run log](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-C.20260910T210240Z.Ky8q38/run.log);
their tracked-service.status files bind the exact profile directories.
Load I/O evidence is retained in the
[old 250ms profile](/mnt/nvme1/axiom-v32-abcdef-2b-queue.wRnF1LEn/profiles/axiom-v32-abcdef-2b-t96-C.EVf0548X/io-cpu-subsecond.tsv)
and [replacement 250ms profile](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj/profiles/axiom-v32-nodiscard-cdef-2b-t96-C.dpf1MuZL/io-cpu-subsecond.tsv).

### Replacement C: settled read valley recurred

At 21:45:08Z, replacement C remained active at approximately 838M of 2B
reads (41.9%) after 1910 seconds: 438,663/s cumulatively, 459,171/s in the
recent interval, and sampled HWM approximately 3.533 GiB. A deep settled
read valley had recurred despite approximately 3 TiB filesystem free space,
zero host writes/discards, idle NVMe2, and no other YCSB or fio process.

[Retained device-counter intervals](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-launch.6hj0AIEn/settled-read-device-windows-through214352.json)
show 410,882 read IOPS / 192.78 us during 21:41:40-21:42:21Z, then
327,279 IOPS / 245.51 us during 21:42:21-21:43:52Z. Every performance-limit
counter delta was zero. Workload heartbeats fell to approximately 300-340K/s
during 21:42:48-21:43:48Z and recovered to approximately 459K/s from 21:43:58Z.
Current host write/discard activity and high filesystem occupancy are thus
not necessary for these valleys. The precise firmware/backend cause remains
unknown; this does not rule out prior device history or internal garbage
collection, nor establish either as the cause.

The real post-load metadata/retirement improvement still stands, and load
remains in the same performance ballpark. No overall final C result is yet
available. Old C is comparable only through its 2560-second heartbeat:
cleanup began at approximately 2569 seconds. The retained
`read-comparison-boundary.md` records the valid 1080-second comparison:
468,670,018 new reads versus 411,455,194 old reads, approximately 13.9% ahead.
Later old-C measurements must not be used as an unpolluted baseline.

### Requested historical RocksDB 1B workload C result

The retained
[RocksDB C status](/home/ubuntu/axiom-cpp/bench/results/ycsb-postload-1000000000-aligned-current-bcdf-1b-20260902T164317Z/ROCKS-C/load-run.status)
records exit 0, exactly 1B reads in 2303.86 seconds at 434,055 reads/s,
mean read latency 220.04 us and p99 1019.9 us. Process HWM was 2,958,816
KiB in the time report and 2,960,580 KiB in fast sampling (approximately
2.82 GiB). It used 16 load clients and 96 read clients, direct I/O with
resident metadata and no data cache. Its 1B load took 1010.43 seconds at
989,681 inserts/s. This is a 1B result, not a same-scale 2B comparison with
active Axiom C. Raw NVMe2 remains untouched; no engine or queue changes
accompany these observations.

## Connection-reset recovery and read valleys, 22:03 UTC

The user requested a status recap and continued monitoring after another
connection reset. The existing services survived; nothing was restarted or
reconfigured. Verified controller PID 1609064, C main PID 1609129 and YCSB
PID 1609139, with queue status updating normally. The active continuation is
`/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj`; C results are
`/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-C.20260910T210240Z.Ky8q38`.
At the 22:02:58 heartbeat C had completed 1,200,960,234 / 2,000,000,000 reads
(60.05%), 403,007 reads/s cumulative and 307,191/s over the last 10 seconds.
RSS was 2.7862 GiB, HWM 3.5330 GiB, free space 3120.2 GiB. Latest memory
sample had no reservation overrun or physical RSS reconciliation gap; the
run log contained no fatal/exception marker. These are live checks, not a
completed-workload correctness result.

A read-only analysis of existing heartbeats and 250 ms device samples covered
whole post-settlement intervals from 21:15:18 through 22:02:28 (2830 seconds):

| Application reads/s band | Seconds | Fraction | Mean reads/s | Device read IOPS | Linux read await | Queue depth | Process CPU cores |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| >=450K | 1510 | 53.4% | 465.8K | 470.5K | 177.7 us | 83.6 | 9.24 |
| 350K–450K | 590 | 20.8% | 415.1K | 420.0K | 204.2 us | 85.8 | 8.11 |
| <350K | 730 | 25.8% | 296.0K | 298.7K | 296.8 us | 88.6 | 6.05 |

Device aggregates omit samples straddling heartbeat boundaries (~2.5% of
time). Longest continuous low-rate span was 21:54:38–21:59:28 (290 seconds,
302.0K reads/s mean); another was 21:59:58–22:02:18 (140 seconds, 285.6K/s).
Discards were zero in every band. Host writes were small, not literally zero:
0.043–0.049 MiB/s, consistent with monitoring/log output, although attribution
cannot be established from device counters alone. The maintained queue and
increased device read latency support slower device service, not CPU
saturation, but do not identify a firmware/backend cause. Prior device
history or internal maintenance are not ruled out. No new profiler or
benchmark was launched for this analysis. C -> D -> E -> F remains active.

## RocksDB 2B C authorized and queued separately, 22:14 UTC

The user requested a RocksDB comparison at 2B scale while Axiom C remained
active. A separate one-arm Rocks C follow-up controller was launched at
2026-09-10T22:14:16Z. It waits for the entire existing C/D/E/F queue to finish,
preserving that order; no existing benchmark was interrupted or reconfigured.
At 22:14:46Z the new controller was active but `WAITING` with reason
`prerequisite-RUNNING`, with no Rocks benchmark child yet launched.

- Follow-up queue: `/mnt/nvme1/rocks-nodiscard-2b-c-followup.U5DZQZGK`.
- Unit: `axiom-ycsb-rocks-nodiscard-2b-c-followup-20260910T221416Z.service`.
- Controller PID: `1685431`.
- Frozen scripts, hashes and exact configuration:
  [launch README](/mnt/nvme1/rocks-nodiscard-2b-c-launch.bRC52Nsn/README.md).
- Source controller: `bench/run_rocks_2b_c_after_matrix.sh`; the service uses
  frozen `controller.sh` and `runner.sh`, not mutable source copies.
- Frozen Rocks binary: `/mnt/nvme1/point2b-queue.ckhASlyS/rocks/ycsb`, SHA256
  `784bb372142e90de7008ac929e4f3b6bff21ca360466020fa829f9a2aae1dcea`.

The follow-up freshly loads 2B keys using 16 clients, then performs 2B workload
C reads with 96 clients. It retains the existing `meta_direct_nocache`
configuration: direct I/O, resident index/filter metadata, no data-block cache,
4 KiB aligned blocks, 16 background jobs and four subcompactions. Record shape
and Zipfian C distribution match the existing methodology. This retained
jemalloc/O3 binary is the historical 2B E binary; the ordinary `build-rocks`
binary differs and is not substituted.

Advancement requires the exact Axiom prerequisite queue/unit/PID to report
`COMPLETE` and `completed_arms=CDEF`, followed by an inactive unit/MainPID 0
and absence of the recorded controller. Failure, pause or unexpected identity
does not launch Rocks. Preflight verifies the binary hash, exact nodiscard
XFS mount, at least 600 GiB free and no competing benchmark. No database is
deleted by the Rocks controller; logs and final store are retained. Optional
fio calibration remains disabled, with no recreation of the removed file.
The runner retains standard iostat/RSS sampling; its separate Axiom-only
profile helper is not used for Rocks. Syntax and focused success/failure
summary-validation tests passed before launch.

This is new authorization for a single Rocks C comparison. The old failed
point-workload queue remains untouched and must not be resumed; the old
missing B/D/F arms are not added. Deferred Axiom engine changes must wait
until these measured runs finish to avoid measurement contamination.

### Axiom C checkpoint and read-only device checks

At 22:14:09Z Axiom C had completed 1,408,673,411 reads (70.43%), averaging
385,938/s cumulatively and 460,271/s over the recent interval; sampled HWM
remained 3.533 GiB. Read-rate valleys had recurred before this recovery.
This is a live checkpoint, not a completed C result.

The retained
[vendor-counter artifact](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-launch.6hj0AIEn/read-windows-220243-through221215.json)
records 290,723 device read IOPS and mean read latency 280.803 us during
22:04:19–22:12:15Z. All four performance-exceeded counter deltas were zero.
Read-only checks found SMART critical warning, media-error and error-entry
counters at zero, all error-log entries zero, and no matching kernel
NVMe/PCIe/timeout/reset entries since 21:00Z. Reported temperature 273 K and
controller-busy/power-on-hour values of zero do not provide useful thermal
telemetry here. These checks do not identify the source of the delay and do
not rule out thermal or firmware behavior. No new benchmark, workload change
or costly profiler was introduced for this diagnosis.

## Replacement C complete; D launched, 22:38 UTC

Replacement C reached tracked `EXITED`, exit 0, at 2026-09-10T22:37:50Z.
This is the completed nodiscard 2B C result, superseding its live checkpoints
but not converting the deliberately stopped old C into a completed result.

| Measurement | Completed replacement C |
| --- | ---: |
| Load, 16 clients | 2B inserts; 638.289 s; 3,133,380 inserts/s |
| Workload C, 96 clients | 2B successful reads; 5064.93 s; 394,872 reads/s |
| Read latency | Mean 242.22 us; p99 2457.60 us |
| Cleanup | 6.78873 s |
| Process HWM, `/usr/bin/time` | 3,704,568 KiB / 3.532951 GiB |

Final read failure counters (`not_found`, `get_error`, `decode_error`) and
WAL errors were zero; `profile_exit=0`. Across all 10,763 valid memory-sample
rows, reservation-cap violations and physical RSS reconciliation-gap rows
were zero. Final evidence is retained in C's
[tracked status](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-C.20260910T210240Z.Ky8q38/tracked-service.status),
[run log](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-C.20260910T210240Z.Ky8q38/run.log)
and [time report](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-C.20260910T210240Z.Ky8q38/time.log).

Settled routing had exactly 2B physical entries. Accounted physical routing
bytes were 2,541,119,344: 10.164477376 BPE excluding fences. Physical fences
added 0.895704384 BPE, yielding 2,765,045,440 bytes / 11.060181760 BPE
combined. The memory ledger's logical `routing_bytes=2255798848` is a
different numerator and must not be substituted for those physical BPE
figures. Sampled `route_gate_peak=151738187` bytes is diagnostic transient
accounting already included in process RSS, not additional memory to add
to the HWM.

### Completed C: measured post-settlement read windows

Complete 10-second elapsed intervals from 21:15:18Z through 22:37:39Z
cover 4940 seconds after settlement. The final partial four-second interval
is excluded; device aggregates also exclude samples straddling heartbeat
boundaries. Wall-clock endpoints differ slightly from accumulated elapsed
time, so the duration column uses the measured elapsed intervals.

| Application reads/s band | Seconds | Fraction | Mean reads/s | Device read IOPS | Linux read await | Queue depth | Process CPU cores |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| <350K | 1570 | 31.78% | 297.30K | 300.16K | 295.25 us | 88.62 | 6.07 |
| 350K–450K | 1020 | 20.65% | 404.37K | 409.02K | 210.44 us | 86.08 | 7.91 |
| >=450K | 2350 | 47.57% | 465.04K | 469.74K | 178.17 us | 83.69 | 9.21 |

The longest continuous low-rate span was 22:02:38Z–22:10:59Z: 500 seconds
of elapsed intervals, averaging 279.77K reads/s, with its slowest ten-second
interval at 223.47K/s. First, middle and last thirds averaged 457.92K,
328.01K and 411.76K reads/s, respectively; corresponding Linux read await
was 181.49, 264.91 and 205.57 us. The decline was not monotonic: the final
third partially recovered.

Discards were zero; host writes were only 0.044–0.049 MiB/s across bands.
Maintained queue depth, higher device-path latency and lower CPU consumption
associate the slow windows with slower read service, not CPU saturation.
These are measured post-settlement windows, not a diagnosis of the internal
controller/firmware cause. Earlier partial-window aggregates above remain
historical checkpoints rather than the completed-run distribution.

### C retirement and D launch

The queue recorded C success at 22:37:58Z, then removed only C's validated
`db` directory from 22:37:58Z to 22:38:06Z under the standing cleanup
authorization. That database removal is irreversible; all logs and profiles
remain. The exact nodiscard mount was reverified and free space before D
was 3,656,324,579,328 bytes.

D started a fresh load at 2026-09-10T22:38:06Z:

- Unit: `axiom-ycsb-range-e-v32-nodiscard-cdef-2b-t96-D-20260910T223806Z.service`.
- Result: `/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-D.20260910T223806Z.DrFbHI`.
- Main PID: `1704990`; YCSB PID: `1704999`.
- Queue remains `/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj`,
  controller PID `1609064`, `state=RUNNING`, workload D, `completed_arms=C`.
- D keeps 2B initial records and 2B workload operations, 16 load / 96 workload
  clients, then 95% reads / 5% inserts with the Latest distribution.

The separate Rocks C controller, PID `1685431`, remains `WAITING` for the
whole C/D/E/F queue; no Rocks measurement overlaps D. A persisted read-only
[snapshot helper](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-launch.6hj0AIEn/monitor_snapshot.py)
can be run with `python3` after a connection reset to recover current queue
and child progress. It reads existing telemetry, not a new profiler or
benchmark. Engine implementation follow-ups remain deferred until the
requested measured runs finish.

## Axiom A-F complete; Rocks C running, September 11

The connection interruption did not stop the independent services. Axiom's
C/D/E/F queue reached `COMPLETE` with `completed_arms=CDEF` at
2026-09-11T01:41:36Z. Its controller unit is inactive with MainPID 0. Combined
with the previously completed A/B, the requested Axiom matrix is now complete.

All arms freshly loaded 2B keys with 16 clients and used 96 workload clients.
These are final top-level workload transaction rates, excluding separately
reported cleanup:

| Arm | Load seconds / inserts per second | Workload transactions | Workload seconds / transactions per second | Process HWM, GiB | Cleanup, seconds |
| --- | ---: | ---: | ---: | ---: | ---: |
| A | 627.974 / 3,184,850 | 2B | 1302.46 / 1,535,560 | 3.877796 | 6.65302 |
| B | 633.953 / 3,154,810 | 2B | 2671.55 / 748,628 | 3.690731 | 4.50946 |
| C | 638.289 / 3,133,380 | 2B | 5064.93 / 394,872 | 3.532951 | 6.78873 |
| D | 642.379 / 3,113,430 | 2B | 1905.53 / 1,049,580 | 3.560741 | 4.80370 |
| E | 641.297 / 3,118,680 | 200M | 4414.24 / 45,307.9 | 3.996162 | 77.80580 |
| F | 647.366 / 3,089,440 | 2B | 2623.45 / 762,354 | 3.835667 | 7.81256 |

A/B preceded stale-store cleanup and used online discard; C/D/E/F used the
subsequent nodiscard configuration. Optional fio calibration was present for
A/B but absent for C/D/E/F. This is not a homogeneous, isolated discard-only
comparison; the recorded device-state and recurring read-valley caveats remain.

### D/E/F final validation

The retained completed statuses bind their final paths and identities:
[D](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj/D.completed.status),
[E](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj/E.completed.status),
[F](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj/F.completed.status).
Each has tracked exit 0, `/usr/bin/time` exit 0 and `profile_exit=0`, exactly
2B load operations, and the intended final workload count. D finished
September 10 at 23:20:56Z; E and F finished September 11 at 00:46:43Z and
01:41:35Z. No `_FAILED` operation markers were present, and final
not-found/get/decode, WAL and scan/database error counters were all zero.

| Arm | Successful workload calls | Mean / p99 latency, us | Valid memory rows | Cap violations / RSS reconciliation-gap rows |
| --- | --- | --- | ---: | ---: |
| D | 1,899,998,904 reads; 100,001,096 inserts | Read 95.28 / 630.27; insert 2.94 / 6.53 | 4650 | 0 / 0 |
| E | 189,998,890 scans; 10,001,110 inserts | Scan 2184.00 / 6430.72; insert 4.31 / 12.50 | 9346 | 0 / 0 |
| F | 2,000,000,000 reads; 999,985,064 updates | Read 122.60 / 599.55; update 4.53 / 10.02 | 6291 | 0 / 0 |

All D/E/F memory CSV rows were complete; no malformed rows were omitted.
E returned 9,595,315,263 scan items, averaging 50.50 items and 10.05 pages
per scan. Its 200M transactions are not 200M returned rows.

The [E scan/merge interference note](axiom_v32_e_scan_merge_interference_2026-09-11.md)
records the existing telemetry's 24,415 transactions/s in merge-overlapping
windows versus 114,932/s without overlap. Long merge production, rather than
the short retirement tail, is the primary observed slow region. These groups
are observational and differ in layout/device state: the adaptive optional
fold policy must consider interference and payback, not assume scans always
benefit from more concurrent compaction. No runtime change or new control
accompanies this analysis.

F's final heartbeat totals 2,999,985,064 underlying engine calls because each
read-modify-write transaction contributes both a read and an update. Its
authoritative `Run operations(ops)` is 2B and rate is 762,354 transactions/s.
Do not report the summed heartbeat as 149.999% progress or approximately
1.14M transactions/s. F's underlying read count happens to equal its
transaction count because both transaction types perform one read.

Final settled physical routing accounting (BPE denominators are the listed
physical routes, not always unique user keys):

| Arm | Physical routes | Accounted routing bytes | Map BPE, excluding fences | Physical fence BPE | Combined BPE | Segment peak / worst BPE |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| D | 2,100,001,096 | 2,290,184,976 | 8.724509640923 | 0.859503886659 | 9.584013527582 | 10.51 / 11.19 |
| E | 2,010,001,110 | 2,210,363,872 | 8.797463288963 | 0.859515895491 | 9.656979184454 | 11.86 / 11.86 |
| F | 2,239,679,627 | 2,627,918,832 | 9.386766929769 | 0.866689842868 | 10.253456772637 | 10.53 / 10.99 |

Combined routing-plus-fence bytes were 2,515,804,864 / 2,426,317,360 /
2,870,557,280 for D/E/F. These physical numerators are not the memory
ledger's logical routing allocation totals. Segment peak/worst and settled
BPE refer to distinct observations and must not be conflated.

The queue manifest confirms authorized successful-store cleanup: D's exact
`db` was removed September 10 at 23:21:04Z–23:21:09Z; E's was removed
September 11 at 00:46:46Z–00:46:55Z. Both database deletions are irreversible;
their logs and profiles remain. F's final successful store is retained at
`/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-F.20260911T004655Z.Oe2NRe/db`.
Read-only checks confirmed D/E stores absent and F present. No additional
deletion was performed during this handoff validation.

### RocksDB C launch identity and initial load result

After validating the full Axiom prerequisite's completion and shutdown, the
already-running follow-up controller launched Rocks at
2026-09-11T01:41:40Z. This was the authorized sequential continuation, not a
new control run or a restart caused by the connection reset.

- Follow-up controller PID `1685431`, queue
  `/mnt/nvme1/rocks-nodiscard-2b-c-followup.U5DZQZGK`, initially `RUNNING`.
- Child unit:
  `axiom-ycsb-range-e-rocks-nodiscard-2b-c-followup-t96-C-20260911T014140Z.service`.
- Result:
  `/mnt/nvme1/axiom-rocks-nodiscard-2b-c-followup-t96-C.20260911T014140Z.2Z0SHN`.
- Main PID `1904931`; YCSB PID `1904941`; started UTC `2026-09-11T01:41:40Z`.

Rocks completed all 2B load inserts in 2036.76 seconds at 981,950 inserts/s,
then started its 96-client C read phase at 02:15:37Z. The 02:16:07Z
30-second checkpoint had 11,645,733 successful reads: 388,191/s cumulative
and 428,223/s in the latest ten-second interval. These are initial workload
measurements, not a final Rocks result. The preceding 02:14:20Z load
checkpoint had sampled peak RSS approximately 4.40 GiB; final process HWM
must be read from the completed run rather than this provisional sample.

At this initial checkpoint no old stop request applied to the child, and
engine changes remained deferred until the active run finished. The completed
result below supersedes this launch/progress state. Preserve the frozen
configuration and evidence; do not resume the old failed point-workload queue.

### Rocks read-latency valley reproduced; Axiom repeat canceled

The user canceled the planned additional Axiom C repeat because Rocks C
also reproduced read-latency valleys. No repeat had been launched; its
preparation was stopped with explicit no-launch direction. This cancellation
did not stop or restart the active Rocks child, and it did not authorize
another control run. The preparation agent subsequently confirmed it created
no files and launched nothing. The existing Rocks C measurement continued.

The retained [Rocks device-counter evidence](/mnt/nvme1/rocks-nodiscard-2b-c-launch.bRC52Nsn/device-read-windows-through0233.json)
records the following September 11 UTC windows entirely within its read
workload:

| Window | Device read IOPS | Vendor mean read latency |
| --- | ---: | ---: |
| 02:18:25–02:31:59, healthy | 457,099 | 153.684 us |
| 02:31:59–02:33:33, slow | 341,762 | 218.670 us |

All four performance-exceeded counter deltas were zero. At the 02:33:07Z
application checkpoint the recent read rate was 307,041/s and Linux read
await was 270.64 us, with negligible host writes and zero discards. Linux
await and vendor latency are different measurements over different windows;
they must not be treated as interchangeable values.

At 02:38:57Z Rocks had recovered to 446,944 reads/s recently, with
601,222,895 of 2B reads complete (30.06%), 429,445/s cumulative, current RSS
approximately 4.49 GiB and sampled HWM approximately 4.51 GiB. These remain
historical live checkpoints, not the completed workload or final HWM below.

Rocks reproducing the slower device-service latency shows that the phenomenon
is not unique to Axiom's implementation. It does not identify a particular
controller, firmware, garbage-collection or thermal cause. The observed
device-service slowdown is established; its internal cause remains unknown.
No engine, mount, profiler or runtime setting was changed for these checks.

## Rocks C complete, September 11 03:46 UTC

The tracked Rocks child exited with status 0 at 2026-09-11T03:46:32Z.
The follow-up controller reached `COMPLETE` at 03:46:36Z after validating
the full load/read counts, clean exit and terminal process identities. No
benchmark remained active. Final evidence is retained in the
[tracked result](/mnt/nvme1/axiom-rocks-nodiscard-2b-c-followup-t96-C.20260911T014140Z.2Z0SHN/tracked-service.status)
and [follow-up status](/mnt/nvme1/rocks-nodiscard-2b-c-followup.U5DZQZGK/queue.status).

| Measurement | Completed RocksDB C |
| --- | ---: |
| Load, 16 clients | 2B inserts; 2036.76 s; 981,950 inserts/s |
| Workload C, 96 clients | 2B successful reads; 5454.69 s; 366,657 reads/s |
| Read latency | Mean 260.38 us; p99 3123.20 us; p99.9 4071.42 us |
| Cleanup | 0.319592 s |
| Fast sampled RSS peak | 4,734,104 KiB / 4.514793396 GiB; 29,406 samples |
| `/usr/bin/time` HWM | 4,731,576 KiB |

The final Rocks state reported 2B estimated keys, zero pending compaction
bytes, zero running flushes/compactions and zero background errors. No
database was deleted: the Rocks `db` and all logs remain under the result
directory. The completed Axiom F store is also retained.

Axiom's completed C rate of 394,872 reads/s is 7.70% above Rocks' 366,657/s
in these particular runs. This is not an isolated engine improvement or a
stable engine ranking: Rocks experienced worse device-latency windows, and
the raw aggregate comparison includes that difference. The canceled Axiom
C repeat remains canceled; no additional control was launched.

### Completed Rocks read-window distribution

The [final analysis and measurement semantics](/mnt/nvme1/rocks-nodiscard-2b-c-launch.bRC52Nsn/rocks-c-final-window-analysis.json)
cover 5450 seconds of complete ten-second workload intervals, excluding the
final partial 4.69 seconds. Only one-second device samples strictly within
those intervals are retained (80% device-time coverage); device rates and
reads/Get are estimates from rounded iostat samples, with application counts
interpolated inside each heartbeat. Post-load background work is not excluded.

| Application reads/s band | Seconds | Fraction | Mean reads/s | Device read IOPS | Linux read await, us | Queue depth | Estimated device reads/Get |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| <350K | 1960 | 35.963% | 226,739 | 232,972 | 374.322 | 87.185 | 1.02749 |
| 350K–450K | 1690 | 31.009% | 435,421 | 449,644 | 184.334 | 82.411 | 1.03266 |
| >=450K | 1800 | 33.028% | 455,359 | 469,367 | 170.447 | 80.908 | 1.03076 |

All bands had zero discards. The middle band includes approximately 4.65 GiB
of post-load writes estimated over retained device samples; low/high writes
were negligible. The longest continuous low band lasted 470 seconds,
03:04:57–03:12:47Z, averaging 171,976 reads/s with a minimum ten-second rate
of 145,773/s. An independent [48.4-second vendor-counter window](/mnt/nvme1/rocks-nodiscard-2b-c-launch.bRC52Nsn/device-read-window-0306.json)
measured mean device read latency of 424.19 us with zero performance-exceeded
counter increments.

The low band also includes the final complete client-drain interval,
03:46:17–03:46:27Z, when demand/queue depth and latency dropped. That tail is
different from the high-latency device valleys and must not be cited as
evidence that the device slowed down further. The approximately unchanged
reads/Get across bands and increased latency during genuine valleys support
slower device read service, not sharply increased lookup read amplification.
They still do not identify its internal controller/firmware cause.

The measured-run prerequisite for the deferred implementation work is now
finished. Adaptive optional folding and progressive physical source
reclamation remain authorized, unresolved implementation objectives; neither
is claimed implemented by this result or documentation update.

## Authorized follow-on: workload-aware optional folding

The earlier direction was to "Let the queue keep rolling down the line."
The later explicit C stop and `nodiscard` request superseded unchanged device
configuration as recorded above. The measured workloads have now finished;
the implementation follow-ups remain open and no completed result should be
silently recharacterized as testing a future engine change.
The Axiom matrix contains only A-F, with E at 200M operations. The subsequent
22:14Z authorization adds a separate RocksDB 2B C follow-up after C/D/E/F;
the older failed point-workload queue must not be resumed. Its missing Rocks
B/D/F arms remain outside this new single-C authorization.

For the follow-on candidate, distinguish mandatory compactions needed to admit new
work from optional idle folds. The current `fold_idle_ms=3000` clock tracks
background flush/merge completion, not foreground activity. An adaptive policy
could weigh scan pages and run overlap alongside point-lookup latency and
device pressure, with hysteresis, rather than decide from the point/scan
operation ratio alone. Any measured future benefit must repay its rewrite
cost. No exponential gain is implied, and no such policy change is part of
the current measurements.

The user correctly rejected an overstatement about obsolete-version reads:
a successful newest-first point lookup does not read older obsolete versions
after finding the newest match. The current implementation sorts candidates
by descending sequence (`src/database.cpp:3664`), probes sequentially
(`:3784`) with synchronous I/O (`:3148`), and returns immediately on success
(`:4084`); it does not speculatively read older candidates. All TRL candidates
are constructed before I/O (`src/trl_map.cpp:7853`) and their read leases are
acquired upfront (`src/database.cpp:3750`). Removing obsolete versions may
therefore reduce upfront candidate/metadata CPU work, or conditional false
candidates for other keys and misses. It does not eliminate an older-version
SST read for that successful hit, because no such read occurs. This narrower
possibility does not establish that point-lookup benefits repay a proactive
full rewrite. The matrix remains unchanged.

### Parent objective and execution order

The user has now explicitly authorized implementation after the current
workloads finish: "once we've already run our various workloads, we can then
make the adaptive scan-vs-point scheduler and have it get dynamically tuned
by effective scan load." This is an authorized follow-on implementation, not
merely a proposed idea. The required sequence is:

1. Axiom A-F and Rocks C are now complete: retain their results, surviving
   databases and documented device-state comparability caveats. No benchmark
   remains active. The old failed Rocks/point queue remains untouched; its
   missing B/D/F arms are not resumed. The subsequent Axiom C repeat was
   canceled before any files or service were created and must not be queued
   or launched under its superseded authorization.
2. Evaluate this requested continuation under XFS with online discard disabled,
   preserving journaling and all durability guarantees. The user brought this
   experiment forward before an ext4 migration or raw-backend rewrite; see
   [the quick experiment note](xfs_nodiscard_followup_2026-09-10.md).
   Reuse existing baseline evidence and measure sustained/maintenance costs.
3. Then pursue both requested implementation follow-ups, with their relative
   order still undecided: progressive physical input reclamation with streaming
   routing, and an adaptive scheduler for optional proactive folds driven
   by effective scan pages/bytes and overlap cost rather than call ratio alone.
   Protect point-lookup latency, never starve mandatory admission compactions,
   and use hysteresis. Preserve the TRLMap structure, memory and transient
   bounds; do not weaken correctness, recovery or routing quality.
4. Run focused correctness checks and representative candidate performance
   verification against the completed current baseline, without a redundant
   control campaign. Demonstrate that any benefit repays the rewrite cost.

The requested measured runs are complete, so their execution no longer
requires deferring implementation. This does not complete the parent
objective: evaluation of the nodiscard experiment, both implementation
follow-ups and verification remain. No additional control campaign is a
prerequisite to carrying that authorized work forward.
