# Derived-fill TRLMap governor — u0g9n68f (PASS)

Candidate: `trlmap_governor_fill_target` removed (uncommitted on trl-dev at main efc4eb6, which is v4
2d89c63 plus the Get record-start fence fix). The governor runs whenever an FPR target is set; level
birth and replay use the resident-byte solver; pre-merge capacity uses its widen point
(`kMemoryOptimalMaxFill` = 1.07); the compaction band is centred on `kMemoryOptimalFill` = 0.742.
The config field remains only so the frozen benchmark adapter compiles; nothing reads it.
Qualified build axiom-derivedfill-qual.20261005.utdQlPOP (44 gates x 2 modes, native, 10M offered).
Same fresh-5B growth protocol, same offered stream hash (8670319918756205816). Full table:
`final_compare_derived.txt`.

| Get mean ms | 100k | 200k | 350k | 500k | r350k | r200k |
|---|---|---|---|---|---|---|
| derived-fill | 0.21 | 0.13 | 16.20 | 180.85 | 27.94 | 0.19 |
| v4 / v4 repeat | 0.27 / 0.23 | 0.13 / 0.13 | 15.91 / 15.36 | 180.76 / 181.20 | 20.15 / 21.27 | 0.16 / 0.17 |
| v5 / v5 repeat | 0.23 / 0.23 | 0.16 / 0.14 | 17.50 / 17.92 | 181.58 / 181.42 | 27.88 / 24.60 | 0.19 / 0.18 |

| | derived-fill | v4 / v4 repeat |
|---|---|---|
| routing bits/physical entry, end of load | 10.15 | 10.34 / 10.16 |
| routing bits/entry, phase means | 10.38-10.52 | 10.38-10.54 / 10.38-10.52 |
| with fences, phase means | 11.34-11.51 | 11.35-11.53 / 11.34-11.51 |
| false-positive probes per Get | 0.00651 | 0.00659 / 0.00653 |
| pages per Get | 2.26 | 2.26 / 2.26 |
| TRL lazy widens (whole run) | 301 | 302 / 305 |
| load rate | 2.798M/s | 2.712 / 2.687M/s |
| RSS max | 8.92 GiB | 8.99 / 8.86 GiB |
| rejected total | 175.1M | 173.2M / 174.2M |
| r350k rejected | 1.654% | 1.127% / 1.126% |

Findings
- Routing memory and FPR: unchanged. Bits per entry match v4 to within 0.02 in every phase,
  false-positive probes per Get are equal, and widen activity is the same (301 vs 302/305; no
  staging waits in any run). Removing the knob costs and saves nothing measurable here.
- Latency: equal to v4 at 100k/200k/500k/r200k and within ~0.3-0.8 ms at 350k; p999 equal or better
  in five phases. r350k is worse: 27.94 ms vs 20.15/21.27, rejections 1.654% vs 1.13%.
- The r350k loss follows the grouped-fold pattern: this run's folds were smaller and earlier than
  v4's (14.3 18.1 22.0 27.2 33.0 39.9 48.1 54.5 GB vs v4 14.7 19.3 24.4 29.8 36.3 43.8 52.2 61.7),
  giving an extra grouped fold in r350k (4914 s and 5770 s vs v4's single 5513 s). The fold sizes
  match v5 run njqxdgpg almost exactly (14.3 18.1 21.9 27.2 32.9 40.2 47.1 53.6), and that run had
  the same r350k result (27.88 ms, 1.654% rejected). v5 does not contain this change, and this
  change did not alter TRL migration counts, so the fold shift is not attributable to the fill
  derivation from these data. Its cause is unmeasured. The candidate also carries the Get fence fix
  (absent from v4 and v5).
- Engine Get count in [axiom-read-amp] is 1.495B here and 1.494/1.493B in both v5 runs vs 1.482B in
  both v4 runs; the adapter sources and frozen link inputs are identical across the three
  qualified builds. Unexplained.
