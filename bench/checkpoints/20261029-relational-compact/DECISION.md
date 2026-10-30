# Compact relational format

User approved implementation on 2026-10-29 after examining the 26.64% logical
record growth. Parent objective: remove avoidable relational API cost without
performance regressions. Current priority: compact the representation; do not
insert another optimization ahead of this change and its validation.

Evidence: docs/relational_api_cost_investigation.md; archived old/new source,
CPU/I/O and paired boundary counts. 25.68 GB of growth duplicates primary keys;
9.23 GB is prefixes; 5.17 GB is value metadata. Dependency remains business
operation -> typed encoding/checks -> native transaction -> publication/WAL.
The change reduces bytes, temporary row construction and encoding work without
changing ownership, durability, engine resources or physical concurrency.

Implement storage format 2 for new tables: ordered length-prefixed uint64
namespace IDs and a one-byte kind; primary fields only in keys; schema-compiled
non-primary value layout; nullable-only bitmap; final variable field consumes
remaining bytes; one version byte for nonempty values; empty values where no
fields exist. Preserve unique-index owner suffixes. Existing tables remain
format 1. Catalog format 3 gates old readers (format 2 already denotes the
unfinished FK feature); garbage records retain their table's storage format.

Invariants: arbitrary bytes and UTF-8 validation; ordered numeric/string keys;
NULL distinct from empty; unique ownership; index/base snapshot consistency;
unchanged strict Insert/Update semantics; savepoint and conflict correctness;
online index recovery/drop reclamation; no implicit migration or layout mixing.
Existing unrelated FK/native edits are backed up and preserved.

Acceptance: exact codec sizes and malformed-data checks, legacy read/write
reopen compatibility, mixed-format indexes/reclamation, release + sanitizer
relational/concurrency/recovery gates, shared business-operation equivalence,
then unchanged 999,561,142-entry, 16-loader, 96-caller, 600/1800-second production
profile with all configuration guards. Small fixtures are not performance
evidence. No commit/push. No representative benchmark active yet.

2026-10-29 qualification finding: ASan/UBSan mutation testing exposed a native
scan visibility bug with both compact and legacy rows. At model step 240, scan
snapshot 1608 returned index record sequence 235 from source bucket 9 although
published output bucket 11 covered that key and had collected its tombstone.
Reopen was consistent. The scan only deferred the interval containing its start,
then resumed sources without honoring later completed intervals. Source-prefix
retirement could therefore remove the tombstone while an older source copy
remained visible. This is a concrete correctness blocker to the format rollout.

Added deterministic database_scan_compacted_deletion_coverage: two disjoint
published intervals, collected deletions, retained gap/suffix, forward/reverse
iterators, ordinary/bottom/seal publication, and narrower redirect authority.
Before: 31 rows returned versus 30 expected. Fix: retain all exact output
coverage with the immutable output owner and skip covered source intervals,
including inclusive endpoints. Normal publication shares existing range arrays;
no per-record index, extra point probes, new resource knobs or persistent format
change. The original covered-start I/O deferral remains an optimization. New
regression and four relational variants passed; final broader qualification is
running. Two pre-checksum scan fixtures also needed record-size arithmetic to
use the checksummed page payload, preserving their exact-fit assertion.

Build provenance correction: the first sanitizer runner accidentally reused the
local directory named build-release and configured it as Debug/ASan/UBSan.
Those artifacts are sanitizer-only; none was used in a performance run. Final
Release artifacts will be built in a fresh build-performance directory with
explicit clean linker flags. All failed attempts and diagnostic receipts remain
under /mnt/ebs-archive/axiom-relational-compact.20261029. Temporary per-key scan
tracing has been removed. Representative run has not started.

The broader scan gate also reproduced a separate checksum-prefix defect: a bad
prefetched page discarded earlier fully verified records. ReadScanPages now
exposes only its verified prefix; reaching the damaged page reports Corruption,
and iterator lookahead preserves already completed records. Plain multi-record
Scan still fails/clears its result when requested data is corrupt. No new buffer,
cache state, healthy-path I/O or checksum pass. The exact-fit scan-limit test now
requires Corruption rather than the pre-checksum generic I/O error. Existing
page-corruption/cache-admission gates are included in final qualification.

The representative driver will use the original standalone benchmark CMake
entry point and compiler flags. Root Release tests are a separate build, because
root CMake adds architecture/frame-pointer options to its driver target that
were absent from the validated standalone driver. This prevents build-mode or
compiler-flag drift from being mistaken for a format speedup.

COMPACT RELATIONAL REPRESENTATIVE RUN ACTIVE 2026-10-29T03:01:47Z: All sanitizer/native/Release/shared-business/semantic/compatibility gates PASS, including 40 repeated mutation runs. Compiler flags match 60 archived units. Unit axiom-ycsb-eval-relational-compact-r1-20261029.service, invocation f1ee2135c05949fd9c601b6e03e2c13b, controller PID 310304/ticks 365330890, native PID 310321/ticks 365331333. Packet /mnt/ebs-archive/axiom-relational-compact.20261029/representative-axiom-r1. Same 999,561,142 entries, 16 loaders, 96 callers, 600/1800 seconds and validated engine/storage profile. Raw free headroom 1,155,662,872,576 bytes; 31,270 existing catalog nodes guarded. No stop request, no queued benchmark successor. Monitor to completion, verify retained namespaces and device-permission restoration, analyze load/throughput/latency/CPU/RSS/I/O/routing/cleanup against old relational and hand-managed controls. Format logical-byte reduction is 22.15%; no measured performance conclusion yet. Native scan correctness fixes are part of the candidate and documented. Parent read-reuse/API remediation and deferred FK qualification remain open. No commit/push.


COMPACT FORMAT COMPLETE; REMAINING API COST INVESTIGATION ACTIVE 2026-10-29T04:05:37.943865+00:00: User explicitly asks why the compact relational layer still trails hand-managed. Representative compact run PASS/inactive/success; finished 2026-10-29T03:54:46Z, unit axiom-ycsb-eval-relational-compact-r1-20261029.service, invocation f1ee2135c05949fd9c601b6e03e2c13b, controller310304/ticks365330890, native310321/ticks365331333. 51,318.01 commits/s vs old47,685.92 (+7.62%); load646.29s vs765.44s; peakRSS4.766 vs5.145GiB; CPU471.09 vs489.25us/commit. All validations, retained31,270nodes and permission restoration PASS. Caveats: maximum latency200.13vs140.61ms; finalclose9.01vs0.65s (pending compaction source retirement), whole lifecycle3170vs3280s. Doc docs/relational_compact_format.md; analysis /mnt/ebs-archive/axiom-relational-compact.20261029/comparison-analysis.json. Remaining hand-managed gap17.88%; CPU471.09vs343.23us/commit, device bytes now close. Current next action: same-fixture dynamic call/allocation comparison using both adapters on the qualified compact native library, exact settings/provenance guards, then decision-driven remaining-cost report. NewOrder contributes~70% of weighted mean gap, Payment~19%; serial rereads/insertion checks remain. No active representative benchmark, no stop request, no production configuration changes, no commit/push. Deferred FK acceleration/qualification and broader product objective remain open.

