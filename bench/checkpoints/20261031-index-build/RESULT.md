# Large online index builds: Axiom against PostgreSQL, InnoDB and MyRocks

M9 "large online-index build rates", measured 2026-10-31/11-01 on the full-scale
order workload without foreign keys (999.56M records; `order_lines` holds
576.6M rows at load). Each arm loads, builds `lines_by_item(i)` on `order_lines`
with nothing else running, checks it, drops it, then rebuilds it online from the
start of the 1,800 s measured window under 96 mixed-workload clients (600 s
warmup), checks it again, closes, reopens and checks again. Each engine's
baseline is its earlier run of the same workload that never had the index:
Axiom `wal-catalog-overlap` r1 (10-30), and the 10-28 PostgreSQL (6 GiB cap),
InnoDB and MyRocks runs. Packets, logs and the comparison JSON are under
`/mnt/nvme1/axiom-index-build.20261030` (`comparison-index-build.json`,
`compare-index-build.py`).

## Results

| Engine (build method) | Idle build, 576.6M rows | Online build | Clients during online build vs baseline | Clients after build vs baseline | Full window commits/s vs baseline | p99 ms vs baseline | Arm |
|---|---|---|---|---|---|---|---|
| **Axiom r2** (parallel backfill, 32 builders, `e62a355`) | **220 s** (2,615.5k rows/s) | **512.5 s** (764.1M rows scanned) | 24,985 vs 55,288 (−54.8%) | 49,410 vs 54,388 (−9.2%) | **42,459.7** vs 54,645.9 (−22.3%) | 11.27 vs 8.00 | PASS |
| Axiom r1 (one batched builder, `883ba8f`) | 2,235 s (258.0k rows/s) | 5,625.8 s (1,800 s under load, rest alone) | 47,976 vs 54,644 (−12.2%) | — | 47,977.7 vs 54,645.9 (−12.2%) | 8.91 vs 8.00 | stopped after online check |
| PostgreSQL (`CREATE INDEX CONCURRENTLY`) | 478 s (1,206.9k rows/s) | 745.5 s | 10,431 vs 21,112 (−50.6%) | 19,236 vs 20,462 (−6.0%) | 15,591.5 vs 20,731.9 (−24.8%) | 52.43 vs 34.60 | PASS |
| InnoDB (`ALGORITHM=INPLACE, LOCK=NONE`) | 1,309 s (440.6k rows/s) | **failed after ≈2,407 s** (MariaDB 1799) | +0.8% (no measurable cost) | — | 10,134.2 vs 10,050.7 (+0.8%) | 31.98 vs 36.70 | FAILED |
| MyRocks (`ALGORITHM=INPLACE, LOCK=SHARED`) | 2,207 s (261.3k rows/s) | 2,350.6 s, writes blocked throughout | 0 commits/s (−100%) | — | 4.2 vs 15,447.7 (−100%) | 41.94 vs 42.99 | PASS |

Index correctness: Axiom's full count (16 read transactions over 64+64 key
ranges) matched exactly after the idle build (576,600,000 entries = rows), after
the online build (1,079,785,710 = rows) and after reopen; r1's serial counts
matched the same way. Competitors used 1,000 sampled per-item probes against the
generated rows (exact at every check that ran); their builds are the vendors'
own code.

## What the numbers say

- Parallel builders made Axiom's idle build 10.2× faster than one builder and
  2.2× faster than PostgreSQL, 5.9× faster than InnoDB and 10.0× faster than
  MyRocks. Online, Axiom finished in 512.5 s against PostgreSQL's 745.5 s.
- Online builds trade build time against foreground throughput differently:
  - Axiom r2 and PostgreSQL both lose about half their client throughput while
    building. In absolute terms Axiom clients still committed 2.4× PostgreSQL's
    rate during the build and 2.7× over the window, at 11.3 ms against 52.4 ms p99.
  - One Axiom builder cost clients 12.2% but took 94 minutes.
  - InnoDB left clients untouched but did not finish: after about 40 minutes of
    sustained writes its online-change log exceeded
    `innodb_online_alter_log_max_size` (128 MiB, MariaDB's default, kept by the
    validated profile) and the `ALTER` aborted with error 1799.
  - MyRocks cannot keep writes running during `ADD INDEX` (`LOCK=NONE` is
    rejected with MariaDB 1845); with `LOCK=SHARED` every client blocked on its
    first write for the full 2,350.6 s build.
- Axiom's online scan re-copies rows that clients already indexed during the
  build (764.1M rows scanned for a table that ended at 1.08B; r1 scanned 1.09B).
  The result is exact; the extra work is not skipped.
- After the build, Axiom's index data enlarges the periodic bottom-tier
  compactions (246 GB / 83 s and a following heavy one in r2; r1 534.7 GB /
  129 s against the baseline's 479.9 GB / 94 s).

## Open questions for the author

1. Should Axiom's online build yield to foreground work (fewer builders while
   clients are active, or letting the existing pressure pacing slow builder
   batches)? r2 shows the cost of 32 unthrottled builders.
2. Should InnoDB be rerun with a larger `innodb_online_alter_log_max_size`? That
   changes the validated competitor profile.
3. Engine: compaction throws `route transfer has no involved entries`
   (`src/compaction.cpp`, `BuildRouteTransientBudget`) after a `DeleteRange` over
   a small key prefix in the sanitizer build; reproduced 2/2 and worked around in
   the relational layer only.

## Other measured facts

- A single Axiom cursor reads one 16 KiB page group at a time (queue depth
  0.69, 92 µs per read, 57–124 MB/s); the serial full count took 1,451 s at
  576.6M rows and 3,164.9 s at 1.12B. Parallel key ranges reduced it to 135.2 s
  and 252.0 s.
- Loads: Axiom 472 s (r2) / 466 s (r1); PostgreSQL 1,965 s (baseline 1,685 s);
  InnoDB 941 s (baseline 1,020 s); MyRocks 578 s (baseline 1,497 s, older loader).
