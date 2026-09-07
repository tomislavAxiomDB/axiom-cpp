# Uncached scan / fold stall investigation — 2026-09-07

## Scope and invariants

Follow-up to Claude session `bd397ef5-a2b1-492d-8729-d974c208ffbf`.
Keep the existing TRLMap, tier structure, route visibility, file leases,
durability ordering, and memory/FPR bounds. No cache added, no foreground
concurrency cap, no settling period excluded from the workload clock.
The previous agent's uncommitted scratch-preallocation work is preserved.

## Implemented and tested

- **Scan stops before advancing beyond the requested result limit.** A real
  uncached, page-boundary regression failed before the fix with one requested
  record but **2 pages / 2 decoded pages / 2 I/O waves**. After the fix it uses
  **1 / 1 / 1**; limit 3 uses exactly 3 / 3 / 3. Corrupting the fixture's next
  page leaves limit 1 successful and makes limit 2 correctly report an error.
  No new hot-path counters, memory, I/O scheduling, or durability behavior.
- **Removed a redundant finalization directory sync.** The new
  `BucketMetadata::finalize_runmeta_atomic` first durably writes and renames
  the complete `.rmeta` (file fsync + directory fsync), then prunes superseded
  fragments without another directory fsync. Compaction uses this API rather
  than separately publishing and durably deleting obsolete fragments. Generic
  fragment removal retains its barrier for rollback/source-deletion callers.
  No live-data durability barrier, compatibility file, or ordering guarantee
  was removed. The measured redundant cleanup sync reached 7.971 s in one
  diagnostic fold; this is **not yet an end-to-end speedup claim**.
- `Database::ReadScanPages` now sends scan waves through the **nonblocking
  foreground observation path in latency mode**, independently of the legacy
  `AXIOM_SCAN_IO_SCHED` admission opt-in. Off and legacy-bypass remain controls.
- Added a real disk-backed Scan regression holding the entire background
  budget. Before the fix: **0 scan grants**. After: **286 grants, 0 queue ns**.
  The prior latency unit tests called Acquire directly and missed the wiring.
- `AXIOM_PHASE_TRACE=1` enables cold-path timings for compatibility metadata
  writes, `.rmeta` streaming, fsync, directory sync, assembly, publication,
  fragment cleanup, and retirement. It does not change I/O ordering. Logging
  preserves errno. Each event has UTC and monotonic timestamps.
- The existing YCSB routing sampler optionally writes `.scans.tsv` cumulative
  counters, I/O class samples, scheduler feedback, and tier counts. No new
  hot-path counters or per-item state. Iostat reports explicit UTC timestamps.
- `bench/analyze_scan_stall.py` joins by timestamps, not row indices, reports
  sample-boundary skew, and request-weights device mean latency. Application
  wave latency and device request latency are different populations.
- The fresh-data probe now partitions **64 GiB total** into 24 disjoint,
  64-KiB-aligned extents; dry-run checks cover nondivisible totals. JSON checks
  actual bytes and errors. Artifacts are retained; logs use absolute time.
  Its differently shaped fresh/old readers are explicitly not a matched test.
- Future YCSB launches execute a per-run script snapshot so editing the source
  launcher cannot corrupt an already-running Bash parser.

Eight C++ gates passed in 18.78 s: database_scan, database_scan_feedback,
io_scheduler_latency, runmeta_streaming, runmeta_fragments, uring_eintr,
compaction_reader_lifetime, bottom_epoch_crash_recovery. Three metadata/scan
gates also passed with phase tracing enabled. Two Python diagnostic-tool tests
passed (write geometry and deliberately misaligned clocks/weighted latency).
No commits made.

Finalization regression: a test-only linker wrapper observes real fsync calls
and can fail either the file or directory sync. Before the optimization, the new test failed
with `file=1 directory=2`; after, it passes with `file=1 directory=1`. Failed
publication must leave the recovery fragments intact. Eight combinations of
resurrected obsolete manifest/fragment names (including corrupt images) must
all recover the same authoritative `.rmeta`. Generic cleanup must still sync.
All eight focused C++ gates passed again after this change in **18.84 s**.
Seven hot-path-uninstrumented gates passed in **13.14 s**, including real scan
feedback and bottom-epoch crash recovery. Both builds also passed the expanded
regression with failures injected separately into file and directory sync.
Three Python tooling tests passed. The benchmark executable has been rebuilt;
its new SHA-256 is `068ed950ae5e96c5cc80accc041f0f204b0e7eacd22751baeff1c06a21eb27a8`.
No benchmark is left running, and no commit was made.

Important rollout caveat: the pre-existing scheduler default is latency mode,
so the scan-feedback wiring change activates steering under that default too.
The diagnostic policy result was not a throughput win. Use explicit
`AXIOM_IO_SCHED_MODE=off` for the next finalization-patch comparison to avoid
mixing the cleanup change with scan-policy activation. No end-to-end
performance run of the finalization patch has been claimed or completed yet.

## Representative reproduction (diagnostic, not a speedup claim)

Directory: `/mnt/nvme1/axiom-scan-stall-trace-off.20260907T023931Z.yiqhNO`.
Unit: `axiom-ycsb-range-e-scan-stall-trace-off-20260907T023931Z.service`.
Service PID 3078784; database PID 3078984; launch 02:39:31 UTC.
Both processes are finished. Source HEAD was `6a96beb`, plus working-tree
changes; exact binary hash and launch properties are recorded in `launch.env`.

1B loaded keys; 100M transactions; 96 clients; Workload E (95% scans / 5%
inserts); scan length uniform 1–100, Zipfian starts; 120-byte payload; cache 0;
idle fold 3000 ms, L0 minimum 1; scheduler **off**. No change to the old scratch
preallocation default. Both fio calibration brackets saved.

| Metric | Result |
| --- | ---: |
| Load | 624.166 s |
| Run | 939.783 s |
| Run throughput | 106,408 transactions/s |
| Scans / returned items | 94,999,659 / 4,797,535,526 |
| Pages / decoded pages / waves per scan | 6.01 / 5.77 / 1.44 |
| Runs consulted per scan | 3.86 |
| Scan / database / decode errors | 0 / 0 / 0 |
| Process high-water RSS | 2,140,748 KiB (2.042 GiB) |
| Settled physical routing | 1,151,862,736 bytes; 9.169 bits/route, excludes fences |
| Negative-probe FPR | 43,780 / 1,000,000 = 4.378% |
| False candidates per negative probe | 0.044778 |
| Cleanup | 4.82239 s |

Brief BPF captures add diagnostic overhead. This is not an uninstrumented
ship/no-ship comparison with the prior 109,238/s run; layouts also differ.

### Measured stall structure

- First wide scan view: 12–13 runs, about 14–16 pages/scan. Several windows
  fell to 9–28K transactions/s.
- `bucket-34` final metadata: run 77.583–89.630 s, **12.046 s**. Its `.rmeta`
  fsync alone took **7.937 s**; compatibility `.bmeta` fsync took **4.006 s**.
- `bucket-40` final metadata: run 256.099–270.830 s, **14.731 s**. `.rmeta`
  fsync **7.928 s**, `.bmeta` fsync **6.685 s**.
- Several earlier fragment fsyncs and directory syncs each took about 4 s.
  During the load, the observed metadata fsync maximum was only 19.266 ms.
- At 260–270 s throughput was 17.1–17.5K/s. After final retirement at
  273.976 s it rose to 148.5K/s in the 270–280 s window, then about 160K/s.
  This run does not demonstrate minutes of lag after the final fold completed.
- `fsync-waits.txt` records actual ~4 s fsync calls and XFS log / folio
  writeback wait stacks. Stack counts are **events, not elapsed-time shares**.
- `block-slow-sync.txt` contains 128-KiB writes with **2.678 s between block
  issue and completion**. This localizes some delay below userspace and after
  block issuance. It does **not** distinguish firmware from driver/completion
  handling, and does not establish a freshly-written-data mechanism.

The device is an EC2 NVMe instance-store device on i7i.8xlarge, XFS,
`scheduler=none`, write-through cache, WBT target 2000 us. No mount, scheduler,
IRQ, or WBT settings were changed by this investigation.

### Artifact qualifications / mistakes

- The initial block probe hooked `blk_mq_end_request`; this kernel's batched
  completions bypass it. `block-load.txt` is **invalid**, with zero matched
  completions. The corrected typed raw tracepoint probe matched **203/203**
  samples in `block-load-v2.txt`; subsequent captures use request-pointer keys
  and account for partial completions/reissues. Later captures sample all
  nonreads, plus 1/256 reads; inspect each capture's header for its sampling.
- The original sector/length pairing script is unsafe for concurrent hot-page
  reads; it was not used. The original canary comparison had ~87 s clock skew.
- The database exited 0 and both brackets completed, but editing the running
  launcher caused a final shell parse failure (wrapper exit 2 at 03:08:42).
  `tracked-service.status` was explicitly reconciled against the journal and
  `time.log`, preserving the distinction. Future launches snapshot the script.
- `/mnt/nvme1/axiom-metadata-probe.20260907T0310` is **invalid**: fio rejected
  the >4096-character filename option, so there was no read pressure. No
  conclusion is drawn from its fast write. The probe now uses relative names,
  parser preflight, a live-reader gate, and a measured-read-rate gate.

## Small write-mode experiment — completed, negative result

`axiom-metadata-probe-20260907T0313.service`, outputs
`/mnt/nvme1/axiom-metadata-probe.20260907T0313`.
Completed with exit 0 at 03:17:18 UTC. Buffered vs direct 64-MiB write + fsync
while 96 x QD4 readers issue 4-KiB random reads from 128 sampled, **read-only**
SST files of the closed database. Each case is bracketed; every fio job
reported error 0 and each writer moved exactly 67,108,864 bytes.

| Case | Read IOPS | Read mean completion | Write runtime | Explicit mid-write fsync |
| --- | ---: | ---: | ---: | ---: |
| Buffered | 605,868 | 629.6 us | 43 ms | 15.947 ms |
| Direct | 603,814 | 631.7 us | 695 ms | 1.778 ms |

This did **not** reproduce seconds-long fsync stalls. Buffered writes under
high read pressure alone are insufficient to explain the database behavior.
Do not change metadata to O_DIRECT based on the current evidence: the direct
case was slower overall here. This probe did not reproduce the preceding
large compaction write burst or the exact Axiom request distribution.

## Integrated latency-controller experiment — completed, not a throughput fix

Unit `axiom-ycsb-range-e-scan-stall-trace-latency-20260907T031824Z.service`;
directory `/mnt/nvme1/axiom-scan-stall-trace-latency.20260907T031824Z.cWWJBl`.
Service PID 3097875; YCSB PID 3098052; launch 03:18:24 UTC. Load completed in
638.135 s; scans began at 03:30:33 UTC. Same binary as the first reproduction
(`08f69bece21d903761ac3b2c0bb0100c824207fb51a30314adc80b3dbb5689b7`), same
1B/100M/96-thread uncached workload and fold properties. Differences:
`AXIOM_IO_SCHED_MODE=latency AXIOM_SCAN_IO_SCHED=0 AXIOM_PHASE_TRACE=1`.
Explicit legacy scan-admission bypass must not suppress latency feedback.
The script is now a frozen per-run snapshot. The block tracer additionally
records hardware-queue index, issue/completion CPU, and request flags.

This is a diagnostic policy test, not a claimed percentage speedup: the two
Axiom runs bracketed small fio experiments and their final load layouts may
differ. Any shipping performance claim still needs an adjacent controlled
uninstrumented comparison.

Completed with database and wrapper exit 0 at 03:48:59 UTC; both fio brackets
saved. The frozen runner completed its status publication correctly.

| Metric | Scheduler off | Integrated latency mode |
| --- | ---: | ---: |
| Load | 624.166 s | 638.135 s |
| Run | 939.783 s | 1,009.49 s |
| Transactions/s | 106,408 | 99,060.2 |
| Scan mean | 929.83 us | 1,005.64 us |
| Scan p99 | 5,664.77 us | 6,098.94 us |
| Scan p99.9 | 12,230.66 us | 8,380.42 us |
| Scan p99.99 | 18,120.70 us | 12,525.57 us |
| Pages / runs / waves per scan | 6.01 / 3.86 / 1.44 | 6.44 / 4.26 / 1.50 |
| Peak RSS | 2,140,748 KiB | 2,133,232 KiB |
| Settled routing physical bytes | 1,151,862,736 | 1,156,265,920 |
| Routing bits/route, excluding fences | 9.169 | 9.204 |
| Negative-probe FPR | 4.378% | 4.3581% |
| False candidates/negative probe | 0.044778 | 0.044571 |
| Scan / database / decode errors | 0 / 0 / 0 | 0 / 0 / 0 |
| Cleanup | 4.82239 s | 4.80423 s |

The latency arm completed 94,999,255 scans and 5,000,745 inserts, returning
4,797,468,581 items. Its 142,295,975 scan-wave grants had **zero admission
queue ns**. There were 1,572 background-budget reductions. Cumulative
background waiting was 647.587 thread-seconds across the entire load/run.

This is a **negative throughput result**, despite better rare-tail scan
latencies. It does not justify recommending the controller for this workload,
nor attributing a precise percentage effect to policy alone. Keep the confirmed
scan-feedback wiring fix distinct from the unproven scheduling policy.

Measured findings:

- Scan feedback is active despite `AXIOM_SCAN_IO_SCHED=0`: tens of millions of
  scan grants and **zero foreground admission queue ns**. The background limit
  reached its 64-unit floor; the controller does affect this workload.
- The seconds-long metadata stalls remain. Final `bucket-34` metadata took
  11.952 s at run 181.497–193.449 s. `bucket-52` took 30.499 s at
  234.348–264.847 s, including 22.525 s to persist metadata and 7.974 s to
  remove fragments and sync the directory. These are nested, not additive.
- The corrected 120-s fsync wait probe sums actual sleeping time by kernel
  stack, excluding scheduler preemption markers. For `axiom-walsync`, it
  measured 56.297 s waiting for XFS CIL work, 31.978 s waiting for page
  writeback, and about 16.9 s in XFS log-record waits. Compaction workers also
  waited for these paths; their measured WBT wait was only 0.133 s. Thread
  sleep times can overlap; they are not fractions of overall benchmark time.
- Slow issued writes were spread over multiple hardware queues. The short
  block captures are diagnostic samples, not coverage of all slow requests.
- Final `bucket-40` metadata took 16.021 s at run 344.939–360.960 s;
  `.rmeta` fsync took 11.315 s. Source retirement completed at 364.036 s.
- No direct-I/O or durability behavior was changed. `O_DIRECT` bypasses the
  page cache, not XFS allocation, inode, rename, or journal persistence work.

The next bounded probe expands the read working set from 128 sampled SSTs to
every SST, partitioned across 96 fio jobs to stay within fio's option-length
limit. It will compare a full-set no-burst control with an optional 2-GiB
direct-write burst before the same 64-MiB metadata-style write. Every source
SST remains read-only; all writer files are new scratch files. A new dry-run
test checks all 2,400 fixture SSTs occur exactly once across the 96 jobs and
that the burst is exactly 2 GiB. Three diagnostic-tool tests now pass.

Compatibility files are retained by this patch. Correction to an intermediate
comment: `SortedRunReader::Open` accepts `vpmeta_path` but explicitly ignores
it; inspecting its caller alone was insufficient to claim a live dependency.
Removing compatibility formats is a separate compatibility/recovery change,
not part of pruning obsolete fragments. The `.rmeta` loader prefers the
authoritative image and does not silently fall back to the compatibility
triplet if that image is corrupt.

## Full-SST-set bounded probes — completed, negative result

Frozen runner SHA-256:
`96ff6984cb3f65aeb2d49247c253e622ec2f272b841651c4a70b0f11abc55e87`.
Artifacts: `/mnt/nvme1/axiom-metadata-fullset.20260907T0346.hxphaA`.
The database reader covers all **2,201 SST files**, once each across 96 jobs,
QD4, 4-KiB random reads. Database files are opened read-only. Each metadata
writer creates a new 64-MiB scratch file and explicitly syncs halfway through.
The burst arms additionally create a new 2-GiB direct-write file, QD64, 64-KiB
writes, and end-fsync it before starting the metadata-style write.

Each arm also has normal pre/post fio device-calibration brackets. These
rewrite the existing 4-GiB calibration file for timed intervals; **64 MiB and
2 GiB describe the new probe payloads, not total physical device writes**.
The control has no additional new-file burst, not a history free of writes.

| Case | Read IOPS | Metadata write runtime | Measured midpoint fsync |
| --- | ---: | ---: | ---: |
| Full SST set, buffered, no additional burst | 606,345 | 42 ms | 14.255 ms |
| Full SST set, 2-GiB burst, buffered | 603,492 | 35 ms | 11.227 ms |
| Full SST set, 2-GiB burst, direct | 603,013 | 675 ms | 1.579 ms |

Both units exited 0: control at 03:51:51 UTC (PID 3119904), burst comparison
at 03:58:19 UTC (PID 3123155). All fio job errors were 0; exact writer byte
counts and reader-overlap/rate gates passed. This is still insufficient to
reproduce the multi-second database stalls; it does not exonerate the device
or filesystem. No O_DIRECT metadata conversion is justified by these probes.
The existing `.trl` sidecar path is also buffered and fsynced, unlike SST data;
these probes do not reproduce its full many-file/concurrent-publication shape.

After the user's request to stop spending time on diagnosis, broad probing
ended and work moved to the guarded finalization-barrier removal above.

## Resumed work: same-binary uninstrumented 1B comparison

The previous handoff was premature: it stopped before the finalization patch's
representative performance check. Work resumed at 05:29 UTC on the user's
instruction to continue.

`AXIOM_RUNMETA_PRUNE_SYNC=1` reinstates only the old obsolete-fragment cleanup
directory sync, allowing an adjacent same-binary comparison. Default/unset/0
keeps the patch. Neither setting changes live-data publication barriers. The
regression asserts that this switch restores exactly 1 file + 2 directory
syncs, while the patched path remains 1 file + 1 directory sync.

New binary: `third_party/YCSB-cpp/build-axiom-noinst-scanstall/ycsb`;
SHA-256 `dc95104d3071632a9ee5d07bf5a5529fb074710a97c90148ed986ba95267d029`.
Both adapter and core compile with `AXIOM_INSTRUMENT=0`. Four launch gates
passed in 11.99 s (runmeta_fragments, bottom_epoch_crash_recovery,
database_scan, database_scan_feedback).

First arm, patched: launched 05:34:12 UTC, unit
`axiom-ycsb-range-e-prune-noinst-patched-20260907T053412Z.service`;
directory `/mnt/nvme1/axiom-prune-noinst-patched.20260907T053412Z.WSZGSf`.
1B loaded keys, 100M transactions, 96 clients, cache 0, idle fold 3000 ms,
L0 minimum 1. Environment: `AXIOM_IO_SCHED_MODE=off AXIOM_SCAN_IO_SCHED=0
AXIOM_PHASE_TRACE=0 AXIOM_RUNMETA_PRUNE_SYNC=0`. Normal fio brackets and the
existing progress/RSS/routing samplers only; no BPF or concurrent fio probes.
The next arm will change only `AXIOM_RUNMETA_PRUNE_SYNC` to 1. No rebuilds or
other device-heavy experiments will run between the adjacent arms.

First arm's database completed at 06:01:18 UTC, exit 0; post-fio was still
running when these results were recorded. Service PID 3145260; database PID
3145465. Load took **646.465 s** (1.54687M inserts/s). Run took **883.565 s**
(**113,178 transactions/s**): 95,002,289 scans, 4,997,711 inserts, and
4,797,635,992 returned items. Scan mean/p99/p99.9/p99.99 were
872.38/5,599.23/8,667.14/14,032.90 us. Per scan: 6.03 pages, 5.76 decoded
pages, 1.44 waves, 3.90 runs; cache 0; all three error counters 0. Peak RSS
2,115,896 KiB. Settled routing: 1,154,676,672 bytes for 1,004,997,711 physical
routes, **9.191477 bits/route excluding fences**. Negative FPR 4.3534%;
0.044523 false candidates/probe. Cleanup **4.27216 s**. First/second large
fold end-writes still took **12.01/13.11 s**. The stall is not solved by the
cleanup-barrier removal. No comparison claim until the legacy arm completes.

While this arm ran, source inspection found that Scan still calls AdvanceRun
after emitting its last requested record. This can issue a needless refill
and can turn a completed result into an error on an unneeded next page. A
fresh-process `database_scan_limit` regression was added (one record exactly
fills each 4094-byte payload; limits 1 and 3 must not decode/read/submit an
extra page). It is **not yet built or run**, and the production scan loop has
not yet been changed. Builds and the red/green check wait until this benchmark
pair finishes. These test/CMake-only source changes alter the second arm's
working-diff hash, but not its benchmark binary hash or behavior.

The patched wrapper finished at **06:02:49 UTC, exit 0**, after both fio
brackets. Read ceiling was 317.0 MiB/s before and after; write ceiling
3370.6/3323.6 MiB/s; combined read/write 125.4/3258.9 before and
123.9/3258.5 MiB/s after. Read p99 solo/mixed was 346/561 us before and
375/561 us after. No benchmark or fio process remained before the next launch.

Second arm, legacy cleanup: launched **06:03:51 UTC**, unit
`axiom-ycsb-range-e-prune-noinst-legacy-20260907T060351Z.service`, service PID
3159944; directory
`/mnt/nvme1/axiom-prune-noinst-legacy.20260907T060351Z.zmQRBC`.
Binary SHA-256 rechecked equal to the patched arm. Same workload, configuration,
instrumentation-off state and scheduler-off setting; only
`AXIOM_RUNMETA_PRUNE_SYNC=1` differs. No stop request has been issued or acted on.

Legacy load completed in **632.747 s** (1.58041M inserts/s); database PID
3160185. Scans started at **06:15:55 UTC**. Its pre-fio read/write ceiling was
333.0/3375.5 MiB/s, combined 128.2/3258.7 MiB/s, read p99 solo/mixed 330/578 us.
The ~5% higher pre-fio read ceiling is a confounder, not a patch benefit.
Legacy folds `bucket-34/52/40` took 57.55/30.79/120.64 s total, with
12.06/27.47/12.05 s in end-writes. The merge bodies/layouts differ from the
patched arm; do not interpret a final runtime delta as a precise causal
cleanup-sync saving. After the third fold, scan throughput reached ~160K/s.

The pending scan-limit regression now also corrupts the second page of its
own private test SST: limit 1 must still return the intact first record;
limit 2 must report the corruption. This distinguishes removing an unneeded
read from suppressing required-read errors. It remains unbuilt during the A/B.

A possible larger follow-up is deferring run cursors whose first remaining
key lies beyond the requested result range. Scan currently primes every live
run even after progressive source-prefix trimming. Existing durable output
range redirects may help, but using them requires an atomic snapshot and
explicit handling of scans that cross a covered-range boundary. Also, the
current fence representation does not always provide a run's first-key bound;
SIZE_MAX from lookup is not a license to skip a run. **No deferred-read or
coverage-skipping implementation, new metadata field, or performance claim
has been made.** This is a candidate path, not another established mechanism.

### Completed uninstrumented pair: no demonstrated throughput benefit

Legacy database exited 0 at 06:30:11 UTC; wrapper and post-fio finished at
**06:31:42 UTC, exit 0**. Both tracked services are inactive, no benchmark was
stopped, and no YCSB/fio process remained before regression builds resumed.
The exact executable used by both arms is preserved as
`/mnt/nvme1/axiom-prune-noinst-patched.20260907T053412Z.WSZGSf/ycsb.used`;
SHA-256 verified equal to `dc95104d3071632a9ee5d07bf5a5529fb074710a97c90148ed986ba95267d029`.

| Metric | Patched cleanup | Legacy cleanup |
| --- | ---: | ---: |
| Load seconds | 646.465 | 632.747 |
| Run seconds | 883.565 | 850.808 |
| Transactions/s | 113,178 | 117,535 |
| Scan mean / p99, us | 872.38 / 5,599.23 | 839.90 / 5,206.02 |
| Scan p99.9 / p99.99, us | 8,667.14 / 14,032.90 | 9,519.10 / 14,557.18 |
| Pages / decoded pages / waves per scan | 6.03 / 5.76 / 1.44 | 5.77 / 5.50 / 1.42 |
| Runs consulted per scan | 3.90 | 3.62 |
| Foreground-end live runs | 4 | 3 |
| Peak RSS, KiB | 2,115,896 | 2,143,128 |
| Settled routing bytes | 1,154,676,672 | 1,144,235,952 |
| Routing bits/physical route, excludes fences | 9.191477 | 9.108335 |
| Negative-probe FPR | 4.3534% | 4.3641% |
| False candidates/negative probe | 0.044523 | 0.044634 |
| Scan / database / decode errors | 0 / 0 / 0 | 0 / 0 / 0 |
| Cleanup seconds | 4.27216 | 4.94227 |

Legacy returned 4,797,821,115 items in 94,998,797 scans, with 5,001,203 inserts.
Both used 1B load / 100M operations / 96 threads, cache 0, scan lengths 1–100,
the same uninstrumented binary and explicit scheduler off. No tracing/builds
or additional probes overlapped either arm.

Legacy post-fio: read/write ceiling 356.1/3376.7 MiB/s, combined
123.7/3259.0 MiB/s; read p99 solo/mixed 313/569 us. Its solo read ceiling
moved from 333.0 to 356.1 MiB/s, compared with 317.0 before and after the
patched arm. The layout/read-amplification difference is also material.

The patched arm was **3.707% slower in observed transactions/s**, not faster.
This does not establish a causal regression from removing a barrier: device
calibration and run geometry differ. It **does reject a throughput-win claim
from this pair**. The unit-proven redundant barrier remains distinct from a
solution to the larger stall.

Both arms delivered almost the same application scan-page bandwidth:
**2530.74 vs 2517.65 MiB/s**, computed from foreground scan counts times
reported bytes/scan divided by run seconds. These are application page bytes,
not device request IOPS or a fio ceiling. The additional pages per transaction
in the patched arm largely explain its longer runtime. Reducing unnecessary
scan reads is therefore a more promising next direction than further cleanup
barrier counting; the explicit post-limit read is the first bounded fix.

### Post-pair implementation: stop Scan at its result limit

The fresh-process regression failed in **0.11 s** on the unchanged scan loop:
`limit=1 disk_items=1 pages=2 decoded=2 waves=2`. The fix exits the merge loop
immediately after copying the final requested record into caller-owned output,
before advancing either cursor type. Existing guards still release every
memtable and run lease, and normal final accounting/error checks still run.

The regression passed in **0.11 s** after the fix, including the deliberate
next-page corruption case. Nine uninstrumented gates then passed in
**18.96 s**: runmeta_streaming, runmeta_fragments,
compaction_reader_lifetime, bottom_epoch_crash_recovery, database_scan,
database_scan_feedback, database_scan_limit, uring_eintr, io_scheduler_latency.

Rebuilt uninstrumented YCSB SHA-256:
`9ac576f655489592e3c638884061736889447c0caa452cb2c793f133e68e4fb4`.
This is **not** the binary used in the completed pair; that exact binary is
preserved above. The page-boundary test proves avoided work and correct range
error behavior, not a representative throughput percentage for 120-byte rows.
Logs: `/tmp/axiom-scan-limit-red-test.log`,
`/tmp/axiom-scan-limit-green-test.log`,
`/tmp/axiom-scan-limit-final-gates.log`.

Five normal/instrumented gates also passed in **11.74 s**: database_scan,
database_scan_feedback, database_scan_limit, runmeta_fragments, and
bottom_epoch_crash_recovery. Log:
`/tmp/axiom-scan-limit-instrumented-gates.log`. Final whitespace checks passed.
Both benchmark services were confirmed inactive and no YCSB/fio process
remained at 06:37 UTC. No commits, mount/device-setting changes, or deletion of
preserved benchmark stores were made.
