# Completed idle-release policy repair: A/B/C/D

All four fresh5B arms completed/PASS2026-09-23T17:21:51Z. Full persistent report:
[RESULTS.md](/home/ubuntu/axiom-shared-cache-idle.20260923.tdwb42h0/RESULTS.md).

| Workload | Original sharing ops/s | Fixed ops/s | Change | Fixed RSS HWM GiB |
|---|---:|---:|---:|---:|
| A1B | 1,601,760 | 1,621,390 | +1.23% | 8.650 |
| B1B | 914,139 | 922,971 | +0.97% | 8.496 |
| C500M | 700,088 | 786,100 | +12.29% | 8.444 |
| D1B | 1,174,980 | 1,176,240 | +0.11% | 8.483 |

C now loans607.03125MiB of608MiB, including7.03125MiB slab metadata;600MiB is
page payload. The64KiB obligatory floor is separate. Joint bounds, terminal
drain, native correctness and effectiveK/FPR validators passed.38gates and
sanitizers passed before the native smoke/full sweep. No statistical significance
claim: independent load/compaction timing differs. BREADp99 worsened304->335us;
A/C/D workloadCPU/op increased2.6/2.0/5.8%. Dcleanup-inclusive throughput flat.
Detailed report includes all load/cleanup/resource/latency/routing metrics and
non-sharing comparisons with configuration caveats. Uncommitted.

The user then requested E200M/F1B; see EF-ACTIVE.md. That parent task remains
active: do not stop at the completed A/B/C/D report or at the E/F launch.
