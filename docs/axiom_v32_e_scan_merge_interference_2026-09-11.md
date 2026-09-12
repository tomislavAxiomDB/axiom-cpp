# V32 workload E: scan/merge interference

The completed 2B-key, 200M-transaction E run achieved 45,307.9 transactions/s
in 4414.24 seconds, followed by 77.8058 seconds of cleanup. The principal
observed slow region overlaps merge production, not its final retirement
barrier. This note records a read-only analysis of existing telemetry; it
does not establish that every difference is caused by compaction.

## Evidence and measurement boundaries

- [Tracked final status](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj/E.completed.status).
- [Run log](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-t96-E.20260910T232109Z.JaXRJR/run.log).
- [Existing 250ms I/O/CPU profile](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj/profiles/axiom-v32-nodiscard-cdef-2b-t96-E.qalTrKpl/io-cpu-subsecond.tsv).

The final status binds those result/profile directories. Exit and profile
exit were zero, with 189,998,890 successful scans, 10,001,110 inserts and
9,595,315,263 returned items. Online discard was disabled. The configured
`fold_idle_ms=3000` policy remained enabled; nine idle-fold starts occurred
during the workload. As documented in the matrix, that timer tracks background
activity rather than foreground scan traffic.

### Scan amplification is not point-lookup false positives

The checked scan path (`src/database_scan.cpp:590–755`) does not call TRLMap
point `Get`: it leases published run metadata and positions cursors using
ordered fences. `scan_stat_runs_` adds `runs.size()`, so the final
`runs_per_scan=6.10` counts run cursors, including deferred ones. It does not
necessarily count runs actually read, and does not count false TRL candidates.
Earlier shorthand describing this as "runs visited" was imprecise. Range-scan
amplification and point-lookup false positives are different measurements.

Completed C window aggregates showed approximately 1.0101 device reads per
Get in fast periods versus 1.0096 in slow periods: no substantial increase
in read count per Get accompanied the higher device latency. Final
negative-probe FPR was 0.029012 for E and 0.048995 for C. Those are endpoint
checks, not continuous per-window FPR measurements, and cannot establish
transient false-positive behavior during either workload.

### Workload-window aggregates

The following groups cover complete ten-second workload intervals: 4410
seconds total, excluding the final partial interval. Rates are top-level E
transactions/s, not returned rows/s. Device totals combine foreground and
background traffic; they do not independently attribute I/O to an engine task.

| Window group | Seconds | Transactions/s | Process CPU cores | Read GiB/s | Write GiB/s |
| --- | ---: | ---: | ---: | ---: | ---: |
| Overlaps a merge | 3390 | 24,415 | 7.02 | 1.442 | 0.120 |
| No merge overlap | 1020 | 114,932 | 23.97 | 2.725 | 0.00258 |

Every no-overlap interval exceeded 60K transactions/s. Layout, progress and
device state differ between groups, so the roughly 4.7-fold rate difference
is an association, not an isolated estimate of disabling compaction's benefit.
No suitable historical Axiom E comparison was located in the bounded check;
no replacement control was launched.

| Workload third | Transactions/s | CPU cores | Read GiB/s | Write GiB/s | Linux read await, us | Queue depth |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| First | 20,564 | 6.01 | 1.459 | 0.036 | 414 | 182.7 |
| Middle | 46,425 | 11.43 | 1.811 | 0.132 | 432 | 195.0 |
| Last | 69,063 | 15.39 | 1.947 | 0.111 | 368 | 161.6 |

Discards were zero. Foreground throughput increased across the thirds while
CPU and read bandwidth increased; device read await alone does not describe
the full performance change.

## Production dominates the long merges

Dates below span September 10–11 UTC. Input sizes are approximate logged
merge work in decimal GB; they are not additional resident memory.

| Output bucket | Input work | Production, seconds | Route drain, seconds | Retirement, seconds |
| --- | ---: | ---: | ---: | ---: |
| 40 | ~190 GB | 1970.224 | 2.146 | 4.566 |
| 35 | ~31 GB | 348.642 | 0.300 | 0.073 |
| 41 | ~32 GB | 565.000 | 4.739 | 0.317 |

Bucket 40 was active from approximately 23:32:06Z to 00:05:03Z; quiescence
was only 0.01 seconds. Bucket 49, with approximately 293.25 GB input work,
started at 00:39:00Z and ended at 00:46:39Z during cleanup. E's cleanup cost
must remain visible rather than treating the foreground endpoint as all work
finished.

Bucket 40's 128 partition loops sum to 15,758.14 worker-wall seconds,
approximately eight times its producer span. Categorized waits account for
1053.40 seconds, or 6.7% of that summed time. Its worst loop lasted 679.08
seconds, with 47.88 seconds of categorized waits: TRL segment 23.31, fsync
14.97, drain 9.07 and refill 0.52 seconds (rounded components).

The remaining wall time is not evidence of CPU execution: it can include
unmeasured blocking, scheduling delays and other work. In particular, do not
interpret approximately 93% unclassified worker-wall time as CPU saturation.
The low total CPU consumption in overlapping windows makes that inference
especially inappropriate.

### Existing thread-wait evidence

The retained [thread snapshots](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj/profiles/axiom-v32-nodiscard-cdef-2b-t96-E.qalTrKpl/thread-waits.tsv)
and [per-thread CPU samples](/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj/profiles/axiom-v32-nodiscard-cdef-2b-t96-E.qalTrKpl/pidstat.tsv)
provide 58 snapshots per comparison window. During bucket 40 production,
September 10 23:40:01–23:41:01Z (epochs 1789083601–1789083661), throughput
was 19,702 transactions/s and the workload-start `ycsb` thread cohort used
4.73 CPU cores. In the quiet September 11 00:14:01–00:15:01Z window (epochs
1789085641–1789085701), these were 105,624/s and 21.26 cores. Cohort CPU is
not a substitute for the whole-process CPU aggregates above.

Slow-window samples of the two `axiom-part` cohorts:

| TIDs | Futex waits | `blk_io_schedule` | Other D-state | Runnable | Combined CPU cores |
| --- | ---: | ---: | ---: | ---: | ---: |
| Persistent 1756731–1756738 | 257 | 172 | 33 | 2 | 0.0127 |
| New 1782051–1782058 | 248 | 216 | 0 | 0 | 0.0013 |

Across 928 thread snapshots, 54.4% were in futex waits, 45.4% in D-state
and 0.2% runnable. The 33 other D-state observations were 19
`folio_wait_bit_common`, 12 `flush_workqueue`, one `xlog_wait_on_iclog` and
one unknown. The new cohort appeared at 23:32:07Z; identical thread names
alone do not establish which cohort is a producer or I/O helper. In the quiet
window, persistent partitions were normally idle in futex waits (464/464
samples) and the new cohort was gone.

All 24 `axiom-route` threads were in futex waits in all 1392 slow-window
samples, with zero measured CPU. The WAL-sync thread was in D-state in all
58 samples: 22 folio waits, 24 workqueue-flush waits and 12 XFS-log waits.
The 96 I/O-active `ycsb` threads were in `io_cqring_wait` in 5108/5568 samples
(91.7%) during the slowdown, versus 3147/5568 (56.5%) in the quiet window.

This narrows the target to kernel I/O/flush waits and propagated
synchronization, not expensive computation in the sampled partition/routing
threads. It does not prove an XFS lock or page-table cause, identify the
dependency behind each futex, or classify every second of the full merge.
Targeted kernel stacks and futex-dependency tracing during a representative
candidate can resolve those dependencies; this evidence does not authorize
an additional control rerun. These observations use existing profiling only.

### Bounded source mapping of the partition cohorts

The persistent pool is created at `src/compaction_executor.cpp:54–55`;
`WorkerMain()` names each worker `axiom-part` at lines 166–168. Each active
merge partition constructs an `AsyncPageWriter` at
`src/compaction.cpp:4840–4842`. Its constructor starts one helper thread at
`include/async_page_writer.h:78` without setting a distinct thread name.
`NameCurrentThreadStack()` names the stack mapping, not the thread
(`lib/rinne/include/vma_name.h:36–56`). Thus the eight new same-named threads
appearing immediately after bucket 40 starts are strongly consistent with
the per-partition writer helpers inheriting their creators' names. The TID
mapping remains a source-and-timing inference, not a captured stack identity.

Two concrete targets for a future representative blocked-stack capture are:

- Writer helper: `AsyncPageWriter::Run()` waits on `cv_work_` at
  `include/async_page_writer.h:127` and issues blocking `write()` at line 150
  to an SST opened `O_WRONLY | O_CREAT | O_TRUNC | O_DIRECT`
  (`src/compaction.cpp:4813–4814`). This fits the new cohort's alternating
  futex and block-I/O waits. The producer's paired waits are `Acquire()` and
  `Drain()` at `include/async_page_writer.h:98` and 115. The low recorded
  Acquire time means those waits must not simply be assumed to explain the
  unclassified producer wall time.
- Persistent producer's synchronous file path: SST rollover drains writes,
  calls `fsync()` (`src/compaction.cpp:5662–5687`), writes the TRL segment
  (`5691–5698`), closes the SST (`5700`), and later creates the next SST
  (`5988–5989`). A stack can distinguish the direct-write completion path
  from file creation, metadata/log, or other synchronization waits. As a
  separate corroborating thread, `axiom-walsync` calls `fsync(sync_fd)` at
  `src/database.cpp:7666`; its observed D-state does not identify the
  producer's exact dependency.

There is no explicit same-data-inode scan/write dependency in this checked
publication path. At rollover, inline output publication occurs only after
the drain/fsync/close sequence (`src/compaction.cpp:5962`), before opening a
different next SST. The final partial SST is likewise closed before
publication (`6149–6154`). Scans acquire their published SST paths through
`src/database_scan.cpp:426–428`, opened read-only/direct by the FD cache
(`include/database.h:1390`). Shared filesystem/device resources remain
possible sources of interference, but these sites do not substantiate a
claim that scans repeatedly read the same SST inode while its producer is
still appending to it, or that a particular XFS lock is the cause.

This follow-up read source only and changed this note only; no engine,
runtime configuration, profiler, build, or benchmark changed.

## Implication for the authorized follow-up

Focus the next implementation work on coexistence during merge production:
what prevents foreground scans and background producers from making progress
together, and whether optional folds repay their immediate interference.
The short recorded drain/retirement tails are not the dominant duration in
these merges, so removing a final barrier alone cannot recover those minutes.

The adaptive policy must consider interference and expected payback, even
for scan-heavy traffic. It must not blindly schedule more optional compaction
when it sees scans. Required admission compactions must continue to make
progress, and any proposed scheduling change must preserve durability,
recovery, TRLMap structure and memory/transient bounds. The overlap grouping
is evidence for prioritizing this candidate, not a proven fix or a forecast
of a 4.7-fold end-to-end gain.

No runtime settings, engine implementation or profiling changed for this
analysis. Implementation remains deferred until the active Rocks C comparison
finishes; monitoring continues independently.
