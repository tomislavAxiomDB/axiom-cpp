# Range-delete candidate

The complete bracketed measurement PASSED at 2026-10-06T03:52:19Z: pre/post
calibration, native execution and all five full model checks. This is an absolute
result for a new operation, not a speedup comparison or final M3 acceptance.

Packet: `/mnt/nvme1/axiom-range-workload-qual.20261006.xbc0ecxv`.
Uninstrumented binary SHA256:
`29f2a574a380eec630f8e2cdbf2df723e2b36488c7c64c706214aa56cba48d7f`.
Source, commands, binary, validators, calibration files, process identities and
databases are retained. Four fixed workload cases and 77 engine tests in each
of legacy/paced modes passed before this run; see
`../../checkpoints/20261006-range-delete/RESULT.md`.

## Work and timings

One million distinct 16-byte keys, four writers, 128-byte values, 64 MiB fixed
memtable pipeline, no block cache, WAL off. Each writer deleted its key range in
10,000-key intervals: 100 DeleteRange calls total. The API phases exclude
separately measured maintenance, validation, close and reopen. The workload
checked all one million point results and the entire Scan result in each of
five states: filled, empty, empty after reopen, reused and reused after reopen.

| Metric | Candidate |
|---|---:|
| Fill calls / elapsed / calls per second | 1,000,000 / 0.342058 s / 2,923,481 |
| Fill mean / p99 upper bound / maximum | 1.204 us / 2.431 us / 55.644 ms |
| DeleteRange calls / elapsed / calls per second | 100 / 0.336566 s / 297.119 |
| Logical keys covered per second | 2,971,185 |
| DeleteRange mean / p99 upper bound / maximum | 8.842 ms / 176.161 ms / 287.543 ms |
| Fill flush / delete flush | 0.108598 s / 0.002072 s |
| All maintenance, validation and close/reopen phases | 235.064920 s |
| Peak RSS | 113,136 KiB |
| User / system CPU | 15.225044 s / 7.888101 s |
| Process input / output blocks, 512 bytes each | 24,999,984 / 1,027,040 |

The logical-key rate describes range coverage, not physical reclamation. Filled
validation took 84.555357 s; empty validation took 37.403720 s and its clean-reopen
repeat took 37.479289 s. Reuse validation took 37.531464 s. These costs remain
part of the complete workload result.

## Reads, memory and storage

| Engine sample | Filled | Empty | Reused |
|---|---:|---:|---:|
| Gets | 1,000,000 | 1,000,000 | 2,000,000 |
| Bucket probes | 1,012,534 | 442,009 | 887,319 |
| False probes / stale probes | 12,534 / 0 | 2,009 / 0 | 7,316 / 0 |
| Get + Scan pages | 1,092,980 | 474,339 | 951,980 |
| Scan pages / run consultations | 44,200 / 5,862 | 16,214 / 3 | 32,429 / 9 |
| Physical routes | 1,000,000 | 440,000 | 440,004 |
| Routing bytes excluding fences | 1,724,640 | 983,590 | 1,485,878 |
| Routing BPE excluding fences | 13.797 | 17.883 | 27.016 |
| Fence bytes | 169,352 | 86,994 | 87,072 |
| Resident range bytes | 0 | 6,048 | 4,360 |

Read counters reset on each Database open: the reused sample includes both the
empty-reopen and reuse checks. No duplicate routes were reported. The process
range heap peak was 12,920 requested bytes; range I/O workspace peak was 2,504
requested bytes. Routing BPE at this scale/configuration is not a substitute for
the required 5B routing-memory guardrail.

Closed SST bytes fell from 150,069,248 after fill to 66,433,024 after deletion;
reuse/final SST bytes were 66,441,216. Final apparent/allocated filesystem bytes
were 69,041,520 / 69,160,960, including 1,748 range-sidecar bytes. All logical keys
were deleted, but 440,000 older physical entries remained under range coverage.
This workload does not establish complete bottom reclamation of its whole data
set. The dedicated bottom fixture separately verifies physical route/file
retirement and empty-bottom reuse.

The whole-cohort counters reached 15 jobs / 108 input runs, but zero merge pages
skipped, boundary records read or point routes retired. They describe marker-only
cohorts here; do not present them as measured whole-point-run scan avoidance.

## Calibration and follow-up

Pre-calibration: Rmax 396.2 MiB/s, Wmax 3,209.6 MiB/s, mixed R/W
103.1/3,054.7 MiB/s. Post-calibration: Rmax 392.4 MiB/s, Wmax 3,278.9 MiB/s,
mixed R/W 106.9/3,074.9 MiB/s. Both passed internal consistency checks. No new
control, tuning sweep or repeat candidate was launched.

Empty reads still probed covered older point runs. A subsequent working-tree
change skips a run when its sequence upper bound is strictly older than the
captured covering range marker; this packet does not measure that change.
It is being qualified together with GetWithSeq. Batch performance and previous
5B guardrail failures remain open; snapshots and subsequent milestones remain
unimplemented. WAL replay and sync acknowledgement remain deferred.
