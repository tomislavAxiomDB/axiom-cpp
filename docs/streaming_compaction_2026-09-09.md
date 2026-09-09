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
