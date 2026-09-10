# Elastic routing execution and bounded memory handoff

## Parent objective and safe checkpoint

The user requested committing V23 before implementing more CPU parallelism to
reduce routing tails and in-compaction stalls, plus a bounded in-memory handoff
that retains disk spill. Commit `82ca236` preserves the complete verified V23
code, tests and evidence ledger. Its nine non-document diff sections matched
the frozen V23 source packet exactly before committing. The working tree was
clean immediately afterward.

V23 is the current comparison, not a reason to rerun a control: 2B load in
870.493 seconds (2.29755M inserts/s), cleanup 6.61356 seconds, RSS HWM
3,616,032 KiB. Final large merge producer/tail/total: 22.368336/4.927042/30.10
seconds. See `routing_work_reduction_2026-09-10.md` for full configuration,
source identity, correctness, FPR and final routing-memory accounting.

Preserve TRLMap structure, memory class and transient bounds. Preserve route
publication, source recovery, chunk ownership, cooperative task lifetimes and
full-batch coalescing. A rejected candidate does not complete the parent task.

## Bounded decisions before implementation

- There are already 24 routing workers. V23 limits one admitted batch to eight
  lanes by policy, subject to exact funding. Elastic expansion must not consume
  memory slots available to other ready V23-sized batches or add a readiness
  barrier. More queued tasks are not more physical threads.
- Last-merge tail samples average 11.78 process CPU cores, 442.2 MiB/s reads and
  device queue 1.217. These are process/device counters, not isolated route
  kernel measurements. Serial journal loading precedes parallel mutation and
  must be considered separately from the eight-lane policy.
- At the last merge, each of 64 domains needs a 3,552,848-record coalesced batch
  (about 33.88 MiB of raw hash/provenance). Keeping all first batches would need
  about 2.12 GiB, exceeding the entire 159.36 MiB transient cap. Small RAM rings
  cannot generally survive until full-batch readiness; early tiny mutations
  would reintroduce repeated packed-chunk rebuilds.
- A zero-additional-buffer first handoff is to retain each journal's immutable
  final block in its existing write buffer once all producers finish. The disk
  prefix and coalesced target remain unchanged. V23 created 6,160 journals, so
  the maximum saving is 385 MiB each of writes and full-block reads, plus final
  header probes. This is about 0.72% of V23 scratch writes, not elimination of
  the large merge's scratch requirement. Larger selective pre-funding needs a
  separate proof that unready buffers cannot displace executable work.

## Lifecycle

Before the next candidate, the completed V23 database alone was removed from
`/mnt/nvme1/axiom-streaming-v23-funded-2b.20260910T064217Z.o0u9T2/db` after
checking EXITED/0 at 06:59:57 UTC, absent runner/YCSB PIDs 962338/962521,
inactive service and exact resolved directory. All frozen binaries, source
packets, logs, profiles and calibration results remain. The deleted database
is not recoverable from this operation; benchmark data can be regenerated.

## V24 candidate implementation

1. Elastic eight-to-sixteen mutation lanes: estimate active plus fundable ready
   batches without additional journal header reads. Unpublished complete targets
   may conservatively suppress expansion, never authorize a mutation. Preserve
   the uncapped equal-cost buffer count already fundable by V23, falling back to
   eight when either memory or competing ready work needs the resources.
2. Terminal RAM handoff: after every appender finishes, publish the final block
   from the journal's existing write buffer. Its lifetime is immutable until
   journal destruction. An acquire/release terminal offset distinguishes this
   block from the unchanged disk prefix. Logical sealed bytes and physical I/O
   accounting are separate. Legacy `Seal` remains available; `Finish` is
   idempotent and prohibits subsequent appends/seals. Full-batch readiness,
   cumulative per-producer requirements and recovery from source runs remain.
3. Parallel batch filling: the existing serial loop issues blocking 64 KiB
   reads and copies records into their final hash/provenance arrays before any
   parallel mutation can execute. Up to four cooperative readers load disjoint
   block ranges directly into disjoint spans of those same final arrays. The
   journal retains exclusive cursor ownership; all readers join successfully
   before cursor advancement or any mutation. An exception joins siblings and
   leaves the cursor unchanged. No additional record-sized array is created.

Reader zero reuses the journal's already funded read buffer. Additional readers
use 64 KiB each, and task/control metadata is included. Their buffers are freed
before relocation begins, so the existing scratch reservation funds the maximum
of the two phases, not their sum. For one-byte provenance, a four-lane mutation
already funds 241,568 bytes outside its raw array/debt/map components, while
four readers need 217,088 bytes. An overflow-checked planner falls back when
the actual reservation, batch size or configured inner width cannot fund it.
No raw-array, destination-debt or map-overlap credits are borrowed.

Counters distinguish actual sixteen-lane mutations, parallel fills, terminal
RAM blocks, and fill/partition/mutation elapsed times. Aggregate worker elapsed
time is not CPU time. These changes do not eliminate sorting, packed rebuilding
or the output-publication dependency. The parallel fill shares the existing
worker pool and replaces serial work inside the existing load-before-mutation
dependency; it does not add an end-of-production barrier.

## V24 correctness and frozen identity

All eleven focused CTest cases passed in 9.80 seconds, including journal and
parallel-reader unit tests, exact carry and scan regressions, ordinary/streaming
crash recovery, and the new `streaming_route_finish_crash_recovery` variant.
That variant exits at the production guard after RAM-backed terminal routes
have been applied and all readers joined, before final assembly/retirement.
Reopening verifies durable data, scratch cleanup and subsequent writes/reopen.

The first multi-target build compiled the engine and journal test, then stopped
because the new reader test target was not yet exposed by generated build
files. Explicit reconfiguration fixed that. A subsequent target list included
CTest-only `exact_cohort_carry`; its real `test_upper_cohort_fusion` executable
was already rebuilt, and the remaining recovery/scan executables were then
explicitly built before the complete eleven-test suite. No stale executable
results are used. Logs: `/tmp/axiom-v24-elastic-{build,configure,final-build,
recovery-build,tests}.log`.

Frozen packet `/mnt/nvme1/axiom-streaming-v24-elastic-engine.BBdQftyl` contains
the engine, tracked/untracked source patch, base commit 82ca236 and build/test
logs. Engine SHA-256:
`5e1e1a61e2a379c7eaeb76d132e9ff7c4589261f8f8edfbf3b52125f88d86d2b`.
Working branch: `perf/v24-elastic-reader`. No subsequent production edits.

Gate `/mnt/nvme1/axiom-streaming-v24-elastic-gate.20260910T072856Z.Va0LK8`
finished EXITED/0 at 07:29:59 UTC; PIDs 998575/998581 were absent. It loaded
100M records in 35.8946 seconds (2.78593M/s), then completed 1M workload-E
operations in 25.8565 seconds (38,675/s), cleanup 1.4263 seconds. CPU time was
460.89 user +122.69 system seconds; HWM 838,508 KiB. Its 950,182 scans returned
47,992,069 items with zero scan/database/decode errors. FPR 0.045258, mean false
candidates 0.046331. All 17 route profiles obeyed their old caps, maximum
8,387,717 bytes under 8,388,608; 2,118 parallel fills used up to four lanes and
217,088 bytes of phase-reused scratch. All 272 journal tails used RAM. No
sixteen-lane mutation executed in this small gate; that policy has focused
executor tests and its representative-scale execution is still to be observed.

## Representative run completed — V24 promoted working baseline

The 2B load-only candidate launched at 07:30:28 UTC:
`/mnt/nvme1/axiom-streaming-v24-elastic-2b.20260910T073028Z.EEjx4W`, unit
`axiom-ycsb-range-e-streaming-v24-elastic-2b-20260910T073028Z.service`, runner
999890. Same 16 clients, cache zero, 608 MiB memtable pipeline, exact-K on,
full-plus-full off, light 250 ms process/device sampling, and pre/post disk
calibration as V23. No builds/tests/production edits during measurement.

The complete tracked service finished EXITED/0 at 07:47:43 UTC, including
cleanup, profiler exit 0 and post-calibration. Runner 999890 and YCSB 1000099
were absent; service inactive. Profile:
`/home/ubuntu/axiom-profiles/axiom-streaming-v24-elastic-2b.0zmaWO1f`.
The database remains retained. Before checkpointing, all ten non-document source
diff sections matched the frozen packet exactly. The checkpoint additionally
updates only the launcher's baseline comment to V24; executable code is unchanged.

| Metric | V23 committed reference | V24 |
|---|---:|---:|
| Load seconds | 870.493 | 847.085 |
| Load inserts/s | 2.29755M | 2.36104M |
| Cleanup seconds | 6.61356 | 5.8583 |
| Load + cleanup seconds | 877.10656 | 852.9433 |
| User CPU seconds | 8607.68 | 8236.15 |
| System CPU seconds | 2287.72 | 2289.61 |
| Total CPU seconds | 10895.40 | 10525.76 |
| HWM KiB / GiB | 3616032 / 3.448517 | 3642484 / 3.473743 |
| Raw routing bytes / BPE | 2418793424 / 9.675173696 | 2414279168 / 9.657116672 |
| Raw routing + logical fences bytes / BPE | 2653141511 / 10.612566044 | 2648745891 / 10.594983564 |
| Negative-probe FPR | 0.063325 | 0.063326 |
| Mean false candidates | 0.065443 | 0.065443 |
| Maximum insert latency seconds | 27.59852032 | 26.5247785 |

Load throughput improves 2.76%, cleanup-inclusive throughput 2.83%; CPU time
falls 3.39%. Peak RSS increases 25.83 MiB (0.73%) against V23 and 0.050%
against V21. This is not a claim of flat process RSS. Routing structure and
the population-derived transient bounds are unchanged; settled raw routing
and raw-plus-fence bytes are slightly lower than V23. Compared with V21's
887.172-second load, V24 is 4.73% faster.

All 1,966 memory rows have 305 columns. Settled logical and physical routes
are exactly 2B; duplicate/staging/retiring/migrating counts, live memtable and
compaction/route reservations, RSS/VA reconciliation gaps are zero, and
stability flags hold. All 308 route profiles obey their individual caps. Peak
gate reservation is 157,158,778 bytes (149.878 MiB). No fatal/error signatures.
Pre/post mixed calibration is 3391.4/3389.9 MiB/s, stable for the same mix;
it is not a sequential compaction-bandwidth ceiling. This is a load-only
representative result; scan correctness/performance was exercised in the gate.

### Actual execution and scratch accounting

There are 18,930 expanded mutation batches, including 479 actually executing
sixteen lanes, and 30,397 parallel fills, maximum four reader lanes. Every one
of the 6,160 created journals hands its last block through RAM. These bypass
403,701,760 bytes (385 MiB) each of writes and full-block reads; final probes
also avoid disk. This is a saving against writing those same blocks, not the
raw difference between two runs with slightly different merge populations.

V24 physical scratch writes are 55,939,104,768 bytes, exactly equal to the sum
of fill-disk-bytes. Global reads are 56,039,141,376 bytes: the difference is
100,036,608 bytes, exactly 24,423 aligned 4 KiB header probes. Thus each physical
body block is read once and final RAM blocks produce no physical body I/O.
Scratch-live bytes and all executor outstanding work settle to zero. The bulk
stream still uses disk journals: this is not a general spill-only RAM queue or
elimination of scratch.

### Matched large compactions

The middle bucket-33 output is effectively identical: 429,295,952 records in
V23 and 429,242,432 in V24 (-0.012%), with 0.53% more resident routes in V24.
Both use 192 batches and 128 overlapped tasks, entering drainage with about
1.288 GB pending. Producer time falls 22.469925 to 22.202870 seconds; routing
tail 2.101344 to 1.399890 seconds; whole merge 26.92 to 25.98 seconds (-3.49%).
The same backlog is serviced faster, not merely moved to a different progress
point. Weighted tail CPU rises 10.43 to 16.43 process cores and reads 605 to
884 MiB/s. Producer-plus-tail CPU rises 0.89% while elapsed time falls 3.94%.

The final bucket-32 merge has 0.73% more output and 0.27% more resident routes:

| Final large merge | V23 | V24 |
|---|---:|---:|
| Output records | 425484272 | 428587472 |
| Resident destination routes | 911364688 | 913858160 |
| Producer seconds | 22.368336 | 22.452326 |
| Routing tail seconds | 4.927042 | 2.529974 |
| Whole merge seconds | 30.10 | 28.41 |
| Overlapped batches | 55 | 64 |
| Pending bytes at producer completion | 2247580320 | 2003798560 |
| Tail process CPU cores | 11.78 | 17.17 |
| Tail disk reads MiB/s | 442.2 | 754 |
| Tail queue depth | 1.22 | 2.29 |

The tail shrinks 48.65%, whole merge 5.61%. Producer-plus-tail CPU rises
331.06 to 347.32 core-seconds (4.91%, about 4.15% per output record), while
wall time falls 8.47%. Slower retirement (1.161 to 1.615 seconds) absorbs part
of that gain; the improvement is not hidden in a later phase. Producer CPU
rises 12.21 to 13.53 cores, R/W 2802/3017 to 2824/3015 MiB/s. Both use the same
128 mutation batches and eight mutation lanes throughout; neither large-fold
gain depends on sixteen-lane execution. V24 uses four-way fill throughout.

CPU and I/O figures are overlap-weighted 250 ms process/device samples, not
isolated routing-worker or per-job hardware counters. Final-tail coverage is
21 versus 11 samples. No sample time combines CPU below two cores and total
I/O below 100 MiB/s inside these producer/drain intervals. Lower disk busy%
can coexist with higher useful throughput; busy% is not bandwidth saturation.
Aggregate fill/read/transpose times (final merge 5.83/19.16/2.16 seconds) overlap
and are not critical-path or CPU times.

Earlier completed merges were mixed: a 216M-output job crossed a fixed batch
threshold and needed 320 rather than 256 batches; a shorter tail did not make
that whole merge faster. The final result and matched late folds, not the
largest early progress lead, are the basis for retaining V24.

### Disposition and remaining limits

V24 is the verified working/performance foundation for subsequent work, with
the committed V23 source safe at `82ca236`. At the user's request, this checkpoint
preserves V24's implementation, tests and results on `perf/v24-elastic-reader`,
with the frozen source/binary and all evidence retained. Future candidates
should compare with this completed V24 run rather
than reconstructing an older baseline or launching a fresh control.

The requested bounded CPU/handoff optimization has an end-to-end improvement,
better large-fold concurrency and reduced scratch I/O without modifying TRLMap
structure or transient limits. It does not eliminate long admission stalls:
the worst insert still waits 26.52 seconds. Nor does it eliminate bulk disk
spooling or the two destination packed passes. Selective larger RAM capture
would need a separate admission/revocation design; do not infer that merely
adding CPU makes the current journals optional for all records.
