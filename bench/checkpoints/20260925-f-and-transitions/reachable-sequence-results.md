# Fixed-build sharing-ON sequence — completed2026-09-25

Requested follow-up after the fixed-build5B+1B mixed regression. Both completed
and passed native/derived validation. No engine changes or builds were made
during measurement. Detached follow-up root:
/home/ubuntu/axiom-reachable-phases-on.20260925.mu1w25vt.
Native result: runs/axiom-on/RESULTS.md, summary.json, transition-analysis.json,
intervals.jsonl and separate native/analysis SHA256 manifests.

| Metric | Earlier ON | Earlier OFF | Fixed-build ON |
|---|---:|---:|---:|
| Load inserts/s | 3475935.39 | 3520613.18 | 3567544.06 |
| First C tx/s | 796393.65 | 485811.85 | 750315.93 |
| A tx/s | 1649031.11 | 1632857.36 | 1654357.62 |
| E tx/s | 112665.92 | 62785.63 | 87630.51 |
| Mixed tx/s | 519056.63 | 501435.09 | 517884.87 |
| Final C tx/s | 869635.82 | 853065.05 | 872108.33 |
| Whole-process RSS HWM GiB | 8.010399 | 7.905251 | 8.081097 |
| Cleanup seconds | 7.743920 | 8.514190 | 8.561920 |

Each fresh5B,16load/96workload clients, C300s->A300s->E300s->mixed300s->C300s,
WALoff,608MiBpipeline,64KiBfloor,2.5%FPR target,seed20260925. Earlier ON/OFF
roots are axiom-continuous-phases.20260925.pycz0c0q/runs/axiom-{on,off}-pycz0c0q.
Fixed ON uses26bc2954...372e39e6 reachable-geometry correction versus old
25fd3a35...ef38deda. Same distributions/schedule, not identical realized request
streams/topology. One trial each; this is NOT an isolated cache-only comparison
or proof of a causal performance change from the geometry correction.

Fixed ON exact phase counts225094780,496307287,26289152,155365462,261632500;
all logical/engine-call/error/histogram checks PASS. Peak RSS8.081096649GiB,
negative-query FPR2.3045%, meanfalsecandidates0.023546, optional claims27before
close/0after. FinalC borrowed up to636518400B=607.03125MiB, with0reclaims;
sampled endpoints have boundary offsets disclosed in the JSON, not exact instants.

## Interpret the slower first C and E honestly

First C is5.8%lower than earlierON. It overlapped66.410GB compaction reads and
65.151GB compaction writes (engine counters), versus zero on earlierON. Its
late read rate stabilized around801K/s, versus750K/s for the entire300s. Do not
erase that opening cost or call the phase a steady-state C repetition.

E is22.2%lower than earlierON, but its engine compaction bytes are materially
different:349188567040read/340985720832written versus234247991296/226345263104.
Device writes352.413GiB versus234.024GiB; runs/scan6.863versus6.054. Logs show
a source-tier3 same-tier merge of1404159115source routes into1396006234outputs,
input SST work205408944128B. It retired two siblings (48and50) into49 while
preserving the level; it was NOT an induced whole5Brewrite. The large merge
completed late in E; observed recentE rate recovered to159K/s, but all early
cost remains in its87.6K/s result. This establishes different realized work,
not why the separate loads/phase histories diverged or an isolated fix effect.

The earlierOFF E also incurred much more maintenance than earlierON:
346325475328compaction-read bytes/338668032000written. Similar maintenance
volume does not make its distinct history a paired causal control.

A, mixed and finalC closely match earlierON; mixed517884.87vs519056.63tx/s.
Do not turn that agreement into statistical equivalence. The earlier finalOFF
C acceleration was separately explained in c1-c2-sharing-off.md: strongly
supported hot-memtable residency, not cache borrowing or increased device IOPS.

## Lifecycle and unfinished parent task

Native3765360/ticks73870546 exited0; runner3765129/ticks73863572 finished
10:13:36Z, raw permissions restored10:13:33Z. Derived report PASS, queueCOMPLETE
10:13:57Z, original coordinator3560768/ticks72763027 RELEASED. Receipt:
axiom-reachable-mixed-5b.20260925.dm_94u80/launcher-hold.json.
Original Rocks sequence launched10:13:58Z, unit
axiom-ycsb-eval-static-phases-pycz0c0q-rocks.service, runner3816209/ticks74164033.
Splinter follows after Rocks validation under the original detached coordinator.
Rocks native3816372/ticks74170695,wrapper3816369 began load10:15:05Z.
No native stop request applies. Preserve/monitor those arms and the remaining
comprehensive matrix; these completed checks do not complete the parent plan.
