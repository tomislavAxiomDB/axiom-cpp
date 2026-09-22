# Exact, non-power-of-two Bf-Tree buffer budgets

User-approved change, 2026-09-22. Upstream remains pinned to
ca6130715eeba872682747852b5da2cde32838aa; new native patch is
`third_party/YCSB-cpp/bftree/patches/0003-aligned-buffer-capacity.patch`.
Previous native patches and all completed experiment artifacts are unchanged.

## Scope and invariants

Two bitmask wrap calculations required power-of-two capacities. Both now use
one inline physical-offset helper. Existing power-of-two buffers retain the
mask path; other capacities use modulo. Capacity is immutable and exact: no
rounding or hidden extra buffer. The only additional state is one usize mask.

Native capacities must be nonzero, allocation-metadata aligned, representable
as a 4096-aligned allocation layout, and satisfy existing leaf-page minimums.
Metadata alignment keeps every allocation/header and wrap-padding tombstone
aligned. Existing tiny cache-only buffers remain supported. The YCSB adapter
accepts capacities >=1MiB in 4096-byte multiples and rejects overflow.

No tree algorithm, free-list policy, eviction lock/publication/reclamation
ordering, page geometry, WAL, I/O backend, snapshot format or cleanup change.
Snapshots already record the exact capacity and reconstruct fresh ring state.
Both adapter telemetry and frozen manifests identify aligned_buffer_capacity.

## Verification

Native wrap/eviction/free-list tests: 6/6 PASS. Tests exercise mask/modulo,
exact-boundary mapping, more than 100 wraps, full-byte preservation, pointer
alignment/range, live allocation uniqueness, occupancy <= exact capacity,
and complete drain. Config tests cover 221.875GiB/222GiB without allocating
those budgets, plus zero, undersized, unaligned and overflowing inputs.
Concurrent native CRUD now covers 8192/12288/20480-byte rings.

Full native library run: 84 PASS, 1 host-incompatible polling-I/O test FAIL.
The failing test is fs::io_uring_vfs::tests::test_read_write_operations, which
uses the polling backend and receives CQE -95 (EOPNOTSUPP); NVMe1 io_poll=0.
The emitted "File exists" text is stale errno, not the CQE error. This
test is not reported as passing or silently removed. The candidate uses
IoUringBlocking, exercised by the adapter gate. All buffer, concurrent CRUD,
stress, tree, scan, WAL and snapshot tests in that run passed.

Controller/validator regression suite: 38/38 PASS, including exact 222GiB
buffer/236GiB RSS policy, rejection of missing patch/ungated capacities, old
profiles, operation counts, WAL policy, direct I/O, and PID-bound stops.

96-client gate: /home/ubuntu/axiom-bftree-gate.20260921.1oslxp__
PASS create/update/delete/full-byte readback/ordered scans, clean snapshot
reopen, and snapshot-disabled operation. 1M standard 142-byte logical pairs,
3MiB non-power-of-two ring, 16KiB leaves, IoUringBlocking direct data, WAL off,
512MiB startup reservation. Over225MiB written beyond the tiny buffer;
descriptor and reserved-prefix checks PASS. All completed hashes PASS.

Build/test logs:
/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ/capacity-validation-20260922

## Performance acceptance

This change enables a capacity, not a claimed speedup. Run one fresh5B load
and1B workload A with96clients,222GiB buffer,236GiB RSS watchdog, no swap,
WAL/snapshots off,1.25TiB startup fallocate. All other settings remain those
of the completed64GiB run. Reuse that run, not a new control. Require full
counts, no missing/failed operations, direct-I/O evidence, normal cleanup,
whole-process HWM and final validation. Report this as a modified Bf-Tree
memory-scaling experiment, not an equal-memory comparison or paper reproduction.
