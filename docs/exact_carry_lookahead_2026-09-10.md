# One-promotion lookahead for larger exact-K carries

This validated V21 baseline starts from V18 byte-key sorting/cached prefixes,
exact-K carry, and weighted per-input readers. Those earlier candidate trees
and frozen benchmark packets remain unchanged. No three-tier route transfer
is introduced.

## Why the scheduler needs this choice

All 32 recorded, commit-confirmed exact carries in V19 were source-tier 1
(that run's later ENOSPC incident prevents treating its logs as exhaustive).
A small carry takes
the last free slot in tier 2 while emptying tier 1. Tier 2 then becomes full
before it ever sees the `K2−1 + full tier 1` state required for its own carry.
Sorting deeper candidates first cannot help when that candidate is ineligible.

The V14 ledger's five larger opportunities bypass 274,669,136 intermediate
records. Preserving them through one ordinary upstream promotion would forgo
34,011,072 small intermediate skips. The resulting same-cadence opportunity
ceiling is 493,622,160 of 6,332,456,300 merge-output records, or 7.795%, rather
than the unconstrained 8.332% ceiling. This is not a prediction of throughput:
actual readiness, recency, memory gates and changed cadence can reduce coverage.

## Bounded decision, ordinary execution

Immediately before claiming a validated small exact carry at tier `t`, inspect
one prospective larger carry at `t+1`. Prefer one ordinary promotion from
`t−1` into `t` only when:

- That ordinary promotion is already a runnable candidate in this scheduler
  pass. No future cohort, idle timer or additional memory input is awaited.
- The next lower tier has exactly `K(t+1)−1` complete physical runs, its output
  tier has a free slot, and all four relevant tiers are currently unclaimed.
- Current source identities/recency have passed the ordinary small-carry
  checks; the additional cohorts have canonical, complete metadata and no
  claimed runs. Their predicted min/max-sequence ordering is compatible with
  the future larger carry.
- Existing lower-source SST bytes are at least the incoming source bytes,
  giving an estimated larger bypass at least twice the small one. This is a
  physical-work estimate, not a distinct-key guarantee for overwrite-heavy data.
- The future carry can satisfy the unchanged aligned reader allowance and
  conservative external-route-format witness under the same union-entry cap.

The choice happens before any input marks, value allocation, transition or
route change. It retains no ownership and introduces no wait. Normal scheduling
executes the existing promotion; the resulting larger carry must independently
pass every actual claim, memory, geometry and recency check. A changed snapshot
simply follows ordinary scheduling. If lookahead is ineligible, the already
valid small carry remains available.

No TRLMap representation, fingerprint contract, routing memory rule, I/O format,
source-retirement protocol or recovery authority changes. Exactly the existing
two-source carry handles the eventual larger merge. Read/scan visibility and
durable-source retention are unchanged.

## Telemetry and validation

`exact-carry-lookahead` counts decisions, not completed promotions or savings.
Only `exact-carry-commit` counts completed carries. The maximum committed source
tier provides a focused test witness that the larger path actually executed.

The root-coordinated core/YCSB build passed. All 24 broader focused regression
tests passed in 10.98 s. The new `exact_carry_lookahead` integration test passed
in 1.45 s and its log proves an ordinary L0 promotion followed by an actual
tier-2 carry commit. Its ineligible-higher-cohort case immediately retains the
small tier-1 carry. Both cases verify concurrent newest-version Get/Scan, exact
source-route conservation, unchanged route-gate bounds, retirement and reopen.
The intentional crash reaches the larger carry's durable seal after ordinary
L0 retirement, keeps the remaining original sources intact, and reopens with
correct newest values/scans.

Logs are `/tmp/axiom-carry-lookahead-regression-tests.log`,
`/tmp/axiom-carry-lookahead-fixture-test.log` and the coordinated build's
`axiom-build/Testing/Temporary/LastTest.log`. These are correctness results;
the representative performance and final quality results follow.

## Completed representative run — promoted primary baseline

Historical promotion: V23 subsequently became the verified working foundation;
see `routing_work_reduction_2026-09-10.md`. The V21 figures below remain the
unchanged comparison and the source checkpoint is commit `e45c02b`.

V21 is the promoted primary baseline; V18 remains the historical comparison
reference. The requested roughly 5% representative improvement is met without
changing the TRLMap structure or its memory class. This is a measured 2B load
result, not a claim based on the smaller correctness gate.

The run started at 05:13:42 UTC on 2026-09-10 in
`/mnt/nvme1/axiom-streaming-v21-lookahead-2b.20260910T051342Z.cu8H2R`, unit
`axiom-ycsb-range-e-streaming-v21-lookahead-2b-20260910T051342Z.service`.
Load began at 05:15:14 UTC. The tracked service finished `EXITED`, exit 0 at
05:31:41 UTC, after cleanup and post-calibration; runner 882502 and YCSB 883115
were gone. The profiler also exited 0. The frozen engine SHA-256 is
`32516410f1c79066a71c0664cbc897a13e79ea4c56fd409c9274661813967808`.
The retained profile is
`/home/ubuntu/axiom-profiles/axiom-streaming-v21-lookahead-2b.VDQQj7xG`.

Configuration was 2B load-only, 16 clients, no cache, unchanged 608 MiB memtable
pipeline, full-plus-full fusion off, no private preparation, light 250 ms
sampling, and 90 s pre/post calibration. This combines V18's accepted byte-key
work reduction with exact-K carry, weighted readers and one-promotion lookahead.
No source changes, builds, tests or new profiler ran during the measurement.
There was no ENOSPC incident or logged error; final filesystem availability was
426.163 GiB. The V18 reference is
`/mnt/nvme1/axiom-streaming-v18-cpu-2b.20260910T040653Z.Ao4ilD`.

### Final performance and quality

| Metric | V18 historical reference | V21 promoted baseline |
|---|---:|---:|
| Load seconds | 947.069 | 887.172 |
| Load inserts/s | 2.11178 M | 2.25435 M |
| Cleanup seconds | 7.80835 | 7.86621 |
| Load + cleanup seconds | 954.87735 | 895.03821 |
| User / system CPU seconds | 8,676.79 / 2,382.95 | 8,775.89 / 2,269.05 |
| Total process CPU seconds | 11,059.74 | 11,044.94 |
| Peak RSS KiB / GiB | 3,762,920 / 3.588600 | 3,640,676 / 3.472019 |
| Raw routing bytes | 2,394,361,232 | 2,408,825,744 |
| Raw routing BPE | 9.577444928 | 9.635302976 |
| Raw routing + logical fences bytes | 2,628,778,616 | 2,643,436,461 |
| Raw routing + fences BPE | 10.515114464 | 10.573745844 |
| Negative-probe FPR, 1M probes | 6.4022% | 6.3518% |
| Mean false candidates | 0.066200 | 0.065651 |
| Maximum insert latency seconds | 23.75653786 | 28.82325709 |

Load throughput improves **6.75%**, and cleanup-inclusive throughput improves
**6.69%**. Total CPU work falls 0.13%; peak RSS falls 3.25%. Raw routing bytes
increase 0.60%, within the same BPE class. Raw BPE uses `routing_bytes` from
`memory-samples.tsv`, not allocator-accounted physical map bytes.

The final memory row has all 305 expected fields and exactly 2,000,000,000
routing entries. Duplicate, staging, retiring and migrating entries are zero;
route scratch, debt, transient and live gate reservations are zero; memtable
reservations and compaction workspace live/pending reservations are zero.
Physical RSS and VA reconciliation gaps are zero. Route, fence, bucket-metadata
and run-metadata stability flags all hold. This load-only run performs zero
scans: scan correctness is established by the focused integration/crash tests
and the immediate V20 parent 100M-load/1M-workload-E gate, not by interpreting
zero scan errors in a run with no scan operations.

### Completed work and actual carry coverage

Final `in-band-route profile` records, including cleanup, report 306 completed
jobs and 5,818,206,528 output routes, versus V18's 337 jobs and 6,339,972,008.
That is 521,765,480 fewer merge-output routes, or **8.23% less output work**.
Changed geometry and cadence affect this complete-run total; it is not an
identity equating the difference to the bypass counter below.

Only successful `exact-carry-commit` lines are counted here:

| Committed source tier | Commits | Bypassed intermediate-record upper bound | Input SST bytes |
|---|---:|---:|---:|
| 1 | 33 | 218,415,536 | 31,951,577,088 |
| 2 | 5 | 266,592,688 | 38,999,339,008 |
| Total | 38 | 485,008,224 | 70,950,916,096 |

There were six lookahead decisions; decisions are not commits or realized
savings. All 1,518 logged per-range weighted reader plans were active and met
the exact byte identities `payload = inputs * uniform_chunk` and
`resident = payload * (1 + prefetch)`. These logs are per-range plans, not a
claim that every plan is simultaneously resident. The larger tier-2 path
actually committed five times rather than remaining a theoretical opportunity.

### Retained 250 ms I/O and calibration

The existing profile analyzer selects intervals wholly inside the load window;
means are duration-weighted. Whole-second load-start timestamps and sampler
startup omit partial boundary intervals. These are device-level observations,
not hardware-cache counters or a universal sequential-bandwidth ceiling.

| Load-window metric | V18 | V21 |
|---|---:|---:|
| Valid intervals / sampled seconds | 3,783 / 945.750 | 3,543 / 885.750 |
| Mean read MiB/s | 1,039.76 | 1,018.29 |
| Mean write MiB/s | 1,670.82 | 1,691.72 |
| Mean queue depth | 10.10 | 9.73 |
| Mean disk busy | 63.22% | 63.03% |
| Mean process CPU cores | 11.675 | 12.420 |
| Load-window read GiB | 960.301 | 880.808 |
| Load-window write GiB | 1,543.140 | 1,463.325 |
| Near-idle seconds | 2.250 | 1.750 |
| Low-I/O seconds / fraction | 58.749 / 6.2% | 56.749 / 6.4% |
| Longest low-I/O window seconds | 6.250 | 7.250 |

Near-idle means combined read/write below 64 MiB/s, queue below 1 and busy below
20%; low-I/O means below 512 MiB/s, queue below 4 and busy below 80%. Neither
classification alone proves that the CPU is idle or that all time is avoidable.
V21's longest low-I/O window is load seconds 809.946–817.196 during the final
bucket-32 route drain: approximately 214 MiB/s reads, 7 MiB/s writes and 8.3
CPU cores. The routing tail has not been eliminated.

All retained valid intervals through process completion, including cleanup,
record 884.042 GiB reads and 1,466.912 GiB writes for V21, versus V18's
960.301 GiB and 1,543.375 GiB. That is **7.94% fewer read bytes**, **4.95% fewer
write bytes**, and **6.10% fewer combined bytes**. These sampled totals omit
the initial approximately one second before the sampler, rather than pretending
to be exact process-lifetime I/O counters.

| Calibration MiB/s | V18 pre / post | V21 pre / post |
|---|---:|---:|
| Standalone read | 353.4 / 358.3 | 344.7 / 334.5 |
| Standalone write | 3,358.6 / 3,320.9 | 3,343.1 / 3,349.8 |
| Mixed read | 131.7 / 126.7 | 129.5 / 135.2 |
| Mixed write | 3,258.9 / 3,258.5 | 3,258.3 / 3,259.0 |
| Mixed total | 3,390.6 / 3,385.2 | 3,387.8 / 3,394.2 |

Mixed-device calibration is stable across runs and before/after this result.

### Matched late-fold caveat

| Final bucket-32 fold | V18 | V21 |
|---|---:|---:|
| Output routes | 437,272,816 | 428,988,576 |
| Resident destination TRL entries | 934,870,800 | 915,729,456 |
| Producer / drain seconds | 26.501 / 8.834 | 24.414 / 10.366 |
| Total fold seconds | 37.79 | 37.31 |
| Insert / remove worker-wall seconds | 102.13 / 22.07 | 103.39 / 26.03 |
| Insert / remove lock visits | 2,097,152 / 1,048,576 | 2,097,152 / 1,179,648 |
| Route peak / limit bytes | 167,570,979 / 171,517,952 | 166,125,031 / 168,089,754 |

Both use P128/D64. Resident counts are TRL entries, **not KV records reread**.
V21 has a somewhat smaller population, similar total late-fold time and a
longer drain; summed worker-wall durations are not CPU seconds. The measured
whole-run improvement comes with less physical/merge work, not evidence that
every serialization point or long admission stall has disappeared.
