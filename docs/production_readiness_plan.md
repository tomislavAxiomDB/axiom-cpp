# Axiom production-readiness plan

Status: plan, 2026-10-05. Written for an execution agent. Author approval of the direction: 2026-10-05
("let's do all the other stuff"). The Layer integration is explicitly out of scope here.

**2026-11-08 execution checkpoint:** production readiness remains in progress.
The current evidence and next actions are recorded in
[the continuation checkpoint](production/continuation/ACTIVE.md); historical
requirements below are retained. Recent local work qualified interrupted
old-format upgrades, bounded mixed concurrent operation/recovery tests, reader
allocation/framing corrections, real historical metadata input cases, selected
compaction output-loss recovery, and native Ubuntu release packages. The
[model-testing record](production/model-testing.md) describes their exact scopes.
The replacement remote campaign completed three hours of A at 1B (16.470B
operations, 1.525M/s) and exactly 4B successful growth inserts to reach 5B.
Its conservative 10B capacity check requires 3.768TB against 2.199TB usable;
10B remains blocked without an explicitly approved capacity change. On November
8 the user requested mixed traffic: the same 5B database now transitions to
50% reads, 30% updates, 10% scans and 10% client read-then-update, with no inserts.
The original campaign deadline is retained. The final A-at-5B stage was
interrupted for this requested transition, not marked complete. Earlier failed
acknowledgement-driver evidence remains retained. The local three-hour durable
transaction test passed: 549,498,549 measured commits at 50,879.453/s, with
final checks and reopen checks passing. The remote long-duration result remains
open. Following the user's November 7 direction, sustained testing uses
hours of production traffic with a few database closes/reopens at stage
boundaries. Short model and directed recovery tests retain lifecycle coverage;
the historical 40M-step matrix is deferred, not a completed gate or prerequisite
for this campaign. Wider release qualification/ownership decisions remain open.
No broad production-complete claim follows from the bounded checks. Automatic
machine shutdown is prohibited by the user's later instruction.

**Execution priority, revised by the author on 2026-10-05:** prove the functionality and
performance of **M3-M8 first**, starting with database semantics. Complete the remaining M0-M2
hardening afterwards. Historical performance-optimization work is complete; its handoffs are
background and evidence, not an active optimization backlog.

Milestone ids are retained for traceability, but their numeric order is no longer the execution
order. Pull forward only the parts of M0-M2 that a feature actually needs, such as record types,
per-record sequences and read visibility. Do not make the complete foundations, recovery or
integrity programs prerequisites for starting M3. Section 5 gives the revised dependency order.
The requirements and final production-grade acceptance criteria remain in force: a functionality
and performance proof does not by itself establish crash durability or complete production readiness.

Goal: turn Axiom from a benchmark-proven point-read engine into a general-purpose, production-grade
embedded key-value engine that relational layers (tables plus secondary indexes plus transactions)
and graph layers (adjacency lists, property lookups, traversals) can sit on.

**Scope extended by the author on 2026-10-19:** Axiom itself provides the relational layer
(tables, secondary indexes, constraints, transactional maintenance) and the graph layer (adjacency,
properties, traversals) on top of the key-value and transaction core, and must demonstrate that it
outclasses the engines used for each of these workload classes. Evaluation is against industry
leaders and academic state of the art, and the claim to prove is a superior RUM (read, update,
memory) trade-off together with superior performance. Only larger-than-memory, on-disk systems are
in scope: the database never fits in RAM. Section 8 defines the evaluation program. Axiom must keep what
makes it worth using: about one data-file probe per Get, about 10.5 routing bits per physical entry,
and its load and point-read throughput.

<!-- Current scope override; historical requirements below remain open. -->
**2026-10-30 progress:** The author accepted the compact transaction-storage and
WAL/catalog-overlap progress point and ended the performance optimization
campaign. The complete [result](../bench/checkpoints/20261030-wal-catalog-overlap/RESULT.md)
records 54,645.88 commits/s (+2.56% over accepted transaction storage), the
compaction-free interval comparison and the observed load, memory, I/O and
final-allocation costs. It is not an all-axis no-regression claim. No further
optimization attempt was queued.

The existing FK/index work then resumed. [Foreign-key correctness qualification](relational_foreign_keys.md)
passed after repairing parent delete/restore within one transaction. This new
fix remains separate from the accepted performance snapshot. Representative FK
throughput, large online-index build rates and the index-heavy matrix remain
unfinished. Membership-acceleration research stays deferred. No commit or push
has been performed.

**2026-10-28 investigation:** The author deferred positive-membership acceleration
research and requested analysis of the relational API cost. The completed
[investigation](relational_api_cost_investigation.md) identifies repeated reads,
strict insertion checks, row materialization and larger encoded records, with
archived production evidence and a paired instrumented correctness fixture.
Performance remediation and native FK qualification remain open; no production
settings changed or recovered throughput is claimed.

The document has seven parts:
1. Rules the executing agent must follow
2. Current state, with file references
3. Requirements
4. Design decisions (recommended choices, to be confirmed in spec documents before coding)
5. Milestones with implementation tasks
6. Testing plan
7. Risks, open questions and appendices
8. Product scope and evaluation program (added 2026-10-19)

---

## 1. Rules for the executing agent (non-negotiable)

These come from the author's standing rules (`CLAUDE.md` in the repo plus the author's hard rules).
Violating them has cost previous sessions.

### Git
- Never run `git remote -v`.
- Do not commit or push unless the author asks.
- The primary checkout `/home/ubuntu/axiom-cpp` stays on `main`. Do feature work on branches in
  separate worktrees.
- Base the work on `main` (2acfe68 at time of writing: v4 payback pacing, the Get record-start fence fix
  and the derived TRLMap fill).
- Never `git reset` or discard work you did not create.

### Serial benchmark lock
- Wrap every build, test run or benchmark in `flock -n /mnt/nvme1/.axiom-benchmark.lock`.
- Never overlap two jobs.
- Run `pgrep` before any timed run.

### Tests
- Never execute the `database_nowal_rotation` test. It may be compiled, but must not be run.
- Any `ctest` invocation that is not restricted with `-R` must pass
  `-E '^(database_nowal_rotation|fuzzer|zstreamtest)$'`. The last two are zstd's own slow fuzzers.

### Hard architectural constraints
- **TRLMap is fixed.** Its representation, resident-memory bounds and transient-memory inflation
  bounds do not change. The implementation may be optimised within those bounds.
- **No new memory that scales with item count.** Per-config, per-cursor or per-range-tombstone bounds
  are fine. Per-key in-memory side structures (bloom filters, per-key sequence caches) are not.
- **No future-capacity reservations and no hidden memory debt.**
- **Stay with the geometric-deepening tier architecture.** Do not invent a new DB architecture, and do
  not substitute tuning for an algorithmic fix.
- **Durable `.trl` witnesses are persistence-only.** Never feed them into the live TRLMap algorithm
  except through the existing replay-at-open path.
- **The block cache stays deferred** until disk saturation is demonstrated. Do not propose it.

### The frozen benchmark harness must keep working, unchanged
- The 5B growth protocol compiles a frozen adapter,
  `/home/ubuntu/axiom-offered-build.20260926.1aGG7Hcx/build/source/axiom/axiom_db.cc`, against the
  candidate's headers.
  - Every `DatabaseConfig` field it assigns and every `Database` method it calls must keep compiling.
  - Before removing or renaming any public member of `Database` or `DatabaseConfig`, grep that file and
    the memory-ledger adapter source.
  - Retired fields stay as ignored stubs; `trlmap_governor_fill_target` is the precedent.
- The run validators and runner scripts parse specific log lines (see Appendix C). Those lines must
  still be emitted under default settings.
- Never change the shared YCSB harness or its measurement path. New workloads go in a new, separate
  harness directory.

### Benchmark protocol
- Performance claims need the 5B growth protocol, using the existing v4 controls (clr6tdyu, vdpeyybi).
  Do not rerun controls automatically.
- New control or baseline runs, ABBA runs or tuning sweeps need the author's approval first.
- Ship or no-ship decisions use uninstrumented builds.
- During any live benchmark, post a progress update every 40-50 s (never more than 60 s apart) with
  phase, operation rates and the comparison to the control.
- Stop a tracked run only via `bench/stop_tracked_ycsb_run.sh`, bound to that exact unit.
- Use only the raw first 2 TiB of `/dev/nvme2n1` for 5B runs. Never discard or format the whole
  device.
- Never delete run directories on `/mnt/nvme1`; they are evidence.

### Reporting
- Measure before proposing a mechanism. State numbers with their baseline.
- Report failures with their output.
- Never claim something is done or verified unless it was.

---

## 2. Current state (main @ efc4eb6 / 2acfe68)

File:line references were taken at efc4eb6. 2acfe68 (derived fill) shifts some lines in
`src/database.cpp`, `src/trl_map.cpp` and `include/trl_map.h` by a few lines, so re-grep before
editing. 2acfe68 also turned `trlmap_governor_fill_target` into an ignored stub: the governor runs
whenever `trlmap_governor_fpr > 0`.

### 2.1 Public API
- `Database::Put(key, key_len, value, value_len)` (`include/database.h:539`).
- `Get` (:545).
- Two `Scan(start_key, start_len, limit, out, error)` overloads (:581, :584), plus `ForceFlush`,
  `BeginShutdown` and `Shutdown`.
- Missing: Delete, DeleteRange, WriteBatch, WriteOptions/sync, snapshots, iterators, reverse or
  bounded scans, MultiGet, column families, transactions, merge operators, compaction filters,
  checkpoints, backups, ingest, and a C API.
- The YCSB adapter returns `kNotImplemented` for Delete (`third_party/YCSB-cpp/axiom/axiom_db.cc:2257`).
- `Put` accepts `key_len == 0`, but key length 0 is the SST padding sentinel. Empty keys are therefore
  silently unreadable today.

### 2.2 Durability: there is no WAL replay
- **Existing functionality versus deferred hardening.** Axiom already has WAL writing, write
  completion and fsync machinery. The missing capability described here is record replay on open,
  together with the explicit recovery guarantees required by DUR. Code review on 2026-10-05
  confirmed that `LoadWALMetadata` calls `WAL::ReadSequenceNumberRange` (header/footer only), and
  startup restores the sequence clock before creating a fresh active memtable set. This is not a
  reason to postpone the M3-M8 functionality proof.
- **Put path.** A global sequence number is assigned at `src/database.cpp:2408` before both the WAL
  write and the memtable choice.
  - Entries up to 232 bytes go to a lock-free ring (`WalRingEnqueue`, :9334).
  - A drainer writes batches without fsync.
  - Group fsync happens every `AXIOM_WAL_FSYNC_MS` (default 5 ms).
  - Put returns once the entry is in the ring and never waits for durability.
  - Any WAL write failure aborts the process (`RequireWalSuccess`, :68-73).
- **WAL format** (`src/wal.cpp`):
  - 8-byte header `first_seq`.
  - Records `[seq u64][varint klen][key][varint vlen][value]`.
  - 16-byte footer `[first_seq][last_seq]`.
  - No checksum, magic, version, record type or batch framing.
- **Nothing ever replays WAL entries.** `include/wal.h:250-252` says so, and `LoadWALMetadata`
  (`database.cpp:9918`) reads only the header and footer. Unflushed memtables (up to the
  `memtable_pipeline_budget_bytes`, which is 608 MiB in the 5B configuration) are lost on crash.
  Leftover WAL files are never cleaned up.
- **Hazard: a WAL file and its memtable set can disagree.**
  - The WAL enqueue happens before the set is chosen, and the rotate marker is enqueued after the old
    set is locked. An entry can therefore land in WAL N but in memtable set N+1, either at rotation or
    on the kFull retry (:2621-2623).
  - WAL N is deleted when set N publishes (:9274-9283).
  - Adding replay without fixing retention would lose such entries.
- **Hazard: the order between memtable sets differs by path.** Get across sets returns the first hit
  from the newest set (:3938-3941). Scan, coalesced flush and fused compaction resolve by sequence
  (`database_scan.cpp:1040`, `compaction.cpp:5583`).

### 2.3 On-disk formats
- **SST page layout.**
  - Pages are 4 KiB; each SST has at most 16384 pages.
  - There is no file header, footer, magic or version.
  - Each page starts with a 2-byte header: a big-endian offset of the first record that starts in the
    page. Continuation-only pages have header 0 and valid bit 0.
- **Records.**
  - Encoded as `[varint klen][key][varint vlen][value]`. Varints are MSB-first 7-bit groups, uint32,
    at most 5 bytes (`varint.h`).
  - Records may span pages and SSTs.
  - `klen == 0` is the padding sentinel.
  - The 4094-byte payload is hard-coded in many readers and writers (Appendix B).
- **Records carry no sequence number, type or checksum** ("disk records carry no per-key seq",
  `bucket_id_allocator.cpp:271`). Run recency is the run marker's max sequence.
- **One version per key per run is assumed.**
  - Flush and compaction keep only the newest version (`flush_range_writer.cpp:281-296`,
    `compaction.cpp:6253-6260`).
  - The separator builder rejects equal consecutive keys at a page start
    (`flush_range_writer.cpp:321`, `flush.cpp:693-696`).
  - Get takes the first match in a page.
- **Run metadata.**
  - `.rmeta`: magic `AXRMETA1`, version 3, FNV-1a 64 checksum, written atomically
    (`bucket_metadata.cpp:141-498`).
  - `.rmanifest` / `.rfrag-N` for progressive outputs.
  - Legacy `.bmeta` / `.csmeta` / `.vpmeta`.
  - Markers `bucket-<id>-<min_seq>-<max_seq>.marker`.
  - `.l0gen`, `.rbind`, `layout.meta`, `trlmap_layout.log`.
  - There is no single MANIFEST: the live set is reconstructed by scanning markers.
- **Checksums today:**
  - Checksummed: `.rmeta`, `.rmanifest`, `.rbind`, `trlmap_layout.log`, the pool superblock and
    catalog.
  - Not checksummed: SST pages, WAL, `.trl`, markers, `.l0gen`, `layout.meta`, and the legacy
    triplet.
- **Run ids** are `uint16` and are recycled per tier slot. `bucket_reader_refs_` is an array of
  `1<<16` atomics (`database.h:1824`).

### 2.4 Read paths
- **Get** (`database.cpp:3802-4863`).
  - Memtables come first.
  - Then the TRLMap routes on `XXH3_64(full key)` (`trl_map.cpp:7878`).
  - Candidates are resolved through redirects, ordered newest first by run max sequence, and leased.
    Each lease does one fence lookup plus a page walk. The first hit wins.
  - Without an authoritative map, Get falls back to the full recency order.
  - **Several conditions call `std::abort()`:** unresolved candidates (4383-4387), missing metadata
    (4429-4433) and a leased-run read failure (4811-4818).
- **Scan** (`src/database_scan.cpp`).
  - Forward only, from `start` up to `limit` records. There is no end key, prefix or reverse.
  - It leases every published run and seeks each run's fence in memory, then issues one io_uring
    "wave" reading the first page group of every run. A cold scan therefore costs at least R reads for
    R runs.
  - A heap merge orders by key; duplicates are resolved by recency.
  - Scan is not point-in-time: records published during a scan are visible.
  - Read failures return `io_error`; they do not abort.
- **Leases** last only for the duration of one Get or Scan. Compaction **waits** for
  `bucket_reader_refs_` to drain before unlinking inputs (`database.cpp:7530`, `:7712`).
- **TRLMap** is a hash-based, unordered maplet from key hash to run id. It has no range capability.
  It is replayed from `.trl` witnesses at open. The comment at `include/database.h:495-497`
  ("cold TRLMap until multi-level replay exists") is stale; so is `trl_map.h:273-274`.

### 2.5 Operations
- **Configuration.**
  - 53 `DatabaseConfig` fields (`include/database.h:71-525`).
  - 80 distinct `AXIOM_*` environment variables. Some are engine policy (Appendix D), some pacing,
    I/O, tracing, test fault injection or CLI-only.
  - The validated 5B configuration needs about ten of them set.
  - `AXIOM_SCAN_MERGE_ADMISSION` is dead.
  - The YCSB adapter's defaults differ from the engine's: `size_tiered`, flush threads and compaction
    threads.
- **Logging.**
  - About 543 unconditional `std::cerr` sites with bracket tags. The 5B run log is about 51 MB.
  - There is no log-level framework. The only gates are `verbose_tiering` and `AXIOM_*_TRACE`.
- **Stats.** Many getters (`GetReadStats`, `GetScanStats`, memtable, page cache, storage, WAL, stall
  and TRLMap memory breakdowns) exist, but there is no stable metrics API or property interface.
- **Platform.** Linux only: io_uring and liburcu are required. C++17, GCC 15.2,
  `-O3 -march=native`. Storage backends are Directory, PrewrittenFile and RawDevice. The storage shim
  has **no `link()`**, so hard links are not available.

### 2.6 Tests
- 145 CTest tests. Each file defines its own `Require`/`CHECK`; white-box access uses
  `friend struct *TestPeer`.
- Crash tests fork, set an `AXIOM_CRASH_*` variable, and the child `_exit(87)`s at the injection
  point. I/O fault injection is via `AXIOM_INJECT_IO_*`.
- `std::map` model tests exist (e.g. `test_database_scan.cpp:266`).
- There are no fuzzers.
- Sanitizers are not wired into CMake; there are manual asan and tsan build directories and a
  `tests/tsan.supp`.
- `young_run_fold` fails on main (also at 8fa00cd and 0fec5e4). `rolling_sizing` is flaky under
  `ctest -j4` but passes alone.
- Nine test sources are not built: `adaptive_memtable_budget`, `adaptive_memtable_pipeline`,
  `packed_field_io`, `packed_stream_append`, `published_route_provenance`, `route_scratch_layout`,
  `scratch_prewrite`, `trl_producer_prepare` and `widen_run_order`.

---

## 3. Requirements

Every requirement has an id and acceptance criteria. "Model" means the randomized reference model of
section 6.2.

### 3.1 Durability and recovery (DUR)
- **DUR-1 WAL replay.** On open, every write acknowledged before a crash is recovered, subject to its
  sync mode (DUR-2).
  - Acceptance: kill tests and power-loss emulation (section 6.3) never lose a `sync=true` write.
    For `sync=false`, the recovered state equals the model state at some sequence between the last
    synced sequence and the last acknowledged sequence, and contains no partial batches.
- **DUR-2 Sync modes.**
  - `WriteOptions::sync = true` returns only after the write's WAL bytes are durable.
  - `sync = false` keeps today's group-commit behaviour, with the loss window documented in
    milliseconds.
  - `disable_wal` stays available, for benchmarks and bulk loads.
- **DUR-3 WAL retention by sequence.** A WAL file is deleted only when every sequence number in it is
  contained in published, durable runs. This fixes the hazard in section 2.2.
- **DUR-4 Torn and corrupt WAL handling.**
  - A checksum failure at the tail of the newest WAL is a torn write: truncate it there and continue.
  - Corruption elsewhere fails the open with `Corruption`, unless the option
    `wal_recovery_mode = kSkipAnyCorruptedRecords` is set.
- **DUR-5 Bounded recovery time.** Measure open time against data size and WAL size. Target: replay
  at least 500 MB/s of WAL on the 5B device. Report TRL replay time for a 5B database.
- **DUR-6 Leftover cleanup.** Leftover WAL, tmp and orphan files are reclaimed at open. Orphan runs
  already are; WAL files are not.

### 3.2 Integrity and formats (INT)
- **INT-1 Page checksums.** Every new SST page carries a checksum, verified on every read (Get, Scan,
  iterator, compaction).
  - A mismatch returns `Corruption` and never wrong data.
  - Option `verify_checksums` (default true) controls it; `paranoid_checks` adds metadata
    cross-checks.
- **INT-2 WAL checksums.** Every WAL record or batch frame carries a checksum (DUR-4).
- **INT-3 Format versioning.**
  - Each run records its format version in `.rmeta` (v4).
  - A DB-level `IDENTITY` (UUID) file and a `FORMAT` file record the minimum and current format.
  - Readers handle mixed old (v1) and new runs in one database.
  - A database created by main@2acfe68 (format v1) opens, reads, writes and compacts correctly.
- **INT-4 Checksum the remaining metadata.** `.trl`: enable the zstd content checksum or add a
  trailer. `layout.meta`, markers and `.l0gen` also get checksums, or are subsumed into checksummed
  files.
- **INT-5 Offline verify tool.** Checks every page and metadata checksum, run key order, fence
  consistency and TRL coverage.
- **INT-6 Empty keys.** Either support empty user keys (the recommended record format in section 4.1
  makes this free) or reject them with `InvalidArgument`. Never accept and lose them.

### 3.3 Write API (WR)
- **WR-1 `Delete(key)`** writes a point tombstone. Get then returns NotFound, and scans and iterators
  skip the key.
- **WR-2 `DeleteRange(begin, end)`** writes a range tombstone covering `[begin, end)` for all older
  data.
  - Required uses: DROP TABLE, dropping an index, TTL sweeps, `DropColumnFamily`.
  - Memory cost must be proportional to the number of live range tombstones, never to the number of
    keys.
- **WR-3 `SingleDelete(key)`** (optional, low priority) for keys written exactly once, as secondary
  index entries are. It allows earlier tombstone dropping.
- **WR-4 `WriteBatch`.** An ordered set of Put, Delete, DeleteRange and Merge operations applied
  atomically: all or nothing, both after a crash and as seen by concurrent readers.
  - A batch occupies one contiguous sequence range and one WAL frame.
  - Batches can be iterated, serialized and deserialized (needed by transactions and replication
    layers).
- **WR-5 `Merge(key, operand)`** with a user-supplied associative `MergeOperator`, resolved at read
  time and in compaction. Counters and append-lists are the typical uses.
- **WR-6 Write stalls are observable** (property) and bounded (no unbounded blocking without a
  timeout option `no_slowdown`).

### 3.4 Read API (RD)
- **RD-1 Snapshots.** `GetSnapshot()` / `ReleaseSnapshot()`. A snapshot is a sequence number.
  - All reads through `ReadOptions::snapshot` see exactly the state as of that sequence.
  - Implicit reads use the latest visible sequence, which is consistent and never shows a partial
    batch.
- **RD-2 Iterators.**
  - Operations: `Seek`, `SeekForPrev`, `SeekToFirst`, `SeekToLast`, `Next`, `Prev`, `Valid`, `key`,
    `value`, `status`.
  - `ReadOptions` adds `iterate_lower_bound`, `iterate_upper_bound`, `prefix_same_as_start` and
    `snapshot`.
  - An iterator is a consistent point-in-time view for its whole lifetime.
- **RD-3 Long-lived iterators and snapshots never block compaction or flush.**
  - Today compaction waits for reader leases. That must change to deferred file deletion (section
    4.5).
  - Space amplification from pinned files must be reported as a property.
- **RD-4 `MultiGet(keys[], values[], statuses[])`.** Batched routing lookups plus batched page reads
  through io_uring. Results must equal individual Gets at the same snapshot.
- **RD-5 Get returns the record's sequence when asked** (`GetWithSeq`). Transactions need this.
- **RD-6 Point-read cost does not regress.** Probes per Get stay at about 1.01, and pages per Get stay
  within the run-to-run spread on the 5B protocol, with no snapshots live.

### 3.5 Multi-version semantics (MV)
- **MV-1** Every record (memtable, WAL and SST) carries a sequence number and type (section 4.1).
- **MV-2** Compaction keeps, for each user key, the newest version plus the newest version visible to
  each live snapshot, subject to the tombstone reclamation rules below. It drops the rest.
- **MV-3** Point tombstones propagate through flush and intermediate compactions while they are
  needed to suppress older values. They may be dropped only when no older version outside the
  compaction inputs can become visible and no live snapshot needs the tombstone or the covered
  versions.
  - **Author requirement, 2026-10-05:** when a bottom compaction covers all older versions of a key,
    the winning record is a tombstone, and no live snapshot needs the history, the output must omit
    both the tombstone and all covered values. Deleted keys must not occupy the compacted bottom
    indefinitely. This is required reclamation, not an optional optimization.
  - Reaching the bottom alone is insufficient for a partial or rolling compaction: an older version
    in another overlapping live run still requires the tombstone. A proven absence of older versions
    outside the inputs can also permit earlier removal.
  - Emit no output TRLMap route or durable witness entry on behalf of a fully removed key. Retire
    the obsolete input routes through the normal compaction publication protocol. Reclaim input
    files when their reader references permit it; pinned files are reported separately.
  - A later Put can recreate the key and must survive compaction. Once snapshots needing deleted
    history are released, a subsequent eligible compaction must reclaim that history.
- **MV-4** Range tombstones are dropped under the same rule, applied per fragment.
- **MV-5** Routing memory per physical entry stays at v4's level when no snapshots are live (within
  0.05 bits per entry on the 5B protocol).

### 3.6 Column families (CF)
- **CF-1** `CreateColumnFamily(name, options)`, `DropColumnFamily`, `ListColumnFamilies`, and
  handles on every read and write API.
- **CF-2** A `WriteBatch` can span column families and is atomic.
- **CF-3** Dropping a column family reclaims its space without a full rewrite (range tombstone plus
  whole-run deletion when a run is fully covered).
- **CF-4** Column family names and ids persist across reopen. Unknown ids fail open with a clear
  error.

### 3.7 Transactions (TX)
- **TX-1 Optimistic transactions.**
  - `BeginTransaction(write_options, txn_options)`; within it `Put`, `Delete`, `Merge`, `Get`,
    `GetForUpdate` and iterators that read through the transaction's own writes.
  - `Commit` validates that no key in the write set (and, in serializable mode, the read set) was
    written after the transaction's snapshot sequence. Otherwise it returns `Busy`.
- **TX-2 Pessimistic transactions.**
  - Point locks taken on write and on `GetForUpdate`, with a lock timeout and deadlock detection.
  - Commit writes one `WriteBatch`.
- **TX-3 Isolation.** Snapshot isolation by default; optional serializable (optimistic read-set
  validation).
- **TX-4 Durability of commit** follows `WriteOptions::sync`. A transaction's writes are invisible
  until commit, and recovery never exposes partial commits.
- **TX-5 Savepoints** (`SetSavePoint`, `RollbackToSavePoint`) and `Rollback`.

### 3.8 Compaction-time hooks (HK)
- **HK-1 `CompactionFilter`.** Called for each winning record during compaction; returns keep,
  remove or change-value. Removal at a non-bottom merge must emit a tombstone so that older versions
  cannot resurface (documented semantics).
- **HK-2 TTL support**, built on HK-1 plus read-time expiry for a value-encoded timestamp.
- **HK-3 Manual compaction.** `CompactRange(begin, end)` for operators and for testing.

### 3.9 Bulk and backup operations (OPS)
- **OPS-1 `SstFileWriter`** builds Axiom-format run files offline, sorted, with tombstones allowed,
  including the `.trl` witness and metadata.
- **OPS-2 `IngestExternalFile`** registers such files atomically as the newest data.
  - All ingested records receive one global sequence number.
  - Overlapping memtables are flushed first.
  - Routing entries come from the witness.
- **OPS-3 `Checkpoint`** produces a consistent, openable copy of the database in another directory or
  backend while writes continue.
- **OPS-4 Backup engine.** Incremental backups that share immutable run files across backups; restore
  and verify.
- **OPS-5 Options persistence.** The options used at open are written to an `OPTIONS-<n>` file.
  Reopen with incompatible options fails clearly.

### 3.10 Operability (OP)
- **OP-1 Production defaults.** A public `axiom::Options` whose defaults are the validated 5B
  configuration (Appendix D), plus a single memory-budget knob that derives the memtable and pipeline
  budgets.
  - Engine-policy environment variables become option fields.
  - Trace and fault-injection variables move under an `AXIOM_DEBUG_` / `AXIOM_TEST_` prefix.
  - Dead variables are deleted.
  - Benchmark env overrides keep working (Appendix D).
- **OP-2 Logging.** A `Logger` interface with levels ERROR, WARN, INFO, DEBUG and TRACE, and a
  default sink that writes a `LOG` file in the data directory, with rotation (stderr is optional).
  - Default level INFO keeps total log volume under about 1 MB per hour at steady state.
  - Every line parsed by the frozen harness (Appendix C) is still emitted at default level.
- **OP-3 Metrics.**
  - A `Statistics` object with tickers and histograms: get, put and scan latency; probes per Get;
    false-positive probes; pages read; bytes written by flush and compaction; stall time; WAL syncs.
  - `GetProperty("axiom.<name>")` for state: runs per tier, memtable bytes, routing bits per entry,
    pinned-file bytes, background error, and others.
  - An optional Prometheus text exporter, as a separate small library or tool.
- **OP-4 Error handling.**
  - No `std::abort()` on any data-path error reachable from user input, I/O errors or on-disk
    corruption.
  - Errors return a `Status`. A background error (failed flush or compaction, WAL write failure)
    moves the database into a read-only error state, reported through a property and on every
    write, recoverable by `Resume()` where safe.
  - Internal invariant violations become `Corruption` and the error state. An opt-in
    `abort_on_invariant_violation` (default off in Release, on in tests) preserves today's crash
    diagnostics.
  - Never convert an abort into a wrong answer: the replacement is always an error, never NotFound.
- **OP-5 Multiple Database instances per process,** with no process-global mutable state.
  Thread-local buffers are fine. Audit statics.
- **OP-6 Graceful shutdown** with in-flight background work, and a `CancelAllBackgroundWork(wait)`
  call.

### 3.11 API and compatibility (API)
- **API-1 Public headers** under `include/axiom/`: `db.h`, `options.h`, `status.h`, `slice.h`,
  `iterator.h`, `write_batch.h`, `snapshot.h`, `transaction.h`, `merge_operator.h`,
  `compaction_filter.h`, `sst_file_writer.h`, `checkpoint.h`, `statistics.h`.
  - Pimpl over the existing internal `Database`. No engine internals in public headers.
- **API-2 C API** (`include/axiom/c.h`) covering API-1, so other languages can bind.
- **API-3 RocksDB C-API compatibility shim** (subset), built as a separate library. Many language
  bindings (rust-rocksdb, grocksdb, Python wrappers) sit on the RocksDB C API, so this is the cheapest
  path to existing relational and graph layers. Scope it to the functions those bindings' test suites
  need (section 5, M8).
- **API-4 Compatibility policy.**
  - Public API semantic versioning.
  - The on-disk format is forward-readable across minor versions.
  - A downgrade path is documented, or explicitly not supported.
- **API-5 Tools.**
  - `axiom-tool` with subcommands `get`, `put`, `scan`, `dump-run`, `verify`, `checkpoint`,
    `backup`, `restore`, `properties`, `repair-wal`.
  - An `sst_dump` equivalent.

### 3.12 Workloads that must perform (WL)
- **WL-1 Graph.** Adjacency-list traversal: many short prefix scans of 10-100 items after a seek, plus
  vertex and property point lookups.
  - Measured with a LinkBench-style driver in a new harness.
  - Per-run seek cost must be characterised. A short-scan improvement plan follows if Axiom loses to
    RocksDB on equal memory.
- **WL-2 Relational.** Table-plus-index encoding with transactions.
  - Measured with a TPC-C-style driver (New-Order, Payment, Order-Status, Delivery, Stock-Level) over
    the transaction API.
- **WL-3 Delete-heavy and queue workloads.** Insert, then delete in FIFO order. Measures tombstone
  scan overhead and space reclamation.
- **WL-4 Snapshot-pinned churn.** A long-lived snapshot during a 5B-scale update phase. Measures
  space amplification, routing bits per physical entry and Get cost.

### 3.13 Relational layer (REL)
Axiom provides an embedded relational storage layer: schema, encoding, indexes and access paths.
SQL parsing, planning and optimisation are not part of it; a SQL front end may sit on it later.
- **REL-1 Tables and encoding.** Tables with typed columns and a primary key, stored as ordered keys
  through the reference encodings library (order-preserving, including NULLs and composite keys).
  - Acceptance: round-trip and ordering tests for every column type and composite key.
- **REL-2 Secondary indexes.** Unique and non-unique, single and composite, and covering (included
  columns). Every index entry is maintained atomically with its base row, in the same transaction or
  WriteBatch.
  - Acceptance: randomized model test. After any sequence of inserts, updates and deletes (committed
    and rolled back), every index equals the one rebuilt from the base table, and a unique violation
    returns a Status, never a duplicate.
- **REL-3 Access paths.** Primary-key point and range reads; index point and range reads, with and
  without covering; batched index-to-row lookups through MultiGet.
- **REL-4 Constraints and online DDL.** Primary and unique enforcement; create and drop index while
  writes continue (backfill plus a consistent cutover).
- **REL-5 Transactions.** REL-1 to REL-4 inside TX-1/TX-2 with snapshot and serializable isolation,
  and durable commit through TX-4.

Implementation update, 2026-10-28: the optional `axiom_relational` library on
`feat/relational-layer-20261027` implements REL-1 through REL-5. See the
[design](relational_layer.md) and [qualification/results](relational_layer_results.md)
for the selected release/sanitizer gates, PostgreSQL/SQLite semantic checks and
full-scale order-workload comparison. The new API's measured throughput is
23.70% below the previous hand-maintained Axiom workload. Large online-index
build rates were measured on 2026-10-31..11-03
(`bench/checkpoints/20261031-index-build/RESULT.md`). The separate index-heavy
read series was deferred by the author on 2026-11-03 (saved design in
`docs/production/ACTIVE.md`); it and final performance acceptance remain open, so
this does not mark the full M9 release gate complete.

The subsequent [MyRocks and bounded PostgreSQL comparison](relational_myrocks_comparison.md)
completed on 2026-10-28 with the validated Axiom configuration preserved.
Axiom/MyRocks/PostgreSQL at a 6 GiB total cap measured 47,532/15,448/20,732
commits/s; their whole-service lifecycle peaks were 5.48/18.25/6.00 GiB.
The report preserves per-operation latency losses, Axiom's throughput dips and
64-second reopen, and the user-interrupted 9 GiB PostgreSQL point. These are
fixed-profile observations, not completion of saturation or release acceptance.

The [same-version MariaDB/InnoDB extension](relational_innodb_comparison.md)
also passed its complete lifecycle: 10,050.69 commits/s, 1.541 GiB mean measured
service memory and 2.127 GiB lifecycle peak. It wins observed memory and
StockLevel p99 among the four resource points; Axiom leads aggregate throughput.
This comparison does not establish universal dominance or saturation.

### 3.14 Graph layer (GR)
Axiom provides an embedded graph storage layer with a traversal API. A graph query language (Cypher
or GQL) is not part of it for now.
- **GR-1 Model.** Vertices and edges with labels and properties. Adjacency is stored as ordered keys
  (vertex, label, direction, neighbour) with edge properties inline or by reference; both directions
  of an edge are maintained atomically.
- **GR-2 Traversal API.** Neighbours by label, direction and property filter with limit and order;
  k-hop expansion; batched multi-source expansion (prefix scans plus MultiGet); a BFS shortest-path
  helper. Results stream through iterators.
- **GR-3 Updates.** Transactional vertex and edge insert and removal, including removal of incident
  edges, and maintained per-(vertex, label) degree counts.
  - Acceptance: randomized model test against an in-memory reference graph; LinkBench and LDBC SNB
    Interactive drivers (section 8).

---

## 4. Design decisions (recommended; finalize in spec docs before coding)

Each decision gets its own short spec in `docs/` that the author reviews before the corresponding
implementation starts. Write these incrementally with the feature that needs them; completing all
six is not an M0 gate on starting semantics work. Specs to write: `docs/format_v2.md`,
`docs/wal_v2.md`, `docs/mvcc.md`, `docs/column_families.md`, `docs/transactions.md` and
`docs/error_model.md`. Start with the record/type and visibility decisions needed by M3. The full
WAL recovery spec follows with deferred M1; define error behavior with the APIs that need it and
complete the error-model spec for M7.

### 4.1 Record format v2: sequence and type in every record

The new SST record encoding applies to runs with format_version 2:

```
[varint64 ilen][user_key bytes][varint64 tag][varint32 vlen][value bytes]
  ilen = user_key_len + 1          -> never 0, so the klen==0 padding sentinel still works,
                                      and empty user keys become representable (INT-6)
  tag  = ((seq - run_base_seq) << 3) | type
  type: 1 Put, 2 Delete, 3 SingleDelete, 4 Merge, 5..7 reserved
  run_base_seq = minimum seq in the run, stored in .rmeta v4
```

- **Why delta varints instead of RocksDB's fixed 8-byte trailer.**
  - Records average about 170 B in the 5B workload, so 8 B per record is about 5% more device bytes
    on every flush and compaction.
  - A delta tag is 1-3 bytes in practice.
  - When no snapshot is live, compaction may zero the delta for the oldest versions. RocksDB does the
    same at the bottommost level, and here it keeps tags at 1 byte.
  - Measure the actual size increase on the 5B load before accepting it.
- **Ordering inside a run:** user key ascending, then seq descending. All versions of one user key are
  contiguous: a version group.
- **Version groups spanning pages.** Use bit 15 of the 2-byte page header ("continues group"). The
  header offset is at most 4095, so 4 high bits are free.
  - The fence search picks the rightmost page whose first user key is at most the lookup key.
  - If that page's first user key equals the lookup key and the continue bit is set, step back to the
    previous valid page to reach the group's newest version.
  - This only happens when multi-version groups exist (snapshots live), so the common path is
    unchanged.
  - Separators may then be equal on pages with the continue bit. Relax the equality check in the
    separator builders for v2 only.
- **TRLMap is unchanged.**
  - Routes keep hashing the **user key** (XXH3 of the user key bytes, exactly as today) and map to the
    run.
  - Flush and compaction emit one route per distinct user key per run, not per version. Routing
    memory therefore does not grow with versions inside a run.
  - Tombstones are routed like Puts, so Get finds the newest record, which may be a tombstone.
- **Readers dispatch on the run's format version.**
  - v1 runs: every record is a Put with sequence equal to the run marker's max_seq. This is exactly
    today's semantics.
  - All four decoders change: `sorted_run_reader.cpp` `Next`/`NextView` (:632-788), the Get page
    walker (`database.cpp` ~4500-4760), the Scan decoder (`database_scan.cpp:291-360`), and the
    compaction raw-copy fast path (`compaction.cpp:5726-5752`).
- **Memtable.** `MemtableSlot` is exactly 32 bytes with no spare byte (`memtable.h:62-89`). Pack the
  type into the top 8 bits of the 64-bit sequence field, as RocksDB does (`seq << 8 | type`, giving
  56-bit sequences). Then update `Memtable::Put` overwrite (`memtable.cpp:367-395`),
  `Get`/`GetWithSeq` (:400-484) and `SnapshotSorted` (:486-512).
- **Sequence ordering fix (prerequisite for snapshots).** Make every path, including Get across
  memtable sets, resolve by sequence rather than by set order. Alternatively, assign sequences after
  the set is chosen, under the set's admission. Close the hazard in section 2.2 and add a test that
  races writers across rotation.

### 4.2 WAL v2

- **Frame:** `[u32 crc32c][u32 len][u8 frame_type][u64 first_seq][u32 count][payload]`, where the
  payload is a serialized WriteBatch (WR-4) of typed records. A single Put is a batch of 1.
- **File header:** magic `AXWAL002`, format version, DB `IDENTITY`, `first_seq`, plus a checksum.
  The O_DIRECT block-0 reservation (`wal.cpp:309-347`) is kept. The footer is kept as an
  optimisation; replay must not depend on it.
- **Ring cells** (`WalRingCell`, 256 B, `database.h:1655-1664`) carry one frame fragment. Frames
  larger than one cell either use the existing synchronous `wal_->Append` path or a chained-cell
  scheme. Measure both against the current Put path.
- **Replay** runs at open after run metadata and TRLMap replay and before the active set is created
  (`database.cpp` constructor ~1064-1111).
  - Read WAL files in `first_seq` order and apply frames whose sequences are greater than the
    flushed watermark (the maximum sequence covered by durable runs) into fresh memtables.
  - Stop at a torn tail (DUR-4).
  - Then flush or keep the memtables, as an option (`flush_after_recovery`, default true for
    simplicity).
- **Retention:** keep a durable flushed-sequence watermark (in `.rmeta` v4 per run, plus a
  `FLUSHED_SEQ` record written atomically on publish). Delete a WAL file only when its `last_seq` is
  at most the watermark (DUR-3).
- **Sync writes:** a writer with `sync=true` enqueues its frame, then waits on a condition keyed by
  sequence until the sync worker's durable watermark passes its last sequence. The sync worker
  already exists (`database.cpp:9496-9599`); add a durable-sequence publication and wakeups.
- **Errors:** a WAL write failure sets the background error and returns `IOError` to waiting
  writers, instead of aborting (OP-4).

### 4.3 Visibility and atomic batches

- A batch owns a contiguous sequence range and becomes visible atomically. Its acknowledgement
  follows publication of every operation. Reads and version reclamation must agree on that boundary.
- **Rejected prototype, 2026-10-05:** a global completed prefix made every ordinary Put/Delete wait
  for unrelated unfinished writers. Completion scanned a mutex-protected registry and broadcast a
  shared condition variable. The measured load regression and removal are recorded in
  `bench/checkpoints/20261005-semantics-visibility/DECISION.md` and
  `bench/checkpoints/20261005-point-writes/DECISION.md`. Do not restore that barrier.
- The corrected point-write path clears only its own reservation after memtable publication.
  Reclamation scans reservations when deciding which tombstones are safe to discard. This provides
  delayed-writer coverage; it does not yet implement batch publication or snapshots.
- Settle and test a replacement batch-publication design before exposing `Database::Write`.
  Preserve independent point-write acknowledgement, bounded memory and the existing TRLMap.
  Show the ordering against concurrent conflicting writes, readers, rotation and reclamation;
  a batch-in-progress flag alone is not that proof. Retain the ordinary point-read fast path when
  no batch requires visibility checks. Measure the resulting design with the existing controls.

### 4.4 Range tombstones

- **Memtable.** Each memtable set has a small fragmented list of range tombstones.
- **On disk.** Each run gets a range-tombstone block in a sidecar `bucket-<id>.rdel` file (checksummed,
  written atomically with `.rmeta`), loaded at open. Memory is proportional to the number of live
  fragments.
- **In memory,** maintain a global **range-tombstone index**: fragmented intervals with their max
  sequence, across memtables and runs.
  - Get: after finding a record at sequence `s` in a run (or memtable), check whether any range
    tombstone with `s < tomb_seq <= read_seq` covers the key. If one does, the result is NotFound.
  - This step is needed because the TRLMap routes keys, not ranges: a newer run's range tombstone
    produces no route for the keys it covers.
  - When no range tombstones exist, the check is a single empty test.
- **Iterators and Scan** merge range tombstones into the iteration and skip covered keys.
- **Compaction** drops covered keys and drops tombstones at the bottom (MV-4). A run whose whole key
  range is covered by a newer tombstone, with no snapshot in between, is deleted as a file without
  rewriting. This is the fast path for `DropColumnFamily` and DROP TABLE.

### 4.5 Long-lived readers: decouple run files from run ids

- **Problem.** Run ids are a small `uint16` space recycled per tier slot. Compaction waits for
  `bucket_reader_refs_` to drain. A long-lived iterator or checkpoint would hold a run id and stall
  the tier, or block compaction.
- **Design.** Introduce a 64-bit monotonic **file number** per physical run, separate from the routing
  id.
  - Routing (the TRLMap) keeps using run ids.
  - Readers pin a ref-counted **Version** object: the set of live physical runs with their metadata
    `shared_ptr`s. This is the same idea as RocksDB's SuperVersion.
  - Compaction commits a new Version, recycles the routing ids immediately, and moves the obsolete
    physical files to an obsolete list. Files are unlinked when the last Version referencing them is
    released.
  - Files are named by file number, so a recycled run id never collides with a pinned obsolete file.
    This needs a naming migration: old names stay readable, new runs use the new scheme.
- **Memory** is bounded by the number of pinned runs, not by keys.
- **The fd cache** (keyed by `fd_cache_incarnation` and sst id, `bucket_metadata.h:524-532`) moves to
  file-number keys.
- **Get keeps using short leases** on the current Version. The snapshot read path is unchanged except
  for applying `read_seq`.

### 4.6 Column families: key-prefix model

- **Recommendation:** each column family is a 1-5 byte varint id prefixed to the user key internally.
  All column families share one LSM, one TRLMap, one WAL and one sequence space.
- **Pros:**
  - Cross-family atomic batches are free (CF-2).
  - No new per-family structures (TRLMap constraint).
  - Fits the monolithic `Database`.
  - Dropping a family is a range tombstone plus whole-run deletion (CF-3).
- **Cons:** column families share tiering and compaction policy; per-family options are limited to
  read-side and merge or filter hooks. Document this.
- **Alternative** (later, needs author approval): a separate `Database` instance per family sharing
  the WAL, sequence and allocator. It needs run-id space and memory-budget partitioning; not
  recommended now.
- The family registry (name to id, options) is persisted in a checksummed `CFREGISTRY` file updated
  atomically.

### 4.7 Transactions

- **Optimistic.** The transaction holds a snapshot sequence and buffers writes in a `WriteBatch` with
  an index for read-your-own-writes.
  - Commit takes a short commit lock (or per-key striped validation locks), validates each written
    key's latest sequence (via RD-5) against the snapshot, writes the batch, and releases.
  - Serializable mode also validates the read set.
- **Pessimistic.** A striped hash lock manager over (column family, key) hashes with timeouts and
  wait-for-graph deadlock detection. Lock memory is bounded by live locks, which is per-transaction,
  not per-item.
- **Read-your-own-writes iterator:** a merge of the transaction's write-batch index with a database
  iterator at the snapshot.
- Two-phase commit and XA: out of scope for v1. Keep the WAL frame type reserved.

### 4.8 Merge operator and compaction filter

- **Merge operands** are records of type Merge. Get collects operands newest first across memtables
  and candidate runs (TRLMap candidates are already in recency order) until it reaches a Put,
  Delete or the end, then applies `FullMerge`.
- **Compaction** applies `PartialMerge` and `FullMerge` when the base value is in the merge, or at the
  bottom.
- **The compaction filter** is invoked in the merge emit loop (`compaction.cpp` winner and emit block,
  :5573-5752) for each winning record. Its decision interacts with MV-2 and MV-3: a filter never
  removes a version a live snapshot needs.

### 4.9 Ingest, checkpoint and backup

- **Ingest.** `SstFileWriter` writes v2 runs (one version per key), plus `.rmeta` v4, `.trl` witness
  and `.rdel`, into a staging location.
  - `IngestExternalFile` validates the files and assigns one global sequence (stored in `.rmeta` as
    `global_seq`, with every tag delta 0).
  - It flushes overlapping memtables, claims an L0 slot, inserts routes from the witness, and publishes
    atomically (marker plus metadata).
  - Placing ingested files at the deepest non-overlapping tier is a later optimisation.
- **Checkpoint.** Pin a Version (section 4.5), copy the WAL tail, and copy live run files plus metadata
  (`layout.meta`, `trlmap_layout.log`, registries).
  - The Directory backend can use hard links: add `link` to the storage shim for Directory only.
  - Pool and raw backends copy.
  - Output is always a Directory-backend database, unless a pool target is given.
- **Backup engine.** Content-addressed by (DB identity, file number, checksum); incremental; with
  restore and verify.

### 4.10 Error model

- Introduce `axiom::Status` with codes: OK, NotFound, Corruption, IOError, InvalidArgument, Busy,
  TimedOut, Aborted, Incomplete, ShutdownInProgress, NotSupported. Internals may keep
  `std::error_code` and convert at the API boundary.
- **Inventory every `std::abort()` and FATAL path** (`grep -n "abort()\|FATAL" src include`) and
  classify each one:
  - (a) reachable from I/O or corruption: return an error and enter the background error state;
  - (b) a true internal invariant: return `Corruption`, enter the error state, and abort only if
    `abort_on_invariant_violation` is set;
  - (c) test-only.
- Known sites: Get (database.cpp 4383-4387, 4429-4433, 4811-4818); `RequireWalSuccess` (68-73);
  compaction undersized geometry (`compaction.cpp` ~7966-7975). There are many more in compaction and
  the TRLMap.

### 4.11 Configuration consolidation

- **Public `axiom::Options`:**
  - `DBOptions`: memory budget, threads, WAL, storage backend and path, logging, statistics, error
    policy.
  - `ColumnFamilyOptions`: merge operator, compaction filter, prefix extractor, TTL.
  - `ReadOptions` and `WriteOptions`.
- These map onto the internal `DatabaseConfig`. **Do not change `DatabaseConfig` defaults** in the
  first pass: internal tests depend on them. Production defaults live in `axiom::Options`.
- **Environment variables:**
  - Engine-policy variables (Appendix D) become `DatabaseConfig` fields whose defaults keep the
    current internal behaviour. `axiom::Options` sets them to production values, and the variable,
    if set, still overrides (the frozen benchmark harness relies on this).
  - Trace and fault-injection variables are renamed to `AXIOM_DEBUG_*` / `AXIOM_TEST_*`, keeping the
    old names as aliases for one release.
  - The dead `AXIOM_SCAN_MERGE_ADMISSION` is removed.

---

## 5. Milestones and implementation tasks

### Active execution order: functionality and performance first

The author revised the priority on 2026-10-05: **M3 -> M4 -> M5 -> M6 -> M7 -> M8**, followed by
the remaining **M0-M2** work. Bring the M8 workload harness forward incrementally so each feature
has a functional test and a representative performance measurement when it lands. Do not wait
until the end of M8 to find out whether the new semantics perform adequately.

| Stage | Functionality to establish | Evidence |
|---|---|---|
| M3 | Point/range deletes and atomic batches | Model comparisons through flush, compaction and clean reopen; concurrent batch visibility; delete/batch workloads |
| M4 | Snapshots, bounded forward/reverse iterators, MultiGet and GetWithSeq | Snapshot model, reader/compaction lifetime tests, short scans, batched reads and snapshot-pinned churn |
| M5 | Persistent column families and atomic cross-family batches | Isolation, registry/clean-reopen tests, drop and reclamation workloads |
| M6 | Transactions, merge operators, filters, TTL and manual compaction | Conflict/isolation tests, read-your-own-writes, relational and graph workloads |
| M7 | Ingest, checkpoints, backups, options, metrics and operational APIs | Functional round trips, consistent checkpoint/restore reads, observable state and applicable error tests |
| M8 | C API, binding compatibility, encodings and complete workload coverage | Binding tests, graph/relational/delete workloads, performance reports and capability documentation |
| M9 | Relational layer (REL-1 to REL-5) | Index/base-table model tests, online index build, TPC-C-style and index-heavy workloads |
| M10 | Graph layer (GR-1 to GR-3) | Reference-graph model tests, LinkBench and LDBC SNB Interactive drivers |
| M11 | Evaluation program (section 8) | Comparator harness, RUM measurement tooling, frontier reports against industry and academic engines |

**Revised 2026-10-19 (author):** M9 and M10 follow the current performance work. Published
comparisons (M11) are gated on durability parity: DUR-1, DUR-2, TX-4 and the checksum items
INT-1/INT-2 must land first, because comparator engines fsync their commits. The rest of M1 and M2
keeps its place after that gate; the remaining M7/M8 items (C API, RocksDB shim, logging, metrics)
continue alongside.

Bring forward only feature-enabling pieces from M0-M2, and implement reader lifetime with M4:

- **API support from M0:** introduce the Status/Slice/options/header pieces needed by the current
  feature, plus its focused tests. Broad CI/sanitizer/fuzzer integration and unrelated suite hygiene
  remain later work. Existing failures stay recorded; do not claim a green suite without testing it.
- **Ordering from M1:** resolve sequence-versus-set ordering and define atomic visibility when
  implementing batches and snapshots. Recovery, durable watermarks, WAL retention fixes, sync-write
  guarantees and power-loss testing remain in M1 unless a specific feature needs part of them.
- **Semantic representation from M2:** carry record type and sequence through memtables, flush,
  persisted records, readers and compaction. Supply format discrimination and metadata needed to
  read those records safely. Deletes must survive flush/compaction/clean reopen, and snapshots must
  preserve the versions they need. A per-key side map is not an acceptable substitute. The complete
  checksumming, integrity-tooling and upgrade-qualification program remains in M2.
- **Reader lifetime from M4:** implement safe pinning and deferred deletion with snapshots and
  iterators, including the separation between recycled routing ids and physical file identity.
  Long-lived readers must not stall compaction during the functionality proof.

Use the existing WAL machinery where its encoding supports the operation. New operation types
must have an unambiguous log representation, or their prototype must explicitly require WAL to be
disabled and reject unsupported WAL-enabled calls. Do not silently log deletes or batches as
ordinary Puts. Live-reader batch atomicity is part of M3; recovery atomicity and durable transaction
commit are still required, but their proof belongs to the later M1 phase. Checkpoints and backups
must still produce consistent, openable copies; a design relying on replaying a WAL tail needs
that replay capability before its checkpoint/restore claim can pass.

The first implementation slice is **point Delete end to end**: record-type support, memtable,
flush, compaction, Get/Scan suppression, clean reopen and a mixed Put/Delete reference-model test.
Then implement atomic WriteBatch and DeleteRange before progressing to M4. Design and test each
slice against its actual semantics; do not introduce the rest of M0-M2 as an upfront project.

Each milestone ends with the applicable functional tests passing, a short result note in
`docs/production/M<n>-result.md`, and the author's go-ahead before the next milestone. The result
note must distinguish functionality/performance evidence from outstanding recovery, integrity and
production qualification. Deferred requirements remain open and owned by M0-M2. Milestones marked
**[perf gate]** need the 5B growth protocol against existing v4 controls before their performance
is accepted (section 6.7). New baselines still require approval under section 1.

### Deferred hardening and original milestone task lists

The lists below retain their ids and detailed tasks. Apply the execution order above; complete
any feature-enabling item with its consuming milestone and record that fact so it is not repeated
when the remaining M0-M2 work begins.

### M0: Foundations and hygiene (no behaviour change)
1. **Make the suite green.** Investigate `young_run_fold` (fails on main: "capacity progress waited
   for scans or the wrong destination (progressed=0 required=0 idle_folds=0)"). Fix it, or obtain the
   author's agreement to quarantine it. Make `rolling_sizing` robust under `ctest -j4`.
2. **CMake options:**
   - `AXIOM_SANITIZE=address|undefined|thread` (Debug builds; uses `tests/tsan.supp`);
   - `AXIOM_BUILD_FUZZERS` (clang libFuzzer, optional);
   - `AXIOM_WERROR` for new code.
3. **`tools/ci.sh`:** configure, build, run the unit suite with the exclusion list (rule 1), an ASan
   pass and a TSan pass on the concurrency subset, all under the lock. Store results under
   `bench/ci/<date>/`.
4. **Fix stale comments** (`database.h:495-497`, `trl_map.h:273-274`) and the `merge_partitions`
   default comment mismatch (`database.h:311` vs :321).
5. **Write the design specs** from section 4 and get the author's review: `format_v2`, `wal_v2`,
   `mvcc`, `column_families`, `transactions`, `error_model`.
6. **Add `axiom::Status`, `Slice` and the public header skeletons (API-1)** as thin pimpl wrappers
   over today's `Put`, `Get` and `Scan`. Tests: an API smoke test.
7. **Empty keys:** reject with `InvalidArgument` until format v2 lands. Add a test. The adapter path is
   unaffected because YCSB keys are non-empty.

### M1: Durability [perf gate: WAL-disabled path must be unchanged; WAL-enabled path measured]
1. Fix the sequence-versus-set ordering (section 4.1, last bullet) and the WAL and set mismatch.
2. Implement WAL v2: format, checksums, frame types and batch framing (section 4.2). Single Puts use
   batch-of-1 frames.
3. Implement replay at open, the flushed-sequence watermark, retention by sequence, torn-tail
   handling, recovery modes, and leftover WAL cleanup (DUR-1, 3, 4, 6).
4. Implement `WriteOptions::sync` with durable-sequence wakeups (DUR-2).
5. Turn WAL failures into the background-error state (no abort).
6. Build the storage fault-injection shim for tests (section 6.3), plus the kill and power-loss
   harness.
7. Measure recovery time (DUR-5).

### M2: Integrity and format v2 [perf gate]
1. **Page format v2:** keep the 2-byte header (bit 15 is the continue flag) and put a 4-byte checksum
   in the last 4 bytes of the page (payload 4090), computed in every page writer and verified in
   every reader.
   - Centralise the payload constant: today 4094 / `kPageSize-2` appears at more than 20 sites
     (Appendix B).
   - Use XXH3-64 truncated to 32 bits (xxHash is already a dependency) or hardware CRC32C. Measure
     both.
   - Note: a checksum stored in a sidecar would cost memory per page, which the memory constraint
     forbids. Keep it in-page.
2. **Record format v2** (section 4.1) for flush and compaction output. Reading must handle mixed v1
   and v2 runs.
3. **`.rmeta` v4:** add `format_version`, `run_base_seq`, `max_seq`, `global_seq`, smallest and
   largest user key, `has_range_tombstones`, `file_number`, and a column-family-set summary. Bump
   `kRunMetaVersion` (`bucket_metadata.cpp:142`); readers accept versions 1-4.
4. **DB `IDENTITY` and `FORMAT` files;** checksums for `.trl` (zstd checksum flag), `layout.meta` and
   markers (INT-4).
5. **`axiom-tool verify`** (INT-5) and `dump-run`.
6. Make the memtable carry type plus sequence (section 4.1). For now only Put is produced; Delete
   comes in M3.

### M3: Write API [perf gate]
Start here under the revised execution order. Include the API, typed-record and ordering
prerequisites identified above; completing M0, M1 and M2 in full is not a prerequisite.

1. `Delete` (WR-1), with tombstones in the memtable, WAL, flush (routed), compaction (MV-3 GC), Get
   (stop at a tombstone), and Scan (suppress).
   - Include bottom-level reclamation in this first feature: a winning tombstone and its covered
     versions disappear from eligible compacted output, including their output routes (MV-3).
2. Visibility and atomic `WriteBatch` (section 4.3; prototype and measure first), WR-4.
3. `DeleteRange` with the range-tombstone index (section 4.4), WR-2. Include the whole-run deletion
   fast path.
4. `SingleDelete` (WR-3, optional).
5. Write-stall properties and `no_slowdown` (WR-6).
6. YCSB-adapter note: **do not edit** the frozen adapter. Delete support in benchmarks goes through
   the new harness (M8).

### M4: Snapshots, iterators, MultiGet [perf gate]
1. Version objects and deferred deletion with file numbers (section 4.5), RD-3. Compaction never
   waits for readers.
2. Snapshots (RD-1) and compaction keeping versions by snapshot (MV-2), in flush (`SnapshotSorted`
   must keep the needed versions) and in compaction (the winner loop emits multiple versions).
3. Multi-version groups across pages: the continue bit and fence step-back (section 4.1).
4. The Iterator (RD-2), built on the scan machinery: forward, plus bounds and prefix.
   - Reverse iteration decodes a page forward to build a record-offset list, then walks backward.
     Records that span pages backward use the previous valid page's header and the chunk fences.
   - Scan becomes a thin wrapper over the iterator; keep the `ScanBuffer` API for the adapters.
5. `MultiGet` (RD-4): batched TRLMap lookups, grouped by run, issued as one io_uring batch.
6. `GetWithSeq` (RD-5).

### M5: Column families
CF-1 to CF-4 via the key-prefix model (section 4.6), with the persistent registry, handles on every
API, and `DropColumnFamily` via range tombstone plus whole-run deletion.

### M6: Transactions and hooks
1. Optimistic transactions (TX-1, TX-3 to TX-5).
2. Pessimistic transactions with the lock manager (TX-2).
3. `MergeOperator` (WR-5, section 4.8).
4. `CompactionFilter` and TTL (HK-1, HK-2).
5. `CompactRange` (HK-3).

### M7: Operations
1. `SstFileWriter` and `IngestExternalFile` (OPS-1, OPS-2).
2. Checkpoint (OPS-3); add Directory-only `link` to the storage shim.
3. Backup engine (OPS-4) and `axiom-tool backup|restore`.
4. OPTIONS file (OPS-5).
5. Logging framework and conversion of all `std::cerr` sites (OP-2). Keep Appendix C lines at INFO
   and move the rest to DEBUG or TRACE. Verify by running the frozen validator against a qualification
   run.
6. Statistics, properties and the Prometheus exporter (OP-3).
7. The remaining abort-to-Status conversions (OP-4), multi-instance audit (OP-5), and shutdown and
   cancel (OP-6).
8. Configuration consolidation and production `Options` (OP-1, section 4.11).

### M8: Ecosystem and workloads
Build the relevant workload drivers alongside M3-M7, then finish coverage and qualification here.

1. The C API (API-2), with full coverage tests.
2. **The RocksDB C-API shim library (API-3).**
   - Pick the targets: the rust-rocksdb (`librocksdb-sys`) test suite subset and the grocksdb test
     subset. Implement until those pass, or document each gap with the reason.
   - Options with no Axiom meaning are accepted and ignored, with a logged warning.
3. **Reference encodings library:** order-preserving (memcomparable) encodings for integers, strings
   and tuples; a table, primary-key and secondary-index layout; a graph adjacency layout
   (`vertex/label/neighbor`).
4. **New harness `bench/workloads/`** (separate from YCSB):
   - a LinkBench-style graph driver (WL-1);
   - a TPC-C-style transactional driver over the transaction API (WL-2);
   - a queue/delete driver (WL-3);
   - snapshot-pinned churn (WL-4);
   - a `db_bench`-like micro suite: fillseq, fillrandom, readrandom, readwhilewriting, seekrandom with
     10, 100 and 1000 next calls, multireadrandom, deleterandom, writebatch.
   - It runs against Axiom (C++ API) and against RocksDB (the repo already builds RocksDB under
     `third_party/rocksdb-*`) with matched memory. **Running RocksDB baselines needs author approval**
     (rule 1). The author requested the equivalent-functionality RocksDB comparison at 1B records
     on 2026-10-06. On 2026-10-07 the author clarified that reaching representative
     equivalent-functionality evaluation is the purpose of this work and directed execution.
     First graph/relational comparisons needed by this plan are authorized; do not ask again
     based on the earlier snapshot-pair wording. Preserve the established configuration;
     this does not authorize tuning sweeps or unjustified repeat controls.
5. **Short-scan study:** quantify per-run seek cost (reads per short scan against runs per scan) and
   propose options within the constraints, then present them to the author:
   - skipping runs by per-run key range (already in `.rmeta` v4);
   - batching seeks across concurrent traversals;
   - prefix-group routing (a TRLMap route on `hash(prefix)`). This adds routes per distinct prefix
     per run, so it changes routing memory and needs explicit author approval.
6. Documentation: `docs/user_guide.md` (API, options, semantics, durability guarantees, limits) and
   `docs/operations.md` (backups, monitoring, recovery, tuning).

---

## 6. Testing plan

During the M3-M8 functionality/performance phase, run focused semantic, model and concurrency
tests and the applicable performance gates with each feature. Include normal flush, compaction and
clean reopen in persisted-feature tests. The full crash/power-loss, corruption, sanitizer/fuzzer,
upgrade and soak qualification below remains required for production-grade v1, and is completed
with the deferred hardening. Mark each unrun or unsupported gate explicitly; do not report the
functionality proof as passing that gate.

### 6.1 Unit tests (per milestone)
Every new component gets focused tests in the existing style: an executable plus `add_test` with a
timeout, `TestPeer` friends for white-box checks, and temporary directories under `TMPDIR`.
Minimums:
- **Codecs:** record v2 and WAL frames. Round trips, boundary lengths, varint64 edges, pages spanning
  continuation bits, and the zero sentinel never produced by v2.
- **Page checksums:** the writer stamps, the reader verifies, and a single-bit flip anywhere gives
  `Corruption` in Get, iterator and compaction.
- **Memtable:** type packing, `GetWithSeq` at `read_seq`, tombstones, and multi-version flush with
  live snapshots.
- **Tombstone garbage collection:**
  - a tombstone survives non-bottom merges;
  - after a covering bottom compaction with no snapshots, inspect the output to prove that neither
    the tombstone nor older values nor routes/witness entries for that removed key were emitted;
    Get and Scan still show absence after clean reopen;
  - a partial/rolling bottom compaction retains the tombstone when an older value remains in an
    overlapping live run outside the inputs, preventing resurrection;
  - it and the required older values are kept while a snapshot needs them, then reclaimed by an
    eligible compaction after snapshot release;
  - Put/Delete/Put preserves the final Put through compaction and clean reopen;
  - SingleDelete semantics.
- **Range tombstones:**
  - fragmentation;
  - Get through a range tombstone in a newer run with no route for the key;
  - iterator skipping;
  - whole-run deletion fast path;
  - persistence and reload.
- **Versions and deferred deletion:**
  - an iterator held across 50 compactions;
  - run-id recycling while old files stay pinned;
  - files are unlinked exactly when the last reference is released.
- **Iterator:** Seek, SeekForPrev, Prev and Next across memtable plus runs, bounds, prefix mode,
  direction changes, empty ranges, and every v1/v2 run mix.
- **MultiGet** equals the individual Gets.
- **Transactions:** conflicts (optimistic and pessimistic), deadlock detection, savepoints,
  read-your-own-writes iterator, isolation anomalies (write skew allowed under snapshot isolation,
  rejected under serializable).
- **Column families:** registry persistence, cross-family batch atomicity, drop reclaims space.
- **Error model:** every converted abort site has a test that triggers it, via fault injection or a
  crafted file, and checks the Status and error state.

### 6.2 Randomized model testing (the main correctness net)
A deterministic, seeded driver (`tests/test_model_random.cpp`, with variants via flags) runs random
operation sequences against Axiom and a reference model in parallel:

```
Model: map<cf, map<user_key, vector<(seq, type, value)>>> + list of range tombstones
       + snapshot set + per-key merge operands
Ops:   Put / Delete / SingleDelete / DeleteRange / Merge / WriteBatch(mixed, cross-CF)
       GetSnapshot / ReleaseSnapshot / Get(snapshot?) / MultiGet / Iterator(random walk:
       Seek, SeekForPrev, Next, Prev, bounds) / ForceFlush / CompactRange /
       CreateCF / DropCF / Txn(begin..ops..commit|rollback) / Reopen / CrashReopen
```

- **Small-scale configs force many runs, merges and deepenings:** tiny memtables, `chunk_num_pages=1`,
  `k_l0=2`, rolling bottom, and both `legacy` and `paced` compaction modes. Run many seeds.
- Every read is compared against the model at the same snapshot.
- On failure, print the seed and a minimized operation log.
- Historical volume target: 10,000 seeds × 2,000 steps, plus 100 seeds × 200,000
  steps. **Deferred by the user's 2026-11-07 direction:** do not scale the short
  driver's frequent forced flush/compaction/reopen mix into a long-running
  campaign or treat its projected 15-day serial runtime as a readiness blocker.
  Retain completed bounded model checks and focused lifecycle/recovery tests.
  Add relevant directed cases when a specific uncovered behavior or failure
  requires one; do not repeat accepted tests solely to reach the old count.
- Sustained acceptance uses the authorized production workload for hours at a
  time, allowing ordinary background flush and compaction. Close/reopen the
  same database only at the few workload/growth boundaries and final
  verification. Preserve the 1B -> 5B -> conditional 10B order, validated
  configuration, existing workload time limits, operation/error checks and
  throughput/latency/memory/storage evidence. This does not establish untested
  transaction, snapshot or crash semantics; their focused tests remain separate.
  A database process closing never authorizes powering off its machine.

### 6.3 Crash consistency
1. **Process kill.** A child runs a random workload, recording acknowledged sequences (sync and
   async) in a side log written by the parent through a pipe. SIGKILL arrives at a random time. On
   reopen, check DUR-1:
   - every `sync=true` write is present;
   - the recovered state equals the model prefix at some sequence between the last synced and the
     last acknowledged sequence;
   - no partial batch or transaction appears.
2. **Power-loss emulation.** Add a fault-injection mode to the storage shim (`storage_io.cpp`)
   that keeps unsynced writes in a per-file overlay. At a simulated crash it drops them, or a random
   subset at 4 KiB granularity, or tears one page. Then run recovery and the DUR-1 checks. This
   covers both the Directory and the pool backends.
3. **Injection points.** Extend the existing `AXIOM_CRASH_*` points to WAL rotation, WAL deletion,
   flush publish, watermark write, range-tombstone sidecar write, column-family registry update,
   ingest publish, checkpoint, and the deferred-deletion unlink.
4. **Real device (optional, needs root and author approval):** dm-log-writes replay or dm-flakey on a
   scratch device. Never on the authorised 5B pool region.

### 6.4 Corruption handling
Crafted corruptions: bit flips in a page, WAL frame, `.rmeta`, `.rdel`, `.trl`, registry and OPTIONS
files; truncated files; missing SSTs. The expected outcome in every case is the right Status and
error state, with no crash, no hang and no wrong data. `axiom-tool verify` reports each one.

### 6.5 Concurrency and sanitizers
- **ASan and UBSan:** the whole unit suite (with the exclusion list).
- **TSan:** the concurrency subset (memtable, WAL, flush pipeline, compaction executor, iterators with
  concurrent compaction, transactions, version deferred deletion).
- **Stress test** (`tests/test_stress_mixed.cpp`, long-running, tagged): 32-96 threads mixing all
  operations with background flush and compaction for 30 minutes. Single-key reads are checked
  against per-key monotonic version stamps.

### 6.6 Fuzzing (libFuzzer, clang, `AXIOM_BUILD_FUZZERS=ON`)
Targets: the varint32 and varint64 decoders, the record v2 decoder, the page decoder (with
checksum disabled), the WAL frame and replay parser, the `.rmeta` v1-v4 parser, `.rdel`, the
WriteBatch deserializer, the OPTIONS parser and the column-family registry parser. Plus an API-level
fuzzer that maps bytes to operation sequences against the model (6.2) on a tiny configuration.
Corpora live in `tests/fuzz/corpus/`.

### 6.7 Performance regression gates
- **Micro** (`bench/workloads/micro`, each relevant feature): bring this M8 harness forward with
  the semantics work. Use an applicable existing baseline; M0 completion is not required. Report
  throughput and p99, and changes where a valid comparison exists. A new operation with no old
  implementation gets absolute results and its semantic/durability configuration, not an invented
  speedup. New control/baseline runs still require author approval under section 1.
- **5B growth protocol** (existing harness, unchanged, adapters compiled against the new headers)
  after M1, M2, M3 and M4. Compare with v4 clr6tdyu and vdpeyybi using the existing scripts:
  `bench/checkpoints/20261005-derived-fill/final_derived.py` is a template that also reports routing
  bits per entry, false-positive probes and pages per Get.
- **Guardrails.** A breach means stop and report to the author with numbers:
  - Get mean per phase within v4 run-to-run spread, plus a tolerance agreed with the author. Note the
    "small-fold mode" variance seen in v5 and derived-fill runs, where r350k reached 24.6-27.9 ms
    against 20.2-21.3 ms.
  - Probes per Get no worse than 1.01 + 0.005.
  - Pages per Get within ±0.02 of 2.26.
  - Routing bits per physical entry within +0.05 of v4.
  - Load rate within -3%.
  - RSS within +3%.
  - Total rejected within the v4 range plus 1%.
  - Device bytes written: report them (format v2 adds tag bytes) and have the author accept the
    increase.
- **New workloads (M8):** WL-1 to WL-4 against RocksDB at matched memory, following the protocol
  (serial, fiocal brackets, author approval for baselines).

### 6.8 Compatibility and upgrade
- Golden databases created by main@2acfe68 (Directory and pool-file backends, small: about 1M keys,
  multiple tiers, a progressive merge in flight, an L0 cohort open) are stored as test fixtures, or
  generated by a pinned old binary in CI.
- The new code opens them, reads every key against a recorded checksum list, writes, compacts to a
  full v2 rewrite, and reopens.
- Mixed v1 and v2 runs during the transition are covered by the model tests (6.2) through a mode that
  starts from a v1 fixture.

### 6.9 Soak
24 hours of the mixed workload at moderate rate, with a crash and reopen every 30 minutes and a
checkpoint every hour (verified by opening it). Track memory (RSS flat apart from the configured
budgets), file counts and space amplification.

### 6.10 Acceptance for "production-grade v1"
This is the final gate after both the M3-M8 functionality/performance phase and the remaining
M0-M2 hardening. It is not the gate for beginning database-semantics implementation.

All of the following:
- every requirement in section 3 implemented, or explicitly deferred with author sign-off;
- suites 6.1 to 6.6 green;
- the 6.7 guardrails met;
- the 6.8 upgrade test green;
- one 24-hour soak (6.9) clean;
- the user guide and operations guide written.

---

## 7. Risks and open questions (bring these to the author early)

1. **Visible-sequence publication on the Put hot path** (section 4.3) could cost throughput.
   Prototype it in M3 before building on it.
2. **Format v2 tag bytes** add device bytes on every flush and compaction. The delta varint keeps
   this small, but it must be measured on 5B (M2 gate).
3. **Multi-version groups** break the "one version per run" assumption in fence search, separators
   and the Get page walk. Section 4.1 has the design; the fence step-back adds a page read only when a
   lookup key starts a continued group.
4. **Long-lived pins versus recycled `uint16` run ids:** section 4.5 decouples them. It touches
   naming, the fd cache, deletion and recovery. This is the largest refactor in the plan.
5. **Short-scan performance for graph workloads.** Per-run seek costs one read per run (5.5-21 runs
   per scan were observed in the 5B runs). This may lose to RocksDB on traversal-heavy workloads.
   Prefix-group routing would change routing memory and needs explicit author approval.
6. **Column families:** the key-prefix model was chosen. Per-family compaction tuning is not
   available in v1.
7. **Abort-to-Status conversion** must never turn a "cannot prove the answer" situation into
   NotFound. Each site needs review.
8. **Empty keys:** supported in v2 runs, rejected before then. Confirm with the author.
9. **The default sync mode for the public API:** `sync=false` with group commit (current behaviour,
   about 5 ms window), or `sync=true`. Recommendation: `sync=false` default (as in RocksDB), with
   documented guarantees.
10. **Scope of RocksDB C-API compatibility** (M8): which bindings and which test suites are the
    target.
11. **Log-line contract** with the frozen harness: some engine log lines are parsed by validators
    (Appendix C). The logging conversion must keep them.

---

## 8. Product scope and evaluation program (author direction, 2026-10-19)

### 8.1 Scope
- Larger-than-memory, on-disk embedded engines only. Every engine gets the same memory budget, and
  the dataset is at least ten times that budget (for example the 1B-record relational image).
- Out of scope, and stated as such in every report: in-memory stores and in-memory OLTP engines
  (Redis, Memgraph, Silo- or Cicada-style systems) and columnar analytical engines.

### 8.2 Workload classes
- **Key-value:** YCSB A-F and the db_bench-style micro suite (M8).
- **Transactional:** the TPC-C-style relational driver (documented simplifications; not a compliant
  TPC-C result) and YCSB+T.
- **Relational with indexes:** TPC-C-style plus index-heavy point, range and covering-index mixes
  (M9).
- **Graph:** LinkBench and LDBC SNB Interactive (M10).
- **Deletes and history:** WL-3 queue/delete and WL-4 snapshot-pinned churn.

### 8.3 Comparators
- **Industry:** RocksDB (including TransactionDB and its relational/index stacks), WiredTiger and
  LMDB; for graph, Neo4j, ArangoDB (RocksDB engine) and NebulaGraph.
- **Academic state of the art:** SplinterDB, PebblesDB, WiscKey-style key-value separation
  (Titan/BlobDB), the Monkey/Dostoevsky LSM design points (as tuned RocksDB configurations), and
  Kùzu for graph.
- Each comparator runs on the same hardware and device region, with a matched memory budget (cache,
  memtables and index), matched durability (sync or group commit), vendor-recommended or published
  tuning, and the same dataset and key/value encoding.

### 8.4 RUM measurement
- **Read:** device bytes and I/Os per operation, by operation type, with p50 and p99 latency.
- **Update:** device bytes written per byte ingested over the whole run, compaction included.
- **Memory:** resident index/routing bits per entry, peak RSS and on-disk space amplification.
- Report a frontier over each engine's configuration space (memory budget, compaction style), not
  single points. "Superior RUM trade-off" means Axiom's frontier dominates at equal memory.

### 8.5 Reporting rules
- Durability parity first (section 5, revised order): no published comparison before DUR-1, DUR-2,
  TX-4, INT-1 and INT-2. Every report states each engine's sync mode.
- Full-duration runs, at least two runs per arm, every configuration published, and losses reported
  next to wins. "Superior" means measured dominance on the stated metrics, not an isolated fast
  interval.
- The benchmark-protocol rules of section 1 (serial lock, author approval for new baselines) apply
  to every comparator run.

---

## Appendix A: key files

| Area | Files |
|---|---|
| Public engine API and config | `include/database.h` (DatabaseConfig :71-525; Put :539; Get :545; Scan :581-625; stats getters) |
| Put, Get, flush, recovery | `src/database.cpp` (constructor and recovery ~129-1130; Put 2379-2638; Get 3802-4863; flush worker 8986-9104; WAL ring and drain 9334-9817; LoadWALMetadata 9918) |
| Scan | `src/database_scan.cpp` |
| Memtable | `include/memtable.h` (MemtableSlot :62-89, order index :578-593), `src/memtable.cpp` |
| WAL | `include/wal.h`, `src/wal.cpp`, `docs/wal_design.md` |
| Flush writers | `src/flush_range_writer.cpp`, `src/flush.cpp`, `src/parallel_flush.cpp` |
| Compaction | `src/compaction.cpp` (merge winner :5573-5590, emit :5723-5752, drop-on-advance :6253-6260, CompactRuns :7203, run-meta write :4570-4682, commit :10417-10425) |
| Run reader | `src/sorted_run_reader.cpp` (Next/NextView :632-788) |
| Run metadata | `include/bucket_metadata.h`, `src/bucket_metadata.cpp` (.rmeta v3 :141-656) |
| Run ids, markers | `src/bucket_id_allocator.cpp` |
| TRLMap | `include/trl_map.h`, `src/trl_map.cpp` (Get :7878, Replay :2515) |
| Tiers and rolling | `src/rolling_tiers.cpp`, `include/merge_pace.h`, scan-fold policy headers |
| Storage | `include/storage_io.h`, `src/storage_io.cpp`, `docs/storage_backends.md`, `tools/storage_admin.cpp` |
| Varints | `include/varint.h`, `src/varint.cpp` |
| Tests | `tests/`, `CMakeLists.txt` (`BUILD_TESTING` block from :191) |
| Benchmarks | `bench/checkpoints/*` (qualification and 5B run scripts), `third_party/YCSB-cpp/axiom/axiom_db.cc` (repo adapter) |

## Appendix B: hard-coded page payload sites (centralise in M2)
- `sorted_run_reader.cpp:156, 223, 241, 531, 662, 753`
- `flush_range_writer.cpp:216, 351, 405`
- `flush.cpp:767, 850`
- `compaction.cpp:5804, 5867, 11378`
- `database.cpp:4597` (Get walker)
- `database_scan.cpp:282`

Re-grep for `4094`, `kPageSize - 2` and `position += 2` before starting.

## Appendix C: lines the frozen harness depends on (verify by grep before changing logging)

Sources: `validate_phases.py` and `runner.sh` in any 5B run packet (for example
`/home/ubuntu/axiom-lifetime-repeat.20261004.vh0o81n9/`), plus `run_*.py` patches in
`bench/checkpoints/2026100*`. Known:
- `AXIOM_CONFIG ...` (adapter)
- `[config] optional_compaction_mode=<mode>`
- `[config] page_cache_share_pipeline=1 ...`
- `[config] page_cache_bytes=... slots=...`
- the `[config] rolling_relative_sizing=... optional_pressure=... optional_io=isolated_ranges_and_mixed_byte_rate ... same_tier_scans=complete_substantial_cohort` line (`rg` check in runner)
- `[axiom-storage] phase=settled ...` (capacity check)
- `[axiom-scan] phase=foreground ...`
- `[axiom-ycsb-read-failures] ...` (adapter)
- `[axiom-wal-sync] ...` and the absence of `[axiom-wal-write-pipeline]` when the WAL is disabled
- `PASS growth native variable16..256-byte keys` (native gate)

The validators also compare FPR (`trl_governor_fpr`) and storage fields in `AXIOM_CONFIG`. Treat
everything grepped by those scripts as a contract.

## Appendix D: the validated 5B configuration (basis for production defaults)

**`DatabaseConfig` / YCSB properties:**
- `size_tiered=true`, `rolling_bottom=true`
- `memtable_pipeline_budget_bytes=637534208`, `resident_pipeline_budget_bytes=0`
- `max_memtable_size=11960320` per shard, `num_memtables=32`, `adaptive_memtable_shards=true`,
  `max_adaptive_memtable_size=0`, `memtable_expected_entry_bytes=128`
- `max_immutable_memtable_sets=4`, `flush_backlog_slowdown_sets=2`, `flush_backlog_stop_sets=4`,
  `delayed_write_bytes_per_sec=33554432`
- `l0_max_generations=4`, `l0_full_speed_generations=2`, `k_l0=8`, `k_general=8`
- `num_flush_threads=8`, `num_flush_sort_threads=0`, `num_compaction_threads=4`,
  `merge_partitions=2`
- `align_small_records=true`
- `page_cache_bytes=65536`, `page_cache_share_pipeline=true`
- `fold_idle_ms=3000`, `fold_min_runs=2`, `fold_l0_min_runs=1`
- `trlmap_bit_space_power=24`, `trlmap_lookahead_bits=8`, `trlmap_governor_fpr=0.05`,
  `trlmap_widen_poll_ms=100`
- `malloc_trim_interval_ms=1000`
- `disable_wal=true` for the benchmark only; production default is WAL on

**Environment (engine policy; unset defaults in parentheses):**
- `AXIOM_OPTIONAL_COMPACTION_MODE=paced` (legacy)
- `AXIOM_ROUTE_STREAMING=1` (off; prerequisite for the next three)
- `AXIOM_PRETERMINAL_FOLD=1` (off)
- `AXIOM_ROLLING_OVERSIZED_FOLD=1` (config default false)
- `AXIOM_EXACT_COHORT_CARRY=1` (off)
- `AXIOM_PACE_COALESCE=1` (off)
- `AXIOM_PACE_COMPENSATE=1` (off)
- `AXIOM_ROUTE_INNER_PARALLEL=1` (off)
- `AXIOM_IO_SCHED_MODE=off` (latency mode)
- `MALLOC_ARENA_MAX=16`

**Already default:** `TRLMAP_LAZY_SEGS`, `TRLMAP_PARALLEL_REMOVE`, `SCAN_DEFER_COVERED` and
`PUBLISHED_SORT_SMALL_LEAVES` are on; `RUNMETA_PRUNE_SYNC` and `SCAN_IO_SCHED` are off;
`FUSE_UPPER_COHORTS` is 0.

**Dead:** `AXIOM_SCAN_MERGE_ADMISSION`.

To produce the full inventory of the 80 `AXIOM_*` variables (section 2.5) with file and line, run
`grep -rn 'getenv("AXIOM_' src include` and also follow the `EnvU64` / `EnvOn` helpers and the crash
helpers in `compaction.cpp`. Classify each variable as engine policy, pacing, I/O, tracing, test fault
injection, CLI-only or dead.
