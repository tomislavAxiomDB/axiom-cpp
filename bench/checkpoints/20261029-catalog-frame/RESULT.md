# Combined catalog-frame candidate: not accepted

Full representative lifecycle PASS at2026-10-30T00:36:53Z, with all initial/updated/reopened checks, final close and permission restoration. Campaign `/mnt/ebs-archive/axiom-relational-catalog-frame.20261029`; comparison-analysis.json contains hashes, metrics and lifecycle evidence. Unit axiom-ycsb-eval-relational-catalog-frame-r1-20261029.service, invocation44fb0b74fcfd42a6808bed9576223011; controller1043783/ticks372790287, native1043795/ticks372790798; now inactive/MainPID0/exit0.

| Metric | Readable-memory baseline | Catalog-frame candidate | Change |
|---|---:|---:|---:|
| Load seconds | 525.660606 | 572.808539 | +8.969% |
| Committed transactions/s | 51,147.319921 | 51,693.846971 | +1.069% |
| CPU microseconds/commit | 468.768629 | 470.145016 | +0.294% |
| Read bytes/commit | 31,240.573481 | 31,183.845933 | -0.182% |
| Write bytes/commit | 16,513.910142 | 16,440.538582 | -0.444% |
| Write requests/commit | 0.286341 | 0.256886 | -10.287% |
| Peak RSS KiB | 4,987,148.000000 | 5,108,120.000000 | +2.426% |
| Routing bits/physical entry, excluding fences | 9.110670 | 9.115064 | +0.048% |
| p99 microseconds, histogram upper bound | 8,650.751000 | 8,257.535000 | -4.545% |
| p99.9 microseconds, histogram upper bound | 17,825.791000 | 17,825.791000 | +0.000% |

93,049,331 measured commits /1,800.007862675 seconds. The real-submission tests establish removal of the body-completion -> header-submission dependency. Write requests per commit fell10.29%, but throughput rose only1.07%, CPU/commit rose0.29%, peakRSS rose2.43% and load elapsed rose8.97%. No claim that the load difference is noise or caused by the catalog change alone. Single runs complete different write counts/compaction states. This fails the required no-regression acceptance; preserve the candidate and full tests in its frozen campaign, restore only its three changed source/test files from the qualified readable-memory baseline, and do not stack another candidate on an unaccepted change. No new controls.

Qualification: focused storage-pool plus40 release checks,8 sanitizer checks,4 exact performance-binary variants; allPASS on first frozen source.60compilerunits and all validated resource/workload fields matched. No external profiling during the representative run. TRLMap unchanged.

Parent remains OPEN. Next dependency: the barrier worker waits for data jobs that can still be queued awaiting another worker's scheduling. Existing corrected owner trace attributes43.10% of sampled sync-worker blocking to WAL completion; writer runnable delay is material relative to its CPU time. Investigate bounded completion assistance: let the already-running sync worker execute an eligible queued job from its immutable completion prefix before sleeping. Keep the existing four slots, four workers, payload bound, grouping/padding/rotation and fsync policy. No speculative bypass of required data completion or unrelated later work. Deterministically park workers and hold one real pwrite to prove queued independent data reaches I/O while acknowledgement remains blocked; test failures, exact bytes and recovery, then representative measurement against readable-memory.

Lifecycle seconds: close0.793031302, reopen67.225763147, finalclose9.263616744 (readable-memory finalclose0.758910301). Include the final-close increase in the rejection, not only mixed-phase throughput.
