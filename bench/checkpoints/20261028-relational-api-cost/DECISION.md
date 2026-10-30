# Relational API cost investigation

User direction (2026-10-28): defer positive-membership/FK acceleration research;
deeply investigate why the reusable transaction/relational path is slower than
the hand-managed baseline. Investigation is the current deliverable; the wider
production/evaluation objective remains open. No production implementation or
configuration change, commit, or push is part of this diagnostic.

## Observed regression

Accepted checksum TX baseline: 62,494.7528 commits/s, 279.603 s initial load.
Original relational API: 47,685.9210 commits/s, 765.437 s initial load.
Same 999,561,142 initial entries, 16 loaders, 96 callers, 600/1800-second
warmup/measurement, synchronous mixed commits and recorded engine profile.
All common native include/src/lib and legacy workload source hashes match.
The original measured relational layer predates the unbuilt FK edits now in
the worktree. Use its sealed source, never silently build the current worktree.

## Dependency chain and competing explanations

Business operation -> typed key/row construction -> native snapshot reads ->
relational existence/old-row/index checks -> native private write buffering ->
deduplicated ownership/conflict validation -> WAL + memtable publication ->
release ownership -> wait for durable WAL. Background flush/compaction runs
under the unchanged production profile. Same native transaction code is used
on both sides; new work and larger records can increase its CPU/I/O demands.

Candidates: repeated reads on Update; Insert absence probes; full row decoding
for narrow projections; redundant primary-key encoding and temporary allocation;
larger keys/values; transactional Insert loader versus direct KV loading.
Possible amplification: older snapshots and additional background work. These
must not be presented as measured root-cause shares without isolation.

## Next discriminating checks

1. Recover paired archived CPU/device counters and verify comparison provenance.
2. Count exact native calls, transferred bytes and row work for each unchanged
   business operation; verify using a bounded instrumented fixture if feasible.
3. Separate mandatory constraint work from avoidable rereads/materialization.
   Quantify the byte-format delta independently of unequal final populations.

No fresh representative benchmark is required merely to reproduce the known
gap. Any diagnostic fixture must be labeled nonrepresentative and preserve its
recorded fixture settings. All builds/runs hold the benchmark lock, retain
MALLOC_ARENA_MAX=16, and use unique owned scratch namespaces. No raw-device run
or retained database modification is currently planned.

## Acceptance and boundaries

Deliver reproducible evidence, source-level dependency explanation, quantified
work/byte differences, ranked remedies with correctness requirements, and
explicit attribution limits. Do not assign the entire 23.7% loss to one suspect
or claim a recovered speedup without representative validation. Existing dirty
FK/native changes and every validated production resource setting are preserved.

Counter fixture launched 2026-10-28T22:26:46Z: axiom-api-cost-fixture-20261028-r1.service; invocation a26d0c1bd8c34063ba6452e8452b5a71; runner PID163648. Evidence/status `/mnt/ebs-archive/axiom-relational-api-cost.20261028/fixture-r1`. Uses recorded small correctness fixture and hash-verified historical native archive, fresh sealed relational source, no raw device.

Counter fixture r1 failed harness compilation due to a local type alias collision; no database opened. Alias fixed. Fresh r2 launched 2026-10-28T22:29:30Z: axiom-api-cost-fixture-20261028-r2.service; invocation 746ac69269b6481d91992afa4758c3d7; runner PID163753. Status/evidence `/mnt/ebs-archive/axiom-relational-api-cost.20261028/fixture-r2`.

## Investigation complete; optimization and wider objective remain open

The archive analyzer verified 252 identical common source files, matching
production settings/environments and accepted binary hashes. CPU per commit
increased 42.54%; the initial logical key/value representation grew 26.64%.
The complete-operation model has 20.23 -> 32.82 read-key requests, with all
12.59 extra calls serial; native logical write counts remain unchanged.

The r2 fixture completed PASS with systemd Result=success/ExecMainStatus=0.
All 1,000 paired outcomes and initial/final nine-table contents matched. An
independent 220-check verification confirmed read/write/byte formulas, request
counts and final cardinalities. Foreground allocation requests were 161,167
vs 352,718; requested allocation bytes were 17,561,844 vs 39,380,718. This is
fixture work accounting, not representative throughput or retained memory.

Report: `docs/relational_api_cost_investigation.md`. Reproducible archive model:
`bench/relational/analyze_api_cost.py`; result
`/mnt/ebs-archive/axiom-relational-api-cost.20261028/archive-analysis.json`.
Native counter review corrected scan_device_ops to shared scan/MultiGet I/O
waves, not individual scan requests. Single-Get counters exclude MultiGet work.

No production implementation/settings changed and no existing DB was opened.
Positive-membership research remains deferred by the user. No active or queued
successor benchmark, commit or push. Requested investigation is complete;
performance remediation, unqualified native FK work and the broader production
objective remain open. First implementation candidate is bounded reuse of
transaction-owned already-checked row images, followed by grouped strict Insert
checks and projection decoding. Preserve private writes, conflict tracking,
savepoints, error poisoning and index before-images. Do not claim a recovered
speedup before the unchanged representative end-to-end validation.
