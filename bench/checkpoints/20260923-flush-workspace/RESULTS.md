# Reserved flush workspace: completed 32x result

## Outcome

Implemented the fixed-512KiB parallel-flush admission fix and completed a fresh
5B load, 1B workload A and cleanup. Native exit0, service success and all run
validators PASS. The targeted serial fallback is gone in the observed flushes:
213/213 parseable admissions were parallel, 212 required more than the old
512KiB allowance, and none exceeded their funded allowance. This does not mean
all write stalls have been eliminated.

The same-budget old32x stopped before completing its load, so it is NOT a full
end-to-end control. Completed16x and8x are useful comparisons with different
memory budgets. No new unchanged control was launched.

## Identity and settings

- Root packet: /home/ubuntu/axiom-flush-workspace-32x.20260923.2ehnuwwy
- Unit: axiom-ycsb-postload-flush-workspace-32x-2ehnuwwy.service
- Started2026-09-23T02:19:59Z; native load02:21:07Z; finished02:44:50Z.
- Runner965660/start_ticks54040049; native965862/start_ticks54046905.
- Source: perf/rolling-oversized-incoming, basea2de03a plus uncommitted fix.
  Frozen source.patch, source-additions.tar.gz and source.tar.gz are in the packet.
- Binary SHA256: b97845e6dee10ac3d87b5508da10baeafd50a962842d5c6bfc75943bb5200652
- 16 load clients,96 workload clients, WALoff,64KiB microcache, direct raw I/O.
- 382730240bytes per-shard memtable (365MiB);20401094656byte pipeline (19GiB);
  adaptive32->16 shards. Both are32x baseline; not merely a larger pipeline.
- Rolling bottom and oversized-incoming policy enabled; shared YCSB harness,
  workload distribution, host settings and telemetry unchanged. No profiler.
- Guarded disposable raw scratch on /dev/nvme2n1, serialAWS648C7147E0B6DA632.
  No result/log deletion. All source, executable and result evidence is on root.
- No new commit/push requested or performed.64x is not queued.

## Implementation and verification

Each memtable-set grant reserves a page-rounded-down1/1024 slice before assigning
resident entry capacity to its shards. It is inside the existing shared pipeline
cap, not additional globally unaccounted memory. Original logical lookup sizing
is preserved. The owning set retains the slice through publication, reader drain
and destruction. Coalesced flushes borrow only their contributing owners' slices.
There is no flush-time memory acquisition, wait, mutex, pool or new worker.

Parallel production retains the existing512KiB staging saving and checks the
conservative extra-lane/metadata assembly estimate against that plus the owned
slice. Wide arithmetic handles larger batches safely. Persistent formats,
sequence winners, witness association, durability/publication and TRLMap
algorithms are unchanged. The existing8N hash array is unchanged and is NOT
newly claimed to be covered by the set reservation.

19/19 focused budget, parallel output, duplicate/witness, concurrency, restart
and crash/recovery tests passed;2/2 runner/validator tests passed. The original
failed test fixture (one-page chunks needed more than its reserved allowance)
was corrected to two-page chunks and retained in focused-gates.log; final
gates.log passes. That preflight assertion was not an engine corruption.

At runtime, largest observed required workspace was2661514bytes; largest owned
slice11960320bytes. All213 parseable admission checks passed. All29 emitted
complete transient-routing profiles were within their limits, with0 incomplete
profile lines and0 violations. These checks cover emitted estimates/profiles,
not unobserved physical allocation peaks. Pipeline peak reservation was exactly
20401094656bytes and all reservations/immutable sets were released at shutdown.

## Completed-run comparison

The16x control is /home/ubuntu/axiom-v39-large-pipeline.20260923.haal62_q/runs/16x.
It has half the per-shard memtable and pipeline budgets; attribution of every
difference to the code patch alone is not justified.

| Metric | Completed16x, old workspace | Completed32x, funded workspace |
|---|---:|---:|
| 5B load, M inserts/s | 4.80455 | 5.28803 |
| Load seconds | 1040.680 | 945.532 |
| 1B workload A, M ops/s | 1.96208 | 2.13722 |
| A seconds | 509.664 | 467.898 |
| Cleanup seconds | 9.11078 | 9.29854 |
| Load + A + cleanup seconds | 1559.45478 | 1422.72854 |
| Kernel peak RSS/HWM, GiB | 16.51379 | 26.64632 |
| Whole-process CPU seconds | 32717.91 | 32389.08 |
| Sampled load CPU seconds | 22517.39 | 22648.56 |
| Sampled A CPU seconds | 10183.04 | 9720.66 |
| Whole sampled device reads, GiB | 2750.80714 | 2332.81960 |
| Whole sampled device writes, GiB | 2707.32231 | 2329.78230 |
| Negative-query FPR | 5.1919% | 5.3123% |
| False candidates / 1M negative probes | 54324 | 55824 |
| Routing bits/physical entry, excluding fences | 10.206389 | 11.190370 |
| Routing bits/physical entry, including fences | 11.094132 | 12.068024 |
| Read mean / p99, microseconds | 93.11 / 424.45 | 84.26 / 332.29 |
| Update mean / p99, microseconds | 3.16 / 28.06 | 3.73 / 35.10 |

Load throughput improved10.06%, A throughput8.93%, and total time including
cleanup fell8.77%. A including cleanup is2.095573M/s versus1.927619M/s
(8.71% faster). Whole CPU fell1.01%, but load CPU INCREASED0.58%: this is mainly
better parallel execution, not a demonstrated reduction of load CPU work.
Whole reads fell15.20% and writes13.95%; do not mistake this observed topology
outcome for a new compaction algorithm or guaranteed write-amplification saving.
Read latency improved; update mean and p99 worsened. Higher routing BPE and
slightly higher FPR are recorded, not treated as a memory-efficiency win.

HWM is the final /usr/bin/time kernel high-water measurement, not exit RSS.
Resource intervals use enclosed samples; load coverage99.9517%, A99.9574%.
Device counters are device-wide on the exclusively locked benchmark device.
CPU includes background and telemetry work. Boundary details are in the JSON.

## Same-budget partial32x evidence

The stopped old32x root is
/home/ubuntu/axiom-v39-large-pipeline.20260923.haal62_q/runs/32x.
The explicit old stop applied only to that runner941853/native942033 and was
exhausted before this replacement launched. Old A never started.

Old last heartbeat:3,557,648,930 inserts at1010s (3.522425M/s).
Candidate bracketing heartbeats:3,545,032,342 at660s and3,604,737,945 at670s.
Thus the candidate crossed the same foreground count in660-670s,33.7-34.7%
less elapsed time. No interpolated exact crossing time is claimed.

At the candidate's UPPER bracket, enclosed-sample CPU was16113.25s versus
15548.40s old, reads1079.588GiB versus1034.786GiB, writes1611.885GiB versus
1557.599GiB. Candidate had1.32% more foreground inserts and potentially different
background retirement. Average process CPU was24.07cores versus15.41; combined
read/write bandwidth4.02GiB/s versus2.57. This supports increased useful
parallel execution, not a claim that partial CPU or I/O work decreased.

The first~61M-record flush used4 lanes and6.838845s producer wall time versus
33.711045s old; the next~42M took4.453928s versus23.646516s. Batch sizes are
near-identical, not bit-identical. Overlapping job times are not added into an
invented wall-clock speedup.

## Remaining windows and routing geometry

The existing L0/run-cap and bounded-pipeline mechanisms remain:
- Around560-610s, insertion progress nearly stopped at3.283B. L0 reached32runs;
  sampled tiers were32,4,2,0 at560s,32,4,0,1 at570-600s,32,0,1,1 at610s,
  and25,1,1,1 at620s. Lower-tier merges cleared space while disk traffic stayed
  high. Faster flush production does not itself remove this run-count gate.
- Another slow window occurred near4.73B. At906s the memtable reservation was
  at its19GiB cap, with11.72GB immutable memtables and topology13,2,2,1.
  Do not label this the same L0-cap mechanism from those observations alone.

Completed-load combined read+write bandwidth thresholds, approximately10s
counter windows:

| Time below threshold | Old16x seconds | Funded32x seconds |
|---|---:|---:|
| 1GiB/s | 59.845 | 75.462 |
| 2GiB/s | 109.972 | 135.376 |
| 3GiB/s | 240.022 | 195.275 |
| 4GiB/s | 419.857 | 335.203 |

The less-severe low-bandwidth windows decreased but the lowest thresholds did
NOT all improve. Mean combined load bandwidth was4.003GiB/s versus4.198GiB/s
with less total device work. Low bandwidth is not proof of device idleness,
nor attribution to lock contention or scheduler delays.

Global fingerprint K is37. Live non-L0 populations reconcile exactly with final
routing counts (no missing logged inputs):
- Tier1: six runs totaling1,019,471,106 entries, all live K37.
- Tier2: run40,815,718,432 entries,K36; run41,1,610,543,328 entries,K37.
- Bottom: run49,1,671,968,096 entries,K36.
- Final L0 has55,208,085 routing entries,K37; empty IDs have no live K debt.

Therefore2,487,686,528 entries in two non-L0 runs lag one fingerprint bit.
Tier fanout and fingerprint K are different quantities. Live K comes from
unique population/width assignments constrained by the final native weighted
diagnostic, not opening TRL files. No oversized fold was claimed or committed;
do not attribute the speedup to that policy.

## Evidence and handoff

The root packet includes comparison-vs-16x.json, comparison-vs-8x.json,
matched-stopped32x.json, load-device-bandwidth.json, geometry.json,
live-run-effective-k.json, summary.json, fold-policy.json,
flush-workspace.json, native logs and all test/source inputs.

input.sha256, manifest.sha256 and completed-results.sha256 verified after exit.
The user service is inactive/dead, Result=success, ExecMainStatus=0; all three
tracked process IDs are absent, the raw device has no open holders and its
permissions are restored to root:disk0660. The old campaign remains halted;
this replacement finished normally. No64x run or other replacement was launched.

The requested workspace fix and fresh32x verification are complete. Remaining
L0 admission/compaction windows and the throughput/memory tradeoff are not
claimed solved. Current changes are uncommitted; a future sweep or commit should
use this completed candidate and these preserved baseline caveats.
