# Chunk-owned streaming compaction candidate

Parent objective: improve completed 2B load throughput by overlapping SST
production and routing, without changing TRLMap representation, resident memory
class, transient allowances, recovery, scans, or the FPR contract.

Base: `127447c314a861d6b203413440214f94412d3f4a`, preserved on
`checkpoint/axiom-2b-pacing-inner-20260909`. Implementation branch:
`perf/chunk-streaming-compaction`. The mixed `/home/ubuntu/axiom-cpp` worktree
is not part of this candidate and remains untouched.

## Protocol

Opt-in `AXIOM_ROUTE_STREAMING=1` replaces the existing external all-producer
route epoch for eligible disk-only upper folds and ordinary bottom folds.
Recovery folds with two physical bottom inputs keep the existing complete-output
protocol. Range and route worker counts are unchanged.

```text
each lexicographic range worker (parallel)
  merge input KVs ────────────> produce output SST + durable .trl witnesses
       │                                         │
       └─ hash + exact contributor bits           └─ seal/fsync readable SST
                    │                                          │
           fixed-buffer direct scratch journal                 │
                    │                       publish immutable metadata union
                    └─ blocks behind published page frontier <─┘
                                        │
                       bounded chunk-aligned hash shard queues
                                        │
                      reserve scratch + duplicate debt + map overlap
                                        │
                      route consumers (parallel across whole chunks)
                                        │
                         install/reuse readable output routes
                                        │
                         remove exact source contributions
                                        │
                          release credit; reuse queue buffer

all ranges finished + route queues drained
  -> prove source conservation -> close width refresh -> final durable commit
  -> quiesce old readers -> retire source files / IDs
```

The first candidate used two fixed arena buffers per shard; that batching
scheme is rejected (see results below). The second candidate has one fixed
direct-I/O journal per shard and at most one outstanding consumer. Only admitted
consumers allocate a large hash/provenance batch from the aggregate gate.
Shards include whole authoritative lazy-widen parents, not just successor chunks.
Each producer has one fixed 64 KiB RAM staging buffer which batches dispatch
to the shared hash journals. Each journal has fixed 64 KiB read/write buffers.
This is one disk serialization pass, not a linear journal followed by a second
hash spill. A block carries the maximum relative output page of its contributors;
the minimum published relative-page frontier across unfinished producers is a
conservative visibility watermark. A producer that finishes publication stops
constraining that watermark. Producers do not need consumer progress to reach
the first SST seal. Journal files use the recovery-recognized
`-bottom-epoch-*.route` namespace and are never recovery authority.

The gate is unchanged: one transient bit per entry in the involved unique
physical levels, with the existing external protocol's 8 MiB fixed floor.
Producer/journal buffers, admitted batch capacity, control storage, kernel scratch,
destination duplicate debt, and chunk replacement/lazy-widen overlap are charged
to this gate before dispatch. Consumers remove source contributions within the
same batch (`deferred_source_level = -1`). They do not accumulate a full second
route population. The terminal source reset must find zero packed entries.

Source files and their durable metadata remain intact until terminal commit.
This allows recovery to discard incomplete output and rebuild from the original
committed source witnesses after a crash during streaming mutation.

## Read ordering discovered by the gate

The pre-existing unregistered-output priority assumed that a pending compaction
output was newer than every registered run. Overlapped publication made a real
scan regression reproducible: an unrelated newer flush could lose to an old
value in the partially published output.

Inline output metadata now carries its source maximum sequence as process-local
state. Both scan and point-read candidate ordering use that logical frontier,
not publication time. This field is not persisted; the terminal marker supplies
the same sequence authority after commit/reopen. A deterministic test constructs
real flushed old-source, newer-update, and old-output images and checks both
point and range reads against the newer update.

## Verification and measurement

- Production build completed.
- Sixteen focused checks passed after the ordering fix, including journal
  frontier/provenance/accounting, concurrent point visibility, scan/update/large
  values, lazy widening, and a crash after route mutation while SST production
  remains unfinished. The crash test checks baseline durable keys, scratch
  reclamation, continued insertion, and reopen.
- Candidate-only 100M load + 1M workload-E gate launched at 18:39:40 UTC:
  `/mnt/nvme1/axiom-streaming-v1-gate.20260909T183940Z.bEwFF8`.
  Unit `axiom-ycsb-range-e-streaming-v1-gate-20260909T183940Z.service`;
  service PID `199468`.
- Frozen candidate binary:
  `/mnt/nvme1/axiom-streaming-v1-engine.4MjwJQiG/ycsb`, SHA256
  `765c0c611b7e372b2641e5ca44daec976127df29ced54c2738bfab51dc7f2aec`.

### First gate: rejected batching

The first gate completed with exit 0 at 18:44:34 UTC. Load was 80.1327 s
(1.24793M/s), versus 43.4548 s for the existing checkpoint gate. Workload E was
29.4217 s versus 22.5408 s. All 949,934 scans succeeded, returning 47,998,746
items, with zero scan/database/decode errors. Peak RSS was 915,476 KiB.

Overlap was real but expensive: one 26,763,792-route fold submitted 13,200
tiny routing tasks, 13,009 while producers were unfinished. Insertion and
retirement each acquired about 6.62 million chunk locks; cumulative worker
insertion/removal time was 47.90/94.43 s. Fold wall time was 6.43 s versus
approximately 2.1 s in the existing gate. Zero chunk-lock contention did not
make this efficient: repeated sparse rebuilding was the problem.

The second implementation replaces per-shard RAM queues with on-disk hash
queues and large admitted batches. All sixteen rebuilt focused checks passed
in 8.78 s. Its candidate-only gate launched at 18:57:06 UTC:
`/mnt/nvme1/axiom-streaming-v2-gate.20260909T185706Z.7gDT9f`.
Frozen binary: `/mnt/nvme1/axiom-streaming-v2-engine.EurcKcMI/ycsb`, SHA256
`4b472bd9f6846037bcb064a9c38b68d60bab0070489742d5ba3c5b2b1ec35dbc`.

The old pacing-only control's database directory
`/mnt/nvme1/axiom-head-pace16-2b.20260909T145754Z.IkwuJf/db` was removed after
verifying its exited status and inactive service, recovering 286 GiB. Its logs
and measurements remain; the latest checkpoint's 2B store was not removed.

No performance improvement is established yet. Successful overlap alone does
not prove a win: repeated sparse chunk rebuilding, producer scatter admission,
and direct scratch I/O must be included in the completed result. Existing 2B
checkpoint (1.80666M inserts/s, 1107.01 s load, 6.60892 s cleanup) is the control;
do not run another control. Launch candidates with
`bash bench/run_axiom_streaming_candidate.sh gate|2b`.

### Second and third gates: admission work and remaining routing tail

Version 2 exited 0 at 19:01:40 UTC: 61.5521 s load (1.62464M/s),
27.9661 s E (35,757.5/s), RSS 933,600 KiB. All 950,438 scans and
47,993,968 returned items completed without scan/database/decode errors.
Large batches cut millions of repeated chunk rebuilds, but scatter retried
all-domain admission, including expensive chunk-bound queries, on each producer
flush. That work was removed in version 3: reject a full gate before inspecting
the map and schedule from publication/completion.

Version 3 run: `/mnt/nvme1/axiom-streaming-v3-gate.20260909T190336Z.6XO4Zw`,
exit 0 at 19:04:59 UTC. Frozen binary:
`/mnt/nvme1/axiom-streaming-v3-engine.ydtv11OU/ycsb`, SHA256
`33f299dd8b6da316fdc09a21cd6e6733faf298b64d05bf2fbb34d0343a74658e`.
Load 56.6938 s (1.76386M/s); E 24.2859 s (41,176.2/s); peak RSS
937,992 KiB. All 950,010 scans / 47,998,743 returned items completed with
zero scan/database/decode errors. User/system CPU: 527.34 / 115.26 s.
Calibration was omitted, matching the existing 100M checkpoint gate.

The 27,473,664-route fold admitted at most four batches; only 43 of 212 tasks
started before producers finished. Bound inspection cost just 0.02 s over 212
calls, but 22M records remained queued at producer completion and drain took
4.20 s. Cumulative scatter body/lock-wait time was 0.84 / 3.58 s. This identifies
insufficient consumer parallelism and a readiness wakeup gap, not expensive
admission scans, as the next actionable issues.

Version 4 reuses the checkpoint's in-place whole-chunk inner partition and
cooperative worker join for each shared streaming batch. Four target outer
batches each receive a share of the unchanged route worker pool. Extra fixed
scratch and simultaneous map replacement overlap are reserved before dispatch;
no second record array is allocated. Both initial and execution-time ownership
checks include authoritative lazy-widen parents. Sealing a journal block now
wakes only that shard: it can make an already-visible prefix large enough for
admission without another visibility publication.

Version 4 gate `/mnt/nvme1/axiom-streaming-v4-gate.20260909T191413Z.WNaBnC`
exited 0 at 19:15:32 UTC. Binary
`/mnt/nvme1/axiom-streaming-v4-engine.S2OIkPSp/ycsb`, SHA256
`b3b196c8a5a44019cece84c7904794ed727c961d9a5a3ecf6dc0ee9d3ec6296e`.
Load 52.1931 s (1.91596M/s), E 25.2306 s (39,634.5/s), cleanup 1.77152 s;
RSS 850,920 KiB, CPU user/system 597.49 / 129.24 s. All 949,973 scans and
48,004,709 items completed with zero scan/database/decode errors. The comparable
27.5M-route fold's drain fell from 4.20 to 0.65 s; 164/234 tasks overlapped
producers and 922 inner tasks ran. The load remains slower than the checkpoint.

Version 5 removes cross-shard journal serialization. A fixed producer buffer is
partitioned in place, with 16-bit control tables within the existing 4 KiB
control allowance. Each hash shard owns a serialized appender; its consumer has
a separate read buffer and acquires the completed disk prefix through atomic
publication. Batch disk reads run on the admitted worker, outside the global
admission mutex. Appenders release shard ownership before admission; no reverse
lock ordering is introduced. Added checks exercise the in-place partition for
1/2/9-byte masks and 1/2/16/256 domains, plus four serialized writers concurrently
feeding one independent journal consumer.

Version 5 gate `/mnt/nvme1/axiom-streaming-v5-gate.20260909T192131Z.ZBHnH6`
exited 0 at 19:22:42 UTC. Binary
`/mnt/nvme1/axiom-streaming-v5-engine.Co8Q9zu1/ycsb`, SHA256
`167a89626b11009fbc25415127657614a5c597ba2d07e580a9fdd460f7ba72a5`.
Load 46.3806 s (2.15608M/s), E 23.129 s (43,235.7/s), cleanup 1.31217 s;
RSS 889,564 KiB, CPU user/system 551.90 / 126.78 s. All 949,822 scans and
48,025,329 returned items completed without errors. Source removal now dominates
routing CPU (27.91 cumulative seconds in the 54.9M-route fold); inspection
confirmed that this exact-retirement kernel still decoded and rewrote fields
with one iteration per bit.

Version 6 replaces those hot per-entry operations with bounded byte-wise access
and one packed-entry load/store for entries at most 64 bits wide. Wider entries
keep separate field access. No representation, allocation, matching, multiplicity,
or lock change. All offsets 0..23 and widths 0..64 pass randomized bit-for-bit
reference checks, including tight final-byte allocations, under ASan/UBSan.
The standalone streaming journal concurrency test also passed ThreadSanitizer.

Version 6 gate `/mnt/nvme1/axiom-streaming-v6-gate.20260909T192710Z.U3wLXV`
exited 0 at 19:28:21 UTC. Binary
`/mnt/nvme1/axiom-streaming-v6-engine.SnTPtFIt/ycsb`, SHA256
`c9ef51376c5fde273d6733f929743ef352a95f3e943a750b0b23151d9bee61e1`.
Load 44.5023 s (2.24707M/s), E 24.762 s (40,384.5/s), RSS 876,768 KiB;
CPU user/system 560.06 / 124.71 s. All 950,145 scans and 47,923,447 returned
items completed without errors. This is within 2.4% of the existing 43.4548 s
load gate, but is not a performance win. It is close enough to test the parent
2B large-fold hypothesis, whose unchanged population-based gate permits much
larger streaming batches than the 8 MiB floor at 100M.

The version 6 2B candidate launched at 19:29:36 UTC:
`/mnt/nvme1/axiom-streaming-v6-2b.20260909T192936Z.XvdtTf`;
unit `axiom-ycsb-range-e-streaming-v6-2b-20260909T192936Z.service`.
Same frozen binary, 16 clients, cache 0, 608 MiB pipeline, WAL enabled,
load-only. Full pre/post disk calibration is enabled. There is no pending stop
request. No new control is being run. Later source edits so far are formatting
and comments only; the frozen candidate contains every semantic version 6 fix.

At 330 load seconds, the 502,161,008-route stable-bottom fold completed with
2.41 s post-producer drain and 62,740,562 bytes peak against a 62,770,126-byte
gate. Its whole fold took 33.67 s versus 41.39 s for the checkpoint's comparable
508,881,792-route fold. CPU work still increased: 2,043,904 destination chunk
replacements and 4,087,808 source chunk visits, with 62.10 / 89.25 cumulative
seconds in fused destination / source removal. At 590 s, the overall candidate
was 0.79% behind at 1,071,483,594 keys; a large-fold win is not yet an overall win.

### Version 7 worktree changes (not in the running binary)

The source-removal kernel now walks requested slots and coalesces untouched
packed runs into one in-place bit shift per unchanged interval. Previously it
walked every slot and shifted each untouched run separately. Bitmap popcounts
and run-end bits locate interval boundaries, exactly as in the existing fused
destination fast path. Changed slots retain the same exact matching, survivor
encoding, bitmap and run-end repair. No additional packed array or item-scaled
memory is introduced. This reduces copy operations *within* a source chunk; it
does not reduce how often later batches revisit destination chunks.

A new sparse-frontier test removes one witness from selected multi-entry runs,
then empties those runs, then consumes all survivors, checking source/destination
multiplicity and untouched witnesses after each stage. This edit is staged only:
it will be built/tested after the frozen version 6 benchmark finishes, avoiding
compiler/test interference with its CPU and I/O measurements.

Version 6 2B completed with exit 0 at 19:51:35 UTC. Load: 1127.72 s /
1.77348M inserts/s, 1.84% lower throughput than the checkpoint. Cleanup:
8.35498 s (checkpoint 6.60892 s). CPU user/system 11331.95 / 2674.24 s
(checkpoint 9651.49 / 2411.30 s), peak RSS 3,784,920 KiB = 3.6096 GiB
(checkpoint 3.5715 GiB). Final routing: 2,559,039,648 bytes / 10.236158592
BPE without fences, 2,798,119,328 bytes / 11.192477312 BPE with fences;
exactly 2B physical routes, zero duplicates, no migration, valid accounting,
and zero live route reservations. FPR .064131, false candidates .066311.
This version is not an end-to-end improvement despite the faster ~500M fold.

The next run is explicitly a profiled candidate, per the user's request:
CPU stacks at 49 Hz using retained frame pointers, one-second cycles/instructions/
cache-miss counters, per-thread CPU/context-switch statistics and wait channels,
plus the tracked launcher's existing timestamped disk bandwidth/queue-depth and
memory samples. `AXIOM_PHASE_TRACE=1` also records producer and route-drain
boundaries. Profile artifacts go to `/home/ubuntu/axiom-profiles` on the separate
root device. Sampling is not claimed to be free: this is not an uninstrumented
throughput control. All helpers belong to the tracked service; none stops or
reconfigures the database. Enable with `AXIOM_STREAMING_PROFILE=1` and
`RANGE_E_PROFILE_ROOT=/home/ubuntu/axiom-profiles`.

All 17 rebuilt focused tests passed for version 7 in 8.77 s before adding the
cold phase markers. The recovery and scan tests also passed after those markers.
The completed version 6 database store was removed at 19:56 UTC after verifying
exit 0 and an inactive service with MainPID=0, recovering about 286 GiB to
fund the next 2B candidate; its logs and frozen binary are retained, as is the
checkpoint store. The user specifically requested automatic continuation to
the next candidate after this run, with CPU-expense and disk-dead-zone recording.

### Version 7 completion and the near-idle interval

Frozen binary `/mnt/nvme1/axiom-streaming-v7-engine.pOu2ThXC/ycsb`, SHA256
`195708b47f9dc15808e570ca6a7b55fbe71c39e0971f16366e6034fb4af7cd81`.
Gate `/mnt/nvme1/axiom-streaming-v7-gate.20260909T200157Z.NTqm3d` exited 0:
46.1898 s load, 19.0825 s E; 949,928 scans, zero errors. Its initial stack
attachment failed; counters and disk samples survived. A tracked-service smoke
test verified the corrected recorder before the next representative candidate.

2B run `/mnt/nvme1/axiom-streaming-v7-2b.20260909T200655Z.E3oixB` exited 0
at 20:32:15 UTC, including post calibration. Load 1219.64 s / 1.63983M/s,
cleanup 14.99 s, RSS 3,828,832 KiB (3.65146 GiB), CPU user/system
11278.65 / 5926.64 s. Final physical routes exactly 2B, routing bytes
2,549,168,240 / 10.19667296 BPE excluding fences, 2,788,424,096 /
11.153696384 including fences, zero live route reservations. The run was fully
profiled and is not an uninstrumented performance control. Sampling generated
800,356 stacks with zero reported lost samples, stored at
`/home/ubuntu/axiom-profiles/axiom-streaming-v7-2b.orxS5IpN`.

The worst low-I/O interval was load seconds 988..1013 (20:24:55..20:25:20 UTC).
Combined disk throughput averaged about 36 MiB/s and process CPU about 2.2
logical-CPU equivalents; 16 consecutive samples had about 4 MiB/s writes.
The exact cause is not guessed from a low-utilization label: the log records
successive governor width-only migrations of 933,934,304, 222,006,000 and
34,014,304 entries, taking 17.796, 6.329 and 1.188 seconds. The governor owns
the map-wide exclusive width freeze throughout each serial rewrite. Windowed
stacks (monotonic 1984421.630742..1984446.630742) show 56.49% self cycles in
`ReLaRepackChunk`; inline attribution places about 38.36% / 14.60% of window
cycles in the bit-at-a-time PackBits / UnpackBits helpers. The single governor
thread is near 100% CPU while compaction and admission stall behind its lock.

### Version 8: bounded parallel width conversion and shared byte-wise helpers

Width-only migrations retain their representation, parent/staging locks,
authority flip, RCU publication, and 16-segment progressive-reclamation window.
Whole independent segments are processed by at most 16 temporary workers,
bounded also by the configured route-worker count. They do not borrow the
routing executor: its workers can be waiting on the exclusive width freeze
held by this caller, which would create an executor/lock dependency cycle.
Replacement allocations share the existing one-bit/population, 8 MiB floor
allowance. A single oversized parent preserves the original serial one-parent
case and cannot overlap any other replacement. No item-scaled workspace or
representation field is added. Diagnostics record actual worker CPU/wall time,
admission wait/deferrals, and reclamation wall time to detect a moved bottleneck.

The width conversion uses packed-entry byte-wise reads/writes, with field-wise
handling above 64 bits. Per-value valid prefixes are unchanged on expansion;
shrink preserves the same high valid bits. At the user's request, the shared
PackBits/UnpackBits helpers now use the same bounded byte access, extending the
gain to splits, narrows, insertion, retirement and persistence. Whole-entry
copies wider than 64 bits use bit-block copies rather than a scalar temporary.

The initial 17 focused tests passed, including a new four-segment migration
with concurrent readers and every normal route lane occupied. Its transient
reservations returned to zero and peak was below 8 MiB. Packed width conversion
also passed ASan/UBSan against a bit-at-a-time reference across width increases,
decreases, drained prefixes, value-field growth and >64-bit entries. Broader
rebuild/testing follows the shared-helper expansion; no v8 performance win is
claimed yet. Next candidate uses light CPU/wait/disk sampling and explicit
phase/worker counters; continuous perf is reserved for diagnostic captures.

The expanded 28-test gate passed in 8.78 seconds after the shared-helper change,
including a real 71-bit entry insertion/retirement case retaining high value
bits. The frozen v8 engine is
`/mnt/nvme1/axiom-streaming-v8-engine.QRHrOJyc/ycsb`, SHA256
`b295148f771d528d7157eb9c1f194d932e455e428d4d16738fc775e834ff9604`.
The light-profiled 100M + 1M E gate started at 21:03:11 UTC in
`/mnt/nvme1/axiom-streaming-v8-gate.20260909T210311Z.a60a1x`.
The completed v7 database store was removed at 20:56--20:57 UTC after checking
exit 0 and inactive/MainPID=0; about 286 GiB was recovered. Logs, the full
profile and the frozen engine remain, as does the checkpoint's 2B store.

The v8 gate exited 0 at 21:04:22 UTC: load 44.9436 s / 2.22501M/s,
E 23.5272 s / 42,503.9 ops/s; 949,820 scans, 47,983,094 items, zero scan,
database or decode errors. Peak RSS 881,244 KiB, user/system CPU
539.08 / 136.35 seconds. This is not yet a load improvement over the existing
43.4548 s checkpoint gate. The 2B candidate started at 21:04:39 UTC in
`/mnt/nvme1/axiom-streaming-v8-2b.20260909T210439Z.yHx9eS`, unit
`axiom-ycsb-range-e-streaming-v8-2b-20260909T210439Z.service`, service PID
303582. This remains the authorized active run; no stop request is pending.

### Version 8 final result and subsecond follow-up tooling

The 2B run above completed at 21:25:20 UTC including post calibration, with
database exit 0, profiler exit 0, inactive service and MainPID=0. No benchmark
remains active and no replacement has been launched. Its database is retained.

| Metric | Existing 127447c checkpoint | v8 candidate |
| --- | ---: | ---: |
| Load seconds | 1107.01 | 1046.76 |
| Load M inserts/s | 1.80666 | 1.91066 |
| Cleanup seconds | 6.60892 | 10.5459 |
| Peak RSS KiB | 3,744,960 | 3,804,092 |
| User / system CPU seconds | 9651.49 / 2411.30 | 10579.56 / 2806.42 |
| Routing bytes, excluding fences | 2,538,317,952 | 2,561,972,336 |
| Routing bits/entry, excluding fences | 10.153271808 | 10.247889344 |
| Routing bytes, including fences | 2,777,413,936 | 2,801,188,992 |
| Routing bits/entry, including fences | 11.109655744 | 11.204755968 |
| Measured negative-query FPR | 0.064417 | 0.064363 |
| Mean false candidates | 0.066623 | 0.066564 |

Exactly 2B physical routes, no remaining migration allocations or live routing
reservations, stable route accounting. Load throughput improved 5.7559%; including
cleanup the throughput improvement is 5.3261%, saving 56.313 seconds. This is
not a total-CPU reduction: CPU seconds increased 10.9692%, while RSS increased
1.5790%. The combined candidate includes the previously developed streaming
changes, byte-wise helpers, and parallel width migration; this run does not
isolate a separate end-to-end percentage for each component.

The closely matched 927.3M-entry width-only rewrite took 1.357 seconds versus
15.942 seconds for 927.7M in the checkpoint. Total logged governor width-only
action time was 3.613 seconds across 29 actions versus 41.925 seconds across
26 actions; counts and populations differ slightly. The 508.2M stable fold
took 31.93 seconds versus 41.39 seconds for the checkpoint's 508.9M fold.

Light sampling found zero near-idle samples in 1046 load seconds. Near idle is
R+W below 64 MiB/s, average queue below 1 and reported utilization below 20%.
There were 41 low-I/O seconds (3.9%; R+W below 512 MiB/s, queue below 4, util
below 80%), longest seven seconds at load 1001..1008, averaging R/W 315/21
MiB/s and process CPU 9.5 logical-core equivalents, overlapping bucket-32
producer/drain work. This is residual underutilization, not proof of continuous
device saturation, and the one-second samples cannot exclude subsecond stalls.
Joined data is `io-cpu-phases.csv` in the result directory. Pre/post calibration:
Rmax 310.6/329.2 MiB/s, Wmax 3332.8/3358.3 MiB/s, mixed R 123.2/133.7 and W
3258.8/3258.4 MiB/s. The checkpoint had no continuous stack capture; v8 used
light CPU/wait sampling and phase markers, not perf mmap/stack recording.

At the user's suggestion, optional subsecond counters are now available for a
future candidate. Set `RANGE_E_PROFILE_INTERVAL_MS=250` (or 100), alongside
`RANGE_E_PROFILE_ROOT=/home/ubuntu/axiom-profiles`,
`RANGE_E_PROFILE_MODE=light`, and `AXIOM_STREAMING_PROFILE=1`. Device selection
defaults to `RANGE_E_PROFILE_DEVICE=nvme1n1`. Analyze with
`python3 bench/analyze_axiom_profile.py RUN --subsecond --csv OUTPUT.csv`.
The default interval is 0/disabled; this option was NOT attached to the v8 run.
It reads only disk statistics and process CPU counters, with exact process
start-time binding, real monotonic intervals, capture duration, sampler CPU
cost, and microsecond phase overlap. No stacks, smaps or per-thread walks in
the high-frequency loop. Invalid/reset intervals are excluded, gaps are not
joined into continuous windows, and one-second IPC is not misrepresented as
subsecond IPC. Device counters cover all device users, not just the process.
Counter semantics: https://docs.kernel.org/admin-guide/iostats.html and
https://docs.kernel.org/block/stat.html .

`python3 tests/test_sample_axiom_io.py` passes five counter/join tests. Both
250 ms and 100 ms integrated lifetime smoke tests passed, with mean intervals
249.997 ms / 100.000 ms and about 2.1 / 4.4 ms sampler CPU over 2.5 seconds.
These short smoke results are not a benchmark overhead guarantee. Artifacts:
`/home/ubuntu/axiom-profiles/subsecond-smoke.lX2vLmTF`.

### Completed 250 ms diagnostic and verified source checkpoint

The authorized subsecond diagnostic used the SAME frozen v8 engine, not a new
implementation or a replacement control. Run:
`/mnt/nvme1/axiom-streaming-v8-io250-2b.20260909T213745Z.qaG0FC`, profile:
`/home/ubuntu/axiom-profiles/axiom-streaming-v8-io250-2b.kzkEoacM`.
Its service finished at 21:58:30 UTC with engine/profiler exit 0; subsequently
verified inactive/MainPID=0. No benchmark remains active.

- Exactly 2B inserts, 1055.88 seconds, 1.89416M/s; cleanup 6.82554 seconds.
- Peak RSS 3,810,908 KiB (3.634365 GiB), user/system CPU 10349.93/2859.29 s.
- Maximum insert latency 28.8400343 s; p99 227.97 us.
- Routing 2,566,977,664 bytes / 10.267910656 bits per entry excluding fences;
  2,806,150,304 bytes / 11.224601216 bits per entry including fences.
- Negative-query FPR 0.063973; mean false candidates 0.066148 (1M probes).
- Exactly 2B physical routes, zero duplicates and live migration/reservations;
  settled accounting valid. This was LOAD ONLY, not a 2B scan workload result.
- Pre/post read calibration 332.6/355.6 MiB/s, write 3376.5/3364.7 MiB/s;
  mixed write 3258.8/3258.6 MiB/s. Random-read calibration is not a sequential
  compaction-read ceiling.

The 4217 valid 250 ms intervals cover 1054.25 load seconds: near-idle screening
selected 2.750 s (0.3%); low-I/O screening selected 82.751 s (7.8%). The same
run at one-second resolution selected zero near-idle and 38 low-I/O seconds:
threshold classification is resolution-dependent, not evidence of a doubled
stall regression. Average process CPU was 12.51 logical-core equivalents.
The late bucket-32 merge spent 28.900166 s in producers, then 6.750860 s
draining routes, with 2,260,569,618 journal bytes pending at producer completion.
Its total merge time was 38.20 s. Low I/O does not imply that all selected time
can be removed from the load critical path.

The prior v8 DB store was deleted at 21:36--21:37 UTC after exit/inactive checks,
releasing about 286 GiB. Its logs, profile and frozen binary are retained. The
diagnostic DB store and historical checkpoint DB were retained at this writing.

At the user's request, the verified source is checkpointed before subsequent
radical implementation work. The staged `src/trl_map.cpp` and
`include/packed_route_bits.h` match the frozen v8 source byte-for-byte. A later,
untested encoded-prefix-sort draft in those two working files is deliberately
excluded from the checkpoint, as are any unimplemented adjacent-tier pipeline
ideas. The 28 focused tests are rerun against the existing verified v8 test
binaries, with five subsecond counter/join tests and shell syntax checks. The
production binary SHA256 remains the v8 hash above. No new control run is needed.

The parent objective remains a larger representative end-to-end load gain,
without changing TRLMap representation, resident memory quality, transient
allowance, FPR, durability or scan correctness. The 4.2M/s arithmetic estimate
divides solo write bandwidth by measured writes/insert; it omits reads, CPU and
dependencies and is NOT an established achievable mixed-workload ceiling.

### Version 9: remove work and false producer dependencies

Verified v8 was committed as `862ef70549510b43aab1c353b65b68ba6fc3c612`.
Subsequent uncommitted v9 changes (no packed representation, value-width policy,
transient-cap or persistence-policy changes):

1. Widening sorts cache promoted prefixes in the existing uint32 ordering
   workspace, with the original comparator fallback when prefix+index cannot
   fit. For <=10-bit quotient jumps, whole old-slot runs go to one child, so
   sizing reads continuation bits without decoding every LA/value. Initialize
   only actual fanout counters, not all4096 possible children. A1M-parent
   one-bit widen previously zeroed/fill-stored almost24GiB of metadata solely
   for these arrays; fixed stack capacity and exact child allocation are unchanged.
2. A journal block records its maximum required output page PER contributing
   producer inside its existing64KiB block, adding8 bytes/producer to the header
   but no per-record tag or new buffer. Each producer releases its frontier
   after readable union metadata publication; consumers acquire independent
   monotonically increasing frontiers. Unrelated slow producers cannot block
   already-published output. Existing per-hash-domain ownership and exact
   source provenance remain. Atomic frontier words have the same8-byte size,
   fixed128KiB journal residency and aggregate gate remain unchanged.
3. MergePartition selects the minimum key and collects equal-key contributors
   in one cursor pass instead of two. Sequence/rank recency, provenance and
   advancement are unchanged, with no new allocation. An exhaustive independent
   model checked2,015,539 small cursor states against the old algorithm.

Validation:28 focused tests passed in8.97s, including streaming crash recovery,
scans and a real Journal-to-TRL alias regression with independently published
producers and nine-byte provenance. CPU helpers and instrumented trl_map.cpp
passed ASan/UBSan, including sparse1/2/10/11/12-bit widening. Frozen engine:
`/mnt/nvme1/axiom-streaming-v9-engine.wh40aTbe/ycsb`, SHA256
`0c32ab320f9fbe8158652151bcd8e148050decbe7d27caa8c6ce0d5a0b14b14f`.
The directory contains the exact patch against862ef70 and focused test log.
No later worktree edits affect this frozen binary.

Gate `/mnt/nvme1/axiom-streaming-v9-gate.20260909T234246Z.CgLfaK` finished
23:43:52UTC, exit0:100M load42.1297s/2.37362M/s;1M workloadE22.0277s/
45,397.5ops/s;949,996 scans/47,980,904 items, zero scan/DB/decode errors.
This is a6.68% load gain over the previous v8 gate, not yet a2B result.

The candidate-only2B run started23:44:12UTC:
`/mnt/nvme1/axiom-streaming-v9-2b.20260909T234411Z.kHkQXc`, unit
`axiom-ycsb-range-e-streaming-v9-2b-20260909T234411Z.service`, servicePID375291,
ycsbPID375634, light250ms profile
`/home/ubuntu/axiom-profiles/axiom-streaming-v9-2b.EemjI2So`.
Load started23:45:43UTC. This is the active authorized run; no stop request
exists. Same16 clients, zero cache,608MiB memtable pipeline and WAL policy.
Precalibration R340.8/W3331.1MiB/s, mixedR128.7/W3259.2MiB/s.
The historical checkpoint's DB files alone were removed after exit0/inactive
verification at23:40UTC, freeing about286GiB. Its logs and binary remain.

The parent objective is still a larger representative end-to-end improvement.
After freezing v9, separate agents began uncommitted follow-on work in this
same tree: opt-in upper-tier full-cohort fusion (database/compaction code), and
an UNUSED borrowed-record API in sorted_run_reader plus lifetime tests. These
are NOT included in the v9 engine or its performance claim. They must be
reviewed and built/tested after v9 finishes; no builds or heavy profiling may
run concurrently with the representative benchmark. Fusion must not trade
away ID caps, routing memory, FPR, persistence, scans, or simply replace the
removed file pass with a reduced-parallelism bottleneck. NaiveK-1 carry fusion
is not schedule-equivalent because existing compaction is demand-driven.

Physical-I/O accounting correction: the nominal8+120B YCSB record is serialized
by all three bindings into an8-byte key and134-byte framed field value,142B
actual DB payload. Approximate145B SST encoding yields28 records per4KiB page,
146.286 physical SST bytes/record; WAL encoding is153B. The diagnostic moved
506.505 read and828.021 write bytes/insert. SST/WAL/witness/journal accounting
explains nearly all writes; no large hidden prewrite was found. Eliminating
only journal bytes would remove roughly4.3% of combined traffic. The stronger
I/O opportunity is reducing intermediate SST and route materializations.

### V9 completed; next candidate removes repeated work

The frozen v9 2B load exited 0: 1049.94 s, 1.90487M inserts/s, cleanup
8.46142 s. This is 0.30% slower than v8 (0.10% including cleanup), not a
throughput win. CPU was 9964.54 user + 2868.53 system seconds, 4.13% below
v8. Peak RSS 3793540 KiB = 3.61780 GiB. Settled routing was 2572392608 B,
10.289570432 bits/entry; with fences 2811480016 B, 11.245920064 bits/entry.
Exactly 2B routes, no duplicate/staging/retiring entries, no migration or live
route reservations. Negative-probe FPR 0.064003, false candidates 0.066174.
Longest insert 31.843156 s. The 250 ms profile found 2.25 s near idle (0.2%)
and 78.498 s low I/O (7.5%) in 1048.5 sampled load seconds. The late large
merge produced 438.172M records in 29.112 s and drained routes in 6.67 s,
essentially unchanged from v8. Post-run calibration was still active when
these engine results were recorded; no follow-on build had started.

Per-producer readiness exposed another cost in smaller merges: comparable
27M-output merges rose from about 226--254 route tasks to 326--420, with
corresponding repeated packed-chunk rebuilds. Sealed-record admission checked
only the first block's frontier; later blocked blocks shortened an admitted
batch. The next candidate fixes this rather than abandoning producer-local
readiness or increasing routing memory:

- Journal headers carry cumulative per-producer requirements in the same
  existing buffer. A cached aligned probe of the last target block proves the
  whole batch published before dispatch. Full-batch consumption is asserted;
  the following block is no longer read speculatively at a full buffer.
- Borrowed contiguous records avoid input-vector and serialization-buffer
  payload copies. Cross-refill, memory and noncanonical records retain the
  original fallback. Prefix reclamation is deferred until the borrow ends.
- Refill requests match an already-prefetched physical SST tail, avoiding
  a discarded tail read followed by a synchronous duplicate read.
- Opt-in upper-cohort fusion consumes an already-complete, unclaimed adjacent
  upstream cohort directly into the ordinary lower merge's destination. It
  never waits to manufacture eligibility. Strict physical bytes U <= M/K,
  chronological source/destination guards, unchanged ID geometry, exact source
  provenance, both-level transition ownership and retained durable sources
  bound its effects. Lower-plus-destination routing credit is unchanged.
  Extra readers share the existing aggregate page-aligned buffer allowance;
  eight range workers remain available. A bounded tournament avoids replacing
  the skipped file pass with linear high-fan-in selection work. One page per
  range is withheld from reader payload to cover its <=2 KiB numeric nodes.
  Extra bounded input metadata exists; identical total RSS is not assumed.

These next-candidate edits remain uncommitted and unvalidated at this writing.
They are NOT in the v9 frozen binary or its measurements. Tests include exact
whole-batch readiness/provenance, borrowed-view lifetime across reclamation,
physical-page/refill/seek/rollover cases, exact tail-read byte counts, and a
tournament checked against exhaustive small states and changing 64-way ties.
Fusion additionally requires deterministic overwrite/scan/reopen/crash tests
before the benchmark gate. No new control run is needed or authorized.

V9 tracked service completed exit 0/inactive at 00:04:53 UTC on September 10.
Postcalibration R324.5/W3363.6 MiB/s, mixed R132.2/W3258.6. Its DB is retained.
The older v8 250ms diagnostic DB alone was deleted after exact exit/inactive/
PID/path checks at 00:06 UTC, releasing about 286 GiB; logs/profile/binary remain.

V10 validation: production engine and all selected targets built. Thirty-one
of 32 initial tests passed; streaming crash recovery did not reach its hook
because its <=926K-record source merges could not fill an early per-shard
batch (aggregate requirement about 2.2--2.45M records). Increasing ONLY the
streaming fixture's crash-load maximum from 3M to 12M produced a real
mid-producer route-batch crash at the original code-87 guard, then successful
recovery, scratch reclamation, continuation and reopen, in 17.36 s. Production
guard and 180 s timeout are unchanged. Log:
`/tmp/axiom-v10-streaming-crash-fixture.log`. Other gate results:
`/tmp/axiom-v10-ctest.log` (includes the explained first failure).

The actual 4+8 fusion fixture passed in 0.764 s: four ranges, 348160-byte
reader chunks, original 8 MiB route cap, exact source/output counts, concurrent
point reads/scans, newest values, unchanged value-bit classes, source artifact
retirement and reopening. The durable-seal crash at code 88 retained all 12
source generations and recovered correctly. Log:
`/tmp/axiom-upper-fusion-test.log`. Reader lifetime/format/seek tests and isolated
ASan+UBSan with leak detection passed; sanitized binary:
`/tmp/axiom-reader-sanitize.ena0VB3j/test_sorted_run_reader_view`.
Five journal/alias/packed/tournament/widen tests also passed both normally and
with `AXIOM_TRLMAP_VALIDATE=1`. No V10 throughput claim precedes its benchmark.

V10 frozen engine: `/mnt/nvme1/axiom-streaming-v10-engine.WxbKcZsH/ycsb`,
SHA256 `0623b7913593e327233c970ae22d6346ece25225a1e210ce0012743ed2ce16be`.
The artifact directory has the binary, base commit, tracked diff plus explicit
new-file patches, initial test log, successful streaming recovery log, and
fusion log. The gate was launched with `AXIOM_STREAMING_FUSE_UPPER_COHORTS=1`,
100M load + 1M workload E, 16 clients, no cache, unchanged pipeline/WAL:
`/mnt/nvme1/axiom-streaming-v10-gate.20260910T001144Z.eYxRD5`, unit
`axiom-ycsb-range-e-streaming-v10-gate-20260910T001144Z.service`, started
00:11:44 UTC; service PID 417190, YCSB PID 417196. No stop request exists.

V10 gate finished exit 0/inactive at 00:12:53 UTC: 100M load 43.1431 s,
2.31787M/s; 1M workload E 24.0676 s, 41549.6 ops/s; 949909 scans,
47965444 items, zero scan/DB/decode errors. Peak RSS 846628 KiB. No fusion
claim occurred at this small scale. Scan rate is 2.2% below the v8 gate;
neither the gate nor the deterministic fusion test proves a performance win.

Active representative candidate: `/mnt/nvme1/axiom-streaming-v10-2b.20260910T001327Z.XVlGyi`,
unit `axiom-ycsb-range-e-streaming-v10-2b-20260910T001327Z.service`, started
00:13:27 UTC, service PID 418509. Frozen V10 binary above, upper fusion enabled,
2B LOAD ONLY, 16 clients, cache zero, 608 MiB pipeline, same WAL/workers,
light 250 ms profile. No stop request exists. Agents are restricted to
read-only existing-log/code analysis; no builds/tests/perf recording alongside
this representative run. Parent objective remains representative throughput
improvement without trading away routing structure, memory class/bounds,
quality, scans or durability; completing V9 or a small gate did not finish it.

V10 engine finished exit 0: 2B load 1021.74 s / 1.95744M inserts/s; cleanup
6.44624 s. Relative to v8: +2.4488% load throughput, +2.8321% including
cleanup, -8.5802% CPU (9523.75 user + 2713.68 system seconds). Peak RSS
3794272 KiB = 3.61850 GiB. Settled routing 2570901664 B / 10.283606656
bits/entry; with fences 2810012832 B / 11.240051328. Exactly 2B physical
routes, no live routing reservations/migrations; FPR 0.064033, false candidates
0.066209. Longest insert 27.279753 s. The 250ms profile found 3.5 s near idle
(0.3%) and 81.747 s low I/O (8.0%), mean 11.98 CPU cores. The gain did not
come from eliminating all low-I/O windows. Final large merge: 434.055M output,
route drain 7.53 s, total merge 36.23 s. Fusion activation count was ZERO.
Post-calibration was still active at 00:33:03 UTC when these engine results
were recorded. These are user-manager units: use `systemctl --user`, and never
interpret a system-manager `LoadState=not-found` as successful run completion.

The upper fusion recency guard was too restrictive: it required disjoint
operation-sequence envelopes, while concurrent flushes overlap by small
amounts. One observed boundary overlaps by 51 operations despite strictly
ordered min-sequence and max-sequence run ranks. Next-candidate guard uses
both rank extrema (rejecting ties/interleaving) without changing the engine's
rank/tie semantics. Tests intentionally include overlapping envelopes.
The next candidate also extends disk-only fusion to tier1 plus the oldest
fully completed L0 generation. All K distinct completed IDs must cover that
generation's entire TRL value interval, preventing another generation from
sharing its reset level. Other L0 generations and active memtables stay live;
no memtable is retained to manufacture eligibility. Historical fixed-run
opportunity bounds are not throughput predictions.

Additional V11 drafts, NOT built or present in the V10 measurements:
skip only proven complete high-prefix radix bytes after actual domain/child
partitioning; combine one-bit lazy-parent splitting and published insertion
when exact final allocations fit the existing overlap plus newcomer-debt
allowance. The latter targets temporary children immediately rebuilt in the
same batch, not a representation change. Unsupported cases fall back. Same-
class in-place insertion was rejected analytically for this uniform load:
15--28% batch growth greatly exceeds ~1.6--3.1% allocator class spacing.
Agents remain barred from builds/tests until the active post-calibration ends.

V10 whole tracked service subsequently completed at 00:33:39 UTC, EXITED/exit=0;
runner and benchmark PIDs are gone. Post-calibration: random read 319.5 MiB/s,
write 3320.8 MiB/s; mixed read 131.5 + write 3258.4 MiB/s. Its mixed write
rate matches the pre-calibration. V11 focused validation is now authorized to
use the otherwise idle host; one shared build will follow the source freeze.
The completed V9 database alone is being removed for capacity, after verifying
its exact tracked EXITED/exit=0 identity and absent runner/benchmark PIDs.
Its logs, profiles and frozen binary remain available; V10 data remains intact.

V11 validation in progress at 00:42 UTC. The one-bit split-and-insert path is
source-frozen, with a fused/unfused byte oracle, heterogeneous-width prepend
and append epochs, sparse/selected/high-fanout fallbacks, concurrent successor
lanes sharing a parent, and nine-byte source alias provenance. Independent
review found no authority/count/ordering blocker. Exact new live bytes are
24 KiB fixed counters + two 32-byte descriptors + 4*max_run ordering bytes +
allocator-rounded final children and handles. Allocation is refused unless
this fits the existing lazy-parent overlap plus floor(newcomers*bpe/8), a
subset of the already-admitted destination debt. Parents are processed
sequentially per task; no extra route-scaled workspace or reservation exists.
Telemetry records fused parent/newcomer/resident counts and checked byte bounds.

Prefix-sort ASan+UBSan/leak check passed: 1,050 original, 36,400 prefix, and
672 actual-partition integration cases. Artifact directory:
`/tmp/axiom-prefix-sort-sanitize.9K4jZ0fS`. All-prefix-width cases preserve the
exact prior coupled hash/provenance ordering. Shared production/test build:
`/tmp/axiom-v11-build.log`; end-to-end validation still pending.

V11 final build and validation succeeded: 32 focused CTests (including actual
streaming crash recovery) passed in 21.03 s, plus the upper-cohort integration
test in 2.19 s and 21 internally validated lazy-split test runs. Frozen binary:
`/mnt/nvme1/axiom-streaming-v11-engine.8U08Rdyl/ycsb`, SHA256
`c0e62bbd9390064fbaa500ad268fade5eb33656dda35a4cf7f94e74fd1d21eab`.
The artifact directory includes the exact base, full tracked/untracked source
patch and validation logs. No additional commit has been requested.

V11 gate: `/mnt/nvme1/axiom-streaming-v11-gate.20260910T004449Z.CaqgZD`,
unit `axiom-ycsb-range-e-streaming-v11-gate-20260910T004449Z.service`.
Finished 00:45:58 UTC, EXITED/exit=0, runner471076 and benchmark471082 gone.
100M load 42.6577 s / 2.34424M/s; 1M workload E 23.8818 s / 41,872.9/s.
949,921 scans, 47,959,725 items, zero scan/DB/decode errors; peak RSS847,968 KiB.
Two real L0 cohort fusions (generations4 and9), both8ranges,348,160-byte reader
chunks and8MiB route limit. Physical U*K/M ratios0.97765 and0.95433.
Fused split counters also fired, e.g.16,384 parents/13.681M residents in one
merge; exact peak26,072B below its29,909B allowed bound. The gate is not a
representative throughput win claim.

V11 representative candidate launched00:46:14 UTC:
`/mnt/nvme1/axiom-streaming-v11-2b.20260910T004614Z.pwSaV8`, user unit
`axiom-ycsb-range-e-streaming-v11-2b-20260910T004614Z.service`.
Same2B load-only parameters,16clients,cache0,608MiB memtable pipeline,
fusion enabled,250ms light profiling. No controls were launched. No tests,
builds or heavy diagnostics are to overlap this tracked run or calibration.

V11 engine completed:2B load1014.05s /1.97230M/s; cleanup8.50039s, YCSBexit0.
Only+0.76%load and+0.55%includingcleanup againstV10. CPU9624.19user+2629.09sys
=12253.28s,0.13%MORE thanV10 despite fewer merged records. RSSpeak3574284KiB
(3.409GiB). Final2B exactroutes,0duplicates/staging/retiring/reservations;
routebytes2494758464 (9.979033856bits/entry), withfences2723946757B
(10.895787028bits/entry). FPR0.068115, falsecandidates0.070581 versusV10
0.064033/0.066209. This is NOT an unconditional performance/quality win.

26 cohort fusions (25L0,1upper) bypassed216,511,272 intermediate keys and
31,672,995,840 physical SSTbytes. Whole-run completed mergeoutputs5.948352B
versusV10 6.322928B (-5.92%);307 versus338 merges. Final geometry occupancy
also differs:logicaltier3/physicalL4 has~1.073B routes versusV10~1.365B,
andlogicaltier2/physicalL7 has~365M versus109M. Those are NOT the bottom.
The stablebottom isphysicalL6:551,883,056 V11 outputrecords versus499,015,712
V10. Part of the lower work is shifted compaction cadence above the bottom,
not permanently eliminated passes. This also changes the observed routing
memory/FPR trade. The next scheduling candidate will keep cross-level cohort
fusion DISABLED (its existing default), retaining that feature for review but
not treating this experiment as an accepted quality trade.

Concrete next bottleneck:V11bucket50 submitted8long ranges at00:52:32.537;
bucket65 submitted8small ranges0.325s later. No longrange worker returned for
30.58s. Small65's eight bodies each ran~0.41--0.49s but the aggregateproducer
phase took31.388s: nonpreemptive shared-worker starvation, not31s ofsmalljob
work or coordinator cross-job helping. Existing least-active batch fairness
only runs when a worker returns. Recursive helping was rejected because live
read/write buffers and AsyncPageWriterthreads would increase while paused
bodies retained ownership. V12 source implementation is bounded queued-range
overdecomposition using physicalinputpage work; still<=8live bodies, all-P
frontier/control memory charged inside the unchanged cap. No production/test
build duringV11postcal, which was still active at01:05:48UTC.

V11 fulltrackedservice finished01:06:19UTC,EXITED/exit=0,runnergone,userunit
collected. PostcalR328.0/W3320.4MiB/s; mixedR87.3+W3231.7=3319.0MiB/s.
Comparedwithprecalmixed3390.7MiB/s, the mixedresult is~2.1%lower, further
reason not to overinterpret the0.55% inclusivegain. Postcal is now finished;
V12validation can run once source and tests are frozen.

V12 implementation and validation (01:15 UTC)
-------------------------------------------

The streaming planner now targets256MiB of physical input page work per
queued lexicographic range, capped128 ordinals. The executor's active-body
bound is unchanged (8 in the representative benchmark). Source views and
their path copies are constructed lazily inside the executing worker;
non-streaming/progressive retirement keeps the old conservative planning.
Every queued ordinal's output/frontier/progress controls and actual splitter
capacities are explicitly charged inside the original route cap. Producer
payload and reader/writer reservations count only the maximum active bodies.
Memory pressure reduces the range count, never enlarges the gate. All-P
producer identities retain independent monotonic publication requirements;
P128 uses a1056B header with the same4KiB readiness probe/64KiB journal block.
First/last task-start delay is logged per merge as `range-queue`.

32 focused CTests passed in8.56s, including actual64-range ordered merging
on8workers, deterministic short-batch fairness, and exception-lifetime tests.
Two recovery tests passed in5.62s: the streaming crash child explicitly uses
64 producer ordinals under the benchmark's uncapped resident-workspace mode
(16 actual executorworkers in that fixture), crashes at the existing hook,
and recovers correctly. The journal's new128-producer test passed both CTest
and isolated ASan+UBSan/leak detection. Sanitizer artifacts:
`/tmp/axiom-journal128-sanitize.OiZ8cvMx`; no production header change for it.

Frozen V12 engine:`/mnt/nvme1/axiom-streaming-v12-engine.IQz003Qj/ycsb`, SHA256
`9c3a5fca02d3f9cac2648dc515d816ec3b6a4387ed50ee66f79c85ef98336277`.
Exact base/fulltracked+untracked patch/testlogs are beside the binary.
Gate:`/mnt/nvme1/axiom-streaming-v12-gate.20260910T011403Z.H1DB4X`, finished
01:15:11UTC EXITED/exit0; runner516595/benchmark516601 gone.100M load42.3556s
/2.36096M/s;1M workloadE23.7386s/42,125.5/s;cleanup1.75785s.950,079 scans,
47,989,651 items,0scan/DB/decodeerrors. Actual15-range jobs retained8active
workers/producers, first-start16us and last-start~0.74--0.77s. No full-scale
performance conclusion follows from this correctness gate.

V12 representative candidate launched01:15:47UTC:
`/mnt/nvme1/axiom-streaming-v12-2b.20260910T011547Z.2bvQiG`; userunit
`axiom-ycsb-range-e-streaming-v12-2b-20260910T011547Z.service`, runner518187.
Same2B load-only settings,16clients/cache0/608MiB pipeline/250ms lightprofile.
Cross-level cohortfusion is OFF; byte-preserving fusedsplit/prefix skip and
smaller queued ranges are active. No new control. No builds/tests/heavyI/O
while this run or its calibration is active. V11's completed DB alone was
deleted after exact trackedexit/PID verification; all evidence and V10 DB
remain preserved.

V12 load/cleanup result (postcal still active01:36:03UTC):1050.67s/1.90354M
inserts/s,cleanup8.41762s,process/profileexit0. CPU9643.03user+2783.26system
=12426.29s; peakRSS3792060KiB (~3.62GiB). FPR0.064209,meanfalsecandidates
0.066396, consistent withV10quality. This candidate is~2.75%slower onload
and~3%slower includingcleanup; it does NOT replaceV10 as the verified best.

The scheduling mechanism did work at representative scale: small jobs
arriving during P128 bigmerges started within~462ms, versus the former~30s
whole-fold wait. E.g.V12bucket50 P128 producers28.814s; overlapping small
jobs64/63/62 started after461.8ms/7.0ms/18.1ms and completed before it.
Large insert-admission pauses (~24.65s max seen) remained, so worker-queue
starvation was only one dependency, not the complete throughput bottleneck.

The new all-ordinal controls exposed an existing planning cliff: fixedstorage
above1/3 of the routebudget reduced hashdomains16→8. In a~56M-key merge,
V12 visited3,145,728 insert AND remove chunks versusV10 1,900,544 each;
drain2.73s versus1.45s. Fewer batches did~66%MORE chunk visits. Planning
prep was not the cause (matched~170Mmergeprep0.32s versus0.30s).
V13 is a bounded planner-only correction under the same exact byte gate:
enumerate legalpower-of-two hashdomains and block-aligned capacities, retain
at least reference projected buffer/inner-lane width AND reference map-overlap
headroom measured at the SAME referencewidth, then prefer greater prefix
coverage(D*capacity). Exact runtime map-bound scan/admission is unchanged;
projected concurrency is explicitly not an actual-concurrency guarantee.

Arithmetic caught an important24B-handle detail before validation. ForP31,
8MiB,bpe11,65536chunks: D8fixed1,991,524,knownbatch2,139,420,residualafter2
=2,118,244B; D16fixed3,072,868,knownbatch1,645,213,residualafter2=2,025,314B.
Do NOT weaken the common-width headroom guard simply becauseD16projects3
buffers vsD8's2. Instead trimD16 by one7250-record block to108750capacity;
this preservesreferenceheadroom with~50%more nominalprefixcoverage. CPUagent
is implementing/testing that strict block-trimming variant; no builds/tests
whileV12postcal remainsactive. All newer source work remainsuncommitted;
checkpoint862ef70 and frozenV10winner remainavailable.

V12 whole tracked run finished01:36:29UTC, EXITED/exit0. Postcal mixed
3392.9MiB/s (R134.4/W3258.5), versus3386.1pre; no device-write slowdown
explains the regression. Settled routing entries=2,000,000,000 exactly;
zero duplicates/staging/retiring, zero remaining route or compaction workspace
reservations. Raw routing2,389,542,752B=9.558171008BPE, withfences
2,623,395,488B=10.493581952BPE. Final occupancy/cadence differs fromV10;
FPR stays comparable, but lower final bytes are not a throughput victory.
The completed V12 database alone was removed01:42UTC after fresh exact
tracked exit, vanished runner518187/YCSB518809, finishedtime.log and userunit
checks. Logs, profiles, frozen engines and the V10 database are retained.

V13 source frozen01:42UTC. Final peer review strengthened projected inner
lanes to EXACT reference equality, so common-buffer-width headroom preserves
the same map-overlap multiplicity, not merely the same residual bytes with
potentially more simultaneous children. P31D16 capacity108750 has known
mutation1,569,086B and residual at2buffers2,177,568B >=old2,118,244B;
projection3buffers/4lanes versus2/4. Actual map-bound admission is unchanged.
One coordinated build completed successfully; focused tests now running.

V13 validation:34 focused CTests passed9.17s; separate streaming crash recovery
passed6.46s (35 total). Frozenbinary
`/mnt/nvme1/axiom-streaming-v13-engine.jdXx9Kyb/ycsb`, SHA256
`c6fd11c978d6abd5b643cba32f7fb79e91782b0aee9c6fef35e93d8b83fd9347`;
base/fulltracked+untracked patch and all test/build logs alongside.
Gate`/mnt/nvme1/axiom-streaming-v13-gate.20260910T014455Z.Pf2Uby` finished
01:46:03UTC EXITED/exit0, PIDs561766/561772gone.100Mload40.6474s/2.46018M/s;
1MworkloadE25.2302s/39,635ops/s;cleanup1.59573s.949,931scans/47,936,785items,
zero scan/DB/decodeerrors. Scanrate is belowV12gate; different completed
geometry/cadence and gate-scale variance mean this is a correctness result,
not evidence of representative read or load improvement. Actual queuedP29
selectedD16 under unchanged8MiB gate, confirming runtime planner activation.

V13 representative2B candidate launched01:46:21UTC, runner563479:
`/mnt/nvme1/axiom-streaming-v13-2b.20260910T014621Z.CUyjDp`, userunit
`axiom-ycsb-range-e-streaming-v13-2b-20260910T014621Z.service`.
Same16clients/cache0/608MiBpipeline/250mslightprofile/fusionOFF. Pre/postcal
remain enabled; no builds/tests/heavyI/O during any phase. ExistingV10/V8
controls reused, no new control. Parent throughput objective remains open.

V13 live mechanism check (~56Moutput): P31/D32/cap65,250 produced56.201M,
864route tasks/859innerbatches,1,769,472insert and same remove locks,
producer3.168s/drain1.231s/total4.63s. V12P31/D8/cap145,000 produced55.602M,
384tasks/383innerbatches,3,145,728locks each,producer3.379s/drain2.731s.
V10P8/D16/cap123,607 produced56.082M,464tasks/464innerbatches,
1,900,544locks each,producer3.375s/drain1.446s. Corrected grouping reduced
chunk visits43.75% vsV12 despite morebatches (~7.3%fewer visits/key vsV10).
Summed insert+remove workerwall26.27s vs41.94s/V12 and30.95s/V10, NOTCPU.

Next source-only candidate drafted during frozenV13 run: single-pass packed
untouched-run copying. Three published insertion/fused-stable/source-retire
paths previously scanned continuation bits for every residententry then read
the same interval again to copy/shift it. A reused16-byte geometry descriptor
and fixed scalars now select runends and copy the already-loaded word, using
bounded4/8-byte memcpy accesses and maskededges. No item-sized storage, map
representation, allocator, lock, ownership or gate changes. In-place-left
retirement loads each source word before overwriting it; identical spans
perform no writes. Entries wider than64bits retain the previous caller path.
New tests cover all1--64BPE/all bitoffsets, separate/overlapping buffers,
multirunend/underrun/tail/sentinels, protected end pages and read-only identity.
Root and independent peer reviewed; no blocker; diff check clean. Source is
frozen but NOT BUILT/TESTED whileV13/calibration is active. No performance
claim for this candidate yet.

V13 load finished1013.59s/1.97319M/s;cleanup7.80953s,combined1021.39953s.
VersusV10: +0.80%loadthroughput,+0.66445%inclusive; a small gain, not a
breakthrough. CPU9471.62user+2641.05system=12112.67s (-1.02%V10),RSSHWM
3,765,120KiB=3.590698GiB. QueryFPR0.064160/meanfalsecandidates0.066344
over1Mnegativeprobes. Settledexact2B routes,zero duplicates/staging/retiring
andzero remainingroute/workspace reservations. Rawrouting2,388,491,792B
=9.553967168BPE;withfences2,622,991,198B=10.491964792BPE. These raw bytes
are NOT the allocator-accounted physicalmap10.218938816BPE.
Postcal remained active02:05:40UTC; no builds/tests until wholetrackedexit.

Important corrected comparison: the earlyV13~449Moutput merge27.95s/drain
1.71s is NOT comparable to V10's FINAL434Moutput merge36.23s/drain7.53s:
their residentdestinations were~54M versus930M. Root initially compared these
in commentary and corrected it explicitly as soon as the mismatch was found.
The properly matched LAST V13merge has438,177,024output+938,769,136resident
entries,total36.59s/drain7.74s; V10has434,054,544output+930,452,864resident,
total36.23s/drain7.53s. That worst-case dependency has NOT improved. The
independent~56Mmatched grouping comparison above remainsvalid.

250ms samples explain the earlier21.2s admissionpause:500--520.225loadseconds
(producerphase) averagedR2781/W2881MiB/s,96.4%deviceutil,12.76CPUcores;
no sample below1GiB/scombined. Route drain520.225--521.931s averaged
R404/W80MiB/s,8.82cores,~1.5slow-I/Oseconds;metadata0.434s anddelete0.679s.
Do not call the entire21sstall idle, or use the random-read fiocal mix as a
universal cap on this sequential compaction mixture.

Prepared-disk-merge prototype is isolated in
`/home/ubuntu/axiom-prepared-source.G0aN7iJR`, detached862ef70 plus exactV14
source snapshot `/tmp/axiom-v14-source-before-preparation.patch`.
Main candidate worktree/build remains independent. Prototype is opt-in,
disk-only, one prepared successor of an actually draining destination. It
must retain an existing coordinator slot,8activeproducerbound,source-only
routeallowance/exclusivephysicallevelownership,private non-authoritative
artifacts,and unchanged sources until normalactivation. Activation replaces
the same token; incompatible geometry cancels preparation to avoid a drain
deadlock. No separate destination-funded allowance or KV remerge is allowed.
Implementation and tests are pending; no performance claim yet.

V13 wholetrackedEXITED/exit0 at02:06:25UTC; runner563479/YCSB563929gone,
userunitcollected. PostcalR318.6/W3328.7MiB/s,mixedR126.9/W3258.6=3385.5
versus3396.1pre; devicewritecal remainsstable. The completedV13 DB alone was
removed02:07UTC afterexactstatus/PID/unit checks to fundV14. AllV13evidence
andfrozenbinary remain; historicalV10DB isretained. V14coordinatedbuild passed;
isolatedpacked-run test passed ASan+UBSan+leakdetection in
`/tmp/axiom-packedspan-sanitize.qI2VusZ0`. FullfocusedCTestgate nowrunning.

V14 validated35focusedCTestsin11.34s; frozenengine
`/mnt/nvme1/axiom-streaming-v14-engine.bh7HX1dv/ycsb`,SHA256
`82265f2d216106a213a0bb1e3618840807a959c17304d2350ddeb8b9a4052dee`.
Exactbase/fulltracked+untracked patch,test/build/sanitizer logs alongside.
Gate`/mnt/nvme1/axiom-streaming-v14-gate.20260910T020851Z.JKjMvq` finished
02:10:02UTC EXITED/exit0;runner607164/YCSB607170gone.100M42.8848s/2.33183M/s;
1ME25.379s/39,402.7ops/s;cleanup1.63658s.949,634scans/47,941,601items,
zero scan/DB/decodeerrors. No representativeperformanceclaimfromgate.

V14 2B launched02:10:16UTC,runner608879:
`/mnt/nvme1/axiom-streaming-v14-2b.20260910T021016Z.ngf4Um`,userunit
`axiom-ycsb-range-e-streaming-v14-2b-20260910T021016Z.service`.
Loadstarted02:11:47UTC,YCSB609560. Same16clients/cache0/608MiBpipeline/
fusionOFF/250mslightprofile;precalR126.6/W3258.7mixed3385.3MiB/s.
No builds/tests duringthisrun orpostcal. CompareexistingV13/V10controls;
forlate~440Mfoldcomparisons ALSOmatch~930Mresidentdestination, not just
outputsize. Preparedprototype source-only inseparatetree continues; it must
spillcompletedrange metadata when retention would exceedsource-onlycap.

### V14 completed 2B result: packed untouched-run copying

The tracked V14 service finished `EXITED`, `exit=0` at **02:29:42 UTC on
2026-09-10**, with profiler exit 0. Runner 608879 and YCSB 609560 were gone;
the user-manager unit was subsequently collected. This was **2B LOAD ONLY**,
not a representative scan workload. Its separate 100M-load/1M-E correctness
gate above passed with zero scan, database, or decode errors. No fresh control
was run, and no builds/tests overlapped the load or either calibration.

The table below is verified against each run's `tracked-service.status`,
`time.log`, `run.log`, and final `settled` row in `memory-samples.tsv`.
The comparison runs are the existing V13 and V10 paths recorded above.

| Metric | V10 | V13 | V14 |
| --- | ---: | ---: | ---: |
| Load seconds | 1021.740 | 1013.590 | 975.953 |
| Load inserts/s | 1,957,440 | 1,973,190 | 2,049,280 |
| Cleanup seconds | 6.44624 | 7.80953 | 6.50667 |
| Load + cleanup seconds | 1028.18624 | 1021.39953 | 982.45967 |
| User / system CPU seconds | 9523.75 / 2713.68 | 9471.62 / 2641.05 | 8975.79 / 2294.75 |
| Total process CPU seconds | 12237.43 | 12112.67 | 11270.54 |
| Peak RSS KiB (GiB) | 3,794,272 (3.618500) | 3,765,120 (3.590698) | 3,754,064 (3.580154) |
| Raw routing bytes, excluding fences | 2,402,231,392 | 2,388,491,792 | 2,396,018,704 |
| Raw routing BPE, excluding fences | 9.608925568 | 9.553967168 | 9.584074816 |
| Raw routing + logical fence bytes | 2,636,022,940 | 2,622,991,198 | 2,630,363,682 |
| Raw routing + logical fence BPE | 10.544091760 | 10.491964792 | 10.521454728 |
| Negative-query FPR, 1M probes | 0.064033 | 0.064160 | 0.063982 |
| Mean false candidates/query | 0.066209 | 0.066344 | 0.066157 |

V14 improves load throughput **3.8564% over V13 / 4.6915% over V10**;
including cleanup, **3.9635% / 4.6543%**. Total process CPU falls
**6.9525% / 7.9011%**, respectively. Its raw routing bytes are 0.3151% above
V13 and 0.2586% below V10: no different routing-memory class or FPR tradeoff
is demonstrated. Maximum completed insert latency was **30.752637 seconds**,
so improved average throughput does not mean the admission stalls disappeared.

Historical-label correction: the earlier V10 paragraph's 2,570,901,664 bytes
(10.283606656 BPE) and 2,810,012,832 bytes (11.240051328 BPE) are
`routing_accounted_bytes` and `routing_accounted_bytes_with_fences`, i.e.
allocator-accounted physical footprints, **not raw logical routing**. The raw
columns above consistently use `routing_bytes` / `routing_bytes_with_fences`.
For V14, the separate physical-accounted figures are 2,567,530,656 bytes
(10.270122624 BPE) and 2,807,192,512 bytes (11.228770048 BPE). Do not mix
these numerators in a historical comparison.

V14's final settled row has exactly **2,000,000,000 logical entries and physical
routes**. Duplicate, staging, retiring, and migrating counts are zero;
route-scratch, map-debt, map-transient, and route-gate live reservations are
zero. Memtable reserved bytes/live reservations and compaction-workspace
reserved bytes/live reservations/pending bytes are zero. RSS and virtual-address
classification reconciliation gaps are zero; route-memory, fence,
bucket-metadata, and run-metadata-I/O stability flags are all 1. Its final
logical fence component is 234,344,978 bytes. These are settled live values,
not claims that the measured transient peaks or caches were zero.

#### Retained 250ms I/O comparison

Recomputed read-only using `bench/analyze_axiom_profile.py RUN --subsecond`
on the existing `io-cpu-subsecond.tsv` files. Only valid intervals entirely
inside the logged load window are included; calibration and cleanup are
excluded. Samples begin about 1.8 seconds into load, so sampled seconds are
slightly shorter than load runtime. Means are weighted by actual interval
duration. The profiles are:

- V10: `/home/ubuntu/axiom-profiles/axiom-streaming-v10-2b.fOwbe7Fc`
- V13: `/home/ubuntu/axiom-profiles/axiom-streaming-v13-2b.Hff0ODCr`
- V14: `/home/ubuntu/axiom-profiles/axiom-streaming-v14-2b.GfJGprft`

| Load-only 250ms metric | V10 | V13 | V14 |
| --- | ---: | ---: | ---: |
| Valid intervals / sampled seconds | 4079 / 1019.750 | 4046 / 1011.500 | 3896 / 974.000 |
| Mean disk read / write MiB/s | 943.36 / 1545.41 | 973.20 / 1563.12 | 1007.08 / 1619.20 |
| Mean device utilization | 59.97% | 60.82% | 62.10% |
| Mean queue depth | 8.63 | 9.13 | 9.69 |
| Mean process CPU cores | 11.98 | 11.95 | 11.54 |
| Near-idle seconds | 3.500 (0.3%) | 1.500 (0.1%) | 1.000 (0.1%) |
| Low-I/O seconds | 81.747 (8.0%) | 73.999 (7.3%) | 61.749 (6.3%) |

Screening thresholds are unchanged: near-idle means R+W <64 MiB/s, queue <1,
and utilization <20%; low-I/O means R+W <512 MiB/s, queue <4, and utilization
<80%. These are disk-screening categories, not proof that all selected time
can be eliminated or that CPU is idle. In particular, V14 still has a
**6.750-second contiguous low-I/O interval at load 933.889--940.639 seconds**,
overlapping the final bucket-32 route drain: about R250/W8 MiB/s and
10.0 process cores. Overall low-I/O time decreased; the worst late drain did
not disappear. No hardware cache-counter claim is available from this light
profile, and summed scatter/insert/remove worker-wall timers are not CPU time.

#### Matched late fold: unresolved bottleneck

Match both output and already-resident destination populations. The earlier
~449M-output, ~54M-resident fold must not be substituted for this late case.

| Final bucket-32 fold metric | V10 | V13 | V14 |
| --- | ---: | ---: | ---: |
| Output routes | 434,054,544 | 438,177,024 | 440,299,776 |
| Already-resident destination routes | 930,452,864 | 938,769,136 | 931,685,184 |
| Producer phase seconds | 25.973857 | 26.421087 | 26.791960 |
| Route drain seconds | 7.526554 | 7.741054 | 8.302850 |
| Total merge seconds | 36.23 | 36.59 | 37.81 |
| Insert / remove worker-wall seconds | 86.62 / 24.36 | 92.30 / 22.12 | 96.77 / 21.25 |
| Insert / remove chunk-lock acquisitions | 4,194,304 / 1,048,576 | 2,097,152 / 1,048,576 | 2,097,152 / 1,048,576 |

V14 versus V13 has identical lock counts and slightly more output, but its
late-fold wall time and drain are worse. This fold does **not** establish the
single-pass kernel's CPU benefit locally; whole-process CPU is the independent
measurement supporting reduced total CPU work. The end-to-end gain is real in
this candidate run, but attributing all of it to this one kernel or claiming
the serializing dependency solved would overstate the evidence. The prepared
upstream-work prototype remains a separate, unfinished candidate.

#### Calibration and disposition

| Calibration MiB/s, pre / post | V10 | V13 | V14 |
| --- | ---: | ---: | ---: |
| Solo read | 334.2 / 319.5 | 306.3 / 318.6 | 340.5 / 330.1 |
| Solo write | 3319.6 / 3320.8 | 3337.4 / 3328.7 | 3339.1 / 3302.3 |
| Mixed read | 126.8 / 131.5 | 137.8 / 126.9 | 126.6 / 135.9 |
| Mixed write | 3259.1 / 3258.4 | 3258.3 / 3258.6 | 3258.7 / 3258.9 |
| Mixed combined | 3385.9 / 3389.9 | 3396.1 / 3385.5 | 3385.3 / 3394.8 |

V14 solo/mixed read p99 was 334/561us before and 367/553us afterward.
Mixed-write calibration stayed essentially unchanged; it neither explains
the gain as a substantially faster write device nor establishes a universal
bandwidth ceiling for sequential compaction reads. V14's logs, profile,
frozen binary, source snapshot, and gate evidence are retained. This result
advances representative throughput while leaving the late-fold dependency
and the user's broader performance objective open.
