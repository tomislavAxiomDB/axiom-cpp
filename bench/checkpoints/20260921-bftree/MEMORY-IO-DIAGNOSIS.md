# Bf-Tree 5B: unused snapshot machinery causes extra I/O

2026-09-21 16:02Z. Parent objective remains the fresh 5B A-F comparison.
Current A load is running; no benchmark was stopped or reconfigured and no
engine/adapter implementation was changed during this diagnosis.

Run: `/home/ubuntu/axiom-bftree-5b.20260921.pg7e3vdx/runs/A`.
Unit: `axiom-ycsb-postload-native-bftree-a-5b-pg7e3vdx.service`.
Service PID 894 / start ticks 41329726; native PID 902 / ticks 41329737.
Started 15:01:35Z. Controller PID 883, unit
`axiom-ycsb-native-calibration-bftree-sweep-pg7e3vdx.service`.
No stop request exists for either. Historical stop receipts do not apply.

At 3610 seconds: 488,001,488 / 5B inserts, 135,180/s cumulative,
85,273/s last 60 seconds, RSS/HWM 4,682,028 KiB = 4.465 GiB.
Recent data-device traffic about 700 MiB/s read and 665 MiB/s written.
No failed operations or swap; data-file cached residency remains zero.
Kernel WAL cache is separate from the process-RSS budget.

## Memory constraint versus avoidable work

The configured native circular buffer is 4 GiB, not the 7.3 GiB process budget.
The remainder must also accommodate growing page-table/inner-node metadata
and transient memory. Both native validation and physical-address masking
require a power-of-two buffer. A 6 GiB setting is not supported; 8 GiB alone
exceeds the budget. This is an implementation restriction, not a fundamental
argument that more effective memory use is impossible. No native buffer patch
or larger memory budget was silently introduced.

The more actionable issue is the adapter's forced `.use_snapshot(true)`.
`snapshot_on_close=false` only omits the final archive; it does not disable
the native snapshot manager during operations. There are no snapshots in this
campaign. Native defaults do not require enabling snapshot support.

For an insert whose leaf has no mini-page, the native chain is:

1. Reserve a CPR snapshot guard, including in the REST phase.
2. `mini_page_op.rs:506-510` loads the 16 KiB base page mutably **before**
   testing whether the snapshot version needs updating.
3. `TmpBuffer::as_leaf_node_mut` sets dirty unconditionally, even if that
   version test is false.
4. Create the small in-memory mini-page and apply the insert. Preserve the
   temporary buffer (`create_cache_page_loc` changes only the mapping).
5. Native append-and-wait WAL completion occurs under the leaf lock.
6. `LeafEntryXLocked::drop` writes the dirty 16 KiB page, then releases the lock.

Thus admitting a buffered write causes an extra full-page read and write
without any snapshot-version change. Disabling supported native snapshot
machinery avoids this path when no snapshot is requested. WAL remains enabled;
the already disclosed incomplete upstream WAL recovery does not become complete.
Necessary eviction/merge I/O remains and the speedup is not measured yet.

## Live evidence, not only source suspicion

Persistent evidence root:
`/home/ubuntu/axiom-bftree-memory-diagnosis.20260921.ehSC8ncz`.
`count_io.bt` counts at the actual mutable-base-read call instruction and at
the following snapshot-phase/version check, plus actual data/WAL syscalls.
The five-second trace completed successfully with kernel-aggregated counters,
no per-event stack streaming, and no reported errors/losses. Its absolute
rates are instrumentation-affected and are not scored throughput.

Observed counts:

- Data reads, fd 8 / 16,384 bytes: 237,288.
- Mutable base reads from snapshot admission, caller offset 0x59d76: 120,584,
  approximately 51% of observed data reads.
- Mutable base reads from mini-page merging, caller 0x5920e: 110,395 (~47%).
- Completed snapshot checks: 118,193; ALL phase REST / page version NOT older.
- Data writes, fd 8 / 16,384 bytes: 225,223.
- Buffered WAL writes, fd 7 / 32,768 bytes: 63,466.
- Full-page promotions: no probe hits. That candidate is not supported for
  this window and must not be presented as its dominant cause.

Attachment/detachment boundaries and calls in flight make these counts
approximate relative shares, not exact conservation totals. The extra
writeback is established by the source/lifetime chain; the trace does not
separately classify every data write or measure elapsed wait-time shares.

Binary SHA256: `541b49fd7a8e5643cd071b68e7d88a4585889dd4fd283091051f2d0ac2ffcc40`.
PIE base during capture: `0x5d9111aa6000`. Probe offsets and PID are specific
to this binary/process. Do not reuse this script blindly after a replacement.

The initial perf syscall stack capture was unusable quantitatively: 85.42%
reported sample loss and inadequate callchain coverage. It is explicitly
rejected, not evidence for the percentages above. Its original 987 MB capture
was losslessly compressed to 73.5 MB (`io-calls.data.gz`), keeping root free
space above the controller reserve. The bounded captures temporarily interfere
with the ongoing run; exclude those intervals from steady-throughput claims.

## Next action and acceptance

Recommend passing supported native `use_snapshot(false)` for this explicitly
disposable/no-snapshot campaign, retaining snapshot support for the normal
snapshot/reopen test and preserving WAL, direct data I/O, 96 clients, row
semantics, 4 GiB buffer, and the 7.3 GiB whole-process RSS/HWM budget.
Verify byte-complete CRUD/scans and the disappearance of this I/O path, then
evaluate the candidate past the already observed ~500M scale. Reuse this
existing control; do not launch a new control or a competing benchmark.

Replacing the active load requires a NEW user stop/restart decision bound to
the exact current statuses, units, PIDs and request timestamp. No such request
has been received. Keep the current detached queue intact in the meantime.
