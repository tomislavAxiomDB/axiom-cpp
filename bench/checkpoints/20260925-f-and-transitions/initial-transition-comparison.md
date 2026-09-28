# Completed initial continuous-workload comparison

2026-09-25. Fresh 5B load, 16 load / 96 workload clients, WAL off,
five 300-second phases C -> A -> E -> mixed -> C on one continuously open
workload database. All native count/error/lifecycle checks PASS.

| Arm | Load inserts/s | C1 tx/s | A tx/s | E tx/s | Mixed tx/s | C2 tx/s | HWM GiB | Cleanup s |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| Axiom ON, latest reachable-geometry build | 3,567,544 | 750,316 | 1,654,358 | 87,631 | 517,885 | 872,108 | 8.081097 | 8.562 |
| Axiom ON, original frozen build | 3,475,935 | 796,394 | 1,649,031 | 112,666 | 519,057 | 869,636 | 8.010399 | 7.744 |
| Axiom OFF, original frozen build | 3,520,613 | 485,812 | 1,632,857 | 62,786 | 501,435 | 853,065 | 7.905251 | 8.514 |
| RocksDB | 1,166,800 | 409,632 | 715,768 | 64,378 | 348,946 | 735,762 | 10.380283 | 7.584 |
| SplinterDB | 4,286,458 | 352,790 | 851,035 | 66,855 | 328,293 | 521,887 | 8.498383 | 1.074 |

HWM is GNU time's maximum resident set size over the whole native process,
including load, workload and cleanup, not final RSS or configured cache size.
Splinter sampled VmHWM can differ slightly (about 1 MiB) from this OS accounting
source; use the same GNU-time source for the table. Axiom uses a 608 MiB pipeline,
64 KiB obligatory floor, sharing where ON, 2.5% global target FPR. Latest ON's
measured negative-query FPR is 2.3045%, not a measured 5%-target run.
RocksDB uses the qualified 64 KiB block cache; Splinter has 6 GiB unified cache.

All phase rates include overlapping background maintenance. Latest ON first C
overlapped leftover load compaction; E overlapped a 1.404B-input, same-tier
penultimate merge. Neither is removed from the averages. See
reachable-sequence-results.md for topology, I/O and precise comparability limits.
The original ON/OFF pair has the same frozen build; latest ON does not share that
binary. Equal seeds/distributions are not identical concurrent operation streams
or database histories. These are single trials, not significance/steady-state
claims. Splinter retains its disclosed one-time postload reopen to change worker
pools; no engine reopens between the five measured phases.

Primary evidence:

- /home/ubuntu/axiom-continuous-phases.20260925.pycz0c0q/RESULTS.md
- /home/ubuntu/axiom-reachable-phases-on.20260925.mu1w25vt/runs/axiom-on/RESULTS.md
- Each run's summary.json, transition-analysis.json, intervals.jsonl and original logs.

Splinter artifact incident: its normal restore and ExecStopPost hook appended the
same two permission-restoration lines, the second append after result hashing.
Only tracked-service.status failed its original checksum. Removing exactly that
suffix *in memory* reproduces the original status digest; every measurement
artifact matches its original checksum unchanged. The unchanged validator also
exactly reproduces summary.json. The original manifest and full status were NOT
rewritten; the mismatch remains explicitly documented. Three offline exact-proof
and mutation-rejection tests pass. The finalizer preserved the HALTED coordinator
state, copied the proven original prefix separately, saved the journal, and
created the missing comparison. Root completion-finalization.json and
finalization-results.sha256 contain the receipt and verified final artifacts.

This completes the initial transition schedule, not the comprehensive evaluation.
Short write bursts, moving hot sets and the other remaining plan stages are open.
