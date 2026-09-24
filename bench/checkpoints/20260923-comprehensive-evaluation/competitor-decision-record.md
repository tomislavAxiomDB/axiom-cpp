# Initial mixed-workload competitor runs

Update2026-09-23T21:49Z: guarded Rocks successor queued, root
/home/ubuntu/axiom-eval-rocks-mixed.20260923.1fz8xmn_,
unitaxiom-ycsb-eval-rocks-mixed-1fz8xmn-.service, PID1789805.
Five coordinator/profile/validator tests each PASS. Frozen exact Splinter full
identity must complete/validate before advancement. Then waits for1.5TiBfree
scratch before10M+20M qualification and fresh5B+1B mixed. No engine changes,
automatic stops/retries or database deletion. Prepared binary/flags unchanged;
the coordinator is read-only while waiting and holds no device lock.
Next storage action only after Splinter finishes: reverify/retire inactive BFtree
DB below. File inode2959588226 differs from spec's parent inode2959588225;
both are ondevice66310. No deletion has occurred as of this update.

Update2026-09-23T21:42Z: replacement Splinter queue ltt6e84k advanced after
the exact Axiom predecessor completed/validated21:38:40Z. Its10M+20M native
qualification passed at923,610mixedtx/s (not a representative5B result).
Full fresh5B+1B mixed is now loading, root
/home/ubuntu/axiom-eval-splinter-mixed.20260923.ltt6e84k/runs/mixed,
unitaxiom-ycsb-eval-splinter-mixed-ltt6e84k-mixed.service,start21:40:21Z,
runner1787233/ticks61002328,native1787543/ticks61008571,wrapper1787540.
Same6GiBcache,20load/96workload clients,WALoff; no stop request applies.
Full exact identity is preserved in ACTIVE.md and tracked-service.status.
Rocks mixed remains missing; prepare its guarded successor without heavy work
or deletion during measured Splinter intervals. Parent remains unfinished.

Update 2026-09-23T20:49Z: the original Axiom static queue and its Splinter
follow-up halted when the user stopped the old M1 baseline. Neither has restart
authority. A new Splinter follow-up can bind to the exact currently running
foreground-byte-policy full candidate instead, with frozen start/PID/tick
identities and candidate hash. It waits for successful native completion,
validation, inactive processes and restored permissions before qualification;
failure, disappearance, replacement or stopped status refuses advancement.
Six coordinator tests and five competitor profile/validator tests PASS.
This schedules a missing competitor, not another Axiom control. Existing
Splinter engine configuration remains unchanged; the old packets stay immutable.

Parent plan: docs/evaluation_plan_2026-09-23.md. Preparation only as of
2026-09-23T19:47Z; no competitor started and no active run modified.

Question: under the same synthetic operation distribution, how do the previously
qualified, tuned primary engines perform, including cleanup and total RSS?
Reuse existing native builds/settings; do not restart engine tuning or silently
present unequal achieved memory footprints as matched-RSS experiments.

RocksDB baseline:
`/home/ubuntu/axiom-rocks-wal-off-5b.20260921.fvi6h1c2/runs/rocks-A.Y8E3XO74`.
Build: `/home/ubuntu/axiom-rocks-wal-off-build.20260921.3bf400ox`.
YCSB SHA d474b371c4184ccbcb5624cb856555506aee170f33cf1bf89d91dcad41dc4656.
Reuse meta_direct_microcache, 64KiB data cache, 4KiB blocks/alignment, native
preloaded index/filter metadata, 128MiB write buffers, eight maximum buffers,
16 background jobs, four subcompactions, unlimited descriptors, pipelined writes,
WAL off, direct reads and flush/compaction I/O, drain-on-cleanup; 16/96 clients.
The new common static validator already supports exact M1 counts for Rocks.

Splinter baseline:
`/home/ubuntu/axiom-splinter-wal-off-A-5b.20260921.0jmn41s8`.
YCSB SHA 382e176cd5192a27bcaa2a44db7c095da3b234d3951d81051818be44b335095f;
library SHA f78eafea0a8fa8925b62d577f750e2d2a20217f494d72f74673ee3272d7c0cfe.
Reuse 6GiB unified cache, 192MiB memtable, 4352MiB checkpoint setting (WAL off),
4KiB pages, 128KiB extents, fanout8, I/O QD256, 26 filter-hash bits, direct I/O,
no scan prefetch, 128-thread-capacity build. Preserve tuned 20 load/96 workload
clients, load/run background workers32/16 plus two memtable workers. Explicitly
report the load-client difference versus Axiom/Rocks; workload clients match.
Its adapter closes/reopens between load and run to change workers. Include that
transition separately and end-to-end. Do not silently remove it from accounting.
Extend its validator with common exact M1 logical-count reconstruction; preserve
all native profile, error, phase-order, transition and cleanup checks.

Both need a short fresh native M1 qualification before 5B, then 1B logical mixed
operations. Same 8-byte uint64be keys and 120-byte generator field plus common
serialization, hashed insertion, Zipfian requests, uniform scans1..100. Frozen
drivers use independently random-seeded streams, not identical request replay.

Storage: Splinter reuses the identity-checked NVMe2 disposable raw extent only
after the current full Axiom queue completes. Rocks uses NVMe1 XFS and needs its
existing 1.5TiB free-space preflight. A known old disposable BF-Tree file is
`/mnt/nvme1/axiom-bftree-5b-q0otjcbk-A.dujy42j6/database` (1,374,389,534,720B),
with source/results/stopped evidence on root in the q0otjcbk campaign above.
It was user-stopped during cleanup on2026-09-22. Before retiring that file,
reverify exact inode/device, manifest, inactive unit/process identities and no
open users. No deletion during the current measured run; never delete logs.

Next: finish the active Axiom queue; qualify guarded competitor runners and their
count/profile validators; reclaim only verified inactive database storage while
idle; run competitors serially and preserve all results on root EBS. Larger
matched-total-memory curves and seeded common-driver stages remain separate.
