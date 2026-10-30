# WAL/catalog overlap result

Full representative run PASS, 2026-10-30 06:58:30–07:49:19 UTC. Unit inactive, MainPID 0, exit 0; raw-device permissions restored. On 2026-10-30 the user said the result was good enough for now and directed moving on unless another attempt was already queued. None was queued. Keep the accepted compact transaction storage and this WAL/catalog overlap implementation; stop this optimization campaign. This disposition is not a claim of no regression on every resource axis or of complete production readiness.

| Metric | Accepted transaction storage | WAL/catalog overlap | Change |
|---|---:|---:|---:|
| Load seconds | 509.5512 | 513.5843 | +0.792% |
| Load entries/s | 1,961,650.2102 | 1,946,245.4139 | -0.785% |
| Measured commits/s | 53,281.6169 | 54,645.8827 | +2.560% |
| CPU us/commit | 436.8121 | 431.0835 | -1.311% |
| Peak RSS KiB | 5,043,520.0000 | 5,295,844.0000 | +5.003% |
| Read bytes/commit | 31,067.4041 | 31,051.6622 | -0.051% |
| Write bytes/commit | 16,289.7369 | 16,207.1522 | -0.507% |
| Read IO/commit | 4.1658 | 4.1946 | +0.692% |
| Write IO/commit | 0.2821 | 0.2954 | +4.713% |
| Routing bytes, excluding fences | 2,208,942,480.0000 | 2,242,552,784.0000 | +1.522% |
| Routing bits/physical entry, excluding fences | 9.2208 | 9.2398 | +0.207% |
| Physical route entries | 1,916,494,179.0000 | 1,941,639,742.0000 | +1.312% |
| False candidates/commit, warmup+measurement | 0.2581 | 0.2597 | +0.612% |
| Mean latency us | 1,798.6642 | 1,753.3617 | -2.519% |
| p99 latency upper us | 8,650.7510 | 7,995.3910 | -7.576% |
| p99.9 latency upper us | 17,825.7910 | 17,301.5030 | -2.941% |

All 999,561,142 entries loaded in 513.584327464 s. Measurement: 98,363,127 committed transactions in 1,800.009846261 s. Initial 10,000 checks and updated/reopened business-state validation PASS. The recorded full-phase throughput is 54,645.882746 commits/s; use the machine-readable phase duration as authority.

Outside recorded merge producer-through-retirement lifecycles, all wholly contained one-second operation intervals give 64,024.575378 → 65,827.010763 commits/s (+2.815%). Selected durations are 1,013.349712 → 994.359477 s; intervals crossing a merge boundary are excluded. CPU/device samples have independently selected intervals: mean process cores 25.446639 → 25.731126. Flush work remains allowed. This is supporting evidence, not a device-saturation claim.

Lifecycle: close 0.825526889 → 0.684119701 s; reopen 68.425447751 → 64.962942040 s; final close 9.553309625 → 0.662449204 s. Recorded measured merge lifecycle coverage 526.281840846 → 545.908197799 s.

Final namespace allocated bytes 316,061,777,920 → 402,010,406,912 (+27.194%); logical bytes 313,003,436,761 → 397,911,672,029. All 36,430 unrelated catalog nodes unchanged. Fixed-time runs complete different write counts and finish at different compaction states; this is not an equal-state space-amplification comparison. The larger final allocation and RSS remain recorded costs, with attribution unresolved. No extra run was launched to explain them after the user's stop/redirection.

Qualification: 3 focused, 54 release, 14 ASan/UBSan and 4 exact-performance-binary fixtures PASS; SQL/legacy business and reopen parity PASS. The deterministic test holds a WAL data write, proves catalog body IO progresses, and prevents header/barrier/acknowledgement until the prefix completes. Crash, incomplete-prefix, error and already-covered-prefix cases passed. Revision 1 was qualified but refined before a representative launch to avoid redundant catalog writes; its evidence remains under revision-1.

Configuration unchanged: 16 loaders, 96 mixed callers, 600 s warmup, 1,800 s measurement, 608 MiB pipeline, 32 adaptive shards, 8 flush workers, 4 compaction workers, 2 merge partitions, K=8, rolling bottom, 5% routing FPR target, existing cache sharing, glibc MALLOC_ARENA_MAX=16, raw /dev/nvme2n1, synchronous mixed WAL. Compiler profile matched all 60 units. No TRLMap, shared harness or accepted compact-storage change. Source manifest SHA256 16e93e2d74c04b32c61945491237f94395f111d1694abe67844fc15b0007dbea; all 454 current source/test/harness files checked against it match.

Limitations: one full candidate versus an existing valid baseline; no paired repeat isolates machine variation. Engine false-candidate counters include warmup and are not an absent-query FPR. The representative workload does not enable foreign-key constraints and cannot establish FK throughput. Broader relational/index/FK and production qualification remain open. No commit or push.

Evidence: comparison-analysis.json, quiet-comparison.json and their analysis scripts retain inputs, hashes, selections, counters, resource intervals and lifecycle. Packet representative-axiom-r1 contains the exact plan, run-status, logs, catalogs and tracking. Unit axiom-ycsb-eval-relational-wal-catalog-overlap-r1-20261030.service; invocation 770f090b0f974d098cda6893d0be9e5a; controller 1497710/start ticks 375391231; native 1497724/start ticks 375391665.
