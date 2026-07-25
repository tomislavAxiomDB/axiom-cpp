# Fanout as a memory-for-writes exchange

## Claim

In a size-tiered LSM whose routing index is a unified value-carrying filter,
the compaction fanout `K` becomes a **two-way** exchange between resident
memory and write amplification, at an exact and closed-form rate of one bit
per key per doubling of `K`, **with the read path held constant by
construction**.

In a conventional tiered LSM with per-run filters, the same knob is three-way:
raising `K` lowers write amplification but costs both additional filter bits
and additional probe CPU per lookup. That third leg is what normally makes
large fanouts unattractive; removing it is what makes the exchange clean.

## Write amplification in tiering

Each tier holds up to `K` runs; run sizes grow geometrically, a tier-*t* run
being `M·K^t` for flushed-run size `M`. When `K` runs accumulate they merge
into one run at the next tier. A byte is therefore written once by the flush
and once per tier transition — independent of how many runs join each merge:

```
WA = 1 + L,    L = log_K(N/M)
```

Contrast leveling, where merging into a level rewrites that level, costing
~`K` per level: `WA ≈ 1 + (K/2)·log_K(N/M)`. Tiering is `O(log_K N)` in
writes and pays on reads, since up to `K` runs per tier must be considered
rather than one.

So in tiering, **larger `K` lowers write amplification** — it does not raise
it. `K` only shrinks the level count.

## The memory side

The bucket-id space per tier is `2K` (`K` live runs awaiting merge plus
headroom for runs arriving while a merge is in flight), so the routing
entry's value field is:

```
valueBits = ceil(log2(2K)) = 1 + log2(K)
```

Writing `b = log2(K)`:

```
WA(b)     = 1 + log2(N/M) / b        # hyperbolic in b
valueBits = 1 + b                    # linear in b
```

Memory grows linearly while write amplification falls hyperbolically, with
marginal rate:

```
dWA/db = -log2(N/M) / b^2
```

Sharply diminishing, so there is a genuine interior optimum once a cost ratio
between resident bytes and written bytes is fixed.

At 1B keys (96 GB, `M` = 128 MB, `log2(N/M)` = 9.55), against a measured
baseline of 10.93 routing bits/entry at `K`=4:

| K | b | value bits | WA | routing b/entry |
|---|---|-----------|-----|-----------------|
| 4  | 2 | 3 | 5.78 | 10.93 |
| 8  | 3 | 4 | 4.18 | 11.93 |
| 16 | 4 | 5 | 3.39 | 12.93 |
| 32 | 5 | 6 | 2.91 | 13.93 |
| 64 | 6 | 7 | 2.59 | 14.93 |

Four extra bits per key (+37% routing memory) buys a 55% cut in merge writes.

## Why the read path stays constant

This is the load-bearing property. A quotient filter's false-positive rate is
a function of fingerprint width (bit-space power plus lookahead) and load
factor — entries over slots. The value is **carried, not searched**, so the
size of the value space does not enter the false-positive probability. A
spurious candidate arises when a query's fingerprint collides with an existing
entry; whether that candidate outranks the true bucket is ~½ regardless of how
many buckets exist. Wasted reads are therefore `≈ p/2`, **invariant in `K`**.

A per-run Bloom design cannot do this. A lookup probes up to `K·L` filters, so
holding aggregate FPR at target requires per-filter FPR `≈ p/(K·L)` — that is
`log2(K·L)` extra bits per key, growing with `K` — plus `K·L` probes of CPU.
At 1B with `K`=64 that is ~102 filter probes and ~7 extra bits per key.

Measured here, at 20M keys with full verification:

```
1.04538 probes/get, 0.0454 wasted reads/get, 0.0249 extra pages/get in-bucket
```

One probe per lookup, and the FPR does not degrade as run count grows.

## What is NOT a contribution

Longer-lived runs retain superseded versions of updated keys for longer, which
raises the entry count and therefore the slot count at a fixed FPR target
(measured `E/N` = 1.36 at 30M live keys). This is **generic to any per-run
filter or index** — a Bloom-per-run design pays it identically, since its total
filter entries are also the total key instances across live runs. It is not a
property of this design and should not be claimed as one.

The sharp version of the result is the append-only case: each key lives in
exactly one run, `E = N` regardless of `K`, and raising `K` costs exactly one
bit per key per doubling while buying `1/b` write amplification, with no
read-side penalty of any kind.

## The dimension missing from RUM

Write amplification is a cost paid **per rewrite**; memory is a cost paid
**continuously**. Neither axis alone determines the optimal `K` — the rewrite
rate over the system's lifetime does, and write intensity is not a dimension
in the standard read/update/memory triangle.

## Measurement provenance

All figures from `--test-churn --seed 42`, 20M load + 20M churn, full
verification, `k_l0 = k_general = 4`, on this repository at commit `d358947`.
Read-path figures come from `GetReadStats()` differenced around the post-load
positive-key sweep, not from run-wide aggregates — those are diluted by
memtable-served Gets that read nothing and by millions of negative probes that
touch ~0.1 buckets each. Never divide two independently sampled rates to get a
per-operation ratio; instrument the ratio at the source.
