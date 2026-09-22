# Native buffered-WAL correction, 2026-09-21

Storage update 14:44Z: the user explicitly authorized deleting retired Rocks F.
Only that database payload was removed; all root evidence is preserved. NVMe1
now has 3.02 TB free. The 3.2-3.6 TB estimate below includes the adapter's
final full snapshot; it is not an intrinsic 5B storage requirement. See
[STORAGE-NEXT.md](STORAGE-NEXT.md) for exact accounting and removal receipt.
No benchmark is active, and logging/snapshot configuration is unchanged.

User authorized testing native buffered WAL, while retaining direct database
page I/O and logging. Parent objective is still the fresh 5B A-F comparison;
this correction/pilot does not by itself complete that campaign.

Question: how much of the poor measured throughput came from the adapter's
explicit direct-WAL setting? Change only WAL backend StdDirect -> native Std
at the original 96 clients / 32 KiB segments / 10 us flush / 50 us OS timer
slack / 4 GiB buffer / 16 KiB data pages. Reuse the existing 100M/10M-A
96-client pilot as control; no new Axiom/Rocks controls or WAL-off run.

Invariants: data stays O_DIRECT; WAL stays enabled; no native algorithm,
locking, batching, snapshot, or replay implementation changes. Native WAL
append-and-wait and absence of per-commit fsync remain, but buffered writes
return on kernel acceptance, not direct-write completion. Native crash WAL
replay remains incomplete. The existing scan correctness patch is unchanged.

Acceptance: existing byte-complete 1M CRUD/scan/clean-snapshot-reopen test at
96 clients must pass with selected-backend descriptor checks. Then run the
actual frozen 100M-load/10M-A harness, validate operations/direct data/buffered
WAL/cleanup/HWM, and measure kernel WAL caching separately from process RSS.
Do not call a CPU/throughput gain a matched-memory 5B result without those
measurements. Current retained-log scratch-space constraint is unchanged.

No old stop receipt applies to either new run; identities will be recorded
below once launched. Old databases and raw NVMe2 remain untouched.

## Gate and first completed pilot

Gate `/home/ubuntu/axiom-bftree-gate.20260921.mqpe8hp3` completed normally
14:17:30Z (service 4189300, create native 4189305, recover native 4189738).
All 1M-byte/CRUD/scan/clean-reopen checks and selected-backend descriptor checks
passed. Native create HWM 68,928 KiB; recover HWM 42,508 KiB.

Pilot root `/home/ubuntu/axiom-bftree-pilot.20260921.xnzc3_yr`.
Unit `axiom-ycsb-native-calibration-bftree-pilot-xnzc3_yr.service`, system scope.
Started 2026-09-21T14:20:34Z. Service 4189949, ticks 41083659;
native 4189954, ticks 41083667. Database
`/mnt/nvme1/axiom-bftree-pilot.9x33r9fy/database`. No stop request was issued.
This pilot has no whole-service RAM limit. The user explicitly clarified
that the comparison budget is PROCESS RSS, not RSS plus kernel WAL cache.
It is the valid completed RSS-only pilot; kernel caching is supplemental
reporting, not grounds for rejecting its measured process HWM. Data-file
cached residency remains zero. Its 100M HWM does not establish 5B HWM.

Finished normally 14:27:25Z (see exact summary/status), strict validation PASS.
100M load: 269.316 s / **371,311 inserts/s**; 10M A: 24.7437 s /
**404,143 transactions/s**. Native process HWM 4,427,868 KiB; cleanup
116.645 s including 110.394 s snapshot. Missing keys/errors zero.
Native process HWM is **4.223 GiB**, below the intended 7.3 GiB RSS tier at
this pilot scale. Whole-service kernel memory peak was 53,807,992,832 bytes
(50.11 GiB, including buffered snapshot cleanup); workload-phase sampled
service peak was 33,679,974,400 bytes. These are separate from the RSS budget.
Final 5B RSS must still be measured; no 5B memory-tier result is claimed.

Its frozen fincore 2.41.3 per-file writeback column is defective; see the run's
MEMORY-CAVEAT.md. Cache residency and independent cgroup memory/dirty/writeback
remain usable. Subsequent runs use the directly verified cachestat syscall.
Never rewrite an active run's frozen code/evidence to conceal this limitation.

Selected configuration: 96 clients, 4 GiB native buffer, 16 KiB data pages,
32 KiB WAL segments, 10 us flush interval, default 50 us OS timer slack,
native Std WAL enabled and StdDirect data. Do not impose cgroup MemoryMax
as a substitute for a process-RSS budget: it also charges kernel file cache.
The runner's mistakenly introduced whole-service limit option was removed.

## Discontinued wrong-budget diagnostic (not an engine failure)

Root `/home/ubuntu/axiom-bftree-pilot.20260921.i5hhszjc`.
Unit `axiom-ycsb-native-calibration-bftree-pilot-i5hhszjc.service`, system scope.
Started 2026-09-21T14:28:24Z. Service 4192067, ticks 41130576;
native 4192072, ticks 41130584. Database
`/mnt/nvme1/axiom-bftree-pilot.pf20iwt0/database`.
Same 96/32KiB/10us/50us/native-Std-WAL/4GiB-buffer/16KiB-data-page configuration.
The agent mistakenly imposed MemoryMax=7,838,314,496 and MemorySwapMax=0.
The user clarified RSS-only, so request 2026-09-21T14:30:25Z was bound to
this exact status path/unit/service PID 4192067. The tracked stop guard
returned 0 and verified the service inactive. STOP-REQUEST.json and
STOPPED-RESULT.md preserve the receipt; it never applies to a replacement.
Last complete beat: 45,359,121 inserts / 130 s = 348,916/s. No A, clean
close, snapshot or final HWM. Do not score it or call it an engine failure.
The corrected direct-cachestat observer was frozen into this diagnostic.

Exact source/build packets (root filesystem):
`/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ/build-buffered-wal-20260921`
and `build-buffered-wal-bounded-20260921` in the same parent. Engine binaries
are unchanged between pilots; only observer/runner policy differs.

Current 14:34Z: no benchmark is active; both pilot services are inactive with
MainPID=0. The completed xnzc3_yr pilot is the selected RSS-only result.
Parent 5B remains unfinished. NVMe1 free space is 2,226,509,078,528 bytes,
versus the logged 5B data/WAL/snapshot planning envelope of 3.2-3.6 TB.
Next: resolve scratch capacity by identifying precise retired fixture targets
and obtaining deletion authority, or additional capacity. Keep logged native
buffered WAL, direct data, process-RSS accounting, and the original workload
counts. No more pilot rerun is needed for the RSS-policy correction.
