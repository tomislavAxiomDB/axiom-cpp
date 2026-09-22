# WAL-off file-growth convoy: decision and candidate

2026-09-21, parent objective: fresh 5B / 1B-A WAL-off comparison for Bf-Tree,
Axiom, Splinter and Rocks, original142-byte records and original memory tiers.

Observed:96 clients mostly wait for io_uring completions while80+ I/O workers
wait for XFS IOLOCK. Five seconds contained~373 summed thread-seconds of
IOLOCK waiting. All8,577 exclusive acquisitions with write context in a second
capture started beyond live EOF;18 acquisitions lacked context. These are
thread-time samples, not wall-time shares or a complete throughput attribution.

Dependency: native disk allocator atomically reserves a unique offset;
concurrent writes can arrive out of order beyond EOF; XFS upgrades to exclusive
IOLOCK for zero-gap/EOF handling, holding up independent direct reads/writes.
No tree correctness invariant requires this shared file-growth dependency.

Candidate: Linux fallocate(mode0) AFTER native open initializes its allocator
from empty-file length, BEFORE publishing State to clients. Native allocator,
tree, cache, WAL, memory bounds, I/O backend and shared harness stay unchanged.
One startup allocation syscall; no zero-write emulation or sparse fallback.
Startup duration and allocated bytes are reported. Native allocation is not
changed or made aware of capacity: the benchmark must detect reservation
exhaustion (file length grows past it) and reject the no-growth claim.

Safety invariants: only newly created private regular data file, containing
exactly the native root leaf (4096+page_bytes length) before any client insert;
no existing file, symlink, hard-linked file, raw device, or live-run mutation;
size aligned and representable by off_t; failure closes native tree and retains
diagnostic file. Shared handles must agree on reservation. Native O_DIRECT
descriptors and byte correctness remain verified. Snapshot uses its own file.

Gate:96 clients,1M records,32MiB buffer,512MiB reservation; full CRUD/readback,
ordered scans, deletes, snapshot reopen and no-snapshot close. Check written
extents exceed32MiB, start inside reserved prefix, length never exceeds reserve,
and malformed/conflicting settings fail. Gate is correctness, not speed proof.

Then matched200M/20M-A screen with64GiB reservation, standard142-byte pairs,
96 clients,4GiB buffer,16KiB leaves,4..2048 bounds,IoUringBlocking,WAL OFF,
no snapshots,normal cleanup. Compare existing unreserved 5B run's matched
0..200M progression, CPU and bytes; historical logged control is not a matched
WAL-off A control. No new unreserved control. If improvement persists, launch
fresh full5B/1B-A with sufficient disk reservation and existing RSS7.3GiB guard.
Capture one short identity-bound IOLOCK check to verify mechanism removal.

Stop approval observed19:32:52Z: user "Ok, and what's the RSS of this process?"
answered the explicit question whether to stop this arm and test preallocation.
Exact arm mgp3eryx/A(service79195,ticks42717477,native79203,ticks42717488)
stopped19:33:33Z using tracked helper; inactive/MainPID0 confirmed. Its controller
and bound follower queue became terminal; followers were not launched.
Last complete heartbeat554,878,696/2440s(~227,409/s); this is INCOMPLETE,
not a5B or workload-A score. No payload deleted; prior stop receipt consumed.
New replacement needs a new identity-bound follow-up queue after qualification.

First gate w2f_bm3s failed immediately at19:38:45Z: adapter's zero-length
precondition was too strict. Native creation synchronously allocates/writes
one16KiB root leaf at offset4096, producing20KiB. No record was inserted and no
preallocation occurred. Corrected the check to the exact native initialized
length, retaining all no-overwrite and placement requirements. This was an
adapter precondition failure, not a tree correctness failure or performance run.

Corrected gate lybt516o PASS19:40:57Z:1M standard142-byte records,96 clients,
32MiB buffer,512MiB reserved for each create variant. Data starts at4096;
177,815,552 bytes were written after inserts and242,073,600 after later work,
within the512MiB reservation. Full readback/scans/deletes/snapshot reopen and
no-snapshot cleanup passed. Unit inactive/MainPID0/exit0 and hashes verified.
Tooling24testsPASS. Build frozen on root at
`/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ/build-preallocated-wal-off-20260921`.

COMPLETED screen `/home/ubuntu/axiom-bftree-screen.20260921.2l7o3knw`:
unit `axiom-ycsb-native-calibration-bftree-screen-2l7o3knw.service` plus separate
same-stem `-guard.service`. New scratch
`/mnt/nvme1/axiom-bftree-screen.4dkv7gyx/database`;200M/20M-A,64GiB physically
allocated disk file,4GiB buffer,7.3GiB RSS limit,142-byte records,96clients,
16KiB/4..2048/IoUringBlocking,WALOFF,snapshotOFF. No stop request applies.
The frozen harness starts its load timer before ClientThread calls Init, so
startup preallocation is INCLUDED in load elapsed time and separately logged.

Documentation: Linux fallocate(2) documents space reservation and append-workload
usefulness; XFS xfs_file_write_zero_eof explicitly upgrades IOLOCK and drains
DIO for writes starting beyond i_size. We use mode0 (extend i_size), not
KEEP_SIZE, because merely reserving blocks beyond EOF does not remove the
identified EOF condition. Pinned Bf-Tree README/doc/benchmark search found no
upstream preallocation tuning recommendation. The bounded test now shows a
4.47x matched-prefix load improvement; full5B validation remains in progress.
https://man7.org/linux/man-pages/man2/fallocate.2.html
https://github.com/torvalds/linux/blob/master/fs/xfs/xfs_file.c

Future user-requested evaluation: variable-size keys/values after the current
fixed-size WAL-off comparison. Identical seeded per-key/per-update size traces
for every engine, controlled means/total bytes and bounded uniform plus skewed
or bimodal distributions; report ops/s, bytes/s, latency, RSS and amplification.
Include growing/shrinking updates. Current8-byte uint64be keys and binding
fixed120-byte fields are real constraints to extend/test explicitly; do not
silently flip a generator property for just one engine. This is future work,
not an authorization to change the active fixed-size comparison.

Current full5B arm bwy6tded/A and its newly bound follower queue izya36vk are
running; exact identities and next actions are at the top of WAL-OFF-CAMPAIGN.md.
Small result including30.4411s cleanup and measurement caveats is recorded in
PREALLOCATION-RESULT.json. Do not reuse old stop approval or label disk
reservation as RAM/actual written footprint. No new control or cleanup authorized.
