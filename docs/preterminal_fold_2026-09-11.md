# Pre-terminal resident consolidation, V36 candidate

## Objective and evidence

Prevent tiny proactive promotions from occupying both pre-terminal run slots
and manufacturing demand for a whole-bottom rewrite. Preserve TRLMap layout,
value namespace, transient-memory bounds, recency, recovery and write progress.
The user requested consolidation into the pre-terminal level after the traced
275.407 GiB-input rewrite incorporated only 21,492,857 physical incoming entries
beside a 2B-entry resident bottom. Both incoming runs were proactively produced.
See `rocks_2b_remaining_2026-09-11.md` for the exact ancestry and measurements.

The completed post-TRIM V35 B reference is
`/mnt/nvme1/axiom-v35-b-after-rocks-2b-t96-B.20260911T184328Z.nWfcru`:
2B load at 3,076,600/s, 2B B at 792,387/s, 3.576885 GiB peak RSS,
4.87105s cleanup, process/profile exits 0, controller COMPLETE. This reference
will be reused; no new control benchmark is needed. Rocks F remains deferred.

## Candidate implementation

The reference has exactly two bottom folds during B. The first is carried
post-load consolidation: 1,521,271,598 incoming routes plus 480,354,352 bottom
routes, 272.701 GiB input SST work, 151.24 seconds total. That is not the tiny
update pathology. The second consumes only 21,492,857 incoming routes beside
the 2B bottom, 275.407 GiB input SST work, 162.40 seconds total, and introduces
zero new bottom routes. It is the primary avoidable-work target. These byte
counts are INPUT work, not combined read+write traffic; output/scratch adds I/O.

Reference log lines: first plan88934, producer89107, profile89138, total89167;
second plan93971, producer94173, profile94176, total94205.

`AXIOM_PRETERMINAL_FOLD=1` enables an experimental scheduling choice for an
otherwise eligible proactive promotion into the two-slot pre-terminal tier.
Ordinary demand-driven/load promotions are unchanged.

When the destination has exactly one complete resident and one existing free
value, claim the feeder cohort plus that resident and write the replacement
into the free value. Retiring the old inputs leaves one accumulated resident
and one free slot again. Never reuse an occupied physical ID and never borrow
another TRL value. A full two-slot destination uses the existing normal path;
this mechanism prevents the problematic state before the second slot fills.

Both tiers remain reserved through commit. Immutable source identities and
both min/max sequence orderings are revalidated under the claim lock. Reject
partial/recovered metadata for this first implementation. Old input identities
are sorted with the existing oldest-first order before the data merge.

`CompactionDestinationFold` explicitly requires the existing streaming exact
route protocol. All contributor values, including the resident destination
value, participate in exact replacement, but only the feeder belongs to the
whole-level consumed/reset set. The output uses a fresh physical route value,
not the stable-bottom identity or bottom transition metadata. Existing pending
output publication, range redirects, immutable metadata, reader leases, durable
markers and retained source witnesses remain authoritative.

The existing unique-level one-bit route budget includes the resident once.
The additional input cursor divides the ordinary feeder's aligned reader
allowance; it does not increase that allowance. Terminal conservation checks
prove the feeder is empty and the retired resident value has zero entries.
The latter is a read-only pass over the pre-terminal routing level, not the
bottom; its CPU cost must be included in performance evaluation.

## Cost cutoff

Let B be bottom physical SST pages, b the incoming cohort's physical pages,
and R the existing pre-terminal resident's physical pages. A simple equal-batch
read/write model for an accumulator of size T is `T/b + 2B/T`, whose continuous
minimum is `sqrt(2Bb)`. Real batch sizes and deduplication vary; this is an
approximate admission policy, not a claim of a globally optimal schedule.

The candidate absorbs while `R+b <= min(B/K, sqrt(2Bb))`, using the existing
pre-terminal fanout K=2. Arithmetic is exact and overflow-safe through
`ceil((R+b)^2/2) <= B*b` in unsigned 128 bits. No fixed MiB threshold or new
memory budget is introduced. Failing this optional test falls back to normal
promotion; it does not independently force a bottom merge.

Physical SST lengths are snapshotted OUTSIDE the global claim/metadata locks;
only their immutable metadata identities are checked inside the claim. The
handles are released after claiming. No file contents or population-sized
side arrays are read/created for the size decision.

## Verification so far

- Initial incremental build succeeded.
- Pure policy test passed, including integer boundaries, uint64 extremes and
  an exhaustive small domain.
- First real-DB absorption succeeded, retired the old resident routes exactly,
  and preserved the bottom.
- The second round exposed a bad initial policy input: `num_pages()` is a
  virtual page-address extent, NOT physical SST pages. Short partition SSTs
  leave large ordinal holes. The policy now uses physical file lengths outside
  the claim lock, not that virtual bound.
- The fixture also exposed final compaction assembly failing to rebase nonzero
  `readable_end_page_index` alongside chunk start/end. This now matches the
  already-correct seal snapshot builders. The test checks committed metadata
  bounds while retaining sparse logical SST addressing.
- Rebuild and focused rerun passed: both tests, 1.58 seconds total.
- All 25 relevant unit/integration/recovery regressions passed in 34.03 seconds,
  including repeated pre-terminal folds, exact carry, geometric deepening,
  streaming recovery, reader lifetime and the existing scan/admission tests.
- V36 is frozen in `/mnt/nvme1/axiom-v36-preterminal-engine.rEkhbX7h`, binary
  SHA256 `ef871bfdeef8ee3271fd2e1f68c604edb65a92f711927310965f13931f40d01f`.
  Queue `/mnt/nvme1/axiom-v36-preterminal-queue.9rDGXm0D` will run exactly one
  fresh 2B load plus 2B B, same 16/96 clients and zero cache as the reference.
  No V36 benchmark has been launched at this checkpoint.

## Pre-load conditioning

After correctness finished, removed only the completed, inactive synthetic DB
payload directories of pre-TRIM V35 B `.OWbE1f` and Rocks D `.lFVZc4` under
`/mnt/nvme1` (approximately 596 GiB total). Their result directories and all
benchmark logs remain. Rocks D's internal LOG and OPTIONS-000007 were copied
and byte-compared in its result directory before deletion. Deleted datasets
can be regenerated, not recovered from those logs. Post-TRIM reference B
`.nWfcru` remains entirely intact. All old benchmark controllers are inactive
or failed closed; no prior stop request applies to this new candidate.

Available filesystem bytes after cleanup: 1,330,224,746,496 (~1,239 GiB),
versus 999,907,184,640 (~931 GiB) immediately before the reference load.
This free-space difference is a performance comparison caveat. Establish
avoided bottom work from actual fold/merge logs, not throughput alone.
Pre-load TRIM/quiet timing will be recorded in the frozen packet; no TRIM
between load and workload, and no new control run.

The real-DB regression covers three alternating-slot replacements, concurrent
Get/Scan with overwritten/resident-only/new keys, unchanged bottom SST identity,
unchanged TRL value windows, bounded/drained route reservations, subsequent
writes and reopen. A separate fork exits at complete-output publication before
input retirement and verifies recovery with both generations still durable.

## Live candidate identity

Launched after TRIM exit0 and 77 seconds from the conservative quiet anchor.
Controller `axiom-ycsb-v36-preterminal-b-controller-20260911T201338Z.service`,
started 20:13:54Z, PID2400915/startticks215656083.
Child `axiom-ycsb-range-e-v36-preterminal-2b-t96-B-20260911T201355Z.service`,
started 20:13:55Z, mainPID2401085/startticks215656258,
YCSBPID2401095/startticks215656260.
Result `/mnt/nvme1/axiom-v36-preterminal-2b-t96-B.20260911T201355Z.EDooKH`.
Status is its `tracked-service.status`; queue `.9rDGXm0D` owns this one arm.
No old stop request applies. No benchmark success/performance claim yet.

Load completed: 2,000,000,000 inserts, 639.340s, 3,128,230/s (+1.68% versus
reference; small difference, not evidence of the workload folding improvement).
B began about20:24:35Z and initially overlaps the remaining large load
compactions. As of20:25:22Z,16.544M operations; final workload pending.

First carried bottom consolidation completed in149.02s (reference151.24s),
292,848,898,048 input bytes; resident473,865,664 routes, bound2,001,891,542.
This is not the tiny-update target.

First real workload pre-terminal absorption succeeded before20:50:18Z:
source-tier4, destination-tier5, old resident41, fresh output40, two incoming
source runs. Physical page counts: R319645, b535576, B71428638. Thus
3.262409GiB total input (resident1.219349GiB +incoming2.043060GiB), with the
272.478630GiB bottom untouched. The current cost cutoff is33.367GiB; geometric
cutoff136.239GiB, comfortably above this admission. The policy uses physical
pages, not virtual SST ordinal extents.

Merge total1.72s, output18,037,823 routes from23,945,893 source routes.
All23,945,893 old routes retired; resident-remaining=0, destination level
preserved. Route transient peak8,378,086 bytes <=existing8,388,608-byte floor;
reader chunks696320 bytes across3 inputs within the ordinary2-input allowance.
No new TRL values. Actual successful claim/commit, not an inferred win.
B as of20:50:18Z:1,236,394,954 operations,802,853.87/s cumulative,
HWM3.603359GiB. Full workload/cleanup and final accounting remain pending;
must verify a bottom rewrite is not merely deferred into cleanup.

## Final result, verified after connection reset

Child completed21:04:16Z with process/profile exits0; controller COMPLETE at
21:04:19Z. At22:37Z both units are inactive/MainPID0 and no benchmark is running.
All2B inserts and all2B B transactions completed, with zero reported read,
decode, not-found or WAL errors. The controller verified exact operation counts
and memory accounting. No further run was queued or launched.

| Metric | Existing post-TRIM V35 B | V36 |
| --- | ---: | ---: |
| Load inserts/s | 3,076,600 | 3,128,230 (+1.68%) |
| Load seconds | 650.067 | 639.340 |
| B transactions/s | 792,387 | 841,616 (+6.21%) |
| B seconds | 2524.02 | 2376.38 |
| Cleanup seconds | 4.87105 | 4.10645 |
| Peak RSS GiB | 3.576885 | 3.603359 |
| Read p99 microseconds | 662.01 | 522.24 |
| Update p99 microseconds | 7.08 | 6.93 |
| Routing segpeak / segworst BPE | 10.59 / 11.11 | 10.53 / 11.25 |
| Settled routing BPE, excluding fences | 8.714010 | 8.889946 |

V36 settled routing numerator2,253,900,304 bytes /2,028,268,950 physical routing
entries. Paired all-in BPE9.749500. Peak RSS increase27.109MiB (+0.74%), not a
different memory class. All settled route scratch/debt/transient reservations
are zero and physical RSS reconciliation gap is zero. Segworst is a historical
sample, not the settled layout. No TRLMap structure or namespace change.

Exactly ONE bottom merge during the entire workload and cleanup: the149.02s
carried post-load consolidation above. ZERO workload-created tiny-input bottom
rewrites and ZERO bottom merges in cleanup. Thus the targeted rewrite was not
merely shifted into cleanup. Final layout intentionally retains one accumulated
pre-terminal resident above the bottom.

Second pre-terminal absorption: claim line95702, commit95761, resident40 to
fresh41, same source-tier4/destination-tier5 and two-value window. Input
4,832,477,184 bytes (4.500595GiB), total2.67s,33,034,054 source routes to
24,415,879 output routes. Retired resident route count0; bottom untouched.
Route transient peak8,372,887 bytes <=existing8MiB allowance.

The two absorptions together consumed7.763GiB of input in4.39s. Reference had
the additional275.407GiB-input162.40s bottom rewrite. These are different
cohorts/compaction shapes, not a controlled timing ratio for identical inputs.
The structural removal is established by explicit logs. Throughput improved
6.21% but additional pre-load free space is still a comparability caveat; do
not attribute every percent to code alone. No fresh control was run.

No changes are committed. The frozen V35 baseline binary/runner and V36 packet
are preserved. No benchmark remains active or queued by this candidate.
