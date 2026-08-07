# Axiom C++ handoff: block-and-retry failure model, honest dup-debt, quantum pricing

Date: 2026-08-05 (evening UTC). Follows and builds on
`docs/handoff_2026_08_05_eager_bottom.md` (morning) — read that first for the
eager-supersession protocol itself. This document covers everything that
changed after it.

Audience: the next agent (Codex or Claude) and the author.

## Executive summary

Branch `4f-growing-bottom-wip`, HEAD still `61d0998`, everything uncommitted.
On top of the morning state (quantized eager bottom retirement + corrected SEG
accounting), this session:

1. Adopted the author's failure taxonomy and rebuilt failure handling around
   it: **nothing caused by us may fail** (bugs abort loudly at the fault
   site); **environmental refusals block and retry at the failed step** until
   the environment yields. A merge can no longer fail once its body starts.
   No recovery writes, no fallbacks, no compensation paths exist anywhere on
   the merge path.
2. Deleted the machinery that existed to survive failed merges: the
   unpartitioned same-id retry, the removal restoration journal, and a
   persist-before-remove design that was built and then reverted the same day
   (see "Dead ends" — do not rebuild it).
3. Fixed real bugs the review found: a silent key-dropping reader truncation,
   an allocator id-lifecycle hole, tier-half flip ordering races, and ~16B/key
   of dead memory retained across every fold.
4. Made the duplicate-debt meter honest-tight: debt is retired the moment the
   removal worker completes, not at the next frontier join. Half the reported
   peak dup_e was phantom (already-removed routes double-subtracted from the
   accounting denominator). Peak accounting b/e at 100M: 12.622 -> 11.394.
5. Priced the retirement quantum: q2 vs q4 A/B at 100M.
6. Gated all of it: torture, both 20M configs, three fault-injection arms,
   and a full 100M/100M full-verify. Every run passed with zero misses and
   exact invariants.

## Author rulings this session (binding)

- Failures caused by us are bugs: abort loudly at the fault site. Never
  "handle" them.
- Environmental failures (ENOSPC, EIO, ENOMEM — real on this box: host
  thin-pool refusals with 391 GiB free, 2026-07-23) BLOCK AND RETRY at the
  failed step. Proceeding past a failed step would mis-order the protocol
  (seal -> publish -> remove; data before metadata). Do not crash on a failed
  fsync; do not stop the process; do not abandon the merge. The stall
  propagates as ordinary backpressure and everything resumes in order.
- Restoration/compensation of any kind is "erroneous and irresponsible."
- `.trl` files are persistence-only, forever. No runtime reads, no
  replay-as-recovery designs.

## What is in the working tree now (all uncommitted)

Morning state (see the eager_bottom handoff): quantized eager retirement
default ON (`AXIOM_EAGER_SUPERSEDE=0` to ablate; `AXIOM_EAGER_SST_QUANTUM`
default 4), dup_e/accounting_e SEG accounting, compact-enoent diagnostics.
Plus, from this session:

### New: `include/io_retry.h`

- `IoRetryBackoff(site, errno, attempt, statvfs_path)` — exponential backoff
  10ms -> 1s cap; loud rate-limited logging (attempts 1-4, then powers of
  two); ENOSPC statvfs forensics.
- `IoErrnoIsBug(errno)` — EBADF/EFAULT abort instead of retrying.
- Test injection: `AXIOM_INJECT_IO_FAILS=N` (next N retryable attempts fail
  with simulated EIO), `AXIOM_INJECT_IO_SITES=a,b` (substring site filter),
  `AXIOM_INJECT_IO_PER_SITE=k` (default 4 — without it one hot site consumes
  the whole budget as a single long outage; measured: all 40 fires at
  cmp-pread). All inert by default; announces itself at arm time.

### Retry sites (block until the environment yields)

- `include/async_page_writer.h` — the worker's write loop retries WITH THE
  BUFFER IN HAND. The old path recorded errno, memset the buffer, and
  returned it to the pool — destroying the only copy of the bytes while
  callers had moved on. Also: pool allocation retries on ENOMEM.
- `src/compaction.cpp` — both sstable opens; both seal fsyncs (O_DIRECT data
  already at device, so a bare fsync retry is sound HERE); the `.trl` segment
  write (whole-file O_TRUNC rewrite per attempt — after a failed fsync on a
  buffered file the kernel may mark dropped dirty pages clean, so a bare
  fsync retry can lie; the segment is Taken exactly once, the compressed
  bytes are retried from memory); commit metadata (see atomic writer below);
  `RegisterCompactedRun` (marker refusal returns the id to PENDING — see
  allocator fix).
- `src/sorted_run_reader.cpp` — the synchronous pread retries; a failed
  prefetch already degraded to it and is not separately retried.

### Bug-class aborts (violated invariants, never retried)

- Flip-worker and removal-worker exceptions (in-memory TRLMap operations
  cannot environmentally fail).
- Any errno surfaced by `AsyncPageWriter::Drain` (its worker retries
  internally now).
- Mid-merge input-file ENOENT at sstable rollover (inputs are deleted only at
  commit; a vanish is the [compact-enoent] anomaly class — previously this
  SILENTLY ended the cursor).
- **Pre-existing silent-loss bug fixed:** pread returning 0 below the
  metadata's page count used to `return false`, quietly ending the cursor and
  DROPPING its remaining keys from the merge output while commit still
  deleted the inputs. Now a loud abort with path and page counts.
- Any `MergePartition` false return (only bugs can produce one now).
- Partition id-block overflow (unchanged, now terminal since retry is gone).

### Deleted (and why)

- The unpartitioned same-id retry apparatus in `CompactRuns`, including the
  removal restoration journal (`removed_hashes`) and its
  re-insert-under-all-values replay. Under block-and-retry, a partition
  cannot fail for environmental reasons; the failure mode the retry served
  no longer exists, and its route-loss hazard (removals fired, then outputs
  unlinked) dies with it.
- The commit-time append-mode metadata writes, replaced by ONE atomic writer
  (`WriteRunMetaFilesAtomic`: temp + fsync + rename per file) used at commit.
  It is the idempotent-from-memory retry unit.
- Failure-branch state in `TryCompactOneTier` is now pre-body-only (the
  unresolved seq-range/discover ENOENT race, id-window backpressure). Kept
  and fixed there: tier-half flips now precede `unclaim()` in every branch
  (a racing second compaction worker could otherwise claim the tier between
  unclaim and the flip-back), the generic failure branch flips halves back
  (it never did — stranding k complete runs against the tier cap for a full
  fill cycle, a plausible mechanism for the observed multi-100s tier-0 8/8
  intervals after failures), and the transient-ENOSPC branch also unflips so
  its retry actually re-offers the same runs.

### Allocator fix: `src/bucket_id_allocator.cpp`

`RegisterCompactedRun` on marker-write refusal returned the id to
`free_set_`, where a concurrent allocation could steal it between retry
attempts; the retry would then register a run over someone else's bucket
number. It now returns the id to `pending_ids_`.

### Memory fix (rides along from the morning review)

Drained `PendingRemoval` batches now free their hashes AND masks at drain
(~16B/key held to merge end before — ~1.4GB dead at a 87M-key fold), and the
drained-husk prefix of `pending_rm` is compacted at each frontier.

### Dup-debt timing fix: `src/compaction.cpp`

The removal worker retires its debt from the global counter THE MOMENT its
batch completes, not at the next frontier's join. Before: a full quantum of
already-removed routes stayed on the books per partition, and because the
physical entries walk no longer contained them, `accounting_e` subtracted
them twice — the reported peak ratio was inflated by up to ~0.8 b/e. Joins
and the abnormal-exit guard now reconcile only the local ledger
(`rm_debt_completed` atomic).

## Dead ends this session — do not rebuild

1. **Exact-inverse restoration journal** (per-(hash,value) replay): built,
   then discarded. Author: needing restoration at all is the defect.
2. **Persist-before-remove** (per-seal atomic metadata rewrite + mid-merge
   registration so failure paths need no writes): fully built, gated, then
   reverted. It solved graceful failure — which block-and-retry abolishes —
   and crash consistency never needed it: removals are in-memory only, a
   crash evaporates them, and startup replays the registered inputs' .trl
   (their ordinary cold-start role). It also cost 1-6% metadata-rewrite write
   volume, made mid-write outputs visible to merge-input selection (a real
   torn-read hazard needing claim guards), and threatened a bottom-tier
   both-halves-populated livelock on post-registration failure. All of that
   complexity vanished with the failure mode.

## Verification (all on the final tree, serial, this box)

- Torture: 300,927 rounds / 335,400 checks / 0 failures.
- 20M/10M full-verify, 32MB sets (shallow path): PASSED, invariant exact
  29,380,608 == 29,380,608, zero nonzero-miss windows.
- 20M/10M full-verify, 4MB sets (4 bottom folds through the eager path):
  PASSED, 27,660,019 exact. (Debt-fix re-gate: PASSED, 27,671,929 exact.)
- Injection, 50 unfiltered EIOs (all landed on flush pwrites): PASSED, load
  -10% (691,515 vs 768,816 clean), 27,646,249 exact.
- Injection, 40 CONSECUTIVE EIOs on one merge pread (~40s sustained outage):
  the merge blocked, backpressure took load to 313,204 puts/s, the pipeline
  resumed and PASSED, 27,811,167 exact. Stall, not breakage.
- Injection, per-site-capped, 4 fires at each of cmp-pread / sst-open /
  sst-fsync / trl-write / commit-meta / register-run: PASSED, load 754,034
  (-1.9%), 27,750,709 exact.
- **100M load / 100M churn FULL-VERIFY** (32MB sets, adaptive linear, 24
  readers, VALIDATE + LAZY_SEGS + SEG_TRACE): PASSED. Load 1,083,247 puts/s
  (canonical 1,099,493, -1.5%); churn issuance ~130s (~770k w/s); both full
  sweeps missing 0; ordered-write verifier clean; final invariant exact
  121,182,080 == 121,182,080; zero io-retry lines (healthy device), zero
  FATALs. Settled 8.93 b/e; peak 238.41MB @ 12.622 accounting b/e (dup
  23.36M); worst 13.660 (that sample carried mig=1 + 1.53M staging).
  Log: `bench/results/blockretry_100m_fullverify.log`.

## The dup_e story (author challenged the 12.6 peak; full decomposition)

All SEGPEAK/SEGWORST/settled figures are TRLMap-only by author ruling —
fences (~0.73 b/e at 100M) are reported separately and are NOT in these
numbers. NOTE: fence-byte coexistence at the fold peak (input fences +
published partial-output fences) is measured by nothing today.

Peak dup_e at a 100M bottom fold decomposes as, per partition: (a) the
undrained window — up to quantum sealed-but-unpublished SSTs whose output
routes exist but whose source-route removal is not yet legal (~685k
keys/SST); (b) the unjoined window — a full quantum of already-removed
routes awaiting the next frontier's join (pure accounting, now FIXED); plus
overlap double-count (a key contributed by both resident and batch owes one
debt unit per contributing value) and cross-partition skew. 4 partitions x
2 stages x ~2.74M matched the observed 23.36M.

Measured ladder (100M load + 10M churn, skip-verify, SEG trace, adjacent
single arms — NO ABBA yet, treat throughput deltas as drift-bounded):

    arm                peak dup_e   peak acct b/e   worst b/e   deep fold body
    q4, no debt fix    23.36M       12.622          13.660*     (100M/100M run)
    q4 + debt fix      11.64M       11.394          12.082*     35.34s
    q2 + debt fix       7.13M       11.256          11.729      40.08s (+13.4%)

    * these worst samples carried live migration staging; q2's did not —
      the worst-column comparison flatters q2 slightly.

Logs: `bench/results/debtfix_q4_100m.log`, `debtfix_q2_100m.log`.

Residual peak-over-settled after the debt fix (11.394 vs 8.93) decomposes as:
~0.95 b/e of genuinely-coexisting duplicate routes' bytes carried on the
honest denominator (the quantum controls this; q2 measured it down), and
~1.5 b/e of dual-generation chunk tables/skeletons (physical 10.44 vs 8.93
settled): the new generation's full table set attaches while entries stream
in, and the old resident's tables persist until commit because hash-scattered
removals can never empty whole chunks (the key-vs-hash wall). Known levers
for the table share: the stashed-and-approved 4096-slot-chunks +
rank-directory change (~-0.5 b/e), and structurally the in-place bottom
merge, which is currently mutually exclusive with eager retirement.
Reconciling those two designs is the open architecture question.

Also observed: worst single-window false-candidate rate 19.8% mid-fold
(routes ahead of the published frontier are benign false candidates until
their seal publishes — the quantum's read-side cost, concentrated in fold
windows; miss stayed 0 throughout).

## Open items, in priority order

1. **Author decisions:** quantum default (q2 buys peak dup -39% and worst
   -0.35 b/e for ~10-15% deeper fold bodies — wants a proper ABBA before
   shipping as default); what to commit and in what order.
2. **Shallow-merge quantized retirement** ("everywhere" directive) as its own
   measured 100M A/B — shallow merges still fully duplicate routes until
   commit; their coexistence is part of peak bytes.
3. **Flush and WAL retry audit** — flush.cpp/wal.cpp syscall sites still
   propagate errors the old way (flush benefits partially already: the shared
   AsyncPageWriter retries). Same taxonomy should apply.
4. **q1/quantum-shape questions** from the morning handoff remain (aggregate
   vs per-partition frontier).
5. **Tier-0 ENOENT anomaly** — still unexplained, never reproduced;
   [compact-enoent] diagnostics remain armed; mid-merge vanish now aborts
   loudly instead of silently truncating.
6. **Fence coexistence at fold peak** — unmeasured; a per-second
   BucketMetadata byte sample with running-max would answer it.
7. In-place bottom merge vs eager retirement reconciliation (the big one).

## Traps for the next agent

- The 20M structural gate needs `--memtable-mb 4` (deep engagement: 4 bottom
  folds); with 32MB sets a 20M run does ONE shallow merge and the eager path
  never fires. Scale/throughput claims stay on 32MB + adaptive linear.
- Injection knobs are load-bearing for failure-path verification; without
  `AXIOM_INJECT_IO_SITES` + the per-site cap, flush pwrites or the first hot
  site consume the whole budget.
- pgrep is sandbox-session-isolated on this box; check the data dir, and
  never overlap runs.
- SEGPEAK comparisons across the accounting changes need footnotes: the
  honest meter reads HIGHER on the same physical state (old-denominator peak
  8.82 at 100M is NOT comparable to today's 11.39).
- `tail -f` on a not-yet-created log exits silently; use `tail -F` in
  monitors.

## Working tree at handoff

```text
 M CLAUDE.md                    (rule 1 rewritten: turn-final replies; harness facts)
 M include/async_page_writer.h  (worker retry with buffer in hand; alloc retry)
 M include/trl_map.h            (morning: duplicate_entries accounting)
 M src/bucket_id_allocator.cpp  (refused marker -> id back to PENDING)
 M src/compaction.cpp           (eager quantized retirement + block-and-retry +
                                 debt-at-completion + deletions per this doc)
 M src/database.cpp             (flip-before-unclaim everywhere; ENOSPC-retry
                                 unflip; pre-body-only failure branch)
 M src/main.cpp                 (morning: SEG accounting_e/dup_e/stage_e lines)
 M src/sorted_run_reader.cpp    (pread retry; truncation + rollover-ENOENT aborts)
?? include/io_retry.h           (new)
?? bench/progress_monitor.sh    (untracked, author to adopt or drop)
?? docs/handoff_2026_08_05_eager_bottom.md
?? docs/handoff_2026_08_05_block_retry_and_dup_debt.md   (this file)
```

Preserve all of it. If review accepts, a sensible commit split: (1) the
morning's quantized retirement + SEG accounting ("retire bottom routes behind
quantized seal frontiers"), (2) block-and-retry failure model + deletions,
(3) debt-at-completion accounting fix, (4) injection/testing knobs.

## Epistemic status

Verified: everything in the Verification section; the dup_e decomposition
arithmetic; the phantom-debt halving.
Not verified: q2's fold-body cost beyond single adjacent arms (needs ABBA);
anything about shallow-merge retirement; flush/WAL sites under the new
taxonomy; fence bytes at fold peak; the tier-0 ENOENT root cause.
