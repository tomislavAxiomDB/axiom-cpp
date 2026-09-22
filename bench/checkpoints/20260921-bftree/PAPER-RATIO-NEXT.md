# Bf-Tree paper-ratio memory request, 2026-09-22

User asked for another Bf-Tree run at the paper's approximately 30% memory/data
ratio after all WAL-off Axiom/Rocks/Splinter runs completed.
User approved the narrowly scoped capacity change and database-payload
retirement on 2026-09-22. Implementation and focused validation are complete;
the fresh222GiB candidate completed foreground5B load and1BA, then was explicitly
stopped during cleanup on2026-09-22. See the final stop status below.

## Ratio and units correction

Paper section 6.1 says 200M initial 32-byte records and "2GB" cache:
https://www.vldb.org/pvldb/vol17/p3442-hao.pdf

Pinned upstream ca6130715eeba872682747852b5da2cde32838aa benchmark/bench_e2e.toml
uses memory_size_mb=2048 for overall/scalability, record_cnt=200000000,
key_len=16. benchmark/src/bench_e2e.rs:56 multiplies MB by1024*1024.
Thus that runner's actual cache is2GiB, ratio33.554432% of6.4GB logical data,
not31.25% (the earlier handoff used decimal2GB). At5B*142B=710000000000 bytes
(661.239027977GiB), the exact scaled native buffer is221.875GiB
(238236467200 bytes). Rounded222GiB is33.5733%;208GiB would be31.4561%,
matching the earlier approximate decimal interpretation, not the runner.
This matches memory ratio only, not the paper's record size, hardware, kernel
polling, warm-up or best-of-five methodology.

## Exact constraints and proposed action

Current build enforces power-of-two buffers in native config.rs:449,
circular_buffer/mod.rs:416 and C++ adapter bftree_db.cc:193. Native ring
indexing uses addr & (capacity-1) at circular_buffer/mod.rs:571 and607.
Removing the validation alone would be incorrect. A capacity-support patch
must retain the bitmask path for existing power-of-two sizes and correctly
handle non-power-of-two wrap/alignment/eviction, with focused regression,
concurrency and adapter correctness tests before the large candidate.
Preserve allocation/reclamation and memory invariants; label modified build.
Approved implementation adds metadata-aligned modulo wrapping while retaining
the mask fast path. Native patch is explicitly labeled aligned_buffer_capacity.

Host total RAM247.718GiB, available241.26GiB, swap0 at03:18Z. Stock256GiB
buffer cannot fit;128GiB is only19.3576% of our logical data. Proposed target
222GiB buffer with236GiB process-RSS guard, retaining room above the prior
64GiB run's6.49GiB measured non-buffer HWM and room for host processes.
Recheck actual host/cgroup headroom before launch; don't use swapping.

NVMe1 free910938767360 bytes (~848.38GiB), below the established1.25TiB
startup file reservation plus safety floor. Candidate retirement target is
ONLY the completed WAL-off Rocks database directory:
`/mnt/nvme1/axiom-5b-af64-data.rocks-A.Y8E3XO74/db`.
Read-only identity: directory,dev66310,inode292036516,uid1000;
allocated793501995008 bytes. Its exact USER service
axiom-ycsb-range-e-waloff5b-rocks-A-20260922T004357Z-Y8E3XO74.service
is inactive/dead,MainPID0,Result=success; full run and final hashes PASS.
All results remain at
`/home/ubuntu/axiom-rocks-wal-off-5b.20260921.fvi6h1c2/runs/rocks-A.Y8E3XO74`.
Retired after fresh user approval, identity/no-owner checks and successful
completed-result hash verification. Every non-SST database file, including the
native LOG, is preserved in retired-database-metadata-20260922.tar.gz alongside
the untouched results. See DATABASE-RETIRED-20260922.md there. Available scratch
after retirement is1703888465920 bytes; no benchmark was stopped.

Next: finish native and96-client CRUD/scan/snapshot-reopen checks, freeze the
patched build, then fresh5B load/1B A with96clients,WAL off,16KiB leaves,
the existing1.25TiB startup fallocate and other64GiB-run settings unchanged.
Reuse completed64GiB result as baseline; no fresh control authorized. Normal
cleanup, error/count checks and whole-process HWM remain acceptance criteria.
No old stop request applies; create a new frozen tracked run identity.

## Stopped candidate, 2026-09-22

Root: `/home/ubuntu/axiom-bftree-5b.20260921.q0otjcbk`
Controller: `axiom-ycsb-native-calibration-bftree-sweep-q0otjcbk.service`
Arm: `runs/A`, system unit `axiom-ycsb-postload-native-bftree-a-5b-q0otjcbk.service`
Read each tracked-service.status for current timestamp/PID/start-ticks before
any lifecycle action. User requested kill cleanup at04:33:46Z. The identity-bound
guard succeeded; original arm/controller and native processes are gone.
Foreground load1927460/s and A1578200/s completed, but cleanup did not. Observed
native HWM237393548KiB. This is NOT a fully validated/normal-exit result.
Results, native logs, STOP-REQUEST.json and STOPPED-RESULTS.json are retained.
The next active requested experiment is Axiom8x memtables/pipeline; see
`../20260922-memtable8x/README.md`. Never reuse this stop for its replacement.

Native binary SHA256:
`a002639a42a4d386d73a19933fe4139f613111d613159c9e1c3e30ded8c5edf3`
Frozen rebuild packet:
`/home/ubuntu/axiom-bftree-prep.20260921.QFKH9YQQ/build-aligned-buffer-capacity-20260922`
96-client non-power-of-two gate:
`/home/ubuntu/axiom-bftree-gate.20260921.1oslxp__` (PASS, final hashes PASS).
See ALIGNED-BUFFER-CAPACITY.md for implementation and84-PASS/1-unsupported-
polling-test full native result. All38 controller tests PASS.
