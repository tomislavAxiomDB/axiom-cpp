# Transaction read reuse and strict insertion

The subsequent [read-cache correction](relational_read_cache.md) removes admission on writes that have not been read. The measurements below describe the initial implementation, including its per-insert bookkeeping.

Status: implemented; correctness and representative run PASS on 2026-10-29. The measured result improves CPU and aggregate throughput, with the resource and tail-latency caveats below. It is not a blanket regression-free result. Evidence: `/mnt/ebs-archive/axiom-relational-read-reuse.20261029`. This is a continuation of [the remaining-cost investigation](relational_remaining_costs.md), against the accepted compact-format baseline.

## Removed work

Point and batch relational reads now retain a transaction-owned observation: presence plus the non-primary fields needed to maintain indexes and foreign keys. Primary fields come from the checked mutation key. An ensuing Update, Upsert or Delete can use that observation instead of reading and decoding the same primary row again. Successful private writes refresh the observation, including deletion and reinsertion.

Native `Transaction::Insert` combines key encoding, family validation, pessimistic ownership, snapshot/private-write duplicate lookup and write staging. The lookup still uses the existing memtables and TRLMap; there is no new global filter, cache budget or approximate correctness decision. Successful inserts normally rely on the written key's existing commit conflict validation.

Primary-key foreign-key checks also reuse a parent observation. A prior ordinary read is upgraded to a conflict dependency without fetching the value. Parent checks through unique secondary indexes retain their existing lookup path.

## Correctness and memory

An observation is valid only in its owning transaction's fixed snapshot and private-write view. No global lifetime or invalidation mechanism is introduced. Rollback to a savepoint clears observations, so restored writes cannot be confused with later versions. Inserts and cached mutations made under a savepoint retain a read dependency even if rollback subsequently removes their write. A no-op Delete of a known-missing key also keeps its existing conflict semantics.

The observation stores no unindexed application payload and does not accumulate streamed cursor rows. Space grows with distinct primary keys observed by point reads or writes, plus their required before-image fields. This is transaction bookkeeping, not a bounded database-wide cache. Explicit Get requests that need a full row still use the native read path; the eliminated reads are the automatic reads inside subsequent mutations and eligible primary-parent checks.

There are no changes to storage encoding, checksums, WAL publication/acknowledgement, native commit validation, routing precision, background concurrency, or engine memory configuration. Batch insertion and projection-only decoding are separate remaining opportunities.

## Qualification

Focused tests assert actual native Get counters rather than API-call disappearance. They cover large payloads, heterogeneous batch reads, composite and arbitrary byte-string primary keys, unique/covering index before-images, parent restrictions, concurrent parent deletion, same-transaction delete/reinsert, failed statements, nested rollback, retained rollback dependencies, pessimistic ownership and serializable mode, empty values, TTL snapshot/commit time, pending merges and range tombstones. Existing legacy-format, recovery and model tests remain enabled.

The boundary-count diagnostic counts the absence checks inside fused Insert and records those calls separately from Put. It compares identical business operations and complete table contents against the hand-managed adapter using the same native core. These fixture counters do not establish throughput. The completed comparison used the unchanged 999,561,142-entry representative load, 96 mixed callers, 600-second warmup and 1,800-second measurement, and includes shutdown, validation, reopen, memory, CPU, I/O and routing costs.

## Final measured result

Same validated configuration: 999,561,142 initial entries; 1,922 warehouses;
16 loaders; 96 mixed callers; 600-second warmup and 1,800-second measurement;
45/43/4/4/4 mix; 128-byte application payload setting; 608 MiB pipeline,
32 adaptive shards, 64 KiB cache floor plus existing sharing; eight flush and
four compaction workers; two merge partitions; K=8; rolling bottom ON;
target FPR 5%; glibc arenas 16; raw `/dev/nvme2n1`. Load uses WAL-on nonsync
transactions plus Flush, and mixed transactions use synchronous WAL.
All 60 shared compiler units match the established standalone benchmark profile.

| Metric | Compact baseline | Read reuse / fused insert | Change |
|---|---:|---:|---:|
| Commits/s | 51,318.01 | 54,919.97 | +7.02% |
| CPU microseconds/commit | 471.09 | 427.57 | -9.24% |
| Mean committed latency, ms | 1.867 | 1.745 | -6.55% |
| p95 upper bound, ms | 5.112 | 4.981 | -2.56% |
| p99 upper bound, ms | 8.913 | 8.651 | -2.94% |
| p99.9 upper bound, ms | 18.350 | 18.350 | +0.00% |
| Maximum latency, ms | 200.128 | 199.374 | -0.38% |
| Load seconds | 646.29 | 654.11 | +1.21% |
| Whole-process peak RSS, GiB | 4.766 | 4.921 | +3.26% |
| Device read bytes/commit | 31,106.81 | 31,099.64 | -0.02% |
| Device write bytes/commit | 16,358.71 | 16,136.65 | -1.36% |
| Mixed-end routing bytes, excluding fences | 2,143,470,624 | 2,238,031,808 | +4.41% |
| Mixed-end routing bits/entry, excluding fences | 9.1481 | 9.2198 | +0.78% |
| False candidates/commit, warmup + measurement | 0.269027 | 0.260057 | -3.33% |

98,856,335 measured commits completed in 1,800.007 seconds, versus 92,372,694
previously. Average process CPU use fell from 24.18 to 23.48 cores. Mean latency
improved for NewOrder (8.82%), Payment (6.39%), Delivery (5.37%), and OrderStatus
(2.28%). StockLevel mean latency was essentially flat (+0.14%), but its p95
was one histogram bin higher (+2.44%) and its p99.9 increased from 30.933 to
34.603 ms (+11.86%). Payment p99.9 increased one bin, 11.272 to 11.534 ms.
These adverse tails are retained; aggregate p99.9 stayed at 18.350 ms.

This is one independent representative run against the retained accepted
control, not a confidence interval or an isolated causal measurement of every
metric. Device read bytes/commit were effectively unchanged, as expected when
removing repeated CPU/bookkeeping work whose reads were often already cached.
The hand-managed baseline remains faster at 62,494.75/s: the throughput gap
narrows from 17.88% to 12.12%, and is not eliminated.

## Memory, storage and lifecycle limits

Peak RSS, including reopen, rose from 4.766 to 4.921 GiB (+3.26%). Mixed-end
physical route population rose from 1,874,462,803 to 1,941,925,564 (+3.60%);
routing bytes rose 4.41% and bits/entry rose 0.78%. The larger final population
and tree geometry confound attribution of peak memory to transaction metadata.
The fixed resource settings were preserved; this is not a claim that every
memory measurement improved. The recorded route-candidate count is not an
independently measured absent-query FPR.

Final allocated space for the new namespace was **375.865 GiB versus
288.803 GiB (+30.15%)**. The increase is in SST data and associated routing
files, not WAL: each namespace retained only 1,300 logical WAL bytes in 2 MiB
of allocated extents. SST logical bytes were 382,095,446,016 versus
293,476,913,152. The candidate has seven `.rmeta` files and SST data under eight
bucket prefixes, versus three of each in the control. The two fixed-duration
runs finish with different write counts, versions and compaction geometry.
No stored row codec, application shape, compaction policy or native scan code
changed. This is an observed larger final footprint, not a same-state storage
comparison or proof that the entire increase is harmless. No storage-space
improvement or blanket no-regression claim is made. Breakdown:
`storage-breakdown.json` in the evidence root.

Reopen took 67.516 versus 64.276 seconds. Initial close was 0.747 versus 0.774
seconds; final close was 0.656 versus 9.009 seconds. The complete native process
lasted 3,181.001 versus 3,170.001 seconds while doing 7.02% more measured commits.
Both runs report zero obsolete-file bytes, zero reclamation errors and zero
active snapshots at the recorded mixed/final checkpoints. Those counters alone
do not prove identical physical-version reclamation states. All 40,268 prior
raw-pool nodes remained unchanged, and owner/mode returned to root:disk 0660.

## Deterministic work reduction and correctness evidence

The 1,000-operation paired fixture still matches all outcomes and all nine
initial/final tables, using the same native core for both adapters. Actual
point-read checks fell from 17,037 to 12,664 (-25.67%), including 3,688 absence
checks inside fused Insert. Foreground allocations fell from 275,288 to
224,609 (-18.41%); requested allocation bytes fell from 32,630,830 to
30,664,335 (-6.03%). Total logical puts remain 8,529, deletes 47 and iterator
creations 120. Logical key/value write bytes match exactly for every operation
type in the paired trace (`logical-write-parity.json`). GetForUpdate API-call reduction alone is not used as evidence
that all duplicate checks disappeared. Read-only StockLevel and OrderStatus
incur small observation-bookkeeping costs; their fixture allocation counts
did not improve.

ASan/UBSan and release relational variants (WAL on/off, routing streaming
on/off), native transaction/scan/checksum gates, the same benchmark library's
four relational variants, legacy-format compatibility, crash/restart tests,
1,000 deterministic plus 2,000 concurrent business attempts per engine, and
1,262 semantic commands per engine against PostgreSQL/SQLite all pass. The
representative initial, updated and reopened validations pass. Focused tests enforce
the savepoint dependency invariant for both native insertion and
mutations based on cached ordinary reads.

## Evidence and remaining scope

Evidence root: `/mnt/ebs-archive/axiom-relational-read-reuse.20261029`.
`comparison-analysis.json` contains the metrics, retained controls, phase
scopes and input hashes; `fixture-analysis.json` contains boundary/allocation
counts; `source-manifest.json` and `seal.json` identify the measured source,
binary, profiles and gates. `analyze_read_reuse.py` reproduces the aggregate
comparison. `qualification-final-status.json` records the successful gated
build/test sequence. The first controller intentionally refused performance
compilation until the reviewed savepoint dependency fix was qualified; that
refusal was not a representative benchmark failure.

Run unit: `axiom-ycsb-eval-relational-read-reuse-r1-20261029.service`, invocation
`7b99c900741d42f38dba224276736463`; controller 459309/start ticks 366129534,
native 459325/start ticks 366130106. Started 05:14:53 UTC and finished
06:08:06 UTC; inactive/dead, successful exit. No benchmark remains active.
No commit or push was made.

The delivered scope is transaction read reuse and fused strict insertion.
Batch insertion, projection-only decoding, remaining hand-managed baseline
costs, and attribution of the unequal final storage/tail states remain open
in the broader performance/product work. Before another representative run,
apply the existing raw-pool headroom guard: only about 442 GB remains, below
the unchanged 804.5 GB minimum. Do not lower the guard or silently change the
benchmark profile.

## Load-time follow-up (2026-10-29)

The 7.814-second load increase is not established as a CPU regression or as
noise. Archived one-second samples spanning native startup, load, flush and
initial validation show total CPU falling from 10,360.20 to 10,097.96 seconds
(-2.53%), device reads increasing 1.30%, and writes increasing only 0.11%.
This sampling scope is slightly broader than the driver's load-only timer.

Interpolating the five-second progress samples, 750 million entries took
445.877 seconds before and 445.507 seconds after. At 900 million it was
541.703 versus 548.568 seconds. Thus most of the final deficit appeared late,
rather than as a uniform per-row slowdown. In the approximate 440–550-second
native-process window, CPU utilization was 15.18 versus 13.75 cores and the
NVMe busy fraction was 90.65% versus 94.63%, with slightly lower transferred
bytes/s. These aggregate observations support I/O/maintenance timing as a
hypothesis; they do not identify an exact critical-path wait or prove ordinary
machine noise from one pair.

Code review also confirms new per-insert observation-map bookkeeping in the
loader, where most inserted rows are not revisited in that transaction. The
fused insert removes other work, and total measured CPU decreased, so the net
load-time cause cannot be assigned to this bookkeeping alone. Allocation
counts in the paired fixture cover Execute callers, not load threads; they
must not be cited as measured loader allocation reductions. Evidence:
`load-cost-comparison.json` in the campaign root. No code/configuration changes
or new benchmark were made for this follow-up.
