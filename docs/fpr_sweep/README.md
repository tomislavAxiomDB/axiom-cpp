# FPR-vs-bits head-to-head: TRLMap vs RocksDB

Global false-positive rate under active LSM churn, plotted against index cost
**per physical entry** (space amplification divided out of both systems, so this
is pure index weight — see [../trlmap_k_governor.md](../trlmap_k_governor.md) §7-8).

Global FPR vs the **filter structure only** — TRLMap = entry buffers (incl. the
value payload, which is inseparably part of the structure) + occupancy tables,
**fences excluded**; RocksDB = bloom `filter_size`, **block index excluded** (a
separate structure, like our fences). Asymmetric on purpose: axiom's filter
structure carries routing, RocksDB's does not — its index is a separate thing it
gets to leave out here (this measurement is if anything generous to RocksDB,
dropping ~3.1 b/e of its index).

![FPR vs filter structure only](fpr_plot_filter.png)

The TRLMap stays **at or below** RocksDB across the whole measured filter range
(8→14 b/e) — leaner at matched accuracy (~0.03 mean FP: 12.1 vs 14.0 b/e) and
markedly steeper as bits rise. The two nearly converge near ~8 b/e (0.38 vs 0.44
mean). RocksDB only goes lighter *below* ~8 b/e, where its accuracy is unusable
(>1 wasted probe/lookup) and the TRLMap's value-payload floor keeps it from
needing to follow. RocksDB's per-SST blooms also compound with resident run count
(~18 filters/negative here); the unified TRLMap does not.

(TRLMap sweep extended to p=17% and p=30% — measured 19% / 25% fraction, mean FP
0.26 / 0.38 — to reach the low-bit end of the curve.)

**Full routing structure** — filter + index + fences on both sides (the combined
metadata layer). Here TRLMap's value payload plus fences push its curve right,
but it's still leaner at matched accuracy and far steeper:

![FPR vs full routing structure](fpr_plot_fullstruct.png)

Two-panel — the full-structure axis beside the whole-database axis (both ~855
b/e, data-dominated):

![Accuracy per bit, both axes](fpr_plot.png)

Three standalone views, all from `plot_fpr.py`:
`fpr_plot_filter.*` (filter only), `fpr_plot_fullstruct.*` (filter+index+fences),
`fpr_plot.*` (two-panel + whole-DB).

## Result

Same workload (2M load + 8M churn, 50% updates), same guaranteed-absent probes,
both measured while new SSTs are actively created. Y = mean false positives per
negative lookup (exact and comparable; the "fraction ≥1" saturates near 100% for
low-bloom RocksDB). Neither system ever returns a wrong answer — every false
positive is a wasted probe the on-disk check rejects.

- **Matched index weight (~13.2 b/entry):** TRLMap ~0.02 vs RocksDB 0.17 mean FP — ~8× better.
- **Matched accuracy (~0.03 mean FP):** TRLMap 12.7 b/e vs RocksDB 17.2 b/e — 4.5 b/e leaner.
- **Whole-DB per entry ≈ 855 for both** — identical total footprint; the advantage is free end-to-end.
- RocksDB compounds with resident SST count (~18 per-SST filters checked per negative
  here); the TRLMap is one unified index, so its FPR is identical under churn and at rest.

## Files

| File | What |
|------|------|
| `plot_fpr.py` | Generates `fpr_plot_filter.*` (filter/index only, standalone) and `fpr_plot.*` (both axes) from the inline data points. `venv/bin/python plot_fpr.py`. |
| `sweep_results.txt` | Raw `SWEEP` lines from the run (source of the plotted points). |
| `run_sweep.sh` | Driver: axiom `--test-churn` across FPR targets + rocks across bloom bits. |
| `rocks_fpr.cpp` | RocksDB negative-FPR harness (matched keys/values, bloom-bits sweep, bloom tickers). |
| `fpr_chart.html` | Interactive version (hover, theme toggle) of the same figure. |

## Reproduce

```
# axiom side: build the tree, then per FPR target
axiom-cpp --test-churn --seed 42 --load 2000000 --churn-ops 8000000 \
    --get-threads 8 --governor-fill 0.78 --governor-fpr 0.01   # sweep p

# rocks side (RocksDB 8.9, -lrocksdb):
g++ -O2 -std=c++17 rocks_fpr.cpp -o rocks_fpr -lrocksdb -lpthread -lz -lbz2 -llz4 -lzstd -lsnappy
./rocks_fpr --seed 42 --load 2000000 --churn-ops 8000000 --bloom-bits 10

# or run the whole sweep (edit AX/ROCKS paths at top):
./run_sweep.sh
```
