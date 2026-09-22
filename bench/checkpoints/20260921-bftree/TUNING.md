# Client / WAL configuration tuning, 2026-09-21

Superseding 14:34Z checkpoint: [BUFFERED-WAL.md](BUFFERED-WAL.md). The user
subsequently authorized native buffered WAL and clarified PROCESS RSS as the
budget. A valid 96-client 100M/10M-A pilot achieved 371,311 / 404,143 ops/s,
4.223 GiB process HWM, normal cleanup and strict validation PASS. Data remains
direct, WAL remains ON, and kernel WAL cache is supplemental reporting.
The mistakenly whole-service-capped follow-up was stopped; no run is active.
No further WAL-policy decision or pilot rerun is needed. Logged 5B still
requires enough scratch capacity without unauthorized fixture deletion.
The direct-WAL tuning and decision request below are historical.

User authorized investigating fewer clients and different settings after the
completed 100M/10M-A pilot. Native WAL stays ON; no authorization to weaken
durability, delete old fixtures, or change the native WAL implementation.
Parent 5B campaign still needs its logging/storage decision after tuning.

Decision question: can supported client/WAL/OS configuration remove the poor
logged throughput without changing the engine's consistency, direct I/O,
16 KiB leaf geometry, or 4 GiB buffer? Existing 96-client 100M pilot remains
the large control. New short trials are diagnostics, not 5B results; confirm
a promising winner at 100M/10M-A before claiming matched-scale improvement.
Shared YCSB source and the previously gated native binary are unchanged.

## Evidence and decisions

- Existing 96/32KiB/10us: 100M load 114,911/s; A 69,013.5/s. Load crossed
  20M between 150 and 160 seconds (125,000-133,333/s bound). Whole HWM 4.222 GiB.
- 16/32KiB/10us, default timer slack: root
  `/home/ubuntu/axiom-bftree-trial.20260921.022zxhgi`. Stopped via exact guard
  after negative load evidence. 4,347,203 inserts at 90 seconds (48,302/s).
  Service PID 4179007, native 4179012; stop request 09:41:29Z, receipt consumed.
  This establishes worse small-load throughput, not workload-A behavior.
- 16/4KiB/10us, default timer slack: root
  `/home/ubuntu/axiom-bftree-trial.20260921.fbece817`. Guarded stop request
  09:43:48Z, service PID 4179530/native 4179535; receipt consumed. Final beat
  5,230,312 at 140 seconds (37,359/s). Device write traffic fell greatly but
  useful throughput did not improve. No A result; no clean-close result.
- 16/4KiB/10us, 1 ns timer slack: root
  `/home/ubuntu/axiom-bftree-trial.20260921.ar5hopwu`. Completed normally
  09:48:39Z; service inactive/MainPID=0/exit=0 verified 09:49Z. All 20M
  inserts and 5M A transactions passed exact accounting and direct-I/O checks:
  load **136,456/s** (146.567 s), A **56,688.2/s** (88.2018 s), final cleanup
  17.4419 s, whole-process HWM 1,423,244 KiB (1.357 GiB). No missing keys
  or operation errors. `PILOT-VALIDATION.json` records strict validation.
  This establishes a substantial small-load gain against the otherwise
  identical default-slack trial, NOT a matched-scale win against the 100M
  96-client control. Buffer occupancy/data scale and A operation count differ.
- 32/4KiB/10us, 1 ns slack: root
  `/home/ubuntu/axiom-bftree-trial.20260921.4i_8yigb`. Guarded stop request
  09:51:20Z, service 4181501/native 4181506; receipt consumed. Final complete
  beat 7,337,619 inserts / 100 s = 73,376/s. No A or clean-close result.
  Six-second CPU capture has 1,137 samples, zero reported losses, all 32
  workers and WAL thread represented. It does not establish full-buffer
  retry as the sole cause; see the run's STOPPED-RESULT.md for limitations.
- 32/8KiB/10us, 1 ns slack: root
  `/home/ubuntu/axiom-bftree-trial.20260921.1cezrleo`. Guarded stop request
  09:52:43Z, service 4182166/native 4182171; receipt consumed. Final complete
  beat 5,194,597 inserts / 80 s = 64,932/s. No A or clean-close result.
  Increasing segment capacity did not improve early-load throughput.
- 96/32KiB/10us, 1 ns slack: root
  `/home/ubuntu/axiom-bftree-trial.20260921.al0b8fdh`. Guarded stop request
  09:53:38Z, service 4182644/native 4182649; receipt consumed. Final complete
  beat 1,832,281 inserts / 80 s = 22,903.5/s. No A or clean-close result.
  The timer change is not universally beneficial: this original-client-count
  combination is much worse. Device traffic around 40 s was 477 MiB/s writes
  despite only 20.7k inserts/s. See STOPPED-RESULT.md for attribution limits.

Source chain: tree obtains exclusive leaf lock, changes the leaf, appends to
the single locked WAL buffer, and waits for the flusher's LSN before releasing
the leaf. Flusher waits on a timed condvar, writes the full segment holding
the mutex, updates flushed LSN, then wakes all waiters. Smaller client counts
can lower wake contention but also shrink batches; smaller segment size is
not guaranteed to improve throughput. Do not infer bandwidth limitation just
from written bytes or give a whole-engine CPU percentage from the old
124-sample WAL-thread-only profile.

Both service and native /proc timer slack in the default-slack trial were 50,000 ns.
Linux applies timer slack to timed futex waits; see the primary manual:
https://www.man7.org/linux/man-pages/man2/PR_SET_TIMERSLACK.2const.html
This can extend the requested 10 us native delay; actual oversleep amount is
not measured yet. Test 1 ns slack as a supported per-service OS configuration,
not a global host change and not a change to log-write completion semantics.

## Completed matched-scale confirmation

Root `/home/ubuntu/axiom-bftree-pilot.20260921.k5gd2r8i`.
Unit `axiom-ycsb-native-calibration-bftree-pilot-k5gd2r8i.service`, system scope.
Started 2026-09-21T09:54:24Z. Config: 16 clients, 4 KiB WAL segments,
10 us native flush wait, 1 ns timer slack; same binary, buffer, pages, I/O.
Service PID 4183200, start ticks 39486628; native PID 4183205, ticks 39486637.
Scratch `/mnt/nvme1/axiom-bftree-pilot.8uq91zwx/database`.
Completed **100M fresh load + 10M A**, the original pilot's scale. Finished
normally 2026-09-21T10:14:24Z, native exit 0. Service inactive/MainPID=0 and
ExecMainStatus=0 verified 10:14Z. No stop request was issued for this pilot.
No tuning benchmark remains active; old stop receipts are consumed.

| Metric | Original 96 clients | Candidate 16 clients |
|---|---:|---:|
| Load inserts/s | 114,911 | 112,388 (-2.20%) |
| A transactions/s | 69,013.5 | 53,028.7 (-23.16%) |
| Read p99, ms | 2.548 | 0.950 |
| Update p99, ms | 64.127 | 3.645 |
| Whole-process HWM, GiB | 4.222 | 4.210 |
| Cleanup, seconds | 118.702 | 121.882 |
| Total user+system CPU seconds, including cleanup | 2,861.06 | 1,676.81 |

The early-load gain disappeared at representative pilot scale. This is a
latency/CPU tradeoff, NOT a throughput win or a new default for the 5B sweep.
Candidate load 889.778 s, A 188.577 s, final snapshot 116.967 s. Strict
validation PASS in `PILOT-VALIDATION.json`: exact operation accounting,
zero missing keys/errors, direct data/WAL descriptors in both phases,
configuration/throughput/cleanup checks and recorded checksums. Native WAL
crash replay remains incomplete; final snapshot uses the buffered backend.

## Newly identified WAL-backend choice

Native `WalConfig::new` defaults to `StorageBackend::Std` (buffered).
Our adapter explicitly selected `StdDirect` for BOTH data and WAL. Native
StdDirect waits for each pwrite under the shared WAL mutex; changing client
count, segment size or timer slack does not remove that ordering.

RocksDB's direct-I/O options apply to SST files, NOT WAL/MANIFEST. The local
Rocks preset enables those SST options, asynchronous writes and
`wal_bytes_per_sync=1 MiB`. Primary documentation:
https://github.com/facebook/rocksdb/wiki/Direct-IO#notes
Thus the Bf-Tree direct-WAL choice is stricter in this respect and is a
material comparison caveat. Do not label the measured penalty inherent to
the Bf-Tree algorithm or infer that switching the WAL backend will fix it.

Next meaningful settings candidate: native buffered WAL, with data I/O still
StdDirect, logging still ON, no native WAL rewrite. This changes log-write
completion behavior and permits kernel WAL page caching, not included in
process RSS. Obtain the user's cache/durability-policy decision before making
that switch; measure kernel WAL memory separately if authorized. Bf-Tree has
no inspected native equivalent of Rocks' periodic WAL writeback setting, so
buffered WAL alone must NOT be advertised as fully memory/durability matched.
This is distinct from WAL-off, which remains unauthorized.

Parent 5B A-F sweep and memory-tier selection remain unfinished. Logged 5B
still exceeds current scratch headroom under the recorded planning estimates;
no retained old fixtures were deleted and raw NVMe2 was untouched. Changing
WAL buffering alone does not remove retained WAL disk-space requirements.
