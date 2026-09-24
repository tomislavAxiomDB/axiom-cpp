# COMPLETE: B/C/D original-policy evaluation

FINAL2026-09-23: ALL B/C/D finishedexit0/PASS; campaign COMPLETE14:09:47Z.
D final1,174,980ops/s,5Bload3,476,060/s,HWM8.504704GiB,FPR1.8181%,alllive
non-L0 K38. D mean/peakloan226.621/349.043MiB,SSTcachehit3.565478%,memtable
hit55.982145%. D cleanup9.45632s. All child identity/settings/input/completed/
analysis manifestsPASS; exact tracked PIDs absent; coordinatorinactive/MainPID0/
Resultsuccess. RawNVMe2permissionsroot:disk0660. Rootfree~891MiB. No active
requested benchmark remains; do not relaunch or reformat based on old entries.

Completed parent evaluation: actualfresh5B B1B,C500M,D1B,allvalidated/reported.
Campaign RESULTS.md holds all metrics,resourcebounds,caveats and historical
comparisons. B914,139/s,C700,088/s,D1,174,980/s; historicalfixedcache B871,670,
C484,718,D1,130,570/s had different WAL/FPR/geometry/workspace. Notpurecachegain.
No policyfix,commit,push,resize,ornewcontrolperformed. Originalengineimplementation
remainsdirtyalongsidepreexistingflushworkspacework. gitdiff--checkPASS.

Shared-cache implementation objective still has two identified restrictions:
forecast-based unnecessary shedding, and idle active/prepared reservations
preventing near-full608MiB borrowing. Read UNRESOLVED-POLICY.md and the full
ownership/budget/preparer/rotation/recovery/test paths before implementing their
correction. The completed sweep is NOT evidence of corrected-policy performance.

Historical monitoring and launch record follows; all RUNNING notes below are old.

LATEST2026-09-23T13:55:36Z: D completedfresh5Bload1438.41s/3,476,060inserts/s.
D workload11,622,897/1B in10s,1.162Mops/s provisional. NativePID1275496,
same trackedidentity below; peakRSS8.504704GiB,loan227.636719MiB. Root~900MiB
free. B,Cvalidated/archivecomplete. ContinueDthroughvalidation,finalanalysis,
allcampaignhashes/status andreport. NO stop or policychange occurred.

LATEST2026-09-23T13:31:26Z: B and C completedPASS. D active; MUST finish D
before closing this evaluation. C final700,088ops/s/500M,load3,486,760/s,
HWM8.526955GiB,FPR1.7988%,live K38throughout;mean/peakloan105.874/106.230MiB,
32.173860%SSTpagecachehits,0.025471%memtablehits,noforegroundshrink/reclaim.
C artifacts and comparison caveats appended to campaign/RESULTS.md; C analysis
manifest added. HistoricalC484,718/s,notmatchedsource/FPR/WAL/geometrycontrol.
D unitaxiom-ycsb-postload-shared-cache-bcd-e2y9pmoq-d.service started13:29:29Z;
runner1275199/ticks58057070,wrapper1275493,native1275496/ticks58064075.
D is fresh5Bload then1Bops,unchangedbinary/settings,awaitingfirstnonzeroHB.

User called106MiBloanon608MiB withNOwrites inadequate and clarified that
essentiallyALL608MiB should be usable for cache in sustainedread-only mode.
AnsweredYES,after safedirty-taildrain andreleaseofactive/preparedwritepromises;
returningwritesreclaimbeforeallocation,protected64KiBfloorseparate. Identified
actualCactive239,201,104B(~228.1MiB),immutables0,fullpromises486.5MiB/twoowners:
prebuilt emptysuccessor holdsroughly243MiB of futuregrowth. Policy additionally
withholds~15MiB. See UNRESOLVED-POLICY.md for both this and forecast-shedding
issues/evidence/designrequirements. No enginefix,stop,ornewcontrolimplemented.
Toldusertosweepremainsunchanged; continueDmonitoringanddeliveractualresults.

LATEST2026-09-23T13:23:29Z: C finished5B load1434.00s/3,486,760inserts/s;
pure-read phase258,537,372/500M,0.698750M/s cumulative,0.701775M/s recent.
Same C PID1228808,peakRSS8.526955GiB. Cache loan106.230469MiB stable,
memtable promises486.5MiB,writer reclaims0. Root free~967MiB. Continue to
C completion/validation,then automatically queued D1B. B report is archived
in campaign/RESULTS.md and per-B analysis manifests; no current stop request.

LATEST2026-09-23T12:56:50Z: B completedPASS; C active; D queued. Read campaign
RESULTS.md for B's validated result914,139ops/s/load3,298,940/s/HWM8.393955GiB,
FPR1.7988%,all live non-L0 K38,cache average229.298MiB/peak349.043MiB,
SST page-cache hit4.364210%,all sampled memory/drain gatesPASS. B finished
12:52:07Z; its unit inactive/MainPID0. B analysis-results.sha256 added.
C unitaxiom-ycsb-postload-shared-cache-bcd-e2y9pmoq-c.service started12:52:11Z,
runner1228472/ticks57833253,wrapper1228805,native1228808/ticks57840268.
C freshload at1.0036B/5B,5.018M/s cumulative,4.639M/s recent,HWM2.379GiB.
User asked FPR(actual1.7988%,target2.5%), whether unnecessary shedding fix
included(answerNO; originalpolicy retained), and previous B(871,670/s,
7.314GiB with WALon/5%/oldergeometry; not purecachecontrol). User said
"Sounds good" after original-policy disclosure. No new fix/stop/control
authorized. Continue actual C500M and D1B to completion, not just discussion.

User explicitly corrected the premature stop and requires actual B,C,D runs.
Parent objective is all three completed, validated and reported. Do not stop
at B, a side question, a launch, or a failed/inconclusive candidate. Exhaust safe
in-scope remedies if a runner/checker fails; do not restart/erase an active DB.

Campaign: /home/ubuntu/axiom-shared-cache-bcd.20260923.e2y9pmoq
Coordinator: axiom-ycsb-shared-cache-bcd-e2y9pmoq.service, PID1178788.
Campaign status: campaign-status.json (atomic, latest completed arms and child).
Launched2026-09-23T12:07:14Z. Frozen script/config/input manifests root-resident.

Initial B child launched2026-09-23T12:07:15Z:

- Unit axiom-ycsb-postload-shared-cache-bcd-e2y9pmoq-b.service.
- Result campaign/runs/B; tracked-service.status inside.
- Runner1178799/startticks57563669; wrapper1179068;
  native1179071/startticks57570688, started2026-09-23T12:08:25Z.
- Fresh raw headerPASS, discard completed12:07:24Z, standard60s settle.
- Predecessor A exact completed state07:36:50Z, runner1123496/ticks55726391,
  native1123768/ticks55733375, no remaining process. All manifestsPASS.

Same qualified binarySHA b157e5b9b7b47359316821c2007b7d92a5edf06cf366745defeba4a4399bccd4,
including known reactive cache policy; NO engine/policy changes during sweep.
Each arm fresh5B load16clients, then96clients: B1B, C500M, D1B. WALoff,
2.5% FPR,1x11,960,320-byte shards/608MiB pipeline,64KiB obligatory floor and
sharingON, rolling bottom/oversized incoming fold. Exact same directNVMe2
serial/2TiB range as A. C/D automatically follow only after previousPASS,
unit inactive, exact PID/tick checks, hashes, no device holders and restoration.
No stop request, no unchanged control, no commit/push. User did not authorize
reinterpreting the B/C/D request as speculation; continue monitoring/delivery.

Storage: reclaimed238.3MiB by atomic hardlink dedup of explicitly listed
byte-identical immutable archive executables/source tarballs (dedup_archives.py).
Every path/content/hash preserved; no logs/results deleted. Initial whole-sweep
headroom passed768MiB safety floor +110MiB/arm forecast. New binaries/archives
hardlinked too. Root free~1.1GiB at launch. Do not move progress to ephemeralNVMe.

Poll40–50s: python3 -B CAMPAIGN/live_full.py CAMPAIGN/runs/ACTIVE_ARM.
Report phase, ops, cumulative/recent throughput, cache loan/peak and HWM.
No final until all three results are validated/reported, user redirects/stops,
or a concrete authority/external blocker remains after safe alternatives.
If interrupted, read campaign-status.json and tracked child status before action.

Side questions do NOT cancel monitoring: user asked whether "recovered" meant
DB recovery (no: disk-space dedup), then what fills root. Read-only du found
axiom-cpp17.6GiB (bench/results4.8GiB,third_party5.6GiB,many old builds),
NVMe preservation archive9.6GiB, .codex6.4GiB (packages3.4GiB,sessions2.3GiB).
No cleanup of those directories authorized/performed. Only the already-recorded
byte-identical archive dedup occurred. Actual DBs are on rawNVMe2. Latest B
12:10:09Z:435M/5B,4.35M/s cumulative,3.47M/s recent,HWM1.44GiB,loan0.

## Monitoring update 2026-09-23T12:45:27Z

B finished its 5B load in1515.64s at3,298,940 inserts/s. Its workload is now
640,340,515/1B,0.914772M ops/s cumulative,0.921930M/s recent60s. Native PID
still1179071; peak RSS8.393955GiB. Cache current227.636719MiB, peak349.042969MiB.
Early221.4s workload sample: mean cache loan218.245MiB, zero1.628% of time;
these are provisional capacity measurements, not cache-hit/speedup claims.
Continue through all B,C,D; no stop or implementation-change authorization.

Historical post-policy B/C/D run.log AXIOM_CONFIG lines confirm WALenabled,
FPR0.05; current is WALoff,FPR0.025 and newer rolling geometry/workspace/cache.
Historical B871,670/s,C484,718/s,D1,130,570/s therefore are context, not isolated
cache-off controls. Do not launch new controls without user approval.

User also asked whether root can grow online. Answered yes using AWS official
Elastic Volumes + filesystem-extension docs; NO resize was authorized/performed.
Verified root:50GiB Amazon EBS nvme0n1, serialvol076deaedef4588df7,
volumeIDvol-076deaedef4588df7; ext4 nvme0n1p1 mounted/. growpart and resize2fs
installed. Explained console volume growth followed by growpart nvme0n1 1 and
resize2fs nvme0n1p1 after optimizing/completed; snapshot recommended. Never
stop/reboot or touch localNVMe for that informational question. Root free~1.1GiB.
