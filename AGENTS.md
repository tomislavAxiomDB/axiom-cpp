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
