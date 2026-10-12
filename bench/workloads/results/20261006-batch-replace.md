# Atomic batch replacement candidate

Functional result: PASS. Performance acceptance: open. The measurement wrapper
finished FAILED on 2026-10-06 at 01:22:31Z because its post-run device calibration
was internally inconsistent. No retry or replacement run has been launched.

Packet: `/mnt/nvme1/axiom-batch-qual.20261006.6vsfa77j`. Exported uninstrumented
binary SHA256: `41063ce393af6e4ed090e5267973019751036fece6e597ebbeaf7f0dc1d6a800`.
The packet retains source, build commands, validators, calibration files,
process identities and all databases. All three fixed qualification cases
passed native execution and validation before this candidate.

## Workload and observed costs

Four writers each replaced a 16-row group 1,024 times using one atomic batch
of 16 Puts and 16 Deletes. Keys were 16 bytes, values 128 bytes, the pipeline
64 MiB with four fixed shards, cache disabled and WAL off. One concurrent
scanner checked complete groups and exact version/value bytes. This is not
a comparison with the independent point-call queue workload or a control run.

| Metric | Candidate |
|---|---:|
| Atomic calls / record operations | 4,096 / 131,072 |
| Replacement phase | 15.584812 s |
| Atomic calls/s / record operations/s | 262.820 / 8,410.239 |
| Write mean / p99 upper bound / maximum | 12.433 ms / 7.471 ms / 4,929.796 ms |
| Build + Write mean / maximum | 12.435 ms / 4,929.798 ms |
| Scan + model checks | 23,248 |
| Scan + model mean / p99 upper bound / maximum | 670.285 us / 2,359.295 us / 3,535.655 us |
| Scanner drain | 0.000964 s |
| All separately timed maintenance, validation and close phases | 0.260531 s |
| Peak RSS | 69,844 KiB |
| User / system CPU | 6.157915 s / 13.639097 s |
| Process input / output blocks (512 bytes each) | 3,578,504 / 223,976 |

The few very long writes make the mean greater than the p99 upper bound.
Scanner timings include model work; they do not isolate Scan API latency.
Four full model checks passed: after replacement, after reopen, after deleting
all rows, and after reopening the empty database. These establish clean-reopen
semantics, not crash recovery or WAL durability.

Before the first close, the engine reported 128 Gets, 128 bucket probes, zero
false or stale probes, 441,343 combined Get/Scan page reads, 441,214 Scan pages
and 358,915 run consultations. There were 864 physical routes, no duplicates,
2,786,192 routing bytes and 31,197 fence bytes. Routing BPE was 25,798.074
excluding fences (26,086.935 including them); the tiny population is dominated
by the fixed initial table, so this is not representative large-scale BPE.
Timing instrumentation was disabled; zero stall timer fields do not establish
an absence of waits.

Closed SST bytes were 147,456 after replacement, 151,552 after deletion and
139,264 after final reopen/close. Allocated filesystem bytes were respectively
606,208, 626,688 and 548,864. Logical emptiness does not prove every retained
tombstone is already eligible for physical reclamation.

## Calibration and decision

Pre-run calibration was valid: Rmax 375.0 MiB/s, Wmax 3,253.4 MiB/s and mixed
R/W 80.9/3,013.3 MiB/s. Post-run calibration was marked SUSPECT because mixed
write throughput (3,064.4 MiB/s) exceeded its measured solo Wmax (2,885.1 MiB/s)
beyond the calibration tolerance. Device-normalized acceptance is unavailable.

The native candidate and validator passed, but the complete measurement did
not. Its low throughput and 4.93-second maximum Write remain unresolved. The
implementation creates a sealed generation for every batch and holds one
batch mutex across preparation, admission, publication and owner destruction.
Those are concrete dependencies, not an attribution of the observed tail;
this uninstrumented run does not distinguish their contributions. No redesign
or performance win is established. Continue the independently required M3
write-stall API and range deletion while preserving this open batch issue.
