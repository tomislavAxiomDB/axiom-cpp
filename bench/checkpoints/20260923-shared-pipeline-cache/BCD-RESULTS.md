# Completed shared-cache B/C/D measurements

All three fresh5B arms completed and validated; coordinatorfinished
2026-09-23T14:09:47Z. Same qualified A binary,b157e5b9b7b47359316821c2007b7d92a5edf06cf366745defeba4a4399bccd4.
WALoff,targetFPR2.5%,1x608MiBpipeline,64KiBobligatoryfloor+sharing,
rollingbottom/oversizedincomingfold,16load/96workloadclients,directrawNVMe2.

| Workload | Operations | Load M/s | Workload M/s | Peak RSS GiB | Cleanup s |
|---|---:|---:|---:|---:|---:|
| B | 1B | 3.298940 | 0.914139 | 8.394 | 8.8074 |
| C | 500M | 3.486760 | 0.700088 | 8.527 | 8.89501 |
| D | 1B | 3.476060 | 1.174980 | 8.505 | 9.45632 |

Cache mean/peak loansMiB:B229.298/349.043,C105.874/106.230,D226.621/349.043.
SST page-cache hit rates:B4.364210%,C32.173860%,D3.565478%,notfractions
of allGetcalls. MemtableGethits:B43.196452%,C0.025471%,D55.982145%.
ActualnegativequeryFPR:B/C1.7988%,D1.8181%;allpopulatednon-L0runK38.
Alljoint608MiBsampledlimitsandterminaldrainsPASS;profilecoveragecaveatsarchived.

Previousfixed64KiB rates:B871,670/s,C484,718/s,D1,130,570/s. Currentdifferences
+4.87%,+44.43%,+3.93% are NOT purecachegains: oldercontrols usedWALon,
5%FPRtarget,oldergeometry/workspace code. No newcontrolwaslaunched.

**Neither policy correction is included:** forecastsheddingstilloverreacts;
C retains486.5MiB ofactive+preparedgenerationpromises andadditional~15MiB
headroom, limitingloan106MiB withnowrites. Intendedread-only mode should
safelydrainremainingdirtydata/releaseidlepromises andlendessentiallyall608MiB,
thenreclaimbeforewritesallocate,withouttouchingtheprotectedfloor.
See UNRESOLVED-POLICY.md. Evaluationcomplete is NOT policyoptimizationcomplete.

Complete evidence/report on persistentroot:
`/home/ubuntu/axiom-shared-cache-bcd.20260923.e2y9pmoq/RESULTS.md`.
Eachrunhasoriginalandanalysismanifests,source/binarysnapshot,configuration,
fullcounts/latencies,CPU/I/O/RSS,routing/FPR/geometry/cache/budgetvalidation.
Finalchecks:childidentitiesandmanifestsPASS,trackedPIDsgone,coordinatorinactive,
rawpermissionsrestoredroot:disk0660. No commit/pushorEBSresizeperformed.
