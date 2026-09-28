# Tiny-load routing growth failure — diagnosis, 2026-09-25

Status update 07:34Z: requested fix IMPLEMENTED; all listed regressions PASS.
New directed test fails against the unchanged old library and passes against
the candidate. All 57 broader gates, both original failing 1M profiles, and
three repeats each of ASan/UBSan reachable-incoming and memory-geometry tests
PASS. Sanitizers cover the full TRLMap and directed-test translation units, not
dependency libraries. Both sharing modes also pass 300K full-value verification
through variable-size overwrites and two clean reopens. Detailed evidence and
candidate binary retained on root:
/home/ubuntu/axiom-reachable-gates.20260925.149ge8pz/RESULTS.md.
No candidate 5B performance claim; frozen comparison artifacts are unchanged.
First automation attempt 0onzyvax failed only in fresh-build CTest target discovery;
fixed by reading generated registered commands before executable creation.

Original diagnosis: engine bug reconstructed from two failed load logs and the
unchanged TRLMap implementation, not an invalid-configuration diagnosis.
No debugger snapshot of the failed process exists;
the per-run widths below are derived from the logged geometry transitions and
the code's width accounting, not presented as a captured live-state dump.

## Question and evidence

The user asked for the exact cause of the previously reported "configuration
error". The failure is an explicit `abort()` in the compaction output-allocation
callback, after `PrepareLevelForActiveIncoming` returns `kImpossible`.

Both reproductions fail during LOAD, before the workload phases:

- New common driver: `/home/ubuntu/axiom-phase-build.20260925.vELRm6ee/build/qualification/axiom-on-phases/run.log`,
  final line 2492: routing level 3, active bound 101366, requested fingerprint K 23.
- Unchanged frozen F binary: `/home/ubuntu/axiom-tiny-static-check.vst4kgqo/run.log`,
  final line 2494: routing level 3, active bound 101372, requested fingerprint K 23.
  `result.json` records SIGABRT (-6), and `properties.txt` preserves the profile.
  Binary SHA256: `40152fdd419176f6c6fa505a1a33c36aa39fd32ab316c718c5b1a2974103366f`.

The latter run does not execute the new phase driver. Settings are one memtable
shard, 256 KiB per shard, 8 MiB pipeline, 96 MiB total resident pipeline/workspace,
two L0 runs per generation, two L0 generations, general fanout 8, rolling bottom,
target FPR .025, WAL off. The rolling-layout validator accepts these fanouts.
This is not the 5B benchmark's 608 MiB pipeline profile.

## Exact dependency and failing condition

Use the unchanged-binary log for these line references:

1. Lines 913–960: the two old bottom runs are merged into bucket 21. Routing
   level 3 is emptied, its disk tier is regraded from capacity 2 to 4, and a new
   incarnation of bucket 12 is populated with 14482 routes. Its geometry is
   quotient 20 / remainder field 1, hence 21 known hash bits. The later explicit
   `from=20/1` line independently confirms the source geometry.
2. Lines 1417–1418: adding fresh bucket 13 changes level 3 from `20/1` to `21/1`,
   with population bound 43448 and target K 22. The old bucket 12 contributes one
   valid remainder bit to the expanded quotient. Its actual remainder width
   becomes zero; its effective K remains 21. Only fresh bucket 13 gets K 22.
3. Lines 1956–2019: bucket 15 is added. Neither bucket 12 nor bucket 13 is
   consumed. Level 3 now contains 14482 + 28966 + 28964 = 72412 routes. There is
   no intervening level-3 quotient migration or resident-run regeneration.
4. Lines 2490–2494: the next feeder cohort would bring that level to 101372
   routes. Global requested K is now 23. `MemoryOptimalBitSpacePower(101372, 23)`
   selects quotient 22, so the preparation requests one more quotient bit.
   Bucket 12 still has zero remainder bits to promote.

Relevant implementation:

- `src/trl_map.cpp:5216`: preparation computes the unconstrained byte-minimum
  quotient width from population and the *current desired* K.
- `src/trl_map.cpp:5259`: a live value with `value_widths[vi] < promoted` returns
  `kImpossible`. Here the resident bucket-12 width is 0 and `promoted` is 1.
- `src/trl_map.cpp:6615`: a quotient migration subtracts promoted bits from each
  resident value's actual width. `:6660` replenishes only the explicitly fresh
  output value. Increasing a field does not invent additional resident hash bits.
- `src/database.cpp:6773`: the scheduler treats that rejection as fatal.

The remaining preparation guards do not describe this logged state: level 3
exists, its regraded range is 12..15 with two value bits, the allocator restricts
ordinary outputs to free logical IDs in that range, the callback supplies a
non-null token, and the requested jump is only one bit (not above the 12-bit
limit). An existing migration returns deferred, not impossible. Bucket 12 is a
live resident throughout the final two arrivals; the fresh output cannot refresh
its hash precision merely by receiving a new ID.

This is the same failure sequence in the new-driver log, with slightly different
record counts. The shared-cache policy is not on the failing dependency path.

## Why this small profile exposes it

The physical chunk-table segment contains 4096 chunks; each chunk is 136 bytes
and represents 1024 quotient slots. Below quotient width 22, expanding quotient
space often needs no additional table segment. The byte optimizer therefore
prefers nearly all available hash precision in the quotient and only one bit in
the remainder field. Repeated K growth can exhaust an older run's remainder
before tiering naturally rewrites that run.

For the failed bound and desired K, the existing cost formula gives:

| Quotient / new-run remainder | Packed remainder bits | Chunk-table bits | Lock bits | Total modeled bits |
|---|---:|---:|---:|---:|
| 21 / 2 | 202744 | 4456448 | 16384 | 4675576 |
| 22 / 1 | 101372 | 4456448 | 32768 | 4590588 |

The nominally smaller choice saves 84988 modeled bits (about 10.4 KiB), but is
not reachable from the resident run's 21 known bits. The optimizer's byte target
is being mistaken for a mandatory representability requirement. The existing
21-bit quotient is not full: projected routes / quotient slots is about .0483.
This failure is not an out-of-memory or disk-full report.

## Correct fix direction and acceptance criteria

Implemented candidate selects the memory-minimal *reachable* quotient width,
constrained by live runs' actual available hash bits and the existing bounded
per-parent migration fanout. For this case, retain quotient 21, give a new output
two valid remainder bits for K 23, and preserve the older residents' real widths.
The field-only fresh-output migration mechanism already exists in
`WidenLevelBitspace`; preparation currently rejects before it can choose it.

Do not remove the information-preservation guard, zero-pad and claim new hash
precision, return deferred forever, or force a whole-tree rebuild. This resolves
admission without pretending the older run's K has been regenerated. Eventual
old-run precision renewal remains the normal full-key compaction responsibility.

Required verification (authorized):

1. Deterministic native test: old resident K 21, quotient 21, width 0; add a fresh
   K-23 run. Verify progress, every old/new route, old K unchanged, new exact K,
   concurrent readers, memory bounds, and persistence/reopen width accounting.
2. Cover mixed resident widths, dead IDs, a partial reachable quotient jump,
   retries during a foreign migration, and no-fresh-value callers separately.
3. Re-run both preserved tiny profiles without changing their settings; they
   must finish load and content checks. Existing high-K fresh-incoming tests do
   not cover this exhausted-old-run state.
4. Preserve ongoing frozen 5B evaluation inputs. Do not compile or run a competing
   native experiment during its measured interval. Passing production-profile
   benchmarks is not a fix for this bug or proof it cannot occur at larger scale.

## Active parent task

The F sharing pair is complete. Target-3 campaign:
`/home/ubuntu/axiom-continuous-phases.20260925.pycz0c0q`.
Its ON arm finished naturally with native exit0/validation PASS at07:10:47Z.
Only the independently scoped coordinator was held at07:09:18Z so no next arm
would overlap regression builds/tests. No benchmark was stopped or frozen.
Release receipt is `routing-fix-launcher-hold.json` at the campaign root; release
with `hold_transition_launcher.py --release` after the gates. Continue the
original frozen OFF → Rocks → Splinter queue, each fresh5B plus five continuous
300-second phases. The broader evaluation remains unfinished.
