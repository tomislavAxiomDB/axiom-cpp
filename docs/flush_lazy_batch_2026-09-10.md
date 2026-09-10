# V32: retain ordinary flush batching across lazy migration

Status: verified V32 performance baseline. Build, 36 tests, gate, complete 2B
load, final accounting and post-calibration checks passed. Historical comparison:
V30 at commit e5666d5d5beb51d72e232b8a03c9f9121fc16bf4. Reuse these retained
measurements rather than launching a redundant control.

## Decision and evidence

V31's diagnostic 2B load completed successfully, but its 0.96% throughput
difference and 66.586119 to 61.743529 sampled seconds below 1 GiB/s do not
establish the requested core improvement. See remaining_low_bandwidth_2026-09-10.md
for the full result and profiling/comparability caveats. The candidate's source
and executable are retained in its frozen packet; no new control is needed.

A 30-second, 49 Hz CPU capture supplied 20,808 samples. Correlation with the
250 ms I/O trace isolated 0.244681 seconds of low-I/O flush routing. Only 41
samples in those pieces belonged to flush threads, so this is a narrow causal
lead, not a general attribution of all low time. Within their sample-period
weighted cycles, InsertFromHash accounted for 80.53% inclusive. The captured
return address is ELF 0xdbb20, resolving to the migration-deferred replay at
V31 src/trl_map.cpp:9822, not its allocation-failure fallback.

During lazy widening, an old parent's authority may already have transferred
to staging children. The ordinary flush batch currently gathers such hashes
into an in-memory deferred vector, drops its section guard, and inserts them
one at a time. Each scalar insert can repeat packed-run scans, bit shifts and
allocation work for the same destination chunk. This is not the on-disk
compaction scratch journal and does not replay already-inserted hashes twice.

The selected V32 change keeps ordinary redirected hashes in chunk batches,
using the authoritative physical chunk and its actual encoding. Do not widen
worker fanout or add the separate paired-radix optimization in this candidate.
Do not eagerly finish migration merely to make the old batch path applicable.

## Implemented candidate

`PutHashBatchSectionImpl` reuses the existing locked packed rebuild for both
live chunks and authoritative lazy-widen children, deriving encoding from the
actual target LevelState. Ordinary insertion only is eligible; append/replace
and unsupported migration states keep their existing handling. An old parent
is rechecked under its lock before redirecting. Its authority is monotone and
the section's RCU guard and width freeze retain the selected staging namespace.

For a redirected old-parent group of m hashes, the legacy path would retain at
least 8m bytes in its deferred vector. Dense processing may instead hold one
replacement at a time, only when its Rinne rounded allocation block plus handle
slot fits 8m bytes. Old entries are freed before processing the next child.
There can be no deferred-vector backing allocation at dense entry; the first
fallback therefore closes dense eligibility for the rest of that section.
Missing segments are not attached using this allowance, and no parent is eagerly
migrated. A partially completed group defers only its untouched suffix.
This bound describes the default Rinne allocator; its direct-malloc A/B mode
reports requested bytes and does not establish exact physical malloc overhead.

Six stack-only per-section counters report dense chunks/records, budget-refused
records, scalar-deferred records, and maximum replacement/credit bytes. There
are no new TRLMap data members, per-key timers, worker lanes, or global barriers.

The remaining scalar path also avoids an unconditional continuation-bit census
when the insertion fits existing physical capacity. The census was solely a
before/after reallocation oracle; both checks still run for every actual
reallocation. In the captured low-flush slice, nine samples in this loop carried
43.21% of InsertFromHash self cycles (28.19% of flush cycles). Disassembly showed
the capacity comparison following the loop, confirming the compiler had not
already removed that unused work. This is a narrow sampled attribution, not a
prediction of overall load improvement.

## Required invariants and verification

- Preserve hash-space geometry, value widths, packed representation, route
  visibility, input order within equal hashes, and exact observation/entry counts.
- Recheck old-parent authority under its existing lock, then use the correct
  staging chunk lock and encoding. Preserve width-freeze and bounded RCU sections.
- No new per-record copies, extra worker fanout, or unbounded allocation overlap.
  Dense replacement funding must cover the actual rounded allocator cost;
  retain the conservative fallback where that proof does not apply.
- Keep compaction's journal and publication/durability protocol unchanged.
- Add exact mixed old/staged-authority fixtures, including retained old parents,
  multiple migrated children, duplicates, narrower recovered widths, concurrent
  reads, and final packed-byte comparison with sorted scalar insertion.
- Record cheap batch/section counts proving the eligible redirected work took
  the dense path; correctness equivalence alone cannot prove removal of fallback.
- Root builds/tests only after source freeze, then a 100M-load/1M-E correctness
  gate and one same-configuration 2B candidate against retained V30. Record
  phase bins, stalls, CPU/RSS, routing quality, cleanup and accounting, not just
  average load throughput. No builds or executable edits during those runs.

V31's inactive 2B and gate database directories were removed after checking
tracked EXIT0, the user-manager units inactive/MainPID0, and all bound PIDs
absent. This recovers about 301 GiB for the candidate. Logs, frozen source and
executables, memory/phase evidence, and the CPU capture are retained. The deleted
database files are not recoverable.

## Pre-benchmark validation

At 17:27 UTC, the Release benchmark executable and all selected test targets
built successfully. The focused seven-case lazy flush fixture passed in 0.06s;
the complete 36-test selection passed with AXIOM_TRLMAP_VALIDATE=1 in 8.97s,
including scan/restart/crash recovery, append/replace, memory and route-pipeline
checks. The phase analyzer's interval-clipping self-test also passed.
Logs: /tmp/axiom-v32-lazy-batch-{build,focused,tests}.log.

## Frozen candidate and gate

Packet: /mnt/nvme1/axiom-streaming-v32-lazy-batch-engine.Mfrczku4

- Binary SHA256: 73e2b0c9c965d797b03b0ae56ba49d7736d3def90eb218f30ca1f74995cca0dc
- Full patch SHA256: ea7c8a761c25f42cce68a290d454e1b50e3f4cde0f16863ea5297dce87b439fa
- Source files archive SHA256: 70e8671de9037c9423b02731295691480c2113b673c0b5899f333ecbaf5ea711

Gate: /mnt/nvme1/axiom-streaming-v32-lazy-batch-gate.20260910T172835Z.2GWJo7
Unit: axiom-ycsb-range-e-streaming-v32-lazy-batch-gate-20260910T172835Z.service
Runner/YCSB PIDs: 1371748/1371754. Tracked EXIT0 at 17:29:25 UTC,
independently checked inactive/MainPID0 and both PIDs absent.

- 100M load: 24.329s, 4.11032M inserts/s.
- 1M workload E: 24.242s, 41,250.6 operations/s.
- 949,814 scans / 47,947,899 returned items; scan/db/decode errors all zero.
- Sampled peak RSS 884,572 KiB; 184 complete memory rows, no pipeline-cap or
  RSS/VA reconciliation violations. All 18 complete merge profiles within cap.

The 2B candidate launched at 17:30:06 UTC, 16 clients, no cache, unchanged
608 MiB pipeline and worker configuration, exact-K carry on. Pre/post disk
calibration and 250ms lightweight I/O sampling are retained; no CPU capture
will be injected into this performance candidate.

Run: /mnt/nvme1/axiom-streaming-v32-lazy-batch-2b.20260910T173006Z.PaAfnP
Unit: axiom-ycsb-range-e-streaming-v32-lazy-batch-2b-20260910T173006Z.service
Runner PID: 1373257. No stop request applies to this run.

## Completed 2B load

YCSB PID 1373608, start ticks 206042460, exited zero. Lightweight profile:
/home/ubuntu/axiom-profiles/axiom-streaming-v32-lazy-batch-2b.Smf6atCK
The load completed at approximately 17:42:12 UTC. The tracked runner remains
responsible for its post-calibration/terminal status, checked separately below.

| Metric | Retained V30 | V32 |
|---|---:|---:|
| Load seconds | 666.880 | 634.335 |
| Inserts/s | 2,999,040 | 3,152,910 |
| Cleanup seconds | 6.31650 | 5.92299 |
| Load + cleanup seconds | 673.19650 | 640.25799 |
| CPU seconds | 10,745.50 | 10,089.40 |
| Peak RSS KiB | 3,654,696 | 3,645,724 |
| Maximum INSERT seconds | 21.96137574 | 21.55872256 |
| INSERT p99 microseconds | 14.14 | 15.42 |
| Negative-query FPR | 0.062394 | 0.062300 |
| Mean false candidates | 0.064439 | 0.064337 |
| Raw routing bits/entry, no fences | 9.791188416 | 9.800411776 |
| Raw routing + fences bits/entry | 10.729774548 | 10.737855396 |
| Physical routing bits/entry, no fences | 10.518259200 | 10.539787776 |
| Physical fence bits/entry | 0.959891648 | 0.958778048 |

Load throughput improves 5.13%, and load+cleanup time falls 32.94 seconds;
this is not deferred cleanup. CPU time falls 6.11%. RSS is 8.76 MiB lower,
not an increased memory class. Routing encoding/geometry policy are unchanged;
the small settled-byte differences reflect the run's final population/layout.
Query quality is comparable on 1M negative probes. The longest insert improves
slightly, while p99 rises 1.28 microseconds; this candidate does not claim to
eliminate the large, high-bandwidth carry pauses.

These are complete candidate-vs-retained-baseline measurements, not an isolated
attribution to one code hunk. V32 also includes the V31 bounded read-fill, native
copy and HLL-observation changes. The targeted migration fallback is independently
identified in V31 CPU stacks and directly exercised in V32 tests/telemetry.

### Low-bandwidth outcome

The phase integrator covers 633.295114 seconds of the 634.335-second load
(the same approximately 1.04-second initial sampling gap as V30). Complete
ordered phase records are matched even when prefixed by concurrent diagnostics.
Samples are 250ms interval averages, not proof about every sub-interval. Phase
priority assigns overlapping time once and is attribution, not exclusive CPU
ownership.

| Below 1 GiB/s sampled seconds | V30 | V32 |
|---|---:|---:|
| Total | 66.586119 | 42.542577 |
| Flush routing | 14.463995 | 2.799652 |
| Flush production | 14.591200 | 8.094968 |
| Routing drain | 12.759218 | 11.410338 |
| Retirement | 7.209048 | 7.846511 |
| Unclassified | 6.824218 | 3.893274 |
| Metadata | 3.241469 | 3.498156 |
| Flush sort | 3.175567 | 1.203501 |
| TRL relocation | 2.340445 | 2.517593 |
| Merge production | 1.250509 | 1.013013 |

Total low time decreases 36.11%; the specifically targeted flush-routing low
time decreases 80.64%. Medium bandwidth (1-3 GiB/s) decreases from 250.727323
to 240.223554 seconds; high bandwidth is 350.528982 seconds versus 348.528038.
V32 averages 3.670946 GiB/s combined, 15.8974 cores and 74.9781% device busy.
Remaining low time has not vanished: drain and retirement are now larger than
flush routing. The two measured follow-on local CPU cleanups (a repeated source
eligibility check and packed-copy terminal integer division) together accounted
for only about 1.23% of the earlier capture's user cycles; they were not added
to this frozen candidate or used to justify another speculative full run.

During live monitoring the lead temporarily disappeared at 570 seconds because
V32 reached the large bucket-32 carry approximately 26 seconds earlier. Its
producer duration was 23.133732 seconds versus V30's 23.105609 seconds. Completed
load totals, rather than that phase-misaligned heartbeat, establish the gain.

### Terminal checks and reproducibility

Tracked service EXIT0 at 17:43:50 UTC, independently verified inactive/MainPID0
and both runner 1373257 and YCSB 1373608 absent. Post-calibration:
Rmax 353.4 / Wmax 3347.0 MiB/s; mixed 126.1 + 3258.5 = 3384.6 MiB/s.
Pre-calibration mixed was 3400.0 MiB/s. V30's mixed pre/post values were
3394.8/3392.2 MiB/s: no comparable-sized disk-calibration gain explains the
5.13% load improvement. These mixed calibration numbers are not a ceiling for
the merge workload's different I/O pattern.

- All 1,375 memory rows have 305 fields, with sequences 0-1374 complete and
  final label settled. All six allocation-call minus deallocation-call equals
  current-allocation identities hold on every row; RSS/VA reconciliation gaps
  and pipeline-cap violations are zero.
- Final logical and physical routes both equal 2,000,000,000. Duplicate,
  staging, retiring and migrating state, route scratch/debt/transient/gate,
  memtable and compaction workspace live reservations are all zero. All seven
  stable flags equal one.
- All 315 complete merge profiles stay within their own transient caps.
  Largest peak: 154,027,092 / 162,461,594 bytes. Tightest margin:
  13,409,136 / 13,409,144 bytes. Bucket-66's interleaved numeric peak was
  recovered as 8,371,411 by removing only a complete ordered phase record
  between its equals sign and value; it was not omitted from validation.
- All 2,459 native flush summaries use two lanes and sum to exactly 2B
  records, matching the settled successful-flush counter.
- All 62 complete lazy-batch summaries obey their replacement-credit check.
  Dense: 11,817,542 records over 68,525 child chunks. Legacy deferred:
  1,346,690 records. Budget-refused: 1,118 records (the conservative first
  refusal can also send later groups to legacy). Maximum logged replacement:
  2,200 bytes; maximum logged credit: 4,360 bytes.

The raw run, memory ledger, native/lazy telemetry, profile and pre/post calibration
are retained at the exact paths above. The frozen pre-run source packet and
binary hashes remain unchanged. The analyzed phase JSON is retained separately
with the run; this document records the post-run result rather than modifying
the source packet's original pre-run contents.
