# V34 workload E: bounded live write-wait capture

Initial read-only `/proc` observations, 2026-09-11 05:00:12Z and 05:00:25Z.
Those two captures used no debugger attachment, BPF, perf, fio, signals,
builds or runtime changes. Later bounded runtime probes are recorded below:
**V34 is now a diagnostic run, not a clean aggregate benchmark result.**

Run: `/mnt/nvme1/axiom-v34-seal-scan-e-2b-t96-E.20260911T044709Z.Gmccp2`.
YCSB PID: `2018811`; tracked service PID: `2018801`.
Existing profile directory:
`/mnt/nvme1/axiom-v34-seal-scan-e-queue.VLZ35Oyy/profiles/axiom-v34-seal-scan-e-2b-t96-E.SHcOmw2b`.

The active compaction was bucket-53, not the later approximately 190GB
bucket-40 fold. Its producer-begin marker is 04:58:17.616942Z, with
7,393,112,064 input bytes, eight inputs, 28 range tasks, eight active
range workers and 64 routing domains. No producer-complete marker had
appeared at capture time.

## Direct evidence

At 05:00:12Z, producer TIDs 2018867, 2018868, 2018871 and 2018873 all had
this kernel stack:

```text
blk_io_schedule+0x1e/0x40
__iomap_dio_rw+0x4a0/0x6e0
iomap_dio_rw+0x11/0x60
xfs_file_dio_write_aligned+0xeb/0x190 [xfs]
xfs_file_write_iter+0x247/0x300 [xfs]
vfs_write+0x25b/0x480
__x64_sys_pwrite64+0xa3/0xe0
x64_sys_call+0x1d12/0x2390
do_syscall_64+0x115/0x5a0
entry_SYSCALL_64_after_hwframe+0x76/0x7e
```

Their `/proc/.../syscall` entries reported syscall 18 (`pwrite64`),
length `0x10000` (64KiB), offset `0x130000`. Immediately subsequent
read-only FD resolution identified the scratch files:

| Producer TID | FD, hex / decimal | Resolved file under the run's db directory |
| --- | --- | --- |
| 2018867 | 0x1337 / 4919 | bucket-53-bottom-epoch-stream-shard-36.route |
| 2018868 | 0x1333 / 4915 | bucket-53-bottom-epoch-stream-shard-32.route |
| 2018871 | 0x1335 / 4917 | bucket-53-bottom-epoch-stream-shard-34.route |
| 2018873 | 0x1354 / 4948 | bucket-53-bottom-epoch-stream-shard-62.route |

The second capture at 05:00:25Z found **all eight persistent producers**
in that same direct-write-completion stack, each issuing a 64KiB pwrite at
offset `0x140000`:

| TID | FD, hex |
| --- | --- |
| 2018867 | 0x134f |
| 2018868 | 0x130a |
| 2018869 | 0x1333 |
| 2018870 | 0x1345 |
| 2018871 | 0x1355 |
| 2018872 | 0x1337 |
| 2018873 | 0x1336 |
| 2018874 | 0x1346 |

Changed offsets/FDs show that the two observations need not be the same
individual blocked calls; they do not measure a 13-second syscall duration.

## SST writer helpers and WAL

At 05:00:12Z, writer-helper TIDs 2044426, 2044427 and 2044429 had the
same `blk_io_schedule -> __iomap_dio_rw -> xfs_file_dio_write_aligned`
stack, but reached it through `ksys_write -> __x64_sys_write` rather
than `pwrite64`. Their syscall length was `0x100000` (1MiB).

| Helper TID | FD, hex / decimal | Resolved file |
| --- | --- | --- |
| 2044426 | 0x13a3 / 5027 | bucket-53-0202.sst |
| 2044427 | 0x131d / 4893 | bucket-53-0002.sst |
| 2044429 | 0x13b8 / 5048 | bucket-53-0102.sst |

WAL-sync TID 2018888 was executing syscall 74 (`fsync`) on FD
`0x13a1` / 5025, resolved to `wal-2438.wal`, with:

```text
__flush_workqueue+0x14e/0x430
xlog_cil_push_now.isra.0+0x74/0xb0 [xfs]
xlog_cil_force_seq+0x70/0x2c0 [xfs]
xfs_log_force_seq+0x90/0x260 [xfs]
xfs_file_fsync+0x23e/0x280 [xfs]
do_fsync+0x5a/0xe0
__x64_sys_fsync+0x13/0x20
x64_sys_call+0x124e/0x2390
do_syscall_64+0x115/0x5a0
entry_SYSCALL_64_after_hwframe+0x76/0x7e
```

A preliminary comm/wchan enumeration found all 24 routing workers
(2018843 through 2018866) in `futex_do_wait`, and the compaction-read
service 2018842 in `poll_schedule_timeout.constprop.0`. A selected route
worker stack confirmed an ordinary futex syscall; no user-space wait
object was resolved. The read-service stack confirmed `poll`.

## Interpretation and limits

The selected producer stacks identify **actual synchronous scratch-file
direct writes waiting for completion**, not merely a guessed futex cause,
route-memory admission or metadata publication lock. Source mapping places
those writes in `StreamingRouteJournal::Seal/Transfer`, called while
`ScatterStreamingProducerBlock` retains that hash-domain's append mutex.
The neighboring SST writers were also waiting for direct-write completion.

The preliminary enumeration also saw several producers on futexes, consistent
with propagated appender synchronization, but without user-space stack/lock
resolution those particular futexes are not individually attributed.

This proves the engine-visible waiting dependency. It does **not** isolate
device firmware/media delay versus kernel/filesystem completion processing
below the iomap wait, identify a specific XFS inode lock as the cause, or
measure full-run fractions from two snapshots. WAL's CIL wait is separately
observed, not proof that every direct writer waits on that same CIL dependency.

The read-only inspection stopped after the two targeted stack snapshots.

## Subsequent bounded probes and restoration

Probe packet: `/mnt/nvme1/axiom-v34-seal-gap-engine.wJidSU7I`.
These probes were performed by the parent investigation; the documentation
update only read their existing logs and the run's existing `iostat.log`.

| Probe | Interval, UTC on 2026-09-11 | Recorded action and restoration |
| --- | --- | --- |
| Scheduler | 05:02:30–05:03:00 | `none` → `mq-deadline` for 30s; log confirms restoration to `none` at 05:03:00. |
| Block request trace | Approximately 05:04:24–05:04:39 | 15s sampled issue/completion capture; attached five probes, then exited and cleared its tracking maps. No scheduler or affinity change by this trace. |
| Foreground issuance / affinity | 05:07:55–05:08:10 | All 100 threads named `ycsb` temporarily restricted from CPUs `0-31` to CPU `0`; log confirms restoration at 05:08:10. Named engine workers were not selected. |

The scheduler probe recorded `fifo_batch=16`, `read_expire=500`,
`write_expire=5000`, and `writes_starved=2`; it did not tune these knobs.
Its script checked the executable, process start ticks, mount device and
previous scheduler, with restoration on exit. The affinity script checked
executable/start identity, saved each selected thread's mask and start ticks,
and restored surviving matching threads on exit. The logged count is 100
`ycsb`-named threads, not a claim that all 100 were benchmark clients.

Evidence files in the packet are `scheduler-probe.log`,
`block-latency-probe.log`, and `read-issuance-probe.log`; the corresponding
restoration logic is in `scheduler_probe.sh` and `read_issuance_probe.sh`.
No new live probe was launched to produce this write-up.

### Scheduler change did not restore write progress

The following are means over complete one-second samples in the existing
`iostat.log`, deliberately excluding the switch boundary seconds. The UTC
ranges specify **sample-ending timestamps**. Read/write await values are
weighted by their respective completed request counts, not unweighted means
of per-second latency values. Rates cover the entire host device, not just
one class of engine I/O.

| Phase | Sample-ending UTC | Samples | Read IOPS | Write MiB/s | Write await, ms | Seconds with zero completed writes |
| --- | --- | ---: | ---: | ---: | ---: | ---: |
| Before scheduler probe | 05:02:11–05:02:29 | 19 | 359,570 | 7.294 | 852.076 | 14 |
| `mq-deadline` active | 05:02:32–05:02:59 | 28 | 310,179 | 5.934 | 1,102.731 | 21 |
| `none` restored | 05:03:02–05:03:20 | 19 | 364,912 | 6.074 | 964.526 | 15 |

This bounded check found no write-progress recovery with the available
scheduler's default settings. It is not an exhaustive scheduler-tuning study
or a controlled estimate of the scheduler's effect on final workload rate.

### Issued writes really spent seconds awaiting block completion

The block trace used `bench/block_request_trace.bt`, filtering device `259:6`
and sampling 1/256 of reads plus all non-read requests. It pairs requests by
the live request pointer, not by LBA; concurrent reads of the same page are
therefore distinct observations. Reissues retain their first recorded issue
timestamp, and partial completions are accumulated before a completion row.

The trace reports 3,218,033 issued requests, 13,666 sampled requests,
13,599 completed samples and three reissued samples. The saved text contains
13,598 parseable completion rows: 12,684 reads and 914 writes. The following
statistics use those rows only; the one-row discrepancy with the printed
completion count is not silently filled in. There were also 67 sampled
requests not reported complete at detach. Requests already in flight when
tracing began and incompletely observed requests are excluded, so this is a
censored diagnostic sample, not an unbiased full-run latency distribution.

| Completed request class | Rows | Mean latency | p50 | p99 | Maximum |
| --- | ---: | ---: | ---: | ---: | ---: |
| Sampled reads | 12,684 | 625.128µs | 136µs | 5,277µs | 7,874µs |
| Writes | 914 | 840.953ms | 1.212ms | 3,998.836ms | 3,999.172ms |

Of the completed writes, 201 took at least 100ms and 191 at least one second.
The size distribution included 86 64KiB and 643 128KiB writes; 711 write rows
were issued by `axiom-part`. Slow writes were not confined to one file type:
the trace also contains delayed `axiom-walsync`, `xfsaild/nvme1n1` and kernel
worker writes across multiple hardware queue contexts.

For example, a 64KiB `axiom-part` write issued at monotonic
`2101992055400835ns` completed at `2101996043813979ns`, taking
3,988,413µs. A 128KiB `axiom-part` write issued at `2101992046402763ns`
completed at `2101996042481743ns`, taking 3,996,078µs. Many completions
clustered near four-second boundaries despite different issuing threads and
queue contexts. This localizes substantial delay **after block request
issue**, beyond the appender mutex/admission stage; appender serialization
can propagate that delay but does not account for these issued-request times.

The trace itself adds overhead. These observations do not identify a specific
controller firmware policy, flash-media operation, hardware queue arbitration
rule, or filesystem completion mechanism, and must not be presented as doing
so.

### Reducing foreground issuance restored concurrent write progress

Using the same existing-iostat method and excluding affinity switch seconds:

| Phase | Sample-ending UTC | Samples | Read IOPS | Read MiB/s | Write MiB/s | Write await, ms | Zero-write seconds |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Before affinity probe | 05:07:41–05:07:54 | 14 | 206,575 | 939.871 | 6.722 | 1,153.362 | 10 |
| CPU-0 affinity active | 05:07:57–05:08:09 | 13 | 76,741 | 1,816.945 | 1,709.479 | 0.739 | 0 |
| CPUs `0-31` restored | 05:08:12–05:08:25 | 14 | 251,520 | 1,118.976 | 4.988 | 666.740 | 11 |

During the restricted-issuance window the device delivered approximately
1.774GiB/s reads plus 1.669GiB/s writes, **3.444GiB/s combined**, while write
completion latency fell below 1ms. Read IOPS fell but read bandwidth rose,
so the device's request-size/traffic mix also changed; it would be incorrect
to label all active-window read bytes as foreground scans.

The return to low write throughput after restoring affinity strengthens the
evidence that foreground issuance pressure/queue distribution materially
interferes with background progress. Affinity changes CPU capacity and queue
placement as well as issuance rate, and geometry progresses during the
probe, so this does not uniquely separate those mechanisms. It is sufficient
motivation to test bounded, write-feedback-driven foreground admission; it
is **not** evidence that a production admission implementation already wins,
nor a proposal to use one-core affinity as the final configuration.

The V34 aggregate now mixes the original configuration, scheduler changes,
tracing overhead, and temporary affinity changes. Retain it for diagnosis;
do not compare its overall workload rate as a clean V34 candidate result.
