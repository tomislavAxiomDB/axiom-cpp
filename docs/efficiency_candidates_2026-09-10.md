# Post-V24 efficiency round

Parent objective: find and verify further CPU or I/O efficiency improvements
without changing TRLMap structure, memory class, witness quality, or transient
memory bounds. A rejected candidate does not finish the optimization task.

Baseline: `d0a1e03`, V24, using its existing completed 2B run (no new control):
`/mnt/nvme1/axiom-streaming-v24-elastic-2b.20260910T073028Z.EEjx4W`.
Load 847.085 s / 2.36104M inserts/s; cleanup 5.8583 s; inclusive 852.9433 s;
CPU 10,525.76 s; peak RSS 3,642,484 KiB. Full results and invariants are in
`elastic_routing_handoff_2026-09-10.md`.

## Selected first candidate: one-bit resident split

`TRLMap::SplitRepackWidenedChunk` currently discovers a run, decodes its
lookahead/value to sort by promoted prefix, then decodes those packed fields
again to emit the successor. For one promoted bit and resident entries no
wider than 32 bits, the existing four-byte-per-run-entry ordering workspace
can instead hold the complete resident word. Two stable scans over those
words emit prefix zero followed by prefix one, with no comparison sort or
second packed-parent payload decode. Retain the exact allocation bounds,
child locks, authority flip, stable order, continuation bits, and generic
fallback. Do not combine this candidate with batching or I/O policy changes.

Scale evidence: V24's last large merge reports 1,048,576 fused parent splits,
913,858,160 resident entries and 228,207,616 fused newcomers. Its aggregate
insertion worker-wall was 126.42 s, and migration demand time 106.14 s.
These overlap and are not independently additive CPU measurements.

Verification must include a genuinely independent sort/decode byte oracle:
the existing fused-vs-unfused integration test alone is insufficient because
both paths call the split kernel. Then run migration/concurrent-reader,
multiplicity, recovery and scan tests; the existing 100M+1M-E gate; and one
candidate 2B load with the same light 250 ms profiling and pre/post calibration.

Implemented as V25 in `src/trl_map.cpp`, with the independent complete-byte
oracle in `tests/test_trl_lazy_widen.cpp`. Only those two executable-source
files changed. The oracle covers selected BPE boundaries from 2 through 32
and the 33-bit generic fallback, mixed valid widths, zero retained lookahead,
sparse children, duplicate/long runs, and fused prepend/append insertion.
No allocation, planner, lock, publication, or memory-accounting code changed.

Verification before freezing: build succeeded; focused lazy-widen test with
`AXIOM_TRLMAP_VALIDATE=1` passed in 1.30 s; all 16 selected unit/integration
tests passed in 8.56 s, including three crash-recovery variants, concurrent
migration, route conservation, memory accounting/geometry, and database scans.
Logs: `/tmp/axiom-v25-packed-split-build.log`,
`/tmp/axiom-v25-lazy-build.log`, `/tmp/axiom-v25-lazy-validated.log`, and
`/tmp/axiom-v25-packed-split-tests.log`.

### V25 measured outcome: local improvement, not a whole-run win

Frozen engine: `/mnt/nvme1/axiom-streaming-v25-packed-split-engine.antsrZhc`;
SHA256 `f8ac4e6038cab1e8b50f02f5baf31e6e0e18e176bd28cb070a5817777dd579d2`.

Gate: `/mnt/nvme1/axiom-streaming-v25-packed-split-gate.20260910T094938Z.CvPkdB`;
EXIT0 at 09:50:34 UTC. 100M load 31.9879 s / 3.12619M/s; 1M E workload
23.0129 s / 43,453.9 ops/s; cleanup 1.40549 s. RSS 868,552 KiB; CPU
409.64+114.30=523.94 s. Scans 950,237 / 47,993,709 items, no scan/DB/decode
errors. All 210 memory rows have 305 columns; settled routes 100,049,763
match load plus workload inserts; all debt/staging/migration and reconciliation
gaps zero. All 17 merge caps hold. FPR .045258 / mean false candidates .046331,
identical to V24's gate. Gate gains did not predict the whole-run outcome.

Full run: `/mnt/nvme1/axiom-streaming-v25-packed-split-2b.20260910T095113Z.qLj5tC`;
profile `/home/ubuntu/axiom-profiles/axiom-streaming-v25-packed-split-2b.dHvBL1Dt`.
Unit `axiom-ycsb-range-e-streaming-v25-packed-split-2b-20260910T095113Z.service`,
runner 1038483, YCSB 1038975. Full EXIT0 at 10:08:37 UTC after post-calibration;
unit inactive/MainPID0/success verified 10:09 UTC.

| Metric | V24 | V25 |
|---|---:|---:|
| 2B load seconds | 847.085 | 854.659 |
| Inserts/s | 2.36104M | 2.34011M |
| Cleanup seconds | 5.8583 | 6.07031 |
| Inclusive seconds | 852.9433 | 860.72931 |
| User CPU seconds | 8236.15 | 8353.26 |
| System CPU seconds | 2289.61 | 2283.52 |
| Peak RSS KiB | 3642484 | 3633732 |
| Minor faults | 720656759 | 718786601 |
| Raw routing bytes | 2414279168 | 2423375952 |
| Raw routing + logical fences bytes | 2648745891 | 2657745433 |
| Query FPR | .063326 | .063234 |
| Mean false candidates | .065443 | .065348 |

V25 is 0.89% slower on load, approximately 1.05% higher in total CPU, and
8.55 MiB lower in peak RSS. Do not promote it as a throughput or whole-run
CPU win. All 1,991 memory rows have 305 columns; settled logical and physical
routes both exactly 2B, all duplicate/staging/retirement/migration balances and
live reservations zero, reconciliation gaps zero, route-memory stability one.
All 309 merge profiles obey their own cap; max gate 158,508,630 B.
Raw routing BPE is computed from the raw-byte row above, not the TSV's
separately accounted `routing_bpe_physical` field.

Calibration pre: Rmax348.2 Wmax3364.9, mixed R129.3/W3258.2 MiB/s.
Post: Rmax347.0 Wmax3344.3, mixed R134.0/W3258.7 MiB/s. This calibration
shape is not a compaction bandwidth ceiling; large producers achieve ~5.8GiB/s.

The changed hot path nevertheless improves in matched large merges:

| Last large merge metric | V24 | V25 |
|---|---:|---:|
| Output routes | 428587472 | 429297808 |
| Resident routes | 913858160 | 905923296 |
| Producer seconds | 22.452326 | 21.914428 |
| Routing drain seconds | 2.529974 | 2.301479 |
| Retirement seconds | 1.614802 | .914641 |
| Whole merge seconds | 28.41 | 26.87 |
| Split summed worker seconds | 106.14 | 67.68 |
| Insertion summed worker seconds | 126.42 | 86.54 |
| Ordinary insertion lock-hold seconds | 19.42 | 18.13 |
| Producer sampled CPU cores | 13.51 | 11.63 |
| Producer sampled GiB/s, read+write | 5.70 | 5.84 |

Both use 128 batches / 1024 inner tasks / eight mutation lanes. Split time
per resident improves 35.7%, insertion time per resident 31.0%. However,
0.70 s of the 1.54 s whole-merge reduction is retirement variation, not the
kernel change. The middle large merge has the same 192 batches / 1536 tasks:
split54.48->35.46 s, insertion78.29->57.77 s, producer22.202870->21.518427 s,
drain1.399890->1.358620 s, total25.98->25.76 s. These are sampled CPU/elapsed
worker measurements with slightly different populations, not exact CPU
instruction attribution.

Decision: retain the frozen V25 evidence and independent oracle; V24 remains
the verified throughput baseline. Test the I/O wake change atop the current
V25 candidate so V25 is also an existing, immediate comparison for that single
increment. Compare the resulting whole-run outcome to both existing runs.
No fresh control and no claim that the parent optimization is complete.

## Concrete follow-on candidates (not implemented)

### Read submission cannot wake a completion-only wait

Confirmed from `CompactionReadPipeline::State::WorkerMain`: when pending is
momentarily empty but kernel work exists, the sole worker calls blocking
`io_uring_wait_cqe`. A later Submit publishes pending work and notifies
`work_available`, but that condition variable cannot wake the CQE wait.
Thus an already-admitted new read can wait for an unrelated old read before
submission, even with spare kernel depth. This is head-of-line submission
blocking, not an ordinary independent-read deadlock.

Selected next action after the frozen V25 run finishes: retain one ring owner
and existing capacities/buffers, but wait on both ring completion readiness
and a pending-work eventfd. Use nonblocking CQE draining and bounded pending
submission; poll only when neither can advance. Test a controlled delayed
first read followed by an independent ready read: the latter must reach and
complete in the kernel before releasing the former. Also retain saturation,
shutdown, token and exactly-once IoScope accounting checks. No implementation
or test is permitted concurrently with the representative V25 measurement.

This removes a definite unnecessary dependency. It does NOT remove the
separate single-worker read-buffer fault cost below, and no throughput gain
from the wake correction has yet been measured.

### Reader and writer discard/refault

V24 had 720,656,759 minor faults and 2,289.61 system CPU seconds. Existing
`thread-waits.tsv` directly identifies TID 1000125 as `axiom-cmp-io`, and
1000150--1000157 as the eight `axiom-part` workers. Integrating the existing
pidstat samples attributes approximately 215.6M faults / 265.5 system CPU
seconds to the former and 243.8M faults to the latter.

The sole compaction I/O worker submits reads through io_uring. Its faults
represent about 822.5 GiB of 4KiB pages, close to the sampled non-journal disk
read volume (~832 GiB). `SortedRunReader` discards consumed prefixes every
256 KiB and the complete buffer at rollover. This strongly supports repeated
read-buffer population as a substantial cost, but is not function-stack
attribution. Partition-worker faults cannot all be assigned to output buffers.

`AsyncPageWriter` discards each whole buffer after write completion, before
returning it to its LIFO free list. This restores its zero-fill contract and
limits residency; a replacement must preserve padding and not discard data
before completed I/O. Write completion is not the later durability/fsync step.
Compaction has eight 1MiB writer buffers per executing range, already reserved
by the workspace gate; flush has four buffers per writer.

The existing near-peak smaps snapshot (observed Unix us 1789026281593647) has:

| Mapping | Virtual KiB | Resident KiB |
|---|---:|---:|
| Reader buffers | 130,560 | 82,540 |
| Compaction writer buffers | 65,536 | 3,152 |

Blindly retaining both populations could therefore add about 108 MiB at
that sample, even though the structural workspace reservation already charges
their full capacity. Do not claim retention is RSS-free. Consider a bounded
hot-buffer policy or reader-only candidate and measure the actual HWM trade.
No buffer-retention change is part of the selected split candidate.

### Terminal-only batch coalescing

V24's 216,176,048-record job completed 3 x 64 x 839,280 records in normal
early batches. At terminal publication its remaining 55,034,288 records
averaged 859,911/domain, only 20,631 above the ordinary capacity. The hard
ceiling forced 64 tiny fifth mutations. Existing comparison suggests about
481K additional destination and 321K source chunk visits.

Only after the existing terminal publication, consider C < remaining <= 2C.
Compute the ordinary actual lane count L and full charge E(C,L), including
aligned records, relocation scratch, destination debt, measured map overlap
and controls. With available bytes A and uncapped k=floor(A/E(C,L)), combine
only if E(remaining,L)<=floor(A/k); otherwise dispatch C immediately. This
preserves equal-sized admission credits, not stronger heterogeneous fairness.
Never wait for extra records or change early publication. Estimated extra
charge for the observed tail is ~230KB, but actual measured runtime slack
must decide eligibility. Not implemented in this candidate.

### Cohort retirement metadata

The retirement loop invalidates markers and fsyncs the directory once per
input. `BucketMetadata::remove_runmeta_fragments` then scans the whole
directory per input, even when no fragments exist. V24 retired 2,683 inputs
across 308 merges. Cohort marker invalidation, one directory fsync BEFORE any
source payload deletion, then one cohort fragment scan could remove 2,375
mandatory repeated scans/syncs while retaining durability ordering.

All retirement timers total 18.506 s; eliminating all of them would be only
2.17% of inclusive runtime. The last 15-input retirement took 1.615 s and
sampled ~0.17 CPU cores. Individual syscall attribution is unavailable.
This is a smaller, separate candidate, not a claim of a 5% win.

## Benchmark store lifecycle

V24's status ended `state=EXITED`, `exit=0` at 07:47:43 UTC. On 09:43 UTC
inspection the tracked unit was inactive with MainPID=0 and success, and
PIDs 999890/1000099 were absent. Its exact `db` subdirectory was removed to
fund the next candidate under the user's standing old-store authorization.
Logs, memory/profile evidence, frozen binary and source remain retained.
The removed benchmark store is not recoverable from that directory.
