# Cache actual transaction reads

The user corrected the scope of the initial read-reuse change: inserting a row
must not populate a second transaction cache. Actual point/batch reads and FK
parent reads admit observations. A successful mutation refreshes an observation
only if it already exists. The native transaction private-write set already
retains new rows for the whole transaction; correctness does not depend on a
memtable remaining unflushed. Savepoint rollback still clears observations.

Only `src/relational.cpp` changes production behavior relative to the measured
read-reuse candidate. Strict insertion, row encoding, commit validation, WAL,
engine memory, worker, routing, cache and compaction configuration are unchanged.
A cached absence becomes present before a self-referencing FK check. Refreshing
before the check also avoids retaining a hash-map iterator across a parent read
that may grow the map. Failed writes retain the existing statement-poisoning and
rollback rules.

Qualification passed: ASan/UBSan nine relational/native gates; four root release
relational variants; four benchmark-library variants; deterministic/concurrent
order-workload equality with PostgreSQL and the hand-managed adapter; SQL semantic
comparison with PostgreSQL/SQLite; old catalog rejection and legacy-format reopen.
The boundary fixture verifies that an update of an unrecorded private insert
performs no underlying engine Get, and that an update after an explicit read
performs no native value-read call. Unindexed payloads remain outside observations.

Representative verification passed under the unchanged validated profile; performance did not improve in this comparison.
Evidence: `/mnt/ebs-archive/axiom-relational-read-cache.20261029`.
The prior result remains in [the initial read-reuse report](relational_read_reuse.md).

## Representative result and continued investigation

Same999,561,142 entries,16loaders,96mixed callers,600swarmup,1800smeasurement,
608MiBpipeline,32adaptive shards,64KiBcache floor plus existing sharing,
8flush/4compaction workers,2merge partitions,K8,rolling bottom ON,targetFPR5%,
glibc arenas16,rawNVMe,loadWALon nonsync+Flush,mixedWALsync. All60shared
compiler units match. All initial/updated/reopened validations passed;40,268
retained pool nodes were unchanged and permissions restored to0:6/0660.

| Metric | Previous read reuse | Cache actual reads only |
|---|---:|---:|
| Load seconds | 654.106 | 664.987 |
| Commits/s | 54,919.972 | 53,993.155 |
| CPU us/commit | 427.568 | 433.741 |
| Mean committed latency ms | 1.745 | 1.775 |
| p99 upper bound ms | 8.651 | 8.651 |
| Peak RSS GiB | 4.921 | 4.843 |
| Read bytes/commit | 31,099.643 | 31,389.336 |
| Write bytes/commit | 16,136.654 | 16,409.460 |
| Routing bits/entry excluding fences | 9.220 | 8.966 |

Measured throughput fell1.69%,load elapsed increased1.66%,CPU/commit rose1.44%.
PeakRSS fell1.59%;aggregatep99andp99.9were unchanged. Finalnamespace383,347,851,264B
versus403,582,222,336B,with different completed writes andcompaction states;
not a same-state compression comparison. Reopen66.201s;finalclose0.755s.
The requested cache scope is corrected, but this is not an overall performance
win and does not finish the parent optimization objective.

The paired1,000-operationfixture retained12,664native read checks and identical
logical writes. Foreground requestedallocationbytes30,667,817→29,505,071(-3.79%);
allocations224,597→223,274(-0.59%). A separate846-row insert-only fixture reduced
requestedallocationbytes474,446→341,846(-27.95%),not allocationcount orRSS.

Load sampledCPUfell10,087.68→9,817.86seconds(-2.67%). Current reached950Mentries
10.14searlier and990M1.70searlier,butfinished10.88slater. The final1% took29.88s
versus17.30s. Final20sCPUwas1.3..1.5cores/devicebusy39..43%;staticassignment
balances each caller within3of58.87Minserts. Falling totalthreadcounts and
activeenginecaller samples0..2suggest stragglers,but neither identifies the
exact delayed thread or its wait owner. TimedCallerSlack andIoAccount bytes are
disabled in this performance configuration; do not interpret their zeros as
absence ofwork. Hostprocess/devicecounters andalways-onadmissioncounters are
separate. No noise or precise CPU-versus-wait attribution is claimed.

User explicitly requires continuing to hunt repeated work and pipeline failures.
A diagnostic-only driver is prepared under `load-diagnostic/` to retain this exact
full load,assignment,engineprofile,andnative libraries while exposing per-caller
progress,thread IDs,finish times,rusage,scheduler delay,and targeted CPU/switch
stacks. The measured product code and shared loader are unchanged by that probe.
Root cause and next implementation remain open; this report is a checkpoint.
