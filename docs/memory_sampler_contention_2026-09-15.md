# Memory sampling serialized load work

Parent objective: improve 5B load utilization without changing TRLMap geometry,
steady/transient memory bounds, or durability. The reader-buffer reuse candidate
was made diagnostic at 04:34:56Z. No final timing from it is a clean score.

## Demonstrated dependency

An underfilled live snapshot showed flush-sort snapshot allocations and flush
witness allocations waiting on `mmap_lock`, while compaction queues and SST
writers were idle. Off-CPU stacks identified the actual kernel writer-lock wait.
A subsequent 20-second holder/waiter trace identified the routing sampler's
`CaptureRoutingMemory -> ReadProcessMemorySnapshot -> /proc/self/smaps` read
holds, including holds up to 61 ms. Of 12.893 aggregate thread-seconds of printed
writer waits over 1 ms, 12.216 seconds (94.75%) overlapped those sampler holds.
This percentage describes these lock waits, NOT all low-bandwidth time.

The trace's downgrade handling omits the exclusive portion of downgraded
munmap holds; it does not invalidate ordinary smaps read holds or measured
writer acquisition waits. The GDB snapshot pauses the process, so phase
durations straddling attachment are not natural-stall measurements.

At 04:49:23Z, the existing sampler's stop flag was set in the diagnostic process.
The following 20-second trace had no sampler holds and the longest printed
writer wait fell from 93.598 to 6.507 ms. I/O in adjacent 21-second windows rose
from 2.798 to 3.795 GiB/s, but different compaction phases preclude a causal
whole-engine throughput claim. Periodic routing/ledger samples after the flag
change are absent, not zero memory. External CPU/device/RSS sampling continued.

The user's 04:49:33Z stop request was bound only to this exact run; it stopped
at 04:50:08Z (expected exit 143) before the replacement. Last heartbeat was
3.899B inserts, not a completed load or workload A.

## Bounded replacement

`ReadProcessMemoryResidentSnapshot` reads mapping identities and issues
read-only `PAGEMAP_SCAN` calls, each spanning at most 256 MiB of virtual address
space. A fixed 256-region output array (6 KiB) resumes via `walk_end` when full.
There is no per-page bitmap, pinning, prefaulting, write protection, retained
page cache, TRLMap change, or logical-for-physical accounting substitution.

Present shared-zero pages are excluded: naive `mincore` would incorrectly count
them as RSS. Transparent huge pages and private-file COW are covered by tests.
Every VMA uses the existing classifier; categories reconcile to the measured
total. Source names accompany all rows. PSS/private/shared details unavailable
from this interface are marked unavailable (`NA` in the ledger), never zero
measurements. The final settled sample still uses full smaps. The routing
numerator remains Rinne resident bytes + allocated topology + charged live
route scratch; the same denominator and stability gates apply.

The explicit `axiom.memory_sampler=smaps` option retains intrusive diagnostic
mode on older kernels; default `pagemap` requires interface support and fails
clearly if the initial physical snapshot cannot be taken. It never silently
falls back to intrusive periodic sampling. Each snapshot records ioctl count
and worst ioctl wall duration; the routing stream also records total physical
capture time, which the older supplied-snapshot ledger timer did not include.

This is a sampled observation, not an atomic process snapshot. Concurrent VMA
changes remain possible, as with smaps. Migration/device-private entries may
appear as swapped in PAGEMAP_SCAN. Explicit hugetlb allocations are reported
as resident by this interface but separately from Rss by smaps; Axiom/Rinne use
ordinary anonymous mappings (including transparent huge pages), not hugetlb.
The API must not be advertised as universally identical to all smaps fields.

Kernel interface reference:
https://docs.kernel.org/admin-guide/mm/pagemap.html#pagemap-scan-ioctl

## Verification and artifacts

- Unit tests: sparse >256 MiB mappings, output-vector continuation, shared-zero
  pages, MADV_DONTNEED, transparent huge pages, file COW, classification totals.
- `bench/test_ycsb_resident_memory.sh`: small real load/read/cleanup, live
  physical routing samples, explicit unavailable fields, and settled smaps.
- `bench/process_memory_sampling_probe.cpp`: one bounded CPU/memory-only probe;
  all five region RSS oracles matched. Mean sample 16.174 -> 6.355 ms; maximum
  mmap wall 14.806 -> 2.451 ms; mmap P99 histogram bin unchanged. Query maximum
  0.712 ms. This is mechanism evidence, not a DB throughput result; full smaps
  and fixture-only scan scopes differ explicitly in its report.
- Detailed profiles: `/mnt/nvme1/axiom-reader-reuse-diagnostic.Kiwg2PBW`.
- Replacement queue: `/mnt/nvme1/axiom-residency-queue.hmQ11Nif`.
- Replacement result: `/mnt/nvme1/axiom-raw-nvme2-5b-A1b.residency.A2GQlWpo`.

Only the previous synthetic 2 TiB raw prefix was trimmed/reformatted; old logs,
profiles, source and binary archives were retained. The new candidate retains
5B load/16 clients, 1B A/96 clients, 608 MiB pipeline and 64 KiB cache. No fresh
control is authorized or needed. Baseline is the completed coalesced-flush run;
reader-reuse's pre-diagnostic prefix provides an additional qualified early
checkpoint. End-to-end improvement remains to be established by the candidate.
