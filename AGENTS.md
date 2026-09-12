# Axiom C++ Engineering Rules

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

- Add a focused test for the changed invariant or failure mode.
- Build and run the relevant unit, recovery, and benchmark gates.
- Performance claims require end-to-end measurements at representative scales
  and at geometry/compaction transitions, not only a microbenchmark.
- Report throughput, latency, RSS, routing bytes and bits per entry, FPR, false
  candidates, compaction/cleanup time, and run parameters when applicable.
  Routing BPE excludes fences unless explicitly labeled otherwise.
- Compare against a valid baseline and reject changes whose apparent win moves
  cost into cleanup, recovery, memory amplification, or another phase.
- Reuse suitable existing control runs. Do not launch a fresh control merely to
  obtain an adjacent or same-binary pair. Explain any material comparability gap
  and obtain the user's approval before spending another run on a new control;
  otherwise test the candidate and report the existing baseline's caveats.
- Leave complete, reviewable work. Do not commit unless requested; when asked
  to commit, include tests and benchmark tooling needed to reproduce the claim.

## Tracked benchmark lifecycle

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
