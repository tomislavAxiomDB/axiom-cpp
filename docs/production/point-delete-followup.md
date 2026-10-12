# Point-delete exact bottom reclamation

Implemented and qualified after the x9lk3szy measurement finished. The epoch and
streaming paths already reclaimed covered bottom tombstones, including an empty
bottom followed by reuse. The remaining complete-output exact retirement path
passed a zero GC boundary, retaining keys even when coverage permitted removal.
Recovered overlapping bottom fragments and legacy direct compaction callers can
select this path.

## Failure and change

Build/tests-25 established the pre-fix failure with two recovered physical bottom
fragments: the merge emitted 32 deleted keys and failed the physical reclamation
check. Evidence remains at `/mnt/nvme1/axiom-delete-2355186` and
`/mnt/nvme1/axiom-semantics-tests-25.log`. Earlier tests-23/24 failed because the
fixture registered its recovered fragment incorrectly; they are not engine-bug
evidence.

Both `MergePartition` call sites now pass the safe GC boundary to exact route
retirement. The existing bounded source-provenance stream includes every route
contributor for discarded keys, including the resident. Discarded keys produce
no record bytes, output hashes or durable witnesses. Surviving resident keys
still reuse their routes. The existing protocol publishes complete output in an
alias-closed domain before retiring source multiplicity; fingerprint aliases do
not turn a deleted key into removal of another key's surviving route.

Refresh buffers drain independently of whether output witnesses exist, on the
existing 65,536-consumed-key cadence and at the final tail. Delete-only output
therefore cannot accumulate an unbounded refresh vector. Output key accounting
excludes discarded keys. Stable bottom route values remain excluded from the
terminal-empty source-value check because live output may use them.

No TRLMap representation, steady/transient memory bound, witness replay rule or
ordinary point-write publication mechanism changed.

## Qualification

- Tests-26: focused `database_delete` passed in 10.38s after the fix.
- Tests-27: 11/11 passed in 200.42s with paced compaction, covering Delete, Scan,
  sizing, rolling/resident folds, bottom crash recovery, metadata and route
  multiplicity. The Delete fixture now also forces a fingerprint collision and
  a width refresh in direct resident-reuse compaction.
- Tests-28: 5/5 passed in 18.56s with legacy compaction: Delete and all four
  streaming/rolling crash and finish-recovery cases.

Logs are `/mnt/nvme1/axiom-semantics-{build,tests}-NN.log`. The physical fixtures
cover all-deleted output, one retained empty value, incomplete outside-version
coverage, recovered overlapping fragments, equal route fingerprints and width
refresh. They check Get/Scan during publication, physical records/routes and
durable witnesses, clean reopen, reinsertion and another merge into the empty
bottom. Incomplete coverage retains tombstones rather than resurrecting data.

The separate queue/delete workload is the next functionality/performance check.
Atomic WriteBatch, DeleteRange and write-stall behavior remain in M3; this fix
does not complete M3 or the parent M3-M8 objective. The complete x9lk3szy
performance comparison remains in `bench/checkpoints/20261005-point-writes/FINAL.md`.
