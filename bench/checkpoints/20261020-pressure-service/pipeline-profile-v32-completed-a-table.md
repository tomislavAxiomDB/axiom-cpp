| Metric | v32 | v29 | September code control |
|---|---:|---:|---:|
| Load inserts/s | 3,311,630 | 3,206,670 | 3,467,860 |
| A ops/s | 1,543,510 | 1,545,340 | 1,618,400 |
| Cleanup seconds | 6.696 | 6.239 | 8.034 |
| A including cleanup ops/s | 1,527,720 | 1,530,586 | 1,597,627 |
| Peak RSS GiB | 8.389 | 8.337 | 8.709 |
| READ mean / p99 us | 119.43 / 446.21 | 119.01 / 455.17 | 115.54 / 391.42 |
| UPDATE mean / p99 us | 3.20 / 25.34 | 3.40 / 27.42 | 1.54 / 10.97 |
| Settled route bits/physical entry, fences excluded | 11.331 | 11.311 | 12.108 |
| Negative-query FPR | 3.5683% | 3.5683% | 1.7988% |
| Whole native-process CPU seconds | 41,519.0 | 42,533.9 | 35,796.5 |
| Sampled whole native-process device read / write GB | 4,702.6 / 4,397.4 | 4,702.4 / 4,396.9 | 4,623.3 / 4,320.9 |

CPU/RSS cover the full native process; device traffic covers the recorded one-second sample interval. Routing/FPR are terminal settled values. September is the retained September-code rerun with pressure OFF/FPR2.5%; v29/v32 use pressure ON/FPR5%. All use WAL OFF/sharing ON/rolling ON and the same 608MiB pipeline. Reopen status is recorded separately in JSON.
