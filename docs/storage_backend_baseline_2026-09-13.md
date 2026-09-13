# Checkpoint before prewritten-file / raw-device storage backends

User requested a committed Axiom safe point before implementing both storage
backends on September 13, 2026. Canonical repository is `/home/ubuntu/axiom-cpp`.

## Existing engine is already committed

Engine baseline: `dbbaa7a8055ff64cedb94e24f1509a47c9eff8e6`, verified V36 scan
coverage and preterminal folding, incorporating the prior load improvements.
At this checkpoint there are no tracked changes to Axiom src/, include/, tests/,
CMakeLists.txt or its YCSB adapter. Untracked historical prototypes are not
referenced by tracked implementation/build sources and are deliberately not
adopted. Unrelated Splinter thread-cap modifications remain unstaged.

Accepted YCSB binary SHA256:
`ef871bfdeef8ee3271fd2e1f68c604edb65a92f711927310965f13931f40d01f`.

## Verified measurements to preserve

16 load / 96 workload clients, no Axiom data-page cache, unchanged geometry,
608 MiB memtable-pipeline budget, preterminal folds and scan admission enabled.

- Full 2B A/C/D/F suite: 1,534,290 / 388,539 / 1,020,690 / 757,614 top-level
  transactions/s. All four arms passed exact count, error and memory gates.
- Latest fresh 2B load + 500M C repeat: load 3,205,080/s (624.01 seconds),
  C 393,604/s (1270.31 seconds), cleanup 4.71096 seconds, peak RSS
  3,632,660 KiB = 3.464374542 GiB. All count/error/memory gates and exits passed.
- Latest result directory:
  `/mnt/nvme1/axiom-v36-clean-nvme1-2b-C-500m-t96-retry.20260913T214525Z.ThAMGm`.
  Logs retained; synthetic DB retired at user authorization after completion.
- Read-only slow windows persisted after pre-load cleanup/trim: negligible
  writes, no discards, ~282K reads/s with ~311 us block-layer read await.
  Do not claim an established internal SSD mechanism or a backend performance
  win before measuring it.

## Authorized next implementation and invariants

Support a prewritten regular-file backing and a raw block-device backing,
preserving the existing directory-backed mode. Separate logical run identity
from reusable physical allocation. Neither TRLMap's structure, routing-memory
budget nor bounded transient routing inflation may change.

Correctness must retain data/WAL durability, recovery/publication ordering,
reader lifetimes and safe extent reuse. Avoid replacing file-allocation work
with a globally serialized data-I/O/allocator path. Preserve progressive input
reclamation and account for allocator memory and transient disk space.

The independent Splinter 2B-load/500M-C repeat is still running at checkpoint;
monitor it through completion. Do not contend with it using heavy builds or
tests. Rocks was cancelled by the user and must not automatically restart.
Identify exact disposable raw-device test targets before any write/format;
never overwrite mounted NVMe1 or the retained raw NVMe2 comparator implicitly.
