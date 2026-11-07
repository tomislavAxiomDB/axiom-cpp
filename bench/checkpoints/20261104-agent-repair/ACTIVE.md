# Build provenance, cleanup and final validation repair — 2026-11-04

Parent objective: correct the prior agent's invalid benchmark provenance and
unfinished correctness validation, and resolve the measured memory/performance
differences without changing validated engine or benchmark settings. The user
explicitly authorized this repair after the Claude conversation handoff.

**Status: COMPLETE for this repair.** Corrected build provenance, clean-device
E/A measurement, full-reset lifecycle enforcement, final correctness gates and
tooling reproducibility are verified. The larger production/evaluation backlog
is separate and is not marked complete by this record.

Working branch: `fix/rinne-pin-window-20261104`, base `1843db6`. No commits or
pushes requested. Frozen source is `/mnt/nvme1/axiom-repair-20261104/src`;
`source.patch` records the uncommitted adapter/test fixes. All original results,
logs and binaries remain intact.

## Current execution requirement

The user's latest direction requires the raw benchmark NVMe device to be
completely cleared between independent benchmark lifecycles. Only the active
database belongs on that device; logs, reports, results, builds and other
artifacts stay elsewhere. Load, workload, verification and reopen are one
lifecycle; the next arm starts after a full reset and verified empty catalog.
Deleting only the run's namespace is insufficient. Preserve the validated raw
device and 2 TiB logical capacity (2,199,023,255,552 bytes), and reject dirty
starts. This supersedes earlier retained-pool instructions and plans below.

The initial reset completed at 20:43:26 UTC: whole-device `blkdiscard` of
`/dev/nvme2n1`, followed by formatting with the unchanged 2 TiB logical
capacity. The new catalog contains only its root entry and has zero allocated
database bytes. The reset removed 28,471 previous entries and
969,360,277,504 allocated bytes. Receipt:
`/mnt/nvme1/axiom-repair-20261104/clean-device/initial-reset-r2/receipt.json`.
Artifacts reside separately on `/dev/nvme1n1`; permission restoration passed.

Mandatory runner lifecycle checks and independent review passed. The final
Python suite passed all 28 tests: 11 runner, 3 raw-lifecycle, 7 builder and
7 bisect tests. The runner
enforces whole-physical-device discard and an empty format at the unchanged
2 TiB logical capacity before and after each arm. Success requires verified
empty final storage and restored device permissions.

Replacement clean-device E then A **PASSED at 21:13:24 UTC**, after starting
at 20:50:07 UTC under
`axiom-ycsb-eval-static-clean-ea-20261104.service`, controller PID 3893931,
invocation `4443863296364183ad9199f9ffa790d0`. The unit is now inactive with
MainPID 0. Both arms passed the 10K-read reopen and pre/post full-device resets;
final raw storage is empty and device ownership/mode is restored to
`root:disk 0660`. Frozen runner tools are in
`/mnt/nvme1/axiom-repair-20261104/clean-device/tools`, with hashes recorded in
`/mnt/nvme1/axiom-repair-20261104/clean-device/tools-manifest.json`.
Sequence state and exact tracked identity are in that directory's parent at
`sequence-status.json` and `tracked-service.status`; per-arm evidence is in
`e1b` and `a1b`. Engine/source/tools stayed frozen during execution.

The completed shared-catalog measurements and matched-catalog diagnostic do
not qualify the requested clean setup. The replacement sequence above provides
that evidence. Automatic formatter-helper and manifest output from the
verified builder is now delivered, and the bisect default supports the new
build output. A fresh tooling build passed at 21:16:50 UTC; its service is
inactive with MainPID 0. These final reproducibility changes affect tooling
only and do not change the engine.

## Established defects and repairs

- The old YCSB linker command replaced `libaxiom_core.a` but retained the old
  `ycsb-v16` rinne archive. Its measured binary therefore did not contain the
  final pin-window fix. The old RSS bisect repeated that substitution. Those
  measurements cannot qualify final-tree YCSB performance.
- `bench/build_ycsb_verified.py` builds the unchanged shared harness, adapter,
  core and rinne together. It checks the accepted compile profile, requires
  matching core/rinne archive paths, and seals source, link inputs and binaries.
  It also builds the formatter helper and automatically emits its required
  manifest. `bench/bisect_ycsb_rss_verified.py` uses that output by default.
- The old runner checked configuration only after execution and did not reject
  a false comparison. The adapter now accepts an exact expected-configuration
  assertion and rejects mismatch before pool mount/database creation.
- `bench/run_ycsb_verified.py` preserves the retained plan/environment, checks
  source/binary provenance, tracks the actual service, validates native/reopen
  results, and now enforces full physical reset and empty-pool verification
  before and after each arm through `bench/raw_pool_lifecycle.py`. It publishes
  success only after final empty-storage verification and device permission
  restoration. Logs, reports and tools remain on the separate artifacts device.
  A diagnostic scale is explicitly labelled separately.
- Since `87e9a1d`, Shutdown joins the routing governor. The adapter nevertheless
  polled its immutable convergence flag afterwards, producing the spurious
  120-second reopen timeout. It now reports `settled` or `stopped-unsettled`
  directly, without calling a stopped worker converged or restarting work.
- `rolling_sizing` checked an intermediate tier shape after releasing the
  retirement gate that permits another legal fold. It now checks that shape
  under the existing gate and retains model, reopen, memory and drain checks.

## Validation and tracked runs

Fresh build plus governor-shutdown, first-disk-growth and pre-open negative
configuration checks passed at 19:23:22 UTC. Five builder tests and ten runner
tests passed at that stage. The final expanded tooling suite passed 28/28;
the fresh tooling build and formatter manifest both recorded PASS at
21:16:50 UTC. Proof is under
`/mnt/nvme1/axiom-repair-20261104/tooling-repro-build/` in
`build-manifest.json` and `formatter-manifest.json`.

The final clean-device sequence used the same corrected binary, effective
engine configuration and benchmark environment as the earlier shared-catalog
sequence. Both arms loaded 1B records; E ran 30M operations and A ran 1B.

| Clean-device arm | Load operations/s | Workload operations/s | Peak RSS (KiB) | Finished UTC |
| --- | ---: | ---: | ---: | --- |
| E | 3,946,000 | 178,921 | 2,212,516 | 20:57:44 |
| A | 3,892,900 | 1,549,870 | 2,315,540 | 21:13:24 |

Each arm's `summary.json` records PASS, exit status 0, no errors, configuration
match, reopen PASS, cleanup PASS and permission restoration PASS. Full physical
reset and an empty 2 TiB format were verified before and after each arm;
artifacts remained on the separate device. These are the completed replacement
measurements for the requested clean setup.

The corrected-binary, shared-catalog run started 19:23:47 UTC:
`axiom-ycsb-eval-static-repair-1b-ea-20261104.service`, invocation
`c51c705d05244f8d9bd08b41e3b0dab1`. It completed E (1B load, 30M operations)
at 19:31:19 UTC and A (1B load, 1B operations) at 19:46:52 UTC, with 10K-read
reopen and owned-namespace deletion; both arms returned zero and the sequence
recorded PASS. Retained unrelated catalog entries remained. Its binary
provenance is corrected, but it is invalid for clean-device comparability.
Artifacts: `/mnt/nvme1/axiom-repair-20261104/ycsb/{e1b,a1b}`. Actual PID/start
identities are in each packet's `tracked-service.status` and native identity.
The old 19:07 stop request applied only to the former RSS compilation service;
it does not apply to this replacement.

Final correctness gates completed at 20:35:03 UTC under
`axiom-ycsb-eval-static-repair-gates-20261104.service`, controller PID 3441965,
invocation `f5a1bd2f051c413590a12b37052a4a39`. The coordinator waited for the
preceding E/A sequence, then held the serial benchmark lock across all stages.
It used the frozen source above, test parallelism 8, build parallelism 32 and
the established `MALLOC_ARENA_MAX=16` setting.

- Final-tree ASan/UBSan: **289/289 PASS**, zero sanitizer diagnostics; finished
  19:59:44 UTC.
- Final-tree TSan: **289/289 PASS**, zero TSan reports; finished 20:20:31 UTC.
- Fixed `test_rolling_sizing --first-disk-growth`: **30/30 PASS**.
- Unmodified main `cfcb1903132a5b7610228962fad999799235e5ef`, full
  `test_rolling_sizing`: **29/30 PASS**, run 10 failed the old intermediate
  tier-shape assertion after a successful L0-to-tier-1 growth and a subsequent
  legal tier-1-to-tier-2 fold. This reproduces the fixture race on main.

Evidence is under `/mnt/nvme1/axiom-repair-20261104/gates`: coordinator status,
each sanitizer's `status.json` and `junit.xml`, and `main-rolling-10.log`.
The coordinator deliberately remains overall FAIL/exit 1 to preserve that
historical-main failure; the final-tree gates all passed. It is finished and
released the lock. No test thresholds or benchmark settings were changed.

## RSS attribution question

Historical YCSB mounted 5,905 raw-pool catalog nodes and 176,151 extents. The
invalid Nov 4 YCSB mounted 49,407 nodes and 1,603,575 extents, including four
additional retained relational namespaces. Recorded extent arrays alone grew
about 58.5 MB. Inode/map/string and checkpoint allocations are also excluded
from the prior ledger's attribution. Thus the malloc snapshots do not prove a
code-caused RSS regression or that all peak RSS growth is allocator retention.

Two of those namespaces were subsequently deleted by the prior agent, before
this repair. Record current catalog population; do not attribute that resulting
memory reduction to the code fixes. The planned discriminating check was
old/current 200M load endpoints on identical retained catalog populations,
after the requested representative runs and correctness gates. Preparation is in
`/mnt/nvme1/axiom-repair-20261104/rss-endpoints/commands.json`; baseline source
has only the pre-open guard overlay, not the current cleanup semantics.

That diagnostic finished at 20:38:14 UTC under
`axiom-ycsb-eval-static-rss-endpoints-repair-20261104.service`. Both endpoints
passed with identical retained catalog populations: baseline process peak RSS
997,064 KiB, current 962,440 KiB (3.47% lower). The reported sampled malloc
residual differed by 748,464 bytes. This did not reproduce the claimed roughly
100 MB early-load code offset and does not support a blind 54-commit bisect.
It was a 200M A load with one workload operation, not representative 1B
acceptance, and retained-catalog matching does not qualify the user's requested
clean-device setup. Its previous proposed same-catalog 1B follow-up is
superseded by the full-reset direction.

Measurement limits: `axiom-rss-peak` is the sampler's observed maximum before
Shutdown; its capture timestamp was not recorded. `axiom-memory` is memtable
pipeline accounting after Shutdown, not an end-of-run malloc/RSS snapshot.
These observations do not establish a complete causal attribution of peak RSS.

The same corrected binary/configuration/environment measured E peak RSS
2,363,044 KiB and A 2,509,556 KiB with retained shared-pool contents, versus
2,212,516 KiB and 2,315,540 KiB respectively after full resets: decreases of
6.37% (E) and 7.73% (A). Final comparisons and explicit equality checks are in
`/mnt/nvme1/axiom-repair-20261104/clean-device/memory-comparison-ea.json`,
with per-arm details in `e1b-memory-comparison.json` and
`a1b-memory-comparison.json`. Direct extent-map allocation capacity fell by
about 36.4 MiB in each arm. These paired observations establish lower observed
peak RSS with clean storage in these runs. They are not a memory-optimization
claim or an exact attribution of every byte: each condition has one run, and
discard, metadata removal, scheduling and ordinary variation are not isolated.
The historical mixed-provenance runs remain unsuitable controls.

The current repair is complete with the proof paths above. Preserve all
preceding evidence and its limitations, including the historical-main fixture
failure. Platform/CI deployment, the larger comprehensive evaluation matrix
and deferred index/graph work remain separate from this completed repair.
