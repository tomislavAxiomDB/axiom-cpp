# One-billion-record snapshot comparison

The user requested equivalent RocksDB functionality comparisons and selected
1B records. The first attempt inherited small-test settings incorrectly; it
was stopped and its performance results are unaccepted. The user requested
restoration of the validated configuration and prohibits unapproved deviations.
Parent M3-M8 work remains unfinished.

2026-10-06 priority: measure aggregate system throughput. The shared v4 driver
uses the established96 workload clients and60-second read phases. The one-reader
results below are historical, incomplete measurements and are not capacity proof.
The stopped Rocks x9w92995 arm is superseded by this workload correction.
Current build/qualification/comparison root:
`/mnt/nvme1/axiom-snapshot-throughput.20261006.ide_rx2y`.

## Restored configuration

The checked-in `bench/workloads/snapshot_production_profile.json` records the
actual previous run settings, source paths, command/environment hashes and
configuration log lines. Axiom's source is the completed x9lk3szy 5B run;
RocksDB's is the established rocks-A.Y8E3XO74 reference. These engine profiles
are independent of workload record count or writer count.

| Setting | Axiom | RocksDB |
|---|---|---|
| Allocator | glibc | existing jemalloc library |
| Storage | raw `/dev/nvme2n1`, first 2 TiB | directory on `/mnt/nvme1` |
| WAL / compression | off / none | off / none |
| Flush / sort workers | 8 / automatic (8 on this host) | native background pool |
| Compaction coordinators / partitions | 4 / 2 | 16 background jobs / 4 subcompactions |
| Memtables | adaptive 32 initial shards, 11,960,320 bytes per shard, 608 MiB shared pipeline | 128 MiB buffers, maximum 8; no added WriteBufferManager |
| Cache | 64 KiB floor, elastic pipeline sharing | 64 KiB LRU |
| Routing/filter | 5% target, initial 24 bits, lookahead 8 | 10-bit Bloom |
| Small-record/block alignment | enabled | enabled, 4 KiB blocks |
| Compaction | established size-tiered rolling bottom, K=8/8 | established leveled profile |
| Process memory cap | none added | none added |

The launch guard requires the recorded effective options, environment and
service limits before calibration or database access. The native constructor
receives the same settings object reported by preflight. The native guard also
checks the recorded profile before opening storage. Fixtures require explicit
`correctness-fixture` selection and refuse representative scale. This makes the
previous small-test-to-production configuration mistake a rejected launch.

Raw preparation reuses the established serial/size/mount/holder/inflight checks,
completed predecessor receipt, formatter hash, bounded discard/format, fresh
catalog checks, 60-second quiet interval and permission restoration. It replaces
only the previous benchmark database in that existing 2 TiB region. As recorded
by x9lk3szy's launch, this raw protocol has no fio bracket. The filesystem arm
retains its file calibration bracket. Do not claim a matched device frontier;
never calibrate writes over a live raw database or substitute another device.

## Shared workload and validation

Both executables compile the same generator and model checker: 1B fixed
16-byte keys and 128-byte values, 16 writers, three retained snapshots,
100M point operations per churn round and a middle100M-key range delete.
Get, native64-key MultiGet and forward/reverse16-row scans each run for at least
60seconds with96 concurrent callers on each retained view. Minimum work remains
200K point keys and1K seeks. Each caller advances a deterministic independent
strided prefix; time-based completion counts differ between engines. Queries use
the same generator, distribution and model, rather than identical completed sets.
Workers prepare private buffers/iterators before one shared timed start. Aggregate
calls/s and keys/s use total successful work divided by wall time through the last
completion, including model checking and drain. Per-call histograms are merged;
scan latency includes model checking. No shared per-call counter serializes reads.
A deterministic gate holds all96 first calls until all have entered execution.
The representative launch rejects one caller or short phases before storage I/O.
After releasing readers, restore the 190M-key union and verify a clean reopen.
These records differ from the historical variable-record YCSB load, so its
throughput is context rather than a directly matched control.

Each binary must pass the configuration regression gate and all six bounded
snapshot fixtures: empty values, spanning values, dense churn, sparse churn,
sampled validation and96-reader time-based execution. At 1B each view checks 200K deterministic point samples
and up to 1K scan windows, including boundaries; this is explicitly sampled.

Report throughput/latency, write generation cost, flush/close and validation
time, process I/O, SST/allocated bytes, RSS, routing/table-reader memory and
retained/obsolete bytes. Storage sizes are sampled before final close. Scan
latency includes bounded model checks. Completion alone does not prove final
history reclamation. Different native memory scopes remain explicit.

Run serially under the benchmark lock in a tracked service. Keep binaries,
source hashes, configurations and logs. Retain the stopped misconfigured
filesystem database and the corrected results. The user explicitly required correcting the single-reader workload to establish
aggregate throughput on both engines. This is the requested comparison, not an
extra adjacent control. No tuning sweep, historical5B repeat or automatic retry
is authorized. Bind any stop to
its exact unit/PID/timestamp and use the existing guarded stop helper. If a
signal prevents raw permission restoration, run the exported lifecycle's
restore operation only after that exact service and native process are gone.

## Current result and range-scan repair

Corrected ge4htp16 loaded1B records in207.785405298s (4.812658M/s) with the
recorded production profile. Both100M churn rounds completed; sampled v0/v1
models passed. Latest-view Get was12,298.967keys/s from one caller (81.175585us
mean);64-key MultiGet was50,651.652keys/s. These are not comparable to historical
96-client aggregate capacity. Nine latest forward windows took253.558769059s
because the cursor walked retained range-deleted records. The run was stopped
and the first RocksDB representative arm never started. No full comparison
or M4 performance acceptance was completed.

The scan fix borrows immutable range endpoints and seeks an individual source
past coverage only when the marker strictly exceeds that source's complete
sequence envelope. Snapshot bounds and newer point sources remain independent.
The focused regression failed at524 decoded pages before the fix and passes
at20 after it; correcting previously omitted reverse-page accounting reports24
total and tests each direction independently. Related component gates83/86/87
pass; no geometry, allocator, memory, cache, FPR, or worker setting changed.

Retained1B probe lhsmc3e5 passes12 point checks and24 bidirectional windows.
Forward maximum1.261424ms/66 page reads; reverse maximum2.405771ms/83 page reads.
All recorded read counts satisfy the per-source bound. Reverse decoded counts
in that immutable packet are unavailable (zero counter); the later counter
correction does not change the skip path. Reopen took911.421308s and close
1.341952s. The service exited0 and restored raw permissions. This checks the
retained data after reopen; it does not recreate the lost snapshot pins, replace
the full workload, or justify a before/after throughput ratio.
