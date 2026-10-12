# Queue/delete qualification and incomplete representative result

Four fixed qualification cases passed native completion and the strict output
validator in `/mnt/nvme1/axiom-queue-qual.20261006.qirje3vb`. Each passed all five
point/scan model validations. The churn case recorded rotation and six completed
compactions, peak RSS 82,496 KiB, and three remaining physical routes after
empty-value reuse. The driver, validator, binary, source packet, commands,
environment and hashes are retained there.

The representative case used 1M records, 4M enqueue/delete cycles, four workers,
16-byte keys, 128-byte values, a 64 MiB pipeline, no cache and WAL off. The
exported binary SHA256 is
`db714496ad99cb92d0656f0eea230940c1995b7d8aab9f5c7e8a77cbd81b6859`.
It started at 00:18:56Z on 2026-10-06. These are partial measurements:

| Phase | Completed work | Seconds | Rate |
|---|---:|---:|---:|
| Fill | 1,000,000 Puts | 0.302111 | 3,310,046 Put/s |
| Queue | 4,000,000 Put/Delete pairs | 3.037544 | 1,316,853 pairs/s |
| First point validation | 5,000,000 Gets | 322.436518 | 15,507 Get/s |
| First full point/scan validation | 5M Gets, 1M live scan keys | 331.340859 | PASS |
| Reopened point validation, final sample | 3,441,920/5M Gets | 2365.044048 | 1455 cumulative Get/s |

The queue phase completed 2,633,707 API calls/s. Pair mean latency was 2.89485 us,
p99 upper bound 7.807 us and max 63,463.341 us. Put mean/p99 upper were
1.68917/4.351 us; Delete mean/p99 upper were 1.09799/3.775 us. The fill/queue
flushes took 0.09752/0.06098 seconds. First point-validation Get mean was
146.780 us, p99 upper 151.551 us, maximum 331,211.869 us. Close/reopen took
0.06497/0.18139 seconds before the slow second validation.

Before close, 5M Gets generated 1,613,612 bucket probes, 15,976 false probes and
zero stale probes. Combined Get/Scan page reads were 9,523,836, of which 194,049
were Scan pages. The full scan used 15,626 calls and consulted 93,756 runs.
There were 2,195,032 physical routes and no duplicate routes or active migration.
Routing memory was 3,993,376 bytes, 14.5542 bits/entry excluding fences; fences
added 293,523 bytes, making 15.6240 bits/entry with fences. Closed SST bytes were
253,317,120, total apparent storage 265,992,590 and allocated storage 266,137,600.

Reopened validation degraded to about 25 completed calls/s in the native log,
without a reported value/presence mismatch. Process physical reads reached
530,145,603,584 bytes and writes 1,776,693,248 bytes at termination; these are
whole-process counters, not attributed phase/device counters. Peak RSS at that
point was 151,712 KiB. These costs prevent accepting the isolated write rates
as a complete result.

The agent ended this standalone candidate at 01:03:57.996Z after verifying the
exact command, PID 2385983 and start ticks 165633793 through a pidfd. The runner
recorded FAILED/-15 at 01:03:58Z. The decision and final process counters are in
`representative/candidate-termination.20261006T010357Z.json`. The full second
validation, delete-all, later reopens and final cleanup were not completed.
No replacement benchmark was launched. This is not a correctness pass or a
completed performance comparison.

Next: establish the typed point-probe amplification with a deterministic
page-count fixture, then fix and qualify it. The source hypothesis and precise
acceptance check are in `docs/production/typed-get-probe.md`. No new baseline,
profile or automatic representative repeat is part of that check.
