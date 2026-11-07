# Axiom C++ Engineering Rules

## Active evaluation objective

The user authorized writing and executing the comprehensive evaluation on
2026-09-23. Read `docs/evaluation_plan_2026-09-23.md` and
`bench/checkpoints/20260923-comprehensive-evaluation/ACTIVE.md` before continuing
evaluation work. They track the parent objective, unfinished matrix, exact run
identities, rejected comparisons and next executable action. A completed arm does
not complete that objective. Update the checkpoint as work advances.

These rules apply to every change in this repository. Treat examples and
preferences as hypotheses; preserve measured facts and project invariants.

## Before editing

- Read the complete implementation, callers, ownership boundaries, recovery
  path, and existing tests for the behavior being changed.
- State the invariants in code or tests: route visibility, persistence order,
  crash behavior, RCU and lock lifetimes, accounting, and memory bounds.
- Inspect the current worktree and preserve unrelated or unfinished work.
- For performance work, first measure where time, bytes, allocations, passes,
  and I/O actually go. Do not optimize a suspicious-looking construct without
  evidence that it matters.

## Performance investigations: dependency first

- Start with a compact decision record for the affected path, not a repository-
  wide audit: observed stall, dependency chain, competing explanations, next
  discriminating check, proposed change, and acceptance criteria. Keep it short
  and reuse it through handoffs instead of repeatedly reconstructing the audit.
- Trace production -> enqueue -> actual I/O issue -> completion -> buffer/credit
  release -> publication. Identify the worker and held locks at each boundary.
  Queue capacity, buffer count, thread count, and an "async" name are NOT proof
  of concurrent device requests. Establish actual in-flight concurrency.
- Attribute a wait to the work or owner that must finish to release it. A wait
  stack, low-bandwidth interval, or high CPU symbol alone is not a root cause.
  Distinguish on-CPU work, runnable-but-unscheduled time, I/O service, admission,
  and dependency waits; distinguish elapsed critical-path time from summed
  thread time and steady operation from client-exit tails.
- For each consequential serial edge, identify the exact ordering, visibility,
  durability, lifetime, or memory invariant that requires it. If no invariant
  requires the edge, pursue its removal within the authorized scope. Never
  preserve serialization merely because the current implementation uses it.
- An implementation invariant is not automatically an algorithmic requirement.
  If it forces a dependency that cannot overlap useful independent work, examine
  why the invariant exists: distinguish the user-visible contract from an
  artifact of the representation, ownership model, or scheduling design. Redesign
  the latter when authorized; preserve the actual correctness/durability and
  steady/transient memory contracts. Do not use existing design as its own proof
  that serialization is necessary. Maximize useful pipelining within those real
  contracts, without replacing one serial gate with another.
- Before collecting another profile, state the question and the action each
  possible result would select. Reuse existing evidence. Validate that the
  chosen capture provides usable stacks/timing for the relevant workers and
  interval, and report losses or coverage gaps. Do not treat missing stacks as
  an explanation, repeat an uninformative capture, or infer an absent owner.
- Once evidence supports a safe implementation, implement it. Additional audits,
  microbenchmarks, tuning sweeps, and control runs cannot substitute for delivery.
  If evidence is insufficient, collect the specific missing observation; do not
  churn through unrelated candidates.
- Review the replacement dependency chain BEFORE launching a large benchmark.
  Show where independent work can now overlap and verify that a shared offset,
  lock, queue consumer, worker reservation, or completion barrier does not
  recreate the removed restriction elsewhere.
- Add a deterministic concurrency regression test where feasible: deliberately
  hold one operation and prove independent work still reaches its execution
  boundary, while publication/reclamation waits for all required completions.
  Retain byte correctness, retry, drain, recovery, and memory-bound checks.
- A passing concurrency test establishes the dependency property, not a speedup.
  Accept performance changes only from representative end-to-end measurements
  against an existing valid baseline, including cleanup and resource bounds.
  Keep known restrictions, measured contributions, and predicted gains distinct.
- Do not alter the shared YCSB harness to improve Axiom's comparison. Benchmark
  fairness and the TRLMap's steady/transient memory bounds remain hard constraints.

## Completion and failed experiments

- Keep the user's requested outcome separate from the current optimization
  candidate. A failed or inconclusive experiment rejects only that candidate;
  it does not resolve the bottleneck or complete the task.
- After a negative result, record what was learned, choose the next
  evidence-backed diagnostic or implementation, and execute it within the
  authorized scope without waiting for another user prompt to continue.
- Every diagnostic must answer a concrete question that determines a change or
  distinguishes causes. Once there is enough evidence for a safe implementation,
  implement and test it; do not drift into endless audits or benchmark reruns.
- A major serialization point remains unresolved until it is removed or reduced
  with a representative end-to-end improvement, or its necessity is demonstrated
  from the actual dependency and correctness requirements. A wait-site label or
  failed workaround is not that demonstration. If the required improvement is
  prevented by a hard constraint, explain the evidence and tradeoffs and request
  a decision rather than claiming the optimization is complete.
- Before ending execution, check the parent acceptance criteria: deliver the
  verified requested outcome, honor an explicit user pause or redirection, or
  report a concrete blocker requiring user input or an external change after
  exhausting safe, relevant alternatives. "The test finished", "this fix did not
  help", and "the next fix points to" are not completion conditions.
- Carry the unfinished objective, measured bottleneck, rejected candidates,
  tracked run identities, and next executable action through handoffs. Do not
  mark the parent task complete when only an experiment has finished.
- These completion rules do not relax correctness, durability, memory, benchmark
  validity, authorization, or the tracked benchmark stop-request safeguards.

## Design and implementation

- Fix unnecessary work and poor algorithmic shape before micro-optimizing.
  Count full-data passes, copies, sorts, repacks, allocations, and ownership
  transitions explicitly.
- Keep hot data compact and numeric. Put strings, paths, formatting,
  diagnostics, and rich ownership outside per-key and per-route loops.
- Prefer flat, reusable bounded workspaces to nested allocation in hot paths.
  Use custom allocation only when its ownership and measured benefit are clear.
- Keep the public interface expressive and the hot implementation explicit.
  Specialize a kernel when it removes real work; do not add abstraction or raw
  machinery merely for style.
- Preserve Axiom-specific constraints that generic C++ advice does not cover:
  direct-I/O alignment, durability ordering, restart reconstruction, RCU grace
  periods, chunk-lock ordering, bounded transient routing memory, unified K,
  and temporally regenerative re-witnessing during compaction.
- Never trade away correctness, durability, read concurrency, FPR quality, or
  routing-memory quality for a local throughput result unless the user has
  explicitly chosen that tradeoff.

## Verification

- Preserve the user's validated engine and benchmark configuration exactly.
  Dataset scale or feature-work authorization does not authorize changing the
  allocator, thread counts, routing/FPR targets, storage backend/device, memory
  budgets, cache policy, or compaction geometry. Any deviation needs explicit
  user approval before editing configuration or launching a run.
- Never hardcode batch sizes or other tunable resource capacities without the
  user's explicit instruction. Derive them from the established configuration,
  actual data/record sizes and required workspace accounting. A measured
  capacity from one dataset must never become an implementation constant.
- Keep bounded correctness-fixture settings separate from production benchmark
  profiles. Check the binary's effective configuration against the recorded
  baseline before database creation, calibration, or a measured launch; refuse
  mismatches. Never substitute a convenient configuration silently.

- Add a focused test for the changed invariant or failure mode.
- Build and run the relevant unit, recovery, and benchmark gates.
- Performance claims require end-to-end measurements at representative scales
  and at geometry/compaction transitions, not only a microbenchmark.
- Report throughput, latency, RSS, routing bytes and bits per entry, FPR, false
  candidates, compaction/cleanup time, and run parameters when applicable.
  Routing BPE excludes fences unless explicitly labeled otherwise.
- Compare against a valid baseline and reject changes whose apparent win moves
  cost into cleanup, recovery, memory amplification, or another phase.
- Reuse suitable existing control runs. A fresh control must answer a concrete
  comparability or regression-attribution question. Routine same-configuration
  diagnostics and controls needed to complete authorized performance analysis
  are already in scope: do not stop to ask permission again. Record why existing
  evidence is insufficient and what decision the run will resolve. Configuration
  deviations and actions outside the authorized scope still need explicit approval.
- Leave complete, reviewable work. Do not commit unless requested; when asked
  to commit, include tests and benchmark tooling needed to reproduce the claim.

## Raw benchmark device lifecycle

- All representative Axiom database runs use the dedicated raw `/dev/nvme2n1`,
  including public-API import/compaction comparisons. Filesystem-backed small
  correctness fixtures are separate; their backend is not a representative
  benchmark configuration. Artifact filesystem capacity never authorizes moving
  Axiom database storage onto nvme1. Wire the existing raw backend into a missing
  harness before representative execution; reject filesystem fallback.
- The user's 2026-11-04 direction requires the raw benchmark NVMe device to be
  completely cleared between independent benchmark lifecycles. Deleting only
  the previous run's namespace or retaining an otherwise idle catalog is not a
  complete reset. This supersedes historical instructions to preserve completed
  raw-pool namespaces between runs.
- Load, workload, verification and reopen of the same database form one
  lifecycle. Preserve its database through those phases; fully reset the device
  before the next independent lifecycle, including the next benchmark arm.
- Keep only the active lifecycle's database storage on the raw device. Store
  logs, reports, results, source, builds, binaries and diagnostic artifacts
  elsewhere, and preserve that evidence before resetting the database device.
- Serialize reset and execution with the benchmark lock. Verify the exact
  device identity and exclusive access before reset, record reset evidence, and
  verify an empty start before creating the database. Reject dirty starts;
  never silently reuse retained namespaces or payloads.
- Preserve the validated raw backend/device and its 2 TiB logical capacity
  (2,199,023,255,552 bytes). Clearing the device does not authorize allocator,
  worker, memory, routing, compaction or other configuration changes. Routine
  resets required by this direction are already authorized within this scope.

## Tracked benchmark lifecycle

- Never shut down/power off a machine, stop a cloud instance, or schedule those
  actions as part of benchmarks, evidence collection, cleanup, failure handling
  or cost control. Only a new explicit instruction for that specific machine
  action authorizes it. The user's 2026-11-07 prohibition supersedes earlier
  automatic-shutdown plans, including the remote machine-budget timer. Cancel
  assistant-created pending shutdowns/timers when the host is reachable; verify
  their cancellation before restarting tests. Preserve workload time limits
  separately and never claim cancellation on an unreachable host.
- Bind every stop request, when it is received, to the exact tracked-service
  status path, systemd unit, main PID, and request UTC timestamp. A stop request
  applies only to the run that existed at that time.
- Never carry a stop request across a replacement launch. Before stopping a
  benchmark, use `bench/stop_tracked_ycsb_run.sh`; do not issue a bare
  `systemctl stop`. The guard must reject a PID mismatch and any service whose
  `started_utc` is later than the stop request.
- After context compaction or handoff, reconstruct the timestamped launch/stop
  sequence from the session transcript and `tracked-service.status` before any
  process termination or database cleanup. Do not infer the target from the
  phrase "current run" in a summary.
- A side question never ends monitoring of an active requested benchmark.

## User communication

- Never queue follow-up questions or invoke structured question/prompt-box tools.
  Ask any necessary question directly in ordinary chat.
- While monitoring an active requested benchmark, give concise load/workload
  progress updates every 40–50 seconds; do not leave more than 60 seconds between
  updates. Include phase, completed operations, and cumulative/recent rates when
  available, and distinguish provisional measurements from final results.
