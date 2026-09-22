# Splinter matched-memory WAL-off tuning

Parent objective: improve Splinter's fresh 5B load + 1B workload A performance
with a whole-process peak RSS close to Axiom8x's measured 12,411,220 KiB
(11.8363 GiB). The existing 6 GiB-cache WAL-off control is reused; no new
control or shared harness/engine changes are required.

## Decision

- Control: 6 GiB unified cache, 192 MiB memtable, 4,352 MiB checkpoint distance;
  4,424,720 load ops/s, 841,046 A ops/s, 8.3654 GiB whole-process HWM.
- Candidate: 9,472 MiB (9.25 GiB) unified cache and 512 MiB memtable. Larger
  batches may reduce compaction overhead while extra cache serves reads and
  working pages. Actual HWM, not nominal cache capacity, decides memory match.
- Competing effect: larger memtables consume cache pages otherwise available to
  reads and compactions; a larger setting is not automatically faster.
- Native core_should_take_checkpoint returns false when use_log is false.
  Checkpoint distance cannot improve this WAL-off experiment and remains 4,352 MiB.
- Four native memtables use the unified page cache. Their extent budgets use a
  2x space-overhead factor; these pages are not an independent RSS allocation
  to add four times on top of the cache budget.

## Invariants and acceptance

Exact frozen 128-thread-capacity binary/library; 20 load clients, 96 A clients;
32/16 normal background workers for load/run, two memtable workers; fresh
1128 GiB raw arena; O_DIRECT, WAL disabled, identical 142-byte logical records,
5B fresh inserts and 1B 50/50 zipfian read/update transactions.
Both phase configurations must match the explicit expected cache/memtable
sizes. Retain operation-count, error, phase-close/reopen, final cleanup, full
telemetry and exact tracked raw-device lifecycle gates. No correctness or
memory-match claim is inferred from a small smoke check or early throughput.

First run one bounded 1M-load/100k-A correctness/reopen smoke at the exact
candidate configuration, then launch the detached full-scale candidate.
Compare final throughput, latency, CPU/I/O, phase transitions, cleanup and
whole-process HWM against the existing control and Axiom8x. If the candidate
misses the memory target materially or regresses, use its measured memory and
I/O evidence to choose the next configuration within the authorized tuning task.

## Lifecycle

The first candidate replaces only the completed Axiom8x disposable raw database.
Every result/log remains on the root filesystem. The runner binds predecessor
unit/PIDs/start ticks/hashes, device serial, idle ownership and permissions before
discarding exactly the first 1128 GiB of /dev/nvme2n1. Only the guarded tracked-run
stop mechanism may stop it. No earlier stop request applies to this launch.

Root artifact startup floor is 768 MiB (about 1 GiB available at preparation);
the control's result artifacts are small and all engine data live off root.
This changes an artifact-space guard, not engine memory or storage settings.
