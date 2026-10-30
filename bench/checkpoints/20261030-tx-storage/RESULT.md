# Compact transaction storage result

Full representative run completed PASS at 2026-10-30T05:52:09Z. Unit inactive/MainPID0/exit0; raw-device permissions restored. User explicitly accepted and directed keeping the load improvement. Transaction underfeeding outside compaction remains the active parent task.

| Metric | Readable-memory | Transaction storage | Change |
|---|---:|---:|---:|
| Load seconds | 525.6606 | 509.5512 | -3.065% |
| Load entries/s | 1,901,533.2919 | 1,961,650.2102 | +3.161% |
| Measured commits/s | 51,147.3199 | 53,281.6169 | +4.173% |
| CPU us/commit | 468.7686 | 436.8121 | -6.817% |
| Peak RSS KiB | 4,987,148.0000 | 5,043,520.0000 | +1.130% |
| Read bytes/commit | 31,240.5735 | 31,067.4041 | -0.554% |
| Write bytes/commit | 16,513.9101 | 16,289.7369 | -1.357% |
| Read IO/commit | 4.1530 | 4.1658 | +0.309% |
| Write IO/commit | 0.2863 | 0.2821 | -1.489% |
| Routing bytes, excluding fences | 2,136,943,072.0000 | 2,208,942,480.0000 | +3.369% |
| Routing bits/physical entry | 9.1107 | 9.2208 | +1.208% |
| Physical route entries | 1,876,431,146.0000 | 1,916,494,179.0000 | +2.135% |
| False candidates/commit, warmup+measurement | 0.2563 | 0.2581 | +0.685% |
| Mean latency us | 1,873.6542 | 1,798.6642 | -4.002% |
| p99 latency upper us | 8,650.7510 | 8,650.7510 | +0.000% |
| p99.9 latency upper us | 17,825.7910 | 17,825.7910 | +0.000% |

Measured commits: 95,907,286 in 1,800.006558705 seconds. Load: all 999,561,142 entries; 16 loaders finish within 0.001651052 seconds. Load Flush 0.107770365 seconds; 10,000 initial checks PASS. All updated-state and reopened-state checks PASS. No resource, allocator, caller/worker, cache, compaction, routing/FPR, storage or compiler-profile changes. TRLMap untouched.

Lifecycle: close 0.825526889 s, reopen 68.425447751 s, final close 9.553309625 s. Final close is longer than the readable-memory baseline 0.758910301 s; this cost is retained explicitly and is not explained away as noise. Final namespace 316,061,777,920 allocated bytes and 313,003,436,761 logical bytes; all 36,193 unrelated catalog nodes unchanged.

Qualification: 2 focused, 53 release, 13 ASan/UBSan, 4 exact-performance-binary fixtures, and PostgreSQL/legacy semantic/reopen parity all PASS on the first attempt. Focused allocation counts: 40 growth allocations for 4,096 private writes; 10 preparation allocations for 4,096 temporary key locks. This establishes allocation shape, not independent attribution of the entire measured speedup.

Comparability: single full candidate versus retained valid baseline; independent runs do not isolate machine variation. Fixed-duration runs finish with different committed write counts and compaction states. Routing population rose 2.135%, routing BPE 1.208%, peak RSS 1.130%; these are measured increases, not an all-axis dominance claim. False candidates per commit are not a measured absent-query FPR. Recorded-counter analysis during the run did not attach an external profiler.

The previous WAL-events candidate was rejected and reverted before this candidate. Its full load took 584.143844879 s, so this retained load is 12.770% faster than that candidate and 3.065% faster than readable-memory. All rejected source, hashes and evidence remain available.

Evidence: /mnt/ebs-archive/axiom-relational-tx-storage.20261030/comparison-analysis.json contains input hashes, raw arm data, normalized costs, lifecycle records and namespace checks. Source manifest, exact plan, compiler-profile receipt and tracked run identities are adjacent. Current worktree is the retained candidate; no commit or push.
