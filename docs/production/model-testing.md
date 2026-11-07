# Reference model and recovery tests

The retained-WAL reader also has a directed buffered/unbuffered equivalence
test (`wal_read_buffer`). It checks callbacks and values, page boundaries, short
reads, interrupted reads, checksum rejection and descriptor cleanup. Its
1,977,051-byte fixture needs 31 reads with the existing 65,536-byte allowance,
versus 20,003 direct reads. The caller supplies the existing WAL byte threshold;
the reader adds no independent tuning setting. The complete-frame generated-input
target compares both reader paths under strict and tolerant-tail policies.
Native tail/coverage/replay and Directory/pool process-crash checks accompany it.

Run-metadata count validation also checks the minimum encoded bytes available
before reserving arrays. `runmeta_input_bounds` intercepts oversized allocation
requests in the test executable: the prior reader attempted 32/160/96 GiB and
48 MiB allocations from tiny checksummed fixtures. The corrected reader reports
corruption before those allocations and leaves the prior metadata unchanged.
The complete-file model includes these within-format-limit counts on Directory
and pool storage. Existing streaming, fragment, compatibility, extent and range
ownership cases also pass with the correction.

The metadata input corpus additionally contains twelve real files from the
qualified pinned-main and current rewrite fixtures (versions 3 and 8), represented
by 24 raw/checksum-repaired seeds. A native verifier requires successful decoding
of every seed. Test-owned sparse files preserve the loader's physical-extent
checks using recorded SST sizes; they do not stand in for SST record tests.
The expanded seed pass and 100,000 generated inputs passed in
`historical-runmeta-corpus-v2`; all original fixture files retained their hashes.
The metadata/codec/heap objects use ASan/UBSan, with other dependencies native.

Complete SST reader checks also reject lengths exceeding buffered bytes plus
the remaining physical run before allocating output storage. Sixteen one-page
fixtures previously attempted 4,294,967,295-byte allocations; the test interceptor
refused those requests without allocating. Eight valid values spanning refills
and multiple SST files remain accepted. Thirty-two zero-padding cases check
legacy five-byte and typed ten-byte framing on both reader entry points. An
overlong legacy zero previously looked like clean padding only to `NextView`;
both paths now reject it. Evidence: `record-input-bounds-v1` and
`record-reader-qualification-v3`. No record-size tuning limit was introduced.

These are small correctness fixtures, separate from representative benchmarks.
They reuse the column-family fixture: 8 MiB memory budget, two fixed memtable
shards, 256 KiB memtables, two flush/compaction workers, K=2, and 12 routing bits.
Pool cases use a 256 MiB prewritten file. No case uses a raw device or changes
the benchmark profile. Keep their logs and database artifacts together on the
artifact filesystem.

`test_stress_mixed` runs a timed workload with 32 or more callers sharing one
database and three column families. Each caller owns a separate key range and
an independent exact model. It mixes puts, deletes, merges, cross-family batches,
optimistic/pessimistic transactions with savepoints and rollback, range deletes,
snapshots, bounded forward/reverse iterators and multi-get. Callers also observe
each other's single-writer version stamps and reject backwards latest reads.
An operation count here means a completed model step; a step may make several
database API calls. The separate concurrent model above covers conflicting
transaction outcomes.

Flush and compaction run concurrently whenever written bytes advance by the
existing fixture memory budget. Retained snapshots and final per-caller models
are checked, followed by flush and reopen verification. Every caller must cover
all twelve operation kinds. `run_stress_mixed.py` additionally requires a completed
concurrent maintenance cycle, applies a timeout, and retains logs and database
artifacts. Seeds reproduce each caller's choices, not an exact thread schedule.

```
test_stress_mixed FRESH_ROOT SEED SECONDS THREADS KEYS_PER_THREAD VALUE_BYTES directory|pool
```

On 2026-11-07, short checks exposed two concurrency problems: a snapshot could
outlive its protected active owner while draining earlier writers, and compaction
could wait for writer admission ownership needed to release pipeline memory.
Directed tests fail on each prior implementation. With both corrections, the
15-second Directory/pool cases passed 10,866/15,395 model steps, five/eight
concurrent maintenance cycles, and final reopen checks. The 30-minute acceptance
run then stalled at 195,765 steps and 104 maintenance cycles. Manual compaction
had skipped an empty trailing buffer without marking its generation closed;
compaction waited for a slot that could never arrive. The directed
`manual_generation_closure` test covers empty/absent buffers, WAL on/off,
writer-lock independence and reopen, and fails on the preceding core.
Ingestion closure and manual compaction recovery checks also pass with the fix.
The corrected short Directory/pool cases passed 10,447/15,455 steps and five/eight
maintenance cycles. The corrected 30-minute run then passed 1,195,654 model steps
and 642 concurrent maintenance cycles across 32 callers, including all twelve
operation classes per caller and final model/reopen verification. It finished in
1,809.07 seconds including final verification, with no worker or maintenance
errors. The resource sampler observed RSS between 113.7 and 133.8 MiB after the
first five minutes; sampled process high-water RSS was 140.3 MiB. Evidence is in
`mixed-stress-v4/assessment.json` under the continuation artifact root. This
satisfies the bounded 30-minute concurrency gate, not the separate 24-hour or
representative-performance gates.

The three directed concurrency regressions also passed with whole-engine TSan
on the final corrected core (`manual-generation-closure-v1/tsan-final-v2`), without
suppressions. This is a focused check of snapshot rotation, GC progress and
manual generation closure. The separately recorded full-suite lock-order warning
in unchanged snapshot-reader setup remains visible; that suite is not marked PASS.

`test_model_random` compares public operations with an independent ordered-map
model. It covers binary keys/values, snapshots, point and multi-get, bounded
iterators, forward/reverse traversal and seeks, puts/deletes/range deletes/merge,
serialized cross-family batches, optimistic/pessimistic transactions,
savepoints/rollback, family drop/recreation, flush, compaction and graceful reopen.
Snapshot models retain historical family identities. Each failure retains its
seed, exact operation, complete replay trace and database.

The driver's operation counter counts generated test steps, not individual
database calls. Its 13 selection slots include one each for forced flush,
compaction, reopen, full verification and family drop/recreation. Full
verification reads every domain key, walks both iterator directions, and checks
forward/reverse seeks across three families and retained snapshots. Reopen
verifies both before and after closing the database. In `model-scale-v1`, seed
10001 took 66.388 seconds for 2,002 steps, including 179 reopens, 149 flushes,
149 compactions and 130 family replacements. The recorded 15.3676-day estimate
multiplies that single sample to the plan's 40 million steps, assuming serial
execution. It is neither a measured full-campaign duration nor a demonstrated
minimum runtime; no per-step timings establish the cost breakdown. The full
matrix remains unexecuted. Following the user's 2026-11-07 direction, its volume
target is deferred rather than treated as a required long-duration readiness
gate. Retain the bounded model and directed recovery evidence; run sustained
production traffic for hours with a few database closes/reopens at stage
boundaries and final verification. Ordinary background flush/compaction remains
enabled. The production campaign does not replace focused checks of transaction,
snapshot, atomicity or crash semantics and does not authorize machine shutdown.

`test_model_concurrent` adds bounded overlapping transaction combinations to
the existing transaction and relational workload tests. Its four round types
cover competing optimistic commits, independent commits, serializable reads
retained across savepoint rollback, and optimistic validation after a pessimistic
commit. Each round also runs an ordinary cross-family batch (including range
deletes), flush/compaction and a snapshot reader. Transactions mix puts, merges,
deletes and rolled-back private writes across three families. Pinned snapshots
and transaction iterators are checked after publication, then the final database
is checked again after clean reopen.

An independent map model enumerates the permitted complete publication states
before workers start. Every observed snapshot must match one whole state; commit
results must match the round's conflict requirements. The test records its
generated program, worker begin/end events and commit outcomes. Replaying the
program preserves its inputs and explicit ordering constraints; it does not
reproduce an exact operating-system thread schedule.

```
test_model_concurrent FRESH_ROOT SEED ROUNDS KEYS MAX_VALUE_BYTES directory|pool
test_model_concurrent --replay TRACE_JSON --root FRESH_ROOT
```

Eight Release cases passed on 2026-11-07: two seeds, Directory/pool-file and both
routing paths, 16 rounds each (128 rounds, 1,038 concurrent snapshot observations),
plus program replay. Four `model_concurrent_` CTest entries retain fresh artifacts
and explicit timeouts. This extends combination coverage; it is not an exhaustive
arbitrary transaction-history checker or a repeated transactional benchmark.

```
test_model_random FRESH_ROOT SEED OPS KEYS SNAPSHOT_SLOTS MAX_VALUE_BYTES v1 directory|pool wal|nowal
test_model_random --replay TRACE_JSON --root FRESH_ROOT
```

`tests/minimize_model_failure.py` can reduce a recorded failure with explicit
attempt and time budgets. It counts only the same reported error as reproduction;
timeouts, signals and unrelated failures do not qualify. A nonreproducing original
trace is reported as `NOT_REPRODUCED`. This is bounded reduction, not proof of a
globally minimal trace. The minimizer has not yet been qualified against an
observed engine failure.

`test_crash_model` forks before opening the database. The writer sends BEGIN and
ACK events to the parent around each atomic write program. The parent sends
SIGKILL after the selected acknowledgement count, drains the remaining pipe
events, and verifies the actual termination signal. Recovery must match one
complete model prefix at or after the last acknowledged synchronous operation
and no later than the last submitted operation. The upper bound includes a
possibly completed operation whose response was lost. A partial batch or
transaction cannot match. This checks process crash, not loss of device writes.

```
test_crash_model FRESH_ROOT SEED GENERATED_OPS KEYS MAX_VALUE_BYTES directory|pool KILL_AFTER_ACKS TIMEOUT_MS
```

`test_power_loss_model` links a test-only physical-write interceptor. Its
before-image overlay records 4 KiB pages changed since each file's last successful
sync. At a selected dirty sync boundary it restores all pending pages, a seeded
subset, or part of one page, persists that simulated crash image and exits
without database shutdown. The receipt must show an actual changed page was
restored. The database must retain the acknowledged synchronous batch and recover
either the previous state or the complete pending cross-family batch/transaction.
Pool cases select both data and catalog sync boundaries.

```
test_power_loss_model FRESH_ROOT directory|pool drop|subset|tear batch|transaction DIRTY_SYNC_BOUNDARY SEED
```

The separate `power_loss_overlay_contract` test proves that a completed sync is
never rolled back when a later partial-page write uses an aliased descriptor.
It checks full loss, retained/lost pages and torn-page behavior independently of
the database. The interceptor is linked only into these test executables; engine
libraries and production binaries contain none of its code.

Run the registered cases with CTest selectors `^model_random_`, `^crash_model_`
and `^power_loss_`. Each wrapper creates a fresh directory and prints the retained
artifact location. All cases are serial and have explicit timeouts. The existing
benchmark lock must also exclude external builds/tests/benchmarks when running
qualification.

Bounded qualification completed on 2026-11-06: eight 202-operation mixed-model
cases across Directory/pool, WAL on/off and both routing paths; six process-kill
cases; eighteen WAL page-loss cases; and three overlay-contract modes. These
results do not complete the production plan. Subsequent bounded concurrency,
interrupted-upgrade, registry and flush coverage is recorded below. Larger seed
campaigns, broader compaction/crash boundaries, historical file-parser coverage
and long-running resource assessment remain separate gates. The physical interceptor does not
model namespace persistence, mmap writes or actual device failure.

`test_registry_power_loss` adds pool-backed column-family creation and
drop-intent publication to that physical-write model. Eighteen cases passed on
2026-11-07: create/drop, full/subset/torn-page loss, and three dirty sync
boundaries. Every case injected actual changed-page loss, retained the previously
acknowledged families and values, and passed a second clean reopen. In this
campaign the interrupted operation recovered its previous registry state in
all eighteen cases; no completed pending publication is inferred from them.
The pool's file creation/rename records live in its physical catalog, so this
coverage does not establish Directory namespace persistence or asynchronous
flush-write loss behavior. Run the registered `^power_loss_registry_` cases or:

```
test_registry_power_loss FRESH_ROOT create|drop drop|subset|tear DIRTY_SYNC_BOUNDARY SEED
```

Eight `registry_directory_` cases also passed on 2026-11-07. The test-only
filesystem wrappers construct lost/partial temporary registry files and the
namespace images before/after registry rename. Recovery must match the selected
image exactly, retain all acknowledged values and pass a second clean reopen.
Both create and drop recover their new state in the retained-rename cases and
their old state in the other cases. This is bounded registry namespace coverage,
not a general filesystem persistence emulator. Evidence: `registry-directory-loss-v2`.

The three `power_loss_flush_` cases passed on 2026-11-07 in
`flush-power-loss-v2`. They label actual SST writes through test-only
logical-file wrappers, then use the physical overlay to lose full/subset/torn
pages at the first sync with pending SST data. A receipt must show real data
pages were lost; merely interrupting file creation cannot pass. These cases use
the existing pool fixture and require the complete acknowledged model and a
second reopen. The receipts show nine, six and one actual data pages restored
for full, subset and torn-page loss respectively. All acknowledged values and
the second reopen passed. Six overlay contracts and the retained eighteen WAL
and eighteen pool-registry cases also passed with the extended interceptor.
This covers the selected Flush boundary, not arbitrary compaction or device
failure. Current asynchronous SST writers issue
ordinary storage `write`/`pwrite` calls; the engine's io_uring paths issue reads.
No nonexistent io_uring write path is counted as an untested production writer.

The six `power_loss_compaction_` cases extend this overlay to actual compaction
output. Setup synchronously acknowledges cross-family puts, deletes, merges,
range deletes and reinserts, then flushes, closes and reopens before arming loss.
The reopened active memtable is empty, so the subsequent SST data writes belong
to compaction. Drop/subset/tear modes interrupt its first or second dirty data
sync. All six cases passed with the exact three-family model and second reopen
in `compaction-power-loss-v1`, using the final qualified native core. The receipts
show 21/6 lost pages for full drops, 11/4 for subsets and one torn page at each
boundary. The three existing Flush cases also pass on that executable.

Run `tests/run_flush_power_loss.py --binary ABSOLUTE_BINARY --parent ARTIFACT_ROOT
--operation compaction --mode drop|subset|tear --boundary 1|2`, or the six CTest
entries. These checks preserve the existing small pool fixture and do not use
the raw benchmark device. They cover the selected output syncs; arbitrary source
retirement, directory/device persistence and every crash boundary are not implied.

## Complete-file input checks

`test_file_input_model` uses the production readers with actual Directory and
pool-file inputs. It checks WAL frames, current range-only run metadata, range
sidecars, the namespace registry and OPTIONS files. Seeded truncations and bit
changes test integrity checks; recomputed checksums around invalid counts,
lengths and option values exercise structural validation. Invalid inputs must
report corruption, preserve the checked existing output state and remain
unchanged on disk. Malformed CURRENT_OPTIONS pointers are checked separately.

WAL cases retain a complete first batch before a damaged second frame. Both
strict and tolerant-tail policies must preserve the allowed complete prefix;
no callback may receive an incomplete or altered batch. Damage preceding a
later valid frame and checksummed oversized lengths must be rejected. Each
replacement image is synced before reading so the small pool can reclaim
durably retired extents between mutations.

```
test_file_input_model FRESH_ROOT SEED CASES_PER_FORMAT MAX_VALUE_BYTES directory|pool
```

The `file_input_model_` CTest entries use fresh directories and explicit
timeouts. Retained status includes seed, dimensions, backend and failing phase;
the failing image remains available. These bounded reader checks complement
the existing DB-open/recovery cases. They do not constitute complete historical
metadata-version, SST/page decoding or arbitrary crash-image coverage.

## Upgrade from the pinned main revision

`legacy_upgrade_probe.cpp` builds against the pinned producer revision
`2acfe68e0e8397decf969c46c7cfc0e9e1d6255b` and the current engine. The current
target is `legacy_upgrade_current`, with `AXIOM_UPGRADE_READER=1`. Build the old
probe separately against that revision; do not substitute a current producer.

```sh
python3 tests/run_legacy_upgrade.py \
  --old /absolute/path/to/legacy_upgrade_old \
  --current /absolute/path/to/legacy_upgrade_current \
  --output /absolute/path/to/fresh-results --keys 1000000 \
  --phase-timeout-seconds 180 \
  --old-commit 2acfe68e0e8397decf969c46c7cfc0e9e1d6255b
```

The controller compares effective fixture settings before creating databases.
It preserves the old files and per-key checksums, opens copies with the current
engine, verifies every original key, updates and adds records, compacts, checks
the rewritten record/page formats, and reopens for another complete check.
Directory and pool-file cases passed with one million original records each on
2026-11-06. This covers cleanly closed legacy native key spaces; it does not
cover public namespace migration.

Six interrupted upgrades passed on 2026-11-07 in `interrupted-upgrade-v5`:
Directory and pool, before and after actual compaction output registration and
with a partially filled L0 generation. The preserved
million-key old fixtures are copied and rewritten with identical values, so the
reference remains exact despite the old producer using WAL-off. The current
engine then verifies every original key, updates/adds records, rewrites all live
runs to the current format, and reopens for a complete check. Golden and crash
images remain sealed and unchanged.

The pinned old library is unmodified. Its probe uses the test-only
`AXIOM_UPGRADE_INTERRUPT_WRAPPER=1` definition and links
`--wrap=_ZN5axiom17BucketIdAllocator20RegisterCompactedRunEjmmRSt10error_codebSt8optionalItE`
and `--wrap=_ZN5axiom17BucketIdAllocator16NotifyL0CompleteEj`.
The wrapper records the reached boundary and exits immediately before the real
call or after its successful return. Four receipts identified an early
fragment registration (`complete=false`). The two L0 cases make one same-value
write and force a flush; their receipts require exactly one completed slot
(slot 0, span 1) in the existing K=2 generation before interruption. All six
cases passed the full original-key model, current-format rewrite and reopen.
These are selected fragment and open-L0 boundaries, not exhaustive coverage of
fragment publication or source retirement.
The prior attempt using fold-specific hooks never reached its crash point and
remains a failed test attempt, not recovery evidence.

```sh
python3 tests/run_interrupted_legacy_upgrade.py \
  --old /absolute/path/to/wrapped_legacy_upgrade_old \
  --current /absolute/path/to/legacy_upgrade_current \
  --golden-qualification /absolute/path/to/clean-upgrade-results \
  --output /absolute/path/to/fresh-interrupted-results
```

## Long-running reliability test

The current sustained campaign uses production traffic at 1B, then 5B and
conditionally 10B records, with a few database process boundaries. Its identity
and results are tracked in `continuation/ACTIVE.md`. The small model controller
below is retained as a correctness-test tool, not the current remote production
load or a requirement to repeatedly reopen throughout the sustained campaign.

`test_model_soak` repeats seeded mixed operations against the same independent
reference model. `run_model_soak.py` periodically synchronizes acknowledged
writes, saves the reference state, kills its own worker, and verifies recovery.
It also creates saved database copies and opens each copy for model verification.
Status, seeds, operation counts, resource observations and failures are retained.
The controller stops on the first failure and does not restart a failed run.

```sh
python3 tests/run_model_soak.py \
  --binary /absolute/path/to/test_model_soak \
  --output /absolute/path/to/fresh-results \
  --lock-file /absolute/path/to/test.lock --backend pool \
  --duration-seconds 86400 --crash-seconds 1800 --checkpoint-seconds 3600 \
  --command-timeout-seconds 180 --operations-per-cycle 200 \
  --keys 16 --snapshots 2 --value-bytes 12000 --seed 103 \
  --cycle-period-seconds 1
```

The 16-key domain per family and 256 MiB file-backed pool are intentionally small
correctness fixtures, not a large-data performance measurement. The timing
options control test scheduling, not database configuration. Run a short check
that actually completes both recovery and saved-copy verification before the
long run. Use a persistent service on the separate test machine so an SSH
disconnect does not stop it. Record its unit, PID, input hashes and output path.

Even a successful final state, `PASS_FUNCTIONAL_RESOURCE_REVIEW_REQUIRED`, needs
review of RSS, live model size, file counts and allocated/reserved space over
time before accepting the resource behavior. Short checks establish only that
the test machinery works. Parser input tests and their coverage limits are
documented in [tests/fuzz/README.md](../../tests/fuzz/README.md).
