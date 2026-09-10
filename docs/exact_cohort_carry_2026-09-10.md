# Exact-K disk cohort carry

This is an opt-in, source-only candidate based on the measured V14 engine.
It contains no private-preparation changes. Enable with
`AXIOM_STREAMING_EXACT_COHORT_CARRY=1` in the candidate launcher; the engine
variable is `AXIOM_EXACT_COHORT_CARRY=1`. The launcher rejects enabling the old
full+full fusion simultaneously. Both features default off.

## Work eliminated and limits of the prediction

The prior full+full experiment directly bypassed 216,511,272 intermediate
records, only 3.424% of its reference's 6.322928B merge outputs. Its larger 5.92%
whole-run work reduction also reflected changed cohort cadence/occupancy; its
FPR regressed and it is not an accepted performance/quality win.

For V14, a text-ledger reconstruction finds 43 completed non-bottom disk-cohort
merges whose newest input was produced by an earlier recorded merge. The
newest inputs total 527,633,232 records: 133,382,320 across six K4 cohorts and
394,250,912 across 37 K8 cohorts. That is 8.332% of 6,332,456,300 recorded streaming
output records. Stable-bottom physical IDs 48–50 and L0-only input merges are
excluded. This is an opportunity ceiling, not a runtime eligibility result:
downstream room, source completion, recency and unchanged workspace guards can
decline the composition. Saved physical work alone is not a throughput claim.

## Composition and authority

When a lower disk tier holds exactly K−1 complete runs and its upstream cohort
is already complete, carry merges both directly into the existing next tier.
The upstream cohort supplies the missing nominal Kth run. Full+full instead
produced K+1 nominal runs' worth in one ID; this path cannot do that. Candidate
priority precedes the ordinary upstream merge that would write the discarded
intermediate run. A busy/deepening/incompatible chain falls back without waiting
to manufacture a cohort. The candidate's own output is never stable bottom.

Both source tiers and the ordinary destination slot are claimed under the
existing scheduler mutex, with complete-run and immutable metadata identity
revalidation. The oldest complete L0 generation may be the upstream cohort only
if its exact physical IDs cover its whole routing level; coalesced/memory
inputs and other generations sharing that level are rejected. Other L0 routes
and active memtable fallback remain untouched. Existing min-sequence merge rank
and max-sequence read-rank guards preserve newest-version ordering.

The existing hash/source-mask journal, output-before-source publication,
durable metadata commit, all-original-input recovery authority and terminal
source-level retirement are reused. No new route representation, canonical
intermediate ID, journal pass, or memory input is introduced.

## Memory and fingerprint quality

K ordinary reader buffers are divided among the K−1+Kup actual cursors; the
existing one-page tournament reserve, direct-I/O alignment and aggregate live
range cap remain intact. The routing allowance uses the existing one-bit-per-
owned-physical-entry rule over the unique lower, upper and destination levels.
All three are exclusively claimed, each level is counted once before routing,
and no other merge can credit the same level concurrently. The existing
coordinator count, 8 MiB external floor, runtime gate and map-overlap/debt
accounting remain unchanged. Full+full retains its stricter subtraction of the
extra upper population. The old size-ratio guard limits adding an *extra* nominal
run and is retained for full+full fusion. It is unnecessary for exact-K, where
the incoming cohort is precisely the run ordinary promotion would put in the
free Kth slot; actual reader and route workspace gates still apply.

For the unique-key load, upper physical population U equals the hypothetical
intermediate run's population U′, so the union is exactly the ordinary next
stage's allowance. With overwrites, U can exceed deduplicated U′: the invariant
is the unchanged global one-bit bound over uniquely owned physical entries,
not byte-identical allowance to a hypothetical already-deduplicated job. The
sufficient external-format admission check uses the same union allowance and
can conservatively decline extremely imbalanced cohorts.

The normal global fingerprint contract and normal full-hash empty/nonempty
destination geometry logic are unchanged. The bound counts physical source
routes, as existing merges do; duplicate-heavy input can collapse during the
merge. This does not promise byte-identical final occupancy or observed FPR:
executing an exact cohort earlier still changes its regeneration time, and
end-to-end FPR, routing BPE, RSS and cleanup remain acceptance checks.

## Evidence and source-only tests

Logs distinguish opportunities, declined snapshots/claims, actual claims and
successful commits. The commit reports upstream physical records and SST
bytes bypassed. Record count is an upper bound on the intermediate merged
output when source keys overlap; for the unique-key load it is exact. Claims
alone must not be counted as completed work savings.

The existing `upper_cohort_fusion` executable has a separate
`--exact-carry` mode and CTest entry `exact_cohort_carry`. It seeds 3 lower runs
for K4, exercises actual upper and disk-only L0 carry with old full+full fusion
disabled, verifies successful carry counters and both source levels empty,
and retains concurrent overwrite/Get/Scan, unchanged value-width/transient
ceilings, memtable fallback, reopen and durable-seal crash tests. A full lower
K cohort is explicitly rejected by exact-K, and coalesced L0 input follows
ordinary admission. The output's witnessed K must meet the ordinary contract.

Root's coordinated build succeeded. All 11 focused CTests passed in 10.88 s,
including `exact_cohort_carry` (2.32 s), unchanged full+full fusion, geometric
deepening, streaming/bottom crash recovery, recency and scan tests. The exact
fixture logs confirm actual upper carry of 3+8 physical runs and L0 carry of
3+2 physical runs, both with nominal output count 4, plus the two intentional
durable-seal crash claims. Concurrent reads/scans, source retirement, reopening,
the output fingerprint contract and the existing 8 MiB gate all passed.
These are correctness/ownership results, not representative performance proof.
Logs: `/tmp/axiom-exact-carry-focused-tests.log` and the build's
`axiom-build/Testing/Temporary/LastTest.log`.

## Frozen candidate and benchmark identity

The V19 exact-K engine and complete tracked/untracked source patch are frozen in
`/mnt/nvme1/axiom-streaming-v19-exact-engine.KbVHfl7Y`.
Engine SHA-256:
`91c5539f1f98ae1ffe7128fbb122fd35b640fc7ef4b1d7d68f9e21326d973fc1`.
It is independent of the V18 byte-key sorting/cached-prefix candidate: the
comparison reference remains the completed V14 run, not a new control.

At 04:30:11 UTC on 2026-09-10, the 100M-load/1M-workload-E gate started in
`/mnt/nvme1/axiom-streaming-v19-exact-gate.20260910T043011Z.QjIa2Q`, unit
`axiom-ycsb-range-e-streaming-v19-exact-gate-20260910T043011Z.service`.
Exact carry is enabled; old full+full fusion is disabled.

The gate exited 0 at 04:31:14 UTC. Load: 100M in 35.9337 s, 2.78291M inserts/s.
Workload E: 1M operations in 25.2816 s, 39,554.4 ops/s, including 950,206 scans
and 47,989,619 returned items. Scan, database and decode error counters were all
zero. All three carry claims committed, bypassing 20,278,608 intermediate
records and 2,966,515,712 input-SST bytes in the unique-key load. Cleanup took
1.42918 s; peak RSS was 817,168 KiB. Final query FPR was 0.045258 and mean false
candidates 0.046331. The route gate peaked at 8,385,073 bytes, below the existing
8 MiB allowance, and finished at zero live reservation. This establishes the
gate result, not a representative performance win.

The 2B load candidate started at 04:31:32 UTC on 2026-09-10 in
`/mnt/nvme1/axiom-streaming-v19-exact-2b.20260910T043132Z.HK5SSI`, unit
`axiom-ycsb-range-e-streaming-v19-exact-2b-20260910T043132Z.service`.
It is active; no outcome is claimed. The same frozen engine is used, with
16 clients, exact carry enabled and full+full fusion disabled.
