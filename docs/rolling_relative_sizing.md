# Rolling-bottom relative sizing

Candidate, September24. Checkpoint before this change: `8fd9533`.
Evidence and validation: `bench/checkpoints/20260924-relative-sizing/DECISION.md`.
The first full sharing-off trial of the full-feeder revision completed: 371,045
mixed tx/s versus the existing reference's 364,208, with 80.0% fewer mixed-device
write bytes and 18.8% lower RSS HWM. This is a single trial, not a statistical
speedup claim. Sharing-on completed at430,813tx/s versus431,642 before, with
64.5% fewer mixed write bytes and18.0% lower HWM. Scan fan-in increased and
measured FPR rose from 1.8375% to 2.335%, below the unchanged 2.5% target.
Removing the partial-cohort fraction gate alone (v4) reduced sharing-on fan-in
from 10.37 to 8.36 runs/scan but raised mixed writes from 529.5 to 1091.7 GiB
and CPU from 41.76 to 48.95 us/transaction. Throughput was 427,007 tx/s versus
430,813 for v3, with longer cleanup. V4 is not an accepted performance win.
V5 generalizes small-resident growth throughout the tree. Its first validated
5B-load/1B-mixed sharing-on trial achieved 489,123 tx/s versus 430,813 for v3
(+13.5%), or 487,129 versus 429,585 including cleanup. Mixed device writes fell
529.5 -> 363.6 GiB, reads 5447.3 -> 4715.3 GiB, and CPU 41.76 -> 39.39 us/tx.
Scan fan-in was 8.28 runs, with zero reported scan/database/decode errors and no
mixed-phase bottom rewrite. RSS HWM was 8.147 GiB versus 8.246; measured FPR
remained 2.3347%. Routing increased 10.774 -> 10.934 bits/physical entry excluding
fences. Load was 0.9% lower, and cleanup took 8.374s versus 6.639s; both are
included in the end-to-end result. This is a single independent-seed trial,
not a statistical claim. Same-binary E exposed a regression: the user stopped it
at140,996,069/200M operations,110,153tx/s prefix average versus the historical
sharing-on E169,158tx/s. No completed E or cleanup result is claimed. It retained
6–8 runs per scan despite little recent compaction. V6 corrects source-only
minimum counts and hypothetical upstream-growth vetoes. Its completed E200M
result is115,837tx/s,7.948GiB HWM,6.46runs/8.8pages per scan,4635.1GiB reads
and29.9GiB writes. It did not recover historical E performance. V7 now tests
complete multi-tier source groups. V7 E completed at125,804tx/s,7.869GiB HWM,
5.73runs/7.93pages per scan and4272.0GiB reads/129.1GiB writes. No native grouped
job fired, so the gain over v6 cannot be credited to that path. It still trails
historical E169,158tx/s. V8 tested dynamic scan/Get/write pressure balancing:
E125,029tx/s, CPU123.85us/tx and417.51GiB workload writes. It failed to improve
throughput while using3.23x v7's writes. V9 corrects an identified runtime
throttling error. V9 E completed at125,842tx/s, CPU123.93us/tx,
444.86GiB workload writes and5.43runs/7.57pages per scan. The runtime correction
does not recover the historical E rate. Four substantial persistent runs
(two penultimate and two bottom) survive; the planner previously had no
same-tier coalescence operation. V10 adds that missing candidate. Its validated
E200M trial achieved141,750tx/s (141,093 including cleanup),12.6% above v9 but
16.2% below the historical169,158 reference. Scan work fell to4.88runs/7.05pages/
1.54waves; CPU fell3.9% to119.08us/tx. Writes rose36.9% to608.94GiB and HWM
rose1.3% to8.020GiB. Two in-place jobs executed, including the1.355B-record
penultimate cohort; no bottom rewrite occurred. This is a partial throughput
improvement, not Pareto dominance or full historical-performance recovery.
Mixed validation completed at491,350tx/s versus v5's489,123 (+0.46%), or
489,565tx/s including cleanup. HWM8.234GiB, CPU41.06us/tx, scan7.37runs/9.63pages;
workload writes724.49GiB versus v5's363.65GiB. Thus throughput approximately
held, but CPU and write work increased; no Pareto improvement is claimed.
Independent seeds/topologies and older historical loading policy prevent a
paired-seed or statistical claim. The user accepted the current E rate as
sufficient for proceeding and requested same-binary sharing-off E200M then
mixed1B, each with a fresh5B load. Both requested ablation arms completed and
validated on September25: E-off110,050tx/s versus on141,750 (+28.8% on), and
mixed-off431,692tx/s versus on491,350 (+13.8% on). Only pipeline borrowing was
disabled, retaining the64KiB obligatory cache floor and608MiB pipeline.
Mixed inclusive rates were417,175 off versus489,565 on (+17.4%). Off cleanup
took80.614s versus7.421s on: after foreground completion it admitted a same-tier
penultimate merge of1.451B input routes, unlike on. This cleanup timing/policy
response is part of the inclusive result, not an isolated cache-hit-cost gain.
Mixed HWM was7.933GiB off versus8.234GiB on; on used14.4% fewer workload device
read bytes but3.2% more CPU per transaction. Single independent-seed trials
with different realized topology, not paired statistical evidence.
Completed same-build ablation reports:
`/home/ubuntu/axiom-v10-e-off.20260924.ppzf1myn/RESULTS.md` and
`/home/ubuntu/axiom-v10-m1-off.20260924.h33245gg/RESULTS.md`.
Artifacts:
`/home/ubuntu/axiom-relative-sizing-5b-on.20260924.fk6gz73v/RESULTS.md`.

## Failure being addressed

Scan-driven partial promotions made small runs occupy every penultimate slot.
The rolling scheduler treated slot pressure as sufficient reason to rewrite
the two bottom runs. Observed:47.76M penultimate records induced a4.994B-record
rewrite; later67.61M induced another5.062B-record input rewrite. Counting runs
alone is not evidence that a tier has accumulated a geometrically sized cohort.

## Rule and progress

Use cached published payload pages, not sparse ordinal extents. Let B be the
largest actual run in the next tier, k the resident tier's current addressable fanout,
C its aggregate payload, and Y its youngest run. With free logical slots, grow
Y while Y<ceil(B/k). For a legacy full undersized cohort, grow Y while C<B;
this may temporarily exceed the per-run target rather than rewriting all old
siblings merely to equalize them. Once the full cohort is substantial, its
ordinary promotion proceeds. This does not guarantee equal sibling sizes.

Growth merges a complete, newer upstream cohort with the youngest resident.
Optional scan-funded growth is available at every disk edge, not only the
penultimate tier. Partially occupied feeders batch at incoming>=ceil(Y/k);
full feeders retain eligibility even below that fraction because they have no
remaining slot headroom. At least two actual disk inputs coalesce: one incoming
run plus its destination resident is sufficient when byte batching permits it.
A single-run promotion without a resident provides no relief and stays ineligible.
Small inputs
can grow a cheaper young run one tier higher while the deeper batch accumulates.
Actual growth and promotion candidates compete by benefit/full cost; a hypothetical
future arrival cannot veto runnable coalescing elsewhere. All incoming
and resident read+write pages enter the foreground scan/Get pressure and whole-
topology cost comparison. Required capacity progress is independent: a full
pipeline must drain. Point-only or idle traffic never admits optional work.
V4 demonstrated why removing batching without offering cheaper upstream growth
was insufficient: 36 penultimate claims versus 13 for v3, repeatedly rewriting
a resident for additions of only a few percent. V5 restores geometric batching
alongside all-tier growth; performance acceptance requires the full 5B trial.

L0 retains its complete-generation ownership. Its voluntary-close planner also
prices a prospective first-tier resident and records the resident-page bound
for that one pending job. The closed generation may absorb a legal resident
within that bound once its disk inputs are complete. If memory fusion wins,
the ordinary cheaper promotion may proceed; no forced flush wait is introduced.
The previous mixed run used 144 voluntary closes and no memory-fused promotions.
The bottom/cohort mass guard is independent and remains enforced. See the
decision record for exact identities, qualification and end-to-end results.

The optional planner prices all selected resident/input bytes and suppresses
undersized penultimate promotion. Exact carry cannot bypass the mass rule.
Required penultimate scheduling, rolling depth append and quiescence share their
existing growth decision; ordinary upper-tier load/capacity scheduling is not
changed. Claim-time revalidation rejects stale candidates. There is no global
regrading or whole-tree balancing pass.

## Grouped scan coalescing candidate (v7)

Single-edge choices can leave one run at every tier: a singleton promotion
removes no cursor, and its individual mass may be below a resident-growth
threshold. Enumerate complete contiguous non-L0 disk-source ranges and merge
the selected group directly into the youngest resident immediately below it.
The destination must be above the bottom and have a free existing logical slot.
No run-capacity change, intermediate output or whole-tree rebuild is involved.
This first implementation leaves open L0 and full-destination stable-value
grouping to their separate ownership paths.

For Q>=2 populated source tiers, incoming payload I, selected resident R and
existing destination fanout k, require I>=ceil(R/(k*Q)). This charges a bounded
resident rewrite against multiple source tiers eliminated together. Empty tiers
do not increase Q. Read+write work is priced as2*(I+R), and relief is the actual
number of source runs removed. The bound implies work per eliminated source
tier <=2*(k+1)*I; it does not permit repeated arbitrarily tiny resident rewrites.
Single-tier batching, independent bottom mass protection and global foreground
scan/Get byte pressure remain in effect. All eligible single/grouped/L0-close
jobs participate in the same full-cost ranking; required progress comes first.

Claims reserve every intervening tier, including empty ones, and revalidate all
complete physical cohorts, immutable metadata identities and min/max run-rank
ordering before changing ownership or allocating output. All consumed route
levels enter the existing streaming conservation/publication/retirement paths.
The transient limit remains one bit per entry in the unique participating-level
union. Physical input cursors share at most min(source_fanout,lowest_source_runs+1)
ordinary cursor allowances, not one full buffer allocation per extra input.
The existing durable supersession record lists all physical inputs; no new
persistent format or live dependency on .trl files is introduced.

Focused tests cover two/three populated tiers, an empty intervening tier,
busy-owner and unsafe-recency rejection, point-only exclusion, complete Get/Scan
overwrite model, reader leases across publication, unchanged destination window,
untouched bottom/older sibling, bounded routing memory and three crash boundaries.
Full qualification and fresh5B/E200M remain required before performance acceptance.

## Representation and safety

### Same-tier sibling coalescence (v10 candidate)

Above the bottom, a complete tier with two or more substantial siblings and
one free existing logical slot may merge its whole cohort into that same tier.
This removes sibling scan cursors without touching the bottom or changing
tier capacity. If P is total payload, L the largest run and k the tier fanout,
require P-L>=ceil(L/k): tiny arrivals cannot repeatedly rewrite the large run.
The global planner charges2*P read/write pages for removing n-1 runs and
requires current foreground scan pressure to fund the job against point-read
and write demand. The existing runtime pressure feedback applies during it.
No scans means no optional sibling rewrite; required capacity progress remains
separate. Complete-cohort and fresh-slot restrictions are explicit, not a claim
that all possible coalescing choices have been implemented.

The job exclusively owns its tier. Streaming exact provenance inserts output
routes and removes source contributors inside the same routing level; that level
must remain alive and keep its population in the memory/FPR contract. Completion
checks initial source count, exact inserts/removals and final output count,
without a new full packed-map pass. Existing durable supersession records name
all inputs. Publication, reader leases, file retirement and ID reuse retain
their ordering; no persistence-only TRL file enters the live path.

The real database test checks the complete Get/Scan overwrite model, old-reader
leases, source-only ownership, unchanged bottom files, fixed capacities/depth,
bounded transient memory, reopen and three crash boundaries. All52 rebuilt
engine gates pass, with policy sanitizers and33offline runner/report guards.
Representative E/mixed results are summarized above. Both completed without
reported errors or transient-memory violations; resource tradeoffs remain explicit.

### Dynamic foreground pressure (v8 candidate)

Scan-only demand may justify a complete upper-tier resident rewrite even when
the incoming cohort is below the geometric batch or nominal resident-size
threshold. Rank these candidates by removable physical scan startup pages per
complete input-plus-resident read/write page. Extra pressure-funded candidates
must have current scan byte savings greater than competing Get bytes/s plus
foreground successful KV write bytes/s times this candidate's full rewrite
amplification. The latter is a conservative repeated-work estimate: not all
writes will necessarily reach this resident. It is not measured future traffic
or a bank of scan credits. Existing geometrically bounded candidates retain
their previous scan/Get eligibility, with write-backlog exclusion.

The relaxed path still requires an above-bottom destination with a fresh slot,
complete immutable cohorts, sequence order and unchanged ownership/recovery
checks. Full stable-value destinations retain geometric batching. No setting
changes the hard tier capacity or permits a tiny bottom rewrite.

V8 also charged that hypothetical repeated-write amplification during execution,
which serialized a running E job despite no Gets and only~1MB/s logical writes.
V9 reserves that amplification for admission. Each running optional job instead
uses current scan bytes divided by scan+Get+estimated direct write demand,
discounted by Get service slowdown; actual write-pipeline backlog remains a
separate guard. Direct write demand is twice successful logical KV bytes, not
measured physical write bandwidth or an exact reservation.
Successful write accounting uses128 padded counters per database, indexed by
the existing writer hazard ordinal; this costs8KiB, not per-entry space or a new
client cap. Sampling is200ms. Old clock samples cannot overwrite newer evidence.

The optional gate limits admitted outstanding payload bytes against a fraction
of existing registered reader/writer workspace. It allocates no extra payload
buffers and always allows one request to progress. Producers wait before shared
read/write queue publication; completion workers only release the gate. Reads
release on actual completion, not when a merge eventually consumes the buffer.
Required jobs/flushes and foreground reads bypass the gate. If writers need
the optional job's claimed tiers released, or required jobs need its shared
range workers, the job receives full share to release those dependencies.
Shutdown and force-flush also drain normally. This is an outstanding-work
feedback mechanism, not a promised exact device-bandwidth fraction.

Metadata/provenance scratch writes remain outside this payload gate; the existing
scan admission safeguard for slow merge scratch writes is unchanged. Safety and
dependency tests are not performance evidence. Acceptance requires full E and
mixed trials, including cleanup, CPU, memory, FPR and data amplification.

### Existing representation invariants

An underfull destination uses a free existing logical value. A full destination
uses a spare physical generation of the selected stable logical value in its
already reserved ID range. Other residents retain their routes. No extra
logical value bits or per-entry sizing state are introduced. Full tiers without
physical generation headroom cannot take this path and retain ordinary progress.

Both tiers, complete input identities, immutable images and sequence ordering
are validated under the normal claim protocol. Selected-value streaming uses
the existing reader allowance, route transient budget, durable supersession
records, publication boundary and reader leases. Runtime sizing never reads
persistence-only TRL witness files. Reopen uses the existing durable recovery
mechanism. Selected-value transitions are keyed by logical value under the
metadata lock, bounded by active compactions rather than records. Disjoint
edges cannot overwrite one global transition. Cleanup completes before source
and destination claims are released, preventing stale cleanup from affecting
a new owner. Depth append still excludes active penultimate claims; unrelated
compaction pairs can overlap within existing workspace and ownership bounds.

The mode follows the existing AXIOM_PRETERMINAL_FOLD=1 and
AXIOM_ROUTE_STREAMING=1 switches when rolling_bottom is enabled. Startup emits
rolling_relative_sizing=1 and growth_scope=all_disk_tiers. FPR, WAL, cache and
pipeline settings are unchanged. Tests cover fresh/stable upper replacement,
L0-fed first-tier growth, old readers, exact Get/Scan recency, unchanged deeper
files, route bounds, reopen and crash boundaries. See the checkpoint for the
exact qualified binary, run identities and measured results.
