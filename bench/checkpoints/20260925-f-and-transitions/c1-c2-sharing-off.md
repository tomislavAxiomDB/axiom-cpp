# Why final C was faster in the sharing-OFF transition arm

Read-only investigation requested 2026-09-25 during the separate fixed-build
mixed regression. Source arm:
/home/ubuntu/axiom-continuous-phases.20260925.pycz0c0q/runs/axiom-off-pycz0c0q.
No benchmark settings, engine code, or frozen analysis helpers were changed.

## Measurements

| Metric | Initial C (300s) | Final C (300s) |
|---|---:|---:|
| Logical Gets | 145743555 | 255919516 |
| Gets/s | 485811.85 | 853065.05 |
| Mean logical Get latency, us | 197.162 | 112.185 |
| Device read operations | 143016650 | 143258102 |
| Device read operations per logical Get | 0.9812897 | 0.5597779 |
| Device read IOPS | 476805.35 | 477519.70 |
| Device read GiB | 545.565224 | 546.486290 |
| Device write GiB | 0 | 0 |
| Reported compaction read/write bytes | 0 / 0 | 0 / 0 |
| Cache loan bytes (begin/end/max) | 0 / 0 / 0 | 0 / 0 / 0 |
| Logical Gets completing within 16us | 2.94% | 43.82% |
| Midphase active memtable bytes | 201038720 | 97731272 |
| Midphase immutable memtable bytes | 0 | 0 |

Throughput, latency and logical counts are from summary.json. The short-latency
fractions sum latency_log2_us buckets through bucket4. Device and memory
measurements use the existing report_phases.resources/table/nearest functions,
without writing the deferred transition report. Device boundaries have gaps
(-36870,-89208)us for C1 and (+106274,+110862)us for C2. Scan telemetry for C2
captures ~0.159s of preceding mixed traffic (8999 scans); that boundary leakage
is not scan work submitted in C2. Compaction-byte deltas are zero on both sides.

## Interpretation and limits

The ~75.6% throughput improvement is almost entirely accounted for by fewer
device reads per Get at unchanged device IOPS. It is not higher disk throughput,
cache borrowing, or removal of concurrent compaction I/O from the measured C
intervals. The configured SST cache stays at 65536 bytes/16 slots, with no
elastic growth; final native cache telemetry confirms this.

Normal memtable reads remain enabled when pipeline sharing is off. Get probes
active/immutable memtables and returns immediately on a hit, before consulting
disk routing (src/database.cpp, Database::Get). There is no forced flush/reset
between workload phases. A/mixed overwrite and RMW traffic preferentially writes
the Zipfian hot keys; final C inherits an active memtable (~93.2MiB) with these
recently written keys. Initial C's larger ~191.7MiB memtable is leftover bulk-load
data, not a write-populated hot set. The much larger sub16us population and reduced
read operations per Get strongly support hot memtable residency as the dominant
explanation. Exact per-phase memtable-hit counts were not captured, so do not
present the short-latency fraction or one-minus-reads/Get as that exact counter.

This is an intentional history-dependent result of the continuous schedule,
not a standalone cold/read-only C repetition or proof that the routing fix sped
up Gets. This entire transition arm still uses the pre-fix frozen engine; the
fixed-build 5B+1B mixed regression runs separately.
