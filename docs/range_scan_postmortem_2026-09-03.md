# Range-scan branch postmortem (2026-09-03)

## Decision and reset boundary

The current range-scan experiment should not be merged. The clean restart point
is commit `110fac915c46e41ab93c4815bd1b5d317fe11e9e` (`110fac9`, "Bound
compaction memory and streamline direct I/O") on branch `trl-dev`.

The tracked source was reset to that commit after this document was assembled.
Immediately before the reset, the failed experiment comprised 17 modified
tracked files, approximately 2,200 inserted lines and 148 deleted lines, plus
the untracked focused tests `tests/test_database_scan.cpp` and
`tests/test_memtable_order_index.cpp`. That was too much coupled change to debug
or salvage as one unit.

For forensic reference, the discarded tracked diff and both focused test files
were preserved under `/mnt/nvme1/axiom-range-scan-failed-20260903`. The patch is
`tracked-worktree.patch`, with SHA-256
`f65d62809763666ff6146d45804b233db44110975c8d879cf6ee1490a9db1681`.
These files are evidence only, not candidates for wholesale restoration.

The useful observations and benchmark artifacts are recorded below so the
implementation can be discarded without discarding what was learned.

## Authoritative workload definition

The full Axiom Workload E measurements discussed here use:

- 100,000,000 freshly loaded records.
- 10,000,000 workload transactions immediately after load in the same process.
- 96 load threads and 96 workload threads.
- 8-byte keys and 120-byte values (128-byte KV shape).
- 95% range scans and 5% inserts. These are inserts, not updates.
- Uniform requested scan length from 1 through 100, with mean 50.5 items.
- Zipfian starting keys.
- Size-tiered Axiom configuration, direct I/O, and `/mnt/nvme1` only.

For Workload E, transactions/second and returned items/second answer different
questions. The current adapter reports transactions and scan latency but does
not count actual returned items. A replacement implementation must report both
actual scan transactions/second and actual items returned/second. Requested
items are not an acceptable substitute for returned items.

## Bottom-line failures

1. Load performance regressed materially. The best completed page-count run
   loaded in 77.6242 seconds at 1.28826M records/s. The later synchronous mixed
   run loaded in 88.6219 seconds at 1.12839M records/s: 14.17% longer and 12.41%
   lower throughput. The shared-reader experiment repeated the regression at
   88.7081 seconds and 1.12729M records/s. Its scan-lock change is therefore not
   the cause, but the branch as a whole has not explained or recovered the loss.

2. The best full Workload E result was not preserved by later work. The
   page-count run completed at 9,955.2 tx/s. The later synchronous mixed run
   completed at 8,783.75 tx/s, 11.77% lower. The final shared-reader experiment
   recovered to 9,557.2 tx/s but remained 4.00% below the best run.

3. Both later mixed runs suffered a severe late collapse. The first held roughly
   9.3-10.0K tx/s through workload second 960, then fell to roughly 4.4-4.6K
   tx/s from second 970 through completion. Read bandwidth fell from about
   1.04-1.10 GiB/s to about 0.49-0.51 GiB/s and device queue depth fell from
   roughly 6 to roughly 2.7. Shared memtable reads moved the collapse from about
   460K inserted records to about 480K but did not eliminate it.

4. A 100% scan-only reopened database was used to characterize the synchronous
   path as a ~2 GiB/s result. That was not Workload E: it had no inserts, used a
   settled eight-run database, and spent about 80 seconds replaying/opening the
   database before issuing its first operation. It did demonstrate a faster hot
   scan path than the centralized asynchronous experiment, but it did not prove
   that mixed Workload E could sustain 2 GiB/s.

5. The implementation spread across memtables, flush, compaction, metadata
   serialization, run readers, database visibility, descriptor caching, I/O
   accounting, and the YCSB adapter before there was a stable end-to-end gate.
   This made attribution difficult and allowed load-path regressions to coexist
   with scan-path experimentation.

6. Benchmark lifecycle remained broken. Multiple completed workloads entered
   an apparently unbounded governor-settle wait instead of exiting. The
   page-count process remained alive for hours. The latest completed mixed run
   did the same and had to be frozen after its results were emitted so it would
   not contaminate the next measurement.

## Completed benchmark results

| Experiment | Dataset / operations | Load | Workload | Scan latency (mean / p99 / p99.9) | Scan I/O |
|---|---:|---:|---:|---:|---:|
| Initial per-scan mapping path | 10M / 200K E | 4.8067 s | 1,460.55 tx/s | 10.755 / 21.971 / 26.460 ms | 976,404 reads, 9.267 GB |
| Cached-file experiment | 10M / 200K E | 4.8357 s | 7,873.52 tx/s | 2.006 / 20.709 / 41.386 ms | 965,282 reads, 9.165 GB |
| Pointer-directed experiment | 10M / 200K E | 4.8543 s | 8,444.91 tx/s | 1.906 / 5.452 / 11.182 ms | 974,005 reads, 9.219 GB |
| Merged-read experiment | 10M / 200K E | 4.6687 s | 8,649.95 tx/s | 1.873 / 3.711 / 5.530 ms | 970,194 reads, 9.205 GB |
| Lazy-FD 100M run | 100M / 10M E | not captured in final log | 8,737.55 tx/s | 8.264 / 17.580 / 20.185 ms | 73,166,720 reads, 366.038 GB |
| Packed page-count run | 100M / 10M E | 77.6242 s, 1.28826M/s | 9,955.2 tx/s | 8.160 / 16.663 / 18.989 ms | 60,286,017 reads, 1,066.695 GB |
| Later synchronous mixed run | 100M / 10M E | 88.6219 s, 1.12839M/s | 8,783.75 tx/s | 8.853 / 18.743 / 21.610 ms | 60,285,870 reads, 1,066.674 GB |
| Shared-reader mixed run | 100M / 10M E | 88.7081 s, 1.12729M/s | 9,557.2 tx/s | 8.300 / 17.744 / 20.333 ms | 60,244,457 reads, 1,066.040 GB |

The small 10M tests were useful implementation probes but are not evidence for
100M behavior. Several other 100M attempts were stopped before completion and
must not be presented as final benchmark results.

### Exact accounting for the later synchronous mixed run

- Runtime: 1,138.47 seconds.
- Transactions: 10,000,000.
- Scans: 9,500,431.
- Inserts: 499,569.
- Scan reads: 60,285,870.
- Scan bytes: 1,066,673,549,312.
- Reads per scan: 6.345593.
- Bytes per scan: 112,276.3 bytes (109.645 KiB).
- Scan-read bandwidth averaged over the complete workload: 893.53 MiB/s.
- Scan rate averaged over the complete workload: 8,344.91 scans/s.
- Process VmHWM from the 250 ms sampler: 996,632 KiB.
- Service-cgroup memory peak: 2,199,904,256 bytes. This is not process RSS and
  must not be substituted for VmHWM.

The layout changed from six to seven readable runs during the workload. When
the seventh run appeared, read bandwidth rose without a corresponding increase
in transaction throughput. That is read amplification, not automatically a
performance improvement.

### Exact accounting for the shared-reader mixed run

- Runtime: 1,046.33 seconds.
- Throughput: 9,557.2 transactions/s.
- Transactions: 10,000,000.
- Scans: 9,500,341.
- Inserts: 499,659.
- Scan reads: 60,244,457.
- Scan bytes: 1,066,040,406,016.
- Reads per scan: 6.341294.
- Bytes per scan: 112,210.8 bytes (109.581 KiB).
- Scan-read bandwidth averaged over the complete workload: 971.64 MiB/s.
- Scan rate averaged over the complete workload: 9,079.68 scans/s.
- Process VmHWM from the 250 ms sampler: 1,003,464 KiB.
- Service-cgroup memory peak: 2,159,828,992 bytes.

This recovered 92.14 seconds and 8.81% throughput relative to the immediately
preceding synchronous run, but it neither matched the earlier best result nor
prevented the late collapse.

## The misleading synchronous-versus-asynchronous result

Both controlled tests reopened the same settled 100,499,409-entry, eight-run
database and executed 500,000 100%-scan operations with 96 threads.

| Path | End-to-end YCSB runtime / rate | Hot scan latency (mean / p99 / p99.9) | Hot device behavior |
|---|---:|---:|---:|
| Central asynchronous completion service | 128.682 s / 3,885.56 ops/s | 9.267 / 22.839 / 42.074 ms | about 1.50 GiB/s, ~90K reads/s |
| Independent synchronous callers | 116.044 s / 4,308.71 ops/s | 5.111 / 10.945 / 16.843 ms | about 1.96-2.01 GiB/s, ~117-120K reads/s |

The first operation did not arrive until roughly second 80 because reopening
replayed 229 files and 100,499,409 hashes. Quoting only the post-recovery window
produced the ~14.3K scans/s figure. The proper end-to-end rates are 4,308.71 and
3,885.56 ops/s. Synchronous was still 10.89% faster end to end and substantially
better once active, so reverting the centralized completion service was correct;
using that result as a Workload E bandwidth claim was not.

The asynchronous design funneled completions through one shared service and
introduced bursty handoff/locking. It reduced device queue depth, throughput,
and tail latency simultaneously. If asynchronous scan reads are revisited, the
design should submit a scan's independent run reads together without routing
all foreground completions through one serialized service thread.

## Architectural problems in the discarded implementation

### 1. Size-tiered scan amplification was treated too late

A point lookup uses TRLMap to name candidate runs. A range scan cannot infer the
next key from point candidates, so it must establish an ordered cursor in every
overlapping visible run and merge them. In a size-tiered database, the number of
visible runs directly multiplies scan setup, reads, descriptors, and merge work.

The correct semantics requested for this experiment were eventually made
explicit: every logical run independently receives the full requested item
count. There must be no guessed population share and no global scan budget split
across runs. At an SST rollover within one logical run, only that run's exact
remaining candidate count is used. This is correct but can still be expensive;
page counts reduce uncertainty, not size-tiered overlap.

### 2. The first implementation used heavyweight VM operations per scan

Early scan paths mapped, advised, and unmapped data while descriptors and direct
reads were already available. Per-operation `mmap`, `madvise`, and `munmap` added
kernel work and damaged throughput. Scan data should use aligned `pread`/direct
reads against cached descriptors. VM operations belong to database lifecycle or
long-lived allocation, not individual scans.

### 3. The scan initially estimated byte ranges instead of deriving them

Fences locate the lower-bound page but do not reveal how many records subsequent
pages contain. Estimating pages from average density caused over-reading and
made correctness/performance depend on density assumptions. The later packed
12-bit count per physical page fixed that information gap. It records record
starts per page, walks exact counts independently inside each run, and includes
a continuation/safety page.

At 100M scale, the resident page-count structures consumed 5,386,737 bytes, or
0.4288 bits per final physical record. This is one of the few quantified ideas
worth reconsidering after the reset, but only as an isolated feature with a load
gate because generating and maintaining it touches flush and compaction paths.

### 4. Fewer read syscalls were bought with much more physical I/O

Relative to the lazy-FD run, packed counts reduced scan read operations by
17.61% but increased scan bytes by 191.42%, from 366.0 GB to 1,066.7 GB. Workload
throughput improved by 13.94%. That is a syscall/queueing trade, not an I/O-space
win. A future paper must report both reads and bytes; bandwidth alone can reward
read amplification.

### 5. The ordered memtable index invaded the write path

The branch maintains a compact ordered index on every new memtable key. The
focused test measured about 3.81 bytes per indexed entry, which is acceptable in
isolation, but every load insert now pays index maintenance. The branch never
isolated this cost well enough to explain the 12.4% load-throughput loss.

The live scan path also took an exclusive `shared_mutex` lock on every resident
memtable shard and called `FinalizeLive` for every scan. `FinalizeLive` walked
all leaves and recomputed ranks even if no write had invalidated them. Under a
95%-scan/5%-insert workload, this creates exactly the wrong coupling between
foreground reads and the growing mutable index.

A final uncommitted experiment added a normalized-state guard and shared-reader
fast path, using exclusive normalization only after an insert invalidated ranks.
Focused scan tests passed. It completed at 9,557.2 tx/s, 8.81% faster than the
immediately preceding run, with 971.64 MiB/s average scan-read bandwidth. It did
not eliminate the late collapse and remained 4.00% behind the earlier page-count
run. Its load took 88.7081 seconds, 14.28% longer than the best load. This is not
a reason to retain the current branch.

### 6. Per-scan CPU allocation and copying remain excessive

Each scan constructs source vectors, copies bounded memtable key/value payloads,
creates reader/path/lease objects for disk runs, and heap-merges owned key/value
vectors. Some ownership is necessary to release memtable locks before disk I/O,
but the branch did not quantify these components independently or establish a
fixed per-scan allocation budget. A restart should make cursor and buffer
ownership explicit and reusable before optimizing disk submission.

### 7. The late collapse was observed but not fully explained

At the collapse, the run still had seven metadata files and no new fold consuming
meaningful write bandwidth. A lightweight two-second sample showed the YCSB
process consuming about 29.8 of 32 CPUs: roughly 1.73 CPUs in user time and 28.05
CPUs in kernel time. A simultaneous wait-channel snapshot showed 57 threads in
futex waits, 46 runnable, and only two in block-I/O sleep. Queue depth and read
submission fell sharply.

This implicates synchronization/kernel submission behavior rather than a disk
bandwidth-consuming fold, but it does not establish one root cause. The shared
memtable locks were a concrete defect, but removing most exclusive reads merely
delayed the same collapse. It was incorrect to declare the defect to be the root
cause as soon as the new run crossed the previous insert count; the next window
disproved that conclusion.

### 8. Descriptor work helped, but claims exceeded evidence

The initial descriptor cache limit was too small for large run/file counts.
Lazy descriptor pinning and avoiding per-scan pathname/open churn were sensible.
However, RocksDB's `max_open_files=-1` does not prove that descriptor contention
was the sole or dominant tail source in Axiom, and it was wrong to promise that
descriptor caching would automatically produce sub-millisecond tails.

## Measurement and execution failures

- The initial 100M scan run used 16 threads even though the established Axiom
  benchmark configuration used 96. That result was not representative.
- Catastrophically slow configurations were allowed to run too long before
  being terminated.
- The 10M-record/200K-operation probes were repeatedly discussed beside 100M
  results without strong enough separation.
- A pure scan-only reopened database was discussed as if it represented a fresh
  load followed by 95/5 Workload E.
- An eight-run layout was compared to six- and seven-run layouts without first
  normalizing per-run read amplification.
- Hot-window throughput was quoted where the user had explicitly required
  end-to-end throughput.
- Workload E's 5% inserts were at times called updates.
- "Items" were discussed without instrumenting actual returned item counts.
- Device utilization percentage was used at times when the requested quantity
  was read/write bandwidth.
- Process VmRSS/VmHWM and service-cgroup `MemoryPeak` were both reported without
  always naming the denominator and ownership clearly.
- Benchmark services survived connection resets, which was correct, but
  completed runs could remain alive indefinitely in governor settle. Lifecycle
  state therefore became confusing and resource cleanup required manual action.
- Too much implementation preceded the first rigorous, representative,
  end-to-end acceptance gate.

## What may be salvaged conceptually after reset

These are design inputs, not patches to cherry-pick wholesale:

1. Range semantics: merge active/immutable memtables and every visible ordered
   run; choose the newest version for duplicate keys; return globally sorted
   records from the lower bound.
2. Direct scan I/O: cached descriptors, aligned `pread`, and multi-page reads.
   No per-scan `mmap`, `madvise`, or `munmap`.
3. Exact per-run budgeting: each run counts the complete requested number of
   candidates; no population-share estimate.
4. Optional packed page-start counts: 12 bits per physical page, measured at
   0.4288 bits per physical record in the 100M experiment.
5. Independent callers currently beat the centralized completion thread. Any
   future async design needs multi-read submission without a singleton handoff
   boundary.
6. Descriptor caching should scale with live physical files rather than use a
   small arbitrary constant.

## Required restart sequence

1. **Completed:** preserve this document and the failed implementation artifacts,
   then restore tracked source to `110fac9`. Unrelated user artifacts and RocksDB
   builds were left untouched.
2. Add one minimal correctness-only range-scan API over a deliberately tiny
   database. No metadata-format or compaction changes in the first patch.
3. Establish a fixed benchmark ladder before optimizing: 10M/200K smoke,
   100M/10M full Workload E, both at 96 threads, plus a scan-only post-load probe.
4. Every run must report load seconds, workload seconds, tx/s, actual returned
   items/s, mean/p99/p99.9 scan latency, scan reads, scan bytes, device read and
   write MiB/s, process VmRSS/VmHWM, readable-run count, and cleanup/exit status.
5. Gate every change on both load and Workload E. A scan improvement that loses
   more than measurement variance on load does not advance.
6. Introduce the memtable ordered structure alone and measure its load tax before
   adding disk-range metadata.
7. Introduce any page-count metadata alone and measure both its load/compaction
   tax and its bits-per-physical-record.
8. Test synchronous versus async only on identical reflink clones with identical
   run geometry, and report both hot-window and end-to-end results explicitly.
9. Fix governor-settle termination before another long benchmark campaign.
10. Do not use `/mnt/nvme2`. Delete stale benchmark databases on `/mnt/nvme1`
    when capacity is needed, after their result logs are preserved.

## Evidence locations

- Best completed page-count E run:
  `/mnt/nvme1/axiom-range-e-pagecounts-100m.y349cNJc`
- Later completed synchronous mixed E run:
  `/mnt/nvme1/axiom-range-e-sync-100m.tmL9hONT`
- Completed shared-reader experiment:
  `/mnt/nvme1/axiom-range-e-sharedscan-100m.6a04FKf3`
- Central-async controlled scan:
  `/mnt/nvme1/axiom-range-exact-per-run-100m.D3biCywy`
- Synchronous controlled scan:
  `/mnt/nvme1/axiom-range-exact-sync-baseline-100m.aXCGzuBR`
- Earlier 10M experiments:
  `/mnt/nvme1/axiom-range-e.qoNhaLTW`,
  `/mnt/nvme1/axiom-range-e-cached.uGzOgtjl`,
  `/mnt/nvme1/axiom-range-e-pointer.kCCsikKJ`, and
  `/mnt/nvme1/axiom-range-e-merged.OriZ7TsW`
- Lazy-FD full run:
  `/mnt/nvme1/axiom-range-e-lazyfd-100m.8JdT1xZw`
