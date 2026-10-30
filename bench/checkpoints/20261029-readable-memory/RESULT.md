# Readable-memory ownership: representative result

The full candidate lifecycle passed on 2026-10-29 at 23:16:19 UTC. Source and receipts: `/mnt/ebs-archive/axiom-relational-readable-memory.20261029`; `comparison-analysis.json` records input hashes and comparisons.

| Metric | Shared-v2 baseline | Candidate | Change |
|---|---:|---:|---:|
| Full load, seconds | 554.704 | 525.661 | -5.24% |
| Measured commits/s | 49,726.285 | 51,147.320 | +2.86% |
| CPU microseconds/commit | 482.505 | 468.769 | -2.85% |
| Read bytes/commit | 32,083.7 | 31,240.6 | -2.63% |
| Write bytes/commit | 17,026.0 | 16,513.9 | -3.01% |
| Peak process RSS, KiB | 4,824,220 | 4,987,148 | +3.38% |
| Mixed-end routing bits/physical entry, excluding fences | 8.85691 | 9.11067 | +2.87% |
| Committed p99, microseconds (histogram upper bound) | 8,650.751 | 8,650.751 | unchanged |
| Committed p99.9, microseconds (histogram upper bound) | 17,825.791 | 17,825.791 | unchanged |
| Reopen, seconds | 69.662 | 69.821 | +0.23% |

92,065,615 measured commits over 1,800.008586 seconds. Initial, updated and reopened validation passed. Close/final close took 0.907/0.759 seconds; no reclamation errors or obsolete-file backlog reported. Sixteen loaders finished within 2.714 ms. Resource settings, workload and compiler flags were unchanged; no extra profiling ran during this candidate.

The candidate combines the preceding immutable metadata view and the new readable-memory membership; this is not an isolated measurement of each change. Relative to the previous metadata-view run, throughput is only about 0.81% higher; that older run included external profiling and cannot establish an isolated 0.81% gain. The current result does not close the gap to the historical hand-managed 62,494.753 commits/s, whose harness differs.

The held-lock tests establish that point/MultiGet/scan/conflict reads no longer need the scheduling mutex to discover immutable memory, and short memory pins do not extend through disk I/O. The measured gain is modest. RSS and routing BPE increased, so this is not an unqualified improvement on every RUM axis. Fixed-duration runs finish different transaction counts and compaction states; the 2.88% greater mixed-end physical route population does not by itself explain all extra memory. Keep the parent optimization open.

Qualification: 77 release/focused checks, 23 ASan/UBSan checks, eight scan/transaction oracle checks, four production-binary relational variants, and PostgreSQL/hand-managed operation parity/reopen. Two existing ownership/recovery fixtures were corrected without changing the candidate runtime implementation: the old pre-v3 WAL/replay assumptions and the scan observer's treatment of the current membership ownership reference. All failed receipts and prior sources are retained.

Next action: implement the already-profiled pool catalog body/header dependency removal with unchanged format, barriers and memory bound; prove crash/retry/retirement ordering before a full candidate run against this completed baseline. No more control runs.
