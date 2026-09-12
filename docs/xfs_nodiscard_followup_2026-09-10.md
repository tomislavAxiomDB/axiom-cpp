# Requested experiment: XFS without online discard

Initially deferred until the V32 A-F matrix completed, this experiment was
subsequently requested immediately by the user, together with stopping the
contaminated C run. Completed A/B remain recorded; fresh-load C/D/E/F using
the same frozen engine are the requested continuation. No silent runtime
reconfiguration or engine change is authorized.

## Evidence and hypothesis

NVMe1 used XFS with `discard` during the original C run. Bucket-40 input
retirement took **302.149 seconds**. A kernel stack confirmed
`unlink -> XFS inode cleanup -> synchronous workqueue wait`; other snapshots
showed XFS journal waits. During the read-rate dip (~422K to ~335K/s), device
read latency rose from ~201 to ~258 microseconds, while discard completion
times also rose sharply. Retirement is confirmed; TRIM's isolated causal
contribution is not yet proven. Full evidence and run identities are in
[the matrix notes](ycsb_v32_2b_matrix_2026-09-10.md).

Later C dips around 20:23 and 20:27-20:28 UTC occurred with no engine
background work and zero device discard, after retirement ended at 20:20:15.971.
Read latency rose from 177 to 258-295 microseconds and readers waited on
block I/O; the exact backend cause is unresolved. Subsequent AWS device-counter
windows did capture a dip: mean device read latency rose from 155.988 to
241.050 microseconds while all performance-exceeded deltas stayed zero
([retained evidence](axiom_v32_c_nvme_read_windows_2026-09-10.json)). This
confirms slower device service without identifying its internal cause.
Thus `nodiscard` remains a requested configuration experiment, not a proven
remedy for these later read-only latency swings.

The [XFS manual](https://man7.org/linux/man-pages/man5/xfs.5.html) warns of
online-discard performance costs and recommends explicit `fstrim` instead.

## Verified configuration change on 2026-09-10

Authorized stale-payload cleanup finished at 20:58:36Z (89 targets) and
20:58:40Z (32 additional files). The user-directed C stop completed at
20:58:54Z; its last heartbeat was 1,080,786,805 reads at 20:58:48Z, so it is
not a completed 2B workload result. Retained cleanup evidence is under
/mnt/nvme1/stale-payload-cleanup.20260910T2053.SYna6ln4/.

The 20:58:18Z remount returned success but left `discard` active. A fresh
unmount/mount was verified at 20:59:51Z, after all file-descriptor users were
gone and without forced unmount. Effective options were
`rw,noatime,inode64,logbufs=8,logbsize=32k,noquota`: `discard` is absent,
which means the XFS `nodiscard` default. No journaling, durability or fstab
change was made.

Removing the stopped C database at 21:00:46-21:00:55Z took 8.42 seconds;
all four block-device discard counters remained unchanged. Its evidence was
preserved; deleted payloads are not recoverable. Free space afterward was
3,629,421,236,224 bytes. The replacement runs therefore combine lower device
occupancy with disabled online discard: they are not an isolated attribution
of any performance change to TRIM.

The replacement C/D/E/F queue launched at 21:02:40Z:
/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-queue.gQD29HEj.
Its exact controller/C identities and settings are retained in
/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-launch.6hj0AIEn/README.md
and the matrix note's current-resume section. Completed A/B are not rerun;
old C's stop request does not apply to replacement C (main PID 1609129,
YCSB PID 1609139). Optional fio calibration is disabled because cleanup
removed its fixture; 250ms workload I/O/CPU/memory profiles remain active.

## Initial result: no load win, much shorter post-load retirement

Replacement C loaded 2B keys in 638.289 seconds at 3.13338M/s, 3.44% below
old C's 3.24515M/s; zero errors/gate violations were observed. Matched load
profiles showed zero new discards versus 27,711 old discard operations
(approximately 1143.984 GiB), but slightly more new read/write work and
42.497 versus 40.249 seconds below 1 GiB/s. This is not a load improvement.

The comparable large post-load bucket 40 fold, with approximately 0.97% more
input routes, completed in 91.06 versus 452.36 seconds. Metadata fell from
52.8766 to 0.420323 seconds; physical retirement from 302.149377 to
1.851678 seconds. This is a strong observed phase improvement, not an
isolated TRIM attribution: occupancy changed too. C's workload is still
running. Exact counts, phase timestamps and artifact links are in
[the matrix note](ycsb_v32_2b_matrix_2026-09-10.md).

A settled read valley later recurred under `nodiscard` with approximately
3 TiB free space and zero host writes/discards: device read service fell to
327,279 IOPS at 245.51 us during 21:42:21-21:43:52Z, with all performance-limit
counter deltas zero. Thus current host writes/discards and high filesystem
occupancy are not necessary for every valley. The precise backend cause
remains unknown; prior device history/internal garbage collection are not
ruled out or proven. This does not erase the observed post-load phase gain,
and it is not a final workload result.

## Candidate and acceptance

- Test XFS with `nodiscard`, retaining journaling, WAL, fsync and durability
  barriers. Freed filesystem blocks remain reusable without immediate TRIM.
- Verify the actual mount options and device discard counters; an old attempted
  remount did not take effect. Keep scheduled/manual TRIM out of timed workload
  intervals and record maintenance plus starting device conditions explicitly.
- Keep engine, memory, client counts and workload settings unchanged. Reuse
  completed A/B results and suitable retained C intervals with their explicit
  incomplete-run/maintenance caveats; do not label old C a completed baseline
  or launch another control run.
- Compare load and workload throughput, latency tails, retirement duration,
  read/write/discard telemetry, RSS and disk occupancy. Check sustained behavior
  and maintenance cost, not merely whether the first cleanup becomes faster.
- This removes automatic TRIM, **not** XFS journaling or inode cleanup. Reject
  claims of improvement if costs are simply deferred or durability is weakened.

Ext4 and a raw-device backend remain alternatives, not the first experiment.
No controlled ext4/XFS comparison was found. Adaptive optional-fold scheduling
and progressive durable input reclamation alongside streaming routing remain
requested follow-ups after this configuration experiment.
