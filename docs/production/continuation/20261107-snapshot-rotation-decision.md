# Snapshot ownership across rotation

The new 32-caller mixed correctness fixture aborted in a flush with
`snapshot predates protected memtable history`. The debugger reproduced a live
snapshot at 4151 against a table spanning sequences 4150–4163 whose protected
history began at 4164. Evidence is retained under
`/mnt/nvme1/axiom-production-continuation-20261104/mixed-stress-v1`.

A point writer reserves its sequence before selecting a memtable. The snapshot
path pinned a protected active owner, captured its boundary, checked that the
owner remained active, and waited for earlier writers. Rotation during that
wait could let an earlier writer install into an unprotected successor. The
snapshot then registered its old boundary without checking that successor.

The correction rechecks the active owner after earlier writers finish. If it
changed, the tentative boundary and owner pin are released before taking the
existing fenced initialization path with a fresh boundary. If it did not change,
later rotation is safe: remaining writers all have sequences after the cut.
The pin prevents pointer reuse during the identity checks. Registration retains
the existing sequence-slot/registry handoff. No point-write path, configuration,
allocator, TRLMap representation or memory bound changes.

`--snapshot-rotation-only` in `test_owned_batch_publication` forces this schedule
with the existing cut hook, real force-flush rotation, and a test-peer delayed
point reservation/installation. It checks that the returned snapshot's history
can be flushed, that a fresh cut contains the later completed update, and that
data and memory bounds survive flush. The old engine fails exactly the history
protection assertion; all test-owned waits are released first. Evidence and
qualification state are under `snapshot-rotation-v1` in the same artifact root.

Acceptance requires the directed test, existing snapshot/publication checks,
short Directory/pool mixed checks and the planned 30-minute mixed run. Until
those complete, this correction and the production objective remain pending.
