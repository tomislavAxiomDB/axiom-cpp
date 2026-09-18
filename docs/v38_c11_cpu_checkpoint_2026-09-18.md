# V38 C11 CPU-efficiency checkpoint — 2026-09-18

## Scope and invariants

This checkpoint retains the measured C9/C10/C11 route-work changes on V38
(`cd659ae147fae7cac561f981eeaab17efa61fafc`):

- Couple hashes and provenance through bounded cycle-based published sorting,
  with small-leaf sorting and no extra per-record allocation.
- Reuse exact same-class insertion storage; otherwise stream packed insertion
  directly into final-sized storage instead of repeatedly shifting packed bits.
- Reuse exact same-class retirement storage; for a real shrink, stream survivors
  directly into the new allocation, avoiding compact-then-copy.
- Count logical route work in existing aggregated statistics and retain focused
  scalar-image, provenance, padding, concurrency and recovery tests.

The packed TRL structure, size classes, witness/FPR rules, chunk-lock and
pin/RCU lifetimes, width freeze, publication order, recovery representation,
steady/transient memory limits, admission and shared YCSB harness are unchanged.
Delta, refresh, wide-entry and no-shrink fallbacks remain. No resident-slab
cache, page-population advice or allocator-policy change from rejected C12 is
included.

The additional allocator test correction uses protected Read/Write rather than
dereferencing an unprotected translated address while another thread can move
its allocation. It retains 32 threads and 819,200 moves, adds growth-prefix
checking and proves held-handle stability plus independent donor progress.
The original fixture failed on unchanged C11 as well; this is not a relaxed
payload check. The allocator header only documents the existing raw-address
lifetime contract. Production Rinne implementation bytes are unchanged.

## Representative evidence

Retained runs, same 5B load / 1B YCSB A, 16/96 clients, WAL enabled,
637,534,208-byte memtable limit and 65,536-byte page cache. Preparation is
outside timing; load, mixed workload and cleanup are all included. No fresh
representative control was run.

| Metric | V38 | C11 |
|---|---:|---:|
| Load seconds | 1479.870 | 1490.640 |
| A seconds | 667.261 | 652.728 |
| Cleanup seconds | 11.693 | 9.04677 |
| Total seconds | 2158.824 | 2152.41477 |
| Process CPU seconds | 40657.55 | 39363.48 |
| Route-pipeline CPU seconds | 7802.228451 | 6834.229221 |
| Load write below 100 MiB/s, seconds | 13.490007 | 13.750271 |
| Load write below 1 GiB/s, seconds | 30.259604 | 29.035786 |
| Load read+write below 1 GiB/s, seconds | 22.623895 | 20.080985 |
| Peak RSS, KiB | 8493292 | 8242064 |
| Settled routing BPE, excluding fences | 11.200481021 | 10.701141403 |
| Query FPR over 1M negatives | 0.035683 | 0.035683 |
| Mean false candidates | 0.037374 | 0.037349 |
| Minor faults | 1446527587 | 1412785730 |

C11 measured **3.18% less total process CPU** and **12.41% less route-pipeline
CPU** than retained V38. The **0.30% total-runtime advantage is too small to
claim a robust throughput win**. Scheduling/geometry and one run per candidate
limit causal attribution; the route reduction is the combined checkpoint, not
all incremental retirement work. Compared with C10, C11 process CPU fell 2.64%,
but route CPU fell only 0.99% with different output counts/geometry.

C11 INSERT average/p99/p99.9: 3.64/7.21/316.16 us; maximum 374.604 ms.
READ: 122.24/420.35/1649.66 us; maximum 33.423 ms.
UPDATE: 1.58/9.84/63.49 us; maximum 26.903 ms.
The smaller INSERT maximum does not establish that the unchanged width/rotation
convoy was fixed.

All final quality/resource checks passed: K37, settled without reopen, no
pending/drift/duplicate/migration, accounting valid, no live route credits,
no read or WAL errors, 12,799,676 WAL blocks submitted and completed, no observed
memtable or route-cap violations. CPU/I/O coverage had no skipped intervals.
Logical work counters are not DRAM traffic; overlapping worker timers are not
critical-path time. Client plateaus with multi-GiB/s device work are distinct
from the separately measured low-I/O windows.

Unresolved: allocator discard/refault churn, true low-write tails, width/birth/
rotation dependencies and client-exit tails. This checkpoint does not declare
those problems solved.

## C12 is explicitly excluded

The next bounded page-population candidate passed correctness and promising
same-input component tests, but its full run used 40,947.72 process CPU seconds
(+4.02% vs C11), took 2196.61970 seconds including cleanup (+2.05%), and increased
load write-below-1-GiB/s time to 49.875598 seconds. Minor faults fell only 3.26%
vs C11; lower system CPU did not offset higher user CPU. This is an observed
representative regression, not proof all future schedules must regress.

The user selected C11 for the commit. C12 source and results remain separately
preserved and uncommitted; no C12 default or allocator behavior is imported.

## Qualification and reproduction

Final checkpoint verification: all 45 selected gates passed in 27.17 seconds;
raw-runner validator self-test passed. All three newly registered component
targets built and passed small-input correctness smoke checks (including the
19-bit retirement shape); those smoke timings are not performance evidence.
Production source identity and core/Rinne/YCSB compiler flags match measured
C11, apart from the documented comment/test/tooling-only additions.

The measured C11 binary passed 41 integration/recovery/memory gates plus focused
native and instrumented packed-retirement checks. The final commit checkpoint
adds the already validated donor-fixture correction and re-runs those 41 gates
plus four allocator gates. The script requires existing local dependency
sources and disables FetchContent downloads/updates:

```bash
bash bench/verify_v38_c11_checkpoint.sh \
  "$PWD/build-checkpoint" /home/ubuntu/axiom-cpp/build/_deps 16
```

The second argument is any local cache containing abseil-src,
nlohmann_json-src, xxhash-src and zstd-src. The script builds YCSB, the selected
tests and all three component tools, requires exactly 45 selected tests, and
runs the raw-runner validator's self-test. It does not open/format a raw device
or launch a representative benchmark.

The new CMake component targets only register the existing diagnostic sources;
they do not change production target flags or implementation. Examples after
building (run without competing builds/tests/profiles):

```bash
build-checkpoint/axiom-build/bench_published_route_sort 32 1048576 9 1
build-checkpoint/axiom-build/bench_trl_inplace_work 32 256 600 8 64
build-checkpoint/axiom-build/bench_trl_retire_work 32 256 600 8 64
build-checkpoint/axiom-build/bench_trl_retire_work 32 128 1744 24 64 19
```

The sort tool contains the frozen V38 reference and before/after/after/before
order. The insertion/retirement tools time the actual linked implementation;
compare matched input/geometry against the corresponding retained predecessor,
not unrelated output counts. Their final checkpoint digests, capacities and
counts must agree. Timed packed kernels exclude preparation and verification;
do not confuse their results with whole-engine or cleanup-inclusive speedups.

The unchanged representative launcher remains
`bench/run_axiom_raw_nvme_5b_a_route_cpu.sh`; it requires a separate validated
fresh-pool preparation receipt and an empty result directory. No new raw run
was needed for this commit: measured production source was preserved, and the
additional changes are test correctness, comments and reproduction tooling.

## Frozen evidence locations

- V38 result: /mnt/nvme1/axiom-raw-nvme2-5b-A1b.mtprep.JFVzJ2hg.
  Binary SHA256: ba053b1165d862a2dec69fb66593a99b5e3084949776e7aa0a7e4e16653856e0.
- C11 source: /mnt/nvme1/axiom-v38-c11-retire-source.kHX7TQA4.
  Binary SHA256: 19c021797eb482701f0a4ed0d02ba91f69234018b44fbf3707c8f9832d9ce6ce.
- C11 result: /mnt/nvme1/axiom-raw-nvme2-5b-A1b.v38-c11-retire.20260918.g9BoJjfO.
  Finished normally 2026-09-18T09:55:41Z, validation and restoration PASS.
- C11 study: /mnt/nvme1/axiom-v38-c11-retire.20260918.nKpgvRZx.
  Includes source-postimages.sha256, complete comparison JSON, diagnostic
  recipes, scalar/sanitizer results and independent resource verification.
- Rejected C12 study: /mnt/nvme1/axiom-v38-c12-populate.20260918.ZxMJnMur.
- Final commit qualification: /mnt/nvme1/axiom-v38-c11-commit.20260918.Evev1nB8.

Both frozen experimental trees and unrelated worktrees are preserved. The
commit is local; no remote inspection, network Git operation or push.
