# Range deletion: representation and publication requirements

M3 current implementation slice, 2026-10-06. The WAL-off DeleteRange API and
batch path are implemented; integrated database qualification passed.
WAL batch framing remains deferred and WAL-enabled range writes reject before
effects. The preceding write-stall qualification passed all 136 engine
checks and native adapter gates at 02:08:32Z, before range source changes began.

## Required semantics

`DeleteRange(begin, end)` covers `[begin, end)` and suppresses point records with
lower sequence numbers. Both endpoints are arbitrary binary keys. Empty begin
is valid; begin greater than or equal to end is rejected. Later Puts remain
visible. Batch order also applies when a point operation and a range operation
overlap, including at the same begin key.

A range marker must survive a later point overwrite at its begin key. Similarly,
a newer, shorter range with the same begin cannot discard the older range's
remaining coverage. Keeping only the newest hash-slot record for the begin key
is therefore insufficient. Markers need independent retention and lookup.

The TRLMap continues routing point keys. A range in a newer run can cover a key
without having any route for that key, so checking only the point candidate's
run misses deletions. Keep range indexing proportional to live markers and
endpoint bytes, never to the covered point population. An empty range index
must leave the ordinary routed lookup intact.

## Representation

The immutable interval-index component is implemented with exact bytewise comparisons and
exclusive read-sequence bounds. Preserve original marker sequences for future
M4 reads. A balanced flat interval tree can store subtree maximum-end references
and maximum sequence numbers in O(number of markers) memory; it avoids copying
all overlapping versions into every fragmented interval, which can grow
quadratically for nested ranges. Queries must handle overlapping intervals,
identical begins, exact endpoints and markers arriving out of sequence.

Tests-38 passed against a linear reference model with randomized binary endpoints
and read bounds, plus nested/touching ranges, owned payloads, move/rebuild and
memory-admission checks (0.12 seconds). The 4096-range nested case asserts a
linear requested-byte bound. Queries allocate no heap memory. This establishes
coverage decisions only; it does not enable a Database feature on its own.

Checksummed sidecar encoding/decoding passed tests-39 together with the index
tests (0.12 seconds).
Its portable header carries a magic/version, marker count and payload length;
an XXH3 checksum covers the header and payload. Decoding validates canonical
lengths, intervals, sequences and complete consumption before replacing the
existing index. Tests-41 then passed all seven range/metadata/flush-commit gates
in 0.56 seconds. Immutable shared images have allocation-side accounting;
v5 run metadata references a content-named sidecar by count, size and checksum.
The sidecar file and rename are synced before the referring metadata commit.
Point-only writers retain v4 bytes. Recovery, consistent progressive fragments,
SST-prefix trimming and source retirement preserve the image's ownership.
Range-only metadata needs no point SST. Missing/corrupt/wrong-incarnation files
and inconsistent fragments reject without replacing the prior metadata object.
Failure injection verifies that a failed sidecar file or directory sync leaves
the prior metadata committed, including a retry after the sidecar rename.
Tests-42 passed private range admission, serial/parallel flush with absolute
sequence conversion, range-only flush and the affected write-stall gates.
Builds-43/44 include the read, batch and compaction integration. Tests-43 passed
the six existing point/batch/Scan/range-metadata regression gates in 104.19s.
The four integrated database range tests subsequently passed. Progressive outputs
retain every marker until terminal coverage permits
GC. Get and Scan retry if a range-batch publication crosses their observation.
Committed metadata load errors reject open, because a missing range-only run
cannot be detected by checking point routes.

Update 03:08Z: tests-44/45 passed all four integrated range gates. Tests-46 passed
the expanded six-gate set (24.17s), including whole-run scan avoidance and an
exit after durable empty-output registration. Complete ordinary cohorts can
skip point merging when newer marker coverage spans every input and all routes
in the retiring levels belong to those inputs. Boundary reads establish key
coverage; a durable generation binding names exact physical/sequence identities.
After empty-output publication, the existing level reset retires owned routes;
input files and sidecars still wait for reader quiescence. Mixed cohorts and
selected/fused inputs retain exact per-record merging. The 8192-key fixture read
three boundary records and skipped 502 merge pages. This proves the algorithmic
path, not a representative speedup. Broad qualification is now running.

Update 03:37Z: the first four-case workload qualification exposed an empty-run
compaction bug after the first two cases passed. A marker-only output with an
empty physical SST was rejected from whole-cohort coverage using its marker
sequence envelope, then reached a route-transfer path requiring point routes.
The 101-key regression reproduced the abort in tests-47. The coverage helper now
checks a run with empty point fences for an empty stream before comparing the
sequence envelope; actual point records still require newer covering markers.
Tests-48 passed all five focused range gates, including this regression.

The rebuilt workload packet `axiom-range-workload-qual.20261006.xbc0ecxv`
passed all four fixed cases and all five full Get/Scan model checks per case.
The refreshed 77-gate-per-mode engine qualification is running in
`axiom-range-delete-qual.20261006.wtf179z6`. The prior 76-gate-per-mode run
`_e4r3drl` passed before this fix and cannot qualify it. The one representative
range measurement remains pending. Preserve the failed workload packet
`axiom-range-workload-qual.20261006.h6fte_3e` as evidence.

Update 03:45Z: the refreshed qualification PASSED all 77 engine gates in each
mode, frozen-adapter compilation, native content/reopen and 10M accounting gates.
All 273 engine source hashes match the qualified workload packet. The bracketed
representative measurement is now running; no performance result is available.
See `../../bench/checkpoints/20261006-range-delete/RESULT.md` for exact hashes.

## Read pruning after coverage

The representative packet's first empty-model check passed but took 37.404s.
It reported 440,000 remaining physical routes, 442,009 point bucket probes and
474,339 Get/Scan pages despite newer range markers covering every logical key.
The source currently compares run sequence bounds only against a found point;
it still decodes a covered older point before applying the range overlay.

The narrow replacement compares that same candidate upper bound against the
captured covering marker. If `candidate_max_seq < marker_seq`, skip the point
probe: neither the visible value nor GetWithSeq's winning deletion sequence can
come from that run. Equality and newer/mixed runs keep ordinary point probing.
Coverage is pinned with the same metadata observation and range publication
epoch, so this adds no side index, storage reads or write-completion barrier.

Build-49 and all 16 affected gates passed in 128.45 seconds. The three sequence
API modes assert zero probes/pages for a covered older run in routed/fallback
reads and preserve the exclusive range endpoint, a newer Put and a newer point
Delete. The representative passed using the earlier exported binary and does
not measure this change. Do not attribute its timings to the pruning change or
infer a speedup from the eliminated I/O in these focused fixtures.

## Integration obligations

- Keep private range payloads and index construction inside accounted memory
  admission. Report resident range-index memory separately from routing BPE.
  Preserve the existing point slot layout and TRLMap bounds.
- Publish point records and range markers from a batch together. Readers must
  capture compatible point sources and range coverage. Reading an old point
  image followed by an unrelated newer global range snapshot can expose a state
  that never existed, for example a batch that deletes a range and then Puts the
  queried key. Conversely, new point output must retain its batch's covering
  range information if it appears between queue and disk capture.
- Persist markers in checksummed range sidecars referenced by committed run
  metadata. Marker bytes must be durable before that metadata is committed.
  Clean reopen must restore coverage even for a run containing only ranges and
  no point SST pages. Marker-only runs must remain valid compaction inputs.
- Get, Scan, ordinary/parallel flush, coalesced/fused generations, progressive
  compaction publication and recovery must all carry range ownership correctly.
  These paths are integrated and are included in the current qualification.
- Compaction suppresses covered older points. A bottom marker may disappear
  only after outside-version and outstanding-writer coverage prove it safe;
  deleting its current point population alone is insufficient proof.
- Whole-run deletion requires complete key-range and sequence coverage, no
  required historical version, exact resident-route retirement and existing
  reader lifetime protection. It must avoid rewriting covered point records.
  Do not use persistence-only .trl files as a resident route lookup substitute.

Required database fixtures include a newer range-only run covering older keys,
same-key batch ordering, overlapping ranges, retained older outstanding writes,
empty-key boundaries, complete deletion, reuse, clean reopen, whole-run physical
reclamation and concurrent scans through publication/compaction. Performance
needs its own delete-range workload and resource/storage report. No new control,
profile or repeat measurement is authorized by this design note.
