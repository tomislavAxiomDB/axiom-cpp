# Validated pressure scheduling candidate, 2026-10-20

Latest selected implementation, 2026-10-22: durable TX v22 completed and passed
loaded, updated and reopened model checks. The user directed committing the best
completed synchronous result, then 1B E, 1B A and 5B A–F with the established
KV configuration. Those KV checks are still pending. The v12 record below is
historical; current evidence is in [durability-final/](durability-final/).

The current change admits ready I/O according to pressure, includes outstanding
scan work in compaction feedback, and merges a small new bottom run with
similarly sized incoming runs before growing the tree. Durable transactions use
atomic WAL frames, ordered replay and bounded group commit. Full WAL buffers
continue writing while a sync is active; short tails are collected until the
next sync worker claims them. Acknowledged pages are not rewritten. Legacy
routing recovery, inline route publication and writer admission fixes are
included with their regression tests.

| Completed synchronous TX | Commits/s | Peak RSS GiB |
|---|---:|---:|
| Axiom v20 | 62,641.03 | 5.022 |
| Axiom v21 | 61,654.40 | 5.058 |
| **Axiom v22, selected** | **62,981.88** | **5.052** |
| RocksDB | 41,750.13 | 9.645 |

All use 999,561,142 initial entries, 96 callers, 600s warmup and 1800s measured
work. V22 is 0.54% above v20; these single runs do not establish a robust ranking
independent of compaction timing. Its observed throughput is 50.85% above the
matched synchronous Rocks run. Rocks completed the workload and both model
checks, but its observer lost the native exit status; that gap and device
calibration differences remain explicit in the comparison JSON. The older
81,862 tx/s Axiom result used WAL off and a restored initial image.

V22 qualification: 19 release tests and 10 ASan/UBSan tests passed, followed by
the small synchronous driver and full representative TX model/reopen checks.
The engine sources still match the qualified v22 manifest. The YCSB adapter
adds a child directory within the existing storage pool so archived experiment
databases can be removed without touching the retained root database. Its
separate small load/reopen/deletion checks passed before the ordered KV run.
The first small test rejected an invalid memory/shard configuration before load;
its failure record is retained and no representative settings were changed.

Exact commands, plans, hashes, full TX summary and archive receipt are preserved
in `durability-final/` and `recorded-tooling/durability-final/`. These scripts
record this machine's workflow and retain absolute paths and one-run guards;
they are not portable launchers. They reuse the qualified engine library and
unchanged shared YCSB generator/measurement objects. Run the recorded final
build and namespace qualification, then the ordered controller after recording
the selected commit in its review file. The selected TX archive SHA256 is
`49222e0372101b48e166697fdd0e4dba3d053c287a13f1f8c8d2f6217ffba0d2`.

The preceding v16 sharing-ON A–F comparison is complete; see
[sharing-rerun.md](sharing-rerun.md) and
[assessment-sharing-v16.json](assessment-sharing-v16.json).

The user accepted this candidate for commit after both full workloads completed.
The broader scheduling investigation remains open; this checkpoint does not
declare the historical performance gap or all compaction stalls resolved.

The engine, tests, CMake configuration and benchmark stop guard in this commit
match the qualified `source-v12` snapshot. `validated-source-check.json` records
the hashes of all 22 changed files in those categories. Later changes are
documentation and evidence packaging.

## What changed

- Replace instantaneous queue-share admission with pressure-weighted bounds on
  replenishment past closed cohorts of unfinished work. Charge transfers using
  the backing device's existing request-size limit, including each separate
  request in a scan wave. Return the original charge on short/error completion.
- Admit complete, contiguous groups of disk tiers into an available destination
  without forcing an intermediate output or rewriting an unrelated resident.
  Preserve exact supersession, route publication, reader pinning and memory
  bounds.
- Price an eligible oversized terminal resident with an optional promotion and
  revalidate it under ownership locks. Do not admit a cheaper promotion that
  skips the resident when the combined work is unfunded.
- Keep the L0 quiet timer tied to L0 activity and join the routing governor
  before destroying the owner used by its callback.

Device geometry, allocator, workers, memory, cache, routing/FPR targets, WAL
settings and benchmark workload definitions were not changed. Notification
filtering from the deferred v11 experiment is not included.

## Complete results

| Metric | Retained v10 | Candidate v12 |
|---|---:|---:|
| KV, 1B load inserts/s | 3,725,660 | 3,745,480 |
| KV, 30M E operations/s | 135,181 | 156,532 |
| KV, run plus cleanup seconds | 223.77251 | 193.68228 |
| KV, scan mean / p99 microseconds | 732.71 / 4,186.11 | 629.67 / 3,819.52 |
| KV, whole-process peak RSS KiB | 1,960,664 | 2,038,120 |
| KV, routing bits/entry excluding fences | 9.817197830 | 9.844724735 |
| KV, measured negative-query FPR | 0.039501 | 0.039502 |
| TX, 1800s measurement commits/s | 72,357.7643 | 73,321.8001 |
| TX, warmup plus measurement commits/s | 73,539.7006 | 73,818.9429 |
| TX, mean / p99 / p99.9 microseconds | 1,319.37 / 8,388.61 / 14,942.21 | 1,302.28 / 8,257.54 / 15,990.78 |
| TX, whole-process peak RSS KiB | 5,431,428 | 5,665,712 |
| TX, routing bytes excluding fences | 2,541,315,232 | 2,699,119,664 |
| TX, routing bits/entry excluding fences | 8.708745189 | 9.515441563 |
| TX, close / reopen seconds | 1.0744 / 80.0010 | 0.9894 / 73.8391 |
| TX, completed-merge admitted payload bytes | 3,013,741,547,520 | 2,927,387,803,648 |

Both full runs exited normally. KV completed all 30M operations with zero errors
and passed the 10,000-key reopen check. TX completed 600s warmup and 1800s
measurement, with loaded, updated and reopened models passing. Its final route
walk reported zero duplicate entries, stale probes, migration flips and
reclamation errors. TX has no negative-key FPR probe; false probes under mixed
traffic are not an FPR measurement.

Qualification: 248 release tests, 42 pressure integration tests, 140 ASan/UBSan
tests, and focused macro-off/sanitizer scheduler checks passed. All seven
benchmark stop-guard tests also passed before commit. No test was allowlisted.
The optional-crash fixture correction waits for the operation's output
publication; selection alone occurs before its in-flight reservation. Exact
crash exits and reopened-model assertions remain intact.

The observed KV improvement is 15.79%, but rolling mode is disabled in that
profile, so the newly added resident-fusion path cannot explain it. Independent
loads/request interleavings and compaction timing produced two final runs
instead of three and fewer memtable cursors. The observed TX improvement is
1.33%, or 0.38% including warmup; one pair does not establish a robust broad
speedup. Peak RSS, routing BPE and some latency tails increased. These costs
were reported before the user's request to commit.

The first repaired TX lineage admitted 346.47GB in one job instead of 627.26GB
across two jobs. In this production run, full optional pricing deferred the
job until the existing required path fused all five inputs; the new optional
claim path is covered by correctness tests. Later geometry changes reduced the
whole-run saving to 86.35GB. The final slow window remains in the result.

Historical TX targets of 79.3–80.9k/s used older source and a different image.
They are not matched controls. See `reference-provenance.json`.

## Reproduction and evidence

`profiles/` preserves the actual representative settings. KV uses 1B loaded
keys, 30M E operations, 16 load / 96 workload clients, WAL on, sharing off and
rolling off. TX uses the original series28 image of 999,561,142 records,
96 clients, 600+1800 seconds, WAL off, sharing on and rolling on. Both retain
the 608MiB pipeline, 64KiB cache floor, 8 flush / 4 compaction workers, glibc
allocator and original raw-pool configuration.

`validation-v12.json` and `benchmark-build-v12.json` contain the exact build,
test and driver commands, return codes and binary hashes. `recorded-tooling/`
preserves the actual qualification/build/running and read-only analysis scripts.
These are records of this machine's workflow, with their original absolute
paths and one-run guards; they are not a portable launcher. Runtime dependencies
include the retained YCSB tree, the post-load `series.py` / `build_drivers.py`
helpers, the series28 image and the verified original whole-pool backup.

The verified archives listed in `receipts/` preserve the frozen source, binaries,
complete tooling, logs, profiles, raw-pool evidence and results. They reside in
`/home/ubuntu/axiom-pressure-service-results.20261020/`. The live evidence root is
`/mnt/nvme1/axiom-pressure-service.20261020/`; the full original pool backup there
must remain intact. No database image or build output is included in this git
checkpoint.

For read-only regeneration on the recorded machine:

```sh
python3 recorded-tooling/summarize_results.py kv /mnt/nvme1/axiom-pressure-service.20261020/kv/runs/resident-fusion-v12.GdSOHE
python3 recorded-tooling/summarize_results.py relational /mnt/nvme1/axiom-pressure-service.20261020/relational-v12/priced-fusion
python3 /mnt/nvme1/axiom-pressure-service.20261020/assess_v12.py
```

The comparison checks effective configuration equality, full phase lengths,
all model results and route invariants. All 454 candidate routing profiles
contain complete peak/limit fields and satisfy their logged transient bounds.
One baseline profile line was interrupted by another logger; that coverage gap
is retained explicitly.

## Requested workload A

The user requested A after commit `01f0278`. The same qualified KV binary and
engine settings were retained: fresh 1B keys, then 1B A operations (50% reads,
50% updates, Zipfian), 16 load / 96 run clients, WAL on, sharing/rolling off,
608 MiB pipeline, 64 KiB cache, FPR target .05, glibc arena16, same raw NVMe.
A uses the retained standard 1B operation count. Engine code was unchanged.

| Measurement | Completed A |
|---|---:|
| Load | 1B in 261.500s, 3,824,100 inserts/s |
| Workload | 1B in 716.459s, 1,395,750 ops/s |
| Reads / updates | 499,996,324 / 500,003,676 |
| Read mean / p99 | 131.07 / 695.81 microseconds |
| Update mean / p99 | 4.93 / 43.49 microseconds |
| Cleanup | 0.645675s |
| Peak process RSS | 2,268,768 KiB |
| Peak live routing, excluding fences | 1,572,196,706 bytes; 10.96219 bits/physical entry |

Normal exit0 at 16:20:54Z; no read, decode, WAL, or fatal errors. Separate
10,000-key reopen/read-decode check PASS at 16:21:25Z. This does not claim an
oracle checked every updated value. Both closes retained durable input files
when cancelling unfinished compaction; final settled routing/FPR metrics were
suppressed by the engine. No measured negative-query FPR is available for A.
The live routing peak is not substituted for a settled measurement.

The closest retained A reference is
`/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm/runs/axiom-A.vr2ub1Qg`:
1,534,770 ops/s; the current observed rate is 9.058% lower. Its properties are
byte-identical, but it uses an older engine, 5B loaded keys, scheduler off,
250ms routing/memory sampling and independent requests. Current pressure mode
retains flush exemption. This is not an isolated scheduler comparison. The
1.65–1.69M rates discussed earlier additionally used WAL off and 2x memory.

Existing counters measured 4,753.362 summed thread-seconds of waiting before
point reads could issue: 9.5068 microseconds per logical read, or 6.6345 waiting
callers on average over A. Average time inside each disk-read operation was
191.6803us versus 190.2597us historically. Mean logical read latency increased
9.62us, close to the added 9.51us scheduler wait; reads per logical operation
also rose from .55892 to .56672. This identifies an added delay, not a measured
speedup available from removing it.

Two 20s read-only captures used the exact binary's DWARF offsets, scalar existing
counters and /proc thread states. No target suspension, debugger attach, engine
configuration change or new in-process instrumentation. During the first sample,
80.37 point reads were in their I/O scopes and 2.99 callers waited for permission
to issue reads. During the large compaction, these were 65.27 and 24.56; mean
admission time rose 6.84->165.96us per disk read, and I/O time 183.73->441.01us.
Most waiting was for unfinished compaction reads. The I/O completion worker was
running or waiting for events, with no sampled mutex wait. These observations
neither establish a device capacity ceiling nor prove that all scheduler delay
can be removed while preserving compaction progress. That question remains open.

Full assessment: `assessment-kv-a-v12.json`. Raw captures, iostat, exact commands,
profiles, hashes, normal-close/reopen logs and catalog are archived at
`/home/ubuntu/axiom-pressure-service-results.20261020/kv-a-v12-completed.tar.gz`.
Archive SHA256: `70927bf4e8f5a9a3c88312b3c35b2aa3aebdcfdadc2d8e2871d38d715699c8ce`;
31,034,727 bytes, 98 verified files. Current raw catalog:
`926ce85b960db0a24f27bf76f345320eb6975044d8e44807cbd3a8d129cff21d`.
The original whole-pool backup remains intact. No benchmark is active, no stop
was issued, raw permissions are root:disk660. The independent reopen PID3987386
is not the workload PID3976045. Completion coordinator3975993 was reaped0.

This completes the requested A run and records the added read delay. It does not
claim the broader scheduler optimization or historical 5B A–F matrix complete.
No additional engine changes or commits were made.
