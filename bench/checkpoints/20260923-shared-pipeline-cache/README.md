# Shared pipeline / page cache implementation

Latest2026-09-23: idle-release and no-forecast-shedding repair implemented;
38gates+sanitizers+native qualification passed. All representative5B A/B/C/D
arms completed/PASS: see IDLE-RESULTS.md. C+12.3% reads/s with607MiB loan;
A/B/D changes small, CPU/latency tradeoffs recorded. The requested E/F
continuation also completed/PASS at 18:57:10Z: E 169,158 transactions/s and F
837,992 transactions/s. See EF-RESULTS.md; EF-ACTIVE.md preserves lifecycle
history. Old-loader F is NOT a valid control, and the provisional roughly-5%
speedup claim was withdrawn. No active campaign remains. Original notes below
are historical, including their old policy and completion statements.

User authorized building the future pipeline-sharing mechanism, including a
non-reclaimable cache-capacity floor. No commit/push or unchanged control run
was requested. Existing reserved-flush-workspace changes are preserved.

## Decision record

Opportunity: idle write-pipeline capacity cannot currently serve reads. This
is a feature implementation, not a claim that the preceding FPR experiment
identified a cache-size bottleneck or established a predicted speedup.

Existing dependencies: active and prepared sets reserve their maximum footprint;
immutable ownership retains those reservations through flush publication and
reader drain. Compaction workspace is a separate partition. Cache hits copy
pages under a shard mutex, and misses issue I/O only after that mutex is released.

Rejected shortcut: lending unused space *inside* a live generation's promise
without first changing its allocation contract would overcommit the bound.
Implemented: borrow only unreserved bytes; existing fixed page_cache_bytes is
the separately funded obligatory floor. Elastic slabs charge page data AND
fixed slot metadata. Constant control bookkeeping is separately reported.
Virtual mappings reserve addresses without touching payload pages. Reclaim
removes a slab from lookup, drains only its short copy critical section,
MADV_DONTNEEDs its physical pages, then returns credits. Writer admission computes
the original no-cache grant and reclaims as needed without the budget mutex
held. Pending writer requests prevent regrowth. Fold workspace is not lent.

Control signal: growth of arena allocations + record blocks + flush-snapshot
reservations against their retirement by flush. Includes old value versions
from update churn; logical on-disk record size alone would miss that pressure.
Sample every 250ms without a per-Put counter. Four demand samples before growth;
immediate pressure shrink; retain predictive write headroom. This policy is
advisory: exact reservations cover races/bursts between samples. Cache contents
are immutable SST pages, not additional memtables or persistence-only TRL files.

Replacement dependency: admission -> cache resize -> one cache shard copy ->
physical discard -> credit release -> memtable allocation. No edge to disk I/O,
WAL, route publication, flush completion, or reader grace periods. Independent
shards and dedicated fold admission must proceed while a cache copy is held.

## Acceptance and verification

Keep off-mode cache behavior, disk formats, routing, WAL and recovery unchanged.
Test floor survival, grants identical to no-cache admission, combined cap,
physical reclaim, independent progress under a held copy, concurrent resize/
retirement/lookup identity, shared-state lifetime, fill/drain policy, overwrite
visibility, scans, flush/compaction and reopen. Build the real YCSB adapter and
engine; expose floor/loan/peak/reclaim/pressure metrics. Do not claim a measured
speedup from unit tests. Reuse existing 1x baseline for any representative run,
explicitly noting source differences. The primary completed 2.5% FPR control
includes the same reserved-flush-workspace changes.

Configuration: `axiom.page_cache_bytes=65536` remains the guaranteed payload
floor; `axiom.page_cache_share_pipeline=true` enables borrowing and requires
`axiom.memtable_pipeline_budget_bytes>0`. Default is false. Elastic payload
capacity is less than its charge because indexing metadata is included.

Status: implemented and correctness-qualified, opt-in and uncommitted.
The two short qualifications and representative5B+1B A candidate are complete.
See FULL-RESULTS.md: A measured+1.0% with the joint memory bound intact, but the
advisory controller shrinks too aggressively (47.5MiB average loan, zero40% of
sampled A time). Do not treat the small single-run gain as statistical proof or
the mechanism's limit. No active benchmark, B/C/D sweep or policy correction.

Build: configure the existing YCSB CMake tree with BIND_AXIOM and BUILD_TESTING,
then build ycsb, test_shared_page_cache and test_shared_pipeline_cache alongside
the existing budget/cache/flush/recovery targets. CTest names for the new gates
are shared_page_cache, shared_pipeline_cache, and shared_pipeline_cache_wal.
The standalone cache fault test links `-Wl,--wrap=madvise`; its ASan/UBSan and
TSan binaries/logs are preserved here. The native harness smoke runner and
validator are smoke.sh and verify_smoke.py. The runner requires an exact user
service identity and fresh, explicitly named scratch/results directories.
