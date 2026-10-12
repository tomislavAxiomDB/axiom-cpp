# Semantic workloads

Graph adjacency/traversal and relational transaction drivers are now qualified
on both engines. See [the workload report](../../docs/production/workloads.md)
for actual schemas, transaction accounting, fixed production settings and model
evidence. Representative results are recorded in the
[graph report](results/20261007-graph.md),
[historical relational diagnostics](results/20261007-relational.md) and
[completed sustained mixed comparison](results/20261007-relational-mixed.md).
The sustained comparison passed both engines' models and clean reopen: Axiom
18,419 versus RocksDB 9,654 committed transactions/s, with the established
profiles unchanged. The report also retains latency and lifecycle gaps.

The sustained relational comparison uses `axiom-relational-mixed` and
`rocksdb-relational-mixed`. Both share the existing transaction definitions and
one pool of 16 callers. `relational_mixed_profile.json` records the attempted
transaction weights (NewOrder/Payment/OrderStatus/Delivery/StockLevel =
45/43/4/4/4), seed, 600-second warmup, 1800-second measurement and one-second
sampling. The same callers continue through the boundary without a flush,
restart or counter reset. Warmup outcomes, latency and physical I/O remain in
the result. This is a TPC-C-style workload, not a compliant TPC-C result; Delivery
still services one district. The approximate transaction mix follows the
[TPC-hosted reference report](https://tpc.org/results/fdr/tpcc/hp_pl_ml350_1p_fdr.pdf).

The mixed generator preserves the engine profile byte for byte, including Axiom's
64 KiB cache floor with pipeline sharing enabled. Live cumulative counters and
process I/O are timestamped in `mixed-sample` records, including the final partial
interval; final per-type counts and latency histograms include every attempt.
Payment history IDs continue across both intervals. Correctness fixtures check
stored payment/order totals, complete payment histories and clean reopen. The
validator rejects discarded warmup outcomes, reused histories and intermediate
flushes. Duration alone does not establish steady state: compare rolling rates
and maintenance backlog throughout both intervals. These new mixed runs need
matching mixed controls; the older single-type 60-second phases are diagnostics.

These drivers are separate from the frozen YCSB adapter and measurement path.
They exercise new APIs directly. The author requested a first equivalent-
functionality Axiom/RocksDB comparison at 1B records on 2026-10-06. Adding
drivers does not authorize additional controls or automatic retries.

`axiom-queue-delete` fills a fixed population, repeatedly enqueues a new key and
deletes the oldest key in each worker's queue, and then deletes every remaining
key. Keys encode `(worker, ordinal)` in big-endian order. The model consists of
one live ordinal interval per worker; neither generation nor validation needs a
per-key side map. Values are deterministic, including optional empty values.
An enqueue/dequeue cycle uses two independent point writes; it does not claim
batch or transaction atomicity.

The driver validates every written key and the complete live scan after flush
and clean reopen. It also checks that an entirely deleted database returns no
keys and can accept new empty-valued keys after reopen. Validation is outside
the measured write phases. Flush, validation and close times are reported
separately, so pending work is not hidden in the write-rate result. All database
files and result logs are retained.

Output is JSON Lines on stdout; engine logs remain on stderr. Per-operation
mean/max latency is exact; p99 is an explicitly labeled upper bound from a
fixed logarithmic histogram. Queue-cycle latency is measured around both calls,
not reconstructed by adding their percentiles. The bounded harness workspace
is reported separately from process peak RSS.

Build with the same dependency-source overrides used for the engine. For
example, after any active benchmark has finished:

```sh
pgrep -af 'ycsb|ctest|axiom-queue-delete|cmake --build'
flock -n /mnt/nvme1/.axiom-benchmark.lock cmake \
  -S bench/workloads -B /mnt/nvme1/axiom-workloads-build \
  -DCMAKE_BUILD_TYPE=Release \
  -DFETCHCONTENT_SOURCE_DIR_XXHASH=/home/ubuntu/axiom-cpp/build/_deps/xxhash-src \
  -DFETCHCONTENT_SOURCE_DIR_ABSEIL=/home/ubuntu/axiom-cpp/build/_deps/abseil-src \
  -DFETCHCONTENT_SOURCE_DIR_ZSTD=/home/ubuntu/axiom-cpp/build/_deps/zstd-src \
  -DFETCHCONTENT_SOURCE_DIR_NLOHMANN_JSON=/home/ubuntu/axiom-cpp/build/_deps/nlohmann_json-src
flock -n /mnt/nvme1/.axiom-benchmark.lock cmake --build \
  /mnt/nvme1/axiom-workloads-build --target axiom-queue-delete --parallel 24
```

The driver requires a new, nonexistent database directory and never removes it.
Choose a unique scratch path under `/mnt/nvme1`. Every execution also takes the
benchmark lock. WAL mode is explicit: `--wal off` tests flush/clean-reopen
semantics; `--wal on` uses existing asynchronous WAL writes. Neither establishes
crash recovery or synchronous durability.

```sh
flock -n /mnt/nvme1/.axiom-benchmark.lock \
  /mnt/nvme1/axiom-workloads-build/axiom-queue-delete \
  --db /mnt/nvme1/axiom-queue-delete-UNIQUE \
  --records 1000000 --cycles 4000000 --threads 4 --value-bytes 128 \
  --memtable-mib 64 --cache-mib 0 --wal off \
  > /mnt/nvme1/axiom-queue-delete-UNIQUE.jsonl \
  2> /mnt/nvme1/axiom-queue-delete-UNIQUE.log
```

Capture the binary SHA256, compiler/build recipe, engine revision and local
patch, command, and `AXIOM_*` environment with each result packet. Check for
other active jobs before execution; the lock must be acquired successfully.
The example is a candidate measurement, not a control or a tuning sweep.

The first qualification must cover uneven worker partitions, both WAL modes,
empty values, no queue cycles, and enough churn to cause rotation/compaction.
Verify the exact Put/Delete/cycle counts and all five validation records in the
JSON output. A native `failure` event or missing final `complete/PASS` fails the
run; retain its database and logs. Complete deletion is checked logically here;
physical bottom reclamation has separate engine fixtures and is not inferred
from an empty scan. Closed-database file sizes and routing samples expose
remaining storage without asserting that every tombstone is already GC-eligible.

Use these fixed qualification cases before the representative measurement:

| Case | Records | Cycles | Threads | Value bytes | Memtable MiB | WAL |
|---|---:|---:|---:|---:|---:|---|
| Uneven partitions | 1,009 | 5,021 | 3 | 128 | 24 | on |
| Empty values | 257 | 1,031 | 4 | 0 | 32 | off |
| No queue cycles | 101 | 0 | 3 | 128 | 24 | off |
| Rotation and compaction | 100,003 | 1,000,019 | 3 | 128 | 24 | off |

`validate_queue_delete.py OUTPUT.jsonl` checks the exact write and read counts,
all five model validations, phase rates, maintenance/close measurements and
resource samples. Its optional `--expected CONFIG.json` requires each field in
that object to match the native configuration (for example `records`,
`queue_cycles`, `threads`, `value_bytes` and `wal`, which is `async` for WAL on).
Keep the process exit status as a separate required gate. Inspect the churn
case's engine log for actual rotation and compaction; the workload size alone
does not establish that those paths ran. Run qualification and its validators
under the same benchmark lock, and retain each case's database and logs.

All four fixed cases passed on 2026-10-06, including all five model validations
per case. The churn log records rotation and six completed compactions. Evidence,
exported binary/source, commands and validators are in
`/mnt/nvme1/axiom-queue-qual.20261006.qirje3vb`. The first startup attempt at
`/mnt/nvme1/axiom-queue-qual.20261006.vbk1xue8` rejected a harness configuration
mismatch before writes; the driver now explicitly enables rolling bottom.
The representative 1M-record/4M-cycle measurement was ended as an unsuccessful
candidate on 2026-10-06 after reopened validation fell to about 25 checks/s.
Only its first complete model validation passed; native status is FAILED/-15,
and the complete result is not accepted. Its database, output and exact
termination receipt remain in the packet. See `results/20261006-queue-delete.md`
and `docs/production/typed-get-probe.md` for evidence and the next focused check.

## Atomic batch replacement

`axiom-batch-replace` gives each writer two disjoint groups of rows. One batch
puts the next version of every row into one group and deletes the other group.
A concurrent scanner requires one complete group, one version and exact key/value
bytes for each observed worker. Its model is a version number and fixed group
bounds per worker; it has no per-key reference map.

The measured phase reports completed batches and record operations separately,
Write latency, batch construction plus Write latency, and scan plus validation
latency. The last scanner drain is reported separately. Fill, flush, full model
checks, delete-all, clean reopen and close are outside that phase with explicit
timings. Four complete model checks and three closed storage samples are
mandatory. WAL is disabled because the batch prototype does not yet frame WAL
records atomically; no crash-durability claim is made.

Build target `axiom-batch-replace` in the workload build. After engine batch
qualification, first qualify these fixed shapes serially under the benchmark
lock: `(workers, rows, rounds, value-bytes)` = `(1, 1, 17, 8)`, `(3, 5, 19, 128)`,
and `(2, 7, 0, 128)`, with at least 8 MiB per worker. These exercise two-operation
batches, uneven groups with repeated mixed writes, and no replacement rounds.
Native exit zero and `validate_batch_write.py OUTPUT.jsonl --expected CONFIG.json`
must both pass. The validator rejects incomplete validation or cleanup.

The candidate measurement uses four writers, 16 rows per group, 1024
rounds per writer, 128-byte values, a 64 MiB pipeline and no cache. That is 4096
atomic calls and 131072 record operations while scanning. It measures the
prototype's small-batch cost without asserting equivalence to the independent
point-call queue workload or opening a new control campaign. The current design
seals a generation per batch; its generation, flush and storage costs must stay
visible in the result.

All three fixed cases and the representative native/model checks passed on
2026-10-06 with timing instrumentation disabled. The representative completed
at 262.820 batches/s (8410.239 record operations/s), with a 4.930-second maximum
Write. Its bracket wrapper FAILED because the post-run device calibration was
invalid; performance remains unaccepted. Evidence is retained in
`/mnt/nvme1/axiom-batch-qual.20261006.6vsfa77j`; see
`results/20261006-batch-replace.md`. No retry or new control is scheduled.

## Range deletion

`axiom-range-delete` loads disjoint binary key prefixes with independent writers,
then deletes each prefix in consecutive `[begin, end)` ranges. `--width` is the
maximum number of logical keys covered by one call, including a shorter final
range. The model is one population bound per writer, with no per-key side map.
The measured fill and range-delete phases report calls/s, logical keys/s, mean
and maximum call latency, and histogram p99 upper bounds. Logical deletion
throughput does not claim that physical compaction finished during the API call.

Five full Get/Scan validations cover filled, empty, empty after reopen, reused
with empty values, and reused after reopen. Flush, model validation, close and
reopen are timed separately. Closed storage includes SST and range-sidecar bytes.
Resources include routing bytes/BPE without fences, probes, false/stale candidates,
page reads, separately tracked resident range memory and encoding workspace,
whole-cohort route retirement and boundary records read. Process-wide counters
are labeled as such. The engine has no added per-key range index.

Build target `axiom-range-delete` in the separate workload build after engine
qualification. Run `run_range_cases.py PACKET qualify` under the benchmark lock
with an exported binary, `manifest.json` containing its SHA256, and the driver/
validator scripts. The fixed cases are:

| Case | Records | Groups/writers | Range width | Value bytes | Pipeline MiB |
|---|---:|---:|---:|---:|---:|
| Uneven | 1,009 | 3 | 17 | 128 | 24 |
| Wider than population | 257 | 4 | 10,000 | 0 | 32 |
| Single-key ranges | 101 | 1 | 1 | 8 | 8 |
| Rotation/compaction | 100,003 | 3 | 997 | 128 | 24 |

The candidate measurement is 1M records, four groups, 10,000-key ranges,
128-byte values, a 64MiB pipeline, no cache and WAL off. Its 100 range calls
delete the loaded logical population. Run only after all fixed cases pass with
the same exported binary, bracketed by the existing device calibration. Retain
the database, logs, source snapshot, executable hash and complete maintenance
cost. Native exit zero and `validate_range_delete.py` must both pass. No fresh
control, repeat or 5B campaign is implied by this workload. Representative
performance and storage-reclamation conclusions require the actual report.
