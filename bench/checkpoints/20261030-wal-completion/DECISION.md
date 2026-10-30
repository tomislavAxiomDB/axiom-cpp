# Execute queued barrier dependencies before sleeping

Parent remains open: eliminate measured transactional/relational duplicate work,
contention and pipeline dependencies without regression or configuration drift.
TRLMap synchronization is excluded. No additional control runs.

The combined catalog-frame candidate reduced write requests/commit10.29% but
improved measured throughput only1.07%; load elapsed increased8.97%, CPU/commit
0.29%, RSS2.43%, and final close grew from0.759s to9.264s. It is not accepted.
Its three source/test files were restored to the qualified readable-memory
baseline; frozen source and all evidence remain archived. This next candidate
compares against that completed baseline, not against a fresh control.

Evidence: the corrected owner trace in metadata-view/passive-waits attributed
43.10% of sampled sync-worker blocking to WAL data completion. Each writer used
about0.31 CPU seconds and spent0.73–0.82 seconds runnable over15.93 seconds;
the sync worker spent2.60 seconds runnable. These are thread-local observations,
not an engine speedup estimate or proof of redundant client wakeups.

Current dependency: drainer transfers an existing stage to one of four bounded
slots -> wake a writer -> writer scheduled -> pwrite -> completion notification
-> sync worker scheduled -> remaining prefix checks -> durability. The sync
worker can be running while an eligible slot is still queued for another worker,
then sleep despite having an executable dependency. It holds no WAL producer
lock while waiting. Queue FIFO order and slot indexes distinguish its immutable
prefix from unrelated successor jobs.

Replacement: WaitCompleted(mark) may claim an already queued slot with index
below mark and execute the existing write/completion path itself, outside the
queue mutex. Otherwise it waits for active eligible jobs. Workers retain their
ordinary dequeue path. Exactly one executor owns each claimed slot, and the
slot stays nonfree until its real write completes. Do not execute later jobs or
extend the barrier mark. Keep four workers, four queued-plus-active slots, the
320KiB payload allocation, frame padding/grouping, rotation, sticky errors and
all durability barriers unchanged. No new queue, capacity, speculative flush or
runtime tuning setting. A fifth executor does not create a fifth in-flight job:
the unchanged four slots remain the physical I/O bound.

Proof before performance: park three workers before dequeue; block the fourth
inside a real pwrite; enqueue another eligible job and a newer job. The barrier
thread must execute the eligible job's physical write while the old job remains
held, without acknowledging early or executing the newer job. Release the old
job and require completion even if the newer job is held. Check bytes, partial
write/EINTR/EIO behavior, sticky failure, exact buffer/slot bounds and drained
ownership. Existing framed WAL, rotation, database transaction, durability,
recovery and shutdown gates protect the integration. Then run the unchanged full
representative lifecycle. A deterministic scheduling proof is not a speedup.

Qualification PASS 2026-10-30T01:13:44.784220+00:00: focused completion-assistance test plus41release tests,9ASan/UBSan cases,4exactperformance-binary relational variants. First frozen candidate passed every gate. Unit axiom-relational-wal-completion-qualify-20261030-r1.service, invocationdda2ceb783ed4252a1ec71758abc3b7d, controller1066238/ticks373246237. Receipt qualification-status.json. Frozen source differs from readable-memory only in WAL pipeline header, new test and its CMake target. Existing SQL/legacy operation parity remains applicable because operation/harness code is unchanged. Full representative acceptance is pending.
