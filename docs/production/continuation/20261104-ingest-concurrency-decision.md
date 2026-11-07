# Ingest write exclusion: dependency decision

Started 2026-11-04; qualification updated 2026-11-05. The production parent
objective remains active. Hull exclusion and replacement of the unconditional
SST drain have passed the focused native gates described below. Representative
live-ingest performance remains unmeasured. The earlier design sections retain
the investigation sequence; the qualification section records current status.
Root owns all builds, tests, measurements and their evidence.

## Observed dependency and evidence

`DB::IngestExternalFile` first calls `Database::PrepareExternalFile` under a
shared family lease. Copying, checksums and full record/witness validation
already precede the writer exclusion. The facade then enables native key
ownership and acquires one range covering the entire column family. That range
remains owned across:

1. `ForceFlushImpl(true)`: close the active L0 cohort, drain queued/in-flight
   flushes, and publish the durable WAL flush-coverage proof when WAL is enabled.
2. The short batch/active-set admission boundary: reserve an entire L0 generation
   and one sequence, and assign subsequent writes to the next generation.
3. Bucket admission, durable file installation, routing birth and insertion,
   marker commit and atomic metadata/route visibility.

All same-family writes therefore contend even when their keys are outside the
import. Existing `tests/test_ingest.cpp::Concurrency` deliberately holds
`before_commit`; it proves a different family can write, conflicting writes
cannot, old snapshots remain valid, and a new snapshot waits for the reserved
prefix. It does not test independent writes in the same family. The large
import measurement in `docs/production/cluster-primitives.md` does not isolate
this waiting time or establish a concurrency improvement for this candidate.

The actual owner of the long exclusion is the facade's family-wide transaction
range owner. The native batch/active-set locks are released before file and
route work. A generic global publication mutex is not responsible for that
long pause.

## Bounded change

While the existing validation pass examines actual point records and range
markers, retain the minimum affected encoded key and exclusive maximum affected
key in `PreparedExternalRun`. For a final point key `k`, `k + '\0'` is an exact
exclusive endpoint under the existing bytewise ordering. Range tombstones
contribute their existing exclusive end. Take the hull of both kinds; a valid
empty bundle remains a no-op.

Acquire one native range owner for that verified hull instead of the entire
family. No per-input-key ownership structure, extra input pass, format change,
setting change or read-path change is needed. The two retained endpoint strings
are bounded by input key lengths; existing per-file validation results already
contain the first and last point keys. A sparse import still excludes gaps
inside its hull. This proposal promises independent progress outside the hull,
not a lock for every disjoint input interval.

Keep the forced flush, generation/sequence reservation, route suppression,
durable marker, publication epoch and rollback implementation unchanged in this
candidate. This isolates the unnecessary key-space exclusion from the separate
flush-drain dependency.

## Required invariants

- The hull comes from decoded, checked records and every range endpoint, never
  an unchecked manifest claim or approximate metadata fence.
- Point writes, batches, range deletes and pessimistic/optimistic transaction
  publication intersecting the hull remain excluded until ingest publication
  finishes. Serializable scan validation retains its conservative global range
  ownership and mutation epoch behavior.
- The short family activation drains existing writers that previously bypassed
  key ownership. Family drop and close retain their established leases.
- All imported records retain one reserved sequence. Later writes outside the
  hull can complete without waiting for import I/O; newly requested snapshots
  still wait for the complete reserved prefix. Old snapshots see old values.
- The commit marker remains recovery authority. Precommit rollback resets only
  the private routing generation; postcommit errors still require reopen.
- Physical filenames, source ownership, WAL proof, storage backend, routing
  memory contracts, cohort geometry and resource settings remain unchanged.

## Focused acceptance

Extend the deterministic `before_commit` hold to require same-family progress
below/above the hull for ordinary writes, a point batch and a transaction;
require overlap to remain Busy and verify their sequence ordering afterward.
Add a pessimistic owner outside the hull that does not block no-wait ingest,
plus overlapping owners that do. Cover binary/empty point keys, the exact
exclusive maximum, range-only imports and a tombstone extending beyond the last
point. Retain the existing snapshot, shared-sequence, rollback, before/after
marker crash, WAL-on, TTL, multi-SST and both-routing-mode gates. Check reopen
after independent writes during import. A passing deterministic progress test
establishes the removed dependency, not a throughput claim.

The new public-only `tests/test_ingest_concurrency.cpp` covers these conditions
and can compile against the former implementation without private layout
dependencies. Every held import has an RAII release before futures are joined;
outside writes run in a separate future with a bounded progress observation.
The candidate changes only `include/external_run.h`, the validation endpoint
capture in `src/database_ingest.cpp`, and the facade lock request in `src/db.cpp`.

Root owns build/test execution and the benchmark lock. First demonstrate the
new same-family test's expected failure against the former implementation,
then qualify the bounded change. Representative performance evidence remains
separate and is not authorized by this decision record.

## Flush-drain dependency remains open

The historical explanation that an old memory hit always hides a newer disk
record no longer describes the implementation. `Database::GetOnce` compares
memory candidates with `published_record_max_seq_` and newer disk candidates;
`TombstoneGcBefore` includes active, queued and in-flight memory bounds.
Recovery replays original WAL sequences according to durable coverage, rather
than discarding records merely because an imported SST has a larger sequence.

Removing `ForceFlushImpl` still requires a separate, concrete replacement for
partial-cohort closure/drain and its WAL coverage/durability effects. In
particular, queued/coflush singletons must not wait forever for a sibling after
ingest advances the generation clock; an empty or absent active set must close
the earlier partial generation correctly. Existing WAL-off ingestion also
persists prior memory contents through this flush. Dropping that behavior
silently would change crash behavior. The current code-reading evidence is
sufficient to narrow the range owner, but not to delete the drain or describe
the broader ingest concurrency objective as complete.

## Next candidate: replace the global drain with a durability boundary

The next implementation should remove ingestion's call to `ForceFlushImpl`,
without changing public `Flush`/manual compaction behavior or any settings.
This is a source design, not qualification evidence. The hull baseline now
fails at the intended assertion against the former core (an outside key owner
prevents publication); root owns the separate candidate gates and evidence.

The short existing batch/active-set boundary seals the current nonempty set,
reserves the import's whole generation and sequence, and leaves subsequent
writes in the next generation. Sealing must explicitly respect the existing
immutable-set limit now that a global drain no longer precedes it. During this
bounded admission step, the existing batch-drain flag releases a coflush
singleton that would otherwise wait for the set admission is trying to queue.
The flag is restored before releasing batch ownership; no worker count, budget,
cohort geometry, or ongoing global drain is changed. Empty and absent active
sets must close the preceding partial generation without manufacturing a run.

After that boundary, old memory remains readable and charged to its existing
pipeline budget while file installation/routing proceed. Capture the WAL ring
prefix while the boundary still excludes native batch publication. Before the
import marker can commit:

- With WAL enabled, wait for that prefix using `WaitForWal`. This preserves
  durability of preceding completed writes without requiring their SSTs to
  finish. Existing sticky WAL and shutdown errors remain errors. Do not advance
  durable flush coverage: the still-resident owners are not SST coverage.
- With WAL disabled, wait only until queued/in-flight memory owners with a
  generation preceding the import have retired after durable publication.
  Later independent writes are excluded from this wait. This persistence wait
  is necessary to retain the former marker/crash ordering; deleting it would
  weaken behavior. It can overlap installation/routing, but must precede the
  marker. No WAL is enabled implicitly.

The existing typed merge chooses actual per-record sequence, including when
run envelopes overlap (`compaction.cpp`'s equal-key/version selection); the
older input-order comment in the scheduler is not its current authority.
Together with the existing memory/disk comparison and tombstone retention
floor, this supports an imported run being readable while an older memory
owner is still flushing. The new tests must exercise subsequent compaction,
not merely a successful first Get.

### Closing a partial cohort without waiting for every flush

Add one monotonic `sealed_l0_before_` generation watermark. Publish it only
after the ingest boundary has made future assignment to earlier generations
impossible. Flush workers treat a coflush singleton below this boundary as
dispatchable, including the pending-only/wait-predicate paths. This retains
the usual batching for later open generations.

Add a cold `MaybeCloseSealedL0Generation(g)` helper, invoked for the import's
immediate predecessor after the boundary and when a flush retires its inputs
(including empty input retirement). It first checks the watermark. Under
active/shared then queue ownership, it proves there is no active, queued, or
in-flight `MemtableSet` for `g`; the `flushing_sets_` census also includes the
coflush rendezvous. It then asks the allocator, under its existing mutex, to
normalize only that generation if all allocated runs are complete. An input
removed from the readable census but still draining its readers retains an
incomplete allocated run, so it cannot pass this second check prematurely.

The allocator validates physical-generation ownership and nonoverlapping
spans, then assigns missing logical positions to the surviving neighbors just
as `CloseRecoveredL0Cohorts` already does at startup. It changes no durable
`.l0gen` file, marker, sequence range, data, ID, or route. Its work and storage
are bounded by the configured L0 ID range, with no growing generation map.
An incomplete run or live memory owner defers closure; the final retiring
flush retries. This avoids extending the last queued set's non-atomic span
after workers can observe it and handles a range-only batch that left no
active successor. Compaction still requires complete logical coverage of one
whole generation. No source may become eligible while a resident source owns
its memory reservation.

Proposed owned code is `database_ingest.cpp`, the flush dispatch/completion
hunks in `database.cpp`, `database.h`, and `bucket_id_allocator.cpp/.h`.
The public facade and server files need no further changes. Coordinate these
shared native files with root/logger work before editing.

### Focused acceptance for the drain replacement

Hold a pre-ingest SST flush at a deterministic durable-write boundary. With
WAL enabled and available ordinary pipeline capacity, require ingestion to
publish/return while that flush remains held, require outside writes to
complete, and verify old snapshot/current point, delete, range, and merge
results both before and after release/compaction/reopen. The former global
drain must fail this progress assertion. Before/after-marker process crashes
must recover preceding async WAL writes and the appropriate import image.

For WAL disabled, require staging progress while the old flush is held, but
require marker publication to wait for the old owner. Once it is released,
hold a later-generation flush and require ingestion to finish without draining
that later owner. Verify old pre-import writes survive a post-marker crash.

Exercise empty active, absent active after a range-only batch, a coflush
singleton, partial cohorts with more than two logical slots, successive
imports/physical generation reuse, and an injected precommit failure after
sealing. Inspect immutable peak accounting against the unchanged fixture
limit. Retain snapshot/common-sequence/overlap/rollback/close/error and both
routing-mode gates. These are correctness fixtures, not changes to production
configuration or a performance qualification claim.

### Smallest deterministic progress proof and implementation boundaries

Use a new public-only Directory-backend test linked with `--wrap=fsync`.
The wrapper identifies the first immediate child `bucket-*.sst` beneath the
fixture DB directory through `/proc/self/fd`, claims that descriptor's sync
once, announces entry, and waits on a release gate before calling real fsync.
Source bundle sync, private staging paths, WALs, metadata and directories do
not match. The storage facade and ordinary flush both call this fsync path;
no native layout-dependent test peer or production hook is needed for this
hold. A gate owner outlives DB workers, and an RAII release is declared after
all futures so every failure releases the hold before joining them.

Publish an ordinary `WriteBatch` containing a range marker and old point
values. The range-batch path queues its private immutable set and returns with
no active successor; the background flush reaches the held SST sync. Do not
use an asynchronous public `DB::Flush` to arrange this state: its shared family
lease would prevent ingestion's unique family activation, testing a different
dependency. With the existing small fixture's immutable limit unchanged,
ingestion needs no extra immutable slot in this absent-active case and an
outside point write can use the next active set.

Start WAL-enabled ingestion, require it to return while that old SST sync is
still held, then require an outside point write and check current/old-snapshot
contents. The original code must fail the ingest-progress assertion and
release its hold cleanly. A process-crash variant exits immediately after
ingest success without releasing the old flush, then verifies the recovered
async WAL prefix and complete import. This is the smallest direct proof that
SST completion is no longer an ingestion prerequisite.

The WAL-disabled extension can reuse the existing ingest test-hook API with a
new `before_durability` phase immediately before the targeted wait. Require
staging to reach it while the old sync is held and require no early success.
Start a later outside range batch; it may wait for the unchanged immutable
slot. Release the first sync, hold the next generation's SST sync, and require
ingest success while the latter remains held. This proves the wait covers old
owners only. The test must keep both holds and futures exception-safe.

Implementation order after qualification/ownership clearance:

1. Add the scoped allocator closure operation and its bounded validation. It
   must make no change while any run of the requested generation is incomplete
   or any span/physical-generation invariant is invalid. No filesystem writes
   are needed. Prefer a no-allocation scan of the bounded existing run list so
   seal cleanup cannot acquire a new allocation failure mode.
2. Add the single watermark and closure helper. The lock order is
   active/shared, then queue, then allocator; the allocator never calls back
   into DB ownership. Run completion calls the helper only after source
   destruction, immutable charge release and `NotifyL0Complete`. Empty-set
   retirement needs the same retry. The ingest boundary retries its immediate
   predecessor so an already-flushed or empty tail cannot miss the transition.
3. Add watermark awareness to all three coflush dispatch/wait paths. Preserve
   the current open-generation batching and configured memory limit. A scoped
   existing batch-drain flag prevents slot-admission deadlock while sealing;
   the closed watermark is published only after clock advancement forbids
   future assignments to the old cohort. Notify closure work even if a later
   ingest allocation/reservation step fails.
4. Replace only ingestion's forced drain. Capture the WAL mark at the short
   boundary. The WAL-off wait uses the existing flush-completion condition
   variable and queued/in-flight census filtered by `generation < import`;
   error/close state remains a failure. Both durability alternatives finish
   before `CommitL0`, while later writers retain normal admission/backpressure.
   Keep public `ForceFlushImpl` and manual compaction semantics unchanged.

The guarantee excludes capacity bypass: a saturated immutable/pipeline or
physical L0 pool can still require ordinary backpressure. The removed
dependency is the unconditional completion of all database flush work before
an otherwise-admissible import can proceed.

## Qualification blocker: retained range-only compaction

Root's first native candidate gate passed 13/15 tests; `ingest_concurrency`
aborted with `route transfer has no involved entries`. The retained directory
`/tmp/axiom-ingest-concurrency-Rbicfs/endpoints/range-only/db` contains the
committed range-only `bucket-1` run and no SST/point routes. This is the first
endpoint fixture, after the point/range concurrency cases completed. WAL
coverage can require `VersionRetention` even without a live point version;
the former `!retention` condition disabled the whole-cohort empty-output path
and sent that zero-route input into the nonempty provenance kernel.

The implementing agent changed only `compaction.cpp` to permit the existing
whole-cohort path when every input point stream is verified empty, including
an empty SST from an earlier merge. Metadata nominates emptiness; an existing
bounded reader verifies physical streams, and I/O errors cannot prove it.
Nonempty inputs still require no retained point history and complete coverage
by newer range markers. Source-level ownership verification, durable exact
supersession, output-before-source retirement, and range-image retention/GC
remain the existing protocol. The zero-population guard for ordinary route
transfers is unchanged; no fabricated population, extra transfer allowance,
exception suppression, or settings change was introduced.

`tests/test_ingest_empty_compaction.cpp` is a separate public regression for
retained empty cohorts, range-conflict retention, point snapshots, marker GC,
reopen and before/after-registration crashes. Root's `native-v2-fixturefix`
release gate subsequently passed all 22 tests in 27.81 seconds, including both
ingestion regressions and retained-history/crash checks. The first attempted
build did not run tests because the new fixture used an unsupported
Snapshot/null comparison; the corrected fixture uses its explicit bool
conversion. The correctness blocker is resolved for that gate.

## Drain candidate implementation

Root authorized implementation after the 22/22 gate. The five native files now
implement the scoped closure and durability design above. Ingest retries every
actual live predecessor generation through an allocation-free lower-bound
lookup, not only the immediately preceding number; this covers earlier empty
holes without walking historical generation numbers. A flush retries its own
generation after retirement. Invalid allocator ownership leaves spans unchanged
and invokes the existing terminal error/join protocol; it does not manufacture
coverage. The coflush idle predicate now includes the same admission flag as
its dispatch branches, so notifying admission does not rely on the existing
10 ms timeout.

`tests/test_ingest_flush_barrier.cpp` is public-only and links with
`--wrap=fsync`. `--wal-progress-only` selects the first case for an isolated
old-core negative proof. The full fixture adds four-slot tails, precommit
rollback, the WAL-off later-generation hold, old snapshots, compaction/reopen,
and process exit while an old SST remains held. The wrapper uses C++17
size/compare operations; the original draft's C++20 string-view convenience
calls were corrected before baseline launch.

`tests/test_ingest_cohort_closure.cpp` separately covers incomplete-run
deferral, leading/interior holes, unchanged durable generation files, invalid
overlap rejection without mutation, physical reuse, bounded live-generation
lookup and a parked native coflush singleton. It checks peak immutable count
against the fixture's unchanged admission limit and verifies reopen.

## Focused qualification and representative acceptance

The original hull baseline fails the precise outside-key ownership progress
assertion. The public-only held-flush test, linked against the frozen former
core, fails `WAL-backed ingest waited for the held predecessor SST flush`.
Both are expected failures establishing the original dependencies; neither is
a timing comparison. Root's native-v3 gate subsequently passed 36 cases. Three
fixture corrections were rerun against the same native engine and passed 3/3:
the crash arm now execs a fresh process after fork, the native coflush fixture
marks its already-prefixed keys as the public family layout, and an obsolete
statistics-name assertion was corrected. The fork-only child had inherited an
initialized process-global I/O pool without its worker threads. These were
fixture issues, not changes to the tested native engine. The combined gate is
39/39 focused cases, with unchanged native source hashes. Evidence lives at
`/mnt/nvme1/axiom-production-continuation-20261104`, including
`native-v3-fixture-recheck/status.json` and the original gate/negative-proof
artifacts. This establishes the scoped correctness/progress behavior while
retaining ordinary capacity backpressure; it does not establish production
performance.

The comparable historical range move is 100M keys, 16-byte keys, 100-byte
values, default public Options with WAL disabled, `MALLOC_ARENA_MAX=16`, and
directory storage on `/mnt/nvme1`. Final `prof100m-export-v3/run.jsonl` records
35.249 s load, 29.279 s export, 19.884 s ingest and 93.504 s destination count.
That run attached perf after loading and imported into an empty destination,
so it is contextual evidence, not a clean live-writer control. The different
raw 5B profile must not be substituted, and WAL must not be enabled merely to
expose the new prefix barrier.

The smallest causal representative check is a matched end-to-end 100M move
with one destination writer outside the imported hull in both arms. Preserve
the original benchmark mode. The opt-in live mode uses the same batch size,
key/value widths and options; it cycles a bounded explicitly sized key window
and derives the final value model from acknowledged operations. Import starts
after the first naturally observed immutable owner, without an explicit flush,
artificial fsync hold or storage throttle. Report foreground completion gaps
and latency, import time and complete durable-close time; verify every imported
and foreground key/value, source deletion and reopen. If normal load does not
expose the relevant predecessor pressure, report that limitation without
retuning the configuration.

Root selected a matched baseline derived from the final candidate seal by
replacing only `src/database_ingest.cpp` with the qualified native-v2 version.
That retains hull locking and shares the current logger/error/uring fixes.
New closure helpers remain dormant because the old ingestion path never
advances the sealed-generation watermark. Root must verify this exact delta
and qualify that baseline before using it. The runner consumes explicit
prebuilt arm manifests and verifies identical harness/configuration inputs;
it must not infer provenance from an old executable. All artifacts remain
outside the dedicated DB directories, the global benchmark lock covers both
arms, and failures retain their DB/evidence rather than being silently erased.

### Representative harness and runner (implemented, not yet qualified)

`bench/range_move_bench.cpp` retains its original positional mode. Its new
`--live-destination` dispatch is implemented in `bench/range_move_live.h`.
Every workload argument is explicit:

```text
range_move_bench --live-destination --db-root FRESH_DB_DIRECTORY
  --report-root SEPARATE_REPORT_DIRECTORY --keys 100000000 --value-bytes 100
  --writer-key-window 100000000 --batch-size 1000 --writers 1
  --warmup-timeout-seconds 120
```

The live mode asserts the historical default Options and allocator environment
before opening a DB. It emits one-second completion observations, fixed-size
batch-latency histograms (including batches overlapping import), and exact
maximum completion gaps clipped to the import interval. Histograms report
bucket upper bounds, not fabricated exact percentiles. Its value model is
constant-memory: each `x` key's last acknowledged operation is derived from
the total successful operation count and the explicit cyclic window size.
No artificial hold or geometry override is used. Small explicit key counts
are available only for harness qualification; a tiny window that never causes
a natural rotation correctly fails warmup.

`bench/run_range_move_verified.py` requires explicit baseline/candidate arm
manifests with schema `axiom-range-move-arm-v1`. Each contains:

- `role`, `source_root`, and a complete relative-path `source_files` SHA256 map;
- `build_root`, `binary`, `link_command`, and every consumed `.o`/`.a`/`.so`
  `link_inputs` entry, each artifact represented by absolute `path` and `sha256`;
- `build_evidence` and `qualification` artifacts whose JSON `state` or `status`
  is `PASS`/`PASSED`, produced by root's clean build/qualification workflow;
- a shared `dependency_manifest` artifact sealing private copies of all four
  FetchContent mirrors, checked unchanged for both arms;
- matching normalized `build_settings`, including `build_type: Release`,
  `allocator: glibc`, `instrumented: false` and the actual compiler/flags;
- the exact child `environment`, limited to `PATH`, `LANG`, `LC_ALL`, `TZ`, and
  required `MALLOC_ARENA_MAX: "16"`.

The manifest is a binding to existing evidence, not a substitute for building
from the sealed sources. The runner verifies complete source/link inventories,
same-build engine archives, and precisely the selected ingestion source delta.
It checks seals again before cleanup so changed provenance retains the DB.
Reports and DB roots must be disjoint. Runner arguments also require the arm
order, an overall per-arm deadline, a warmup deadline, and an explicit free-space
guard including scratch; it accepts only the historical 100M workload and the
`/mnt/nvme1` directory filesystem. It never invokes a formatter or raw device.

The runner holds the existing benchmark lock, rejects competing builds/tests
and intrusive profilers, binds process/I/O samples to the native PID's start
time, and records `wait4` peak RSS, CPU, faults, filesystem I/O and context
switches. Quarter-second `/proc` samples separate anonymous/file/shared RSS.
Filesystem free-space observations cover transient growth but are explicitly
volume-wide sampled gauges, not an exact per-DB peak. After complete close and
reopen verification, it retains options/identity metadata and a file/allocated
byte inventory, removes only its own successful fresh DB directory, and writes
a cleanup receipt. Failure preserves DB contents and reports. A completed pair
reports verified measurements; it makes no automatic performance verdict.

The paired workload fixes the source import at 100M records and runs one
closed-loop destination writer until ingestion returns. It does not fix the
number of foreground writes. Report warmup, ingest-boundary and final
acknowledgment counts, distinct keys and overwrites alongside import latency,
batch latency, completion gaps, CPU, I/O, RSS, storage and every lifecycle phase.
Boundary acknowledgment counts are samples; their observation timestamps are
recorded. The ingest phase and writer markers share timestamps taken before
formatting the phase report. A larger achieved write count can increase later
flush/verification time and resources; neither a raw total-runtime ratio nor
resources per foreground operation alone establishes an equal-work win.

Hard gates are matching sealed profiles and the one-file protocol delta,
clean measurement guard, zero operation/close errors, complete value-model and
source-deletion checks before/after reopen, and verified cleanup. One pair
establishes observations under its achieved load, not a stable latency SLO or
general percentage improvement. Inconclusive natural predecessor pressure must
remain inconclusive, without a settings change or an automatic rerun campaign.
The performance builds explicitly retain `-DAXIOM_INSTRUMENT=0`, glibc,
`AXIOM_TRLMAP_MALLOC_ENTRIES=OFF`, 1024 slots per chunk, and the historical
Release flags. Ordinary correctness Release builds with default instrumentation
are not timing controls. Root must bind actual compiler/cache/link artifacts to
the manifest's normalized build settings; the runner's PASS attestations do not
reconstruct those flags. The 60GB runner admission floor is not a proven scratch
upper bound; the launch must reserve additional space for the full DB lifecycle.
Preflight also binds the build proof to the exact source/settings/dependency
seal and the qualification proof to the actual binary and retained test results.
The writer receives stop intent immediately at ingest completion and joins before
phase output, so report formatting cannot extend the active workload.
