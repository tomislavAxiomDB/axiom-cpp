# Visibility prototype decision

Parent: M3-M8 semantic functionality and performance; historical optimization is
complete. This experiment does not complete M3 or the parent objective.

The active candidate is g4ogsit5, native PID 2161911 (start ticks 164263225),
service axiom-ycsb-eval-static-phases-growth-g4ogsit5-axiom-on.service,
started 2026-10-05T20:29:21Z. No stop request has been received.

Observed 2026-10-05T20:39Z: the load is about 1.66M inserts/s. Comparing the
existing recorded intervals from approximately 100M through 600M inserts:

| Metric | Candidate | v4 clr6tdyu | v4 vdpeyybi |
|---|---:|---:|---:|
| Inserts/s | 1,668,966 | 3,460,563 | 3,438,750 |
| Native Insert mean, us | 8.562 | 3.354 | 3.480 |
| Process CPU us/insert | 10.205 | 5.747 | 5.777 |
| Kernel CPU us/insert | 4.698 | 1.278 | 1.271 |
| Device read GB/s | 1.017 | 1.895 | 1.887 |
| Device write GB/s | 1.326 | 2.499 | 2.487 |

These are matched count intervals, not final load results or an isolated
visibility ablation. The candidate also has typed records, Delete, historical
memtable support and current-main changes. No new controls were launched.

Dependency: admission -> sequence reservation -> WAL -> memtable publication ->
release writer hazard -> CompleteAndWait -> acknowledgement. A later finisher
scans all writer slots under State::mutex. If a hole remains, it sleeps under
wait_mutex, and completions notify_all under that same mutex. The user-visible
requirement is atomic visibility and read-after-write; the particular global
mutex/condition-variable dependency is an implementation choice. Get/Scan do
not yet consume the prefix, and atomic Database::Write is not yet implemented.

Competing causes are writer coordination, typed-record CPU/byte overhead, and
I/O/admission changes. The existing counters show much higher kernel CPU per
insert and less device traffic; they do not attribute kernel work to a caller.

Next discriminating check: one bounded CPU profile of the active candidate,
with recorded start/end, sample loss and usable caller coverage. If mutex/futex
work under write completion accounts for the excess, replace that coordination
before implementing batch readers. If encoding or I/O dominates, follow that
specific caller instead. Do not infer a wait owner from a wait-site name alone.

The current lock-based design is not accepted for ordinary writes. A replacement
must preserve Delete GC coverage, acknowledged-write visibility, atomic batches,
bounded per-writer/reader memory and fixed TRLMap memory bounds. It needs a
deterministic delayed-writer test, existing semantic/recovery gates and the
representative performance gate. No performance gain is established yet.

## Attribution and correction, 2026-10-05T20:47Z

One 49 Hz CPU-clock capture ran 20:40:14-20:40:24Z, covering monotonic
1643222.158849-1643232.148228. It recorded 7,133 samples with zero lost samples:
`/mnt/nvme1/axiom-visibility-g4ogsit5-cpu.data`. The measured run includes this
10-second diagnostic interval; do not describe it as entirely uninstrumented.
Decoded stacks, register-bearing leaves, self report and disassembly share that
prefix on NVMe. No benchmark was stopped, restarted or reconfigured.

Foreground DWARF stacks did not unwind; all 4,976 ycsb samples lacked user
caller frames. Kernel stacks and saved user registers are usable. Attribution
uses the futex address in the saved syscall argument, not an invented stack:
all 60 sampled State::Refresh instructions have this=0x7e103c0028e0. Its
disassembly locks the mutex at offset zero. WriteRecord's completion sequence
locks State+0x68 and calls notify_all on State+0x90. The source agrees.

Of 2,456 kernel stacks containing futex work, 2,028 have the first syscall
argument 0x7e103c002948 (completion wait mutex), and 368 have 0x7e103c0028e0
(registry mutex). Those two addresses account for 2,396/7,133 = 33.59% of all
sampled CPU time. Another 34 target the condition-variable words. This establishes
the added synchronization as a major cost; it does not isolate every contribution
to elapsed throughput or predict the exact recovery after removal. No second
profile or control run is needed to select this correction.

The working source now removes cached-prefix publication, waiter tracking,
condition-variable broadcasts and CompleteAndWait. Single Put/Delete completes
its existing per-writer reclamation reservation after installing its record.
Get/Scan already resolve latest installed sequence and do not use the rejected
prefix. Database::Write/snapshots are still unavailable; this change does not
claim their atomicity. The batch visibility design must be settled and measured
before exposing them; do not put this barrier back under another name.

The Delete concurrency regression now requires a Delete to acknowledge and be
readable while an older writer is deliberately stopped, then checks that GC
retains its tombstone through flush, the late publication and clean reopen.
Domain tests retain concurrent GC coverage and lease lifetime checks. These
edits are UNBUILT/UNTESTED while the frozen candidate holds the benchmark lock.
Source whitespace checks pass. Next executable verification after the lock is
released: build test_write_sequence_domain, test_database_delete and
test_database_scan; run the corresponding focused CTest cases under the lock.

The pre-correction source is preserved at
`/mnt/nvme1/axiom-visibility-g4ogsit5-rejected-source.tar`, SHA256
`7c4cdbb4659fdad4e98a946c321faa8d906848511fae04f0143b8f7e7ced82d3`.
The running qualified binary remains unchanged. At 20:47Z it had loaded
1,685,279,001/5B, cumulative 1,648,756/s, latest minute 1,744,704/s.

## Explicitly stopped, 2026-10-05T21:02:38Z

The author explicitly requested stopping and rerunning without the barrier.
The request is recorded in the campaign root as
`stop-request.20261005T210238Z.json`, bound to status/unit/MainPID 2161749 above.
`bench/stop_tracked_ycsb_run.sh` accepted that exact identity and stopped it.
The native status is FAILED/143 with permission_restore=PASS at 21:02:53Z;
both native and coordinator units are inactive and all recorded PIDs are gone.
The coordinator recorded HALTED, automatic_retry=false.

Last load sample: 2,910,440,260 inserts at elapsed 1,942.291171s,
1,498,457/s cumulative and 1,748,891/s over the last minute. This is a partial
load diagnostic, not a validated full-run result. Preserve its original status
and logs. No stop authorization carries to the corrected replacement.

The corrected source passed build/tests-22 (writer reservations, Delete, Scan;
3/3 in 10.36s). Qualification and authorized rerun are tracked in
`../20261005-point-writes/DECISION.md`; the parent M3-M8 objective continues.
