# Axiom 8x memtable candidate, 2026-09-22

User requested stopping Bf-Tree cleanup, then fresh Axiom 5B load and workload A
with 8x larger memtables and 8x larger memtable pipeline budget.

## Completed run: PASS

Root: `/home/ubuntu/axiom-memtable8x-A-5b.20260922.iefgpbbm`
User unit: `axiom-ycsb-postload-memtable8x-axiom-a-5b-iefgpbbm.service`
Started: `2026-09-22T04:40:46Z`, service PID343852, start ticks46244694.
Native PID344031/start ticks46251718. Completed normally at05:10:58Z with
exit0, validationPASS; user unit inactive/MainPID0 and all original processes
absent. Raw permissions root:disk0660 restored and verified. Input, manifest
and completed-result hashes all PASS. No benchmark remains active.

Fresh 5B load, then 1B workload A. Load16/run96 clients, WAL off, 64KiB cache,
same 142-byte logical rows, distribution, raw storage and exact measured binary
`52ef27aac6134816ad9bab58a547c0afc8c42307cfcd62532ce32f5577dfadfd`.

| Parameter | Control | Candidate |
| --- | ---: | ---: |
| Configured bytes per shard | 11960320 | 95682560 |
| Memtable pipeline bytes | 637534208 | 5100273664 |
| Preferred aggregate set bytes (32 initial shards) | 382730240 | 3061841920 |

These are the only engine changes. Adaptive shard policy remains enabled.
Budgeted AdaptiveSetBytes returns this target before the legacy adaptive
ceiling, so there is no silent 4GiB clamp. The 4.75GiB pipeline cap includes
active/immutable memtable reservations; it is not whole-process RSS.

Control: `/home/ubuntu/axiom-wal-off-A-5b.20260921.iqbcm8b3`, completed PASS;
load3503450/s, A1588540/s, whole-process HWM7.398826599GiB, cleanup8.19129s.
The candidate reused this existing control; no new control was run.

| Measurement | Control | 8x candidate | Change |
| --- | ---: | ---: | ---: |
| 5B load ops/s | 3503450 | 4183150 | +19.40% |
| 1B A ops/s | 1588540 | 1855680 | +16.82% |
| Whole-process peak RSS GiB | 7.39883 | 11.83626 | +59.97% |
| Cleanup seconds | 8.19129 | 8.82167 | +0.63038s |
| Load device write amplification /142B logical input | 5.89966 | 4.99993 | -15.25% |

Load/run/cleanup total2064.86029 ->1742.97867s (-15.59%). Whole-process CPU
-4.20%; load CPU26779.22 ->25160.29s (-6.05%). A CPU/op is essentially flat
(+0.46%), NOT a CPU-efficiency win: the candidate uses more average cores.
A reads1177.44412 ->965.95405GiB (-17.96%); writes130.92112 ->98.88484GiB
(-24.47%). Whole-process sampled reads/writes decrease19.48%/15.54%.

Tradeoffs: read mean117.71 ->98.25us, p99396.29 ->352.77us; UPDATE mean1.58
->3.59us, p9911.57 ->33.25us, p99.973.09 ->265.47us. Large compaction convoys
remain. Memtable reservation wait totals32.66 ->156.46s (aggregate counter,
not automatically foreground critical-path duration), despite fewer waits426
->296. Do not claim this experiment eliminates stalls or improves every latency.

Correctness: load5B, READ499983504 +UPDATE500016496 =1B; all required read/scan
error counters zero; WALoff verified,64KiB/16-slot cache unchanged. Pipeline
reservation peak exactly5100273664bytes, ending at0 with no live reservations
or immutable/queued sets. All134 complete emitted transient profiles within
bounds, no incomplete lines. Control had1047 complete checks/6 incomplete lines.
Routing physical BPE excluding fences10.00446 ->9.87861, all-in10.88992
->10.75856. Query FPR remains0.035683 across1M negative probes; mean false
candidates0.037466 ->0.037496. Routing physical entries5164145595 at final state.

Full phase/I/O/CPU/latency/routing report:
`comparison-vs-wal-off-baseline.json` in the run root. This is one candidate vs
one archived control, not a confidence interval or proof of repeatability.
The requested8x benchmark task is complete. The proposed two-run bottom remains
a discussion/model only; see TWO-RUN-BOTTOM-ESTIMATE.md, not an implemented mode.

`prepare.py` freezes a candidate without opening any database. It reuses the
measured control runner, preserving identity, exclusive lock, idle-device,
permissions, serial/size, raw discard/format, 60s quiet interval and stop guards.
The latest raw predecessor is completed Splinter6GiB WAL-off A, with all logs
retained. The candidate replaces only its disposable raw database payload.

The validator now accepts exact explicit memory expectations; defaults still
require the original608MiB pipeline. Its three self-tests pass, including
rejecting wrong/missing candidate sizes and unchanged cache/error gates.
No engine or shared YCSB harness changes. Candidate inputs are frozen and hashed.

## Bf-Tree stop receipt

Root: `/home/ubuntu/axiom-bftree-5b.20260921.q0otjcbk/runs/A`.
User stop requested04:33:46Z, bound servicePID319924/native319932 and original
03:36:22Z start. Guard exited0; processes absent, arm/controller inactive.
`STOPPED-RESULTS.json` preserves completed foreground5B/1BA rates1927460/s and
1578200/s, observed native HWM237393548KiB, and explicit cleanup-aborted status.
No clean native exit or full validation; do not label this a fully PASS run.
The controller's HALTED state reflects the intentional stop, not a newly
established database correctness failure. All results/logs remain on root.
This stop authorization is exhausted and cannot stop the Axiom replacement.
