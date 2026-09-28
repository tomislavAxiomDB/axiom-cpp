# Target 3 implementation decision record

Status2026-09-25: F pair complete; common driver BUILT. Directed scheduling,
held-operation, count/error/histogram/byte gates PASS. All eight native content/
reopen and continuous-lifecycle checks PASS with production memory/tier settings,
10M phase-test records,4 load/8 workload clients, directory/file scratch.
These are functional checks, not performance measurements or full-scale proof.
Build/evidence:/home/ubuntu/axiom-phase-build.20260925.vELRm6ee/build.
The actual5B/16-load/96-workload-client campaign is active at
/home/ubuntu/axiom-continuous-phases.20260925.pycz0c0q. ON completed naturally
with validation PASS at07:10:47Z; OFF/Rocks/Splinter remain required.

Correctness issue FIXED and regression-tested 2026-09-25: the initial tiny Axiom
smoke profile (256KiB shard,8MiB pipeline,k_l0=2) aborts during load at the
active-incoming routing-geometry guard, before any workload phase. Reproduced
using the unchanged frozen F binary under the same tiny settings:
/home/ubuntu/axiom-tiny-static-check.vst4kgqo. Both failed logs remain preserved.
This is not a new-driver regression. Diagnosis is
recorded in routing-growth-failure.md: a live K-21 resident has exhausted its
remainder at quotient 21; the unconstrained byte optimizer requests quotient 22
for new K-23 input, and preparation returns kImpossible. This is reconstructed
from both logs and the width-accounting code, not a debugger state dump. Choose
reachable geometry rather than treating the unconstrained optimum as mandatory.
The reachable-geometry fix now passes the same two failed profiles without
settings changes, 57 engine gates, both-mode full-content/reopen tests, and
directed ASan/UBSan checks. Evidence/candidate binary:
/home/ubuntu/axiom-reachable-gates.20260925.149ge8pz/RESULTS.md.
Comparison binaries remain frozen at the earlier version; do not attribute
their rates to the fix. Only the coordinator was held between arms to avoid
benchmark/test interference; its exact release receipt is in the campaign root.

## Question and initial experiment

Does a single continuously open engine adapt when foreground demand changes,
including reclaiming borrowed cache under writes and coalescing under scans,
without maintenance draining or reopening between phases?

First full-scale schedule, after fresh5B load: 300s each of C-like100%Get,
A-like50%Get/50%overwrite, E-like95%scan/5%insert, mixed50%Get/20%overwrite/
10%insert/10%clientRMW/10%scan, C-like100%Get.96 workload clients; same record
format, Zipfian key selection, uniform scan lengths1..100. Keep the existing
16-client loader. Four serial arms: Axiom ON, Axiom OFF, RocksDB, fixed SplinterDB.
This initial observation may expose incomplete adaptation; do not call a phase
steady merely because its300s expired. Report actual state at every boundary.
Longer phases and moving-hot-set/burst variants remain later plan work.

## Required invariants

- One database lifetime across all five WORKLOAD phases; Init each participating
  workload handle once, Cleanup only after the final phase and all calls return.
  No flush, ForceFlush, compaction drain, reseeding the DB or cache reset between
  those phases. Retain the existing qualified load-to-run preparation hook where
  needed, before the first timed read-only phase; measure/disclose it separately.
  Splinter currently closes/reopens once there to change load32/run16 background
  workers.96 clients +32 workers +2 memtable +2 reserved do not fit its128 slots.
  Do not silently keep the load pool, reduce96 clients or reconfigure native worker
  pools. This is an initial-condition caveat, not permission to reopen between
  C/A/E/mixed/C. No load-to-read adaptation claim for that Splinter boundary.
  Exact prior mixed command uses20 load clients and96 run clients. This new
  common-driver experiment uses the plan's16 load clients for every engine;
  preserve Splinter's32/16 background workers and2 memtable workers. Do not
  label its new load rate an unchanged-profile repetition of the old20-client
  load. Workload-phase clients and storage settings remain matched to that run.
- Preserve the workload's acknowledged insert frontier and monotonically unique
  insert IDs. No per-phase CoreWorkload::Init: that currently resets both counters.
- Persistent workload clients; monotonic-clock absolute phase boundaries, not
  operations quotas or coordinator scheduling delays. A call already running at
  a boundary finishes; account it to its admission phase and expose tail overlap.
- No atomic RMW substitution. Record logical RMW latency/count separately from its
  Read and Update calls. Failed reads must never become successful logical RMWs.
- Reads never select an unacknowledged inserted key; insertion errors invalidate
  the trial. Explicitly bound the generator's anticipated insertion keyspace and
  fail before exceeding that bound, rather than silently losing access to new keys.
- Explicit per-worker seeds; record them and phase selection. Timed completion,
  concurrent insert assignment and acknowledged-frontier differences mean requests
  are not globally identical across engines even with equal random seeds.
- Native static benchmark behavior remains the default. The new phased mode and
  measurement hooks are common to every adapter, not an Axiom-only fast path.
- Per-phase logical successes/errors, underlying calls, returned scan rows/value
  bytes, useful bytes and latency. Live time-series uses atomically observed
  counters and cumulative log2 logical-latency buckets; final exact phase HDR
  histograms are read after writers have joined. Interval percentiles have
  explicit bucket bounds, not falsely precise estimates. Concurrent snapshot
  skew is reported; no histogram reset or reclamation between phases.
- No reset of histograms/counters concurrently with writers. Late requests retain
  their original accounting phase. Keep generator/reporting memory bounded and
  charge its observed whole-process footprint identically to every engine.
- All existing memory, route lifetime, durability and close gates remain intact.

## Concrete inspected code and traps

`core/ycsbc.cc` currently supports one count-bounded load and one workload.
`CoreWorkload::Init` constructs/reset generators and insert counters, so replacing
the workload object at each phase would be incorrect. Protected transaction
helpers and one persistent workload can preserve state across mix changes.
`TransactionReadModifyWrite` currently ignores its Read status; the new accounting
must propagate it, with a directed error test, without changing RMW semantics.
`ClientThread` currently ignores operation return values; phase accounting must
not inherit that success-count assumption. Old frozen F still validates every
underlying failed-call counter, so do not reinterpret this as a known F failure.

`measurements.*` has shared atomic HDR reporting and global Reset. Do not reset
it while a previous-phase request is outstanding. Use phase-scoped storage and
exact post-join histograms; measure/report the additional driver memory.
Random state is currently hidden independently in utils ThreadLocalRandomInt,
ThreadLocalRandomDouble and UniformGenerator. Explicit seeding must cover all
three, not merely operation selection. Current static trials remain unpaired.

The rolling repo's checked-in competitor adapters are OLDER than the measured
ones: its Rocks adapter lacks the qualified64KiB microcache/WAL-off additions,
and the compact Splinter adapter lacks later lifecycle/telemetry changes.
Do NOT build those old adapters and label them the existing competitor configs.
Reuse qualified adapter sources and the exact tested storage libraries:

- Rocks adapter source:
  /home/ubuntu/axiom-rocks-wal-off-build.20260921.3bf400ox/source/rocksdb/.
  Build recipe/provenance in that root's build-commands.json and the completed
  /home/ubuntu/axiom-eval-rocks-mixed.20260923.mautqnfe/runs/rocks-M1.f17sZw7S.
- Splinter library67134a4c...b0b8a1e, source and qualified evidence:
  /home/ubuntu/splinter-scan-lock-fix.20260924.LbfQbnMf.
  Full completed run:/home/ubuntu/axiom-splinter-lock-fixed.20260924.4eue_2iz/runs/mixed.
  Matching qualified adapter/header/main are archived in
  /home/ubuntu/axiom-splinter-96-tight-5b.20260920.1gqnJn4A/provenance/frozen-source.tar.gz
  under ycsb-source/. The adapter has ValidateConfiguration/PrepareForRun and
  per-handle initialization guards absent from the rolling repo's older copy.
  Preserve6GiB cache,96-client support, WALoff, O_DIRECT and scan lock fix.
- Axiom close-fixed SHA40152fdd...3366f qualified53gates; current F freezes it.

## Next executable implementation and verification

After F: implement opt-in common phase scheduling/accounting and explicit seeds;
use bounded phase storage, preserve one workload/counter lifetime and DB handles.
Directed fake-DB tests: single open/close, exact operation/call accounting, an
operation held across a boundary while other clients advance, no lost/duplicate
insert IDs, failed RMW read propagation, deterministic per-worker stream prefixes,
invalid schedules rejected before DB mutation, and final late-call drain.
Then small native content/lifecycle qualifications on every adapter, retaining
direct-I/O and WAL/cache checks. Freeze and launch actual5B serial arms and
monitor/report them; a completed driver build or small test is NOT completion.

Acceptance: validated five-phase runs and comparison of per-phase throughput,
latency and transition timeline, HWM/RSS, I/O/CPU, Axiom cache loan/reclaim and
flush/compaction behavior, explicit unresolved/unsupported telemetry. Include
final cleanup and phase-overrun tails. No unobserved steady-state claim.
