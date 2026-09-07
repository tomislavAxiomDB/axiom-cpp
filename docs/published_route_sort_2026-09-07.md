# Bounded published-route sort — 2026-09-07

The small-leaf finish is enabled by default after the author's acceptance of
the results below. `AXIOM_PUBLISHED_SORT_SMALL_LEAVES=0` retains the former
radix; `=1` explicitly selects the new path. This improves load performance,
not every phase. Long write-completion stalls remain under investigation.

## Implementation and invariants

`include/published_route_sort.h` retains the MSD American-flag radix and its
fixed 2041-frame stack plus three 256-element size_t arrays. Groups of at most
32 records finish with in-place insertion sort using adjacent coupled swaps.
Every hash permutation carries every provenance-mask byte. Equal hashes retain
their exact mask multiset; stable ordering among equal hashes is not required.
The quadratic leaf work is bounded to 496 swaps per leaf.

No item-sized auxiliary storage is added. Fixed scratch accounting remains
55,128 bytes on this platform. TRLMap structure, resident-memory geometry,
transient-inflation bounds, route visibility, locks/RCU, persistence ordering,
recovery, and compaction concurrency are unchanged. Both published relocation
and the existing zero-mask removal caller use the same kernel.

## Verification

- 1050 cases pass with ASan+UBSan: both paths; mask widths 0/1/2/8/9;
  leaf boundaries; random/common-prefix/sorted/reversed/duplicate/equal hashes;
  coupled multiset preservation and array guards.
- Ten focused engine tests pass with the new path, including frontier
  multiplicity, lazy widening, memory accounting/geometry, governor freeze,
  wide retirement, database scans, and one/eight-file bottom-epoch recovery.
  The eight-file recovery variant belongs to a separate scratch-file experiment
  and is not needed to build or use this change.
- The CPU-only probe has five alternating samples per path. For 691,000 records,
  11-bit shared prefix and one-byte masks (the approximate largest-fold domain
  shape), median legacy 61.5167 ms versus 22.2296 ms, 2.767x. This is not an
  engine throughput claim. All 27 tested populations improved.

Reproduce the kernel probe without disk I/O:

```sh
g++ -std=c++17 -O3 -DNDEBUG -Iinclude bench/published_route_sort_probe.cpp -o /tmp/published-route-sort-probe
taskset -c 2 /tmp/published-route-sort-probe
```

## Representative 2B-record / 100M-operation result

96 clients, Workload E (95% scans/5% inserts), WAL enabled, no page cache,
fold idle 3000 ms, L0 minimum 1, one fallocated scratch file, scan covered-source
deferral enabled, admission scheduler off, uninstrumented O3 engine.

| Metric | Existing completed one-file control | Small-leaf candidate |
| --- | ---: | ---: |
| Load seconds | 1269.36 | 1206.43 |
| Load inserts/s | 1,575,600 | 1,657,780 (+5.22%) |
| Workload seconds | 997.321 | 1029.12 |
| Workload ops/s | 100,269 | 97,170.6 (-3.09%) |
| Cleanup seconds | 11.1611 | 3.75241 |
| Whole YCSB process seconds | 2277.87 | 2239.33 (-1.69%) |
| Scan mean / p99, microseconds | 990.55 / 4972.54 | 1010.07 / 5283.84 |
| Scan p99.9 / p99.99, microseconds | 8830.98 / 12959.74 | 9363.45 / 14016.51 |
| Peak RSS, KiB | 3,765,448 | 3,803,652 |
| Final routing bytes, excluding fences | 2,240,689,280 | 2,245,350,544 |
| Final physical routes | 2,004,995,316 | 2,005,003,305 |
| Final routing bits/entry, excluding fences | 8.940426991 | 8.958989897 |
| Negative-probe query FPR | 5.1095% | 5.0782% |
| Mean false candidates per negative query | 0.052468 | 0.052140 |
| Scan / database / decode errors | 0 / 0 / 0 | 0 / 0 / 0 |

FPR is measured with one million negative probes and remains slightly above
the 5% target; do not round it down or claim that target is met. Candidate scans:
94,996,695; inserts: 5,003,305; 6.59 pages, 6.29 decoded pages, 1.51 waves and
4.66 runs per scan. Cache pages per scan and settled scratch reservations are 0.

Load-only sort/classification time across route epochs fell from 947.777 to
441.450 summed thread-seconds, while route volume increased from 6.344B to
6.403B. Insert time increased from 1201.663 to 1293.884 thread-seconds. There
were no logged per-epoch transient-memory limit overruns. Summed thread times
are not wall times. The largest fold's sort/classification fell from 287.00 to
114.60 thread-seconds, but its route pipeline wall time increased from 145.65
to 229.948 seconds and producer-write time from 694.115 to 1170.41 summed
thread-seconds. The sort optimization does not resolve that I/O delay.

## Artifacts and comparison caveats

Candidate: `/mnt/nvme1/axiom-route-sort-2b-leaves.20260907T180611Z.CIPk7z`,
launched 18:06:11 UTC, fully completed exit 0 at 18:46:33 UTC. Frozen binary:
`/mnt/nvme1/axiom-route-sort-engine.ekiSSyfr/ycsb`, SHA-256
`487d3dbc131aef57bb5168a3fde9047538a4c4d2470770ec3467cbd1c0b53051`.
That binary uses explicit `=1`; the committed default selects the same path.
Its directory retains source snapshots, build flags, sanitizer/test logs, the
kernel probe, and its full sample ranges. Run directories retain commands,
launch environment, one-second iostat, RSS/routing samples, and pre/post fio.

Control: `/mnt/nvme1/axiom-route-stripes-2b-one.20260907T142950Z.8KZTAP`,
same configuration, older frozen engine before this isolated kernel change.
The table uses this existing complete control, not a new baseline rerun.
Another existing one-file 2B/100M result was 1,571,840 load inserts/s and
90,061.1 workload ops/s, demonstrating meaningful operation-phase variation.
The candidate's 1.69% whole-process difference is a single comparison, not a
confidence interval or proof of a universal workload gain.

The unnecessary newer control's load completed in 1278.55 seconds; the author
then stopped it at approximately 18:05 UTC and directed candidate launch.
It has no complete workload/cleanup/postcal result. Only its database store was
removed; logs remain. No stop request applies to the completed candidate.
Future work must reuse existing controls unless the author approves a new one.
