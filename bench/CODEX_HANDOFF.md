# Axiom AWS Benchmark Handoff

Updated: 2026-08-19 UTC

## How to continue

Read this file completely before acting. Treat the measurements below as
completed evidence; do not rerun them unless a replicate is explicitly needed.

### Superseding update: pressure-balanced I/O scheduling

The AWS 200M counterbalanced K=8/K=16 matrix disproved the earlier local K=16
default: K=16 improved foreground throughput but regressed settled throughput
by 2.57%, increased cleanup by 225.6%, routing memory by 7.47%, and RSS by
4.60%. New databases are therefore restored to K=8 for L0 and deeper tiers.

The fixed compaction-read cap has been replaced by a queued, no-drop scheduler
covering every primary I/O class. It uses measured service work, continuous
flush/tier pressure, compaction read-to-write differential pressure, and online
productive-depth learning. There is no request rejection path and no
workload-facing per-class depth control. Design and invariants are in
`docs/io_pressure_scheduler.md`.

Local 100M validation tag
`local-axiom-pressure-pipeline-100m-20260819T224732Z-2` completed at 887,040
raw and 669,278.64 settled ops/s with 929,924 KiB maximum RSS. This is locally
neutral rather than a win versus the fixed-cap reference (916,618 raw,
673,868.98 settled). The local device wrote about 395 MB/s, matching its
measured mixed-I/O write ceiling. The next required experiment is an AWS run
with per-second device/CPU capture; do not infer the AWS result from the local
disk.

The shutdown/governor fix and max-four-immutable fusion A/B matrix described
below are complete. Fusion is a consistent foreground-throughput regression
and neutral end to end on the local device; keep it experimental rather than
using it as the performance default. The older SplinterDB next-step text at the
end is retained only as historical context and is explicitly superseded.

The current measured improvement is a wider L0 fanout: 16 L0 runs with the
deeper-tier cap retained at 8. Two independent local 100M runs improved mean
fully-settled throughput by 20.2% over the clean K=8 reference by avoiding an
otherwise unnecessary final full-dataset compaction. This is now the default
layout for new databases. The older `axiom.k` property remains a uniform-K
compatibility control; new callers can use `axiom.k_l0` and
`axiom.k_general` independently. Existing databases retain their persisted
layout and cannot be silently reopened under a different K.

Both earlier flush-fusion mechanisms remain experimental and default-off.
`fused_l0_promotion` merges memory directly into tier 1;
`coalesced_l0_flush` writes consecutive completed sets as one L0 run. See
`docs/fused_l0_promotion.md`, `docs/coalesced_l0_flush.md`, and the results
below. Neither is part of the current performance default.

When giving the user a remote command, provide the complete copy/paste-ready
command block. Do not provide narration in place of commands. Never put `exit`
in an interactive shell block. After `sudo perf`, restore ownership of the
exact output files so that rsync can read them. Do not hot-patch source code in
shell commands; make principled repository edits, test them, and commit only
when requested.

## Repository state

- Local repository: `/root/axiom-cpp`
- Branch: `trl-dev`
- Dynamic memtable budget implementation commit:
  `426c1a6 Dynamically budget memtable generations`
- Focused tests passed when that change was made:
  `database_nowal_rotation`, `flush_pipeline`, and `memtable_budget`.
- The dynamic allocator grants a preferred large generation when space is
  available, shrinks later concurrent generations to an aligned minimum, and
  accounts for live reservations against the pipeline budget.

## 2026-08-19 current state: wider L0 fanout

Phase-separated I/O accounting showed that the local K=8 load was not limited
by a foreground serialization point. It performed another full-dataset
compaction after the YCSB foreground interval:

- Reference tag: `axiom-cleanup-attribution-20260819T201642Z-2`
- 100M inserts: 916,618 raw ops/s, 39.2998 s cleanup, 673,868.98 settled
  ops/s, 952,380 KiB maximum RSS.
- Total compaction I/O across foreground and cleanup: 31.80 GB read and
  31.52 GB written.

Setting L0 K to 16 keeps this 100M database in L0/L1/L2 instead of creating
the stable-bottom run at this boundary. Two clean runs completed:

| tag | raw ops/s | cleanup s | settled ops/s | max RSS KiB |
|---|---:|---:|---:|---:|
| `axiom-lsmk16-widefix-20260819T203709Z-2` | 987,952 | 20.1572 | 823,877.96 | 1,002,992 |
| `axiom-lsmk16-confirm-20260819T204750Z-2` | 856,103 | 8.72356 | 796,612.42 | 981,608 |

The K=16 mean is 922,028 raw and 810,245 settled ops/s. Relative to the clean
K=8 reference, mean settled throughput improved 20.2% and mean total elapsed
time fell 16.8%. Raw throughput varied in both directions, which is why the
settled result and phase I/O are the evidence: mean total compaction traffic
fell to 19.71 GB read and 19.46 GB written, about 38% less in each direction.

The cost is explicit and small at this scale. Mean final routing memory was
120,668,376 bytes versus 114,094,304 at K=8 (+5.76%); mean maximum RSS was
992,300 KiB (+4.19%). The one-million absent-key probe produced exactly the
same query FPR in all three runs: 0.045317, with 0.046402 mean false candidates.

The confirmation database was closed, reopened, and served 1,000,000 existing-
key reads with no errors or fallback passes. Those reads used 1.012087 bucket
probes per query: 12,087 extra false-candidate probes, or 1.2087% of successful
queries. Restart replay preserved all 100,000,000 routes.

The previous exact-retirement implementation stored source-consumption state
in an 8-bit mask. A 16-run merge therefore aborted rather than being allowed to
leave routes pointing at deleted runs. The mask is now 64 bits, all retirement
loops cover the complete source vector, and `test_trl_wide_retirement` inserts
and retires 16 distinct source values. The structure retains a loud 64-source
bound rather than silently truncating provenance.

The load gate now records and checks `lsm_k_l0` and `lsm_k_general` and defaults
to 16/8. The YCSB adapter accepts the two independent properties while keeping
legacy `axiom.k` behavior. `DatabaseConfig` and the native benchmark defaults
also use 16/8 for newly created databases.

An independent parallel positional compaction-output writer was tested and
rejected. Tag `axiom-compaction-pwrite2-20260819T202449Z-2` reached 674,811.64
settled ops/s, only +0.14% over the adjacent reference, with higher device
queueing. Its implementation was removed. The foreground/cleanup I/O and CPU
diagnostics used to identify the real rewrite remain.

## 2026-08-19 current state: coalesced L0 flush

The first 100M A/B attempt exposed a trigger defect before any treatment claim
was made. The off arm completed at 676,498 raw / 578,213 settled ops/s. The
nominal on arm completed at 659,163 raw / 558,255 settled ops/s, but emitted
`flushes=0 input_sets=0 max_batch=0`: eight flush workers had each claimed a
singleton before a second set entered the queue. Those numbers are two control
samples, not a co-flush comparison. The implementation now uses a separate
completed-set rendezvous so worker count cannot erase the policy. Do not report
the interrupted pair as co-flush performance evidence.

The corrected rendezvous activated in the production eight-worker geometry.
Its 5M smoke emitted `flushes=6 input_sets=12 max_batch=2`. The adjacent local
100M samples were 726,587 raw / 609,659 settled ops/s with ordinary flush and
583,558 raw / 554,172 settled with co-flush: -19.7% raw and -9.1% settled.
Co-flush did accomplish its local work reduction: physical flushes fell
111 -> 55, flush wall time 283.29 -> 191.51 seconds, and cleanup
26.396 -> 9.087 seconds. But paired-set residence made memory release too
coarse for the 637,534,208-byte pipeline: reservation wait rose
22.64 -> 49.39 seconds, rotation allocation 22.97 -> 49.97 seconds, and
aggregate active-set-lock wait 392.85 -> 794.08 writer-seconds.

The follow-up profile is
`axiom-constraint-profile-20260819T191422Z-318656`: 100M inserts, 16 writers,
adaptive 32-to-16 shards, co-flush on, 35 seconds sampled after 10M operations.
It completed at 646,441 raw / 602,239 settled ops/s. The exact causal chain was
51.48 seconds of budget-reservation wait inside 54.25 seconds of rotation,
expanding to 819.34 aggregate writer-seconds on the serialized active-set
transition. CPU averaged 263%; device utilization averaged 63%. The remaining
writer-side lock sample was `Database::Put -> Memtable::Put` at 6.42%, not the
dominant loss. This local ext4 host separately spent 70.34 seconds in 9,194 WAL
fsyncs (7.65 ms/fsync), while the transferred AWS/XFS profile spent 4.93
seconds in 9,005 (0.55 ms/fsync). Consequently both fusion mechanisms are now
default-off. Preserve co-flush for a profiled AWS run; do not claim a local
throughput win from its cleanup improvement.

The focused test currently covers multi-set deduplication, durable `.l0gen`
span replay, append-after-reopen slot allocation, WAL-backed reopen, and
span-aware L0 promotion. It also exposed and fixed a pre-existing restart bug:
the operation-sequence clock was reset to zero after all old WALs had been
retired, allowing post-reopen overwrites to sort older than durable runs. The
constructor now recovers the clock from durable run markers plus surviving WAL
metadata.

A tiny overwrite-heavy test also reproduced a stale `Get` while an ordinary
compaction transition was still in flight with co-flush explicitly disabled.
That is an existing transition-read defect, not a co-flush span defect; the
co-flush promotion/reopen test validates after the storage drain. Keep this
separate issue visible rather than attributing it to co-flush.

## 2026-08-19 prior state: fused L0 promotion

### Shutdown/governor stall root cause and fix

The max-four-immutable local fusion A/B was interrupted after the feature-off
arm completed its 100M foreground interval but never reached the routing
governor gate. This was not a slow governor and the `stable=297` diagnostic was
not a 297/300 countdown. The final routing state required L5 to change from
`bsp=26/lookahead=5` to `25/6`. The governor correctly deferred that narrowing
while its `level_load_compaction_ok` callback reported outstanding storage
work.

The preserved 11 GiB database proved what that work was: physical run IDs
`0..7` filled tier 0 at K=8 and IDs `8..15` filled tier 1 at K=8. Both tiers
were immediately actionable. `ForceFlush()` waited only for the flush queue and
in-flight flush writers. `Database::Shutdown()` then set `shutdown_flag_`, so
the compaction workers could exit before the final flush-created cascade had
drained. `CompactionQuiescent()` consequently stayed false forever, leaving the
governor's compaction-headroom condition impossible to satisfy.

The fix waits for `CompactionQuiescent()` after `ForceFlush()` and before
setting `shutdown_flag_`, while all compaction workers remain alive. The YCSB
cleanup gate no longer imposes a hard-coded governor cutoff; it waits for five
consecutive settled observations and prints progress every ten seconds. The
load gate preserves those progress lines.

Validation completed locally:

- `database_nowal_rotation`, `flush_pipeline`, and `fused_l0_promotion` passed.
- Reopening the exact stranded 100M database with zero new writes caused the
  pending tier-0 and tier-1 merges to complete.
- Cleanup completed in 9.46 seconds, the governor reported
  `state=settled waited_ms=400`, L5 was `25/6`,
  `K_FIELD_DRIFT_LEVELS=0`, and the process exited 0.
- The fused-promotion test now asserts that both ordinary and reopened shutdown
  return only when no actionable compaction cascade remains.

The interrupted directories
`local-axiom-fusion-max4-confirm-100m-20260819T164157Z-2` and
`local-axiom-fusion-max4-notimeout-100m-20260819T164715Z-2` are diagnostic
artifacts, not completed performance samples. Do not include them in an A/B
table.

Post-fix max-four-immutable confirmation suite:
`local-axiom-fusion-max4-postfix-100m-20260819T171127Z-2`. It used the
AWS-matched 382,730,240-byte preferred set, 637,534,208-byte pipeline budget,
adaptive 32-to-16 shards, 16 writers, WAL, and counterbalanced order
off/on, on/off, off/on. All six 100M gates completed, every governor settled,
and no shutdown stall recurred.

| fusion | raw ops/s, mean +/- sample SD | settled ops/s, mean +/- sample SD | cleanup s, mean +/- sample SD | RSS KiB, mean +/- sample SD |
|---|---:|---:|---:|---:|
| off | 698,152 +/- 8,186 | 600,686 +/- 23,242 | 23.391 +/- 7.541 | 932,753 +/- 28,957 |
| on | 643,016 +/- 9,727 | 598,715 +/- 29,489 | 11.762 +/- 6.333 | 911,640 +/- 28,451 |

Per-repetition settled results were off
583,860/590,992/627,205 and on 564,979/619,586/611,579 ops/s. Paired fusion
deltas were -9.10%/-7.68%/-6.90% raw and
-3.23%/+4.84%/-2.49% settled. Thus fusion consistently moves work from
cleanup into foreground: mean cleanup falls 49.7%, but raw throughput falls
7.90% and mean settled throughput is effectively unchanged (-0.33%). It is not
a throughput improvement on this device. Fusion used 11, 11, and 13
promotions; only repetition 1 contained 4-disk+4-memory promotions, so the
foreground penalty is not explained solely by consuming every immutable slot.

Relative to the earlier adaptive one-immutable-set matrix, max-four fusion-off
improved raw throughput by 10.1% but settled throughput by only 0.5%; max-four
fusion-on improved raw by 8.8% and settled by 6.9%. The max-four comparison is
the relevant fusion decision: on versus off is neutral end-to-end and worse
during foreground service. Keep the implementation available for research,
but do not enable it as the performance default without a different policy
that removes its foreground merge pauses.

Current fused-promotion implementation:

- `84363e5 Fuse sealed memtables into L0 promotion`
- `384e9dc Propagate fused L0 demand downstream`
- Its parent, `b7897ef Adapt memtable shards at generation boundaries`, is the
  adaptive-shard implementation that produced the latest AWS result.

The new promotion path preserves an exact size-tiered generation while merging
a bounded sealed `MemtableSet` tail directly with existing L0 disk runs into
one tier-1 output. Memory records create output TRL witnesses but are excluded
from source-route retirement because no L0 route exists for them. Disk and
memory inputs are ordered by operation-sequence frontier, so concurrent
out-of-order flush completion cannot resurrect an older value. Output metadata
and TRL witnesses publish before memory-reader retirement and WAL unlink.
Failure requeues the claimed sets with their WALs intact; `ForceFlush` disables
tail holding so a partial generation cannot hang shutdown.

The follow-up commit makes disk-plus-memory L0 completeness the single demand
predicate used by L0 scheduling, tier-1 downstream draining, and cleanup
quiescence. A first local 100M attempt exposed the mismatch at exactly
16,515,072 accepted writes: four fused outputs filled tier 1, but tier 1 looked
only at six physical L0 runs and ignored the two held memory slots, so neither
side could advance. The fixed run crossed that boundary immediately and
completed. The focused test now requires at least five promotions and passed
with seven, including under ASan+UBSan.

Controls and evidence:

- YCSB property: `axiom.fused_l0_promotion` (default `false`)
- Load-gate environment: `AXIOM_FUSED_L0_PROMOTION=true|false`
- Config record: `fused_l0_promotion=0|1`
- Cleanup counter: `[axiom-fused-l0] promotions=N`
- Design and recovery contract: `docs/fused_l0_promotion.md`
- Focused newest-wins + WAL/TRL reopen test:
  `tests/test_fused_l0_promotion.cpp`

Local final validation on the 8-vCPU development machine:

- Six Axiom CTest targets passed.
- The fused test passed under ASan+UBSan.
- Tag: `local-axiom-fused-final-10m-20260819T073841Z-2`
- 10M WAL-enabled inserts: 9.68406 s foreground, 4.66166 s cleanup,
  697,072.02 settled ops/s on the local virtual disk.
- Three promotions ran; each was 6 disk runs + 2 memory sets at `K=8`.
- Final physical routes: exactly 10,000,000; duplicate routes: 0.
- Final routing memory: 12,333,344 bytes, 9.8667 physical-route bpe.
- `K_FIELD_DRIFT_LEVELS=0`.
- Reopen gate served 1M existing-key reads with no failure.

Local 100M fixed run (correctness/scale evidence, not an AWS performance
baseline):

- Tag: `local-axiom-fused-final-100m-fixed-20260819T075354Z-2`
- 100M WAL-enabled inserts: 209.961 s foreground, 4.94379 s cleanup,
  476,279 raw ops/s, and 465,322.34 settled ops/s.
- The gate completed with no failures; 31 fused promotions ran with naturally
  varying splits from 4+4 through 7+1.
- Final physical routes: exactly 100,000,000; duplicate routes: 0; routing
  memory: 102,367,952 bytes (8.1894 physical-route bpe).
- `K_FIELD_DRIFT_LEVELS=0`; the 1M-operation reopen/read gate completed.
- The poor foreground rate is local-device/deep-compaction behavior, not
  cleanup debt: cleanup was only 2.3% of total runtime, while individual deep
  merges took 24.28 and 27.58 seconds and produced visible admission pauses.

Budget-matched local 100M confirmation matrix on the same `/dev/vda2`
filesystem, using the historical geometry of a 384 MiB preferred set, 512 MiB
pipeline, one immutable set, 16 writers, WAL, and otherwise identical
current-code settings. The original measurements were retained as repetition
1 and every arm received two additional 100M repetitions. Repetitions 2 and 3
used counterbalanced orders (`adaptive off`, `adaptive on`, `fixed off`,
`fixed on`; then `fixed off`, `adaptive off`, `fixed on`, `adaptive on`).
The confirmation suite is
`local-axiom-budgetmatch-confirm-100m-20260819T115702Z-2`.
Values are mean +/- sample SD across `n=3`; brackets show the observed range:

| shards | fused | raw ops/s | settled ops/s | cleanup s | max RSS KiB |
|---|---:|---:|---:|---:|---:|
| fixed 8 | off | 624,655 +/- 39,028 [582,320, 659,202] | 607,013 +/- 35,833 [568,005, 638,467] | 4.618 | 799,735 +/- 13,088 |
| fixed 8 | on | 598,048 +/- 37,227 [561,152, 635,598] | 583,425 +/- 35,338 [548,352, 619,022] | 4.178 | 754,555 +/- 10,690 |
| adaptive 32->16 | off | 634,048 +/- 71,127 [576,833, 713,683] | 597,496 +/- 65,424 [544,832, 670,734] | 9.664 | 794,035 +/- 11,046 |
| adaptive 32->16 | on | 591,224 +/- 56,235 [534,175, 646,608] | 559,884 +/- 49,031 [510,393, 608,442] | 9.356 | 759,092 +/- 5,408 |

All 12 gates completed with no failures. Every adaptive run observed 16
writers and shrank exactly once from 32 to 16 shards; every fusion-enabled run
performed seven fused promotions.

Paired raw-throughput effects by repetition expose which results are stable:

| contrast | rep 1 | rep 2 | rep 3 | conclusion |
|---|---:|---:|---:|---|
| fixed fusion on vs off | -3.64% | -3.58% | -5.54% | consistent regression |
| adaptive fusion on vs off | -16.93% | -12.66% | +12.10% | sign-changing/inconclusive |
| adaptive vs fixed, fusion off | +22.56% | -7.22% | -8.79% | rep-1 win did not reproduce |
| adaptive vs fixed, fusion on | +5.66% | -15.96% | +8.24% | sign-changing/inconclusive |

The fixed-shard fusion penalty averages 26,607 raw ops/s; the paired `n=3`
95% t interval is -45,020 to -8,194 ops/s. The settled penalty is similarly
consistent in all three pairs (-3.46%, -3.05%, and -5.15%). Treat this as
strong directional evidence but not a high-powered estimate: `n=3` still
gives a wide interval.

The earlier claim that adaptive/fusion-off beat the historical
`route-debt-levels-100m-v2` result was an `n=1` artifact and is withdrawn. Its
three-run mean is 634,048 raw and 597,496 settled, versus the historical
single run's 648,783 raw and 622,009.46 settled; the historical result is also
only `n=1`, so this is context, not an inferential comparison. Adaptive/off
also has an 11.2% raw-throughput CV, versus 6.25% for fixed/off. Its aggregate
WAL-ring wait rose from 717 seconds in rep 1 to 996 and 1,115 seconds in reps 2
and 3 while process CPU utilization fell from 263% to 237% and 232%, so the
current adaptive lease/mapping path is not yet a repeatable performance win.

Fusion is counterproductive with `max_immutable_sets=1`: it holds the only
immutable slot for the entire fused tier-1 merge, preventing the next rotation.
The next policy correction should require at least one spare immutable slot;
equivalently, the missing memory tail must be strictly smaller than the
immutable-set bound. This excludes fusion entirely at a bound of one and also
excludes the already-rejected 4+4 tail when the bound is four while retaining
opportunistic 5+3, 6+2, and 7+1 fusion. After that correction, confirmation
must again use multiple repetitions; do not promote a single AWS run as a
performance result.

An attempted policy that proactively reserved four memory slots (4 disk + 4
memory) was rejected and is not in the commit: it reduced local foreground
throughput from 1.219M to 0.782M ops/s by idling flush capacity. The committed
policy is opportunistic and does not manufacture a larger memory tail.

The feature-off 10M arm is not a settled baseline: shutdown canceled an
ordinary disk-only compaction, set `routing_requires_reopen=1`, and the gate
correctly failed its governor/final-K checks. Do not use its short cleanup time
as a comparison.

Do not spend AWS time on the current fusion policy as a presumed optimization.
The next storage-pipeline change should target the measured foreground pauses
or use the feature-off path; any revised fusion policy must first beat the
feature-off max-four baseline in a replicated local A/B before promotion to an
AWS test.

## AWS storage baseline

On `ubuntu@ip-172-31-43-77`, `/mnt/nvme1` measured approximately:

- Sequential write: 3,213 MiB/s
- Sequential read: 4,070 MiB/s
- Simultaneous read and write: 4,093 MiB/s read plus 3,213 MiB/s write

The device was effectively fully utilized by fio, but database load tests use
far less bandwidth and are not simple sequential-I/O-bound workloads.

## RocksDB AWS baseline

100M records, 16 YCSB clients, `meta_direct_nocache` preset:

- Foreground: 99.0922 s, about 1.009M raw ops/s
- WaitForCompact cleanup: 18.6184 s
- Settled throughput: 849,541.16 ops/s
- Maximum RSS: 997,500 KiB
- Database size: 11 GiB

## Recommended memory-matched Axiom result

Configuration:

- `AXIOM_MEMTABLE_SHARDS=32`
- `AXIOM_MEMTABLE_SET_BYTES=382730240`
- `AXIOM_MEMTABLE_PIPELINE_BUDGET_BYTES=637534208`
- `AXIOM_MAX_IMMUTABLE_MEMTABLE_SETS=4`
- delayed-write rate 0
- flush slowdown threshold 2 sets
- flush stop threshold 4 sets
- automatic flush-sort threads
- pace compensation enabled
- WAL enabled, 5 ms fsync period

Dynamic 608 MiB replicate 1:

- Tag: `aws-axiom-dynmem608-20260818T191853Z-131739`
- Foreground: 43.059 s
- Cleanup: 17.7073 s
- Settled: 1,645,648.99 ops/s
- RSS: 923,420 KiB

Dynamic 608 MiB replicate 2:

- Tag: `aws-axiom-dynmem608-v2-20260818T192103Z-131739`
- Foreground: 44.3191 s
- Cleanup: 10.7469 s
- Settled: 1,816,002.62 ops/s
- RSS: 957,972 KiB
- A 1M-operation reopen/read gate completed with no read failures and
  `K_FIELD_DRIFT_LEVELS=0`.

Across the two 608 MiB runs:

- Mean settled throughput: approximately 1.731M ops/s
- Mean RSS: 940,696 KiB
- Worst observed RSS: 957,972 KiB
- Approximately 2.04x RocksDB's settled throughput
- Mean RSS was 5.7% below RocksDB; worst observed RSS was 4.0% below RocksDB

The 640 MiB dynamic configuration was faster in one replicate but reached
1,028,168 KiB in another, so it did not reliably stay below the RocksDB RSS
baseline.

## SplinterDB AWS evidence

Original arm:

- 8 YCSB clients
- direct I/O and log enabled
- 1,024 MiB cache and 1,024 MiB checkpoint interval
- 24 MiB memtable
- fanout 8, I/O queue depth 256
- no explicit background workers (`memtable_bg=0`, `normal_bg=0`)
- Runtime: 437.026 s
- Throughput: 228,819 ops/s
- Cleanup: 0.380724 s
- CPU: 128%
- RSS: 1,168,284 KiB
- Database size: 37 GiB

16-client/background-worker arm:

- Tag prefix: `aws-splinter-load-100m-t16-bg2-4`
- 16 clients, `memtable_bg=2`, `normal_bg=4`, `queue_scale=100`
- Runtime: 426.761 s
- Throughput: 234,323 ops/s
- Cleanup: 0.294166 s
- CPU: 180%
- RSS: 1,193,332 KiB
- Database size: 40 GiB

Background-only arm:

- Tag:
  `aws-splinter-load-100m-t16-bg2-4-bgonly-20260818T194900Z-131739`
- Same 16 clients and background workers
- `queue_scale=18446744073709551615`
- Runtime: 429.061 s
- Throughput: 233,067 ops/s
- Cleanup: 1.6356 s
- CPU: 189%
- RSS: 1,176,376 KiB
- Database size: 41 GiB

Conclusion: moving queued maintenance exclusively to background workers did
not improve throughput. It was 0.5% slower than the `queue_scale=100` arm and
used slightly more CPU. Foreground participation in queued background work is
therefore not the primary bottleneck.

Both 16-client arms show a sharp throughput increase at roughly 70--75M
inserted records. This looks like a discrete tree/compaction topology phase,
so the 100M endpoint is somewhat phase-boundary-sensitive.

SplinterDB is not resource-comparable in the favorable direction: it uses more
RSS than the selected Axiom configuration, much less CPU parallelism, produces
37--41 GiB versus RocksDB's 11 GiB, and achieves only about 233K ops/s. Its
cleanup only closes the database and does not impose a RocksDB-like explicit
full compaction-settling boundary.

## Historical Splinter experiment (superseded)

The proposed arm below was the next action on 2026-08-18. It has since been
superseded by the fused-L0 AWS experiment above.

Run one controlled SplinterDB arm that changes only:

- `splinterdb.memtable_mb=48` instead of 24

Keep:

- 100M records and operations
- 16 YCSB clients
- `memtable_bg=2`
- `normal_bg=4`
- `queue_scale=18446744073709551615`
- direct I/O and log enabled
- 1,024 MiB cache/checkpoint
- 64 GiB disk, 4 KiB pages, 128 KiB extents
- fanout 8, I/O queue depth 256, filter hash bits 26
- HDR histogram measurement

Use a fresh timestamped target and capture the full log, `/usr/bin/time -v`,
exit code, throughput, cleanup time, RSS, CPU, and database size. Expected
runtime is about seven minutes. Compare against 233,067--234,323 ops/s and
watch whether the sharp acceleration boundary moves. If 48 MiB does not help,
do not blindly raise concurrency again; profile the shared tree/rotation and
task-queue paths or run a carefully bounded 64 MiB arm.
