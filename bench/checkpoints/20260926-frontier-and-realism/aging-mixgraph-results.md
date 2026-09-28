# Two-hour 5B MixGraph aging — completed reference

Updated 2026-09-27T14:52Z. All three engines complete/PASS. Coordinator exited0
with state MIXGRAPH_2H_COMPLETE. This completes this three-engine reference,
not the comprehensive evaluation or the new-insert/variable-KV extension.

Evidence root: `/home/ubuntu/axiom-mixgraph-aging.20260927.zhmxri2x`.
Detached coordinator: `axiom-ycsb-mixgraph-aging-zhmxri2x.service`.
Per-engine evidence: `runs/axiom-on-zhmxri2x`, `runs/rocks-zhmxri2x`, and
`runs/splinter-zhmxri2x`. Completed arms retain native
logs, resource samples, `summary.json`, `OFFERED-RESULTS.md`, and completed/
analysis SHA256 manifests. The coordinator validates each predecessor before
launching its successor. All three exact offered stream hashes match:
`11587931940422345021`. All 18 phase generator gates passed.
Final `comparison-results.sha256`, Splinter `completed-results.sha256`, and
`offered-analysis.sha256` independently rechecked PASS after completion.

## Contract

See `AGING-MIXGRAPH.md` and `MIXGRAPH.md`. Duration-only extension of the prior
qualified driver: six chronological 1,200-second Poisson offered-rate steps,
100k/200k/350k/500k/350k/200k tx/s, following each fresh 5B load. Two hours
excludes load, accepted-request tail, cleanup, and preparation. Same qualified
binaries, 16 load workers/96 service workers, WAL off, direct I/O, seed
2026092601. MixGraph-derived 83/14/3 Get/existing-key Put/Seek; fixed 48-byte
keys and 43-byte initial fields, variable overwrite fields and scan lengths.
Initial serialized KV is 105 bytes. This is our stepped profile, not a literal
published diurnal curve. No new inserts or variable-key coverage in this arm.

Axiom sharing on: 608MiB pipeline, 64KiB obligatory cache floor, target FPR2.5%.
Rocks: 64KiB block cache. Splinter: 6GiB unified cache. Compare process HWM,
not nominal cache bytes. Overload rejection means the generator did not admit
the request to its 65,536-slot queue; it is not a native error or timeout.

## Three-engine summary

| Metric | Axiom sharing ON | RocksDB | SplinterDB 6GiB |
|---|---:|---:|---:|
| Load inserts/s | 4,027,417 | 1,207,979 | 4,726,090 |
| 100k offered: deadline tx/s | 99,993 | 99,993 | 99,993 |
| 200k offered: deadline tx/s | 200,027 | 200,027 | 200,015 |
| 350k offered: deadline tx/s | 349,181 | 314,473 | 287,284 |
| 500k offered: deadline tx/s | 420,198 | 312,767 | 284,462 |
| Returning 350k: deadline tx/s | 349,144 | 313,624 | 286,861 |
| Returning 200k: deadline tx/s | 199,991 | 199,991 | 199,991 |
| Completed requests | 1,942,306,768 | 1,729,246,511 | 1,630,524,436 |
| Rejected arrivals | 97,717,072 | 310,777,329 | 409,499,404 |
| Whole-schedule completed tx/s including tail | 269,764.337 | 240,172.112 | 226,460.831 |
| Lifetime RSS HWM GiB, process-exit accounting | 8.037331 | 9.919247 | 8.841084 |
| Cleanup seconds | 7.763050 | 9.177830 | 1.748930 |

Identical offered requests: 2,040,023,840 per engine. Lower-rate steps are
arrival-capped, not estimates of maximum throughput. Axiom completed12.321%
more requests than Rocks and19.122%more than Splinter; at500k its deadline
throughput is34.349%/47.717%higher respectively. These are single-run observations,
not statistical significance. Accepted histories diverge after overload.
Get p99 at500k is339.711/287.231/268.543ms: Axiom does not dominate every tail.
Splinter's separate2.04711s load-to-workload close/reopen is disclosed below.

Splinter memory accounting detail: `time.log`/wait4 HWM and the maximum of
250ms `/proc/stat` RSS samples agree at9,270,548KiB (8.841084GiB). Live
`/proc/1010746/status` readings in the monitoring transcript reached
9,279,176KiB (8.849312GiB). Preserve this8,628KiB discrepancy; cause not
established. Headline table consistently uses process-exit accounting, not
final resident memory, and does not silently replace the live observation.

## Completed Axiom result

Native exited0, validation/permission restoration PASS, finished09:18:56Z.
Every producer qualification gate passed (phase p99us4/5/9/8/9/5).
Exact offered stream hash: `11587931940422345021`; preserve as a 64-bit integer
or string, never a floating-point display conversion.

| Metric | Axiom sharing ON |
|---|---:|
| Load inserts/s | 4,027,417.076711 |
| Load seconds | 1,241.490490 |
| Whole-process lifetime RSS HWM GiB | 8.037331 |
| Offered requests | 2,040,023,840 |
| Completed requests | 1,942,306,768 |
| Rejected arrivals | 97,717,072 |
| Workload elapsed seconds including accepted tail | 7,200.013128 |
| Overall completed tx/s including accepted tail | 269,764.337019 |
| Cleanup seconds | 7.763050 |

Exact HWM8,427,752KiB, not final RSS. The overall rate combines different
demand levels; it is not a maximum-throughput estimate.

Throughput below counts originating-step requests completed by that step's
deadline. Accepted work finishing after a transition is excluded here but
included in whole-workload completion. All rates include lower-throughput
windows; no best-window selection. Sub-capacity points are arrival-capped.

| Offered tx/s | Deadline-completed tx/s | Rejected % | Get p99 ms | Get p99.9 ms |
|---|---:|---:|---:|---:|
| 100,000 | 99,993.081 | 0 | 0.665 | 3.269 |
| 200,000 | 200,026.797 | 0 | 0.443 | 59.103 |
| 350,000 | 349,180.886 | 0.242431 | 141.183 | 355.839 |
| 500,000 | 420,198.201 | 15.946711 | 339.711 | 420.351 |
| 350,000 return | 349,143.810 | 0.243242 | 117.055 | 345.599 |
| 200,000 return | 199,991.366 | 0 | 0.492 | 132.479 |

Latency is arrival-to-completion for accepted operations, not just native
execution. At350k/500k/350k, Get queue-wait p99 is141.055/339.199/116.799ms,
while native Get execution p99 is0.286/0.461/0.284ms. This locates much of the
observed tail in queueing; it does not identify the cause of worker slowdowns.
Zero rejection at200k does not eliminate high p99.9 tails.

At500k, a lower-throughput interval overlapped a30.57s destination fold:
516,749,718 input records ->510,765,468 output records, source tier2 into tier3,
bucket48; bottom untouched. This is log correlation, not a causal profile.
The500k queue drained after demand dropped to350k; the first poll10.34s after
the transition found2queued requests. Later return-step episodes still rejected
1,021,601arrivals. First350k rejected1,018,294. Full samples retain the episodes.

The prior18-minute Axiom trial achieved420,214.3deadline-completedtx/s at500k;
this longer arm achieved420,198.2, effectively the same single-trial rate. Do
not infer statistical equivalence: duration and preceding history changed.
Get p99 at500k is worse here (339.711vs176.255ms), while returning350k p99
is lower (117.055vs310.015ms). Preserve both, not only the favorable movement.

## Completed RocksDB result

Fresh5B load complete in4,139.144321s at1,207,979.140672inserts/s.
Native exited0/validation and permission restorationPASS, finished12:29:47Z.
Workload7200.030403s,1,729,246,511completed/2,040,023,840offered,
310,777,329rejected;240,172.112368tx/s including accepted tail;cleanup9.177830s.
LifetimeHWM10,401,084KiB=9.919247GiB. Every generator gate passed; producer
p99us7/10/8/10/8/8. Exact stream hash matches Axiom. This is total process HWM,
not final RSS. Native write-stall counters at cleanup report zero delays/stops;
generator queue overflow is distinct from a RocksDB write stall.

| Offered tx/s | Deadline-completed tx/s | Rejected % | Get p99 ms | Get p99.9 ms |
|---|---:|---:|---:|---:|
| 100,000 | 99,993.078 | 0 | 0.638 | 0.875 |
| 200,000 | 200,026.777 | 0 | 0.467 | 0.840 |
| 350,000 | 314,472.517 | 10.142661 | 287.231 | 300.543 |
| 500,000 | 312,767.135 | 37.433615 | 287.231 | 303.103 |
| 350,000 return | 313,623.787 | 10.376361 | 289.535 | 310.015 |
| 200,000 return | 199,991.353 | 0 | 0.460 | 1.015 |

Axiom completed12.321%more total requests and34.349%higher deadline-completed
throughput at500k. Rocks has lower Get p99 at500k and much lower Get p99.9
at200k. Single chronological trials do not establish statistical significance;
accepted operation histories differ after overload despite identical offers.

The prior18-minute campaign's Rocks load was1,314,598.857inserts/s; this load
is about8.1% slower with the same qualified binary/configuration. No cause or
statistical significance established from this pair.

## Completed SplinterDB result

Fresh5B load complete in1,057.956896s at4,726,090.466355inserts/s.
The inherited adapter changes from32normal background workers for load to16
for the96-client workload via a close/reopen:1.40713s+0.63998s, reported
separately. This transition is not included in the load/workload/cleanup figures;
there is no reopen between the six workload steps. Workload began~12:48:50Z.
Opening queue drained by the61-second sample; zero rejected arrivals then.
Native exited0, validation and permission restorationPASS; finished14:48:55Z.
Workload7200.028496s,1,630,524,436completed/2,040,023,840offered,
409,499,404rejected;226,460.830941tx/s including accepted tail;cleanup1.748930s.
All generator gates passed; producer p99us3/5/5/7/6/5. Exact stream hash matches
Axiom and Rocks. Process-exit HWM9,270,548KiB=8.841084GiB; discrepancy noted above.

| Offered tx/s | Deadline-completed tx/s | Rejected % | Get p99 ms | Get p99.9 ms |
|---|---:|---:|---:|---:|
| 100,000 | 99,993.073 | 0 | 1.149 | 78.527 |
| 200,000 | 200,015.096 | 0.005838 | 1.025 | 309.247 |
| 350,000 | 287,283.867 | 17.910191 | 258.303 | 319.743 |
| 500,000 | 284,462.028 | 43.094819 | 268.543 | 370.687 |
| 350,000 return | 286,860.776 | 18.023025 | 260.479 | 327.679 |
| 200,000 return | 199,991.346 | 0.000004167 | 0.872 | 110.015 |

First200k step rejected14,014arrivals in a brief episode; first poll observing
it was at elapsed1575s, with queue already drained. Final200k step rejected10
around its opening; first observed post-transition poll at6038.388s found an
empty queue. These polls do not measure exact episode or drain durations.
Get execution p99us1105/821/1213/1201/1180/789; queue p99us
49/16/258047/268031/260223/14. Scan response p99us
31279/34207/286207/292607/289279/35647. Accepted response tails include queueing.

Prior18-minute Splinter500k rate was291,782tx/s versus284,462here; the longer
history has a roughly2.5%lower single-trial rate. No causal attribution or
statistical significance established. Splinter retains the fastest load here.

## Still open

This reference is complete, with no active successor at completion.
Repetitions and post-aging reopen are not covered.
New inserts plus highly variable KEY lengths and initial/updated VALUE sizes
remain the immediate authorized follow-up; not yet implemented or queued.
The46older sensitivity trials remain deferred, not silently resumed.
