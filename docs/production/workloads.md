# Graph and relational workload qualification

The graph and relational drivers use the public Axiom API and a shared RocksDB
adapter. Functional qualification and representative comparisons ran on
2026-10-07. The completed [sustained mixed relational comparison](../../bench/workloads/results/20261007-relational-mixed.md)
passed both engines' native/model/reopen validation: Axiom 18,419 versus RocksDB
9,654 committed transactions/s over 30 measured minutes after 10 minutes of
retained warmup. StockLevel latency, overall p99 and lifecycle gaps remain.
The [graph report](../../bench/workloads/results/20261007-graph.md) and
[historical relational diagnostics](../../bench/workloads/results/20261007-relational.md)
preserve earlier results, rejected designs and qualification evidence.
Small-fixture timings are not performance comparisons.

The frozen production profile remains `bench/workloads/snapshot_production_profile.json`,
SHA256 `bcbdf83efc5ba8e431ee6a33b2737505fe74e9b6c1128e62e531f979487cb234`.
Engine resource settings, allocators, devices, WAL policy and caller counts have
not changed. Fixture settings cannot be selected for a representative run.
The cold public-options mapper is also used by `DB::Open`; native preflight
must match every recorded field before creating or opening a database.

## Graph data and operations

`axiom-graph` and `rocksdb-graph` load directed cyclic adjacency lists and vertex
properties. Vertex keys occupy 9 bytes; edge keys occupy 21 bytes and encode
vertex, label and neighbor. Values are deterministic byte payloads. The proposed
1,000,000,000-record case has 9,900,991 vertices and 990,099,009 edges, with a
maximum out-degree of 100 and a partially populated final adjacency list.
Values are 128 bytes. This is a LinkBench-style access pattern, not a claim of
implementing the complete LinkBench benchmark.

Measured phases are load, vertex Get, adjacency scans of 10 and 100 edges, and
traversals of those lengths that also fetch neighboring vertex properties.
Results distinguish API calls per second from records returned per second.
There are 16 load callers and 96 read callers, with 60 seconds per read phase.
Independent point/order checks cover every key in the small fixtures; the
representative case explicitly samples 10,000 keys before and after reopen.
Query results themselves are checked during every measured operation.

## Relational data and transactions

`axiom-relational` and `rocksdb-relational` store nine table types and a secondary
index using the reference table/tuple encodings. These are actual structured
rows. Integer fields occupy a count byte followed by little-endian 64-bit
values, padded to the configured payload length. Index and NewOrder queue
entries have empty values.

| Table or index | Stored information |
|---|---|
| Warehouse, District | Payment totals and the next order ID |
| Customer | Balance, payment count and delivery count |
| Item, Stock | Price; stock quantity, units ordered and order count |
| Order, OrderLine | Customer, carrier, line count; item, quantity, amount and delivery state |
| NewOrder, History | Pending delivery key; committed payment information |
| Order-by-customer index | Customer tuple and ordered order ID |

The proposed scale derives 1,922 warehouses from a 1B-record target. Each has
10 districts, 3,000 customers and initial orders per district, 100,000 stock
items, and 10 lines per order. The shared item table has 100,000 rows. This gives
**999,561,142 physical records: 941,901,142 table/queue rows and 57,660,000 index
entries**. Nonempty payloads are 128 bytes.

The original diagnostic driver executes separate NewOrder, Payment, OrderStatus, Delivery and
StockLevel phases. It measures 16 concurrent callers for modifying transactions
and 96 for read transactions. Each phase must satisfy both60 seconds and10,000
attempts, so a sufficiently slow arm runs longer. This is a TPC-C-style
functional workload, **not a TPC-C-compliant benchmark or a standard mixed
TPC-C transaction stream**. Isolation is snapshot reads with tracked point
write conflicts; the district row protects delivery/order allocation predicates.
RocksDB uses its optimistic transaction API for this driver and ordinary DB for
the graph driver; neither choice changes the approved resource options.

Throughput counts successful transaction commits. Attempts, conflicts, empty
deliveries and attempted/committed latency distributions are separate fields.
The workload checks stored order and payment aggregates against committed
transaction totals, then repeats relation checks after clean reopen. It keeps
no database-sized reference model. Load, flush, close, reopen, process I/O,
peak RSS and engine resource samples remain visible as separate results.

The sustained driver uses the same transaction definitions with one pool of
16 continuous callers, attempted weights 45/43/4/4/4, seed 20261007, 600 seconds
warmup and 1,800 seconds measurement. There is no flush, restart or reset at the
boundary. Warmup outcomes and one-second sampling remain in the results.
Production validation checks exact committed counters and 10,000 sampled
relations; full History checks belong to the bounded correctness fixtures.

## Qualified evidence

All packets are under `/mnt/nvme1/`:

| Gate | Evidence |
|---|---|
| `axiom-semantic-ops-gate127.20261007.875dscpe` | Both engines: graph fixtures of 1,009, 10,101 and 100,003 records, empty payloads, partial adjacency, full point/ordered-scan models and reopen |
| `axiom-semantic-ops-gate128.20261007.oq2hm6y0` | Both engines: independent relational oracle, all five transactions, snapshots, partial-operation rollback, conflicts, forward/reverse scans and reopen |
| `axiom-semantic-ops-gate129.20261007.utqed8ep` | Both engines: concurrent 99- and 647-record relational fixtures, commit accounting, stored totals, validators and production preflight |
| `axiom-semantic-ops-gate130.20261007.bvmqkx75` | Seven core tests: options, backup/checkpoint on both routing paths, and retained-root/child pool isolation on both paths |
| `axiom-semantic-ops-gate131.20261007.yqobx9co` | Latest adapter: private pool mount ownership, collision refusal and reopen; both drivers/engines; all four exact production preflights |
| `axiom-semantic-ops-gate132.20261007.l52_2832` | Seven runner failure tests; frozen binary/library/source packets and side-effect-free readiness checks |

Gate125 found stdout pollution in the graph harness; native model checks passed,
and existing JSON-output redirection fixed the format. Gate126 found a RocksDB
fixture stall from unnecessarily using its transaction wrapper during graph
load. That wrapper retains memtable history. Selecting ordinary DB for graph
fixed the stall without changing memory or worker settings; gate127 passed.
These rejected attempts remain preserved and are not representative results.

## Prepared representative comparison

The immutable packets are:

- `/mnt/nvme1/axiom-relational-prepared.20261007.l52_2832`
- `/mnt/nvme1/axiom-graph-prepared.20261007.l52_2832`

Each contains the two qualified binaries, source hashes, native configuration,
commands, validators, compilation receipts and shared-library hashes. The runner
refuses file/library/configuration drift, an untracked service, insufficient
headroom or a previously attempted comparison. It serializes the whole pair
with the existing benchmark lock. RocksDB retains the existing filesystem
calibration brackets. No calibration writes target the live raw pool.

Axiom uses a new child directory inside the existing 2-TiB raw pool. The retained
post-v3 database at the pool root is neither replaced nor loaded by the driver.
Private-pool tests proved root files remained byte-identical during child
writes, deletes and compaction, then reopened both namespaces successfully.
The runner has no format/discard path. Device identity and permissions are
checked; raw ownership returns to `root:disk 0660` after the native child exits.

At 01:10Z, the stopped rejected-configuration run `aupltuug` had its 2,942 SST
files reclaimed under the standing benchmark-data disposal permission. Its
8.2 GB of other database metadata and all logs/source/results were preserved
and checksummed. Receipt: that packet's `database-cleanup.json`. Filesystem free
space rose to 511,614,554,112 bytes, above the unchanged 400-GiB launch gate.
No retained raw data was accessed. Each later arm must still pass that gate;
these packets do not authorize cleanup or weaken the required headroom.

The author clarified evaluation authorization on 2026-10-07 and directed the
comparison to run. The relational pair launched at 03:30:39Z in
`axiom-ycsb-eval-static-relational-l52-2832.service`, main PID 3256485, with Axiom
native PID 3256530/start ticks 175424145. Its Axiom arm passed. The first RocksDB
Open failed before loading because its parent directory was absent; a separately
recorded continuation created only that parent and ran the first actual RocksDB
measurement, which passed along with post-calibration at04:02:57Z. Both the
original failed setup receipt and successful continuation remain preserved.

The shared-generation Axiom candidate launched04:20:48Z in
`axiom-ycsb-eval-relational-shared-2c27aqfs.service`, main3317963,
native3317997/startticks175725049, packet
`/mnt/nvme1/axiom-relational-shared.20261007.2c27aqfs`. The runner validates and
hash-binds the completed RocksDB control without launching it again. Only the
already-bound private namespace identity differs in the effective settings.
Gate133 passed19 core checks; gate134 added capacity/rejection and relational
fixture/preflight qualification; gate136 passed12 runner tests and readiness.
The400GiB headroom gate remains unchanged. See ACTIVE.md for the authorized
retired WiredTiger WAL cleanup receipt that recovered scratch space.

Graph follows the transaction fix and its representative validation. No renewed
permission request is needed for
these first equivalent-functionality evaluations. Settings remain unchanged.

The tracked wrapper writes `tracked-service.status` and `comparison.json`; stop
only through the existing timestamp/PID-bound guard. No stop request exists.
Large-run results must pass both native checks and the corresponding Python
validator before any performance claim.

Remaining M7/M8 work includes logger/metrics integration, background-error and
shutdown/cancel behavior, configuration consolidation, C API/binding coverage,
the complete micro suite and representative performance acceptance. These
fixtures and prepared packets do not complete the production-readiness plan.


2026-10-07T05:02Z: Shared-generation candidate completed PASS04:31:49Z; see
results/20261007-relational.md under bench/workloads. Per-key/shared-start
candidate now RUNNING at /mnt/nvme1/axiom-relational-perkey.20261007.2eogyqw9
after gate137/138. Profile measured exclusive BeginTransaction registry waits
as the dominant caller stall. Current exact identities/status: ACTIVE.md.

CURRENT 2026-10-07T05:44Z: Snapshot/index candidate RUNNING.
Packet /mnt/nvme1/axiom-relational-snapshot.20261007.zfe_qq7p;
unit axiom-ycsb-eval-relational-snapshot-zfe-qq7p.service, main3396505,
native3396539/startticks176221387, started2026-10-07T05:43:31Z.
No stop request. Serial benchmark lock held. No engine/harness edits, builds or
tests during this representative arm. Monitor load, five transaction phases,
validation, reopen and cleanup; reuse retained Rocks l52_2832 output/receipt.

Gate139 uf19cvcd PASS26core tests; final gate140 zfe_qq7p PASS10scan/memory
regressions, both-engine relational fixtures, exact aggregates/reopens and
production preflights. Configuration unchanged; readiness550343323648free bytes
against429496729600required. Candidate removes fixed-snapshot publication retries,
enables budget-accounted ordered memtable views, and restores direct bounded
Scan with its actual limit (existing I/O/corruption tests unchanged).
All index arrays, control owners, run vectors, merge/sort scratch and reader-
retained views remain charged in existing shard resident limits, with flush
workspace preserved. Budget refusal falls back to old index plus tail.
No performance acceptance yet; modifying transaction throughput, remaining
commit preparation serialization, graph and parent M3–M8 work remain open.
