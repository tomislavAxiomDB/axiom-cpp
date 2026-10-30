# Stable learned generators with mutable occupancy

This standalone experiment tests a small resident positive-membership accelerator against actual cold-file reads. The objective is lower total elapsed cost, including initial training and parent mutations, rather than merely fewer FK probes. Native relational/FK integration remains separate and unqualified.

## Design

Train immutable functions from the actual initial key bytes. Group by observed length, splitting further by byte prefixes when useful. Store each shared prefix once and fit cubic functions for varying 32-bit chunks. An observed monotone chunk supplies inverse routing to an original coordinate. A lookup must reconstruct and compare every byte and the full length; a model prediction alone is never an existence proof.

Each model has sparse occupancy words containing a coordinate-word index, 64 live bits, and an activation sequence floor. A word occupies 24 bytes before vector capacity overhead. Newly generated keys remain unknown until an authoritative committed insertion exactly matches the generator and activates a bit. Deletes clear bits. Reinsertion advances the word's sequence floor, conservatively returning unknown for older snapshots. Coordinates, literal contexts, and model coefficients stay fixed throughout mutations. No full-key insertion cache, appended generations, or periodic source rescan is used.

Both requested and allocator-usable resident ownership are bounded. New contexts, unmatched predictions, extrapolation boundaries, and budget exhaustion return unknown and use the ordinary lookup. Arbitrary binary strings through 4096 bytes are safe inputs; useful compact coverage is a measured property of the data, not a promise for all strings.

## Frozen comparison

The matrix has 24 paired cases: nonlinear binary keys, Public Suffix List rules, and random binary keys; three seeds; uniform-live and recent-hot FK probes; 8,000 initial entries and 1,000 mutations. Six additional nonlinear cases extend to 16,000 mutations. Each mutation has nine FK probes; additions and deletions alternate, including reinsertions. In the nonlinear positive control, each length has2,000 initial keys with an8-byte big-endian field `v = 1,000,000 + 7*x*x + 13*x`, for initial coordinates0..1,999. New-content insertions advance that sequence; deleted keys and reinsertions are selected randomly. The timed trace therefore does not measure arbitrary random unseen-coordinate insertions. Separate correctness fixtures exercise random insertion/deletion histories. The learner sees bytes and sorted training positions, not the formula. Raw key bytes average1,108 bytes per entry; the shared templates are substantial compressible structure. The recent-hot window is 250 mutations. Initial context minimum64, cubic degree3, inverse radius2, and key bound4096 match the existing research fixture. Resident budget limits come from the original cubic certificate's measured initial ownership for the same dataset/seed; actual ownership may be much smaller.

Each arm uses a newly created exclusive O_DIRECT regular scratch file on `/mnt/nvme1`. Both share the same actual-key hash router and exact full-key disk verification. Each key plus128-byte payload occupies a4/8KiB aligned extent. Parent mutations perform identical reads, writes, and fdatasync calls in both arms. Source scan and fitting are charged to the accelerator. Initial database-file creation is common preparation and reported separately. Arm order alternates by seed.

This layout uses one extent per record and reads source records individually. It is not Axiom's packed-page format or native TRLMap. O_DIRECT bypasses the OS data cache, but does not establish NAND-cold reads. The shared router, full-key workload/oracle, and source materialization are distinct from accelerator residency. Reports include resident requested/usable ownership, transient model peaks, and a conservative source-scan memory upper bound. GNU time process RSS includes the harness and must not be described as accelerator memory.

## Results

Three-seed medians; ratios divide accelerator cost by direct-lookup cost. Every timed workload uses8,000 initial entries. Short cases have9,000 FK probes; sustained cases have144,000. Training, queries, synchronous parent mutations, and model maintenance are charged.

| Data and duration | Query distribution | Total elapsed ratio | Total read-byte ratio | Resident bytes/entry | Query coverage |
|---|---|---:|---:|---:|---:|
| Structured nonlinear, 1,000 mutations | recent hot | 0.8414 | 0.8961 | 1.427 | 100% |
| Structured nonlinear, 1,000 mutations | uniform live | 0.8150 | 0.8976 | 1.427 | 100% |
| Structured nonlinear, 16,000 mutations | recent hot | 0.2679 | 0.1172 | 1.427 | 100% |
| Structured nonlinear, 16,000 mutations | uniform live | 0.2700 | 0.1171 | 1.427 | 100% |
| Public suffix strings, 1,000 mutations | recent hot | 1.5758 | 1.8315 | 0.017 | 0% |
| Public suffix strings, 1,000 mutations | uniform live | 1.5602 | 1.8315 | 0.017 | 0% |
| Random bytes, 1,000 mutations | recent hot | 1.5951 | 1.8436 | 0.017 | 0% |
| Random bytes, 1,000 mutations | uniform live | 1.6021 | 1.8316 | 0.017 | 0% |

The structured sustained cases reduce total elapsed cost by73.0% for uniform probes and73.2% for recent-hot probes (3.70x/3.73x speedups), including the initial source scan and fitting. Across all six sustained cases, elapsed ratios range0.2536–0.2729. Total read bytes fall about88.3%; FK fallback reads fall to zero. All8,000 additions per sustained case are admitted, all8,000 deletions are handled, and initial/final/last-window coverage remains100%. Four immutable models suffice throughout; no model layers or periodic merges accumulate. The short cases save18.5%/15.9% elapsed time because initial training is amortized over fewer queries.

Initial model ownership is8,344 requested bytes. Sustained resident peak is11,416 requested bytes (11.15KiB;1.427bytes or11.416bits per live entry), or11,584 allocator-usable bytes. This includes6,144 bytes of occupancy capacity,128 bytes of coefficients,4,432 bytes of literal/chunk slots, and712 bytes of other model/container metadata. Some literal slots are overridden by fitted variables; this is allocation accounting, not a claim of4,432 independent information bytes. The learned representation benefits heavily from the deliberately shared prefixes.

The small steady state does not eliminate build costs: source materialization is9,134,144 bytes; conservative training/source peak is9,710,192 bytes (9.26MiB). Initial training takes roughly0.63 seconds. This prototype materializes the initial keys and is not a bounded-memory streaming trainer for billion-row tables. After training, mutations do not read the source again. Shared fixture routing is roughly383KiB at the sustained endpoint, reported identically for both arms and excluded from accelerator-only ownership. Entire-process RSS also includes generated keys, traces, validation, and both arms.

Public-suffix and random-byte controls obtain no certificates. They retain only the136-byte object shell, still perform all ordinary probes, and pay an unsuccessful initial scan/training cost: median elapsed ratios1.56–1.60. These cases do not satisfy the acceleration objective. Skipping training on unsuitable data would avoid that loss, but a reliable selection policy and broader representations have not been implemented or measured here.

The result establishes a useful small-memory/cost tradeoff for this structured shape and fixes the previous retained-generator candidate's mutation degradation in that shape. It does not establish compact positive coverage for arbitrary string sets, random unseen-coordinate performance, native FK acceleration, or production readiness. The remaining engineering issues include finding useful structure in less regular data, admitting new contexts within a fixed budget, and bounded streaming construction. Earlier failed candidates and controls remain preserved evidence.

## Qualification and evidence

Release and ASan/UBSan tests pass. Coverage includes never-inserted generated keys, delete/reinsert histories, old snapshots, bounded allocation, prefix boundaries, binary/empty/4096-byte keys, and forced hash collisions in the actual disk store. Three small correctness/execution smoke fixtures pass. An independent code review found no exact-positive blocker. Smoke timings do not establish representative gains.

Evidence: `/mnt/ebs-archive/axiom-relational-constraints.20261028/research/stable-generator-cost/`. The decision, build manifest, logs, and smoke outputs are preserved under that directory. The frozen `full-v1` run completed24/24 paired cases at2026-10-28T21:42:50.250036+00:00. Independent `analysis.json` and `analysis.md` verify all48 arms, arithmetic, pinned configurations, budgets, sealed inputs, and owned-file cleanup. Unit `axiom-stable-generator-cost-20261028-v1.service` exited0; invocation `80594db489fb4711af439a34d3d80000`. No run or successor is active.

Native adoption requires transaction-ordered publication/revocation, integration with FK concurrency and snapshots, recovery or reconstruction, bounded reclamation, and unchanged-profile end-to-end regression measurements. No native configuration or implementation was changed by this experiment.
