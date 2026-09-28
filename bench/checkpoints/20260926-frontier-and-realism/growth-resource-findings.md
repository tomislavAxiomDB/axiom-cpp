# Extended sweep: resource and rejection-window evidence

2026-09-27T23:59Z. Post-hoc analysis only; no measured engine changed or relaunched.
Parent evaluation remains incomplete; this resolves the recorded-counter slice,
not a causal scheduler profile or an optimization acceptance test.

Inputs: the three validated runs named in `growth-resource-analysis.json`.
Analysis: `analyze_growth_resources.py`, tested by `test_growth_resources.py`
(five directed tests). The JSON retains input SHA256 digests, sampler identities,
phase counters, rejecting/nonrejecting intervals and the largest episodes.
Final throughput/latency and exact admission-phase counts remain authoritative
in `growth-variable-results.md` and the immutable native summaries.

## Decision record

Question: are Axiom's final 200k/s queueing losses continuous undercapacity,
leftover backlog, or short service deficits associated with measurable work?
Competing explanations: CPU saturation, foreground-read demand, background
merge I/O/CPU, or a dependency/lock stall. Smallest discriminating check: align
existing one-second offered samples with 250ms CPU/device counters and the
already timestamped merge events. No new profile needed for this first split.

Result: all final Axiom rejections occur in four observed episodes totaling
about 40 seconds. The three largest overlap optional upper-resident fold
production. These account for 2,201,427 of 2,227,816 rejections (98.8%).
Outside rejecting intervals, throughput is approximately 200k/s and the queue
drains. This rejects continuous final-step undercapacity as the explanation.
The counter/log alignment strongly implicates merge interference, but does not
separate CPU competition, device service delays, route locks, or cache effects.
Do not claim an exact wait-site root cause or implement a change from these
counters alone. No new optimization requested in this analysis segment.

## Phase resource averages

CPU is process user+system CPU seconds per wall second (core equivalents), not
percentage of the 32-CPU host. I/O is whole-device, foreground AND background.
The first step includes post-load debt. MiB means 2^20 bytes.

| Offered step | Axiom CPU cores / read MiB/s / write MiB/s | Rocks CPU cores / read MiB/s / write MiB/s | Splinter CPU cores / read MiB/s / write MiB/s |
|---|---:|---:|---:|
| 100k | 8.61 / 1509 / 846 | 5.98 / 731 / 61 | 5.75 / 914 / 17 |
| 200k | 9.72 / 1374 / 52 | 10.21 / 1409 / 63 | 10.44 / 1825 / 33 |
| 350k | 16.11 / 2407 / 106 | 14.52 / 1767 / 80 | 10.69 / 1958 / 24 |
| 500k | 15.51 / 2538 / 112 | 14.57 / 1767 / 85 | 10.72 / 1965 / 26 |
| Return 350k | 16.00 / 2463 / 151 | 14.58 / 1768 / 80 | 10.60 / 1971 / 30 |
| Return 200k | 10.03 / 1456 / 103 | 10.28 / 1418 / 64 | 10.63 / 1974 / 32 |

These are work-window host traffic rates, not NAND amplification or per-Get read
amplification. CPU/op at different offered rates/accepted histories is not an
isolated engine-cost comparison. Axiom's first-step 846MiB/s writes must not be
attributed entirely to the current 14% foreground write share.

## Axiom's final-step episodes

| Run elapsed seconds | Rejected arrivals | Completed tx/s in sampled intervals | Read MiB/s | Write MiB/s | Process CPU cores |
|---|---:|---:|---:|---:|---:|
| 6151.622–6163.626 | 736,122 | 137,402 | 3206 | 2272 | 18.49 |
| 6480.728–6482.728 | 26,389 | 187,337 | 2007 | 698 | 11.01 |
| 6562.754–6574.758 | 716,283 | 138,237 | 3239 | 2300 | 18.51 |
| 6973.885–6987.890 | 749,022 | 148,058 | 3128 | 2134 | 18.05 |
| All rejecting intervals (~40s) | 2,227,816 | 143,879 | 3128 | 2154 | 17.97 |
| Nonrejecting intervals (~1159s) | 0 | 200,006 | 1399 | 33 | 9.75 |

Intervals are consecutive live-sample intervals with rejection increments, not
exact failure timestamps. Queue endpoints >=32,768 occur in 3.3% of sampled
final-step intervals; this is not a continuous queue-occupancy integral.

Timestamped source evidence: Axiom `run.log`, epoch1790523865806985us.

- Lines178179–178189: optional source-tier2 -> destination-tier3 upper-resident
  fold. Resident6,286,990 pages plus incoming465,721 pages; 27,659,104,256 input
  bytes; 104 range tasks, eight active workers. Producer span6151.311–6163.665s
  (line178399) covers the first large rejection episode.
- Lines179656–179664: optional tier2 -> tier3 fold, resident6,582,822 pages plus
  incoming450,112 pages; 28,806,897,664 input bytes;108 tasks/eight active workers.
  Producer span6562.252–6574.920s (line179882) covers the second large episode.
- Lines181145–181153: optional tier2 -> tier3 fold, resident6,866,713 pages plus
  incoming449,753 pages;29,968,244,736 input bytes;112 tasks/eight active workers.
  Producer span6973.679–6987.109s (line181379); draining/metadata/retirement follow.

These are not whole-bottom rewrites. The policy labels each optional=1,
bottom-untouched=1 and pressure-funded=0. Each removes two runs by folding about
1.7–1.8GiB of incoming pages into a roughly24–26GiB resident run. The third's
metadata phase is0.169s, far shorter than13.430s of producer work. Thus blaming
metadata/checksumming alone does not fit this measured episode.

Source semantics: `src/compaction.cpp` brackets MergePartition/range workers
with `merge.producers.begin` and `merge.producers.complete`; the latter's elapsed
span is producer work, not just the instant of a completion notification.
Concurrent work remains possible. These are correlations, not scheduler stacks.

If optimization is subsequently requested, the next focused question is whether
optional nonterminal resident folds are appropriately paced against foreground
service pressure. Inspect their existing admission and in-flight I/O control,
then capture only the missing CPU/I/O/dependency attribution. Do not simply
disable useful scan coalescing, reshape tier capacities, or resurrect rejected
balancing/TRL-file routing paths.

## Why Splinter's rejection pattern is different

At first200k, Splinter rejected772,080 arrivals (0.322%); those early episodes
are not a total collapse. Its subsequent350k/500k/return350k steps rejected
39.79%/59.37%/43.24%, with deadline throughput210.7k/203.1k/198.6k per second.
The final200k step delivered196.0k/s and rejected1.971%.

Across the last four steps, device read IOPS are approximately
499,700 /501,015 /501,524 /501,415. Host I/O-wait time is66.1–66.4%, process
CPU use about10.6–10.7 core equivalents, and host idle time about0.5%.
This is a stable observed read-I/O plateau, not proof of a particular hardware
rating or a specific cache/filter-page mechanism. At final200k, the queue endpoint
is at least half full in98.3% of samples, compared with Axiom3.3% and Rocks2.3%.
Splinter is continuously near its observed service limit; Axiom/Rocks mostly
drain their queues between short deficits. This fits Splinter's323.6ms median Get
response versus Axiom117us/Rocks137us, without concealing Axiom's worse p99.

## Limits and reproducibility

- CPU/device cumulative counters linearly interpolated at UTC phase/sample
  boundaries; maximum recorded counter gaps0.265s/0.258s/0.274s for Axiom/Rocks/
  Splinter. No offered interval fell outside counter coverage. Guest CPU is not
  double-counted. Counter resets/non-monotonic timestamps are refused.
- Per-phase live-interval subsets exclude intervals straddling phase boundaries;
  therefore subset rejection totals may differ from exact admission-phase totals.
  Axiom final all2,227,816 are covered; Rocks subset182,095 vs exact182,103,
  Splinter4,727,788 vs exact4,730,410. These are boundary exclusions, not missing
  engine outcomes. Final summary metrics are never overwritten by sampled counts.
- Immutable input packets remain untouched; only analysis scripts/tests/derived
  output and the working checkpoint/plan were updated. No engine/build change.
- Run on the three paths in the JSON with `--output` naming a fresh file outside
  the run packets; run `python3 -B test_growth_resources.py` for directed gates.
