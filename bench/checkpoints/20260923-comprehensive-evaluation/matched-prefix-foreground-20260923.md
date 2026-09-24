# Foreground-byte policy: matched partial prefixes

Recorded2026-09-23T21:25Z. Candidate is STILL RUNNING; no final1B or cleanup
claim. Baseline was stopped by the user, not an observed engine failure.
Both fresh5B loads,96workload clients,WALoff,.025FPR,608MiBpipeline plus64KiB
floor and sharing. Independent random streams, not seeded replay; single trial.

| Metric | Stopped baseline, before stop request | Foreground-byte candidate |
|---|---:|---:|
| Estimated logical operations | 484,270,589 | 484,208,797 |
| Workload seconds | 1,380 | 1,320 |
| Estimated tx/s | 350,921 | 366,825 |
| Runs consulted/scan | 16.151 | 8.948 |
| Physical scan pages/scan | 14.276 | 7.808 |
| READ average us | 246.74 | 235.52 |
| READ p99 us | 892.41 | 1,586.17 |
| SCAN average us | 1,233.34 | 1,178.66 |
| SCAN p99 us | 4,632.57 | 6,737.92 |
| Workload device read GiB | 3,304.811 | 3,352.139 |
| Workload device write GiB | 56.964 | 1,356.897 |
| Process CPU us/estimated transaction | 52.265 | 54.422 |
| Sampled process-HWM counter GiB at prefix end | 8.879768 | 10.061348 |
| Optional admission claims before heartbeat | 0 | 82 |

Approximately4.5%higher throughput and45.3%fewer physical scan pages are NOT
an unqualified win: higher p99,CPU/op,peak memory and~23.8xdevice writes remain.
The main identified excess work is the729.538GB-input bottom rewrite induced by
a1.376GB optional upstream promotion; see foreground-fold-decision-record.md.
The broader final workload outcome and cleanup still need verification.

Logical count is heartbeat engine calls*10/11, not exact RMW accounting. Prefix
counts differ0.013%; per-class latency is native cumulative engine-call latency,
not combined RMW. CPU/I/O samples cover>99.96%of both windows and include
background work. HWM is sampled from the kernel counter, includes load, and is
not the eventual time(1)whole-process final HWM. No extra benchmark/profile ran.

Baseline root: /home/ubuntu/axiom-eval-static.20260923.31r5rjbe/runs/M1-on
Candidate root: /home/ubuntu/axiom-foreground-fold-5b.20260923.rddeylcr
Tools: mixed_partial.py --max-estimated-ops484270589; baseline additionally
--before-unix-us1790195002000000. Actual CLI options and values are separate
arguments. Resource helper: bench/analyze_ycsb_interval.py, baseline Unix
1790193621..1790195001 and candidate1790197191..1790198511. Memory samples
last-before-end: baseline1790195000399ms,candidate1790198510189ms.
