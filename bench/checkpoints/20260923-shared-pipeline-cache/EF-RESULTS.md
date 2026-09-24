# Completed E/F continuation

Both fresh-5B arms completed/PASS on 2026-09-23; the coordinator finished at
18:57:10Z. Full persistent report:
[RESULTS.md](/home/ubuntu/axiom-shared-cache-ef.20260923.3pt1_wi1/RESULTS.md).

| Workload | Load inserts/s | Transactions/s | RSS HWM GiB | Cleanup s |
|---|---:|---:|---:|---:|
| E (200M) | 3,358,560 | 169,158 | 8.488361 | 6.52657 |
| F (1B) | 3,425,440 | 837,992 | 8.656441 | 9.54091 |

16 load / 96 workload clients, 608 MiB pipeline, separately funded 64 KiB
obligatory cache floor plus sharing, WAL off, target FPR 2.5%, current loader,
rolling bottom and oversized-incoming folds. Same qualified engine as repaired
A/B/C/D. No engine changes or new control launches during this continuation.

Mean charged cache loans: E 231.984 MiB, F 152.052 MiB. Measured negative-query
FPR: E 1.8035%, F 1.7988%; live effective TRLMap K 38 in both. The joint memory
bound, floor, terminal drain, native correctness and derived geometry checks
passed. Reports include CPU/I/O, latencies, routing bytes/BPE and coverage gaps.

The user correctly rejected historical F as a control because it used the old
load algorithm. The earlier provisional roughly-5% speedup framing is withdrawn.
Current F is standalone, not a measured cache-sharing benefit. Historical E
also has loader/tree/WAL/FPR/RSS confounds. No matched sharing-disabled current-
loader E/F controls exist; none were authorized or launched.

The requested E/F run-and-report task is complete. All services are inactive,
native processes are gone, raw-device permissions are restored, and native and
derived manifests verify. Evidence is on root EBS. No active benchmark remains
in this campaign. Further controls or implementation changes are not started.
