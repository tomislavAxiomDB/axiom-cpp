# V29: measure eligible flush service, not preceding admission waits

Parent objective: improve end-to-end load throughput and the remaining low-I/O
windows without increasing peak memory, changing TRLMap representation or
transient bounds, weakening witness quality, or moving unfinished work into
cleanup. V28b at commit `8519859` is the existing comparison, not a new control.
V29 is an evidence-backed candidate, not a measured win at the time of this note.

## Retained V28b evidence

- Run: `/mnt/nvme1/axiom-streaming-v28b-aggregate-flush-2b.20260910T143316Z.Hbkv56`
- Profile: `/home/ubuntu/axiom-profiles/axiom-streaming-v28b-aggregate-flush-2b.GbvCQO7M`
- Two billion inserts: 745.795 s; cleanup: 7.23054 s; process/full-service EXIT0.
- Ledger epoch: Unix 1789050888.354. Relative times below use that epoch.
- The 250 ms sampler covers 744.761101 s, missing about the first 1.03 s.

The existing analyzer clips interval-average measurements at trace boundaries.
Its priority is merge producer, routing drain, metadata, retirement, TRL width
rewrite, then flush produce/route/sort/prepare-route/prepare/commit, then none.
This is disjoint attribution, not exclusive ownership of sampled CPU or I/O.

The complete 152.259429 s below 1 GiB/s combined device read/write divides as
follows; rounding can affect the final decimal of the sum:

| Disjoint category | Seconds below 1 GiB/s |
|---|---:|
| Flush production | 100.817408 |
| Routing drain without merge producer | 14.438172 |
| Flush routing | 12.814084 |
| Source retirement | 7.806760 |
| Remaining unclassified | 5.261815 |
| TRL width rewrite | 3.720588 |
| Merge metadata | 3.563581 |
| Flush sorting | 1.964631 |
| Merge production | 0.958607 |
| Flush preparation | 0.480042 |
| Flush commit | 0.414265 |
| Flush pre-route preparation | 0.019475 |

Reproduce without opening a database:

```sh
python3 bench/analyze_axiom_io_phases.py \
  /mnt/nvme1/axiom-streaming-v28b-aggregate-flush-2b.20260910T143316Z.Hbkv56 \
  /home/ubuntu/axiom-profiles/axiom-streaming-v28b-aggregate-flush-2b.GbvCQO7M \
  --flush-phases
```

### Configured workers are not eight funded jobs

V28b configured eight flush threads, but `coalesced_l0_flush=0` and
`fused_l0_promotion=0`. The ordinary worker claims exactly one MemtableSet and
releases the queue mutex before flushing it. Co-flush grouping therefore does
not explain its mean 1.727383 simultaneously active production jobs.

The unchanged physical budget is 637,534,208 B (608 MiB), minimum reservation
127,401,984 B (121.5 MiB), preferred reservation 382,730,240 B (365 MiB), and
at most four immutable sets plus the active set. `Reserve` preserves one viable
successor minimum when possible. Final counters show 2,535 shrunk grants out of
2,555 and 235 reservation waits totaling 106.452200009 s. Eight workers cannot
manufacture eight immutable memory owners under those bounds. Conversely,
observing one or two producers is not proof that every remaining byte or worker
was unavailable: some low windows have unused reservation headroom.

## Two low windows distinguish mechanisms

### 203.006–204.334 s: actual production is slow

The 1.328 s interval averages approximately 0.556 GiB/s, 4.15 process cores and
67.4% device busy, with mean 1.813 and maximum two production jobs. The sampled
reservation budget is full. This is a counterexample to attributing all low-I/O
time to the estimator's start boundary.

| Job | Owned start inferred from sample | Sort starts | Production duration | Commit ends | Service ends |
|---|---:|---:|---:|---:|---:|
| bucket-27, 94,758,080 B | 202.704715 | 202.704833 | 1.036076 | 203.795292 | 203.813944 |
| bucket-26, 276,648,400 B | 202.599105 | 202.599203 | 1.664290 | 204.423087 | 204.486753 |

Only about 118 us / 98 us precede sorting. Owned durations are 1.109229 s and
1.887648 s; moving Begin cannot remove their long production intervals. Sorting,
page acquisition, witness writes and synchronization inside production remain
separate possible costs; these aggregate phase records do not isolate them.

### 435.534–437.007 s: earlier eligibility waits depress the rate

The 1.473 s interval averages approximately 0.809 GiB/s and 8.61 process cores.
Most clients were sampled sleeping in pacing while only one or two primary
flush producers remained runnable and the shared compaction pools slept.
Memory samples at 436.146 / 436.606 s show 486.5 / 365 MiB reserved, with three /
two total live reservations; by 437.070 s four reservations again consume the
608 MiB cap. These are sampled ownership states, not inferred producer counts.

Four jobs start sorting nearly together at 435.0786–435.0793 s. Two unambiguous
completion matches establish that most of their owned time precedes sorting:

| Job | Owned start | Sort starts | Commit ends | Service ends | Owned duration | Pre-sort wait | Sort through retirement |
|---|---:|---:|---:|---:|---:|---:|---:|
| bucket-22, 94,758,080 B | 432.910012 | 435.078733 | 435.649612 | 435.666065 | 2.756053 | 2.168721 | 0.587332 |
| bucket-23, 189,987,120 B | 432.714039 | 435.078603 | 435.995088 | 436.022573 | 3.308534 | 2.364564 | 0.943970 |

The first completion precedes the other small jobs' commits; the second has the
unique 190 MB byte count in this group. Thus the matches do not depend only on
the closest reused bucket name. Times combine phase timestamps with the
service record's end timestamp and latest owned-job duration; cross-clock
conversion is accurate to approximately a microsecond, not nanoseconds.

About 79% / 71% of those two samples is definitely before `FlushMemtables`,
not slow route insertion or source destruction. The aggregate rate recorded
after successive releases is 137,072,903, 157,123,072, 182,227,591 and
207,239,897 B/s. Subsequent roughly 0.3 s producers therefore inherit a low
service estimate from jobs previously blocked before they could start.

The source proves that this pre-sort region contains L0 physical/ID waits,
generation-birth serialization, width-freeze/empty-layout readiness and pending
bucket registration. These records establish the interval, but do not isolate
its exact wait site. L0/geometry constraints already retain their hard gates and
L0 pressure/divisor; measuring their delay again as slow flush capacity can
continue throttling admission after they open.

The final 744.301–745.626 s low window is also not evidence of this mechanism:
only one client remains during foreground wind-down. Do not assume V29 can
recover its approximately 1.325 s / 0.614 GiB/s interval.

## Minimal selected change and invariants

Move only the service estimator's Begin from `ImmutableSetGuard` construction
to immediately before `FlushMemtables`, after L0 allocation, generation birth,
pending-bucket setup and the existing input-byte sum. Keep an optional token in
the guard: zero is a valid union-clock token, not an unstarted sentinel.

- Immutable ownership is still charged from queue transfer until destruction.
- Empty or shutdown paths before eligibility release that ownership but never
  finish a nonexistent service interval.
- A started interval finishes exactly once, only at the existing post-publish,
  reader-drain, destruction and reservation-release boundary. Failure credits
  zero bytes and never refreshes the successful-retirement timestamp.
- The scalar aggregate filter and its latest successful-duration decay period
  do not change. Nor do the global pacing clock, configured floor, L0 divisor,
  physical generation/ID limits, reservation allocator or geometry contract.
- No additional flush job, buffer, route workspace, queue or thread is granted.

The intended gain is faster recovery of useful flush admission after a blocked
period, not an arbitrary worker-count multiplier or a larger memory budget.
Shortening the measured duration also shortens its advisory decay period;
therefore the net controller effect must be measured, not assumed positive.

## Optional per-job production accounting

One additional opt-in `AXIOM_PHASE_TRACE` record per completed flush reports
production start/end, primary-thread CPU validity/time and deltas of the
existing acquisition, drain, file-sync, witness and TRL-segment wall timers.
The initial prepare-side Acquire is excluded. Two thread-CPU clock reads occur
per flush, never per key or buffer; logging has nonzero observation cost.
Primary CPU excludes the asynchronous writer and all other workers. Wall-timer
categories can contain CPU and must not be added to CPU as disjoint costs.
Clock boundaries permit a few microseconds of CPU/elapsed skew. Failed jobs
that exit before production completes do not emit this summary.

This distinguishes the still-unresolved actual-production windows in the same
candidate run; no separate diagnostic-only or reference load is requested.

## Verification and next decision

The implementation diff has had a bounded independent review. The first five
focused tests, including the new eligibility handoff test, passed in 0.21 s;
the final build and all 31 selected tests passed in 8.66 s with
`AXIOM_TRLMAP_VALIDATE=1`. Logs are `/tmp/axiom-v29-eligible-flush-final-build.log`
and `/tmp/axiom-v29-eligible-flush-tests.log`. A requested CMake
target `test_exact_cohort_carry` did not exist; the continuation uses the actual
`test_upper_cohort_fusion --exact-carry` executable/mode. This was a target-name
error, not a failed engine build or test. Representative performance is pending.
Checks cover no-token early release, valid token zero, exactly-once retirement,
failure/no-credit behavior, and unchanged analytic estimator values for the
eligible interval. Existing memory, scan, recovery and concurrent flush gates
remain required, followed by the existing 100M load / 1M workload-E correctness
gate and a representative equal-2B comparison if that gate passes.

Compare against retained V28b, without a new control: load plus cleanup time,
low/medium-I/O phase bins, actual producer overlap, effective pacing rate after
gate release, reservations/RSS, settled routing/FPR, scans and all error counts.
V29 must not be credited for the unresolved 203 s production interval or for
tail client wind-down. If it fails, close this candidate and use the measured
remaining production subphases for the next authorized implementation; do not
treat a completed experiment as completion of the parent objective.

### Old-store cleanup

Root removed only the following completed-run `db` directories after checking
their exact tracked EXIT0 status, inactive unit/MainPID0 and absent process IDs:

- `/mnt/nvme1/axiom-streaming-v28b-aggregate-flush-2b.20260910T143316Z.Hbkv56/db`
- `/mnt/nvme1/axiom-streaming-v28b-aggregate-flush-gate.20260910T143114Z.mBR5V1/db`
- `/mnt/nvme1/axiom-streaming-v27-flush-packed-gate.20260910T135951Z.8ltPiA/db`

Logs, profiles and frozen packets remain. Those database directories are not
recoverable there; free space after cleanup was approximately 635 GiB. This
uses the user's standing old-store cleanup authorization, not a benchmark rerun.

## Frozen candidate and completed gate

Packet: `/mnt/nvme1/axiom-streaming-v29-eligible-flush-engine.jYCOeNxI`.
Base commit `8519859ea6cad8cccff3fc499af26733853d38e8`.
Binary SHA256 `915803fb58c902770a3cea9f84b5047ab38bf8537db0b28c2914daa2b0d4f7ab`;
source patch SHA256 `aef3db95753b219f8c58a1979a1bdcc8954d507e28650152689941af7671091e`.
The packet includes the binary, tracked diff, build/test logs and this note's
pre-launch version. Later updates to this note do not modify the frozen engine.

Gate `/mnt/nvme1/axiom-streaming-v29-eligible-flush-gate.20260910T152522Z.GOCykY`
completed EXIT0 at15:26:18UTC. Load100M in29.4203s (3.39901M/s), then1M workloadE
in25.2081s (39669.8/s).950034scans/48027439items, all scan/database/decode errors0.
PeakRSS909528KiB.202 complete305-column memory rows; no live memtable/workspace
reservations, duplicate/staging/retirement/migration debt or RSS/VA reconciliation
gap, stability flags1.19streaming merges,0cap violations,max12332916B.

All132 production summaries match132 settled successful flushes and exactly
100049966 emitted records. CPU readings and duration bounds are valid throughout.
Summed production54.453194s, primaryCPU39.823736s (73.13%),Acquire13.895284s
(25.52%). Production trace sum differs by2.641ms total logging/setup.74jobs
are at least80% primaryCPU;7jobs spend at least50% of wall time inAcquire.
These are overlapping worker-seconds, not additive gate elapsed durations.

## Active representative candidate

Launched15:27:07UTC, pre/post calibration and250ms light profiling, same16clients,
zero cache,608MiB pipeline, exact-K and geometry settings as V28b:

- Run `/mnt/nvme1/axiom-streaming-v29-eligible-flush-2b.20260910T152707Z.9vKXja`
- Unit `axiom-ycsb-range-e-streaming-v29-eligible-flush-2b-20260910T152707Z.service`

No reference rerun. No builds, tests or executable-source edits occurred while
this run was active.

## Completed V29 comparison and next implementation

Full-service EXIT0 at 2026-09-10T15:42:38Z; independently inactive/MainPID0.
Profile: `/home/ubuntu/axiom-profiles/axiom-streaming-v29-eligible-flush-2b.lISxsN7G`.

| Metric | V28b | V29 |
|---|---:|---:|
| 2B load seconds | 745.795 | 738.981 |
| Load M inserts/s | 2.6817 | 2.70643 |
| Cleanup seconds | 7.23054 | 8.58619 |
| Load + cleanup seconds | 753.02554 | 747.56719 |
| Worst INSERT seconds | 23.20288973 | 21.77682637 |
| INSERT p99 microseconds | 221.44 | 203.39 |
| User + system CPU seconds | 10232.44 | 10637.16 |
| Peak RSS KiB | 3645604 | 3727140 |
| Settled physical routing bits/entry | 10.724861824 | 10.919422464 |
| Physical fence/metadata bits/entry | 0.954597056 | 0.955648960 |
| Negative-query FPR | 0.061115 | 0.066098 |
| Mean false candidates | 0.063080 | 0.068403 |
| Sampled seconds below 1 GiB/s | 152.259429 | 138.433093 |
| Sampled seconds at 1–3 GiB/s | 261.988116 | 267.230122 |
| Sampled seconds at least 3 GiB/s | 330.513557 | 332.280274 |

Load throughput +0.9221%, inclusive +0.7301%, CPU +3.9553%, RSS +79.625MiB.
The unchanged policy produced different final layout/FPR: this is not a
quality-identical comparison and not sufficient resolution of the parent task.
Flush production accounts for 12.274146s of the 13.826335s low-bin reduction;
most recovered time shifted into medium bandwidth rather than disappearing.
330 parseable routing-cap profiles respect their bounds; one further profile
is interleaved/unparseable. All1696 memory samples respect608MiB reservations.
Combined device calibration remains stable (pre3391.6/post3378.8MiB/s).

All2585 successful flushes and production traces reconcile to exactly2B emitted
records. Summed production1036.959482s contains772.661781s primary CPU (74.51%)
and226.745754s Acquire (21.87%). Among177 jobs at least100ms long with99% sample
coverage,80% of their interval below1GiB/s and **no merge-producer overlap**,
summed56.577job-seconds contains84.73% primary CPU and11.72% Acquire. This is
the selected evidence for two lexicographic flush producers within one funded
MemtableSet, not a justification for more memory owners or bigger memtables.

At15:59UTC, after rechecking this exact run's EXIT0/inactive/MainPID0 and absent
runner/YCSB PIDs, only its completed `db` directory was deleted under standing
old-store authorization. Logs, profiles and the frozen binary remain; that
database directory is not recoverable there.
