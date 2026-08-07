# Axiom C++ handoff: bounded bottom-route retirement and honest SEG accounting

Date: 2026-08-05 UTC

Audience: Claude Code (fresh review requested by the project author)

## Executive summary

The project is on branch `4f-growing-bottom-wip`. The committed baseline is
`61d0998` (`hide pending merge values until metadata publish`). There are
uncommitted changes implementing two related pieces:

1. quantized eager retirement of source routes during bottom folds, intended to
   bound transient route duplication to the amount around an in-flight durable
   output frontier rather than retaining a whole source generation; and
2. corrected SEG memory accounting, where physical bytes remain fully charged
   in the numerator while routes known to be transient duplicates are excluded
   from the entry denominator.

The current implementation has now passed two 100M-scale eager tests with
structural validation and zero read misses, including a full 100M-load/100M-
churn run under the exact trace-enabled pressure used during an earlier
anomalous run. Do not inherit the earlier claim that eager retirement was
proven to expose "older stale matches": that claim was speculation and has
been retracted.

There was one anomalous stopped run in which five tier-0 compactions first
failed with `ENOENT`, followed by 92,415 failed SST-open messages. The completed
reproductions had zero compaction `ENOENT`s, zero failed SST opens, and zero
misses. Diagnostic-only logging is now present to identify whether any future
`ENOENT` originates from a missing allocator sequence record or missing run
files. The anomaly remains unresolved and nondeterministic.

Nothing in the current working tree has been committed.

## Author's architectural intent (important constraints)

The author is intentionally building a compact in-memory routing map, not a
general-purpose cache of persistence metadata. Preserve these principles:

- `.trl` files are persistence-only. Runtime compaction must not reread them to
  rebuild or refresh the in-memory TRLMap. Full keys are already seen during
  compaction; any hash refresh must happen then.
- Fences are deliberately excluded from TRLMap memory-amplification analysis.
  Report them separately if useful, but do not add them to `segpeak`,
  `segworst`, or routing b/e.
- Removal is based on hash plus source value/run provenance. If two routes have
  the same truncated hash but different values, remove only the value known to
  have contributed that compacted key.
- If multiple indistinguishable `(hash, value)` routes exist, remove only one
  instance per contributing key. The remaining instance can represent another
  distinct key and must survive.
- A deepest-level generation can have zero value bits. For such an input,
  remove only one matching hash instance.
- During a width transition, new full-width entries may coexist with older
  narrow entries. The agreed search/refresh design uses the old valid K until
  compaction has replenished the generation; do not assume every stored entry
  already contains the new full width.
- The goal is bounded duplication: at most the keys around currently processed
  and not-yet-retired output, not a full old bottom generation.
- It is acceptable to quantize retirement coarser than one SST. The current
  default is four 64MiB SSTs per partition (256MiB per partition frontier).
- Adaptive memtable sizing means linear-growth memtables with a 32MiB minimum.
  Do not confuse this with adaptive level sizing.
- Benchmark throughput should normally use `--skip-verify`; structural
  validation and live readers remain useful, but full post-load verification
  can dominate runtime. Never overlap disk-heavy benchmark runs.

## Relevant committed history

Newest first:

```text
61d0998 hide pending merge values until metadata publish
1eac75a hide staged bottom routes until output commit
f4655b6 refresh retained routes with ordered old-width matching
0648bdc refresh retained bottom routes during merge
aaf15bb merge bottom generations in place
c712027 preserve reads across partial merge snapshots
dd5a573 reclaim TRLMap memory during eager retirement
9ee2dc9 pipeline eager route retirement
ec31687 eager supersession with source-provenance removal
ffed5ff docs: eager-supersession design (rev 3, implementation-ready)
```

Read `docs/eager_supersede_design.md` and the above commits before materially
changing the protocol. The current uncommitted work builds on them rather than
replacing the architecture.

## Why this work was started

An earlier 200M run showed that the old metric and old bottom-fold lifecycle
could hide near-generation-scale duplication:

- sampled physical entries at peak: 468,412,048;
- immediate post-commit entries: 251,856,891;
- excess physical routes: approximately 216.56M;
- sampled bytes: 478.866MB;
- old reported ratio: 8.17855 b/e, because duplicated entries inflated the
  denominator;
- corrected post-hoc ratio: approximately 15.21 b/e.

At that peak `stage_e=0` and no migration was active, so this was genuine
physical route coexistence rather than entry shifting through migration.

The author correctly objected that old source routes should be retired behind
durable output progress instead of keeping nearly the whole prior generation
until final commit.

## Current uncommitted implementation

### `src/compaction.cpp`

- `EagerSupersedeEnabled()` now defaults ON. Set
  `AXIOM_EAGER_SUPERSEDE=0` for an ablation/control.
- `EagerSupersedeSstQuantum()` reads `AXIOM_EAGER_SST_QUANTUM`; default is 4.
- Eager seal publication/removal is restricted to bottom-style merges
  (`consumed_level_idx2 >= 0`). Ordinary shallow merges keep their existing
  fast, value-suppressed inline publication path.
- When eager supersession is active, the retained-resident relabel path is
  disabled. The output is built in the spare bottom slot; sealed snapshots are
  published; provenance-scoped source routes are retired behind the published
  frontier; final commit resets consumed input levels.
- Before source removal, the output value is made readable after its first
  durable metadata snapshot is published.
- Retirement happens after every four sealed SSTs per partition rather than
  every SST.
- `PartitionOutput::duplicate_debt_tail` and per-partition debt tracking charge
  source routes that coexist with replacements.
- Debt is incremented from the popcount of exact input-provenance masks when a
  pending removal is created.
- Debt is decremented only after its removal worker joins successfully.
- Remaining tail debt is transferred to the caller and cleared after final
  reset; failure/retry paths also clear transferred debt.
- Diagnostic-only `compact-enoent` lines were added after the anomalous run.
  They distinguish failure during allocator sequence-range lookup from failure
  during run-file discovery and print the exact inputs/output.

### `include/trl_map.h` and `src/trl_map.cpp`

- `MemoryBreakdown::duplicate_entries` was added.
- `TRLMap::AdjustTransientDuplicateEntries(int64_t)` was added.
- `transient_duplicate_entries_` is an atomic signed counter.
- `GetMemoryBreakdown()` clamps negative/transient diagnostic states to zero for
  reporting.

This is accounting only; it does not route reads or mutate entries.

### `src/main.cpp`

SEG samples now report:

- `entries`: all physical routes;
- `accounting_e`: denominator entries after removing known duplication debt;
- `dup_e`: known transient duplicated source routes;
- `stage_e`: migration staging entries.

The formula is:

```cpp
accounting_entries =
    entries > duplicate_entries ? entries - duplicate_entries : 1;
bits_per_entry = 8.0 * all_routing_bytes / accounting_entries;
```

All routing bytes stay in the numerator. Migration staging entries remain in
the denominator because migration moves entries: copied staging chunks replace
old chunks as migration advances. They are not duplicate logical population.

SEGPEAK and SEGWORST retain the physical count and the accounting/debt/staging
counts sampled at the exact peak/worst instant.

### `src/database.cpp`

Only diagnostic context was added to the generic compaction-failure line:
input IDs, consumed half, bottom flip state, and output tier.

### Untracked file

`bench/progress_monitor.sh` is untracked. Do not commit it without deciding
that it belongs in the project.

## Verification completed

### Build

Repeated clean incremental builds succeeded:

```bash
cmake --build build -j 8
```

`git diff --check` passes.

### 20M controls

Both eager OFF and eager ON completed 20M load / 10M churn tests with zero
misses. This scale does not fully exercise every resident-bottom transition but
is a useful shallow-path regression gate.

Eager OFF log:

```text
bench/results/diagnostic_noeager_20m.log
```

Eager ON log:

```text
bench/results/diagnostic_eager_q4_20m.log
```

### 100M eager, short churn

Command shape:

```bash
AXIOM_EAGER_SUPERSEDE=1 \
AXIOM_EAGER_SST_QUANTUM=4 \
AXIOM_TRLMAP_VALIDATE=1 \
AXIOM_TRLMAP_LAZY_SEGS=1 \
AXIOM_SEG_TRACE=1 \
./build/axiom-cpp --test-churn \
  --load 100000000 --churn-ops 10000000 --fixed-keyspace \
  --load-threads 8 --churn-threads 8 --get-threads 24 \
  --flush-threads 8 --compaction-threads 2 --memtable-mb 32 \
  --report-every-s 1 --skip-verify
```

Result:

- passed with 100M live keys;
- zero misses;
- zero failed SST opens in captured stderr;
- peak: 151.172MB, accounting 11.3939 b/e;
- worst: 145.431MB, accounting 12.7238 b/e;
- worst sample carried 20,887,500 duplicate routes.

Log:

```text
bench/results/eager_q4_verified_100m_10m.log
```

### 100M eager, full 100M churn

Command was the same except `--churn-ops 100000000`.

Result:

- load: 90.951s, average 1,099,493 puts/s;
- churn issuance completed at 240.684s;
- final `Churn test PASSED (100000000 live keys)`;
- zero nonzero-miss samples;
- zero failed SST opens;
- zero compaction `ENOENT`s;
- peak: 240.061MB at 173,132,771 physical entries,
  151,973,447 accounting entries, 21,159,324 duplicate entries,
  12.637 b/e;
- worst ratio: 13.7599 b/e at 194.406MB, 138,820,109 physical entries,
  113,027,719 accounting entries, and 25,792,390 duplicate entries.

Log:

```text
bench/results/eager_q4_verified_full_100m.log
```

### Exact trace-enabled reproduction

The full 100M/100M workload was repeated after adding diagnostic context, with
`AXIOM_EAGER_TRACE=1`, stdout and stderr captured separately:

```text
/tmp/axiom-trace-repro.stdout
/tmp/axiom-trace-repro.stderr
```

Result:

- load: 90.951s, average 1,099,493 puts/s;
- churn issuance completed at 240.684s;
- final test passed;
- zero `compact-enoent` lines;
- zero generic compaction failures;
- zero failed SST opens;
- zero nonzero-miss samples.

This is the closest reproduction of the anomalous run and did not reproduce
the anomaly.

## The anomalous stopped run: exact evidence and limits

Log:

```text
bench/results/eager_bottom_q4_correctedseg_rebuild_100m.log
```

Observed facts:

- five lines reported `Compaction of tier 0 failed: No such file or directory`;
- these began during load, before the failed-open storm;
- after post-load drain, reader diagnostics printed 92,415 failed SST opens;
- bucket IDs prominently included 5, 6, and 7;
- the run was manually interrupted before final pass/fail;
- therefore it did not establish actual read misses or corruption;
- the old generic failure line did not identify which input record/file was
  missing, so root cause cannot be recovered from that log alone.

Do **not** claim from this evidence that:

- an older route for the same key remained stale;
- append-at-back exposed an older version;
- eager removal selected the wrong `(hash,value)` entry;
- the output snapshot was unreadable; or
- the new code introduced two correctness bugs.

None of those mechanisms was traced. They were suggested prematurely and then
retracted. Multiple lookahead matches are legitimate false candidates for
distinct keys; a deleted generation's route is not legitimate, but this log
does not prove that such a route existed for the requested key.

The strongest evidence currently is only that the anomalous run had tier-0
input lifecycle failures before the open storm, while two completed eager runs
did not.

## Reader behavior relevant to interpreting diagnostics

`Database::Get` does not treat one failed SST open as an immediate lost read.
It:

1. resolves TRLMap candidates through allocator ranges and metadata;
2. probes candidates in recency order;
3. classifies a failed page read/open as a stale/commit-race probe;
4. sets `saw_skip`, re-resolves the bounded candidate set, and retries;
5. counts an actual benchmark miss only if the complete lookup ultimately
   fails.

Therefore, failed-open stderr alone is not a correctness verdict. Correlate it
with `stale=`, `reprobe=`, `miss=`, and final test status.

Pending merge outputs are tracked in `pending_merge_outputs_`. Once an eager
seal snapshot is published, the pending output becomes a real probe target and
is ordered before its live inputs. Unpublished future outputs remain skipped.

## Relabel experiment: do not call it a verified scheduler bug

A separate run used:

```text
AXIOM_TRLMAP_RELABEL=1 AXIOM_EAGER_SUPERSEDE=0
```

It activated retained-bottom relabel, kept 43.825M resident routes in place,
and completed one resident fold in 9.77s (`reg=0.58s`, `sweep+del=0.92s`). It
later spent over 100 seconds with tier 0 at its 8/8 cap. The run was manually
stopped.

That interval was incorrectly called a scheduler wedge. No baseline A/B or
terminal failure proved a deadlock, and later eager runs had long drain and
backpressure intervals that eventually completed. Treat the relabel result as
inconclusive, not as a verified newly introduced bug.

Log:

```text
bench/results/relabel_correctedseg_rebuild_100m.log
```

Also note: the current duplicate-debt counter is wired to eager retirement.
If relabel is evaluated again, newcomer staging/coexistence may need its own
debt accounting before interpreting mid-fold b/e.

## Recommended next steps

### 1. Review the uncommitted protocol before committing

Focus on:

- debt increment/decrement balance on success, retry, exception, and partition
  fallback paths;
- whether `duplicate_debt_tail` can leak or double-decrement;
- publication ordering: seal/close/fsync, snapshot publication, make output
  readable, then provenance-scoped removal;
- per-partition frontier correctness when snapshots union partitions with
  different progress;
- `rm_thread` lifetime and the references it captures;
- whether output read suppression can be cleared too early for routes ahead of
  the published frontier;
- exact one-instance removal semantics for duplicate `(hash,value)` entries;
- whether the four-SST quantum should be aggregate-global or per partition.

Do not redesign based solely on intuition; use a failing hash/route trace if a
correctness symptom appears.

### 2. Decide whether to retain diagnostic logging

The new `compact-enoent` context is behavior-neutral and useful for a rare
race, but it is uncommitted. Either keep it intentionally or remove it before
the algorithm commit. Avoid a half-diagnostic state.

### 3. Run a repetition/stress gate

Because the anomaly was nondeterministic, one useful gate is several sequential
100M-load runs under `AXIOM_EAGER_TRACE=1`, stopping only after post-load drain
and a short live-read period. Never run them concurrently. Require:

- no `compact-enoent`;
- no generic compaction failure;
- no failed SST opens, or if any occur, preserve the full diagnostic context;
- `miss=0` throughout;
- final pass.

If `compact-enoent` recurs, do not patch around it. Use the new stage/input
line to trace the bucket allocator and file lifecycle for that exact ID.

### 4. Tighten duplicate lag only after correctness review

The four-SST quantum produced worst observed debt around 20-26M entries, larger
than a naive 10M estimate. This can happen because four partitions advance
independently and a removal worker may trail while the next frontier
accumulates. Measure each component before changing the quantum or join policy.

Potential questions:

- Is one removal worker per partition trailing by one quantum?
- Does snapshot union wait for enough cross-partition progress?
- Can completed removal debt be decremented earlier without serializing output?
- Would a two-SST quantum materially reduce b/e without recreating the prior
  per-SST throughput regression?

### 5. After acceptance, commit and scale

Suggested commit subject if review accepts the combined implementation:

```text
retire bottom routes behind quantized seal frontiers
```

Then run 200M and 500M with:

- lazy segments;
- SEG tracing;
- structural validation if affordable;
- `--skip-verify`;
- linear-growth adaptive memtables with 32MiB minimum;
- one-second monitoring;
- no concurrent disk benchmark.

The author also wants a later RocksDB 100M rerun with tuned settings and 16
reader threads. Do that only after Axiom scale runs and never overlap disks.

## Historical comparison points

Known tuned RocksDB 100M comparison from earlier work:

- load: 581,585 puts/s;
- churn writes: 404,583/s;
- reads: 37,791/s;
- 16 reader threads, tuned Bloom configuration.

Earlier Axiom 100M comparison before the latest work:

- load: 1,106,733 puts/s;
- churn writes: 746,402/s;
- reads: 50,839/s.

Use whole-phase means for comparisons. One-second windows around compactions
can drop to roughly 160K writes/s and are not the overall mean.

## Working tree at handoff

Expected status:

```text
 M include/trl_map.h
 M src/compaction.cpp
 M src/database.cpp
 M src/main.cpp
 M src/trl_map.cpp
?? bench/progress_monitor.sh
?? docs/handoff_2026_08_05_eager_bottom.md
```

Preserve unrelated user work. Do not reset or discard the uncommitted changes.

## Final epistemic status

Verified:

- corrected denominator accounting exposes materially higher transient b/e;
- eager q4 bounds measured debt far below the earlier 216.56M full-generation
  excess;
- two completed 100M eager runs passed with zero misses;
- the exact trace-enabled 100M/100M reproduction passed;
- the anomalous run contained tier-0 `ENOENT`s before its open storm;
- the anomaly did not recur and is not root-caused.

Not verified:

- that eager retirement caused the anomalous `ENOENT`s;
- that the anomaly represented stale routes for the same keys;
- that relabel caused a scheduler deadlock;
- that the current q4 debt bound is optimal;
- that every failure path balances the telemetry counter (needs code review and
  ideally targeted fault injection).

The project is still on a strong trajectory. The immediate need is careful
review and repetition, not an architectural retreat.
