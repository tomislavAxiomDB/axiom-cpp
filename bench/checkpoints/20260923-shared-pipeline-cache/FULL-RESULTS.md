# Shared pipeline cache: completed 5B load + 1B A

Completed 2026-09-23T07:36:50Z, native exit0 / validationPASS. This is the
first representative candidate, not a statistically established speedup or an
optimized pressure policy. No commit/push or new control run.

## Identity and configuration

- Packet: /home/ubuntu/axiom-shared-cache-1x.20260923.wgcngt8y
- Unit: axiom-ycsb-postload-shared-cache-1x-wgcngt8y.service
- Runner1123496/startticks55726391; wrapper1123765;
  native1123768/startticks55733375.
- Service started07:01:02Z; native started07:02:11Z. All tracked processes absent,
  unit inactive/MainPID0/Resultsuccess/ExecMainStatus0 after completion.
- Binary SHA256 b157e5b9b7b47359316821c2007b7d92a5edf06cf366745defeba4a4399bccd4.
  Same qualified executable as final smoke; no engine changes during the run.
- Fresh5B load, 1B workloadA,16/96 clients, Zipfian50/50 reads/updates, WALoff,
  direct rawNVMe2, guarded2TiB scratch range,1x11,960,320-byte shards and
  637,534,208-byte pipeline, rolling bottom/oversized incoming folding on,
  2.5% targetFPR,64KiB obligatory floor, pipeline sharingON.
- Primary control: /home/ubuntu/axiom-fpr-1x-half.20260923.qqjfpyrg.
  Same reserved-flush-workspace source, sharing absent. No fresh control.
- Raw permissions restoredroot:disk0660; no device holders. Only predecessor
  raw DB replaced. All old/current root-resident results preserved.
- Input, manifest and completed-result SHA checksPASS.

## Results

| Metric | Existing control | Shared-cache candidate |
|---|---:|---:|
| Load inserts/s | 3,413,980 | 3,470,560 |
| Load seconds | 1464.570 | 1440.690 |
| A ops/s | 1,585,920 | 1,601,760 |
| A seconds | 630.548 | 624.313 |
| Cleanup seconds | 9.96618 | 9.75555 |
| Load+A+cleanup seconds | 2105.08418 | 2074.75855 |
| Peak process RSS/HWM GiB | 8.559738 | 8.608761 |
| A read mean / p99 microseconds | 117.66 / 405.50 | 116.60 / 403.45 |
| A update mean / p99 microseconds | 1.75 / 12.54 | 1.66 / 11.89 |
| A process CPU seconds | 10,868.44 | 10,657.81 |
| Whole-process CPU seconds | 38,539.44 | 37,732.63 |
| A device reads / writes GiB | 1180.77588 / 141.98260 | 1170.63982 / 141.15336 |
| Whole-process reads / writes GiB | 4323.25287 / 4017.01197 | 4262.80423 / 3963.95155 |
| Negative-query FPR | 1.7988% | 1.7988% |
| Routing BPE, excluding fences | 12.142013676 | 12.145163678 |
| Routing+fences BPE | 13.021626345 | 13.024743429 |

A throughput +0.999%; cleanup-inclusive throughput +1.017%; whole elapsed
-1.441%; peakRSS+0.573%. Single-run differences include run/geometry timing
variance. Load borrowed zero cache bytes: its1.66% higher rate is NOT evidence
of cache benefit. Device totals include background work; A physical Get reads
fell278,675,724 ->276,260,097 (-0.867%).

All ordinary operation counts/configuration/error/WAL/cleanup gatesPASS.
All2990 coherent memory samples fit the608MiB memtable+cache bound, including
the separate fold partition; sampled joint peak exactly637,534,208B.
Final cache/memtable/fold reservations all zero. Protected floor65536B.
8049 observed flush admissions all parallel and within funded workspace;
one oversized fold committed, zero retries.1035 parseable transient memory
checks, no violation; one incomplete/interleaved profile line.
All reconstructed live non-L0 runs have effectiveK38. Non-L0 reconstructed
populations exactly match native routing telemetry. One historical missing
logged input is retained as a reconstruction-coverage caveat.

## Why workload A improved little

Final coherent accounting / cache counters:

- Peak elastic charge207,929,344B =198.296875MiB (including slab metadata).
  Periodic samples caught180.085MiB; peak counter captures the higher true
  charged peak between samples.
- Time-weighted A loan47.455MiB; zero loan39.990% of sampled time;
  below64MiB56.522%. Mean memtable reservation370.844MiB.
- Foreground cache hits2,578,119 / lookups278,838,216 =0.924593%.
- About44.417% of500M Gets returned from memtables before the SST/page cache.
- 12,462 slab grows,12,331 shrinks before shutdown;12,475.504MiB of aggregate
  shrink charge. This is churn over time, NOT a simultaneous allocation.
- Only23 write-driven reclaims,46.603ms total callback time. Reclaim wait time
  is not the main explanation for the small gain.
- Sampled net reductions total9988.699MiB; only711.238MiB occurred in intervals
  with a write-reclaim counter increase. Most observed reductions were outside
  those intervals. This is interval correlation, not exact causal attribution.

Code inspection identifies an overly aggressive advisory signal: every250ms it
forecasts one second of net allocated-minus-retired growth, subtracts that as
extra headroom from unreserved capacity, and shrinks immediately. Those
allocations already live inside memtable reservation promises; retirement
arrives in batches. Between completed retirements this can discard cache even
when flush service keeps pace. Growth then needs four qualifying samples, so
retention suffers. Exact admission already reclaims synchronously before
granting memory; speculative eviction is not required for correctness.

This pressure/retention policy remains an identified improvement, not a proven
workload ceiling. Do not claim a warmed, stable608MiB cache was tested.
No policy correction was made in this frozen candidate.

## User's B/C/D question

These are expectations, NOT measured results with sharing:

- B95% reads/5% updates: lighter write demand should allow larger/longer loans;
  hot updates still satisfy some Gets through memtables.
- C100% reads: cleanest mechanism test; after pending flushes complete, capacity
  should stabilize and warm without ongoing allocation/retirement oscillation.
  Active/prepared reservation promises still limit borrowing below608MiB.
- D95% latest reads/5% inserts: lighter write pressure, but newest-key locality
  can be served directly from memtables; cache helps records after flush.

No B/C/D candidate or unchanged control has been launched. User asked about
expected effects, not for a new sweep. No outstanding stop request or active
benchmark. Preserve this candidate and the identified pressure-policy issue
for the next decision. Tools: prepare_full.py, verify_full_cache.py,
analyze_cache_sharing.py, explicit --allow-elastic-cache comparison.
