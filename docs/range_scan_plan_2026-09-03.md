# Range scans: cost model, design, and gated plan (2026-09-03)

Status: plan. Numbers marked MEASURED come from logs on this box; numbers
marked MODEL are derived from the cost model below and must be measured
before anyone quotes them. Supersedes the discarded branch described in
`range_scan_postmortem_2026-09-03.md`; nothing from that branch is restored.

## 1. Where the previous attempt actually lost

Best completed Axiom Workload E run (100M records, 10M transactions, 96
threads, MEASURED from `axiom-range-e-pagecounts-100m.y349cNJc`):

| quantity | value |
|---|---:|
| throughput | 9,955 tx/s |
| scan latency mean / p99 | 8.16 ms / 16.7 ms |
| reads per scan | 6.35 |
| bytes per scan | 112 KB (17.7 KB per read, about 4.3 pages) |
| scan read bandwidth | 0.9 to 1.0 GiB/s |

The reference point (MEASURED, `rocks-range-e.ZmjWRah6`, 10M records):
RocksDB did 37,425 tx/s at 432 us mean scan latency. Axiom's best 10M probe
was 8,650 tx/s. The 100M RocksDB arm never completed its load, so no 100M
RocksDB baseline exists yet.

The decisive number is the 8.16 ms mean latency. A scan issued about six device
reads. Even fully serialized at this device's roughly 100 us per 4 KiB read,
that is under 1 ms of device time. The other 7 ms was software: an exclusive
`shared_mutex` on every one of 32 memtable shards per scan plus a full rank
recompute (`FinalizeLive`), per-scan `mmap`/`madvise`/`munmap`, per-scan
vector and reader-object construction, and 17 KB reads where 4 KB would do.
The closed loop then caps throughput at threads / latency: 96 / 8.2 ms is
11.7K tx/s, which is what was observed. The late collapse (28 of 32 CPUs in
kernel time, 57 threads in futex waits) is the same software cost under
contention. None of this is disk physics.

Conclusion: the design has to be lock-free on the read side, allocation-free
per scan, issue every run's first read concurrently, and read pages, not
estimated extents. Everything else is secondary.

## 2. Cost model and the floor set by tiering

Workload shape (authoritative, from the postmortem): 8-byte keys, 120-byte
values, `align_small_records=true`, so a record occupies 1+8+1+120 = 130
bytes and a page holds 31 records. Scan length is uniform in [1,100], mean
50.5 items, about 6.6 KB of live payload.

Settled run layout at 100M (MEASURED from the sample database
`axiom-range-exact-sync-baseline-100m.aXCGzuBR/db`): 4 L0 runs of 4 SSTs
each, 3 tier-1 runs of 32 SSTs each, 1 bottom run of 120 SSTs. R = 8
readable runs. Approximate physical shares: bottom 52%, each tier-1 run 14%,
each L0 run 2%. Workload E inserts only 500K rows (64 MB), so no rotation
occurs during the run and R stays 8.

A range scan cannot infer emptiness from a fence. A fence only names the page
whose first key is at or below the start key. Whether that page holds any key
in range is known only after reading it. So every readable run costs at least
one page read per scan. That is the tiering tax on scans, and no software
trick removes it without new information (Section 6).

Expected items and pages per run for a 50-item scan (MODEL):

| run | share | expected items | first-wave pages |
|---|---:|---:|---:|
| bottom | 52% | 26 | 2 |
| tier-1 (each of 3) | 14% | 7 | 1 |
| L0 (each of 4) | 2% | 1 | 1 |

Floor: 8 page reads. Expected with one boundary page on the bottom: about 9
to 10.5 pages, 36 to 42 KB per scan. That is 2.7x fewer bytes than the
previous 112 KB at a similar read count, because reads become 4 KiB pages
issued in parallel rather than 17 KB extents issued in sequence.

Device budget (MEASURED elsewhere in this repo, `io_pressure_scheduler.md`):
about 490K to 520K random 4 KiB reads/s at 96 to 192 clients, roughly 2 GiB/s.
At 10.5 pages per scan the device-bound ceiling is roughly 47K scans/s, and
the bandwidth ceiling at 42 KB per scan is roughly 48K scans/s. The two
saturate together, which is the signature of a design that reads only what
it must.

Targets (MODEL, to be measured, not promised):

| metric | previous best | target |
|---|---:|---:|
| throughput, 100M / 10M E / 96 threads | 9,955 tx/s | at least 30K tx/s; ceiling near 45K |
| returned items/s | not measured | 50.5 x tx/s |
| pages per scan | about 27 (112 KB) | 9 to 11 |
| bytes per scan | 112 KB | 36 to 44 KB |
| mean latency at 96 threads | 8.2 ms | about 2 ms (Little's law at saturation) |
| load regression | 12.4% | under measurement variance |

## 3. Design

### 3.1 API and semantics

`Database::Scan(start_key, limit, sink)` returns at most `limit` records with
key >= start_key in ascending key order, one version per key, the newest by
the same rule `Get` uses: memtable sequence numbers first, then run recency
by `max_seq`. Visibility matches `Get` exactly: active set, rotated and
flushing sets, and every published run. Acknowledged inserts are visible,
which is the YCSB acknowledged-counter contract that `test_workload_d_visibility`
already protects for point reads.

### 3.2 Snapshot and leases, reusing the Get protocol

Under one shared `bucket_metadata_mutex_`, copy every published
`shared_ptr<const BucketMetadata>` into the thread's scan context and bump
`bucket_reader_refs_` for each. Register as a reader on the active set through
`reader_hazards_` and on rotated sets under `flush_queue_mutex_`, exactly as
`Get` does. Release every lock before the first byte of I/O. Compaction's
retirement barrier already waits on these leases before unlinking, so a scan
can never read a hole. Pending flush buckets have no metadata yet and their
keys are memtable resident, so they contribute nothing and nothing is missed.

Merge windows: a partially published output overlaps its still-published
inputs inside `published_key_ranges`. Newest-wins deduplication keeps this
correct at once. Skipping inputs inside the covered ranges is an I/O
optimization for phase 2, not a correctness requirement.

### 3.3 Per-run cursors from fences, no new metadata

For each run, `find_candidate_page(start_key)` gives the base page in memory
with no I/O. Pages after it are read sequentially through
`readable_page_limit`. First-wave page count per run is
`clamp(ceil(limit * share_r / 31) + 1, 1, 4)` where `share_r` is the run's
`num_pages()` over the total, which is already resident. This is a hint that
only sizes the first read; it never affects correctness and never over-reads
by more than one page per run.

### 3.4 One submission per scan

All R first-wave reads are submitted on the calling thread's io_uring in one
`io_uring_submit`, one SQE per run, each a contiguous pread of k pages into a
preallocated aligned buffer, and harvested as a group. This is the batch
variant of the existing `UringRead::Pread`; the ring depth grows from 8 to
cover R_max. Latency becomes one device round trip plus the slowest
completion, not R round trips. Independent callers with their own rings beat
the discarded central completion service on this box (MEASURED in the
postmortem); this design keeps that property and simply widens each caller's
submission.

Each read enters the IoScheduler as `kGetRead`, one claim per SQE, so
compaction traffic and scan traffic still share one admission model.

### 3.5 Page decoding in place

Under the aligned format every page is self-contained: the 2-byte header
gives the first record start, records are varint framed, and a zero key
length ends the page. Cursors hold offsets into the scan context's page
buffers; the merge compares `MemSpan`s pointing into those buffers. No
copies until a record is emitted. Runs written without alignment fall back to
the continuation logic `Get` already implements through
`fence_page_limit` and `readable_page_limit`; the benchmark configuration
never takes that path.

### 3.6 Merge and refill waves

The merge is a linear minimum scan over at most R + M cursors (8 runs plus
memtable cursors); at 50 items this is a few thousand 8-byte compares, far
below one device round trip. A run cursor that runs dry with its last key below
the merge frontier and pages remaining needs a refill. Refills are gathered
into one wave: every dry run is submitted together, and a run whose buffered
items are nearly consumed while the merge has emitted less than half the limit
gets its next page prefetched in the same wave. Expected waves: one for most
scans, two when the bottom needs a third page. Termination: `limit` items
emitted, or every cursor exhausted.

### 3.7 Memtables without a write-path tax

Immutable and flushing sets: the flush already builds `SnapshotSorted`, an
8-byte-per-entry sorted pointer array whose bytes are already reserved in the
memtable budget as the flush snapshot reservation. Build it at seal time
instead of at flush start, keep it alive until the set is destroyed, and add a
lower-bound binary search. Memory cost: zero beyond what is reserved today.
Write-path cost: zero.

Active set: this is the only unordered structure and the place the previous
branch paid 12.4% of load. Records are already appended in insertion order
into 4,096-record blocks with a monotonically increasing `SlotId`. That is an
append log, so the index should be log-structured too:

- The partially filled current block is the unsorted tail. A scan filters it
  linearly: at most 4,096 key compares per shard.
- When a block fills, its 4,096 `SlotId`s are sorted by key into a 16 KB
  array and published with one release store. Radix sort on the leading 8
  key bytes with a compare tie-break costs tens of microseconds per block,
  which is a few nanoseconds per insert amortized. The sort runs on the
  existing flush-sort executor so the writer pays one atomic check; a scan
  that arrives before the array is published filters that block linearly.
- Sorted blocks merge geometrically (fanout 8) into larger sorted runs, so a
  shard with 100K records holds a handful of sorted runs and a query is a
  binary search in each.

Per-scan memtable CPU is then bounded: roughly 16K tail compares plus about
9K binary-search compares across 32 shards, on the order of 100 us, and it
overlaps the in-flight disk wave because disk reads are submitted first.
Readers take no lock: sorted arrays are immutable once published and record
slots are already published with release stores. Memory: 4 bytes per active
record, bounded by the memtable budget and charged to it through the existing
resident-limit check so the hard budget stays exact.

Hash sharding means every shard can hold keys in any range, so all 32 shards
are consulted. The existing `AXIOM_MT_KEYSHARD` mode shards by key range
instead and would reduce that fan-out to one or two shards; with hashed
insert order the ranges balance. It is an arm to measure, not an assumption.

### 3.8 Fixed per-thread ownership

A `thread_local` scan context owns R_max x P_max aligned pages (16 runs x 4
pages x 4 KiB = 256 KB per thread, 24 MB across 96 threads), the ring, cursor
arrays, and the emit buffer. Nothing is allocated per scan. Nothing is
mapped or unmapped per scan. This is a per-cursor bound, which the working
agreement permits.

### 3.9 Descriptor cache sizing

The fd cache holds at most 384 descriptors. Ninety-six concurrent scans each
pinning 8 SSTs from a 230-file database is more than 384 distinct pins and
would thrash. Size the cache to the live physical SST count plus slack, and
check `RLIMIT_NOFILE`. This is a per-file bound, not a per-item one, and the
postmortem already named it.

## 4. What this design refuses to do

- No per-scan `mmap`, `madvise`, or `munmap`.
- No exclusive lock on any memtable shard from a reader.
- No shared completion thread between scanners.
- No byte-range estimation from average density; the first-wave hint sizes a
  read, it never decides correctness.
- No on-disk format change in the first patch. Packed per-page counts
  (0.43 bits per record MEASURED on the discarded branch) are reconsidered
  only if the boundary-page over-read measures above 10% of scan bytes.
- No per-item memory outside the memtable budget and no change to the TRLMap
  or the tiering structure.
- No combining scan work with unrelated changes. Every gate compares load and
  Workload E against the immediately preceding arm on the same binary.

## 5. Phases and gates

Phase 0, lifecycle and instrumentation, before any scan code:

- Fix governor-settle termination: bound the post-workload settle wait so a
  completed benchmark exits. Three frozen processes from the last campaign
  were the cost of skipping this.
- Adapter `Scan` reports transactions/s, returned items/s, mean/p99/p99.9
  scan latency, scan reads, scan bytes, pages per run, waves per scan,
  memtable items per scan, and memtable CPU per scan. Every run also reports
  load seconds, device read and write MiB/s, process VmRSS/VmHWM, readable
  run count, and exit status, as the postmortem requires.
- Complete the RocksDB 100M Workload E arm at 96 threads so a real baseline
  exists.

Phase 1, correctness only:

- `Database::Scan` over published runs plus immutable sorted snapshots plus a
  brute-force filter of the active set, on a deliberately tiny database.
- Focused tests: ordering, newest-wins across runs and memtables, page and
  SST boundaries, straddling records, limit edge cases, empty runs, a run
  retired by compaction mid-scan (lease), and partially published outputs.
- Gate: tests green; load unchanged by construction (no write-path change).

Phase 2, the performance path:

- Batched io_uring first wave and refill waves, in-place page decode, fixed
  per-thread context, fd cache sized to live files.
- Gate: 10M/200K smoke then 100M/10M Workload E at 96 threads, both phases
  reported in full, plus a scan-only post-load probe. Reject if load moves
  by more than variance or if pages per scan exceed 12.

Phase 3, the active-set index:

- Log-structured `SlotId` runs as in 3.7, measured alone: load tax must be
  within variance (the previous 12.4% is the number to beat), then the E
  gate again. Run the `AXIOM_MT_KEYSHARD` arm adjacent.

Phase 4, contingent on measurement:

- If the E gate shows the device saturated (read IOPS and bandwidth both at
  their bracketed ceilings), the working agreement's condition for a bounded
  page cache is met. Zipfian start keys revisit the same pages, so a small
  cache is the one lever that moves scans below the R-pages floor without new
  metadata. Propose it then, with numbers, not before.
- Run pruning by range membership is the other lever past the floor; it costs
  per-item memory and is the author's call.

## 6. Why this beats the previous attempt

The previous attempt spent 7 of every 8 milliseconds in software and read
2.7x the bytes it needed, then chased the resulting latency with more I/O
machinery. This plan removes the software cost structurally (no locks, no
allocation, no mapping), reads only pages that can hold results, and
collapses R serial round trips into one submission. Its ceiling is set by the
device and by tiering's one-page-per-run tax, both of which are stated up
front so a result can be judged against them rather than against a guess.
