# Uncapped live-file descriptors: 5B C result

The user's requested descriptor-cache cap removal is implemented and verified.
Base: C11 `db7c088c4d38590a32cb5cf23d12efbfa6c35b0b`; no C12 changes.
Remove `FdCache::kPerShardCap` and the capacity-eviction branch entirely, with
no replacement policy cap. Keep incarnation/SST keys, shard/refcount locking,
retirement, active-reader pins, and shutdown cleanup. No TRLMap, Rinne, recovery,
durability or shared YCSB harness changes. The data-page cache stays 65,536 bytes.

## Cause and invariants

At 5B records the old cache retained at most 8,192 entries against 11,060 live
SSTs. Each capacity miss could close an idle descriptor while holding a cache
shard mutex. The final raw-pool Description destructor acquired Volume::mutex
and traversed the entire retirement set. Its 6,660 entries could not yet be
reclaimed because their deletion revisions were not durable. Other opens then
waited for Volume::mutex while holding their own shard mutexes. One snapshot
found 85/96 readers waiting on mutexes, with CPU and device capacity underfed.
The ~21K/s plateau began after the last large merge, not just while compaction
was competing for I/O.

The replacement retains every acquired live-file descriptor until retirement
or database shutdown. Hits no longer need an open, capacity close, or global
retirement scan. DropBucket still erases retired entries, closes idle ones and
defers pinned closes until the final Release. Existing second-drop/grace-period
paths remain unchanged. Memory scales with physical files, not records. This
does not eliminate finite OS/raw-handle resource limits or redesign reclamation.

## Verification

The regression creates 600 distinct files hashing to one shard, releases every
pin, and verifies all entries remain cached and reacquire the identical handle.
It then retires a bucket with an active reader, proves that reader's descriptor
survives until Release, and verifies another bucket stays usable. Existing
incarnation/byte-isolation coverage remains. The new test fails against the old
frozen capped implementation with the expected capacity-eviction diagnostic.

45 C11 checkpoint tests + 12 cache/raw/scan tests passed. The checkpoint validator
self-test and seven orchestration/predecessor guard tests also passed.

Representative candidate: fresh 5B load, 16 load clients, 96 read clients,
500M C reads, 64 KiB data cache, unchanged Zipfian/record/storage configuration.

| Measurement | Uncapped candidate |
| --- | ---: |
| Load | 5B in 1,474.3s; 3,391,440 inserts/s |
| Full C, including initial compaction overlap | 500M in 1,177.06s; 424,786 reads/s |
| Cleanup | 7.22192s |
| Full-phase read latency, mean / p99 / p99.9 | 225.27 / 972.80 / 1,750.02 microseconds |
| Whole-process peak RSS | 8,200,536 KiB; 7.82064 GiB |
| Settled routing footprint, excluding fences | 9.68867584 bits/entry |
| Settled routing + bucket/run metadata | 10.53657692 bits/entry |
| Negative-query FPR / mean false candidates | 0.035683 / 0.036329 over 1M probes |

Exit 0 and strict validation PASS. Exactly 500M successful reads; no not-found,
get/decode, WAL or scan errors. All 11,662,933 WAL blocks drained; no pinned
retired storage remained at settlement. Raw-device permissions restored PASS.
The user subsequently requested this verified change be committed with the
scan CPU fix on 2026-09-19. No push is requested.

## Existing diagnostic comparator, not an invented full-run score

Compare seconds 300--1100 of each C read phase: both last large merges had
finished, and both devices had zero writes in the selected interval. The old
arm was intentionally interrupted later and is NOT a complete 500M result.

| Matched 800-second interval | Old capped | Uncapped |
| --- | ---: | ---: |
| Completed reads | 16,976,978 | 390,009,886 |
| Reads/s | 21,221.22 | 487,512.36 |
| 10-second throughput range | 20,438.7--21,945.8 | 484,891.7--489,240.4 |
| Process CPU microseconds/read, including background/sampler threads | 109.629 | 23.877 |
| Mean process CPU cores | 2.327 | 11.643 |
| Median RSS, GiB | 6.52155 | 6.52982 |

Throughput ratio 22.9729x; CPU efficiency ratio 4.5914x. More useful work uses
more cores, while CPU work per successful read falls. The RSS difference is a
whole-process observation, not an isolated descriptor-allocation measurement.
No new control was launched just to obtain an adjacent run.

A non-stopping, read-only candidate snapshot verified all 11,044 live SSTs had
open descriptions, with 11,045 total raw virtual handles including the WAL.
All 6,720 pending retired inodes still awaited durability; that backlog did not
disappear. No Volume::mutex waiters and only one private mutex waiter were seen
in the entire process; 79 threads were observed in pread. This checks the causal
dependency change independently of throughput. Snapshot duration was 0.217s;
no debugger attach, signals, process writes or target function calls were used.

Kernel block-I/O millisecond counters showed occasional anomalous jumps during
the study. They are preserved, but are not used for aggregate device-latency or
queue-depth claims here. YCSB latency, completed I/O counts/bytes and process CPU
are reported separately. Compaction-heavy load windows remain a separate topic;
this result does not claim they were removed.

## Durable evidence and remaining parent task

Candidate study (root EBS):
`/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm`

Candidate result: `runs/axiom-C.5wY9UYcT`; binary SHA256:
`0abee9af9acfa00eeddc2d095503ea70b1ad6cdfe3316817c5d71a9370870f93`.
The source archive/patch, frozen binaries, qualification logs, command/environment,
full logs, telemetry, checksums and strict summary are preserved there.
`compare_postfold.py` reproduces the matched comparison; its output and the
identity/ABI-checked snapshot are under `diagnostics/postfold/` in the result.

Old diagnostic study:
`/home/ubuntu/axiom-5b-af-microcache64.20260918.owWgH9vN`
Result `runs/axiom-C.DXL7gwuf`, with its original binary, FAILED terminal status,
exact stop receipt and live failure snapshot preserved. Its incomplete status
was never relabeled as a benchmark PASS.

At the time of the descriptor fix, the remaining parent task was the full
Axiom/RocksDB A--F campaign. All twelve arms subsequently completed and passed:
A/B/D/F each ran 1B transactions, C 500M, E 200M, each after a fresh 5B load
with the unchanged 64 KiB data cache. The separate scan CPU candidate and
remaining B/D compaction problem are documented in
`docs/scan_fence_extent_cpu_2026-09-19.md`. No benchmark is currently active;
never carry an old stop request to a replacement launch.
