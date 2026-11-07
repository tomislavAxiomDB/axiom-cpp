# Relational layer validation and comparisons

The library and its contract are described in
[`docs/relational_layer.md`](../../docs/relational_layer.md). Link
`axiom_relational` and include `axiom/relational.h`.
The completed qualification and measured costs are in
[`docs/relational_layer_results.md`](../../docs/relational_layer_results.md).
The subsequent MyRocks/RUM extension and its resource mapping are in
[`docs/relational_myrocks_comparison.md`](../../docs/relational_myrocks_comparison.md).
The same-version InnoDB extension is documented in
[`docs/relational_innodb_comparison.md`](../../docs/relational_innodb_comparison.md).

The MyRocks adapter is optional: add `-DAXIOM_RELATIONAL_MYROCKS=ON` and provide
`AXIOM_RELATIONAL_MYROCKS_INCLUDE_DIR` / `AXIOM_RELATIONAL_MYROCKS_LIBRARY` for
the MariaDB Connector/C headers and library. `compare_myrocks.py` checks its
complete business-operation trace against a retained PASS order fixture, then
checks concurrency, duplicate constraints, rollback and real server restart.
It takes `--packet`, `--binary`, `--root`, `--oracle` and optionally
`--resource-profile`. The representative `run_myrocks.py` requires a sealed
resource profile and rejects effective configuration drift before loading.
`compare_orders.py --postgres-resource-profile PROFILE` qualifies PostgreSQL's
explicit resource mapping. Fixtures never authorize a different workload scale
or configuration in representative runs.

The same optional MariaDB build supports `innodb`. Pass `--engine innodb` and
the explicit InnoDB resource profile to `compare_myrocks.py`; the shared runner
selects `InnoDBRuntime` from the sealed plan's engine field. InnoDB reuses the
SQL schema/procedures with only the table engine substituted. Its mapped buffer
pool, redo capacity, native workers, allocator and durability settings are
verified before loading and on restart. Add `--innodb-packet PACKET` to
`summarize_rum.py` only after the full representative lifecycle passes.

The SQLite order adapter is optional: add `-DAXIOM_RELATIONAL_SQLITE=ON` and
provide `AXIOM_RELATIONAL_SQLITE_INCLUDE_DIR` and
`AXIOM_RELATIONAL_SQLITE_LIBRARY`. It uses prepared native C API statements,
strict tables, composite primary keys without rowids, four secondary indexes,
and nine immediate foreign keys. Every caller owns its connection; SQLite
provides writer admission without a separate harness mutex. Whole load chunks
are bounded by the effective native per-connection cache allowance. Mixed
failed attempts are counted and are never retried by the harness.

`sqlite_native_profile.json` records the new SQLite 3.54.1 profile: a real disk
file, WAL/FULL, foreign keys enabled, native cache/checkpoint defaults, a five
second native busy timeout, and measured uncapped service memory with no swap.
The private upstream library avoids changing the installed runtime. This release
includes the [WAL reset race fix](https://www.sqlite.org/wal.html); the earlier
Python semantic fixture's SQLite version is a separate recorded dependency.

`compare_sqlite.py --packet DIR --binary BIN --sqlite-library LIB
--sqlite-profile PROFILE --oracle-packet PASS_FIXTURE` checks the exact retained
business trace, every table and index, concurrent attempts, constraint failures,
rollback, new-process reopen and committed WAL recovery after abrupt exit.
`run_sqlite.py PLAN` requires the sealed full-scale plan and records cgroup
memory including filesystem cache, CPU, device I/O, final allocation and an
independent-process verification. A configured SQLite cache is not a cap on its
total filesystem-cache footprint.

## Library tests

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --target test_relational_layer
ctest --test-dir build -R '^relational_layer' --output-on-failure
```

Those four tests exercise WAL on/off and both routing modes. They use explicitly
bounded fixture settings, independent of the production benchmark profile. To
run with ASan/UBSan, use a separate Debug build with
`-DCMAKE_CXX_FLAGS='-fsanitize=address,undefined -fno-sanitize-recover=all'` and
`-DCMAKE_EXE_LINKER_FLAGS='-fsanitize=address,undefined'`.

## Cross-engine checks

`compare_semantics.py` sends identical typed-table operations to Axiom,
PostgreSQL and SQLite. `compare_orders.py` checks the five existing business
operations against native PostgreSQL SQL and the unchanged legacy Axiom
definitions. Both create fresh, owned scratch directories. PostgreSQL listens
only on a private Unix socket and is stopped after verification. They never
change a host PostgreSQL installation. The isolated runtime expects PostgreSQL
18 beneath the supplied package root; the SQLite check uses Python's SQLite
module and records its actual version.

The optional root CMake target `relational_protocol` is built when testing is
enabled. The order comparator requires libpq headers and a library. Its
dedicated build preserves the original workload's compile settings, including
`AXIOM_INSTRUMENT=0` consistently in the core and its callers:

```sh
cmake -S bench/relational -B build-relational -DCMAKE_BUILD_TYPE=Release \
  -DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=10 \
  -DAXIOM_TRLMAP_MALLOC_ENTRIES=OFF -DAXIOM_USE_JEMALLOC=OFF
cmake --build build-relational --target order_comparison test_relational_layer
```

For an extracted libpq package, pass its header directory through
`AXIOM_RELATIONAL_POSTGRES_INCLUDE_DIR` and its `libpq.so` through
`AXIOM_RELATIONAL_POSTGRES_LIBRARY`. Root diagnostic builds of `order_comparison`
are also available through `AXIOM_BUILD_RELATIONAL_COMPARISON`; their default
instrumentation differs, and the representative preflight rejects that mismatch.

```sh
python3 bench/relational/compare_semantics.py \
  --packet /fresh/semantic-fixture --axiom build/relational_protocol \
  --postgres-root /extracted/postgresql
python3 bench/relational/compare_orders.py \
  --packet /fresh/order-fixture --binary build-relational/order_comparison \
  --postgres-root /extracted/postgresql \
  --engine-profile /recorded/snapshot_production_profile.json
```

Run builds and tests under the repository's nonblocking benchmark lock when
using its shared benchmark machine. `compare_orders.py` obtains that lock
itself. Never interpret fixture elapsed times as comparative performance.

## Representative runs

`run_representative.py` consumes a sealed plan under its recorded user systemd
unit. It verifies source/binary/profile hashes and the exact effective Axiom
configuration before creating data. The executable rejects a change to the
established shape, operation mix, concurrency or durations. A sustained
production test explicitly sets `sustained_measurement_seconds` in its plan
and the same value in the mixed profile's `measurement_seconds`. It must be
at least 1,800 seconds; warmup and every other validated setting stay fixed.
Ordinary comparison plans retain the 1,800-second requirement. The output
labels the duration opt-in, and the controller requires the full requested
measurement before accepting the run. `test_sustained_profile.py --binary BIN
--plan PLAN` checks the native configuration guard without opening a database.
The controller
records process identities, cgroup memory including page cache, CPU and I/O;
PostgreSQL shutdown/restart is measured separately from reconnecting a client.

Current Axiom runs supply `raw_reset_formatter_manifest`, invoking the established
full-device discard and empty-pool verification under the benchmark lock, after
configuration preflight. The native workload rejects a nonempty fresh pool and
requires its own database metadata when reopening. All artifacts remain on the
separate filesystem. `test_semantic_storage FRESH_ROOT` checks empty-start,
dirty-pool refusal, capacity mismatch and same-database reopen on a small pool
file without touching a raw device.

The historical 2026-10-27 evidence packet is
`/mnt/ebs-archive/axiom-relational-layer.20261027`. Each arm has its exact
`plan.json`, `launch.json`, `tracked-service.status`, process identities, raw
results and summary. `seal.json` identifies the immutable tested inputs. The
raw Axiom pool retained its pre-existing 5,905 entries; that run verified their
identities and used only a fresh child namespace. The user's later full-device
clearing rule supersedes that retained-pool procedure. SQL files use a fresh owned
directory. Completed database images are retained for result review.

Read progress with `monitor.py PACKET`. Stop a requested active arm only through
the repository's `stop_tracked_ycsb_run.sh`, with its exact unit, controller PID
and the timestamp of that stop request. A completed fixture, load or one arm
does not complete the full comparison.

After both arms pass, `summarize.py CAMPAIGN --baseline PRIOR_TX_PACKET
--output REPORT.json` derives the comparison from archived events. It reports
committed throughput, conflict rates, latency distributions, maintenance times,
whole-group memory and CPU, and both devices' host-wide I/O counters. Memory
peaks distinguish the measured phase from the entire lifecycle; the PostgreSQL
client's RSS alone is not its database footprint. Different actual footprints
and storage paths remain explicit comparison limits. This script does not
reopen a database or rerun a workload.
Use `--axiom-packet PACKET` when a rejected first launch has a separately
recorded replacement. For this campaign the completed Axiom arm is
`representative-axiom-r1`, using `plan-executable.json` and the extended manifest
`launch-correction-1/seal-complete.json`. The original rejected arm remains
available for inspection.

The subsequent MyRocks campaign is
`/mnt/ebs-archive/axiom-myrocks-relational.20261028`. Its PostgreSQL replacement
uses `bounded-postgresql-v1`: the controller requires the declared hard cgroup
cap, no soft throttle and no swap before database creation. The native preflight
also rejects an invalid policy or a policy for the wrong engine. This changes
the total allowance, including filesystem cache; SQL buffers and worker policies
remain those recorded in the profile.

After the three completed arms pass, derive their RUM comparison with:

```sh
python3 bench/relational/summarize_rum.py \
  /mnt/ebs-archive/axiom-myrocks-relational.20261028 \
  --postgres-packet /mnt/ebs-archive/axiom-myrocks-relational.20261028/representative-postgresql-memory6g \
  --partial-postgres-packet /mnt/ebs-archive/axiom-myrocks-relational.20261028/representative-postgresql-memory9g \
  --output /path/to/comparison.json
```

The 9 GiB arm was stopped at the user's request. It remains a separate partial
observation; the summarizer compares only common complete 30-second windows
with the 6 GiB run and verifies that only the cap and run identities differ.
It cannot supply a completed latency or restart result for the interrupted arm.
Memory categories subtract shared memory from the kernel's `file` count before
reporting ordinary filesystem cache, avoiding double-counting the shared pool.
