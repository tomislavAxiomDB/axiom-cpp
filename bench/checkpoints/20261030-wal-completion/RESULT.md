# WAL completion assistance: partial improvement, acceptance open

Full representative lifecycle PASS at2026-10-30T02:06:42Z. Campaign `/mnt/ebs-archive/axiom-relational-wal-completion.20261030`; comparison-analysis.json contains hashes, metrics and complete lifecycle. Unit axiom-ycsb-eval-relational-wal-completion-r1-20261030.service, invocationff22031f4dea4b4aa8346c12cba0e994; controller1121513/ticks373332034, native1121525/ticks373332561; inactiveMainPID0/exit0, permissionsrestored.

| Metric | Readable-memory baseline | Completion assistance | Change |
|---|---:|---:|---:|
| Load seconds | 525.660606 | 545.467832 | +3.768% |
| Committed transactions/s | 51,147.319921 | 53,016.256576 | +3.654% |
| CPU microseconds/commit | 468.768629 | 450.034614 | -3.996% |
| Read bytes/commit | 31,240.573481 | 31,052.635483 | -0.602% |
| Write bytes/commit | 16,513.910142 | 16,181.024189 | -2.016% |
| Peak RSS KiB | 4,987,148.000000 | 5,067,252.000000 | +1.606% |
| Routing bits/physical entry, excluding fences | 9.110670 | 9.253933 | +1.572% |
| p99 microseconds, histogram upper bound | 8,650.751000 | 8,388.607000 | -3.030% |
| p99.9 microseconds, histogram upper bound | 17,825.791000 | 17,825.791000 | +0.000% |

95,429,669 measured commits /1,800.007679969seconds. All initial/updated/reopened validation passed. Close0.835340790s, reopen66.984894581s, finalclose7.446907913s (baseline0.907071930/69.821434827/0.758910301s). CPU and mixed throughput improved, but observed load, memory and final close worsened. Fixed-duration final states differ: physical routing population rose2.20%, routing bytes3.81%, routingBPE1.57%; this does not explain every memory change. Do not claim a no-regression result or attribute the load change to noise. This is a preserved partial candidate, not a completed parent objective.

Qualification: focused assistance test plus41release gates,9ASan/UBSan cases,4exactperformance-binary relational variants,60compiler-unit/profile matches. First frozen source passed all gates. Real-I/O tests prove the sync worker executes a queued eligible job while another required write remains blocked, excludes later jobs from its obligation, retains exact bytes/recovery and sticky partial/EINTR/EIO handling, and preserves the4slot/320KiBbound. No external profiling, settings changes or TRLMap modifications.

Keep this candidate isolated in its frozen campaign. Restore its three source/test files to readable-memory before the next independent candidate; no new control. Next: selective durable-prefix notification, addressing the shared completion condition/mutex and unnecessary wakeups of ineligible prefixes. Existing traces establish completion waiting and runnable delay but do not quantify unsatisfied wake frequency; keep that limitation explicit. Prove notification/lifetime/error races and removal of the completion-to-shared-mutex dependency before representative performance claims.
