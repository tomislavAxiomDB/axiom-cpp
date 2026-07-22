import os
HERE = os.path.dirname(os.path.abspath(__file__))
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.ticker import LogLocator, FuncFormatter, MultipleLocator

# --- data (per physical entry) ---
# index 0 routing (filter+index), 1 wholedb, 2 mean_fp, 3 setting, 4 filter-only.
# TRLMap filter-only = buffers (incl. value payload) + occupancy tables, fences
# EXCLUDED. RocksDB filter-only = bloom filter_size, block index EXCLUDED.
AX = [
    (14.699, 853.83, 0.00394, "fill-only", 14.055),
    (13.704, 853.83, 0.01677, "p=1%",      13.059),
    (12.702, 853.83, 0.03327, "p=2%",      12.057),
    (11.702, 853.83, 0.06640, "p=5%",      11.057),
    (10.686, 853.83, 0.13301, "p=10%",     10.041),
    (9.698,  853.83, 0.26334, "p=17%",     9.053),
    (8.690,  853.83, 0.38445, "p=30%",     8.045),
    (7.123,  853.83, 1.25522, "rate 0.9",  6.478),
]
RK = [
    (7.171,  852.51, 2.832,   "4-bit",   4.000),
    (9.175,  854.41, 1.144,   "6-bit",   6.001),
    (11.174, 856.39, 0.441,   "8-bit",   8.001),
    (13.173, 858.42, 0.171,   "10-bit", 10.001),
    (15.175, 860.34, 0.0756,  "12-bit", 12.000),
    (17.171, 862.46, 0.0325,  "14-bit", 14.001),
]

AXIOM = "#eb6834"
ROCKS = "#2a78d6"
INK   = "#111111"
INK2  = "#555350"
GRID  = "#e6e4de"

plt.rcParams.update({
    "font.family": "sans-serif",
    "font.sans-serif": ["DejaVu Sans"],
    "font.size": 10,
    "axes.edgecolor": "#c9c7c0",
    "axes.linewidth": 1.0,
    "text.color": INK, "axes.labelcolor": INK2, "xtick.color": INK2, "ytick.color": INK2,
    "figure.facecolor": "white", "axes.facecolor": "white",
})

fig, (axA, axB) = plt.subplots(1, 2, figsize=(12.4, 5.4), gridspec_kw={"width_ratios": [1.7, 1.0]})
fig.subplots_adjust(left=0.065, right=0.975, top=0.82, bottom=0.12, wspace=0.20)

def plot_series(ax, data, xi, color, marker, ls, label, fill):
    xs = [d[xi] for d in data]
    ys = [d[2] for d in data]
    ax.plot(xs, ys, ls=ls, color=color, lw=2.2, zorder=3,
            marker=marker, ms=7.5, mfc=fill, mec=color, mew=2.0, label=label)
    return xs, ys

for ax in (axA, axB):
    ax.set_yscale("log")
    ax.set_ylim(0.0028, 3.6)
    ax.grid(True, which="major", color=GRID, lw=1.0, zorder=0)
    ax.grid(True, which="minor", color=GRID, lw=0.5, alpha=0.5, zorder=0)
    ax.axhline(1.0, color=INK2, ls=(0, (2, 4)), lw=1.0, alpha=0.6, zorder=1)
    ax.set_ylabel("mean false positives / negative lookup", color=INK2)
    for s in ("top", "right"):
        ax.spines[s].set_visible(False)

# Panel A: routing b/e
plot_series(axB, RK, 1, ROCKS, "s", (0, (6, 4)), "RocksDB (per-SST bloom + index)", "white")
plot_series(axB, AX, 1, AXIOM, "o", "-", "TRLMap (unified quotient-maplet)", "white")
plot_series(axA, RK, 0, ROCKS, "s", (0, (6, 4)), "RocksDB (per-SST bloom + index)", "white")
plot_series(axA, AX, 0, AXIOM, "o", "-", "TRLMap (unified quotient-maplet)", "white")

axA.set_xlim(6.2, 18.6)
axA.xaxis.set_major_locator(MultipleLocator(2))
axA.set_xlabel("routing / filter-structure bits per entry", color=INK2)
axA.text(0.5, 1.055, "Global FPR vs routing-structure cost", transform=axA.transAxes,
         ha="center", fontsize=13.5, fontweight="bold", color=INK)
axA.text(0.5, 1.01, "lower-and-left is better  ·  the same absent-key workload, both under active churn",
         transform=axA.transAxes, ha="center", fontsize=9.5, color=INK2)
# direct labels
axA.annotate("TRLMap", (14.699, 0.00394), color=AXIOM, fontweight="bold", fontsize=11,
             xytext=(8, -2), textcoords="offset points", va="center")
axA.annotate("RocksDB", (17.174, 0.0319), color=ROCKS, fontweight="bold", fontsize=11,
             xytext=(8, 0), textcoords="offset points", va="center")
axA.text(axA.get_xlim()[1]-0.2, 1.05, "1 wasted probe / lookup", ha="right", va="bottom",
         fontsize=8.5, color=INK2)
# iso-bit callout at 13.2 b/e
axA.annotate("", xy=(13.2, 0.173), xytext=(13.2, 0.022),
             arrowprops=dict(arrowstyle="<->", color=INK2, lw=1.1))
axA.text(13.0, 0.062, "same 13.2 b/e:\n≈8× fewer FP", ha="right", fontsize=9.5, color=INK, fontweight="bold")

# Panel B: whole-DB b/e (zoomed)
axB.set_xlim(848, 865)
axB.xaxis.set_major_locator(MultipleLocator(5))
axB.set_xlabel("whole-database bits per entry", color=INK2)
axB.text(0.5, 1.055, "vs whole-database cost", transform=axB.transAxes,
         ha="center", fontsize=13.5, fontweight="bold", color=INK)
axB.text(0.5, 1.01, "same ~855 b/e — the KV data dominates",
         transform=axB.transAxes, ha="center", fontsize=9.5, color=INK2)

axA.legend(loc="lower left", frameon=False, fontsize=10, handlelength=2.4)

fig.suptitle("Accuracy per bit: TRLMap quotient-maplet vs RocksDB blooms  ·  cost charged per physical entry (space-amp divided out)",
             x=0.065, ha="left", y=0.965, fontsize=11.5, color=INK2, fontweight="normal")

fig.savefig(os.path.join(HERE, "fpr_plot.png"), dpi=170)
fig.savefig(os.path.join(HERE, "fpr_plot.pdf"))

# --- standalone: FPR vs FILTER STRUCTURE ONLY (fences/index stripped) ---
# TRLMap = buffers (incl. value payload, inseparable) + occupancy tables, no
# fences. RocksDB = bloom filter_size only, no block index. Asymmetric on
# purpose: axiom's filter structure carries routing, rocks' does not (its index
# is a separate structure it gets to leave out here).
figF, ax = plt.subplots(figsize=(9.6, 6.4))
figF.subplots_adjust(left=0.095, right=0.965, top=0.86, bottom=0.11)
ax.set_yscale("log"); ax.set_ylim(0.0028, 3.6)
ax.grid(True, which="major", color=GRID, lw=1.0, zorder=0)
ax.grid(True, which="minor", color=GRID, lw=0.5, alpha=0.5, zorder=0)
ax.axhline(1.0, color=INK2, ls=(0, (2, 4)), lw=1.0, alpha=0.6, zorder=1)
for s in ("top", "right"):
    ax.spines[s].set_visible(False)
plot_series(ax, RK, 4, ROCKS, "s", (0, (6, 4)), "RocksDB — bloom filter only (index excluded)", "white")
plot_series(ax, AX, 4, AXIOM, "o", "-", "TRLMap — buffers + tables (fences excluded)", "white")
ax.set_xlim(3.0, 15.4); ax.xaxis.set_major_locator(MultipleLocator(2))
ax.set_xlabel("filter structure — bits per physical entry", color=INK2)
ax.set_ylabel("mean false positives / negative lookup", color=INK2)
figF.suptitle("Global FPR under churn vs FILTER structure only",
              x=0.095, ha="left", y=0.975, fontsize=15, fontweight="bold", color=INK)
ax.text(0.0, 1.055, "per entry, space-amp out  ·  TRLMap: buffers+tables (no fences)  ·  RocksDB: bloom only (no index)",
        transform=ax.transAxes, ha="left", fontsize=9, color=INK2)
ax.annotate("TRLMap", (14.055, 0.00394), color=AXIOM, fontweight="bold", fontsize=12,
            xytext=(9, -1), textcoords="offset points", va="center")
ax.annotate("RocksDB", (14.001, 0.0325), color=ROCKS, fontweight="bold", fontsize=12,
            xytext=(9, 2), textcoords="offset points", va="center")
ax.text(15.3, 1.05, "1 wasted probe / lookup", ha="right", va="bottom", fontsize=8.5, color=INK2)
# matched-accuracy callout (mean ~0.033): axiom 12.06, rocks 14.00
ax.annotate("", xy=(12.057, 0.0333), xytext=(14.001, 0.0333), arrowprops=dict(arrowstyle="<->", color=INK, lw=1.2))
ax.text(13.0, 0.026, "same accuracy:\n~2 b/e leaner", ha="center", va="top", fontsize=9.5, color=INK, fontweight="bold")
# range note: axiom is at-or-below rocks across the whole measured filter range
ax.annotate("TRLMap is at-or-below RocksDB\nfrom ~8 to 14 b/e. The curves cross\nnear ~7 b/e: below it RocksDB's\npayload-free bloom is lighter, but\naccuracy there is unusable (>1 probe)\nand TRLMap's value-payload floor\nkeeps it from needing to follow.",
            xy=(6.0, 1.144), xytext=(4.4, 0.075),
            arrowprops=dict(arrowstyle="-", color=INK2, lw=0.9),
            fontsize=8.5, color=INK2, va="center")
ax.legend(loc="lower left", frameon=False, fontsize=10.5, handlelength=2.4)
figF.savefig(os.path.join(HERE, "fpr_plot_filter.png"), dpi=170)
figF.savefig(os.path.join(HERE, "fpr_plot_filter.pdf"))

# --- standalone: FPR vs FULL routing structure (filter + index + fences) ---
# TRLMap = buffers + tables + fences; RocksDB = bloom + block index. The combined
# metadata layer, kept as its own chart alongside the filter-only one.
figG, ax = plt.subplots(figsize=(9.2, 6.2))
figG.subplots_adjust(left=0.10, right=0.965, top=0.86, bottom=0.11)
ax.set_yscale("log"); ax.set_ylim(0.0028, 3.6)
ax.grid(True, which="major", color=GRID, lw=1.0, zorder=0)
ax.grid(True, which="minor", color=GRID, lw=0.5, alpha=0.5, zorder=0)
ax.axhline(1.0, color=INK2, ls=(0, (2, 4)), lw=1.0, alpha=0.6, zorder=1)
for s in ("top", "right"):
    ax.spines[s].set_visible(False)
plot_series(ax, RK, 0, ROCKS, "s", (0, (6, 4)), "RocksDB — bloom + block index", "white")
plot_series(ax, AX, 0, AXIOM, "o", "-", "TRLMap — buffers + tables + fences", "white")
ax.set_xlim(6.2, 18.6); ax.xaxis.set_major_locator(MultipleLocator(2))
ax.set_xlabel("filter + index + fences — bits per physical entry", color=INK2)
ax.set_ylabel("mean false positives / negative lookup", color=INK2)
figG.suptitle("Global FPR under churn vs FULL routing structure",
              x=0.10, ha="left", y=0.975, fontsize=15, fontweight="bold", color=INK)
ax.text(0.0, 1.045, "per physical entry (space-amp out)  ·  every auxiliary structure included on both sides",
        transform=ax.transAxes, ha="left", fontsize=9, color=INK2)
ax.annotate("TRLMap", (14.699, 0.00394), color=AXIOM, fontweight="bold", fontsize=12,
            xytext=(9, -1), textcoords="offset points", va="center")
ax.annotate("RocksDB", (17.171, 0.0325), color=ROCKS, fontweight="bold", fontsize=12,
            xytext=(9, 0), textcoords="offset points", va="center")
ax.text(18.5, 1.05, "1 wasted probe / lookup", ha="right", va="bottom", fontsize=8.5, color=INK2)
ax.annotate("", xy=(13.2, 0.171), xytext=(13.2, 0.022), arrowprops=dict(arrowstyle="<->", color=INK, lw=1.2))
ax.text(13.0, 0.062, "same 13.2 b/e:\n≈8× fewer FP", ha="right", fontsize=10, color=INK, fontweight="bold")
ax.annotate("", xy=(12.702, 0.0333), xytext=(17.171, 0.0325), arrowprops=dict(arrowstyle="<->", color=INK2, lw=1.1, ls=(0, (1, 1))))
ax.text(14.9, 0.040, "same accuracy: 4.5 b/e leaner", ha="center", fontsize=9.5, color=INK2)
ax.legend(loc="lower left", frameon=False, fontsize=10.5, handlelength=2.4)
figG.savefig(os.path.join(HERE, "fpr_plot_fullstruct.png"), dpi=170)
figG.savefig(os.path.join(HERE, "fpr_plot_fullstruct.pdf"))
print("wrote fpr_plot(.png/.pdf), fpr_plot_filter(.png/.pdf), fpr_plot_fullstruct(.png/.pdf)")
