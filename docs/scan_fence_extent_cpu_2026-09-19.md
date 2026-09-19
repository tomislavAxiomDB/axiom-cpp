# Cache immutable scan fence extents — 2026-09-19

## Objective and scope

Implement and measure the dominant range-scan CPU fix. The user explicitly
sequenced CPU first, folding afterward. Young penultimate generation folding
and scan-demand admission are NOT part of this candidate. Preserve the existing
uncapped-FD work; no shared YCSB harness changes. The user requested a commit
of both verified changes on 2026-09-19, before the separate folding work. No push.

## Evidence and dependency

Frozen C11 + uncapped-FD 5B/64KiB E profile: after opening large merges,
Database::Scan calls fence_pages for each leased run. That helper walks every
chunk for a maximum on every short scan. Approximately 174,596 descriptors are
visited per query; four loop instructions consume 59.19466% of sampled cycles.
40,573 samples, zero lost, 99.82% resolved leaf cycles. This is independent of
the TRLMap query/allocator/replay path. Detailed evidence is rooted at:

`/home/ubuntu/axiom-5b-af64-uncapped.20260918.4thYq5Bm/diagnostics/scan-fresh-5b.20260919.oa2eebLA/scan-cpu-findings.md`

Replacement dependency: mutable build/extend/trim -> derive two scalar extents
at the EXISTING immutable publication boundary -> readers lease that image ->
O(1) fence/readable-limit loads. No new query lock, allocation, lazy cache,
completion barrier, route table, or per-key state. Publication already traversed
chunks to compute the readable maximum; both maxima use that same bounded work.

## Invariants and memory

- Fence extent authorizes new entries; readable extent additionally permits
  continuation pages. They must never be conflated.
- Both caches refresh even on a copy which already contains cached values.
  Prefix trimming must rebase both, while old immutable readers retain theirs.
- Cache values are process-local, not persisted. Recovery publication derives
  them from durable metadata; no SST or run-metadata format change.
- A zero readable cache retains the exact uncached builder/empty-run fallback.
  Nonzero readable extent validates a fence cache that can itself be zero.
- Exactly one uint64_t per metadata object is added, no dynamic allocation.
  Frozen x86-64 layout: BucketMetadata 232 bytes; ChunkEntry 40 bytes. Candidate
  layout verified as 240/40 by compiled tests and debug layout.
  Routing width, FPR, steady/transient route memory and fence payload unchanged.

## Verification and acceptance

Focused tests cover independent continuation/fence limits, allocation-free
cache construction, explicit refresh, held immutable reader, recovery, empty/
legacy images and prefix trim. Run scan coverage/gap/continuation, pool,
metadata heap-accounting, FD incarnation and crash/recovery gates as well.

Performance: fresh 5B load, full 200M E operations, 16 load/96 workload clients,
64KiB cache, same raw device and environment. Reuse the valid completed E
baseline (66,286.7txn/s overall, ~71,505/s later plateau; 429.94CPU us/txn).
No new control run. Match fresh preparation, account opening compaction and
client-exit tails, and compare CPU/operation, throughput, latency, RSS, routing
quality, complete operation/error accounting and cleanup. No perf recording
inside the candidate score. Reject a result that merely shifts cost to another
phase or memory. A unit test or theoretical removed CPU share is not a speedup.

## Completed result

Build and all 19 selected tests passed; both axiom_core and ycsb compiler flags
match the baseline. Full fresh 5B + 200M E completed 2026-09-19 18:54:22 UTC,
exit 0 and validation PASS. No profiler, harness or compaction-policy changes.

| Metric | Existing control | CPU-only candidate |
| --- | ---: | ---: |
| E throughput, txn/s | 66,286.7 | 112,381 (+69.54%) |
| Process CPU, us/txn | 429.94 | 116.57 (-72.89%) |
| Mean scan latency, us | 1,455.62 | 876.88 |
| Scan p99, us | 4,993.02 | 4,118.53 |
| Whole-process peak RSS, GiB | 7.7353 | 7.7696 (+0.44%) |
| Cleanup, s | 8.03623 | 8.4698 |
| Final physical routing BPE, excluding fences | 9.71777 | 9.70899 |
| Measured negative-query FPR | 3.5763% | 3.5763% |

Cleanup-inclusive throughput improves 69.19%. Scan p99.9 and p99.99 do NOT
improve: 9.028 -> 9.298ms and 16.769 -> 17.465ms (+2.99%/+4.15%). Opening
compaction/admission tails remain a separate issue. All operation/error and
WAL drain gates pass; peak pipeline reservations remain 637,534,208 bytes and
final reservations/queues/duplicate routes are zero. Device permissions restored
to root:disk 0660; user service inactive with Result=success.

The fixed post-opening 300..420s interval, chosen in advance, shows 74.3K ->
132.7K txn/s and 407.2 -> 105.6 CPU us/txn, despite slightly MORE runs/pages per
scan in the candidate. Full-run device reads are essentially unchanged at
5,138.11 -> 5,142.90GiB; writes are higher, 561.87 -> 596.45GiB. These checks
support a real reduction of CPU work rather than a favorable low-work layout.
Later rate variation follows per-scan page count while CPU remains ~100..110us/
txn. Scan I/O/fan-out, admission tails and the separate B/D folding problems
remain; this change does not purport to solve those.

The CPU candidate is accepted. Detailed caveats, latency distributions,
reproduction, scope boundaries, frozen binary/source patches and telemetry are
preserved on the persistent root filesystem in
[the full report](/home/ubuntu/axiom-fence-cpu-5b.20260919.vJsO4IGU/results.md)
and [machine-readable comparison](/home/ubuntu/axiom-fence-cpu-5b.20260919.vJsO4IGU/comparison.json).

Folding is not implemented here. A future selected-young-run fold can reuse the
bottom-tier logical-ID/physical-generation separation, with value-scoped route
replacement and durable generation recovery, leaving the giant sibling alone.
The user's requested ordering, CPU measurement before folding, is preserved.

Candidate scratch build:
`/mnt/nvme1/axiom-fence-cpu-build.20260919.7kzu3zkG`.

## Committed reproduction tooling

`bench/compare_scan_cpu.py BASELINE_DIRECTORY CANDIDATE_DIRECTORY` reproduces
the complete comparison from the frozen root artifacts. It uses the committed
`bench/analyze_ycsb_interval.py`; no database is opened or changed. The exact
strict validator is `bench/validate_ycsb_5b.py` (including `--self-test`).
`bench/checkpoints/20260919-fence-cpu/runner.sh` preserves the exact guarded
launch as historical evidence, not an instruction to overwrite a retained pool.
Its source/binary/output identities must be deliberately replaced for a new
candidate; it must never be blindly rerun. The original report and result
checksums remain immutable in the root artifact directory.
