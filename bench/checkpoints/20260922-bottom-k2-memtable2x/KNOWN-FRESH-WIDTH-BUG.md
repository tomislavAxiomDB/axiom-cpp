# Pre-fix checkpoint: fresh output inherits old K during lazy capacity growth

User requested committing the current implementation, then fixing this issue.
This note supersedes the earlier explanation that all final deepest K35
witnesses merely survived subsequent database growth. Archived measurements
remain valid; their attribution was incomplete. No fix is in this checkpoint.

Completed 2x/2x root:
`/home/ubuntu/axiom-bottom-k2-memtable2x-A-5b.20260922.iklidnrm`.
5B load 4.14743M/s, 1B A 1.69128M/s, HWM8.24330GiB, cleanup8.23384s,
10.473074298 routing bits/physical entry excluding fences, FPR9.4415%.
Completed rolling 1x/4x/8x controls and exact frozen identities are retained
in ACTIVE-RUN.md and the root's comparison JSONs. No benchmark remains active.

Evidence: run.log lines97481-97482 prepare level7 from29/6 to32/5 at K37,
active bound2,879,629,936; bucket56 freshly writes2,421,857,728 entries at
~3.6B inserted records. The existing bucket57 has457,772,208 older entries.
Final level7 has actual widths3/3, K35, even for the newly rewritten bucket56.
FC_NOW=.101 matches measured .100364 false candidates/query.

Cause: Database::on_output_allocated replenishes the empty output value at
the OLD field width6, then PrepareLevelForActiveIncoming publishes a lazy
29->32 split with a NEW field width5. Migration copies every old registry
width and subtracts3, including the fresh/dead output slot:6->3. The normal
NotifyBucketCreated inside CompactRuns returns while that lazy migration is
active, because published staging metadata cannot be mutated. Insertions
therefore select3 valid bits from full hashes despite an allocated5-bit field.

Next action after the pre-fix commit: reproduce a multi-bit K increase and
quotient jump with one old resident plus one fresh output. Initialize the
explicitly fresh output at the successor's complete width BEFORE publishing
the immutable migration snapshot; preserve the old resident's K, per-value
width uniformity, RCU/lock lifetimes, crash recovery and memory bounds. Also
cover K-only growth/no quotient jump and other callers as evidence requires.
No whole-tree rewrite or item-scaled metadata. Reuse the completed2x control
for representative validation after focused tests, not a new control run.
