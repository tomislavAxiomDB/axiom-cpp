# COMPLETED: 1x FPR-target sweep

Both authorized fresh 5B loads +1B workloadA +cleanup are complete.
See RESULTS.md and comparison.json for exact results/caveats. No active run,
queued replacement, commit or push. Do not relaunch either completed arm.

HALF (target0.025):
/home/ubuntu/axiom-fpr-1x-half.20260923.qqjfpyrg
unitaxiom-ycsb-postload-fpr-1x-half-qqjfpyrg.service
runner994849/ticks54917325,native995085/ticks54924297,wrapper995082.
Trackedstart04:46:11Z,nativeload04:47:21Z,finished05:22:28Z.
Exit0,validationPASS,permissionsrestored; verified before quarter reused scratch.
Load3.41398M/s/1464.57s,A1.58592M/s/630.548s,cleanup9.96618s,
total2105.08418s,HWM8.559738GiB,FPR1.7988%,allliveK38,
routing12.142014bits/physicalentryexcludingfences.
8042observedparallelflushes,0fallback;1037completeboundprofiles,1incomplete,
0observedviolations. One oversizedfold/commit,0retries. No live reservations.

QUARTER (target0.0125):
/home/ubuntu/axiom-fpr-1x-quarter.20260923.c04qm3jo
unitaxiom-ycsb-postload-fpr-1x-quarter-c04qm3jo.service
runner1043221/ticks55138801,native1043475/ticks55145786,wrapper1043472.
Trackedstart05:23:06Z,nativeload05:24:16Z,finished05:59:25Z.
Exit0,validationPASS,permissionrestore05:59:22Z; serviceinactive/dead,
alltrackedPIDsabsent,deviceclosed/root:disk0660.
Load3.40461M/s/1468.6s,A1.59029M/s/628.815s,cleanup9.22685s,
total2106.64185s,HWM9.065437GiB,FPR0.9078%,allliveK39,
routing13.153544bits/physicalentryexcludingfences.
8027observedparallelflushes,0fallback;1033completeboundprofiles,2incomplete,
0observedviolations. One oversizedfold/commit,0retries. No live reservations.

Same exact qualified binary in both new arms:
b97845e6dee10ac3d87b5508da10baeafd50a962842d5c6bfc75943bb5200652
Basea2de03a +archived uncommitted reserved-flush-workspace patch.
Both1x budgets11960320bytes/shard,637534208pipeline;adaptive32->16,
16load/96Aclients,WALoff,64KiBcache,rollingbottom/oversizedON,rawdirect,
noRSS cap/profiler/engine/harness/hostchange.19enginegates reused,7runnertestsPASS.
Input/manifest/completed-results hashes verified. Analysis manifests bind
RESULTS/JSON/geometry/liveK; all source/binary/results on root filesystem.
No stop request applied to either. All historical stop requests are exhausted.

Archived5%reference:
/home/ubuntu/axiom-v39-pipeline-sweep.20260922.i_0w_yek/runs/1x
3.47983M/sload,1.59075M/sA,HWM7.891380GiB,FPR3.5683%,allliveK37,
routing11.131459bits/entryexcludingfences,total2072.99086s.
Older binary predates workspacefix: not a perfectly isolated FPR-only pair.
Historical extra checker failure separately revalidated; frozen failure retained.
Half andquarter load-1.89%/-2.16%,A-0.30%/-0.029%,total+1.55%/+1.62%.
Do not claim cache-miss causality or statistical significance from single runs.

Half non-L0 geometry reconciles, but nativeL0=786865 versus loggedbirthsum765844:
do not claim exact L0 per-run reconstruction. Native uniformwidth38 establishesK.
Quarter all reconstructed/native populations agree. No database reopen or
persistence-only TRL reads. Existing performance bottlenecks are not claimed solved.

Future-only discussion retained: obligatory/non-reclaimable cache-capacity floor
(e.g.64KiB) plus elastic borrowing from spare pipeline budget. Preserve total
accounting,ingestionheadroom andcompactionprogress; capacityprotected,contents
normallyevictable. No implementation authorized/performed. Benchmark task complete.
