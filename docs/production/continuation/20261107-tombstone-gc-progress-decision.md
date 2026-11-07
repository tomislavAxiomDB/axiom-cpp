# Compaction progress during writer admission

After the snapshot-rotation correction, the 32-caller mixed fixture stopped at
2,154 operations and timed out. The captured stacks establish a circular wait:

- Manual compaction waits in `TombstoneGcBefore` for the active-set lock.
- A range-delete writer holds that lock while waiting for a prepared memtable.
- The preparer needs pipeline memory released by flush; flush is waiting for
  compaction to drain full L0 capacity.
- The manual-compaction owner has paused the background compaction workers.

`mixed-stress-v2/stall-stacks-root.log` and the failed qualification retain the
evidence under `/mnt/nvme1/axiom-production-continuation-20261104`.

The census needs a stable readable image, not writer admission ownership. It now
uses the existing reader hazard/refcount handoff to pin the active table, then
pins queued/flushing tables under the existing queue lock before inspecting run
metadata. The initial completed-sequence observation still covers unfinished
writers. A concurrent flush publishes its run before releasing its memory image;
concurrent later writes cannot lower the initial bound. Duplicate pins during a
rotation are conservative and independently released.

Vector insertion precedes incrementing the reader count, and a scope guard clears
the hazard if insertion throws. There is no additional per-key state, tuning,
new capacity or change to reclamation eligibility.

The directed `--tombstone-gc-progress-only` case holds writer admission ownership
and requires the census to finish independently with the exact oldest sequence.
It releases the test lock before reporting failure, then checks coverage across
flush. The snapshot-only engine fails exactly this independence assertion.
Qualification evidence lives under `tombstone-gc-progress-v1`. The mixed workload
must still pass before the 30-minute run or refreshed packages are accepted.
