# Verified 2B checkpoint: pacing coalescing and bounded inner routing

This checkpoint saves the exact engine source used by the completed 2B run.
It does **not** implement the subsequently discussed producer/routing overlap.
The parent objective remains higher end-to-end load throughput without changing
TRLMap representation, memory class, transient bounds, read correctness or
durability. Continuous disk saturation and elimination of stalls are not claimed.

## Safe source identity

- Branch: `checkpoint/axiom-2b-pacing-inner-20260909`.
- Parent: `91b3b441180a53e9641c1bc0380198cd9603ea13`.
- Worktree: `/mnt/nvme1/axiom-head-pace-inner-source.wq7QBHMV`.
- The parent includes the valuable covered-source scan and iterator work; this
  is not a rollback to the older pre-scan baseline.
- The mixed experimental worktree `/home/ubuntu/axiom-cpp` remains on `trl-dev`,
  unmodified. Its tracked diff SHA256 before checkpointing was
  `afc4c4450e74bef80a0a23eec73f7e4a8cbb56c75c29c8785cf9df1aac9c1bc1`.
- Frozen measured binary:
  `/mnt/nvme1/axiom-head-pace-inner-v2-engine.c70k2NLo/ycsb`.
- SHA256: `6ecb000bf00a503687f2afe2ced1b9331e08ef07a3609a88847c6dd9c9342a4f`.
  A production rebuild at checkpoint time was byte-identical to this binary.

Future implementation should start from this branch/worktree, not by reapplying
patches to the mixed experimental tree. No reset, stash, deletion, or remote
push is part of this checkpoint. Raw benchmark stores and logs remain intact.

## Included and excluded changes

1. Opt-in compensated-pacing sleep coalescing. Every write still charges the
   shared pacing clock; the original rate, admission gates and WAL policy are
   unchanged. Enable `AXIOM_PACE_COMPENSATE=1 AXIOM_PACE_COALESCE=1`.
2. Opt-in inner parallelism for an admitted whole routing domain when the
   available gate cannot fund two full workspaces. Hash/provenance arrays are
   partitioned in place at mutation-chunk boundaries; child tasks use the existing
   route pool. Enable `AXIOM_ROUTE_INNER_PARALLEL=1`.
3. Cooperative parent/child execution prevents a pool full of waiting parents
   from deadlocking. Parent buffers, width freeze and retirement ownership remain
   live until every child joins, including on exception.
4. Additional child scratch, task metadata and conservative map-replacement
   overlap are reserved within the original gate and the caller's byte allowance.
   Whole-domain callers offer spare capacity only after destination debt is held;
   partial-slice limits are unchanged.
5. Focused tests and a test-only governor correction: resample memory after the
   reclamation worker joins, rather than asserting on its earlier detachment
   snapshot. All original assertions are retained.

`include/trl_map.h` and `src/trl_map.cpp` are unchanged from the parent. No
adaptive-memory, scratch-striping/preallocation, packed-field, byte-classifier,
producer-preparation or other unproven experimental engine changes are included.
Defaults are unchanged; the reproduction launcher enables the measured options.

## Completed measurements

Both arms loaded 2,000,000,000 records with 16 foreground clients, no data cache,
608 MiB physical memtable pipeline, adaptive byte growth disabled, WAL enabled
with a 5 ms fsync policy, 8 flush workers, 4 compaction coordinators, 8 shared
range workers, and 24 shared route workers on this 32-hardware-thread machine.
Large external merges used 8 range partitions. Both initialized workload A with
2B operations but executed **load only**; there is no 2B workload throughput here.

| Metric | Existing HEAD + pacing/16 | This checkpoint |
| --- | ---: | ---: |
| Load seconds | 1127.28 | 1107.01 |
| Load inserts/s | 1,774,180 | 1,806,660 |
| Cleanup seconds | 7.58448 | 6.60892 |
| Load + cleanup seconds | 1134.86448 | 1113.61892 |
| Peak RSS, KiB | 3,637,316 | 3,744,960 |
| Peak RSS, GiB | 3.468815 | 3.571472 |
| User + system CPU seconds | 11,623.12 | 12,062.79 |
| Final physical routing bytes, excluding fences | 2,519,119,968 | 2,538,317,952 |
| Routing bits/key, excluding fences | 10.076479872 | 10.153271808 |
| Routing bits/key, including fences | 11.031537664 | 11.109655744 |
| Negative-probe query FPR | 0.064742 | 0.064417 |
| False candidates per negative probe | 0.066970 | 0.066623 |
| Maximum completed insert, seconds | 36.27234 | 29.4607913 |
| Process exit | 0 | 0 |

Observed improvement: **1.83% load throughput, 1.91% including cleanup**.
Peak RSS rose 105.121 MiB (2.96%); final routing BPE rose 0.76%. No allowance was
increased. Both final maps have exactly 2B physical routes, valid physical
accounting, no active migration and zero live route scratch/debt/map-transient
reservations. Each FPR check used one million negative probes; the measured FPR
is above the configured 5% target in both arms, not a newly demonstrated 5% bound.

This is one completed candidate compared with an existing completed baseline,
not a repeated statistical estimate. Pre/post sequential-write calibration was
3365.2/3365.7 MiB/s (baseline 3367.0/3371.3); mixed-write calibration was
3259.0/3258.3 (baseline 3258.3/3258.8). Random 4 KiB read calibration varied:
355.7/321.0 MiB/s versus 324.6/342.3. Do not infer equivalence for every I/O shape.

The earlier change from clean HEAD/96 clients to pacing/16 clients yielded
1.66171M/s -> 1.77418M/s, or 6.77% higher load throughput and 10.77% including
cleanup. That was a combined code-and-client-count intervention; it is not a
patch-only causal estimate. Do not add percentages across these comparisons.

## Validation and lifecycle

- Production build passed; checkpoint rebuild retained the measured binary hash.
- At checkpoint time, all 13 focused tests passed again with pacing and inner
  work enabled, in 8.47 seconds: pacing, WAL serialization/async sync, memtable
  budget, published sort, lazy widen, governor freeze, route pipeline, workload D
  visibility, bottom-epoch crash recovery, scan, scan limit and scan coverage.
- Earlier ASan/UBSan passed 1,050 coupled-sort and 288 partition cases. Route
  pipeline, governor freeze and workload D visibility each passed 20 repetitions.
- Corrected 100M load + 1M E gate: load 43.4548s, workload 22.5408s; 950,103 scans,
  47,989,991 returned items, zero scan/database/decode errors, EXIT 0. All 20
  external epochs stayed within their gates and 1,005 domains used inner work.
- The first gate caught zero activation: callers had offered only the serial
  workspace size. The allowance wiring was fixed before the corrected gate and
  the measured 2B run. Do not use the first frozen binary as the checkpoint.
- The completed 2B run recorded 337 external epochs, zero gate overruns,
  16,355 inner-parallel domains and 98,744 child tasks.
- Latest run started 2026-09-09 17:18:00 UTC, load began about 17:19:32,
  and tracked EXIT 0 was published at 17:39:36. No stop request applies.
  No benchmark is active at this checkpoint and no new control was launched.

Candidate artifacts:
`/mnt/nvme1/axiom-head-pace-inner-v2-2b.20260909T171800Z.5GAB1f`.
Baseline artifacts:
`/mnt/nvme1/axiom-head-pace16-2b.20260909T145754Z.IkwuJf`.
Corrected gate:
`/mnt/nvme1/axiom-head-pace-inner-v2-gate100m.20260909T171528Z.3PdXNI`.
Earlier test logs:
`/mnt/nvme1/axiom-head-pace-inner-tests.QVoRi377`.
Compact raw commands, status, timing, calibration and final engine summaries
are checked in under `bench/checkpoints/axiom-2b-pacing-inner-20260909/`.

## Build and reproduce

From this worktree, with the repository's build dependencies installed:

```sh
cmake -S third_party/YCSB-cpp -B build-ycsb \
  -DBIND_AXIOM=ON -DBIND_ROCKSDB=OFF -DBIND_SPLINTERDB=OFF \
  -DBUILD_TESTING=ON -DCMAKE_CXX_FLAGS=-DAXIOM_INSTRUMENT=0 \
  -DAXIOM_TRLMAP_SLOTS_PER_CHUNK_LOG2=10 \
  -DAXIOM_TRLMAP_MALLOC_ENTRIES=OFF -DAXIOM_USE_JEMALLOC=OFF
cmake --build build-ycsb --target ycsb -j 8
bash bench/run_axiom_2b_pacing_inner_checkpoint.sh --print-command
```

The print command does not launch anything. Omitting `--print-command` explicitly
launches a new tracked 2B load plus pre/post calibration. This is a reproduction
recipe, not an instruction to spend another control run. Optional overrides are
`AXIOM_CHECKPOINT_YCSB`, `AXIOM_CHECKPOINT_DB_ROOT` and
`AXIOM_CHECKPOINT_FIOCAL_FILE`; calibration must use a dedicated regular file,
never a database file or raw device. The existing tracked launcher handles
fresh output paths, concurrency/free-space checks, sampling and process status.

The measured run's copied launcher additionally contained Splinter/cgroup/raw
calibration options. Those were inactive for this uncapped Axiom run with a
regular calibration file at offset zero. They are not necessary engine changes
and are deliberately not imported from the mixed worktree into this checkpoint.

## Open work: remove the whole-producer barrier

Current large-compaction path:

```text
claim source + destination tiers
  -> parallel lexicographic merge / SST writes / hash-provenance production
  -> each partition durable and published; join ALL producer scratch writes
  -> bounded parallel hash-domain relocation / whole-source-domain retirement
  -> final join / metadata / reader quiescence / old file deletion
  -> release tier claims
```

The last large upper epoch still used 24 route tasks with zero inner domains:
its activity was 36.2456s and zero-active-routing time 28.5137s. Their difference
is 7.7319s of active routing, not proof the other 28.5s was disk-idle. Stage times
in the logs are worker-time sums. Late zero-progress samples still showed about
467-498 MiB/s reads, almost no writes and a queue near 1.4. The checkpoint has
not removed that phase dependency or the tier claims spanning it.

Important correction to older discussions: complete hash-domain closure is
required for the selected **bulk source clear**, not for every safe incremental
mutation. `RelocatePublishedHashBatchWidthFrozen` can retire exact contributor
provenance without deferring the whole source level. The existing
`test_trl_frontier_multiplicity.cpp` explicitly checks colliding source keys
processed in different batches: later keys keep their source routes.

The next candidate is a bounded, chunk-owned streaming pipeline: publish durable
output batches, group their records by hash/chunk, install replacements and
retire their exact source contributions while range workers continue writing.
Bound the aggregate of producer queues, workspace, duplicates and chunk-copy
overlap under the original cap; reserve enough space to finish retirement before
admitting insertion. Ownership must cover both source/destination geometry and
shared old parents during lazy widening. Keep output-before-source visibility,
recovery witnesses, lock ordering, RCU lifetime and final ID-release ordering.

The performance risk is repeated source/destination chunk repacking, not an
inherent need for unbounded duplicate RAM. Coalesce useful batches per shard
without waiting for a whole-fold population. Prove collision/reader/recovery and
aggregate-memory invariants, then test the candidate against the existing 2B
checkpoint including cleanup, RSS, BPE/FPR and write-stall intervals. No streaming
overlap implementation or performance result is included in this commit.
