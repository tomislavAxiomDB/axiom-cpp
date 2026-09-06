# I/O scheduler redesign: foreground never waits, background yields

Date: 2026-09-06. Author of the note: the assistant, at the author's request
("clearly that has to be rearchitected"). Status: implemented in `include/io_account.h` as `AXIOM_IO_SCHED_MODE=latency`, the
new default; the legacy admission engine is kept selectable (`legacy-ops`,
`legacy-units`) for same-binary A/B; `off` unchanged. Unit-tested
(`test_io_scheduler_latency`); not yet measured on a workload.

## What was measured (10M records, 96 threads, one binary, adjacent arms, 2026-09-06)

| Arm | Admission | ops/s | mean | p99 | learned depth | kernel time |
|---|---|---|---|---|---|---|
| C, Gets | on (ops) | 251,049 | 0.38 ms | 1.09 ms | 90 ops | |
| C, Gets | off | 449,475 | 0.21 ms | 2.39 ms | | |
| E, scans | bypass (default) | 154,481 | 0.64 ms | 1.34 ms | | 57 s |
| E, scans | on, wave = N requests | 50,224 | 2.00 ms | 19.0 ms | 280 requests | 104 s |
| E, scans | on, wave = 1 op | 82,964 | 1.21 ms | 19.6 ms | 91 ops | 98 s |

In the E "units" arm the 2.78M waves waited 0.90 ms each on admission against
0.38 ms of device service; voluntary context switches rose from 10.9M to 15.4M.
The 2026-09-03 measurement of the same path had 792 s of kernel time on the
admission mutex/condvar. Layout differed by one run (3 vs 4), worth at most a
fifth of the gap.

## Why the current design cannot be tuned into working

1. **Every foreground I/O crosses one global mutex twice** (`Acquire`, `Complete`)
   and sleeps on a condvar when it does not fit. At 450K Gets/s that is 900K lock
   acquisitions per second across 96 threads; a condvar wake costs about what
   the drive needs for the read (170 us). The scheduler is a serialization
   point in front of a device that takes 600K requests/s.
2. **The controller measures itself.** It raises depth while aggregate
   throughput per added unit rises and stops when it flattens. Past ~90 ops the
   rate flattened because the lock convoy set the pace, not the drive, so the
   controller learned the scheduler's own ceiling and enforced it. Nothing in
   the loop can tell drive saturation from lock saturation.
3. **Foreground and background are the same kind of thing to it.** A Get and a
   1 MiB compaction chunk are both "an operation" competing under fair queueing
   by waiting count, when the product requirement is asymmetric: foreground
   latency is the goal, background throughput is the means.
4. The inverse failure exists too: the 1B no-cache run showed scans starving a
   fold (23 of 24 route workers idle on the scratch file's inode lock while
   scans held the device), which then kept scans expensive for minutes. A
   scheduler that only protects foreground would make that worse.

## Design

**Foreground never waits.** `kGetRead`, `kScanRead`, `kWalWrite`, `kWalFsync`
take no lock and never block in the scheduler. Their tickets carry only what
the accounting needs (issue time, whether background was in flight at issue).
The WAL classes are foreground because they sit on the Put path.

**Background yields.** `kCompactRead`, `kCompactWrite`, `kFlushWrite` draw from
one background budget, `bg_limit` in 4 KiB units in flight. Admission is a
CAS on an atomic (`bg_inflight_units`); a request that does not fit waits on a
condvar that ONLY background threads touch (tens of threads, millisecond
operations: contention there is irrelevant). Waiters use a 1 ms timed wait so a
limit raised from the foreground side, which posts a notify without the mutex,
cannot be lost. An operation wider than the whole budget is admitted when
nothing else is in flight, so progress never depends on the budget.

**The control variable is foreground latency.** Each foreground completion adds
its service time to a lock-free window (sum, count, and separately the sum and
count of completions that were issued with zero background in flight). Every
`kTickCompletions` foreground completions, the completing thread runs one
controller step under a CAS guard (no blocking, at most one thread at a time):

- `baseline` = EWMA of foreground service time observed with no background in
  flight (the drive's own latency for this workload, re-learned continuously;
  seeded from the first such window).
- `target` = `baseline * factor` (`AXIOM_IO_BG_LATENCY_FACTOR`, default 1.5).
- If the window's foreground mean exceeds `target`: `bg_limit *= 0.75`, not
  below `bg_floor`.
- If it is below `0.8 * target`: `bg_limit += max(bg_limit / 8, 64 units)`, up
  to `bg_cap`.
- Otherwise hold.

If a control interval elapses with no foreground completions at all (the
device is idle from the foreground's point of view), a background completion
runs the step instead and `bg_limit` grows to `bg_cap` in a few steps: folds
during a quiet write path run at full device speed.

**Background keeps a floor.** `bg_floor` (`AXIOM_IO_BG_FLOOR_UNITS`, default 64
= 256 KiB in flight) is never taken away. With 64 KiB compaction reads that is
four requests in flight, about 250 MB/s at 1 ms latency, roughly a tenth of the
device: enough that a fold under a scan storm finishes in minutes, not never.
`bg_cap` (`AXIOM_IO_BG_CAP_UNITS`, default 16384 = 64 MiB) bounds the budget so
a burst after idle cannot flood the queue before the first foreground sample.

**Scans are a class of their own** (`kScanRead`, already added) so their
pressure is visible in the accounting and the histogram, and a wave is one
ticket that records its request count; nothing about them is admitted.

**What stays.** `IoAccount` (per-class lock-free accounting, the Get-vs-compaction
latency histograms), the `IoScope` RAII shape at every call site, the class enum,
the adapter's `[axiom-io-scheduler]` report (fields re-purposed: `slots` =
`bg_limit`, `inflight` = background units in flight, plus the new
`fg_lat_us`, `fg_base_us`, `target_us`, `throttles`, `releases`).

**Selection.** `AXIOM_IO_SCHED_MODE`: `latency` (new default), `legacy-ops`,
`legacy-units` (the pre-existing admission engine, kept for the A/B), `off`.
The four existing scheduler tests construct the legacy engine explicitly and are
unchanged; `test_io_scheduler_latency` covers the new one.

## Non-goals

No change to the TRLMap or the tiering structure. No per-item memory: the
scheduler holds a fixed set of atomics. Not a fairness scheduler between
background classes: compaction and flush share one budget, ordered by arrival;
if flush needs protection from compaction that is a later, measured change.

## Verification plan

Same-binary, adjacent, fio-bracketed, at the scale the author chooses:
`latency` vs `off` on Workload C and E (foreground must match `off` within
noise), and a fold-under-load case (the 1B no-cache layout) where `latency`
must finish the fold while `off` and `legacy` starve it. Report foreground
mean/p99, background bytes/s during the fold, and the fold's wall time.
