# L0 staging-dependency fix — result record (2026-09-30)

Branch `fix/l0-staging-dependency` (worktree `/home/ubuntu/axiom-l0-staging-fix`,
uncommitted) on C2 `6aa99bb`. Qualification `/home/ubuntu/axiom-l0fix-qual.20260930.ITlXJELD`:
QUALIFIED, 33/33 gates in legacy and paced, native content + 10M offered, offered-stream
hash 7023220731793515057 (= C2 qualification).

## Defect (C2)

An optional tier-3 fold's compaction-owned TRL lazy migration (level 7) stays open for the
fold's whole body. While it is published, every L0 -> tier-1 claim is rolled back:
1. empty tier-1 birth via `ResizeEmptyLevel` is a shrink (bsp 25 -> 23) that would move the
   migrating level's base (`kMigrationBase`);
2. `PrepareLevelForActiveIncoming` returned `kDeferred` for ANY published migration, even for
   a different level with enough capacity (silent `return false` in the claim).
Diagnostic build `diag/l0-stall` logged the rollback at `ResizeEmptyLevel` 99 times while L0 held
8-16 runs; the first L0 merge was claimed the instant the level-7 migration completed.

## Fix

- merge birth uses `BirthEmptyLevel(..., wait_for_shared_freeze=false)` (base-preserving
  encoding-only birth, same primitive as the L0 generation birth);
- `PrepareLevelForActiveIncoming` defers only for the migrating level itself, a non-lazy
  migration, or genuine growth (single staging namespace);
- a required claim refused behind an owned migration records its owner; that optional job
  then runs unpaced (`kGeometry`). Gate `trl_staging_independence`.

## 1B screens (not 5B evidence), same schedule 200k/350k/500k/350k, /mnt/nvme1

Clean runs only (no concurrent jobs). Order: C2 #1, fix #1, fix #2, C2 #2 (ABBA).
fix #2 and C2 #2 are bracketed with bench/fiocal.sh; C2 #2's before-calibration was
rejected by fiocal's own validity gate (write phase inconsistent, cause unknown).

| phase | C2 #1 / #2 done, rej, Get mean | fix #1 / #2 done, rej, Get mean |
|---|---|---|
| 200k | 35.60/35.77M, 0.41/0.24M, 9.61/6.89 ms | 35.68/36.01M, 0.32/0.00M, 7.29/3.27 ms |
| 350k | 94.99/95.39M, 31.03/30.62M, 248/247 ms | 115.53/114.67M, 10.49/11.35M, 112/111 ms |
| 500k | 24.63/23.95M, 95.36/96.04M, 644/662 ms | 89.65/86.84M, 30.35/33.16M, 176/181 ms |
| r350k | 4.66/4.68M, 121.36/121.34M, 5062/5043 ms | 124.62/123.93M, 1.40/2.09M, 24.2/32.1 ms |
| load | 367.0 / 360.6 s | 399.0 / 379.8 s |

Both C2 runs collapsed (L0 at its 32-run cap, 0 L0 merges during the fold); neither fix run did.

## Load: no fix effect (corrected 2026-09-30)

An earlier reading of the two pairs above (+25.6 s mean) as a load regression was wrong.
The fix's new paths barely execute during load: the perf/budget-v2 build (same fix code;
pressure/budget logic inactive during load) counted 21 merge births = 13 resized (C2 path),
6 already-there, 2 encoding-only, and 0 independent-incoming-ready answers, and its load took
353 s. Loads with effectively identical behaviour span 353-399 s, so single-pair differences
of this size are run-to-run spread on this device, not an effect of the fix.
