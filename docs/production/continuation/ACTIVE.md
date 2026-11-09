2026-11-09T20:48Z: STD/DIRECT-HANDLE CANDIDATE QUALIFIED; MATCHED RAID5B ACTIVE.
Parent CPU/lock/allocator/compaction objective OPEN. Latest user: "stop making mistakes".
Completed RAID control5b-raid1x-v1 PASS:1290948086ops/1800.006098s=717190.951/s,
+32.918% vs single-device539573/s. Peak7816220KiB (+2.91%single); load1231.592s,
finalreopen55.559s PASS. analysis/acceptance.json andcpu-per-operation.json retained.
Control unprofiled34.796CPU-s/Mops,quiet30.102,merge-active39.222;25.07CPUequiv.
Saved perf report initiallyrefusedownership; explicit-f retryPASS,0lost. Reportsin
control/analysis/cpu-symbols/*-compact.txt. QuiettopscanPrepareMemory5.16%,findpage4.93%,
memcmp4.56%,MemtableGetWithSeq4.06%,ReadScanPages2.63%,mutexunlock2.38%,mutexlock1.83%.
Merge capturesmostlyforeground+coordinator; NOTvalidbulkworkercoverage. Exactpacked
routingcount self3.12%stripeduserprofile,1.96%singleallcycles. No universalcauseclaim.
Focused candidategatesALLPASS beforelaunch. Integrationfixes:rawretirementassertion
movedaftercatalogdurability;renamedpathnameexpectedreadthroughhelddescriptorinstead
oflazyopenfailure(truncation/parser/transportchecksretained);copiedtestfixtureheader;
updatedALLResolveReadLeasesprivatecallers(pointer/count),addedgetsequencegate.
Noenginechangeweakenedchecks. Failedreceiptsretained. std-build/PASS andbinary.json.
ACTIVE /mnt/axiom-artifacts/cpu-repair-20261109/5b-raid1x-std-v1
unit axiom-ycsb-eval-static-cpu-repair5b-raid1x-std-v1-20261109.service
controller1324559/ticks466725325;invocation68facdeebe9947e299558d043dca8059;
launched2026-11-09T20:40:51.519360+00:00;loadworker1324644/ticks466726136.
Binary749c12c592ee545285c38faeb334ab84827692c8780b513f7d3a91a1801c248b;
manifest50aa07a6f78897ef007cc691b260ba691843581e868d4ffeddc431323609fd42.
5B/96clients/1x/rollingOFF;allworkers/FPR/allocator/settingsunchanged;RAID512KiB,
2TiBlogicalpool. EffectiveconfigprobePASS beforeopen. Bothcomplete3.75TBphysical
memberscleared20:40:12–31;newarrayUUIDa85d2cb9-e98f-fe99-7bf4-e03cb16ce0df.
Receiptsinnewroot/storage-reset,one-usefreshnessclaimed;onlyDBonNVMEs/artifactsonEBS.
Latestload1.831B/400s=4.578M/s. Pollevery40–50s. No builds/profileprocessingduringload
orworkload/reopen. Sequenceunchangedload->30minM0->existingboundedfinalreopen.
OnebulkCPUhelperWAITING:axiom-std-bulk-cpu-20261109.service,
invocation679f8c61661c4883813bdc404f8a8d8e;scriptcapture_std_bulk_cpu.py.
Requiresactualrange>=2CPU,route>=1,device>=6GB/s over>=3s;first500mixedseconds only.
20scycles:u99Hzcapture,notprocessing;excludeintervalfromcomparison. Autoquiet>=600s.
NewsourceSEPARATE/UNBUILT/UNTESTED, NOTINACTIVEBINARY:
include/packed_route_count.h,tests/test_packed_route_count.cpp,CMake;TRLMap countbranch.
Exactsmall-tag(<=6bits)membershipword + boundedwordparallelzero-match counting;
no per-entryscratch/counters,nochunktraversal/lock/pin/migration/format changes.
Wider tags keep oldpath. Guard-page+independentbit-oracle testwrittenNOTRUN.
AfteractivePASS:analyzeCPU/throughput/RSS/cleanup andprofiles;thentestkernel+existing
routeprojection/lazywidthconservationandmeasureactualcountCPUbeforequalification.
Do not usebuild_std_candidate.pyresume now:repositoryTRLsourcehasnewunbuiltcount
changeandmustdifferfromfrozenactivecandidate. Needseparateincrementalcountbuild.
No commit/push,noworkers/storage/configdrift,nootherproductionmatrix,no poweractions.

2026-11-09T20:24Z: RAID CONTROL MEASURING; CPU/LOCK CANDIDATE STAGED, UNTESTED.
Parent objective remains nontrivial CPU savings AND representative throughput/device-feeding
improvement across foreground, TRLMap, compaction, write/runtime paths, without settings drift.
User asks explicitly about preparation, allocations, CPU contention and lock contention.
Control /mnt/axiom-artifacts/cpu-repair-20261109/5b-raid1x-v1; controller1262137/ticks466345574,
unit axiom-ycsb-eval-static-cpu-repair5b-raid1x-v1-20261109.service; mixedworker1301928/ticks466469919.
Same binary b3bf7bba0241b7a51d88cf5a87027c0ffe676e63296ed2b715cf906b06731e3e;
5B/96clients/1x/rollingOFF,512KiBRAID0,2TiBlogicalpool. Load PASS1231.592s vs1632.152single
(32.5%greater throughput), total loadCPU-2.67%,peakRSS+0.74%. Mixed at1432s1.013Bops,
707476/s cumulative,peak7816220KiB. Due~20:29UTC plus finalreopen. Poll every40–50s.
Quiet recent25.36CPUequiv, foreground24.26; substantial runnable wait. Flush~.03.
Early large-merge intervals8.1–8.4GB/s vsfio12.09GB/s; range~6CPU,route~4–5,foreground~13.
Do NOT call coordinators the only merge workers:4coordinators,8range,24route; no worker tuning.
Large merge5801publicationrequests,52s summed publication WORK elapsed,11s queue wait;
these are not mutex-hold or CPU timers. Growing metadata snapshots rebuilt repeatedly.
Saved merge cycles:u capture and quiet capture await processing after benchmark completes.
New code adds one scan device-request list (eliminates redundant n-sized requests/copyback),
plus previously staged inline point routes/single winner copy/direct published descriptors.
Open failure now retriesEINTR, unwinds partial descriptors, enters existing terminal I/O owner;
metadata incarnation failure test adds failed-open/old-view-preservation/close/reopen coverage.
All new code still UNBUILT/UNTESTED; active control unchanged. Broader compaction work OPEN.
Tracked continuation axiom-after-raid-control-20261109.service PID1307398,
invocation19e8d06fda1d45d7a7488a8bbb64a393 waits exactcontrolPASS/MainPID0, processes saved
profiles, then runs build_std_candidate.py with frozenO3 and focused gates. No build/report
processing during active benchmark. Status /home/ubuntu/axiom-cpu-repair-20261109/after-raid-status.json.
Prepared NOTEXECUTED prepare_std_raid_run.py and reset_std_raid.py under same directory:
onlyaftergates,freezequalifycandidate/sameconfig; fullphysicalclearbothmembers/newarrayreceipt
before nextcomparison. Do not reuse old fio freshness claim. No new run launched by helper.
Next: finishcontrol; inspectprofiles+gates/fixfailures; qualifycandidate; resetboth and run
sameRAID5B comparison. Parent OPEN, no unrelated production work. Never poweroff anymachine.

2026-11-09T19:45:07.052593+00:00: STRIPED5B ACTIVE; ENTIRE-IMPLEMENTATION STD CPU WORK OPEN.
User reiterated ALL std-library costs, then directed focus to RAID, then asked
for ALL files kept open with direct handles. No unrelated production tests.
Completed clean single-drive5b-1x-v2:971235255ops/1800.006496s=539573.194/s
vs541558.896 baseline(-0.367%). UnprofiledCPU-s/Mops30.598639->28.325042
(-7.43%),quiet-8.49%,mergeactive-6.03%. Loadtime+2.924%,loadCPU+4.849%:
not a blanket engine win; parent OPEN. acceptance.json records limitations.
Fio device-limits-v1 PASS, all data fully discarded from both3.75TBmembers,
fresh512KiBRAID0md0UUIDd68ef754-dae5-2fa8-dab6-12571d7a3de5. CleanRAID peaks:
4Krandomread1.201635MIOPS;randomwrite661195;bulkread7.976GB/s;bulkwrite6.737;
concurrentbulkR+W12.091;random4Kread+bulkwrite9.336GB/s.20s+5sramp,256GiBregion;
these are achieved rates, not universal limits. Expensive perf reportprocessing
accidentally overlapped6NVMe1randompoints; they are EXCLUDED inreviewed-limits.json.
Pendingrepeat service canceled WHILEWAITING beforedeviceactions after userRAID
focus; do NOT restart it. CleanNVMe2reference retained. No reportprocessingduringruns.
Current /mnt/axiom-artifacts/cpu-repair-20261109/5b-raid1x-v1
unit axiom-ycsb-eval-static-cpu-repair5b-raid1x-v1-20261109.service;controller1262137;ticks466345574;
invocatione1bcd4730871497f9b20bd118f422514;launched2026-11-09T19:37:33.968164+00:00.
Same qualified binaryb3bf7bba0241b7a51d88cf5a87027c0ffe676e63296ed2b715cf906b06731e3e;
5B/96clients/1x/rollingOFF/glibcArena16/FPR/workers unchanged;2TiBlogicalpool.
Only authorizedstoragechange nvme2->512KiBRAID0md0. Manifest/predecessor/effective
propertyguardPASS. Wholephysicalmembersclearedafterfio, arraydiscard+emptyformat
beforeload. Logs/results/source/buildsonEBS/tmp only. No machinepoweractions.
Latestworker1262222, load1.495504165B/320s,4.6734505M/s, errorsnone.
Poll.pyevery40–50s; don't end monitoring because userasksquestions.
NEW SOURCE ONLY, UNBUILT/UNTESTED (do NOT substitute for frozen active binary):
-TRlMap::ReadCandidates inline8 (matches existingleaseinline; dynamicfallback),
GetInto/GetByHashInto use same templatedGetByHashInLayoutInto fororder/duplicates/
visibility/migrationlocks. ResolveReadLeases pointer+count, batchcalladapted.
-Memtable::FindLatest returnsimmutablepinnedrecord; GetOnce selectsnewest across
owners then copieswinner onceintoreusablecaller vector. Snapshotpath unchanged.
ReadableMemoryDomain guard now coverswinnercopy/boundcheck, releasedbeforeI/O.
-Userdirecthandleproposal: PhysicalRunFiles::PinOpened, perruncompacttracked
handlemap, perimmutableviewintarray. Opensbeforepublication, reuseacrossviews,
rollbacknewhandlesonpartialfailure; closesatexistingunpin/retireboundary.
ReadBucketPage+ReadScanPages bypass FdCache entirely, no perpagehash/mutex/refpin.
Physical_run_lifetime tests extended forbothbackends; point/scanownerrelease
fixtures adjusted to actualdirectfd; pointallocation fixture1000warmGet=0required.
Old FdCache class/debug/retirement hooks still retained; consider cleanup only
without losing testcoverage/ABI safety. Earlier lazy-pathcandidate reverted.
No newsourceclaimsvalidated. TestsareNOTRUN. Needreview/wrapflagsfromCMake.
Afteractivecontrolfinishes:build matchingfrozenflags/O3 frompreservedinputs,
recompileaffectedobjects+headers (physical_run_lifetime classsizechanged;Database
layoutunchanged), route+visibility/failure, memtable/snapshot, physicalfile/reopen,
point/scanownerrelease/corruption/completion tests; then pairedrepresentative
CPU/throughput/RSScomparison. Broaderwrites/compaction/runtime stdworkremainsOPEN.
Current capturedquietprofileanalysis/std-costs/quiet-self.txt useful; mergecapture
results/merge-cpu-profile-retry valid, reportnotprocessed. Neverprocessduringrun.

2026-11-09T18:55:47.608461+00:00: ISOLATED5B LOAD PASS, MIXED MEASUREMENT ACTIVE; NEXT FIO THEN STRIPED5B.
Root /mnt/axiom-artifacts/cpu-repair-20261109/5b-1x-v2, same sealed controller1213086,
unitaxiom-ycsb-eval-static-cpu-repair5b-1x-v2-20261109.service. Mixed worker1249605,
ticks465994667, measured epoch~18:39:59UTC, scheduled end~19:09:59UTC.
Load5B PASS, process1632.151655s vs baseline1585.789095(+2.92%); CPU29106.257375s
vs27760.192078(+4.85%); peak7810608KiB vs7922908(-1.42%). No archive overlap.
First426s mixed provisional matched-elapsed/unprofiled:CPU47.56%vs50.63%of32,
34.929vs37.039CPU-s/Mops(-5.7%),435752vs437383ops/s. Latestmatched60sCPU-10.4%,
throughput+2.7%. User informed both mixed savings and worse load; no blanketwin.
Original mergeCPUcapture at122s failed255 with emptyheader; hardwarecounters work.
One bounded2s verboseattachdiagnostic PASS. Replacement20scapture18:49:46-18:50:08
PASS47390samples; quietcycles andhardwarecountercaptures18:50:07-18:50:30PASS.
Retryunitaxiom-cpu-repair5b-merge-cpu-retry-v2-20261109.service invocation763e597fba354e28bc2f986ff072a9d3
nowinactive/MainPID0/success. Originalfailedretained. Both analyze_cpu.py and
measure_cpu_per_operation.py now exclude ALL results/**/capture.json windows,
including boundedattachcheck+retry. No furtherprofilesplanned. ParentCPUOPEN.

Prepared, NOTEXECUTED scripts under/home/ubuntu/axiom-cpu-repair-20261109:
fio_device_limits.py: requirescurrentPASS/inactive,analysis/acceptance.json,
allprofilehelpersinactive; benchmarklock/exactserialguards. Fullphysicalclears;
128GiBinitializedpermember,directlibaio,20s+5sramp;random4Kread/write,1Mread/write,
concurrentbulkread/write,randomread+bulkwrite; raisequeuesuntilobservedplateau.
Testeachmemberthen512KiB RAID0;afterfio stopARRAYonly,fullphysicalclearboth,
recreatefreshmd0forDB. No machinepoweractions. Rootdevice-limits-v1 mustnotexist
beforelaunch. Needlaunchserviceandcaptureidentity AFTERcurrentfinalreopen+analysis.
summarize_device_windows.py:aftercurrentrun10/30/60s sustained I/O peaks, no layer
counterdoublecount; usecurrent+baseline andretainedremotelogs asavailable.
raid_storage_guard.py +prepare_striped_cpu_run.py: stagedonly,syntaxchecked;
willcopycurrentqualifiedbundle ONLYafterfioPASS, changestoragepath tomd0,
preserve2TiBlogicalpool/binary/96clients/1x/FPR/allocator/allotherconfig.
Fresh-arrayone-useclaim guards fullmemberclear proof. Review generatedbundle,
manifest+effectiveconfiguration beforelaunch; no storagechange duringcurrentrun.
Preparedscriptsneedexecutionreview; syntaxchecks arenot functionalvalidation.

2026-11-09T18:27:31.996348+00:00: USER INSERTED FIO AFTER CURRENT SINGLE-DRIVE 5B, BEFORE STRIPED 5B.
Finish active 5b-1x-v2 load/M0/final reopen first. Then run fio on each NVMe
and on the two-device RAID0 to establish achieved 4 KiB random IOPS, bulk
bandwidth and simultaneous read/write bandwidth with increasing queue depth.
Record latency, CPU and physical per-drive traffic; do not infer saturation
from percent busy or sum RAID and member counters. Initialized direct-I/O
regions only; archive/logs on EBS. Full physical clear before next database
lifecycle. Preserve 512 KiB RAID chunks and all established engine settings.
No fio/copy/build/storage mutation during the current performance run.
Prior remote high compaction observations ~2.8-3.0 GiB/s reads plus3.2-3.4GiB/s
writes, i.e. ~6.4-6.9GB/s combined across both. Local single-drive historical
balanced load windows achieved median6.516GB/s, peak10s6.876GB/s. These are
observations, not a proved two-drive ceiling or remote global maximum.
AWS published i7i.8xlarge 4KiB randomread aggregate1.2M IOPS; earlier remote
quiet517K=43% of reference, localquiet506K~84% of nominal600K perdrive.
User asks about busiest intervals; quiet IOPS comparison alone is insufficient.

2026-11-09T18:18:19.649705+00:00: USER ADDED NEXT CPU/SCALE COMPARISON AFTER CURRENT RUN.
Finishcurrentisolated5b-1x-v2 first. Then combinebothLOCALNVMeasstripedRAID0 and
run5B withSAMEcandidatebinary,96clients,1xmemorybudget,FPR,allocator,workersand
workload. Userexplicitlynotedone-devicefeedingalreadynearmaxandrequested5B
combinedNVMeafterthisrun. Thisauthorizesstoragechange,nototherconfigurationdrift.
UsepreviousvalidatedRAIDgeometrywhereavailable;preserveestablished5Blogicalpool
capacityunlessconcreteexecutionrequirementneedsuserdecision. Alllogs/reportsonEBS,
wholephysicaldevicesclearedbeforethenewlifecycle. DoNOTtouchcurrentrawNVMe2
untilcurrentruncomplete. BaselineCPU~17coresandcontinuousI/Oshowwhytwo-device
comparisonisuseful;donotclaimabsolutehardwareceilingorperformancegainbeforedata.
NootherproductionmatrixworkauthorizeduntilnontrivialCPUsavingsvalidated.

2026-11-09T18:12:43.323651+00:00: STORAGE CLEANUP COMPLETE; ISOLATED CPU COMPARISON v2 RUNNING.
BothNVMe devices nowraw(no filesystem);NVMe1AWS22D22BE5C29CCA82A fullydiscarded
3.75TBat18:10:30UTC,cleanupunitinactive/MainPID0/Resultsuccess. Retainedhistory
in4independenttar.zstarchives onnewEBS/oldEBS,allproducersexit0,fsync,SHA256,
zstdCRCcompleteframe+completeGNUtarparsePASS. ReceiptARCHIVED_AND_INTEGRITY_VERIFIED
at/mnt/axiom-artifacts/nvme-preservation-20261109/full-preservation-receipt.json.
FullsourcecomparisonwasNOTcompleted; doNOTclaimit. RawNVMe1datairreversiblycleared
afterverificationperuserinstruction. /mnt/nvme1oldpathsnowabsent; allneededbuild/run
inputsandbaselineevidencealreadyEBS. /home/ubuntu/axiom-cpp/build symlinknowdangling;
usefrozen/tmporEBSrepairinputsforCPUwork,doNOTrepopulateNVMe1withbuilds.

Validcomparisonroot/mnt/axiom-artifacts/cpu-repair-20261109/5b-1x-v2
unitaxiom-ycsb-eval-static-cpu-repair5b-1x-v2-20261109.service,controller1213086,ticks465828183,
invocation71fb5fe07be4449d868e11a46b34537a,started2026-11-09T18:11:20.098221+00:00.
Worker1213163,startticks465831137.
RawNVMe2full3.75TBdiscard+2TiBemptyformatPASS againbeforethisload. Allcopying/
compression/integrity/cleanupfinishedBEFORElaunch;nooverlap. Samequalifiedbinary,
unchanged5B/1x/96clients/M0/rollingOFF/glibcArena16profile.30minmeasurement,
standardboundedfinalreopen;noextra postloadreopen/calibration. Controllers forquiet
hardware+mergecyclescaptures areidleuntilmeasuredphase. Excludeprofilesfrom
unprofiledthroughput/CPUcomparisons. Thev1overlappedloadisREJECTED,notbaseline.
Currentphase load-5b; continuepoll.py every40–50s andcommentaryunder60s.
CPUcomparisonhelper/home/ubuntu/axiom-cpu-repair-20261109/measure_cpu_per_operation.py.
Baselinepreserved/mnt/axiom-artifacts/cpu-repair-20261109/comparison-baseline-1x:
whole541558.9ops/s;CPUalignedunprofiled30.59864CPU-seconds/millionops,
quiet27.12469; useSAMEhelperoncandidateafteranalyze_merges/analyze_cpu.
ParentCPUobjectiveOPEN:10–25%isolatedroutingCPUreductionproven;representative
throughput/CPUbenefitNOTYETVERIFIED. Stoponlyifuserstopsoractualblocker; donotend
afterthisbenchmarkifcandidatefailsacceptance. No unrelatedproductionmatrixwork.

2026-11-09T18:08:21.893526+00:00: USER CHALLENGED EXCESSIVE CONTENT-COMPARISON DELAY.
All four corrected archive producers completed successfully; fsync and SHA256
recorded in full-preservation-receipt.json. Total sizes15966291208,13943839019,
15177763095,19974676897bytes. Oldfullsourcecomparison aborted after allcopies
finalized (controller1212504 andexact8comparechildren), because rereading5Moldfiles
is unnecessary given producer success+archiveintegrity. This changes verification
method, notpreserveddata. Integrityscript/home/ubuntu/axiom-cpu-repair-20261109/verify_archive_integrity.py
execsession76523 performs zstdCRC/completeframe plusGNUtarfullstructureparse onall4.
RequiredsuccessstateNOWARCHIVED_AND_INTEGRITY_VERIFIED, NOTCOMPARED_TO_SOURCE.
OnearchivePASS; remainingat47/67/73%18:07:25UTC. Initial1–3minestimatewasoptimistic,
acknowledgedEBSreadslower; continueactualprogressupdates. No benchmarkrunning.
Cleanupservice restarted/recreated withnewstatecondition, sameunitname,
invocation680a5cf130274b77af3cf1ce4faf6988. Originalunitgarbagecollectedafterstop.
Preparedisolatedrun/mnt/axiom-artifacts/cpu-repair-20261109/5b-1x-v2; NOTLAUNCHED.
Its preflightrequiresintegritysuccess, NVMe1clearreceiptCLEARED,cleanupunitMainPID0,
oldCPUrunMainPID0,andnotar/zstdprocess. Removedpostloadpreservationwait:storage
workmustfinishBEFOREload. Bundlemanifestandpreparationhashupdated. Samequalified
candidatebinary/settings; no newenginetest/codechanges. Freshraw2resetautomatic.
Nextfinishintegrity+cleanup, verifyidle, launchpreparedv2 (doNOTrecreateitsdirectory).
ParentCPUacceptanceOPEN: isolatedroutingCPU10–25%only; fullDBbenefitunverified.

2026-11-09T17:50:57.089653+00:00: USER CORRECTION — NO BENCHMARK/COPY OVERLAP, INCLUDING SETUP LOAD.
CPU attempt5b-1x-v1 STOPPED17:42:50UTC with exact tracked helper (controller1193819,
worker1193910 nowgone,unitfailed/MainPID0). User correctly challenged interference.
Gating measuredM0 was insufficient: load timing/compaction state can be affected.
NO performance comparison accepted from this interrupted attempt. No engine
correctness failure; shutdownrecordsInterruptedError. Preserve logs and stoprequest
/mnt/axiom-artifacts/cpu-repair-20261109/5b-1x-v1. Isolated10–25%routeCPU savings
stillvalid withinfixture only; representativeCPU/throughput acceptanceOPEN.
Finish storagecleanupFIRST, then freshrawNVMe2reset and isolatedload+M0+finalreopen.
Do not overlap any copy/compression/verification with new benchmark phases.

Original singlearchive copy was ALSO overbroad: missed secondary compiledarchive
folder /mnt/nvme1/axiom-additional-competitors.20261023/nvme1-extra-capacity-parallel/workers/nvme1-extra-capacity-archives.
Verified102indexedarchives containONLYcompiledobjects/test/workloadbinaries,
36,920,821,806B. StopoldtarPID1193712;oldexec43323 exited1 intentionally.
Incompletepartsremoved ONLYafter confirming originals mounted/intact, with rejected
receipt retained. New four independent tar.zst archives use three onnewEBS andone
onoldEBS. Source files5,051,510 /279,420,765,348logicalbytes, DBdata andcompiled
outputs excluded. Script/home/ubuntu/axiom-cpu-repair-20261109/archive_nvme_evidence_parallel.py,
execsession43589,log/mnt/axiom-artifacts/nvme-preservation-20261109/corrected-archive.log.
Receiptfull-preservation-receipt.json nowformatarchives[],NOTchunks[]; atomicwrites.
EacharchiveSHAandfulltar/sourcecompare required beforeARCHIVED_AND_COMPARED_TO_SOURCE.
Cleanupunitaxiom-nvme1-preservation-cleanup-20261109.service (PID1197554) remains
waitingforverifiedreceipt; willverifyloops/source-imagecoverage/openusers,unmount,
detachloops,wipefsandfull3.75TBdiscardnvme1. NO NVMe1wipeyet. No machinepoweraction.
RawNVMe2has stoppedpartialCPUload, mustfullresetagainbeforevalidcomparison.
NewEBS100GiB adequate aftercorrectingselection; noexpansioncurrentlyneeded.
Useraskedremainingtime at17:43;estimated20–30minincludingverification. Corrected
parallelcopybeganabout17:49:20;at17:50:16~11GiBcopied. Continuehonestregularupdates.

2026-11-09T17:35:26.520318+00:00: REPRESENTATIVE CPU COMPARISON LOAD ACTIVE; NVMe1 PRESERVATION COPYING.
Root:/mnt/axiom-artifacts/cpu-repair-20261109/5b-1x-v1.
Unit:axiom-ycsb-eval-static-cpu-repair5b-1x-v1-20261109.service,controller1193819,ticks465585882,
invocation4e337b197cdb4cecbdde2788e152c1be,started2026-11-09T17:30:57.097516+00:00.
Worker1193910,startticks465588585. Fresh5B/1x/96clients/30minM0, same completed
1x baseline configuration (rollingOFF,glibc/MALLOC_ARENA_MAX16,etc). RawNVMe2
FULL3.75TBdiscard and2TiBemptyformatPASS at17:31:24UTC. All run artifacts,
formatter and dependencies onEBS. Setup load overlaps archive copying onNVMe1;
DO NOT use its load speed as a clean performance comparison. MeasuredM0 is gated
on full preservation receiptARCHIVED_AND_COMPARED_TO_SOURCE, no calibration step,
no extra postloadreopen. Standard finalreopen remains. Profilequiet+merge with
cycles/callchains and quiet hardware counters; exclude both profiling intervals.
Current real-load fusion has processed370M routes in a completed compaction.
This establishes execution, notCPU/throughput benefit. Isolated10–25%CPU savings
remain limited to fixture until representative result. ParentCPU objectiveOPEN.
Baseline evidence now/mnt/axiom-artifacts/cpu-repair-20261109/comparison-baseline-1x.
Baseline1x measured CPU~16.7cores, sampledI/Oinflight~145,read2.65GB/s/write0.60;
local one-device workload can be I/O constrained. Do not infer15Btwo-device gain
solely from this or from microbenchmark. No report of verified endtoendwin yet.
Full preservation inventory retained5,051,612files/~316GBlogical after excluding
onlyDBcontents,compiledELF/objects,indexedcompiledarchives,andmountedbuildimages.
Archive stream split8GiBparts acrossnew/oldEBS; compareentiretar againstsource+SHA
beforewipe. Script/home/ubuntu/axiom-cpu-repair-20261109/archive_nvme_evidence.py,
execsession43323; receipts in/mnt/axiom-artifacts/nvme-preservation-20261109.
Trackedcleanupunitaxiom-nvme1-preservation-cleanup-20261109.service waitsverified
archive,checksserial/openusers,mountedimagecoverage,unmounts/detachesloops,then
wipefs+FULLdiscardNVMe1AWS22D22BE5C29CCA82A. No NVMe1wipe completed yet.
Old heldremotequeueaxiom-memtable15b-queue-v2-20261109.service PID975593 cancelled,
verifiedinactive/MainPID0; receiptold-queue-cancellation.json. No machinepoweraction.

2026-11-09T17:23:44.386534+00:00: CPU REPAIR AND EBS PRESERVATION ACTIVE; OTHER MATRIX WORK SUSPENDED.
New EBS /dev/nvme4n1 (vol02dbba293c54fb80a, AWS /dev/sde),100GiB, ext4 UUID
f2cd7173-b6de-42da-b275-1c953a8b2216 mounted /mnt/axiom-artifacts, fstab persisted.
Priority current CPU/benchmark/remote crash evidence archived and tar-compared:
/mnt/axiom-artifacts/nvme-preservation-20261109/current-cpu-and-benchmark-evidence.tar.zst
SHA25686489a2e749d465db4ee2a952e2108b3371816b21b55ae95429a96a462b6f43b.
Full NVMe1 preservation manifest in progress; NO NVMe wipe yet. Prior archive
capacity estimate included reproducible compiled output; directory indexes show
11.15GB retained profiles versus73.81GB compiled output in extra-capacity archives.
Do not repeat113GiB-profiles claim. Existing EBS large evidence being compressed,
verified against decompressed SHA before originals removed; journals in repairroot.
Scan/planner candidate builds and targeted correctness gates PASS. New ordinary
same-level destination/retirement fusion candidate also passes route multiset,
packed retirement and lazy widening. Initial candidate bypassed fused split/insert;
now migrating destinations retain old path, unchanged existing test PASS.
An unrelated stale untracked provenance test requested nonexistent helper; excluded
from this candidate's gate list, not changed or claimed passed.
Isolated relocation fixture:10.3–25.4% lower thread CPU,~35% fewer resident reads/
result writes,21.5–22.5% fewer allocated bytes; all counts/query digests match.
NOT representative throughput evidence. Parent CPU objective remains OPEN.
Next prepare unchanged5B/1x/96client M0 comparison, fresh raw2 reset, all new
artifacts on EBS, using completed1x baseline. No ordinary matrix resume.
Repair decision and build logs:/home/ubuntu/axiom-cpu-repair-20261109.
Persistent baseline/candidate/source copies:/mnt/axiom-artifacts/cpu-repair-20261109.
No remote access/power action. No active benchmark; stopped local identities below.

2026-11-09T17:02Z: USER NARROWED AUTHORIZATION TO CPU IMPROVEMENTS ACROSS ALL KV PATHS.
CPU savings must be nontrivial and translate into throughput/device feeding.
Compaction and TRLMap are explicit requirements, scans alone are insufficient.
Other production work/tests suspended until that result. Local rolling run and
sequence stopped with guarded helper at16:58UTC, exactPID1148218/unit below;
coordinator1140774 nowfailed/inactive, no workers remain. Stop request bound to
16:57:37UTC in /home/ubuntu/axiom-cpu-repair-20261109/initial-repair-evidence/local-stop-request.json.
User then instructed clearing BOTH local NVMe devices, unformatting nvme1,
and local15B readiness, with NOTHING except database storage on NVMe. User is
shutting down remote to save funds; SSH98.80.228.38 nowtimesout. No agent poweraction.
NVMe1AWS22D22BE5C29CCA82A andNVMe2AWS648C7147E0B6DA632,3.75TBeach.
Preserve all logs/reports/source before wiping. Root48GiB/EBS98GiB werefull;
removed ONLY reproducible Go cache and13.36GB EBScompiledoutputs, manifest in
/home/ubuntu/axiom-cpu-repair-20261109. Inventory NVMe1 shows2.5TBmostlybuilds,
oldDBs/archives; preservation/migration needed before unmount/discard. Nothing wipedyet.
Current code candidates: planner exact-cost fallback regression OLDFAIL/NEWPASS
and existingpipelinePASS on remote; source inrepo, binaryremoteEBS currentlyoffline.
ScanCPUcandidate: reusable cursor scratch, linearheapbuild, fusedheadreplacement,
singlekeycomparison; NOTBUILT/NOTVERIFIED. Newtest hadmissingstructterminator
nowfixed. No CPUwinclaimed. BroadCPUinvestigation and representativeprofile remain.
Exactbaseline source/deps/core/harness copied offNVMe into
/tmp/axiom-cpu-repair-20261109/inputs; persistentrepairrecords in/home/ubuntu/axiom-cpu-repair-20261109.
Next: preserveNVMe evidence offdevice, finishlocalcandidatebuild/tests supporting
CPUwork; profile compaction/TRLMap and foreground with representativeCPU/I/O
measurements. Do notrestartordinaryproductionmatrix orremote withoutusersteering.

2026-11-09T16:51:43.543677+00:00: URGENT KV PLANNER AND CPU REPAIR IN PROGRESS.
Remote 15B worker147854 FAILED SIGABRT at2026-11-09T16:40:14.290036Z:
std::length_error("streaming gate cannot fund one mutation"), compaction.cpp planner,
after cooperative plan bucket58,15 tasks,8 workers,3819479040 input bytes.
Last heartbeat161367698 ops/603.000083s=267608/s; not a completed benchmark.
Remote DB retained, no reset. Evidence archive hash verified:
a453e8f2bf27ee39b6a5723ccc24b08b673ed022b9c7f5ec748dc2529523290a.
Repair root local /mnt/nvme1/axiom-production-continuation-20261104/kv-planner-cpu-repair-v1; remote /home/ubuntu/axiom-kv-repair-20261109.
Remote idle EBS has exact source/static core/deps, compiler/toolchain; builds there
avoid interference with ongoing LOCAL1xrolling load. Same local unit/controller
1148218,worker1148540; at16:50UTC3.782B/5B,3.377M inserts/s. Continue monitoring.
Planner reproduced zero plans at widened 2^21/2^22 chunk geometry within8MiB;
implementation now preserves viable plans and tries exact-cost smaller batches
only when nominal plans all fail. Not yet qualified. Next remote build/tests.
CPU fix is a SEPARATE mandatory deliverable. Existing4x no-merge profile being
analyzed for scan preparation/heap/allocation/read scheduling. Do not claim abort
fix resolves CPU or accept microbenchmark alone. No allocator/budget/workers/FPR
or geometry changes. No power actions; remote continuation must preserve DB.
Both parent objectives remain OPEN. decision.json holds acceptance and next work.

2026-11-09T16:31:52.734555+00:00: LOCAL THIRD ARM LAUNCHED; REMOTE MEASUREMENT ACTIVE.
Rolling fixtures PASS after test-header/linker setup repair; no engine changes.
Local1xrolling unit axiom-scan-budget5b-1x-rolling-v1-20261109.service, controller1148218,
startticks465220798, invocationb48f67fedd1b4385890629ae533a00cc,
started2026-11-09T16:30:06.250679+00:00, manifest44a131711f266de472876f356c807e34c5c70d991b5fedadb1307f1d580fab31.
Same fixedbinary dfe6c7e3...;1x pipeline637534208/per-shard11960320,96clients,
rolling_bottom1 explicitlyauthorized. Full physical3.75TB NVMe2 discardPASS at
16:30:21UTC;empty2TiBpoolverified;4x evidencearchived/hashverified before reset.
Root /mnt/nvme1/axiom-production-continuation-20261104/scan-version-budget-5b-sequence-v1/1x-rolling;poll.py. Sequence coordinator1140774/resumeunit below.
Fresh5Bload ->30mM0 ->boundedfinalreopen. NO extra post-load verification process
in LOCAL runner. Current phasecalibration-before. Preserve requested sequence.

Remote mixed worker147854 began measured operations about16:30:05UTC;15Bload
andload-reopen passed. At16:31:28UTC6.895Mops/83s=83073.5ops/s;processpeak
22.6787GiB. Three-hour measurement cap unchanged. Monitor both every40-50s.
User objected to redundant remote post-load reopen. Verified inherited SAME step
at remote-raid15b-v4/bundle/run_raid15.py:87, not newly inserted for currentrun.
Explained: 10000read verification adds an extra reopen (~3m8s) before mixed
processopens again. Acknowledged unnecessary here; localrunnergoesdirectlyfrom
loadtomixed. Do notclaim it is required by Axiom or present inallpriorruns.
Do not interrupt already-running mixed workload or add anothercheck/rerun.
All machinepoweractions remainforbidden. Broaderproduction/evaluationunfinished.

2026-11-09T16:28:18.804141+00:00: LOCAL 4x COMPLETE PASS; ROLLING FIXTURE SETUP REPAIRED; REMOTE 15B MIXED PROCESS STARTED.
Local 4x: 1,146,033,925 ops / 1800.0052s = 636,683.6746 ops/s; unprofiled
637,519.7727/s; no-merge/unprofiled 773,667.0657/s over 935.00499s.
Peak RSS 9.4870567 GiB; load process 1322.181943s; cleanup 3.78931s;
final reopen PASS. 157 merges, zero whole-bottom; 1,842,679,730,176 admitted
payload bytes; 740.09456s merge-active. Scan counts/rows match, errors zero;
8.84888 pages/scan, 7.16071 decoded, 3.99221 cached, 4.85667 uncached.
Against fixed 2x: whole-run +8.8869%, no-merge -3.0181%, RSS +10.8114%,
merge bytes -37.5051%. Merge-active time was HIGHER (740 vs 708s), not fewer
seconds; explained this to user. One run each, independent streams.

Original queue failed before preparing third arm: omitted test helper header
compaction_retirement_gate.h and required fsync/filesystem-remove linker wraps.
Preserved failure/scripts in /mnt/nvme1/axiom-production-continuation-20261104/scan-version-budget-5b-sequence-v1/rolling-resume-provenance.
Fixed ONLY qualification tooling. Original test_rolling_bottom already PASS;
resume skips that completed test and builds/runs remaining sizing/resident tests.
No engine or benchmark configuration changes. Do not rerun completed 1x/4x.
Resume unit axiom-scan-budget5b-sequence-resume-v1-20261109.service,
controller 1140774, start ticks 465204676,
invocation a56575cb4cc74ead9e6ee2233fdf610b; launch 2026-11-09T16:27:25.019673+00:00.
queue-resume-launch.json preserves new script hashes/argv. On qualification PASS,
same queue prepares and launches requested 1x rolling-bottom fresh5B after full
raw NVMe2 reset and evidence archival. Currently rolling-correctness-gates.

Remote 98.80.228.38 loaded all 15B PASS: native 3860.71s at 3,885,300 inserts/s;
process including cleanup 3870.853951s. Load reopen PASS; mixed process147854
started around16:27:47UTC, still opening before measurement. Controller1993,
unit/boot/manifest unchanged below. Three-hour M0 cap unchanged. No host actions.
Continue BOTH monitoring paths every40-50s. Finish rolling1x and remote15B;
do not insert another optimization or rerun campaign. Parent objective unfinished.

2026-11-09T15:57:41.311700+00:00: LOCAL4x MIXED PHASE ACTIVE; REMOTE15B LOAD CONTINUES.
Local4x loadPASS:5B,1322.181943s inclcleanup,peak8.890659GiB.
Mixedworker1134768 began~15:53:31UTC;at15:57:26UTC46.64Mops/234s=199329/s,
peak9.487GiB. Continue30m thenfinalreopen,thenexistingqueue qualifies rolling
fixtures andlaunchesfresh1xrolling. DoNOT stopafter4x orinsertoptimization.
Localroot scan-version-budget-5b-sequence-v1;queue1076893/unitbindingsbelow.
Remotecontroller1993/worker3210 at98.80.228.38:8.732B/15Bloaded at15:57:26UTC,
cumulative3.898M/s,peak12.933GiB. Same15B1xrollingofffixedbinary. Remote
calibration/fulltwo-memberdiscardandRAIDrecreationPASS. Allpoweractionsforbidden.
Bothpollpathsbelow;reportbothprogressandRSS every40-50s. No errors reported.

2026-11-09T15:29:58.619614+00:00: LOCAL1x COMPLETE PASS; LOCAL4x NOW ACTIVE; REMOTE15B1x LOAD ACTIVE.

Local1x allphasesPASS,974808937ops/1800.005401s=541558.896ops/s;
unprofiled541754.775/s,no-merge/unprofiled639276.193/s (868.00545eligible seconds).
Mixedpeak7.259178GiB,lifecyclepeak7.555874GiB;cleanup3.62936s;
loadprocess1585.789095s. 323merges,0whole-bottom,1.808314TBpayload,
726.678863smergeactive. Scan10.5863pages,8.32538decoded,4.41423cached,
6.17207uncached,50.4964returnedrows;errorszeroandnative/adaptercountsmatch.
No-merge scan518.536us,pointread161.091us,RMW164.355us.
Evidence1x/comparison.json and1x/analysis/scan-validation.json. Profileoverlaps
some merges; excludeprofileandmergewindowsasrecorded. Full1xDBnowdiscarded
fornextarm afterarchive/hashreceipt; reportsretained.

Local4x launch2026-11-09T15:28:50.299491+00:00,unitaxiom-scan-budget5b-4x-v1-20261109.service,PID1120951,
startticks464853203,invocation6040b11840564737b5eed75fd2e24353,
manifest31c2c3439860b197a06487dd5074e710c441fcc28009a578f1660cdf7d9baac6. Full3.75TBdiscardPASS,
empty2TiBverified;4x effectiveconfigprobePASS (pipeline2550136832/per-shard47841280,
rolling_bottom0),same96clients/fixedengine. Nextafter4x remains1xrolling;
queue1076893 stillowns exactrequestedsequence. Poll /mnt/nvme1/axiom-production-continuation-20261104/scan-version-budget-5b-sequence-v1/poll.py
Remote98.80.228.38 runremainsactive,controller1993/worker3210,~2.52B/15Bloaded
at15:29:34UTC~4.43M/s,peak4.25GiB. Pollremote pathandbindingsbelow.
Continue BOTH monitors every40-50s; doNOT stopafterthiscompletedarm.

2026-11-09T15:19:54.945413+00:00: PARALLEL REMOTE15B FIXED1x AUTHORIZED AND LAUNCHED; LOCAL3-ARM SEQUENCE CONTINUES.

User proposed restarting remote for parallel15B test and supplied98.80.228.38.
Explained matched15B1x/96clients/rollingoff; user then asked localduration and
accepted finishing30-minute measuredlocal1x before4x. Preserve localorder:
1x singleton ->4x singleton ->1x rolling,allfresh5B,fixedengine. No detour.
Localcurrently1xmixed,worker1113419;15:19UTC~688.6Mops/1291s=533366/s,
peak7.259GiB. Local5BloadPASS26m25.789s inclcleanup,peak7.5559GiB.
Localqueue and allfuturearmidentities remain in precedingcheckpoint.

Remote rootlocal /mnt/nvme1/axiom-production-continuation-20261104/scan-version-skip-15b-1x-remote-v1
Remote directory/home/ubuntu/axiom-production-scan-version15b-1x-v1-20261109
Host98.80.228.38,SSH ubuntu,key/home/ubuntu/axiom-longterm-keypair.pem,
HostKeyAlias54.175.191.160,StrictHostKeyChecking=yes. User restartedhost;
NO assistantpoweractionperformed. Remote newboot1349c68d-b630-4871-87d2-8a5c97e7708b.
No system/user shutdown timer found;nonecreated. Oldremote2x/4x orchestrator
remainsheldlocally;doNOTresumeit. Newremote1x is separatelyauthorized.

Remoteunitaxiom-ycsb-eval-static-scan-version15b-1x-v1-20261109.service,controller1993,
startticks26951,invocationcc92636e02f0407d945e739a88ab6cc3,
start2026-11-09T15:18:14.023804+00:00,manifest51da3c92722d905bf3fb88b97d24f54354ab63884b932e62490aa3c03b9818a2.
Samefixedbinarydfe6c7e36321d8390820920a9c9b386c158aca28379ab6781a30b8b83d8aced3.
EffectiveconfigprobeanddriftguardsPASS:1xpipeline637534208,per-shard11960320,
96clients/16load,rolling_bottom0,FPR.05,glibc,MALLOC_ARENA_MAX16,WAL5ms,
allpreviousremoteengine/resourceconfigurationpreserved. Same3hM0 measurement
cap and7hlifecyclecap aspreviousremote15B. Usermayrequestearlybenchmarkstop;
startup/compactionnumbersarenotsettledperformance. Neverstophost.

Restartreplacedinstance-storedevices. Verifiednewbaremembers then fullydiscarded
both3.75TBdevices underbenchmarklock and recreatedsame512KiBRAID0/6TiBrawpool.
/dev/nvme1n1 serialAWS229EF40F67D3F3F6F;
/dev/nvme2n1 serialAWS640674918581FE338.
/dev/md0 physical7499729076224B,UUIDe867d1e5:e2c99d16:6acd45eb:54916fe3.
FullphysicaldiscardandemptypoolPASS(raid-reset.json). Reports/builds/results
onremoteEBS/home/ubuntu. PreviousRocksarchiveack/hashstillintactafterrestart;
alloldreportsandnativeengine logsalreadypreservedlocally. No data-loss issue.

Pollremote python3 /mnt/nvme1/axiom-production-continuation-20261104/scan-version-skip-15b-1x-remote-v1/poll.py
Itbindsnewboot/controlleridentity. Localcollectorunit
axiom-scan-version15b-1x-collector-v1-20261109.service,
invocation2dd2bea3dc464b40a822395ed78cf314;collector-launch.jsonhasPID.
Itperiodicallycopiesliveevidence andhashverifiesfinalarchive,retaininghost.
Collectiondeadline23:18:14UTC;nohostshutdown. Monitor BOTH localandremote
with40-50scommentary;sidequestionsdonotendmonitoring. Atlocalarmtransitions
checkqueue-status.json,resultsandnextreset;continueall3requestedarms.

2026-11-09T14:29:53.015416+00:00: USER ORDERS THREE LOCAL5B FIXED-BUILD RUNS; SEQUENCE ACTIVE.

New explicit instruction: "first do 1x and 4x here with the fixes on 5b, and
then do 1x with rolling bottom as well on 5b". Required order is1x singleton,
4x singleton,1x rolling. This explicitly authorizes rolling_bottom=1 for the
THIRD LOCAL arm; no need to ask again. Do not move remote work or another
optimization/rerun ahead of this sequence. Previous remote queue stays held;
no remote launch or machine power action authorized/performed.

Root /mnt/nvme1/axiom-production-continuation-20261104/scan-version-budget-5b-sequence-v1
Queue unit axiom-scan-budget5b-sequence-v1-20261109.service,PID1076893,
startticks464489399,invocation1ee2ee4b6604416b93833cf45a3a561b,
start2026-11-09T14:28:12.241293+00:00,boot76719836-41fb-42f6-85ec-126b4e77e315.
Poll python3 /mnt/nvme1/axiom-production-continuation-20261104/scan-version-budget-5b-sequence-v1/poll.py
queue-status.json tracks active arm and completed results. Do NOT endmonitoring
after one arm or after a side question. Report every40-50s,neverover60s.

Currently arm1x: unitaxiom-scan-budget5b-1x-v1-20261109.service,controller1076924,
startticks464490119,invocation5bbeb74af1c64a4cad354d29aa68d7bd,
start2026-11-09T14:28:19.450864+00:00;manifestf45a01833fddae350582f081767e4583268d741698c8eb47cbd82d608b380404.
Full3.75TBdiscard completed14:28:34.325467Z;empty2TiB verifiedPASS.
Rawdevice /dev/nvme2n1 serialAWS648C7147E0B6DA632 unchanged. Priorfixed2x
evidence archived/hashverified in1x/previous-evidence.tar.gz before reset.
Effective configuration probePASS and drift rejection checksPASS.

All threearms use qualifiedfixedbinary dfe6c7e36321d8390820920a9c9b386c158aca28379ab6781a30b8b83d8aced3,
fresh5B load16threads then30-minuteM0/96clients and bounded10Kreadfinalreopen.
M0=50%read,30%update,10%scan,10%RMW,noinserts;scanlength1..100.
Budgets:1x pipeline637534208/per-shard11960320;4x2550136832/47841280;
rolling1x637534208/11960320. Onlybudgetandthird-armrollingflagchange.
Allallocator/cache/FPR/WAL/workers/rawpool/service ceilings preserved from
fixed2x control. Fullphysicalreset before EACH independent lifecycle;
reports/results/builds onNVMe1. Same briefprofiles;excludeoverlapfromunprofiledrates.

queue.py prepares and seals each nextarm onlyafter predecessorPASS/inactive,
analyzes it and archives its evidence before nextreset. analyze_arm.py compares
1x/4x against priorfixed2x;rolling1x against freshlycompleted1x toisolatethe
geometry difference. It retains throughput,latency,RSS,merge,cleanup,reopen and
scanpage/rowcount evidence. A failure leaves DB/evidence and reportsFAILED;
it never powersoff hosts. Do not blindly restart failedqueue orrepeatcompletedarms.
Beforethirdarm only,qualify_rolling.py builds/runs existing smallrollingbottom,
rolling sizing andresidentfold fixtures againstsamequalifiedcore;noASAN/TSAN
campaign,noenginechanges. Fixtureconfigs stayseparatefrom benchmarksettings.

Next: activelymonitor1x,then4x,thenrolling1x;do notinsertnewoptimization based
on preliminary performance. Finaltable should include existingfixed2x result
584720.301ops/s,797743.444no-merge/s,8.561443GiB peak. Measurements alone need
no positivegain tocountvalid;finish allrequestedarms andreporthonestly. Parent
production/evaluation matrix and remote15B workremainunfinished afterward.

2026-11-09T09:28:48.931859+00:00: SCAN VERSION FIX VALIDATED AT FRESH 5B / 2x / 96 CLIENTS; LOCAL RUN COMPLETE PASS.

Latest user asks whether manually stopping the remote loses reports. Answer:
reports/results and native Rocks logs were copied and hash-verified locally;
remote reports also live on EBS. Remote NVMe DB is disposable. NO machine power
action was performed or newly authorized. Do not stop either host. Remote
orchestrator remains held pending the outstanding rolling-bottom decision.

Completed scan-version-skip-5b-2x-v1: controller1048504, invocation
5ea99561753f4f7c8698e77e1a6e569a; mixed worker1068906; final-reopen1073339.
Original exact launch bindings below remain authoritative; all phases now PASS,
including load,30-minute M0,cleanup and final10K-read reopen. Comparison/profile
services also finished. No benchmark remains active from this local lifecycle.
Artifacts: /mnt/nvme1/axiom-production-continuation-20261104/scan-version-skip-5b-2x-v1/
validation-result.json, comparison.json, analysis/scan-validation.json,
analysis/report.json, analysis/utilization.json, analysis/routing-memory.json.
No additional benchmark or setting change has been launched.

Matched original2x control -> fixed2x candidate:
- 534179352 -> 1052499829 logical ops in1800s;296764.202 ->584720.301ops/s,
  +97.032%. Unprofiled297604.852 ->585508.436ops/s,+96.740%.
- No-merge/unprofiled350599.335 ->797743.444ops/s,+127.537%;1132s ->940s
  of eligible samples. Samples overlapping either profile or a merge excluded.
- No-merge mean scan latency1927.449 ->419.284us,-78.247%; point reads
 130.846 ->127.895us,RMW136.626 ->131.240us,updates5.520 ->3.161us.
- Whole-run pages/scan62.3184 ->8.35002,-86.601%; decoded35.8922 ->6.43957;
 cache55.9915 ->3.94913; uncached6.3269 ->4.40089. Same~50.5returned rows/scan,
 native/adapter counts exactly agree; scan,DB,decode errors allzero.
- Mixed/lifecycle peakRSS8.742023 ->8.561443GiB,-2.066%; loadprocess+close
 1441.0349 ->1400.8156s,-2.791%; mixedcleanup1.13449 ->2.79211s.
 Finalreopenprocess56.5845sPASS. No shifted multi-minute cleanup penalty.
- No-merge/unprofiled processCPU29.5855 ->21.7446 logical CPU equivalents;
 useful throughput more than doubles. Device read279.5K ->468.6KIOPS,
 1.335 ->2.363GB/s,sampled inflight34.56 ->98.95. Cumulative device timing
 counters unreliable; do NOT derive service latency/weighted queue from them.
- Merge jobs33 ->196; admitted payload2.36763 ->2.94853TB,+24.535%; mergeactive
 622.475 ->707.794s,+13.706%. Payload/logicalop4432 ->2801bytes. Improvement
 is not from less total merge work. One substantial whole-bottom fold:
 incoming~4.225B+resident775M;start165.552s,end509.902s,duration344.35s,
 input758.519GB. Not the tiny-cohort rewrite defect. No unfinished measuredjobs.
- Peak storageoccupied1.6329558 ->1.6329988TB (essentiallyunchanged).
 routingsegpeak/segworst10.4914 ->10.4839bits/entry excludingfences,
 allin11.4055 ->11.3984. NoTRLMap/configuration edits or per-key addedstate.

CPUcapture zero lost samples; heap push/pop24.90% ->2.33% of samples.
CandidateCPUcapture overlaps two brief merges at its tail622.17-622.67s and
623.03-623.89s; hardwarecapture doesnot. This is supporting profile evidence,
NOT a clean isolated CPUcost ratio. No-merge throughput/latency exclusions
above remain valid. One fresh arm perversion,independent clientseeds and
changed compactiontiming: no statistical significance claim or universal claim.
Both arms rolling_bottom=0; do NOT call them rolling-bottom measurements.
Finalizer metadata corrected: both arms2x, onlyqualifiedenginebinarychanges.

Implementation: src/database_scan.cpp resolved-key versiongroup skipping;
include/version_group_seek.h logarithmic rewind; deterministic regression in
 tests/test_flush_version_groups.cpp. Qualifiedrelease dfe6c7e36321d8390820920a9c9b386c158aca28379ab6781a30b8b83d8aced3;
39 recorded build/test stepsPASS, oldcode regressionfailedasexpected;
latest gitdiff--checkPASS. Snapshot/mergeoperand/tombstone/coverage/reopen/
streaming checks previously recorded below. Preserve unrelated dirtywork;
no new commit/push authorization and noneperformed.

The local cached-version bottleneck objective now has representative evidence.
The parent production/evaluation plan is NOT complete. Remote15B2xthen4x and
later higherclients remain unfinished. Next remote execution requires resolving
rolling_bottom geometry (prior question still unanswered) and an accessible
remote host; user is considering stopping it to save money. Do not resumeold
heldqueue or mutate itssealed bundles. Rebuild qualifiedbundles withapproved
geometry and thisfixedengine onlyafterdecision, freshhost/devicepreflight if
remote wasrestarted, thenexecute authorized2x->4x->clientsequence. No new
optimization/audit/reruncampaign should be inserted ahead of that direction.

2026-11-09T08:31:12.139016+00:00: SCAN VERSION FIX QUALIFIED; SHORT DIAGNOSTIC PASS; FRESH5B2x VALIDATION ACTIVE.

Latest user concerns: cached scan work destroyed~25%throughput; remote idle;
asks whether manually stopping remote will lose reports. Answered yes safe to
stop with respect to reports:7 Axiom/Rocks archives rehashed/listed locally,
native Rocks logs separately hashverified; remote reports on EBS. NVMe DB is
disposable. NO machine action performed/authorized. Geometry clarification
still pending; remote2x/4x orchestrator remains SIGSTOP-held. Do not resume it.

Measured scan duplicate traversal fixed in src/database_scan.cpp and
include/version_group_seek.h; regression test tests/test_flush_version_groups.cpp.
Resolved in-memory groups now skip via bounded gallop/binary search, tail
refills exclude the resolved key; disk resolved groups seek to their final
fence page and avoid a heap roundtrip for every old version. Rewind brackets
and binary-searches the existing valid-page bitmap instead of linear pagewalk.
No versions discarded, no snapshot/merge-operand weakening, no new per-key
state or TRLMap edits. Preserve all other dirty work. No commit/push requested.

Build scan-version-skip-v1/build-status.json PASS39 recorded steps incl expected
old-code failure on page-read complexity. Gates: version groups across pages,
chunks,SSTs,Get/Scan/reopen; bounded tails/snapshots; snapshot model; merge
operands; sessions; compaction retention; default/streaming; scanlimits,
coverage,tombstonecoverage,streamingseal,unpublishedgaps/continuations. Final
zero-key/overflow-safe tweaks included in source snapshot and final relink;
focused affected gates rerunPASS. No sanitizer campaign.
Qualified production binary SHA dfe6c7e36321d8390820920a9c9b386c158aca28379ab6781a30b8b83d8aced3.

Short retained5B diagnostic-after root scan-work-diagnostic-after-v1 PASS;
controller1047691,invocationde57544d97194dd29248cd16f6e5bd6e, nowcomplete.
60.000147s/42296125ops~704934/s versus prior~15.9Mops/60s~265K/s.
Per scan before->after: memduplicate3534.165->13.844; diskduplicate741.826->2.860;
all disk decoded837.613->109.803; page requests60.116->6.509; cache54.467->1.878;
rewindcallbacks30.885->4.595. ~50.5results unchanged, native counts match exact
96 thread counter reports. Both runs independently seeded and successive DB
states; do NOT claim fresh benchmark speedup. Diagnostic has counters/extra
branches; final release binary has none. Evidence comparison.json in afterroot.

FRESH representative validation now active root scan-version-skip-5b-2x-v1.
Unit axiom-ycsb-eval-static-scan-version-skip-5b-2x-v1-20261109.service, user service,
controller1048504/startticks462336232,
invocation5ea99561753f4f7c8698e77e1a6e569a,start2026-11-09T08:29:20.590832+00:00.
Manifest493d92f363bd5a8441f7af73b31f5c91e90ad037130a50cea51ddcb3de5fb5c6.
Same5B,2x1275068416pipeline/23920640per-shard,96clients,16load,rolling_bottom0,
glibc,cache/FPR/workers/WAL/rawNVMe2 logical2TiB, same service resource ceilings.
Only qualified engine binary changes. Strict config guard tested against
clients/allocator/pool/memory/geometry drift; actual pre-open configPASS.
Baseline2x archived/hashverified previous-2x-evidence.tar.gz beforefullreset.
Controller performs full3.75TBdevice discard/empty2TiB then freshload,30mM0,
boundedfinalreopen. Logs/artifacts onNVMe1; DB onlyrawNVMe2. No finalaccepted
speedup untilthisfinishes,includingRSS/cleanup/reopen and fullmergeanalysis.

Auto comparison user service axiom-scan-version-skip-5b-2x-comparison-v1-20261109.service,
PID1048511,invocation3ee847e97dd741678fce4fa80ebc06f8; waitsPASS thenanalyzes
against ORIGINAL2x control memtable-budget-5b-2x-v1. Hardwareprofile watcher
axiom-scan-version-skip-5b-2x-hardware-profile-v1-20261109.service PID1048514,
invocationbe38c1d9db7443ab8136d485845c5728; same20sprofile timing/exclusions.
Poll python3 /mnt/nvme1/axiom-production-continuation-20261104/scan-version-skip-5b-2x-v1/poll.py.
Continueactivelymonitoring with40-50scommentary; do NOT endturnafterlaunch.
Avoid CPU-heavy compilation/tests whilebenchmarkactive. Parentremote2x/4x,
laterhigherclients,andproductioncomparison tasksremainunfinished.

2026-11-09T08:18:09.235035+00:00: SCAN WORK ROOT CAUSE MEASURED; CANDIDATE IMPLEMENTATION UNDER TEST.

User asked whether remote is idle and whether stopping it loses reports. SSH
verified no benchmark at08:00UTC. Remote md0 contains only Rocks DB directory:
18995SSTs/2.360TB,metadata,emptyWAL and2nativeLOGs/967624005B. Reports/builds
are EBS-backed. Native logs copied/hashverified locally. Rehashed7 Axiom/Rocks
archives, verified tar listings; receipt remote-evidence-preservation-20261109.json.
User is considering manually stopping remote to save money while we fix locally.
No host action authorized/performed. Remote2x/4x queue still held; geometry
question still unanswered. Do not SSH repeatedly or restart remote work blindly.

New isolated diagnostic scan-work-diagnostic-v1 compiled only an instrumented
scan object, no production configuration changes. First servicev1 exited on
missing Python import BEFORE any DB access; fixed module path, v2 completedPASS.
Unit axiom-scan-work-diagnostic-v2-20261109.service,controller1036767,
invocation8be7cdbd68084bb6bfff3541c5c6441b, start08:08:00.967779Z.
60s M0 resumed retained5B2x DB, same96clients/budget/config; noreset/noload.
Calls1589032,items80253385; diagnostic counters agree exactly with native scan
counts. Per scan:50.505results,3534.165duplicate MEMORY records,741.826duplicate
DISK records,27.651backward page steps,60.116requested pages,54.467cached.
No coverage skips. This establishes repeated obsolete-version traversal in
both memory and disk plus linear group rewind; not merely an allocator guess.
Diagnostic rate not a new canonical benchmark. DB remains on localrawNVMe2.

Production candidate edits now in src/database_scan.cpp and
include/version_group_seek.h: resolved memory keys skip captured sorted version
groups via gallop/binary search and exclude same-key tail refills; resolved disk
keys jump to rightmost fence page and skip older copies without heap roundtrips;
version-group rewind brackets/binary-searches existing valid-page bitmap with
constant workspace. Histories retained; invisible values and pending merge
operands not skipped; no TRLMap/config changes. Header also used by Get and
compaction, so all3 translation units are rebuilt and relevant gates run.
Added read-count correctness regression to tests/test_flush_version_groups.cpp.
It fails old implementation specifically on linear page-walk count.

Build root scan-version-skip-v1, build.py running; status build-status.json.
Compilation/test sequence covers versions, snapshots, deletes, operands,
forward/reverse/persistent scans, coverage/gaps and streaming variants. No
performance win accepted yet. One final overflow-safe gallop arithmetic edit
was made in repository AFTER source snapshot/compile started: ensure source
snapshot is refreshed and database_scan.cpp recompiled before finalqualification!
Next: complete candidate gates, instrument candidate with same counters and
repeat short retained-DB diagnostic; then representative fresh measurement
required for accepted speedup. Keep parent objective open and user informed.

2026-11-09T07:49:11.554186+00:00: LOCAL 5B 2x COMPLETE; SCAN SLOWDOWN ISOLATED; REMOTE QUEUE STILL HELD.

Latest user: "2x has typically given us performance benefits not regressions."
Parent objectives remain unfinished: correct merge policy, resolve non-merge
bottleneck, execute remote15B 2x then4x and later higher-client comparisons.
No new engine change, production configuration change, benchmark or commit.

Local memtable-budget-5b-2x-v1 finished PASS including bounded final reopen.
Same binary0b18b90c...,96clients,16load,rolling_bottom=0; fullphysical NVMe2
reset verified before run. 534179352ops/1800.012764s =296764.2023ops/s,
versus1x419937.2284/s (-29.3313%). Load process+close -10.7647%, native
load rate~+12.1%. Mixed peak8.742023GiB vs7.369480GiB; cleanup1.13449s.
No-merge/unprofiled350599.335/s vs471202.419/s (-25.5948%). In those
intervals READ151.063->130.846us(-13.38%); RMW156.089->136.626us(-12.47%);
SCAN1110.764->1927.449us(+73.52%). Scan client-time share54.55%->70.48%.
Thus extra scan latency overwhelms improved point reads in the mixed run.

Whole-run scan pages31.6352->62.3184, decoded20.7988->35.8922,
cache24.2135->55.9915; uncached7.4217->6.3269 (-14.75%). Memory cursors
86.8263->89.4221(+2.99%), tail records106.835->104.914(-1.8%). More scan
processing accompanies LOWER physical bytes per scan. No-merge process CPU
25.44->29.59 logical equivalents, readIOPS442K->280K. CPU heap push+pop
share15.81%->24.90%; scan advance and Merge also rise. Duplicate-version
visits are a candidate, NOT a proven root cause: no such counter captured.
Do not claim doubling memory inherently hurts or that more disks explain it.

Completed33 measured merge jobs. Optional whole-bottom job input758.519GB,
actual start249.868883s,end648.928883s,duration399.06s; this supersedes
prior ~194s allocation-proximity estimate. Incoming~4.226B vsresident774M,
substantial cohort, NOT the tiny-cohort bug. Finalizer initially rejected an
unfinished CLOSE-PHASE job that began1800.319549s, after1800.012764s
measurement. Corrected timestamp guard excludes only proven post-measurement
jobs, retains their evidence, rejects any incomplete overlapping work.
Final comparison.json/comparison-status.json PASS; workload itself never failed.
Evidence: memtable-budget-5b-2x-v1/analysis/scan-findings.json,
nonmerge-latency.json, perf-flat.txt, and comparison.json.

Remote Rocks15B complete PASS:4428134046ops/10800.00486s=410012.2272/s,
peak29.308861GiB,cleanup5.86706s,final10K-read reopenPASS. No live benchmark
RSS remains; report final peak. Collector COLLECTED_HOST_RETAINED; both
production archive and native LOG/OPTIONS archive copied and hash verified.
DB remains /mnt/rocks15b/database; host remains on. Existing local Rocks5B
control also exists: first30m330661.351/s,full2h340088.029/s,peak10.414734GiB.
No new local Rocks run launched or queued.

Remote queue is a USER systemd service (systemctl --user):
axiom-memtable15b-queue-v2-20261109.service,
PID975593/startticks461340639/invocationdfbbd449fed2427e9633dbc407ea6388,
process T, no active child benchmark. SIGSTOP hold remains valid; do not resume
old singleton plans. Proposal-only rolling-configuration-proposal.json records
rolling_bottom0->1 (...8,4,2,1 -> ...8,4,2) for pending2xthen4x, preserving
all other settings. No configuration edits applied. Explicit approval required
by project AGENTS.md130-131 before changing compaction geometry. User has
expressed expectation/surprise but not supplied a new explicit setting change.
Next: resolve rolling setting, qualify focused existing rolling tests with fixed
core, create new sealed bundles/queue rather than mutate held bindings, then
execute authorized sequence and monitor. Keep unresolved scan-work cause in
scope; no claim of completed parent objective. Never power off either host.

2026-11-09T07:22Z: USER IDENTIFIES ROLLING-BOTTOM CONFIGURATION MISMATCH; REMOTE LAUNCH QUEUE HELD.

User asked whether rolling-bottom/fanout2 was enabled, then expressed shock.
Verified live local2x,completed1x,queuedremote2x4x all rolling_bottom=0:
shape ...8,4,2,1, stable singleton bottom. Rolling mode is ...8,4,2.
Provenance: current canonical5b-v3 -> Nov6pressure-snapshot-a-v1/a1b ->
Nov4clean-device/a1b -> Oct22ycsb-durability-final/a1b -> Oct21
sharing-a-v16.hdgtbW -> scan-feedback-a-v16.ElYcGM -> Oct19searchpaid.rWST7I.
The Oct21native log itself saysrolling_bottom=0; driver defaultsfalse when
axiom.rolling_bottom absent. Separate historicalrolling-pressure5b/pipeline
series andSept23evaluationplan explicitly require rolling_bottom=1. Inherited
singleton control was treated as canonical; cannot describe it as rolling
performance. No claim yet about authorization/locationoforiginalprofilefork.

To avoid another load with disputedsettings, ONLY remotequeueorchestrator
PID975593/startticks461340639/invocationdfbbd449fed2427e9633dbc407ea6388
was SIGSTOP-held after verifyingwaitingforRocks,nochidren,2xunlaunched.
ProcessstateT verified;receipt memtable-budget-15b-v2/configuration-hold.json.
queue-status nowHELD_FOR_CONFIGURATION_REVIEW. NO activebenchmark stopped;
Rocks997563 remainsrunning,localmixed1033257 remainsrunning. Hostsuntouched.
Do not SIGCONT or replacequeuedplans until rolling-bottom intent is resolved;
if correctedplansselected,prepare/qualifynewsealedbundlesinstead of mutating
oldrunningqueue bindings. User has NOT requested activebenchmarktermination.

Latest explicituserdirection:keepactivelymonitoring;do not endturnafterlaunch.
Continue40-50supdateswithRocks current+peakRSS. Rocksends~07:25UTC,collector
continuespreservingevidence;withqueueheldRocksDBwillremainretained.
Local2xM0ends~07:42UTC. Initial283GBuppermergefinished149.63s;thenoptional
bottommergebucket49 started~194s, input758.519GB,resident774210640,bound5B:
~4.226Bnewercohort,not tinycohort. Fullbaselinecomparisonmustexplainthis
geometrytiming:1x30m hadzerowholebottomjobs. Parenttasksremainopen.

2026-11-09T06:47Z: LOCAL 5B 2x MEMTABLE RUN ACTIVE; REMOTE CLIENT FOLLOW-UP AUTHORIZED.

User clarified local "2x" means memtable budget, SAME96clients. Newroot
memtable-budget-5b-2x-v1, unit axiom-ycsb-eval-static-memtable5b-2x-v1-20261109.service,
controller1012793/ticks461711804, invocatione0f465e6bf1445e2af83d6370fda9388,
start06:45:16.312255Z; loadworker1013094. Full3.75TB NVMe2 discard/empty2TiB
verified06:45:31. Same binary0b18b90c..., glibc,16load96run,all other settings.
Only pipeline637534208->1275068416 and per-shard11960320->23920640 change.
Fresh5Bload then30mM0 and one boundedfinalreopen, DB retained. Effective-config
probePASS beforeDBopen; drift rejection testsPASS. Manifestbaf3331e653eb46fe0da51225e071623041e8b2e69c3656bef104bc8946d374e.
Baseline full evidence archive/receipt in newroot before reset. Hardware profile
watcher axiom-memtable5b-2x-hardware-v1-20261109.service active. Comparison service
axiom-memtable5b-2x-comparison-v1-20261109.service PID1013086,
invocationdfcda13a4eed4fd49cb62bbd6c8a8188 waitsPASS, then runs merge/CPU analyzers
and writes comparison.json; source is finalize.py. No hostpoweractions.

Local utilization-5b-v1 completedPASS06:39:58;30m755890151ops/419937.23ops_s,
profiling excluded420712.17/s; no-merge/unprofiled471202.42/s. Mixedpeak7.36948GiB,
whole lifecyclepeak7.58897GiB. Cleanup3.605s;boundedfinalreopen58.53sPASS.
110completed merges,1.366TB admittedpayload,443.825s active,zero whole-bottom
jobs during this workload; this alone does not prove every requiredtransition.
Load+close process1614.871s. CPUprofile52610samples,no lost. Two small edge
merge overlaps identified; exclude those windows before nonmerge attribution.
Flat CPUreport: push_heap8.09%,adjust_heap7.72%,scan Merge lambda7.46%,
Merge3.50%,malloc1.70%;finish_task_switch33.85% is sampledlocation,NOT proven
context-switch overhead. No additional engineoptimization yet.
No-merge local device442KreadIOPS,2.083GB/s,89.7sampledoutstanding,99.46%busy;
CPU25.44logicalequiv,host81.21%busy/18.24%iowait/0.55%idle. Samephysicaldevice
historical96reader standalone over293GBwritten:uniform480K,actual-hot-key
Zipf450-470K. Local gross underfeeding unsupported; not an absolutecapacitytest.
Remote15BoldAxiom~260K/257K perdrive,~32outstandingeach:headroomhypothesis.

Latest user also authorizes remote higher-client-count comparison againstRocks,
STRICTLY AFTER queued2xthen4xmemtabletrials. Recorded in
remote-client-count-followup.json. This successor is NOT yet staged/launched.
Do not forget it or insert it before2x/4x. Local2x work takes current priority.
RemoteRocks worker997563 current3.47Bops/407725s,29.09GiBRSS/29.22peak;
measurement ends~07:25UTC;collector/2x4xqueue unchangedactive.
Parent optimization/utilization andremotecomparison objectives remain open.

2026-11-09T05:43Z: REQUIRED-MERGE FIX QUALIFIED; LOCAL 5B PROFILE ACTIVE; 15B 2x/4x QUEUED.

User objectives: eliminate a ~1% newer cohort triggering a full bottom rewrite;
identify non-merge throughput limits and whether Axiom underutilizes the machine.
User explicitly approved 5B on this local machine. Preserve validated settings.

Required-path fix in include/preterminal_fold_policy.h and src/database.cpp:
- Age, not relative resident size, determines the newest absorbable run.
- Required progress keeps absorbing locally while the existing penultimate
  cohort is below its geometric share; an optional cost rejection cannot force
  a tiny cohort into the large bottom. Substantial cohorts retain normal costs.
- Keep the compaction claim/geometry freeze while settling its packed routing
  expansion with the existing parallel, byte-bounded drain, then refresh the
  selected logical value. No TRLMap implementation, resource budget, FPR,
  allocator, worker, or production geometry changes.
Evidence: required-bottom-policy-v1 under the continuation artifact root.
Old binary deterministically deepens/rewrites 131072 bottom keys for1536 newer
keys; fixed real-DB test passes. Governor boundary13->14 now expands once,
drains8 parent tasks and publishes while old retirement remains pinned.
Full young/read/write/reopen/crash suite, policy, governor freeze, reachable
incoming, staging progress, migration concurrency PASS. One standalone link
failed because its existing rinne_halloc wrapper flag was missing; corrected
command passes. Relative to qualified combined core ONLY database.cpp.o changed.
Fixed binary SHA256 0b18b90cb9f8184c1c6ab4e67cf60197f5fbb70893f94dd97d379c0ab68af786.
Representative validation still pending; do not claim a measured speedup yet.
Changes remain uncommitted; no new commit/push authorization.

Local active root utilization-5b-v1; service
axiom-ycsb-eval-static-utilization5b-v1-20261109.service,
controller971118/ticks461316075, worker971430; launch05:39:19Z,
invocation779d1b0d1cd1466ba9ad7da23f52eff6. Full3.75TB raw NVMe2 discard and
empty2TiB pool verified; calibration then fresh5B load,30m M0,one final bounded
reopen. Same canonical configuration. Captures process/per-thread CPU,schedstat,
system per-CPU counters,pressure,device counters each second. One20s99Hz CPU
profile after600s of M0 with preceding5s zero merge I/O (or1500s fallback),
mark profile interval and check actual merge overlap. DB retained for diagnosis;
fully reset before next independent lifecycle. Logs/artifacts on NVMe1.

Remote Rocks15B M0 remains worker997563/controller996396; ends~07:25UTC,
collector790544. Continue40-50s commentary including current AND peak RSS.
New memtable-budget-15b-v2 bundles STAGED AND VERIFIED with fixed binary.
2x manifest11e2323ea18d379c36600b95b3feb8a1c7f9cd4a69265010172c4a11ab14be6f;
4x manifest10dd2a5cee4f874820c7d62926ccef65bfd6eecdc9fbb9a8b5059a768f3309bd.
Local queue service axiom-memtable15b-queue-v2-20261109.service active,
PID975593/ticks461340639, invocationdfbbd449fed2427e9633dbc407ea6388.
It waits for Rocks PASS/inactive and hash-verified archive collection, also
archives/copies native Rocks LOG*/OPTIONS-* before storage retirement. Then
launches15B fresh2x/3h M0,collects verified evidence,then15B fresh4x/3h M0.
Remote roots /home/ubuntu/axiom-production-memtable15b-v2-20261109/{2x,4x};
existing md0 UUID/stripe preserved, full array discard between lifecycles.
Only authorized pipeline/per-shard budgets change. No additional1x inserted.
v1 stale bundles were NEVER staged or launched. No machine power actions.
Queue22h limit applies to orchestration, each remote workload7h; hosts remain on.

Existing evidence: mixed-merge-scale-analysis-v1/nonmerge-findings.json shows
15B intervals with NO actual merge:454079ops/s;SCAN1.372ms consumes64.99% of
client time (10% of ops),READ119us,UPDATE5.97us,RMW125us. Physical per-device
read IOPS~260K/257K,4.6KB mean,~1.19/1.18GB/s,~125/123us service,~32 average
outstanding per drive. Busy98.5% is NOT proof hardware maximum. Whole-run scan
43.47pages includes33.22cached pages; do not equate that with device reads.
5B old resource counters have some negative device deltas: do not use those
aggregates until excluding invalid/reset/overflow intervals.
Historical local measured process CPU (exclude5s endpoints):A5B16.17/32 logical
CPUs=50.53%;old E21.82=68.19%;optional-fix E22.87=71.46%. This is PROCESS CPU,
not proof remaining host capacity was idle or throughput can double; kernel
worker/IRQ accounting, SMT, scheduling and I/O dependencies require new profile.
See historical-cpu-findings.json for source windows and limitations.

Next: monitor both runs; finish local profile and attribute waits to actual
execution dependencies before optimizing. Confirm required merge behavior at
representative scale. Preserve/collect remote Rocks then2x/4x through tracked
queue. Parent tasks remain open; a completed preparation/test is not completion.

2026-11-09T05:18Z: REQUIRED-BOTTOM BUG CONFIRMED; USER REQUESTS FIX AND NON-MERGE ANALYSIS.

Full 5B/15B merge accounting in /mnt/nvme1/axiom-production-continuation-20261104/mixed-merge-scale-analysis-v1.
15B489 real merges; two whole-bottom jobs consume3030.49s=28.06% and9.127TB=83.58% of10.921TB mergepayload. Outsideboth451892ops/s matches5B453215full/447135first3h. Required secondjob bucket50 at4297.177..5858.027s rewrites15B for157205206newerentries(1.048%),223522ops/s. Optionalpolicyguard DOES NOT FIX required c.fold=false path. Earlier answer examinedonlyoptional andmissedthisjob; correctedtouser. Currentobjective /mnt/nvme1/axiom-production-continuation-20261104/required-bottom-policy-v1/decision.json. No engine edits yet. Reproduceprogress failure thenfix preservingconfiguration, routingmemory/FPR, sustainedwriteprogress. Alsoanalyze nonmerge452K limit fromexistingcounters then targetedprofile ifneeded.

memtable-budget-15b-v1:2x/4x bundles qualified, manifests45f6a5b232bf9cdcf64bf2333fb05e656ee79185720f18e9ac5471849a399b62 /3e8237e028bfad3ec26697bc39ee4e0178d02c8ca331066c4f7124eae8bdf309; queue.pyandcollectors preparedbutNOTSTAGEDORLAUNCHED. Needreplacewithcorrectedqualifiedbinarybeforeexecution. Existingbinaryd9194...includesoldoptionalfixanddescriptorfixonly. Do notlaunchstalebundles. RemoteRocks worker997563/controller996396/collector790544 unchanged; M0ends~07:25UTC; continue40-50s updatesinclcurrent/peakRSS andarchivecollection. No hostpoweractions.

FPRsidequestion: Rocks10bits/key~1%perfilter. LivelevelsL3..L7 plus1-3L0=>absent-keyestimate6-8%; present-keyrough2-4%heuristic, hitlocationstatsNOTLOGGED. Notmeasuredrates.

2026-11-09T04:52Z: USER AUTHORIZED15B AXIOM MEMTABLE2xTHEN4x; PREPARINGQUEUE.

Latest explicitrequest:largerworkload withlargermemtablebudget,2xfirstthen4x.
Interpretation statedtouser:15BAxiomM0,3hmeasured each,freshload/fullrawarray
resetbetweenruns,aftercurrentRocks15Bfinishesandverifiedevidencepreserved.
Authorizedbudgetoverride ONLY:608MiB→1216MiB→2432MiB;preferredper-shard
11960320→23920640→47841280 bytes. Bothscale together: AdaptiveSetBytes uses
shards*max_memtable_size underphysicalbudget, so changingonlypipeline would
leavepreferredsetunchanged. Keep32adaptive shards,16load96run,4immutables,
allocator/cache-sharing64KiBfloor/FPR/WAL/geometry/rollingOFF unchanged.
Use same existingremoteRAID0UUID/members512KiBstripe,6TiBlogicalrawpool.
No storageactions whileRocksactive. No additional1xrun inserted before2x/4x.
Retained1x15Bwasoldpolicy/recoveredagedDB; do notclaimpurebudgetattribution
versusold1x. Bothnewbudgetsusesamefixedbinaryandfreshprotocol.

Newroot /mnt/nvme1/axiom-production-continuation-20261104/memtable-budget-15b-v1
containsauthorization.json,build.py,source,build-statusPASS04:49:32UTC.
Combinedcanonicalcore+policy+descriptorfix built; changedarchive membersONLY
storage_io.cpp.o anddatabase.cpp.o. Youngfullintegration+storagehandle testsPASS.
BinarySHA d9194b1326da90d960f83fe9cdd99c31f129059a819dce42afed2148b36b100f
CoreSHA 349403465a6740dc2873cdad8260524a28ca3e2653ae5808bab78dee5115de4f
No enginecode/configdefaults edited. Trialplanswilloverridepropertiesexplicitly.
NEXT: preparesealed2x/4xbundlesusingremote-raid15b-v4NativeStages/run_raid15;
newbudget_lifecycle wrappervalidatesonlyauthorizedconfigdiffs andresets existing
array (oldraidcreateassumesunassembledmembers,doNOTreuseunchanged). Require
predecessorPASS/inactive/exactidentity/archivehash+collectedack beforeunmount/
fullarraydiscard/6TiBformat. CurrentRocksXFSon/mnt/rocks15b;2xwilltransition
backtoestablishedAxiomrawon/dev/md0,4xresetsrawagain. Preservearraymetadata.
Preparequeuewatcherandcollectors; qualifyconfigurationguards, thenstage/launch
waitingqueuewithoutinterferingwithcurrentRocks. QueueNOTYETcreated/launched.

Rocksworker997563/controller996396/collector790544 unchanged,3hM0active,
~554Mops at04:49:32=383429/s;RSS28.78GiB/peak28.99GiB. Continue40-50s
updatesinclRSS. Currentphaseends~07:25UTC thenchecks/archive;hostsSTAYON.
Previouspolicyfixcomplete/accepted/archived;15Bbalancedmergeresearchanswered.
ParentnewbudgetexperimentsANDremoteRocksremainopen; do notstopatpreparation.

2026-11-09T04:38Z: USER ASKED WHETHER REMOTE15B AXIOM HAD SAME PREMATURE MERGE.

Read-only saved evidence answers: ONE optional whole-bottom merge, bucket49,
nearstart of completed3hM0. Inputs buckets40/41/50; bottom50 resident2.425B.
Sourcepayloadpages261138020 and204669959 (1.069621TB and0.838328TB),
bottom89825537pages. Sumexactlymatches1111267032/2pricedpages.
Smaller78.37%oflarger; existingfanout2 newbalancebound50% PASSES. Thus this
is NOT the tiny-sibling loophole fixedtoday; newguardwouldstillallowgeometry.
Inputwork2.275875TB;estimatedread+write4.551750TB. ActualmergeCOMPLETED.
Total1469.64s=24m29.64=13.60777%of10800.005917smeasurement.
Fulljobstartinferred41.181999s fromretireendpoint1510.821999s minusloggedtotal.
Nearestlogicalsamples41.000136→1511.000137s:367085449ops/1470.000001s
=249718ops/s. Afterwards1511→10800s:413792ops/s; full391366ops/s.
Producer-onlyinterval47.524456→1510.821999s also preserved separately.
Cannotinfer counterfactualskip-mergegain: laterthroughputincludesconsolidation
benefit. No rerun or furtherpolicychange authorized/inferred by this question.
Evidence premature-merge-assessment.json and indexinremote-raid15b-recovery-v1;
smallpersistentcopy in /home/ubuntu/axiom-tiny-merge-policy-v1-results.20261109/
remote-15b-merge-assessment.json (existingacceptedpolicyarchiveunchanged).

RemoteRocks continues3hM0:279200759ops/730s=382467/s at04:37:36UTC;
RSS28.699GiB/peak28.862GiB. Same worker997563/controller996396/collector790544.
Nextmonitor40-50s inclRSS/currentpeak, finish~07:25UTC thenchecks/archive.
Policyfixcomplete/accepted/archiveverified; no localbenchmarkactive; no host
shutdown; no further tuning/audit inserted. Parentremoteproductionwork remains.

2026-11-09T04:29Z: TINY-SIBLING POLICY FIX ACCEPTED; EVIDENCE DURABLY ARCHIVED.

Parent policy outcome achieved: optional singleton-bottom admission requires
aggregate mass AND independent source-sibling balance, using existing fanout.
Planner and final locked claim share rule; bottom resident excluded from source
maximum. Young growth/required writes/balanced optional work preserved. Four
code/test files plus docs/young_run_scan_policy_2026-09-19.md changed; UNCOMMITTED.
Source HEAD76e04f1, branchfix/rinne-pin-window-20261104. No push/commit requested
for this fix; do not inspect remote URL. Existing checkpoint changes preserved.

Directed old policy and real-DB regressions reproduce failure; patched versions,
full young-run/reader/continued-write/reopen/crash and rolling suites PASS.
Measured canonical core changes ONLY database.cpp.o; other objects including
pre-descriptor-fix storage_io.o unchanged, to isolate policy. Actual current
source has independent previously-qualified descriptor fix, not part of this
measured binary. Exact established configuration preserved.

Fresh5B E200M full lifecycle PASS, USER unit inactive/MainPID0/exit0.
Load1593.97s/3136820ops/s; E1173.95s/170365ops/s versus147017 (+15.88%).
Peak7926668KiB=7.559GiB versus7853672 (+0.929%); user explicitly accepted.
Cleanup3.12803s vs2.44041; reopen58.549s vs57.543; total native+reopen2830.424s
vs3059.274 (-7.48%). No optionalbottomadmissions (old2logs=1actualwholebottom).
Small merges stillexecute; no uncommitted/orphanfiles onreopen (old776.612GB).
Measured workload reads3.585TB vs4.266TB(-15.95%), writes0.535TB vs1.321TB
(-59.54%), CPU26683s vs29562s(-9.74%); sample boundary offsets0s.
Scan p99 3182.59us vs4599.81; p99.99 20873.22 vs18857.98 (notallmetricswin).
Pages/scan+0.82%. SegpeakBPE9.76977 vs10.3661; segworst10.7328 at821Mentries
vs10.3661 at4.99B. Both993completeproductionrouteprofiles,0reportedlimit
violations; aggregatepeak360619152B vs362762457B. Fixed8MiB bound belongs ONLY
smallfixtures; analyzer corrected to production per-job entry-derivedlimits.
Final candidate reservations0. Endallocated797.001GB vs1621.493GB;
peakallocated1155.821GB vs1621.771GB. No broad capacity-headroom fix claimed.
Full3.75TBNVMe2postdiscard+empty2TiBpoolPASS04:23:25UTC; root:disk0660restored.

Artifact root tiny-merge-policy-v1 has decisionACCEPTED, acceptancePASS,
comparisonACCEPTED, source snapshots/patch/docs/tests/build commands.
Trial tiny-merge-policy-e5b-v1 retains sealedbundle/manifest/run/checks.
Archive266795067B SHA256
 a049ae03c1f3ef4b51a6f4503c715d9284abdf4ab336d6b5ab1e3dddadd40a52
Persistentcopy /home/ubuntu/axiom-tiny-merge-policy-v1-results.20261109/
 tiny-merge-policy-v1-final-evidence.tar.gz
Hashverified+fsync04:28:42UTC, receipt+acceptance alongside; NVMe1source retained.
Finalizer alreadyexecuted; do notrerun (assertsexistingarchive). Excludesfixtures
andmutablemonitorfiles. Docs reviewed andgitdiffcheckPASS; no additionaltests
or tuning campaign needed. Canonicalchart remainssealedcanonicalbaseline.

REMOTE STILL ACTIVE:15Bloadcomplete15212.4s=986038inserts/s; then3hM0started
approximately04:25:23UTC, expected finishmeasurement07:25UTC thenchecks/archive.
Same worker997563/start14065471/controller996396/start14054261/boot/manifest.
At04:28:43UTC74,453,397ops/195.000268s=381812ops/s, recent387258/s;
RSS28.591GiB/peak28.862GiB. Loadreceiptrocks-mixed-15b-remote-v1/load-complete.json.
Use rocks-mixed-15b-remote-v1/poll.py directly now localpolicyiscomplete.
Collector userunitPID790544/sameinvocation continues; remote workload-only
12:09:58UTC limit and collector14:09:58UTC unchanged. NEVERstop/shutdownhost.
Nextcontinue remote3hmeasurement/checks/durablearchive, report40-50s never>60,
include currentANDpeakRocksRSS eachupdate. Parentremote/productiongoalsremainopen.
No unrelatedoptimization/build/rerun inserted. Policyparentcomplete; monitorremote.

2026-11-09T04:12Z: POLICY E MEASUREMENT PAST HALFWAY; CONTINUE TO FULL ACCEPTANCE.

At04:11:55UTC local106,027,943/200M in660s=160648ops/s cumulative,
189662/s recent; peakVmHWM7,926,668KiB=7.559GiB unchanged through measurement.
Native920285/start460565689 and controller919935/start460555574 unchanged.
Half-workload receipt tiny-merge-policy-e5b-v1/runs/E/half-workload-progress.json.
Full outcome still pending. No further code/config changes or local heavy work.
Nextfinish200M/checks/reopen/post-reset, analyze-trial.py, inspect merge lineage,
routing/latency/I/O/cleanup/RSS, then durable evidence and final review. Do not
claim policy accepted merely from midpoint rates or fixture PASS.
RemoteRocks14,318,390,269/15B,994195inserts/s; current27.781GiB/peak27.854GiB.
User requires current AND peak remote RSS in EACH progress update. Remote15B
Axiom comparison given:loadpeak21.29GiB/postload21.04GiB;3hM0peak25.16GiB.
Remote run/collector unchanged; finishload then3hM0/checks/archive;host stays on.
Keep40-50s updates,never>60. Last controller/collector identities above remain.

2026-11-09T04:01Z: POLICY E LOAD COMPLETE; 200M MEASUREMENT ACTIVE.

5B load1593.97s=3,136,820inserts/s, versus canonicalE1638.02s=3,052,470/s.
Single-run difference2.76%; policy changes optional scan admission, no load-speed
claim. Active E measurement began04:00:49UTC;984197ops in30s at04:01:21poll.
Native920285/start460565689, controller919935/start460555574, same unit/manifest.
First optional scan folds are upper-tier work, bottom-fold0; full outcome pending.
No config changes. Load receipt tiny-merge-policy-e5b-v1/runs/E/load-complete.json.
Nextcomplete200M/checks/reopen/post-reset, run tiny-merge-policy-v1/analyze-trial.py
and assess throughput/latency/I/O/cleanup/memory/lineage versus retainedcanonicalE.
If candidate fails continue policyfix. No new benchmarks/builds during measurement.
User additionally requests remote Rocks RSS in EVERY update: report current+peak.
Remote13,734,965,584/15B,997673/s; RSS26.686GiB/peak26.735GiB at04:01:21UTC.
Remote worker/controller/collector unchanged. Load then3hM0/checks/archive; no
machine shutdown. Preserve40-50s update cadence. Parent goals remain open.

2026-11-09T03:45Z: POLICY E TRIAL HALF LOADED; USER REINFORCED NEW-DATA AMORTIZATION.

User: avoid colossal rewrites that address only tiny amounts of the newest
entries at a level. The giant old source cannot provide its own justification;
small arrivals should grow the small sibling. Existing policy-fix scope retained.
At03:45:44UTC local2,504,489,405/5B in680s=3,683,073/s;
recent4,761,395/s; VmHWM4,470,716KiB. Native920285/start460565689,
controller919935/start460555574, same unit/manifest/boot from03:32 checkpoint.
Half-load receipt tiny-merge-policy-e5b-v1/runs/E/half-load-progress.json.
Pre-run physical3.75TBdiscard+empty2TiBpool PASS03:32:42UTC; exact config guard
passed before DB open, load began03:34:15UTC. No configuration changes.
Nextfinishload,200ME/checks/reopen/finalreset,compare canonicalE. Comparison
script tiny-merge-policy-v1/analyze-trial.py prepared, runs only after PASS.
Policy docs updated; source/tests remain uncommitted. No heavy local builds.

Remote Rocks12,867,645,282/15B,1,002,778/s cumulative; RSS26,167,472KiB,
peak26,301,232KiB atsamepoll. Worker997563/controller996396 unchanged.
Collector userunit activePID790544/sameinvocation verified03:44UTC.
Remote RSS answer at03:45UTC:24.99GiB current/25.02GiB peak at12.83B.
Finishload then3hM0/checks/archive,host stays on. Keep40-50s updates.
Parent policy/production goals remain open; passing fixtures is not completion.

2026-11-09T03:32Z: TINY-SIBLING POLICY FIX IMPLEMENTED; REPRESENTATIVE E TRIAL STARTED.

User explicitly authorized FIX THE POLICY at 03:18UTC. Parent outcome: prevent
microscopic siblings authorizing giant optional bottom rewrites, preserve young
run growth/required writes/balanced scan work, and verify full E performance,
cleanup/recovery and memory without changing validated configuration.
Shared ScanBottomFoldAmortized now requires aggregate mass AND existing fanout-
derived sibling balance; planner and locked claim use source-only largest size.
Changed include/scan_fold_planner.h, src/database.cpp and two focused tests.
Old pure planner and real database regressions FAIL as expected; patched versions
PASS. Full young-run suite and rolling sizing/distance/sibling/crash suites PASS.
No commits, allocator/settings changes, sanitizer campaign or unrelated reruns.

Artifacts: /mnt/nvme1/axiom-production-continuation-20261104/tiny-merge-policy-v1.
Candidate canonical YCSB build replaces ONLY database.cpp.o in retained core;
all harness and other engine objects unchanged, including canonical storage_io.o.
Thus benchmark isolates policy, not the complete latest-main descriptor fix.
Binary SHA b729e9e22f88add0996a32a7d1efc71925e8ccf02616108ab2e3bad45fa3add6.
Core SHA a4c5c6adf751c8f3f938b579294d529cca484df0b687e419362241afed07db40.
Build PASS at 03:27:52; YCSB link PASS; source snapshot and commands retained.

Active trial: tiny-merge-policy-e5b-v1, fresh 5B E / 200M ops, canonical resource
configuration and environment, same pre/post calibration/checks/reopen lifecycle.
USER unit axiom-ycsb-eval-static-tiny-merge-policy-e5b-v1-20261109.service
Controller 919935 / start ticks460555574, start03:32:34UTC,
invocation d71dbd3710f34dfaa859657d4c93c39a,
boot76719836-41fb-42f6-85ec-126b4e77e315,
manifest26b6b707319469bf7da55fd4436ed0959076801a382d7b17397eaaf825baa292.
Workload-only3h bound; NO machine shutdown. Canonical full template retained for
configuration validation, selected_arms exactly E; no other arms execute.
Full physical NVMe2 reset before lifecycle and after all checks; artifacts NVMe1.
Baseline canonical-5b-v3/runs/E:147017ops/s,1360.39s,peak7853672KiB,
cleanup2.44041s; includes giant optional fold and 776.6GB orphan cleanup on reopen.
Next monitor via tiny-merge-policy-e5b-v1/poll.py, evaluate full resource/I/O/merge
behavior, continue implementation if candidate insufficient. Do not claim done
from passing fixtures or benchmark alone. No heavy local builds during run.

Remote Rocks15B still LOAD:12,129,158,840/15B at03:32:34UTC,
1,007,238/s cumulative,953023/s recent. Same worker997563/controller996396,
manifest/boot/deadlines unchanged; collector remains tracked. Finish load then
3hM0/checks/hash archive; host stays on. Keep40-50s updates, maximum60s.
Local canonical A-F/chart/archive complete; previous historical proposal-only
status superseded by explicit authorization and above implementation.

2026-11-09T03:17Z: REMOTE ROCKS15B THREE-QUARTERS LOADED.

At03:17:40UTC:11,283,403,911/15B loaded in11147.000418s;
1,012,237 inserts/s cumulative,947,860/s recent. VmHWM23,211,604KiB
=22.136GiB,free5,597,544,767,488B,noerrors. Receipt
rocks-mixed-15b-remote-v1/three-quarter-load-progress.json. Same worker997563/
start14065471,controller996396/start14054261,manifest/unit/boot/deadlines.
Localcollector userunit activePID790544/sameinvocation verified03:14UTC.
Nextfinishremote15Bload then3hM0/checks/hashverifiedarchive. Hoststayson.
LocalcanonicalA-F complete/PASS/chartvisuallyreviewed/durablearchiveverified;
rawNVMe2 cleared. Historicaltinymergequestion answered/proposal recorded,
noimplementation. Keep40-50s updates usingcombinedpoll.py. Parentremainsopen.

2026-11-09T02:55Z: REMOTE ROCKS15B LOAD PASSED10B; LOCAL CANONICAL CLOSED.

Remote at02:55:19UTC:10,001,505,601/15B loaded in9807.00043s,
1,019,833 inserts/s cumulative,933,167/s recent; VmHWM20,680,744KiB
=19.722GiB,free5,794,107,871,232B,noerrors. Receipt
rocks-mixed-15b-remote-v1/ten-billion-load-progress.json.
Worker997563/start14065471/controller996396/start14054261 unchanged.
Nextfinishload then3hM0/finalchecks/hashverifiedarchive. Workload-only
12:09:58UTC and collector14:09:58UTC deadlines unchanged. HOSTSTAYSON.
No localbenchmarkactive: A-FPASS/chartreviewed/222MBarchiveverifiedonrootEBS,
rawNVMe2fullydiscarded/empty2TiBpool afterF. See02:49checkpoint.
Historicaltinymergequestion answered and proposal saved; no enginechanges.
Keepcombinedpoll.py and40-50s userupdates; parent remainsopen.

2026-11-09T02:49Z: LOCAL CANONICAL5B A-F COMPLETE, CHART REVIEWED, EVIDENCE ON EBS.

All6armsPASS including validation/reopen/storagechecks. USER unit
axiom-ycsb-eval-static-canonical-5b-v3-20261108.service inactive/MainPID0/exit0.
FinalF:5Bload1586.59s=3,151,420/s;1Blogicaloperations1245.0s=803,210/s;
peakRSS8,122,268KiB=7.746GiB;cleanup4.31002s,zeroerrors.
A-F fullrates:1,522,190 /898,412 /782,546 /1,153,000 /147,017 /803,210ops/s.
Finalphysical3.75TBNVMe2discard+empty2TiBpoolPASS02:48:04.928828UTC;
runs/F/raw-reset-post-run.json and catalogshow0allocated/rootonly. DBretired.
ChartPNG visuallycheckedPASS; PNG/SVG/PDF andcomparisonCSVJSONnotes in charts/.
Deliveredlinks to user; historicalcompetitors/configdifferences andsingletrials
labeled, Efullslowdownincluded. No performancefix inferred from overallPASS.

Canonicalarchive222,312,331B,SHA256
 d33b029b8c4eee2f90d71d5ca34eac4a4fcc884d1728ceb0746b2a3f63389507
verified persistentcopy
/home/ubuntu/axiom-canonical-5b-v3-results.20261109/canonical-5b-v3-final-evidence.tar.gz
onrootEBS /dev/nvme0n1p1. OriginalNVMe1evidenceretained. Receipt and completed-
campaign.json in campaignroot andpersistentdirectory. Archive includessealed
bundle, allrunlogs/checks, charts, Ehistoricalexcerpts/analysis/proposal; excludes
plottingvenv and separateoldtransactionarchive. No active localbenchmark.

RemoteRocks15Bstillloading:9,626,506,539 in9416s=1,022,356/s at02:48:50UTC.
Worker997563/controller996396, sameidentity/manifest/deadlines. Nextcontinue
15Bload then3hM0/checks/hashverifiedarchive. Hoststayson; no machinepoweraction.
Keepcombinedpoll.py and40-50s progressupdates. Parent remote/production goals
remainopen. Latestuser historicaltinymergequestion answered: admissiongap plus
I/Ointerference, sourcebalance/progress/regressionproposal recorded; notimplemented.
No sourcechange/build/newtest/tuning inserted. Headroomoptimization remainsopen.

2026-11-09T02:33Z: PRIOR TINY-RUN REQUIREMENT FOUND; ADMISSION GAP CONFIRMED.

Latest user requested prior Codex/Claude conversations, pastfixes, prevention.
Found direct Codex user+assistant exchanges Sept19/Sept24/Oct22;52 targeted
messages saved canonical-5b-v3/runs/E/prior-conversation-excerpts.json.
Historical cases/fixes/code/testgap/proposal in runs/E/tiny-merge-history.json.
Sept19 EXACT same pattern1.863B+35.4M versus3.109B bottom; user explicitly
wanted tiny second run to grow while giant stayeduntouched. Codex promised it.
Sept11preterminal free-slot growth; Sept19stableyoung replacement; Sept24
rolling mass/cascade protection; Oct22geometric free-slot refinement retained
small-sibling path. Optional scan work remained separatelyeligible.
Current singleton optional bottom guard only measurescombinedsourcepages;
2.182B giant already satisfies mass vs2.818Bbottom, despite9.24Myoung sibling.
Existing optional-bottom test hasbalanced-ish bottom/2+bottom/4 sources, misses
this skewed case. Earlier 'only I/O interference' explanation corrected: also
an admissiongap relative to userrequirement. Rolling-onlyguards do notallapply
to currentvalidated rollingOFF; no configdrift. Singletonyounggrowth stillexists.
Proposed separate sourcebalance gate derivedexistingfanout, sharedplanner/
claim/dependencychecks, boundedyounggrowth/requiredwrites, realforegroundscan
protection, directedgeometry/regression+representative verification. Research/
proposalonly; no engineedits/build/settings/rerun. Currentbenchmarkscontinue.

At02:33:07UTC F~421,764,397/1B logicalops in530s=795,782/s; heartbeat totals
enginecalls. Native867912/start459986886. RemoteRocks8,702,459,222/15B in8471s
=1,027,324/s, sameidentities/noerrors. NextfinishF/checks/finalreset/chart/
visualreview/durablearchive; remote15Bload+3hM0/checks/archive,hoststayson.
Keep40-50s updates. Parentobjectives remainopen.

2026-11-09T02:25Z: F LOAD COMPLETE; FINAL CANONICAL MEASUREMENT ACTIVE.

F loaded5B in1586.59s=3,151,420 inserts/s. Receipt runs/F/load-complete.json.
Measured1B logical operations began02:24:13UTC (50%read/50%clientRMW).
At40s READ=31,187,000 (~779,675 logicalops/s), UPDATE=15,595,372;
heartbeat46,782,372 counts ENGINE CALLS, not logicaloperations. At most96
in-flightRMWs can have completed read but not update. Final summary exact.
Native867912/start459986886, controller674114 unchanged. A-EPASS.
Next F checks/final fullreset/chart, visualreview and durable evidencearchive.
Local artifacts~2GB uncompressed; rootEBS~863MBfree. Compress ontoNVMe1 only
AFTER canonical completes, then check size/free before durable rootcopy.
Do not write archive into sealedbundle or fillroot. No extra benchmark/build.

RemoteRocks8,224,730,899/15B in7986s=1,029,894/s, noerrors, sameidentities.
Continue15Bload+3hM0/checks/hashverifiedarchive; hostmuststayon. Deadlinesunchanged.
Eguard explanation completed, severe scaninterference unresolved; nofix/tuning
requested by the explanation questions. Parent objectives remainopen.
Continue40-50s updates with combinedpoll.py.

2026-11-09T02:21Z: EXISTING SMALL-MERGE GUARD VERIFIED; FOREGROUND INTERFERENCE OPEN.

User challenged whether extensive prior tiny-merge protections were lost. They
remain: ScanBottomFoldAmortized dates to140b00f (2026-09-22), preterminal growth
policy todbbaa7a (2026-09-12). Planner and claim-lock recheck both enforce
incoming pages >= ceil(bottom pages/2). E's combined incoming mass was
2,191,648,606 records:2,182,409,485 older +9,239,121 newest, against bottom
2,817,605,504. Thus guard intentionally allows this substantial consolidation;
the 9.24M arrival was only the last trigger. No evidence guard removed, config
drift, or repeated full rewrites for only9.24M inputs. E environment has
PRETERMINAL_FOLD=1, SCAN_MERGE_ADMISSION=1, IO_SCHED_MODE=pressure,
SCAN_IO_SCHED=0, all unchanged validated profile. Legacy optional mode unchanged.
Existing runtime I/O controls nevertheless failed to protect foreground scans
from this permitted optional work. Admission explanation is not a performance
fix or proof the behavior is acceptable. Evidence updated in E analysis JSON.
No engine/settings changes or extra runs authorized by these explanation questions.

At02:20:17UTC F loaded4,354,225,703/5B in1340s=3,249,422/s cumulative;
remoteRocks7,948,620,379/15B in7706s=1,031,485/s. Same tracked identities.
Remote collector userunit active,PID790544,invocation20c6c474abbd43cd84a13e41cc02cc61.
Next: finish F/checks/finalreset/chart/visualreview and durable evidence copy;
continue remote15Bload+3hM0/checks/hashverifiedarchive with host stayingon.
Monitor every40-50seconds; parent objectives remainopen. No tuning inserted.

2026-11-09T02:11Z: E OPTIONAL MERGE ADMISSION EXPLAINED; F PAST HALF LOAD.

Latest user asks whether unnecessary merges caused E's end slowdown. Saved
runs/E/end-slowdown-analysis.json now has admission_followup with exact facts:
9.239M output enabled optional bottom consolidation, combining existing~2.19B
upper cohort with2.8176B bottom; totalbound5.009B. Estimatedread/write1.51985TB,
removedscan sources2, estimatedfuture relief839.275MB/s (~1811s byte-payback,
not measured wall-timebreak-even). Legacy admission requires positive relief
and ranks relief/work but no minimum payback horizon; ordinary geometric batch
bypasses repeated-rewrite funding. No emergency flush/backlog at admission.
Tier5/6 policy messages are one candidate reconsidered afterfrontdeepening,
not duplicate whole-database jobs. Onlyonebucket-50 producer start.

Shutdown arrived with1activecompaction,120/128partitionsloggedcomplete,
4,696,187,180records inthosepartitions, no whole-merge terminalcommit event.
Reopen skipped11157uncommittedfiles and reclaimed22318orphanfiles totaling
776,612,169,743bytes. ReopenPASS. Thus this finite run paid cost/interference
without retaining completedconsolidation benefit; not proof suchmergecould
never benefitcontinuousoperation. Explained to user plainly. No configchange,
newrun orenginefix authorized by explanation request. Headroomdecision links
this evidence; streaming durable progress/reclamation remains futurework.

F load2,918,593,413/5B in800s=3,648,242/s at02:11:08UTC; native867912/
start459986886,controller674114. Half-loadreceipt runs/F/half-load-progress.json.
RemoteRocks7,401,044,745/15B in7156.000413s=1,034,243/s,noerrors. Same identities,
config and deadlines. Continue F/checks/finalreset/chart/visualinspection and
remote15Bload+3hmeasure/checks/hashverifiedarchive. No machinepoweractions.
Combinedpoll.py and40-50s updates; parent remainsopen.

2026-11-09T02:04Z: USER ASKED ABOUT E END SLOWDOWN; COMPACTION CONFIRMED.

Read-only saved evidence answers latest "wtf happened to local E there at the end?"
and "was it compaction?": bottom outputbucket-50 producers began01:48:09.253911UTC,
resident2,817,605,504records/outputbound5,009,254,110. All96clients+status thread
remained present through01:49:00; initial collapse was not client drain. Device
traffic before(01:46:30-01:47:50):3.100GB/sread,0.00404GB/swrite; during
(01:48:20-01:49:40):3.322GB/sread,3.029GB/swrite. ForegroundCPU~24.09->6.09cores;
route~5.43/mergepart~4.55cores during. TotalCPUfell24.20->16.92cores, so do not
claim simple all-core CPU saturation. Compaction pressure/waits rose. Later
clients completed:91left01:50,61left01:52,32left01:53 (excludingstatus thread).
Saved canonical-5b-v3/runs/E/end-slowdown-analysis.json. E full147,017ops/s includes
all slowdown; this report request does not authorize settings changes or a rerun.
No extra experiment/profile/enginechange performed. Continue requested campaigns.

F load now1,542,143,398/5B in380s=4,058,272/s at02:04:14UTC. Native867912/
start459986886, controller674114 unchanged; load began01:57:47UTC. A-EPASS.
Remote Rocks6,986,682,532/15B in6741.000422s=1,036,446/s,noerrors; same tracked
identities/deadlines. Finish F/checks/chart and remote15Bload+3hmeasure/checks/archive.
Combined poll.py,40-50s updates; host must stayon. Parent remainsopen.

2026-11-09T01:56Z: CANONICAL A-E PASS; F PREPARING AFTER FULL DEVICE RESET.

E finalsummary PASS:5Bload1638.02s=3,052,470inserts/s;200M measuredoperations
1360.39s=147,017ops/s. PeakRSS7,853,672KiB=7.49GiB,cleanup2.44041s,
zeroerrors,validation/reopen/diskchecksPASS. Packet canonical-5b-v3/runs/E/summary.json.
The full average includes a slower final portion; do not replace147,017/s with
its~190-215K/s middle intervals or infer a cause without evidence.
F full3,750,000,000,000-byte NVMe2discard and empty2TiBpool PASS01:56:14.747737UTC.
F calibration-before active. Controller674114/start458564439, originalsealed
binary/config unchanged. Read F native identity once load starts. Finish fresh
F5Bload then1Blogicaloperations (50%read/50%clientRMW), checks/finalreset,
chart and visualreview. F heartbeat totals count ENGINECALLS; READ count is an
approximate logical progress counter (one read per logical op, in-flight RMWs
may not have completed their update). Use final summary for exact logical rate.

Remote Rocks6,513,416,413/15B loaded in6271.000418s=1,038,657/s cumulative,
994,491/s recent at01:56:23UTC,noerrors. Native997563/start14065471,
controller996396/start14054261 unchanged. Continue 15Bload then3hmixedworkload,
checks/hashverifiedarchive. Host stayson; workload-onlydeadline12:09:58UTC,
collectordeadline14:09:58UTC. Combinedpoll.py and40-50second updates.
Parent objectives remainopen; no additional experiments/tuning inserted.

2026-11-09T01:32Z: E MEASURED WORKLOAD ACTIVE; REMOTE ROCKS15B LOAD PAST5B.

Canonical E loaded5B in1638.02s=3,052,470inserts/s; loadreceipt runs/E/load-complete.json.
E200M95scan/5insert began01:30:31UTC, native829607/start459659490. At01:32:18UTC:
4,987,206ops/100s=49,872/s,53,811/s recent,provisional. A-DPASS. ContinueE thenF
and allchecks/resets, finalchart/visualreview. Do not rerun earlier arms or alter
settings. User already knows E starts slowly; do not repeat that explanation.
Monitor-only poll.py now recognizes the Run threads header when an initial D/E
heartbeat happens to contain only INSERT; engine/bundle/config unchanged.

Remote Rocks5,054,577,705/15B loaded in4825.000424s=1,047,581/s,1,018,506/s
recent,noerrors. VmHWM10,963,076KiB=10.46GiBsofar; runner uses actual kernelVmHWM,
not only sampledRSS. Receipt rocks-mixed-15b-remote-v1/five-billion-load-progress.json.
Native997563/start14065471/controller996396/start14054261 unchanged. Continue
15Bload then3hM0, finalchecks/hashverifiedarchive. Host stayson; workload-only
12:09:58UTC deadline and14:09:58UTC collector deadline unchanged. Combinedpoll.py
and40-50s updates. Parent and follow-ups remain open; no tuning/extraexperiments.

2026-11-09T01:15Z: E LOAD PAST HALFWAY; REMOTE ROCKS PAST4B.

Canonical A-D PASS. E2,569,625,423/5B loaded in720s=3,568,924/s at01:15:15UTC.
Native829607/start459659490, identity verified; controller674114 unchanged.
Load began01:03:13UTC after fullNVMe2reset PASS01:01:40UTC. E half-load
receipt runs/E/half-load-progress.json. Continue E200M thenF1B and allchecks,
fullresets and finalchart/visualreview. Same sealed binary/configuration.

Remote Rocks4,014,050,133/15B loaded in3800.000412s=1,056,329/s cumulative,
1,012,519/s recent,noerrors. Native997563/start14065471, controller996396
unchanged. Quarter-load receipt rocks-mixed-15b-remote-v1/quarter-load-progress.json.
Continue load then3hmixedrun, checks/archive. Host stayson. Workloaddeadline
12:09:58UTC, collectordeadline14:09:58UTC. No tuning or additional runs inserted.
Combined poll.py and40-50s updates; parent tasks and remaining follow-ups open.

2026-11-09T01:02Z: CANONICAL A/B/C/D PASS; E STARTING FROM CLEARED NVMe2.

D final summary PASS:5Bload1608.47s=3,108,550/s;1Bmeasured95/5read/insert
operations867.3s=1,153,000ops/s. PeakRSS7,994,188KiB=7.624GiB,
cleanup4.55747s,zeroerrors,validation/reopen/finaldiskchecksPASS.
Packet canonical-5b-v3/runs/D/summary.json. D native791464 exited normally.
E full physical3,750,000,000,000-byte NVMe2discard and empty2TiBpool PASS
2026-11-09T01:01:40.758845UTC, serialAWS648C7147E0B6DA632. E calibration-before
active; read new native identity once load starts. Controller674114/
start458564439 and originalsealedbinary/config unchanged. Finish freshE5Bload,
E200M95scan/5insert, checks, fullreset, F5Bload/F1B, checks/finalreset, then
chart and visual review. A-D complete does not finish canonical campaign.

Remote Rocks15B at01:01:58UTC:3,192,688,028records loaded in3005.000425s,
1,062,458/s cumulative,1,047,366/s recent,noerrors. Native997563/start14065471,
controller996396/start14054261, same tracked unit/manifest. Collector userunit
verifiedactive2026-11-09T00:49:06UTC, same invocation
20c6c474abbd43cd84a13e41cc02cc61 and PID790544. Continue load then3hmixedrun,
finalchecks and hashverifiedarchive; machine must stayon. Workload-onlydeadline
12:09:58UTC, collection14:09:58UTC. Combinedcanonical-5b-v3/poll.py remains
monitor. Keep40-50second updates; avoid long analysis gaps.

Parent objectives remain open. No builds or additional experiments inserted.
Headroom read-only source-lifetime candidate is recorded, implementation pending;
CPUshortlist complete read-only; PGcheckpoint tuning concern remains unapproved.

2026-11-09T00:45Z: LOCAL D5B LOAD COMPLETE; D1B MEASURED WORKLOAD STARTED.

D loaded5,000,000,000records in1608.47s (26m48.47s),3,108,550inserts/s reported.
D measured95%READ/5%INSERT latest-distribution workload began00:44:13UTC,
96clients,1Blogicaloperations. First30s34,881,862ops=1,162,729/s, provisional.
Native791464/start459380470, controller674114/start458564439 unchanged.
Load receipt canonical-5b-v3/runs/D/load-complete.json. A/B/C remainPASS.
Continue D checks, E200M, F1B and all full physical NVMe2 resets; finalchart
and visualinspection remain outstanding. No source/configuration changes.

Remote Rocks at00:44:51UTC:2,122,002,174/15B loaded in1980.000415s,
1,071,718inserts/s cumulative,1,040,548/s recent, no errors. Worker997563/
start14065471,controller996396/start14054261, same tracked unit/manifest.
Continue fresh15B load then3h fixed-keyspace mixed run and bounded finalchecks,
archivehash verification. Host stays on; no machine power actions. Workload-only
deadline12:09:58UTC, collector14:09:58UTC. User latest "lmfao rocks is so slow
on load" was answered with provisional1.11M/s vs completedAxiom15B3.83M/s.
No changes or new experiments authorized by that comment.

Both campaigns and parent objectives remain active. Continue combinedpoll.py
and40-50s updates. Headroom source-lifetime finding saved in precedingentry;
CPUshortlist complete read-only; PGcheckpoint tuning concern still unapproved.

2026-11-09T00:30Z: LOCAL D LOAD PAST HALFWAY; REMOTE ROCKS PAST FIRST BILLION.

Canonical v3 A/B/C PASS. D2,675,562,651/5B loaded in730s at00:29:44UTC,
3,665,154/s cumulative,4,601,210/s recent. Native791464/start459380470,
identity verified, controller674114 unchanged. D reset PASS00:15:10UTC;
load began00:17:25UTC. Half-load receipt runs/D/half-load-progress.json.
Continue D1B, E200M, F1B, checks/full resets, then chart and visual inspection.

Remote Rocks15B load1,162,042,977 in1070.000422s=1,086,021/s cumulative,
1,073,512/s recent, no errors. Native997563/start14065471, controller996396/
start14054261. First-billion receipt rocks-mixed-15b-remote-v1/
one-billion-load-progress.json; load-started.json records native identity.
Same unit/binary/config/12h workload deadline as preceding entry. Collector is
USER unit axiom-production-evidence-rocks15b-v1-20261109.service, PID790544,
invocation20c6c474abbd43cd84a13e41cc02cc61. Use systemctl --user for its status.
Continue load then3h fixed-keyspace mixed run, bounded checks and verified archive;
leave host on. Latest user joked about slow Rocks load; answered that current
~1.11M/s vs Axiom completed15B3.83M/s is provisional, not final Rocks throughput.

Read-only headroom follow-up found a concrete source-lifetime candidate from
existing traces/code. All489 mixed-run merges logged streaming plans and no
fragment commits. Streaming sets inline_route_transfer, which excludes the
progressive physical source-prefix retirement branch. Input payload retires
at the terminal output/route transition; replacement payload accumulates first.
Evidence storage-headroom-v1/streaming-input-lifetime.json. This identifies a
large retained lifetime, not an exact attribution of the4.9487TB storage peak;
only settled storage stats were logged. Next decision is the minimal durable
recovery/route-publication witness for earlier physical prefix retirement.
Do not flip existing branches or weaken truncated-hash, reader, recovery or
TRL memory invariants. No engine changes, builds or new experiments made.
Keep active campaign order; this remains later optimization work.

Parent objectives remain open. Keep combined poll.py and40-50s user updates.

2026-11-09T00:16Z: REMOTE ROCKS15B LAUNCHED; LOCAL A/B/C PASS, D STARTING.

Latest user: "Ok great, now we should use the remote machine to run a 15b rocks run".
Remote root /home/ubuntu/axiom-production-rocks15b-v1-20261109; local evidence
/mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-15b-remote-v1.
Unit axiom-ycsb-eval-static-rocks-mixed-15b-v1-20261109.service, started
2026-11-09T00:09:58Z, controller996396/start14054261, worker997563.
Boot f45bbe5a-3592-468b-b813-279ec2654660, invocation
c89ae3b7c516403aaa8118b14b737689, manifestSHA
bf35febb6d74233e6b0d14880575d86dffa328c504d5b8e1b27384c64da0a9f2.
Existing qualified Rocks binary20824b717f798670bd3af31dbde20170b7ea786ce99e4053df00f33a1f56a534.
Fresh15B load then3h fixed-keyspace M0 (50read/30update/10scan/10clientRMW),
16load/96run, jemalloc,64KiB data-block cache with resident index/filtermetadata,
all engine/allocator/compaction properties identical to qualified Rocks5B.
Configuration diff and 10k correctness fixture PASS. No tuning changes.
Dependency libsnappy1v5=1.2.2-2 installed (same as local;0upgrades,no restart).

Prior remote Axiom final reopen208.6141s and disk checks PASS; collector verified
78,861,061-byte archive SHA0ecf70e94384528f9bd5eb3a7d4fa640e75f57a87bb3f6eb031e0b9272179394
at00:00:11UTC, COLLECTED_HOST_RETAINED. Final result4,226,753,064logicalops/
10800.005917s=391,365.8100/s, peakVmHWM26,377,840KiB=25.15587GiB.
See remote-raid15b-recovery-v1/completed-campaign.json. Its database retired only
after evidence collection for the user's new remote Rocks run.

Remote existing RAID0 /dev/md0 retained with same UUID
2690a67a:47036ad6:1a8e181d:d077f445,512KiBchunk,7,499,729,076,224bytes,
NVMe serials AWS12824C91589404083 / AWSA6DB90CDF490F1E86. Full array discard
and empty XFS reset PASS00:10:18UTC; /mnt/rocks15b/database holds database only.
Logs/reports on root filesystem. Evidence qualification-and-storage.json.
No pending shutdown found; no machine power action authorized or scheduled.
Workload service12h deadline2026-11-09T12:09:58UTC, collection14:09:58UTC.
Collector axiom-production-evidence-rocks15b-v1-20261109.service is active,
with final archive hash verification/ack and host retention. Runtime limits stop
workload only. Latest00:15:32UTC:245,038,761/15B loaded,1,113,810/s cumulative,
1,104,074/s recent,no errors. Compare recorded profiles only: Rocks asynchronous
WAL vs Axiom5ms cadence, XFS vs raw, fresh vs previously updated Axiom database,
uncapped measured memory. Not a fully tuned engine maximum-throughput claim.

Local canonical v3 A/B/C PASS. C5Bload1585.72s=3,153,140/s; C500Mreads638.94s=
782,546/s; peakRSS7,861,588KiB,cleanup4.20945s,zeroerrors,reopen/diskchecksPASS.
D full physical3.75TB NVMe2 discard and empty2TiBpool PASS00:15:10UTC, same
serialAWS648C7147E0B6DA632. Controller674114/start458564439, originalsealed
binary/config unchanged. D calibration-before; record new nativePID when ready.
Finish D1B, E200M, F1B, checks and full resets, then chart and visual inspection.

Combined canonical-5b-v3/poll.py now polls new remote Rocks and local canonical.
Keep40-50s user updates. No local builds/extra experiments during campaign.
Storage headroom optimization remains open. CPU shortlist read-only complete;
PG checkpoint concern quantified but no tuning configuration approval granted.
Parent objectives remain open; a completed arm does not finish them.

2026-11-08T23:55Z: REMOTE15B THREE-HOUR MEASUREMENT COMPLETE; FINAL REOPEN RUNNING.

Patched recovery-v1 native904768 completed4,226,753,064 logical operations in
10800.005917s =391,365.8100ops/s. Logicalcounts:READ2,113,352,377;
UPDATE1,268,052,294;SCAN422,691,891;RMW422,656,502. Enginecalls4,649,409,566
are distinct from logicaloperations. Complete event valid=true,errorempty,
call_counts_match=true. Cleanup8.57157s. Native mixed-process kernel VmHWM
26,377,840KiB=25.15587GiB,firstpeak sample21:17:58.938324UTC,maxswap0.
This comes from status strings in mixed-15b-resources.jsonl, not only controller
sampled RSS (which misses brief peaks). Includes that process's reopen+run+cleanup.

Settledallocated2,427,257,356,288B,peakallocated4,948,718,780,416B,
logical2,418,069,431,786B,retiredpinned0,files69,263. Preserve these for requested
storage-headroom follow-up; peak/final alone is not proof of required capacity.
Localreceipt remote-raid15b-recovery-v1/measurement-complete.json. Remote full
summary results/mixed-15b-summary.json has exact latency and operation counters.

Final-reopen nowRUNNING,worker991080/start13958640,controller901840 unchanged.
Do not markcampaignPASS until finalreopen/diskchecks and collector archivehash
verification complete. Collector-status.json andcollection-ready.json will record
localverifiedarchive/ack. Host/database remain on/preserved; no machine action.
Canonical local C load continues, A/BPASS. Continuecombinedpoll.py and40-50s
updates; finishC/D/E/F/chart. Parent remainsopen; sidequestion findings retained.

2026-11-08T23:47Z: C LOAD PAST HALFWAY; REMOTE MEASUREMENT ENDS SHORTLY.

Canonical v3 A/B are PASS. C has loaded2,676,773,113/5B in720s at23:47:05UTC,
3,717,740 inserts/s cumulative,3,540,601/s recent. Native753961/start459130448,
identity verified; controller674114/start458564439. C full NVMe2 reset PASS
23:33:30UTC. Same sealed binary/configuration. Snapshot savedruns/C/
half-load-progress.json. ContinueC500Mreads thenD1B/E200M/F1B, allchecks and
full physical resets between arms, final chart and visual review. No builds.

Remote patched15B:4,041,759,273ops/10388.000138s,389,080/s cumulative,
458,742/srecent,noerrors. Measurement ends23:53:52.179507UTC (~7min left),
thenboundedreopen/disk checks and verifiedarchive. Controller901840/native904768,
identities retained in prior entries. Collector unit remains responsible for
local archive hash verification and acknowledgement; do not markPASS before
final gates. Host must stayon. Combinedcanonical-5b-v3/poll.py and40-50supdates.

Latest user question about competitor underperformance answered with concrete
PGcheckpoint evidence and published references in competitor-performance-context-v1.
No tuning configuration changes authorized or made. CPU specialization analysis
complete read-only. Storage headroom/Rocks15B follow-ups and parent remainopen.

2026-11-08T23:34Z: CANONICAL A AND B PASS; C PREPARING FROM CLEAN NVMe2.

B completed 5B load in1621.7s (3,083,180/s), then1B measured95/5read/update
operations in1113.07s (898,412 ops/s). Peak RSS7,958,120KiB (7.589GiB),
cleanup4.30002s, zero reported errors. Reopen PASS60.5472s and final disk checks
PASS. Final packet canonical-5b-v3/runs/B/summary.json. A remainsPASS at
1,522,190 ops/s. Controller completed_arms=[A,B]; parent campaign not complete.

C full physical NVMe2 reset PASS23:33:30UTC:3.75TBdiscard, same2TiBpool,
serialAWS648C7147E0B6DA632, empty start verified. C calibration-before active.
Controller674114/start458564439, same unit/manifest/sealed binary/configuration.
Read new C native identity once load starts. Continue fresh5B C500Mreads,
D1B, E200M, F1B and all checks/full resets, then comparison chart and visual
review. No extra experiments or builds during canonical campaign.

Remote at23:33:40UTC:3,672,949,540 mixed ops in9588.000135s,383,078/s
cumulative,461,564/srecent, noerrors. Measured run ends23:53:52UTC, thenbounded
reopen/disk checks and hash-verified archive. Host stays on. Combinedmonitor
canonical-5b-v3/poll.py; keep40-50second updates. Competitor tuning question
answered and findings saved: PostgreSQL excessive checkpointing requires
explicit configuration approval before changes; no tune/rerun authorized yet.
CPU shortlist read-only complete, storageheadroom and Rocks15B follow-ups open.

2026-11-08T23:12Z: B 5B LOAD COMPLETE; MEASURED B STARTED.

B loaded exactly 5,000,000,000 records in 1621.7 seconds (27m1.7s), reported
3,083,180 inserts/s. B1B measured workload began about 23:11:52 UTC: 95% reads,
5% updates, Zipfian, 96 clients. Native715170/start458829278, controller674114/
start458564439, sealed config/binary unchanged. Load receipt saved under
canonical-5b-v3/runs/B/load-complete.json. A is PASS; B and later arms remain
open. Continue all requested gates, full NVMe2 reset between arms, final chart.

Remote at 23:12:03 UTC: 3,110,908,238 ops in 8287.00024 seconds, 375,396/s
cumulative, 411,469/s recent, no errors. Measurement ends23:53:52, then bounded
checks and verified archive. Continue combined poll.py with40-50s updates.

User's competitor-performance question was answered with published sources and
local evidence: PostgreSQL's1GiB WAL allowance caused7473 measured checkpoints
at mean1.445s intervals. Concrete tuning concern; benefit of correction remains
unmeasured. Current2.569x ratio is profile-specific, not fully tuned PG ceiling.
No configuration changes authorized by that question or made. See preceding
entry and competitor-performance-context-v1/findings.json. CPU shortlist also
complete read-only. Parent benchmark objective and follow-ups remain open.

2026-11-08T23:05Z: USER ASKED WHETHER COMPETITORS ARE UNDERPERFORMING.

Read-only review of saved PostgreSQL settings/logs found a concrete concern:
max_wal_size=1 GiB, checkpoint_timeout=300s, but 7,473 WAL-triggered checkpoints
and frequent-checkpoint warnings occurred DURING the measured three hours.
Mean start interval 1.445s, median 1.322s. Measurement clock mapping from saved
monotonic/UTC sample has 1-second wall-clock resolution. Evidence saved at
competitor-performance-context-v1/postgres-checkpoint-evidence.json.
PostgreSQL documentation confirms frequent checkpoints increase dirty-page and
full-page WAL traffic; throughput penalty is NOT yet measured. No tuning changes
made. This is a report request, not authorization to alter validated settings.

Our PG result is 19,803.35 business commits/s, including 536,290.05 new orders/min.
Published EDB Postgres 17.2 HammerDB result: 987,472 NOPM on 32 vCPU/256 GB,
1000 warehouses, 64 GB shared_buffers, 1 TB max_wal_size, autovacuum OFF,
synchronous_commit ON. Our custom workload has 1922 warehouses, 96 clients,
12.33 GiB whole-service cap, 1 GiB shared_buffers and autovacuum ON. Units match
after conversion but workload/configuration do not; no numerical expected TPS
or cross-paper Axiom ranking can be inferred. Ratio 2.569x remains the observed
recorded-profile result; do not label it a comparison to fully tuned PostgreSQL.
Prepared server-side functions over local Unix sockets are already used.

Rocks historical canonical and recent mixed profiles use 64 KiB data-block cache,
direct reads, and resident index/filter metadata. Official flash benchmarks use
6 GiB cache and different scale/hardware/db_bench. Preserve profile-specific
labels; no evidence of maximum throughput. No concrete Splinter misconfiguration
established. Full sources and conclusions: competitor-performance-context-v1/
findings.json. PostgreSQL checkpoint sizing is the first concrete tuning item if
user authorizes that work; prepare a bounded config proposal before approval.

Active canonical v3: A PASS, B load 3,581,497,178 / 5B at 23:04:12 UTC,
3.087M inserts/s cumulative, 4.411M recent; PID715170/start458829278. Remote
patched 15B: 2,911,956,000 ops /7817s, 372,516/s cumulative, 451,991/s recent,
no errors. End 23:53:52 UTC then checks/archive. Continue monitoring A-F/chart
and remote; side question does not cancel them. Parent objective remains open.

2026-11-08T22:57Z: B LOAD PAST HALFWAY; REMOTE 15B PAST TWO HOURS.

Canonical v3 A is PASS. B loaded 2,651,923,651 / 5B records in 730 seconds at
22:57:02 UTC (3,632,772/s cumulative, 3,345,340/s recent). B native PID 715170,
start ticks 458829278, identity verified. Controller 674114/start 458564439.
B full physical NVMe2 reset PASS 22:43:18; established binary/config unchanged.
Evidence: canonical-5b-v3/runs/B/half-load-progress.json. Continue load, B1B
operations, checks, then C/D/E/F and chart; no extra experiments inserted.

Remote recovery-v1 has passed two measured hours. Latest 2,715,861,557 operations
in 7387.000136 seconds, 367,654/s cumulative, 485,700/s recent, no errors.
Two-hour progress receipt saved remote-raid15b-recovery-v1/two-hour-progress.json;
not a final result. Measurement ends 23:53:52 UTC, then bounded checks and hash-
verified archive. Combined canonical-5b-v3/poll.py remains the monitor. Keep
40-50 second progress updates. CPU shortlist is complete as read-only analysis;
storage headroom and eventual Rocks15B requests remain open. Parent open.

2026-11-08T22:44Z: CANONICAL A PASS; B STARTED FROM FULLY CLEARED NVMe2.

A completed 5B load in 1601.76 seconds (3,121,570 inserts/s), then 1B measured
operations in 656.949 seconds (1,522,190 ops/s). Peak process RSS 8,213,872 KiB
(7.833 GiB); cleanup 4.50142 seconds. No read/decode/database errors. Reopen
process succeeded in 60.4969 seconds; final disk checks complete. Controller
completed_arms now [A]; final packet canonical-5b-v3/runs/A/summary.json.

B pre-run reset PASS at 22:43:18 UTC: full 3,750,000,000,000-byte physical discard
on NVMe2 serial AWS648C7147E0B6DA632, same 2 TiB logical pool, empty catalog
verified. B is in calibration-before; no configuration or binary changes.
Controller remains 674114/start ticks 458564439, same v3 unit/manifest. Verify
B's new native identity from its packet once load begins. Continue A-F campaign
and final chart without inserting CPU experiments. CPU shortlist saved above.

Remote patched 15B continues: 2,329,388,219 operations / 6567.000135 seconds at
22:43:22 UTC, 354,711/s cumulative, 466,172/s recent, no errors. Measurement ends
23:53:52 UTC followed by bounded checks and verified archive. Continue combined
poll.py and 40-50 second updates. No machine shutdown authorized; parent open.

2026-11-08T22:38Z: CPU/ALLOCATOR SPECIALIZATION SHORTLIST RECORDED.

The user explicitly requested thinking about replacements while current runs
continue. Read-only source analysis and saved 1B E profiles identified:
1. Scan priority_queue pop/push: 5.02% push + 1.07% adjustment leaf samples.
   Candidate: replace-root with one repair and initial heapify, preserving all
   source/key lifetimes, deferred coverage, snapshots, reverse and resume paths.
2. Fresh scan cursor/heap vectors: 6,706 + 2,960 allocator-stack samples out of
   254,266 (3.80%). Reuse separately leased, bounded control storage; existing
   page/tail and point-batch reuse already exists. No unbounded retention.
3. Relational touched-table std::map: compact ID/generation pairs could remove
   tree nodes; this remains structurally motivated and unmeasured.

Full decision/evidence: cpu-specialization-followup/findings.json. These are
historical sample footprints, not promised speedups or current 5B/15B profiles.
Many saved stacks contain unknown frames. Significant allocator cost belongs
to YCSB result decoding; shared harness changes remain out of scope. Compaction
already has a custom merge tournament, but its 64-source bound cannot simply
be imposed on scans. No engine edits, builds, new profiles or benchmark changes.

Local canonical v3 A and remote patched 15B remain active; exact identities and
phase boundaries are retained below and in their status files. Continue combined
canonical-5b-v3/poll.py with 40-50 second updates. Complete A-F/chart and remote
3h/checks/archive. Storage headroom remains next optimization; eventual Rocks
15B request remains pending appropriate placement/budget decision. Parent open.

2026-11-08T22:30Z: CANONICAL A 5B LOAD COMPLETE; MEASURED A STARTED.

Current canonical-5b-v3/runs/A completed exactly5,000,000,000 INSERTs in1601.76s
(26m41.76s),3,121,570/s. A1B measured workload began22:29:16UTC,96clients,
50/50read/updateZipfian. Samecontroller674114/native674532 and sealedbinary/config.
FullAworkload/reopen/calibration gates stillopen; do not markarm/campaignPASSyet.
Evidence runs/A/load-complete.json and load-reference-comparison.json.

User asked ifloadactuallybetter; answered currentcompletedload6.822%faster than
historical same-recordedprofile WALON reference2,922,210/s/1711.04s, saving109.28s.
Historicaldifferentcode/lifecycle caveats retained; not causalproof foronepatch.
User acknowledged positively; no stop/redirection/settingschange. ContinueAthen
B/C/D/E/F, fullrawresetbeforeeachindependentarm, chartafterallPASS. Remotepatched
15Bstillrunning,at22:29:25 1,959,568,720ops/5727.000139s,342,163/s cumulative,
303,340/s recent,noerrors. End23:53:52UTCthenboundedchecks/archive. Combinedmonitor
canonical-5b-v3/poll.py; keep40-50supdates. Storageheadroomoptimization withCPU
specializationlens and eventualRocks15B remainrequested follow-ups. Parentopen.

2026-11-08T22:27Z: USER ASKED ROUTING HIGH-WATER AND LOAD COMPARISON.

Current15B mixed sampled high-waters verified directly on remote22:18:05:
SEGPEAK route22,322,132,629B=20.7891GiB,11.8136b/e excludingfences;
pairedall-in26,076,483,077B=24.2856GiB,13.8006b/e. SEGWORST11.8205b/e,
pairedall-in13.8090b/e,route22,317,290,223B. Accounting removes temporaryduplicate
routes (peak7,249,110;worst17,134,913). Samplerconfigured1000ms,pagemap-scan;
worst-ratiofloor1.5Bentries. These are sampled maxima, not exactcontinuousmaxima.
Completed15Bload SEGPEAK/SEGWORST both10.7133b/e exfences,route18.7079GiB;
all-in11.5847b/e,20.2295GiB. Fullfields storedremote-raid15b-recovery-v1/
routing-high-water-answer.json. Do NOT confuse standaloneCLI src/main.cpp
SEG_TRACE with productionYCSB's existing routing sampler; production DOES emit
axiom-routing-segpeak-live/segworst-live. No new instrumentation enabled.

User asked whether current5Bload worsened; then acknowledged explanation.
Savedfast4.32402M/s5BA reference is pipeline-4x-rssmatch-a-v37/a5b under
/mnt/nvme1/axiom-pressure-service.20261020: WALOFF,2,550,136,832Bpipeline,
rollingbottomON, differentprofile. CurrentWALON,637,534,208Bpipeline,
rollingbottomOFF, establishedprofilepreserved. Prior same-recordedprofile
/ycsb-durability-final/a5b completed5Bload1711.04s=2,922,210/s; laterworkload
wasstopped, so do NOTlabelwholeoldcampaignPASS. Effectiveconfig,environment,
workloadpropertiesSHA matchcurrent. Only newexpectedconfigguard andpaths,
equivalent0.5vs.5 inargv differ. Historicalcodeandrawresetlifecycle differ,
so not a controlledattributionofanysinglecodechange.

Milestonesinterpolatedfrom10slogs: old1B291.89s/2B605.32s/3B879.29s/4B1359.88s;
current1B257.14s/2B565.58s/3B849.64s/4B1261.46s. Currentahead atsamecounts,
fullcomparisonawaitsloadcompletion. Evidencecanonical-5b-v3/
load-reference-comparison.json. No rerun/profile/configchange inserted.

At22:26:55 canonicalAloaded4,495,364,617/5B in1460s=3.079M/s, recent1.551M/s;
native674532/controller674114 unchanged. Remote15B1,927,152,860ops/5577.000218s=
345,554/s cumulative,206,965/s recent, noerrors. Continuecombinedpoll.py,
40-50s updates, actual Aloadcompletion/workload+all6arms/chart; remote3hends
23:53:52UTC thenfinalchecks/archive. Nextstorageheadroom/CPUcriterion and eventual
Rocks15B preserved. Parentopen, no machinepoweraction authorized.

2026-11-08T22:15Z: CANONICAL A LOAD PASSED HALFWAY; COMBINED MONITOR READY.

Active canonicalv3 controller674114/startticks458564439; armA native674532,
startticks458575608, identity verified. RawresetPASS22:01:01: all3.75TB discarded,
emptycatalogverified, same2TiBpool. DiskcheckPASS; loadstarted22:02:34UTC.
At22:14:34,2,590,872,864inserts/710s=3,649,117/s, recent3,744,035/s,
RSS4,140,692KiB. No engine errors. Half-loadsnapshot runs/A/half-load-progress.json.
Read-only combined monitor NOW:
python3 /mnt/nvme1/axiom-production-continuation-20261104/canonical-5b-v3/poll.py
It reads existing logs and process identities; writes only monitor-latest/history
outside the sealed bundle. Reports localphase/count/rates/RSS and remoteprogress.
F heartbeat counter is enginecalls, explicitlylabeled; don'tpresent aslogicalops.

Remote recoveryv1 native904768/controller901840 stillRUNNING,1,763,433,942ops/
4837.000316s=364,572/s cumulative,171,163/s recent atsamepoll. No errors. Current
slowerinterval remains part of requested3hmeasurement; no tuning/profiling/restart.
End23:53:52UTC plusboundedreopen/calibration/verifiedarchive. Continue40-50supdates.
PGv2 completePASS+archive+populationcomparison, priorentrycontainsdetails.
Next work remains storageheadroom, CPU-specializationlens, eventualRocks15B;
keep activecanonicalA-F/chart andremote campaignorder. Parentnotcomplete.

2026-11-08T22:01Z: POSTGRES V2 PASS; CANONICAL A-F V3 ACTIVE.

PGv2 completed3h measurement:213,878,168commits/10800.101080223s=
19,803.34872899/s,1,351,054expected conflicts. Updated/reconnected/server-restarted
validation allPASS, finaldiskcheckPASS, serviceinactive/exit0. Cap13,241,659,392B
matched earlier Axiom whole-service peak; Axiom uncapped. Axiom50,879.453119/s,
ratio2.5692348206. PGv2 vs6GiBv1 rate1.03390349. No universal/equally-capped claim.
Comparison: postgres-transaction-3h-v2/comparison.json. Verified evidence archive
postgres-transaction-3h-v2-final-evidence.tar.gz,118,821,348B,138verifiedfiles,
SHA6fab574cc17c5cf962e0b97188f99b1b1739055601c96c7b713611344c8cb032.

User asked final rows: derived from committed totals including warmup.
Axiom4,324,244,512base rows;4,644,821,819rows+logicalsecondaryindexentries.
PGv2 2,251,542,727base rows;2,411,045,902rows+logicalsecondaryindexentries.
Both initially941,901,142base rows/999,561,142entries. Formula base+12*orders+
payments-deliveries; logicalsecondaryindex adds initial57,660,000+neworders.
Saved postgres-transaction-3h-v2/final-population-comparison.json outside sealed
finalarchive; no fullscan or DB mutation to answer. These are not PGphysical
index-tuple counts; no double-counting physical row versions or primary indexes.

Canonicalv2 controller667311 failed21:57:47 while preparingchartdependencies:
python3.14-venv/ensurepip missing. BEFORE rawreset/native execution; noarmsstarted.
Oldevidence preserved. Installed only python3.14-venv,pip/setuptools wheels;
0upgrades. No machine action/restart. Created newcanonical-5b-v3 bundle, scripts/
binary/settings identical; onlyartifactpaths/unit/namespace identities rebound.
Sixcounts/order/configuration comparison passed. Preinstalled matplotlib in v3
isolatedplottingenv; Agg import+renderPASS beforelaunch. Noenginebuild.

ACTIVE canonicalunitaxiom-ycsb-eval-static-canonical-5b-v3-20261108.service;
controller674114/startticks458564439,invocation23f59bdeae9c4cbab63bde2215b3ed94,
started22:00:42Z,sameboot76719836-41fb-42f6-85ec-126b4e77e315.
Manifest4511350c3a083469b4a3a16f3e304ae9bf6b5db7fca4b08a0e6d1e49f53f1d44.
Limits unchanged: NOFILE1048576,TasksMax283993,memory/swap/runtimeinfinity.
Root/mnt/nvme1/axiom-production-continuation-20261104/canonical-5b-v3.
At22:00:53 phasepre-run-reset armA, fullphysicalNVMe2clear inprogress;
previouslocalAxiomtransactionevidence archivedfirst. OrderA/B/C/D/E/F fresh5B,
ops1B/1B/500M/1B/200M/1B unchanged, sealedoriginalbinary9e117793... unchanged.
No old stop request appliesv3. Need monitoractual load/run+all6PASS, thenchart.

Remotepatched15B stillRUNNING22:00:53:1,519,530,416ops/4017.000147s=
378,275/s cumulative,432,755/s recent; noerrors. First-hourprogress retained in
remote-raid15b-recovery-v1/one-hour-mixed-progress.json. Measureend23:53:52UTC,
thenboundedreopen/calibration/archive. Parentopen. Continue40-50supdates.
Nextoptimization: storage-headroom-v1; consider specializedimplementations per
cpu-specialization-followup. EventualRocks15B remainsrequested, no launch/budget
orstorage deviation silentlyauthorized. No machine shutdown everauthorized.

2026-11-08T21:54Z: USER REQUESTS SPECIALIZATION AS AN OPTIMIZATION LENS.

Consider custom implementations when general-purpose standard-library contracts
or layouts cause measured CPU cost: allocation/pointer chasing, strings, copies,
search/merge/encoding and repeated per-record bookkeeping. Recorded in
cpu-specialization-followup/request.json under the production artifact root,
linked from storage-headroom-v1/decision.json. Apply to next headroom investigation
and subsequent CPU work; no blanket rewrite, unmeasured performance claim, or
configuration change. Representative end-to-end improvement and unchanged
correctness/recovery/read concurrency/TRLMap memory bounds remain required.
The blog/implementer-agent reference does not explicitly request subagents.
Current remote15B, localPG->canonicalA-F/chart order remains unchanged; monitoring
continues with40-50s updates. At21:52:50 remote1,292,815,094ops/3537.002190s,
365,512/s cumulative,484,931/s recent, no errors. PG211,289,998commits,
19,823.96/s cumulative, noerrors/OOM; measuredend~21:55UTC.

2026-11-08T21:51Z: NEXT OPTIMIZATION OBJECTIVE IS LOWER STORAGE HEADROOM.

User: next investigate/reduce the apparent ~2x capacity requirement at large
scale. Request and decision record: storage-headroom-v1/decision.json under
/mnt/nvme1/axiom-production-continuation-20261104. Preserve current running and
queued campaigns, including canonical A-F/chart; no new optimization benchmark
inserted ahead. Eventual Rocks15B remains requested separately.

Next evidence-driven action: attribute peak allocated bytes to live data,
retained compaction inputs, unpublished output, scratch, reader pins, failed work
and allocation overhead, then reduce avoidable overlap with recovery/read lifetime
invariants and TRLMap steady/transient memory bounds intact. No allocator, workers,
cache, FPR, compaction geometry or storage configuration changes authorized.
Acceptance requires representative reduction in peak/required free space with
correctness/recovery and throughput/RSS/cleanup checks; do not declare completion
from a label, a rejected experiment, or a lower peak that merely moves the cost.

Saved15B load allocated2,386,212,945,920B, peak2,742,728,785,920B. Recovery summary
allocated2,395,942,682,624B, peak4,587,898,535,936B. Small source check established
Volume high-water starts at0 and Load/SetUsed counts recovered named extents;
therefore recovery peak includes preexisting files and is not a persisted historic
peak. This does not yet identify which files explain excess or prove2x minimum.
No extra benchmark or profiler started. Keep40-50s progress updates and monitor
PG finalmeasurement/checks (~21:55UTC), automatic canonical handoff, and remote
patched15B measurement (ends23:53:52UTC) with finalchecks/archive.

2026-11-08T21:39Z: HANDLE FIX COMMITTED TO MAIN; ROCKS15B FOLLOW-UP RECORDED.

User explicitly requested commit. Commit 76e04f10afebe5b6a3a32ed7ea1daf0bf83c3678
is now on main (/home/ubuntu/axiom-cpp) and the working branch. Exactly three files:
src/storage_io.cpp, tests/test_storage_handles.cpp, CMakeLists.txt. Targeted remote
tests passed; full 3h mixed qualification still active. No push performed; no Git
remote URL inspected. Receipt: raw-handle-capacity-v1/main-commit.json.

Latest user question: RAM after the completed 15B load. Last load-process sample
at 19:55:44.161007UTC (during cleanup) had RSS22,061,032KiB=21.0390GiB,
VmHWM22,319,556KiB=21.2856GiB, zero swap. This is process-wide memory, not just
TRLMap routing. Evidence: remote-raid15b-v4/load-memory-answer.json and original
live-evidence/load-15b-resources.jsonl. Do not substitute virtual address size.

User requested eventual several-hour RocksDB mixed testing at 15B. Recorded in
rocks-mixed-15b-followup/request.json under the production artifact root. Proposed
3h M0 measurement, same qualified Rocks5B allocator/workers/settings. Not launched
or scheduled. Preserve current remote Axiom and local PG -> canonical A-F order.
Placement/capacity and workload budget need concrete planning after these runs;
remote RAID filesystem would require explicit storage deviation approval. Existing
remote workload deadline01:48:48.134584UTCNov9 remains unchanged; no machine stop.

Recovery evidence: patched binary reopened existing15B after real EMFILE failure,
all10k sampled reads passed and mixed traffic resumed. Failed process attempted
cleanup, so this establishes unclean-error recovery, not forced-crash/power-loss
or proof of every acknowledged update. No explicit WAL replay count was found.

At21:38:52, remote controller901840/native904768:939,584,714logicalops/2696.000144s,
348,511/s cumulative,426,729/s recent, no errors; measurement ends23:53:52UTC.
PGv2:196,056,845commits/9821.138270s,19,962.74/s cumulative; no errors/OOM.
Canonical5Bv2 controller667311 verified WAITING at21:39:07, no completed arms.
Keep polling and reporting every40-50s, complete PG checks/archive and automatic
canonical handoff, remote3h/checks/archive, then canonicalA-F/chart. Parent open.

2026-11-08T21:24Z: PATCHED REMOTE PASSES PRIOR FAILURE TIME; MIXED TRAFFIC IMPROVES.

Recovery run controller901840/native904768 remains RUNNING with no errors.
527,531,324 logical ops/1806.000137s=292,099/s; recent487,510/s. Past both the
prior failed run's383.9M operation count and1776-second last progress. This is
still provisional, not a full3h PASS. The measurement ends23:53:52.179507UTC.
Last few intervals ran418k,486k,497k,490k,509k,488k/s; whole-run mean includes
the earlier slower interval. CurrentRSS21,154,440KiB. No changes during measurement.

User asked load rate: completed15B load3,829,720inserts/s,3916.73s plus10.6991s
cleanup, PASS. Asked Rocks5B mixed: confirmed savedsummary340,088.029ops/s over
7200.003508s,2,448,635,002ops,peakRSS10,920,640KiB,96clients,M0,PASS.

User asked why current remote looked slow. Read-only telemetry at21:16:58 showed
scans10% of logicalops but73.73% of summed client operation time; mean scan2.786ms,
read161.88us,update5.58us,RMW166.20us. Mean scan length50.493rows. Earlier5B Axiom
sample1326s showed mean scan1.489ms/read220.01us; different scale,DB age/storage;
not an isolated matched causal comparison. Live10s CPU26.76/32cores; hostidle2.96%,
iowait12.20%; MD3.306GiB/sread,1.272GiB/swrite,557kreadIOPS. Active compaction.
Later compaction read/write counters dropped to0 in successive existing samples
while rate increased to~486-509k/s. Evidence supports compaction interference;
does not isolate extra scan I/O vs merge CPU or establish a permanent steady rate.
Saved remote results/observations/slowdown-observation-2116.json and
compaction-rate-transition-2121.json (included in final archive), local first
observation and30min snapshot. Do not restart profiling/tuning experiments ahead
of current requested runs. Latest side questions do not cancel monitoring.

PGv2 at21:24:178,599,374commits/8929.955629s=20,000.03/s; noerrors/OOM. Expected
measurementend~21:55UTC. Canonical5Bv2 still queued with original sealed binary;
no change to counts/order/configuration. Complete PG checks/archive/comparison,
then canonical A-F + chart automatically; monitor both. Parent not complete.

2026-11-08T20:54Z: PATCHED 15B THREE-HOUR MEASUREMENT ACTIVE.

Remote recovery-reopen PASS: all10,000 reads,197.303976s, zero read failures.
Final allocated2,395,942,682,624B; recovery reclaimed failed compaction storage,
peak allocated4,587,898,535,936B. This is recovery from the failed v4 lifecycle.
Tail calibration passed; patched mixed native opened the preserved fixed15B DB.
run_epoch1794171232179507: measurement20:53:52.179507Z ->23:53:52.179507Z.
First26s:10,035,805logicalops,385,990/s; provisional and not comparable to an
entire previous run. New measurement excludes the failed old29.6-minute sample.
Controller901840 and its limits/identities unchanged; then final bounded reopen,
tail calibration, archive and collection. Keep monitoring; do not call fix fully
representative-validated until this campaign succeeds. Local PG at20:54:27 had
143,519,526commits/7154.587806s=20,059.79/s, no errors/OOM. Canonicalv2 stillWAITING.

2026-11-08T20:46Z: HANDLE CEILING FIX QUALIFIED; REMOTE RECOVERY RUN ACTIVE.

Confirmed the exact 65,536-handle failure in a 64MiB fixture on the idle remote.
Old code fails the new >65,536-handle regression; candidate passes 131,073 live
handles, concurrent growth/read, ordinary open/sync, dup offsets, unlink pins,
slot reuse and invalid descriptors. Existing storage_pool and storage_append_sync
also PASS, including reopen/crash-publication coverage. Same g++15.2/O3 build;
verified only storage_io.cpp.o differs in the qualified core archive.
Patch: src/storage_io.cpp keeps the old inline first block and lazily adds stable
blocks when full, bounded by representable virtual descriptor IDs. Lookup/close
remain lock-free; namespace/storage format, TRLMap and engine settings unchanged.
Added tests/test_storage_handles.cpp and CMake test. No commits yet. No local
build or fixture run during PostgreSQL. Artifacts: raw-handle-capacity-v1.
Candidate core b9a7954336c55efa086e15030aa936d155f9bd0e2f6a8d8d928ece2fd398c32f;
native ad15681e2d2978227a6c7373f0661000005f9ec9f9013915610a6c4dd8ad0d15.

Replacement remote root /home/ubuntu/axiom-production-raid15b-recovery-v1-20261108;
unit axiom-ycsb-eval-static-production-raid15b-recovery-v1-20261108.service;
controller 901840/startticks12828347, invocation9e92b3ddcda242128cd7804a4ca466f0,
started20:45:39.176222Z, same boot f45bbe5a-3592-468b-b813-279ec2654660.
Manifest SHA657ab52cd72938b92f9160b10bc8ae7ef069d568fde08887df90712f90915e2c.
This recovers the SAME v4 database lifecycle and namespace; NO reset/reload.
Controller pins prior failure/archive, exact RAID UUID/members, same command,
environment/resources and effective configuration before opening storage.
Sequence: bounded recovery reopen10k reads -> tail-only calibration -> fresh
10800s fixed15B M0 measurement -> bounded final reopen -> tail calibration ->
archive. Original workload deadline01:48:48.134584UTCNov9 remains unchanged.
Old v4 measurement remains FAILED, not combined with the new measurement.
Do not claim recovery or performance PASS until this run establishes it.

Local root remote-raid15b-recovery-v1 has launch/monitor; collector unit
axiom-production-evidence-raid15b-recovery-v1-20261108.service is armed through
02:48:48UTCNov9. Parent PG poll now reads the recovery monitor (old v4 evidence
is preserved). Machines stay on; no machine power action ever authorized.
PGv2 at20:45:55:133,336,278commits/6643.480140s=20,070.25/s, no errors/OOM.
Canonical5Bv2 still waits behind PG with its original sealed qualified binary;
no A-F execution or reset yet. Do not change that queue while validating the fix.
Next: monitor recovery and PG, then full15B measurement and PG->canonical handoff.
Parent objectives remain open; maintain40-50s updates, no>60s gaps.

2026-11-08T20:35Z: REMOTE 15B MIXED RUN FAILED WITH EMFILE; DATABASE PRESERVED.

Remote v4 native 883819 exited 1 at 20:30:55Z; controller 740921 is failed and
inactive. Last progress: 383,930,577 logical operations / 1776.000256 seconds,
216,177 ops/s. This is an incomplete FAILED measurement, not a three-hour PASS.
Load 15B and bounded load-reopen passed before this failure. First terminal
symptom: WAL-sync prepare EMFILE, then terminal storage failure. Current source
and shipped binary both have a fixed 65,536-slot virtual descriptor table in
src/storage_io.cpp; shipped symbol size 0x80000. OS LimitNOFILE was 524288;
last recorded native FDSize was 128. Internal table exhaustion is the leading
cause; small reproduction is being prepared on the now-idle remote machine.
No engine patch, configuration change, database reset or replacement run yet.

Collector finished COLLECTED_HOST_RETAINED / FAILED at 20:31:37Z. Local archive
remote-raid15b-v4/production-evidence.tar.gz is 80,894,105 bytes, verified SHA256
151fc076a2682168dee383ade75f295b7d8ea792de66d2e72c57fd6a555076d2.
Raw /dev/md0 database is preserved, permissions root:disk 0660. Host stays on.
Small fixture sources and receipts: raw-handle-capacity-v1; remote counterpart
/home/ubuntu/axiom-raw-handle-capacity-v1. Remote initially lacked a compiler;
installing the same g++15.2.0-16ubuntu1 version as local. No local build during PG.

PGv2 remains healthy: at 20:35Z, 120,330,826 measured commits / 5989.348115s,
20,090.8/s, no OOM events/kills or errors. Canonical5Bv2 remains WAITING behind
PGv2; do not interrupt or change its sealed configuration. Next: reproduce the
internal handle exhaustion and choose the smallest correction, while continuing
40-50 second PG progress updates. Parent objectives remain open: remote three-hour
15B mixed run, PG final comparison, canonical fresh5B A-F and chart.

2026-11-08T20:02Z: REMOTE THREE-HOUR MIXED MEASUREMENT AT15B NOW ACTIVE.

Load-reopen passedall10000READs in161.082935s; noerrors. Mixednative thenopened
same15Bdataset; recorded run_epoch1794168072686992. Measurementstart
2026-11-08T20:01:12.686992+00:00, expectedend2026-11-08T23:01:12.686992+00:00,
thenboundedfinalreopen,taildiskcalibration,archivecopy/hashverify. Fixed15B,
M0 50%read/30%update/10%scan/10%clientreadthenupdate,zeroINSERT. Firstsample
7057902logicalops/26.000262s~271455/s; provisional. No comparator conclusions.
Mixedrunsunderunchangedremotev4controller740921; unit
axiom-ycsb-eval-static-production-raid15b-v4-20261108.service. Getcurrentnative
identityfromresults/status.json; oldloadnative741795 andverification882336 exited.
Schedulepreservedremote-raid15b-v4/mixed-15b-schedule.json. Localmonitor derives
ops_s fromtimedlogicalcount/elapsed, since nativeprogressdoesnotcontainthatfield;
reporting-onlychange, noengine/runtimeconfigurationchange.

PGv2 at20:01:43:80884111commits/3990.936849s=20266.948/s, noerrors/OOMkills.
Localcanonical5Bv2 queue667311 stillWAITING untilPGv2 PASS/exit/archive; then
allfresh5B A–F andchart automatically. Keep40–50supdates/no>60sgaps whilemonitoring;
latestuserexplicitlysaidcontinue monitoring. Parent remainsopen.

2026-11-08T19:57Z: REMOTE FRESH15B LOAD PASS; REOPEN CHECK ACTIVE.

Remote RAID15Bv4 remains under controller740921/startticks12127243,
invocationcecbcd75fbfa43d18697d144815eaa76, unchanged7hworkload-only deadline
01:48:48UTCNov9. Exact15B successfulINSERTs, nativeexit0 and effectiveconfig
validated. Load3916.73s=3829720inserts/s; cleanup10.6991s; nativewhole3927.738s.
Allocated2386212945920B, peak2742728785920B, rawpool6597069766656B;68824files.
Local verified keyspace proofremote-raid15b-v4/load-15b-pass.json; source log SHA
9eb096af3cfd388b2a70bed57de3d4f29e2dacf99131492fe3ece2fa5e8e12d4.
Bounded load-reopen phase started~19:55:48, newnative882336/startticks12530225;
at19:56:32 stillRUNNING. Three-hour M0 measurement has NOT started yet.
User explicitlyaskedcontinue monitoring; maintain40–50supdates, max60s.
Observedload dips near9.6B,11.94B,14.34B recovered to4–5M/s; sampledarray
I/O duringdips~2.8–3.0GiB/sreads+3.2–3.4GiB/swrites withactivecompaction.
Noenginechanges/configchanges/extraexperiments. Read-only localremote monitor
now reads last2MiB fornativeheartbeat because dense traces sometimes displaced
it from the controller's262KiBtail; this changed only reporting, notbenchmark.

PGv2 at19:56:32:74827920measuredcommits/3679.871s=20334.386/s, noerrors/OOMkills;
expectedmeasurementend21:55:11UTC plusfinalchecks. Canonical5Bv2 controller667311
stillWAITING behindexactPGv2; noA–F armstarted. Preserve automaticsequential
A/B/C/D/E/F fresh5B, counts1B/1B/500M/1B/200M/1B, fullNVMe2resetbetweenarms,
thencharts. Parentremainsopen: remote3h15Bmixed+finalcheck/archive,
PG3hcomparison/archive, localA–F+chart. No machinepoweractioneverauthorized.

2026-11-08T19:00Z: CANONICAL QUEUE REPLACEMENT; ACTIVE BENCHMARKS CONTINUE.

Active canonical queue is now canonical-5b-v2, not v1. A read-only check of the
completed PostgreSQLv1 service showed systemd clears InvocationID after successful
exit. Corrected the successor guard to require live PID/invocation while active,
and sealed predecessor launch+boot+controllerPID/startticks plus PASS/inactive/
MainPID0/exit0 after completion. V1 was stillWAITING, noDB/reset/benchmark started;
exactguard stoppedonly667091 using canonical-5b-v1/replacement-request.json.
NoPostgreSQL orremote process interruption. Allsixrequestedcounts/configs remain.
Replacementunitaxiom-ycsb-eval-static-canonical-5b-v2-20261108.service,
controller667311/startticks457477632,invocation6180690c52d2443eb7ecf260f66fde57,
started18:59:34Z. WAITING on unchangedPGv2, then automaticarchive/A–F/chart.
Bundle/results/chart root/mnt/nvme1/axiom-production-continuation-20261104/canonical-5b-v2.
V1trackedstop appliesonlytheoldidlequeue; no stopauthorization forv2.

PGv2 measuredphase started~18:55:11UTC, expectedend21:55:11plusfinalchecks.
At18:59:34:5580040commits/262.174s=21283.75/s,cumulative,noerrors/OOMkills.
Remote15Bv4native741795/startticks12136456 active;2519784684loadinserts/550s
=4581426.7/s atsamepoll. Controller740921/invocationcecbcd75fbfa43d18697d144815eaa76
unchanged. Continuepollingpostgres-transaction-3h-v2/poll.py,checknewcanonicalv2
status,completeallthreecampaigns andreviewexportedcharts. Parentnotcomplete.

2026-11-08T18:53Z: REMOTE RAID15B LOADING; LOCAL CANONICAL5B A–F QUEUED.

Latest user requested local canonical5B A–F with prior operation counts for an
Axiom/RocksDB/SplinterDB chart. Implemented tracked serialized successor under
/mnt/nvme1/axiom-production-continuation-20261104/canonical-5b-v1. Unit
axiom-ycsb-eval-static-canonical-5b-v1-20261108.service, controller667091,
startticks457435519; launch.json pins invocation/boot. WAITING for exact PGv2
controller664747/invocation80afd9b52b0a41ddafdc1de39d330a6f to PASS and exit0.
It finalizes/archive-verifies PG, acquires established local benchmark lock,
preserves completed Axiom transaction evidence, then fresh5B each A/B/C/D/E/F.
Counts A/B/D/F1B,C500M,E200M. Same current binary9e117793.../engine7c577beb...
and environment as qualified remote production; raw localNVMe2/2TiB,608MiB
pipeline,64KiBcache floor,FPR.05,WAL5ms,16load/96run,glibc16arenas preserved.
Entire physicalNVMe2 discard before every arm; logs/results elsewhere; bounded
10000-read reopen, before/after calibration in tail outside pool. No blanket
sanitizers/rebuilds/full scans. Only after last arm creates charts PNG/SVG/PDF
and CSV in canonical-5b-v1/charts. Historical complete 12 competitor packets
preserved under bundle/comparators. All5B andsamecounts/96clients; Splinter20
loadclients/6GiBunifiedcache vsAxiom/Rocks16. Distinct storage/durability settings
remain explicit. Qualification rejects resource drift,count/order changes and
bad native accounting/errors. Do not run another heavy local task ahead of it.

PostgreSQL v2 load PASS999561142entries/2021.717026s=494411.992entries/s.
Warmup started about18:45:11; 600s warmup then10800s measurement. At18:52:33
warmup442.089s,8471569commits,19162.6/s; noerrors/OOMkills. Explicit cap unchanged
13241659392B. Full load/schedule receipts saved results/load-complete.json and
measurement-schedule.json. Finalizer will be invoked by canonical successor.

Old remote5B controller206512 was guarded-stopped18:41 at29771682138mixedops,
453214.8/s. Intentional USER_REDIRECTED interruption, not full timedstagePASS.
113667237-byte oldarchive copied and SHAverified
 e132e40a4d5eed4eedf51b617e0f67864ffa83694b2933120c192ccdc56c374e
under remote-raid15b-v1/previous-5b-evidence.tar.gz before storage destruction.
Both3.75TBNVMes fully discarded. RAID0/dev/md0 created,physical7499729076224B,
512KiBstripe,UUID2690a67a:47036ad6:1a8e181d:d077f445;raw6TiBpool formattedempty.
V1 failed before native load because fio missing; installed fio3.41. V2 failed
calibration report; V3 retainedrawJSON isolated non-root cache-invalidation
warning precedingJSON. V4 runs samefio shapes withsudo (requiredblockflush)
and stores rawJSON/stderr, resolving setup. All v1–v3 have zero native records;
V4 verified same emptycatalog and archived reset proof before continuing initial
lifecycle. Noengine/settings changes or machine power actions.

ACTIVE remote root/home/ubuntu/axiom-production-raid15b-v4-20261108;
unitaxiom-ycsb-eval-static-production-raid15b-v4-20261108.service;
controller740921/ticks12127243,invocationcecbcd75fbfa43d18697d144815eaa76,
started18:48:48.134584Z. Oldstopbinding NEVER applies to this replacement.
At18:52:33 fresh15B load642802100inserts/130s=4944631.5/s,recent4687874/s.
New7h workloadcap until01:48:48UTC Nov9 only; neverhostshutdown. Full10800sM0
followsload+boundedreopen. Localcollector unitaxiom-production-evidence-raid15b-v4-20261108.service
armed with8hcollectiondeadline; finalarchivecopy/hashack,hostretained.
Olderfailedsetupcollectors preservearchives separately.

Continue40–50supdates with postgres-transaction-3h-v2/poll.py (now routed tov4)
and check canonical-5b-v1/status.json. Parent tasks remain open through full
PostgreSQLcomparison,remote15Bmixedcompletion andalllocalA–F+chart.

2026-11-08T18:41Z: REMOTE 15B RAID0 AUTHORIZED; LOCAL CANONICAL A–F RERUN ADDED.

Latest user authorized remote RAID0/15B after feasibility discussion, superseding
18:24 pending authorization and earlier 8B proposal. Prepared remote-raid15b-v1
under /mnt/nvme1/axiom-production-continuation-20261104: two identity-checked
3.75TB scratch NVMes, 6TiB raw MD pool, fresh15B then10800s M0. Other engine
settings unchanged. Seven-hour workload limit; never any host power action.
New run is distinct storage configuration. Preserve and locally hash-verify old
5B archive before full physical discard. Exact old run stop binding recorded
18:33:46Z in remote-raid15b-v1/authorization.json: controller206512, unit
axiom-ycsb-eval-static-production-mixed-v1-20261108.service, ticks5501725,
invocatione72697466d704d55b81a96de33972729. No stop/reset yet at this checkpoint.

User additionally requested canonical local5B YCSB A–F with historical operation
counts: A/B/D/F1B, C500M, E200M, each fresh5B. Queue behind active PostgreSQL v2;
serialize all heavy local work under /mnt/nvme1/.axiom-benchmark.lock. Fully reset
rawNVMe2 between arms, preserve artifacts onNVMe1. Keep current validated engine
configuration. Prepare chart against saved Rocks/Splinter with durability and
workload provenance; do not silently make incompatible historical data matched.
No other local heavy experiment or build ahead of requested A–F.

PostgreSQL v2 remains RUNNING, controller664747/native665003, same invocation
80afd9b52b0a41ddafdc1de39d330a6f, cap13241659392B. At18:40:27 load891169396
entries /1770.047s,503472/s cumulative,417396/s recent,noerrors/OOMkills.
Finishload,warmup,3hmeasure,validation,finalize.py. Oldremote5B stillRUNNING
at29738407111mixedops,453191/s; replace only through the bound guard.
Next: transport sealed15B bundle, guarded oldstop/archiveverify, RAIDlaunch;
prepare tracked canonical localqueue and continue monitoring both.

2026-11-08T18:24Z: REMOTE RAID0 FEASIBILITY ANSWERED; NO STORAGE CHANGE AUTHORIZED YET.

User asked whether the remote two NVMes could be combined as striped RAID0.
Read-only checks confirmed both /dev/nvme1n1 (AWS12824C91589404083) and
/dev/nvme2n1 (AWSA6DB90CDF490F1E86) are 3,750,000,000,000 bytes. NVMe1 has no
partitions, mounts, detected filesystem signature, holders or open users;
NVMe2 remains owned by the active Axiom 5B run. mdadm is installed; no existing
MD arrays. Logs/artifacts reside on the separate EBS root /dev/nvme0n1p1.
A raw RAID0 block device would offer approximately 7.5 TB before metadata.
A proposed 6 TiB raw Axiom pool would pass the existing conservative 10B space
estimate of 3.768 TB. Core raw I/O accepts generic block devices; benchmark
lifecycle guards still require an explicit member-aware update and qualification
before RAID execution. Preserve other engine settings and label it as a new
storage configuration, not directly equivalent to prior single-device results.
Creation would replace the existing aged 5B database and require a fresh load;
logs must be preserved. RAID0 has no redundancy. No device, pool, run, timer or
configuration was changed. This feasibility question alone is not approval to
create the array. Original 19:50:03 UTC campaign deadline remains unextended.
Details: remote-raid0-feasibility-20261108.json. Earlier 8B objective still open.

Local PostgreSQL v2 continues under the authorized 13,241,659,392-byte cap.
Native 665003/start ticks 457185833; PostgreSQL server 664992/start ticks
457185822. Runtime PostgreSQL 18.6 settings/durability/cgroup verified PASS in
postgres-transaction-3h-v2/runtime-validation.json. At 18:24:21 UTC load progress
478,561,036 entries / 800.0224s = 598,185 entries/s, worker commits may remain
pending. Same controller 664747/invocation 80afd9b52b0a41ddafdc1de39d330a6f.
No errors/OOM kills. Remote at same poll 29,299,466,438 mixed operations,
453,201.336/s cumulative, 478,229/s recent, fixed 5B records and no errors.
Continue both with v2/poll.py and 40–50-second updates. Finish PostgreSQL load,
warmup, three measured hours, verification and v2/finalize.py; monitor remote
through completion unless the user explicitly authorizes a replacement plan.

2026-11-08T18:10Z: USER-AUTHORIZED POSTGRESQL RERUN AT AXIOM PEAK MEMORY CAP LAUNCHED.

Latest user direction: "ok so then we should run postgres with that cap too".
This explicitly authorizes changing only PostgreSQL whole-service memory.max
from 6,442,450,944 to 13,241,659,392 bytes (12.332256317 GiB), exactly matching
the completed Axiom three-hour lifecycle cgroup peak. Axiom process peak was
12.043 GiB and average measurement service memory 6.393 GiB; whole-service peak
is the cap basis. No other allocator/buffer/worker/durability/storage/mix settings
change. This authorization does not approve remote pool resizing or an 8B reset.

New artifact: /mnt/nvme1/axiom-production-continuation-20261104/postgres-transaction-3h-v2
Unit: axiom-ycsb-eval-postgres-production-3h-v2-20261108.service
Launched 18:09:23.809754 UTC; controller 664747 / start ticks 457176539;
invocation 80afd9b52b0a41ddafdc1de39d330a6f; local boot
76719836-41fb-42f6-85ec-126b4e77e315. RuntimeMaxSec 21600 limits the workload
service only; no host power/shutdown action. Exact cgroup cap verified before
DB creation: memory.max 13241659392, memory.high max, memory.swap.max 0.
At 18:09:34 it was in calibration-before; native load follows automatically.

Same qualified binary SHA256
5eca6939f81159d8083135d0ab80ba24e5555b1ff6f3de993007c436f54b6658;
no rebuild or repeated correctness/sanitizer run. Prior passed fixture receipt
and binary hashes were verified and reused. Fresh native --check-config PASS;
normalizing only run paths/unit and the authorized cap exactly reproduces v1.
Configuration diff recorded in configuration-diff.json; plan/source/dependencies
sealed. Fresh initial 999,561,142 table/index entries; 16 loaders, 96 clients,
600s warmup, full 10800s measured five-business-operation mix. PostgreSQL keeps
1 GiB shared buffers, 128 MiB maintenance workspace, native workers and durable
commits. Independent new database is required to match the initial population.

Completed v1 PostgreSQL database payload was retired under standing database-only
cleanup authorization, with exact inactive unit, no benchmark processes,
NVMe1 identity, verified evidence archive and matching logical file inventory.
1,832 files / 599,507,521,536 currently allocated bytes removed; file count and
logical bytes match final evidence (allocated blocks had declined since finish,
both measurements recorded without attributing a cause). Logs, profiles and
extra native config metadata retained; raw NVMe2 untouched. Receipt:
postgres-transaction-3h-v1-database-retirement.json. Free NVMe1 subsequently 1.70 TB.

Next: use postgres-transaction-3h-v2/poll.py every 40–50 seconds and report both
local/remote progress. Finish load, warmup, full three hours, bounded validation,
reconnect, actual PostgreSQL server restart, verification and final disk check.
Then execute v2/finalize.py after PASS/inactive exit 0. It is prepared (syntax
checked) to compare v2 against Axiom and the archived 6 GiB PostgreSQL result,
and archive/hash-verify evidence. Axiom remains an uncapped reference whose
observed peak matches this allowance, not a second identically capped run.

Remote same 5B mixed run remains active: at 18:09:34, 28,900,219,054 operations /
63770.000808 seconds = 453,194.585/s, recent 452,977/s, no errors. Original
19:50:03 UTC workload deadline and evidence collector unchanged. Pending 8B
storage decision remains unapproved; do not silently change it. Parent objective
remains open. Do not stop at launch or insert another optimization/rerun campaign.

2026-11-08T18:05Z: POSTGRESQL THREE-HOUR COMPARISON COMPLETE, ARCHIVED AND VERIFIED.

User asked "How goes it"; this is a status request, not approval for the pending
remote 8B storage configuration change. Both running-job statuses were checked.
PostgreSQL finished PASS at 12:58:01 UTC; exact tracked service inactive, PID 0,
exit status 0. Full measurement: 206,864,710 successful commits / 10800.09993565
seconds = 19,153.962577 commits/s, 1,321,615 expected conflicts, no OOM events or
kills. Business checks, bounded reconnect checks, actual PostgreSQL server
restart verification and final disk check passed. No engine/settings changes.
Server shutdown 0.3645s, restart 0.1144s, verification PASS, final shutdown 0.1139s.
No machine action performed. Database retained on NVMe1; free space 1.104 TB.

Prepared finalize.py executed successfully. Completed local Axiom baseline:
549,498,549 commits / 10800.008948832s = 50,879.453119/s. Axiom/PostgreSQL
throughput ratio 2.656340844. Same initial 999,561,142 table/index entries,
96 clients, five-operation business mix, 600s warmup and three-hour measurement.
Limits retained: PostgreSQL 6 GiB whole-service cap versus uncapped Axiom;
buffered NVMe1 XFS versus direct raw NVMe2; different final row counts due to
throughput. This is not an equal-memory or universal performance result.
Report: postgres-transaction-3h-v1/comparison.json. Evidence archive:
postgres-transaction-3h-v1-final-evidence.tar.gz, 117,442,052 bytes, 158 file hashes
verified; SHA256 2d6d68e07b4e07a24e6df61383205d5610af58d05bd29a62f787a1624a5b6310.
Receipt: postgres-transaction-3h-v1-final-evidence-receipt.json. Database payload
excluded; source, profiles, native logs, resources and comparison preserved.
No rerun or additional test is needed for this completed requested comparison.

Remote at 18:04:18 UTC remains at fixed 5B records: 28,755,535,225 mixed logical
KV operations / 63450.000141 seconds = 453,199.924 ops/s; recent 455,814/s,
no reported errors. Same controller 206512/native 208220 and original deadline
19:50:03 UTC. Evidence collector still active PID 632175, invocation
00195e42f3ab400797ff43165772230a. No remote stop/reset/pool change was performed.

Remote 8B request remains unresolved, pending explicit approval to change the
2 TiB pool. Existing conservative gate estimates 3.099 TB required for 8B.
Proposed 3 TiB pool passes that gate but current tooling only formats, so the
proposal requires a fresh 8B load and replacement of the aged 5B database.
See remote-8b-capacity-decision-20261108.json and previous checkpoint for evidence.
The latest status question grants no such approval. Do not silently substitute
5B continuation as completion of 8B. If approval arrives, refresh the remaining
campaign time before launch; the original deadline has not been extended.
Otherwise monitor existing remote run through its bounded reopen and evidence
archive at completion. Parent production evaluation remains open. Never shut
down, power off, stop the instance or schedule those actions.

2026-11-08T12:06Z: NEW USER REQUEST TO GROW REMOTE AXIOM TO 8B; CAPACITY DECISION REQUIRED.

User asked whether remote reached 10B, was told it remains at 5B because of the
recorded compaction-space gate, then directed: "ok pump it to 8b then".
Reused the recorded 5B growth storage measurements and unchanged capacity_decision:
8B projected live bytes 1,337,724,606,874; conservative source/output/overhead
requirement 3,099,102,229,300 bytes versus current usable 2,198,753,771,520.
This rejects 8B under the current gate; it is a conservative projection, not
proof that actual 8B occupancy must reach that amount. The physical NVMe is
3,750,000,000,000 bytes. A 3 TiB pool (3,298,534,883,328 bytes) would pass this
recorded gate, but changing the established 2 TiB storage configuration requires
explicit user approval. Existing tools/storage_admin.cpp and storage_io API
provide formatting only, no supported in-place expansion. Proposed reviewable
option: fresh 8B load into a 3 TiB raw NVMe2 pool, preserve all logs/evidence,
retain other engine settings and original campaign deadline, then mixed traffic.
This would replace the aged 5B DB. No size edit, reset, stop or new run performed.
Decision record: continuation artifact remote-8b-capacity-decision-20261108.json.
Do not silently drop the 8B request or substitute more 5B testing as completion.

Both existing runs remain active. At 12:05:42 UTC, PostgreSQL 151,166,759 measured
commits / 7806.987068328s = 19,363.009/s; no unexpected errors/OOM kills;
measurement still ends 12:55:34 UTC followed by validation/restart/disk checks.
Remote mixed 18,949,603,230 operations / 41937.000139s = 451,858.816/s,
latest 471,862/s, no errors. Current remote unit/controller 206512 and all prior
identities unchanged; no current stop request has been issued. Monitoring and
local PostgreSQL finalization remain authorized and unfinished. No machine
shutdown action is authorized. Parent production evaluation remains open.

2026-11-08T11:56Z: POSTGRESQL TWO MEASURED HOURS COMPLETE, ONE REMAINS.

At 11:55:41 UTC, same PostgreSQL unit/controller 653327 and invocation
1662a0b718eb4345aa8530c12b270ead: 139,814,128 successful measured commits /
7206.838186931 seconds = 19,400.204 commits/s; latest interval 20,189/s,
896,600 expected conflicts, no reported unexpected errors or OOM events/kills.
Free NVMe1 1,207,225,663,488 bytes. Snapshot saved in
postgres-transaction-3h-v1/results/two-hour-measurement-progress.json.
Do not stop at two hours: finish the requested 10,800 seconds at approximately
12:55:34 UTC, then bounded validation, reconnect, actual PostgreSQL server
restart, verification, test-server stop and final disk check. Run finalize.py
only after PASS and inactive exit 0, verify the comparison/archive, and report
against the completed local Axiom three-hour transaction run. No settings changed.

Remote Axiom same controller 206512/native 208220 remains RUNNING at fixed 5B:
18,679,041,180 logical mixed KV operations / 41337.000253 seconds =
451,872.198 ops/s; latest interval 482,465/s, no reported errors. Original
workload deadline 19:50:03 UTC and active evidence collector remain unchanged.
Eleven-hour milestone saved in mixed-resume-v1/eleven-hour-mixed-progress.json.
No machine shutdown is authorized. Continue combined polling and commentary
every 40–50 seconds. Parent production evaluation remains open.

2026-11-08T11:26Z: POSTGRESQL HALFWAY THROUGH THREE-HOUR MEASUREMENT.

At 11:25:39 UTC, same PostgreSQL unit/controller 653327 and invocation
1662a0b718eb4345aa8530c12b270ead: 105,255,078 successful measured commits /
5404.407338526 seconds = 19,475.785 commits/s; latest interval 19,090/s,
676,048 expected conflicts, no reported unexpected errors or OOM events/kills.
Free NVMe1 1,267,425,357,824 bytes. Snapshot saved in
postgres-transaction-3h-v1/results/halfway-measurement-progress.json.
Continue the remaining 90 minutes to 12:55:34 UTC, then bounded validation,
reopen, actual PostgreSQL server restart, verification and final disk check.
Run finalize.py only after PASS and inactive exit 0. No settings changes.

Remote same Axiom mixed run: 17,859,977,221 logical KV operations /
39536.000176 seconds = 451,739.608 ops/s; latest interval 419,923/s,
no reported errors. Fixed 5B records. Original deadline 19:50:03 UTC.
Evidence collector verified active: PID 632175, invocation
00195e42f3ab400797ff43165772230a; latest copied status 11:25:11 UTC.
No machine action is authorized. Continue both via the existing combined poll
and report every 40–50 seconds; parent production evaluation remains open.

2026-11-08T10:56Z: POSTGRESQL FIRST MEASURED HOUR COMPLETE; BOTH RUNS ACTIVE.

PostgreSQL same tracked unit/controller 653327, invocation
1662a0b718eb4345aa8530c12b270ead. At 10:55:56 UTC: 71,282,780 successful
measured commits / 3621.012484684 seconds = 19,685.870 commits/s;
latest interval 18,982/s, 458,616 expected conflicts, no reported unexpected
errors or OOM events/kills. Whole-service memory remains at the validated 6 GiB
cap. Free NVMe1 1,323,098,517,504 bytes. Saved provisional snapshot:
postgres-transaction-3h-v1/results/one-hour-measurement-progress.json.
Measurement continues to 12:55:34 UTC, followed by bounded validation, reopen,
actual PostgreSQL server restart, verification and final disk check. No settings
or engine changes and no host shutdown actions.

Remote Axiom same controller 206512/native 208220 remains RUNNING at fixed 5B:
17,064,620,370 mixed KV operations / 37746.000144 seconds = 452,090.826 ops/s;
latest interval 499,051/s, no reported errors. Original deadline 19:50:03 UTC
and evidence collector remain unchanged. These are KV operations, separate from
the PostgreSQL and completed local Axiom business-transaction comparison.

Next: continue postgres-transaction-3h-v1/poll.py every 40–50 seconds; after
PostgreSQL PASS and inactive exit 0 execute its prepared finalize.py, verify
comparison/archive, and continue remote monitoring through final evidence.
Do not stop at this milestone or insert another experiment. Parent remains open.

2026-11-08T09:56Z: POSTGRESQL THREE-HOUR MEASUREMENT ACTIVE.

Same tracked PostgreSQL unit/controller653327/native653596/server653585; identities
and configuration unchanged. Fresh load and600-secondwarmup completed; measurement
began09:55:34.3427UTC, requestedend12:55:34.3427UTC. At09:55:38Z the first4.136s
contained96,350commits (provisional23,293/s),664expectedconflicts,noerrors/OOMkills.
Do not use startupseconds as the finalcomparison. Snapshot saved in
postgres-transaction-3h-v1/results/measurement-start.json. The controller will
finish the entire10,800-secondmeasurement, bounded validation, reconnect, actual
PostgreSQLserverrestart, verification, finalshutdown ofthetestserver anddiskcheck.
Stopping the testserver is not a machine action; no host shutdown is authorized.

Remote Axiom atsamepoll:15,427,181,586mixedoperations/34136.00014s=451,932.901/s;
recent495,410/s,noreportederrors, fixed5Brecords. Sameoriginaldeadline19:50:03UTC.
Continue both via postgres-transaction-3h-v1/poll.py every40–50seconds. After local
PASS/inactiveexit0, execute its prepared finalize.py and verifycomparison/archive;
continue remote through finalreopen/evidencecollection. Parent remainsopen.

2026-11-08T09:46Z: POSTGRESQL LOAD PASS; TEN-MINUTE WARMUP ACTIVE.

Same PostgreSQL unit/controller653327/invocation1662a0b718eb4345aa8530c12b270ead.
Native client 653596 / start ticks 453945312; PostgreSQL server
653585 / start ticks453945301. All999,561,142loadentries committed in
2049.369174899seconds =487,740.888entries/s. Post-load checks passed and mixed
traffic started approximately09:45:34UTC. The600-secondwarmup ends approximately
09:55:34UTC, then the requested10,800-secondmeasurement runs to12:55:34UTC.
Native schedule saved in postgres-transaction-3h-v1/results/mixed-schedule.json.
First27.0056warmupseconds:515,964commits /19,105.8persecond;5,136expectedconflicts.
Warmup counters are not the measured comparison. Whole-servicecap remains6GiB,
withzeroOOMevents/kills. EffectivePostgreSQL18.6,fsync/full_page_writes/
synchronous_commit=on andallrecordedbuffers/workers were verified; runtime receipt
postgres-transaction-3h-v1/runtime-validation.json. No settings orenginechanges.

Remote Axiom at09:46:02UTC:15,163,290,915mixedoperations/33556.000142seconds=
451,880.166/s,recent431,583/s,noreportederrors. Fixed5Brecordpopulation;
nine-hour and15B-operation provisionalmilestones saved. Originaldeadline and
collector unchanged. LocalAxiomthree-hourcomparison baseline remainsPASS.

Continue both with postgres-transaction-3h-v1/poll.py every40–50seconds; do not
stopatload/warmup or introduceanotherexperiment. After fullPostgreSQLmeasurement,
validation,reopen/serverrestart anddiskcheckPASS, run
/mnt/nvme1/axiom-production-continuation-20261104/postgres-transaction-3h-v1/finalize.py
It requires the successful inactive service, derives a three-hour comparison with
transaction-production-3h-v2 using existing resultfiles, and archives/verifies all
evidence while excludingDBpayload. The helper has only been syntaxchecked sofar;
any postprocessingerror must be fixed without rerunning the successfulworkload.
Comparison limits: PostgreSQL6GiBcap versusuncappedAxiom,differentstorage,
sameinitialpopulation butdifferentfinalgrowth. Parent productionplan remainsopen.

2026-11-08T09:10Z: THREE-HOUR POSTGRESQL TRANSACTION COMPARISON LAUNCHED; REMOTE MONITORING CONTINUES.

New user direction: continue monitoring remote Axiom and perform a several-hour
PostgreSQL transactional run locally. Chosen measurement is 10,800 seconds to
match the completed Axiom transactional run; retain the 600-second warmup,
999,561,142 initial table/index entries (941,901,142 base rows), 1,922 warehouses,
16 loaders, 96 clients, seed 20261007 and 45/43/4/4/4 business-operation mix.
PostgreSQL retains its latest validated 6 GiB whole-service cap, no swap, 1 GiB
shared_buffers, 128 MiB maintenance workspace, native workers, glibc environment
and fsync/full-page writes/synchronous commits. This is not an equal-cap
comparison: the completed Axiom three-hour arm was uncapped. PostgreSQL uses
NVMe1 XFS; the retained local raw NVMe2 Axiom database is untouched.

Artifact root: /mnt/nvme1/axiom-production-continuation-20261104/postgres-transaction-3h-v1
Unit: axiom-ycsb-eval-postgres-production-3h-v1-20261108.service
Launched 2026-11-08T09:09:17Z; controller 653327 / start ticks 453935955;
invocation 1662a0b718eb4345aa8530c12b270ead, local boot
76719836-41fb-42f6-85ec-126b4e77e315. Six-hour workload-service limit only;
no machine shutdown/poweroff/instance action. No stop request applies.
Same qualified common binary as the Axiom three-hour arm, SHA256
5eca6939f81159d8083135d0ab80ba24e5555b1ff6f3de993007c436f54b6658.
No rebuild or engine edits. Fresh bounded fixture passed in 6.06 seconds:
1,000-operation exact business traces across Axiom/PostgreSQL/legacy, all nine
tables, 2,000 concurrent attempts per engine, rollback and PostgreSQL restart.
Native full-scale duration/configuration preflight passed. Recorded effective
cgroup memory.max=6442450944, memory.high=max, memory.swap.max=0 verified.
Controller source is frozen in the artifact; required disk checks were added
before/after the lifecycle under the existing benchmark lock. Workload and SQL
settings are unchanged. Plan, binary, runner, profiles and dependency hashes sealed.

Completed RocksDB v2 database payload was retired under the standing database
cleanup authorization, after verifying inactive exact unit, no benchmark worker,
all file inventory sizes and the existing archive hash. Removed 6,523 database
files / 804,830,814,208 allocated bytes. Logs/results/native metadata remain in
the verified archive. Free NVMe1 rose to 1,708,867,796,992 bytes. Receipt:
/mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-5b-v2-database-retirement.json
The prior checkpoint's instruction to retain that Rocks database is superseded
by this space preparation for the newly requested PostgreSQL run.

Remote same Axiom mixed unit/controller206512/worker208220 remains RUNNING at5B:
at09:10:13Z,14,182,902,513operations/31405.000141s=451,612.879/s;recent480,079/s.
No errors reported. Original workload deadline19:50:03UTC and evidence collector
remain unchanged. No power action is authorized.

Next executable action: run
python3 /mnt/nvme1/axiom-production-continuation-20261104/postgres-transaction-3h-v1/poll.py
and report both phases/counters/rates every40–50seconds. Finish PostgreSQL load,
warmup, fullthree-hourmeasurement, bounded validation/reopen, actual server restart
verification, final diskcheck and evidence archive; compare to
transaction-production-3h-v2/results without rerunning Axiom. Continue remote
mixed workload and final evidence collection. Parent production evaluation remains
open; do not stop after launch/load or substitute tuning, sanitizer reruns or
another control. Local benchmark lock serializes all heavy local work.

2026-11-08T07:14Z: ROCKSDB 5B TWO-HOUR MIXED RUN COMPLETE AND VERIFIED.

The user's requested local comparison is complete. RocksDB v2 finished PASS at
07:12:30Z after a fresh 5,000,000,000-record load, the full 7200.003508-second
mixed measurement, cleanup, the scheduled disk check, and 10,000 successful reads
after reopening. Exactly 2,448,635,002 logical operations = 340,088.029 ops/s.
Logical counts: READ 1,224,320,814; UPDATE 734,575,023; SCAN 244,869,269;
READMODIFYWRITE 244,869,896. Engine calls 2,693,504,898 match logical operations
plus RMW calls. No failed calls; complete.valid and call_counts_match are true;
acknowledged last key 4,999,999,999. Measurement inserted no new records.
Scans returned 12,365,258,308 rows. Cleanup took 5.15395 seconds. Peak RSS,
including load, was 10,920,640 KiB (10.42 GiB). Load: 8397.589970 seconds,
595,408.923 inserts/s. Reopen check completed successfully in about two seconds;
its cleanup was 0.399659 seconds. No full-database scan was added.

Unit axiom-ycsb-eval-rocks-mixed-5b-v2-20261108.service is inactive, MainPID 0,
exit status 0. Completed controller 637780 / worker 638010; invocation
b14142d4701f411d85c7c67c2c1634e1. No stop request or machine shutdown occurred.
Engine/allocator/workers/cache/compaction/storage settings stayed at the recorded
baseline. Earlier v1 launch failed because our launcher omitted the recorded
file-descriptor limit; v2 restored 1,048,576 before load. Preserve that failure
and correction with the successful result; do not relabel v1 as passed.

Artifacts: /mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-5b-v2
Final report: /mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-5b-v2-final-evidence/report.json
Archive: /mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-5b-v2-final-evidence.tar.gz
Archive SHA256: cfec6376804cb0cdae866f506506b2ae99281f1a2569889eecc1c5deb0383c4f
All 169 evidence-file hashes verified inside the archive. Database payloads
excluded; native Rocks logs, manifests, options, inventories, successful/failed
run evidence, fixture/build sources and cleanup receipts preserved. Final receipt:
/mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-5b-v2-final-evidence-receipt.json

Axiom's first two-hour observation: 3,184,742,394 logical operations in
7199.000804 seconds = 442,386.726 ops/s, 1.3008 times RocksDB's completed two-hour
rate. This is an observed-window comparison, not a final PASS for Axiom's ongoing
run. Both use 5B records and 50% read / 30% update / 10% scan / 10% client RMW,
96 callers. Preserve comparison limits: Rocks async WAL/sync=false versus Axiom
5ms fsync, different NVMe devices/backends, fresh Rocks versus aged Axiom;
memory measured, not equalized. Do not claim matched durability or attribute
this difference to an isolated engine change.

Remote Axiom remains RUNNING at fixed 5B records: at 07:13:49Z it had
11,003,233,841 logical operations / 24424.000909 seconds = 450,509.066 ops/s;
recent 451,116/s, no reported errors. Same unit
axiom-ycsb-eval-static-production-mixed-v1-20261108.service, controller 206512,
worker 208220, invocation e72697466d704d55b81a96de33972729. Original campaign
workload deadline remains 2026-11-08 19:50:03 UTC, followed by bounded reopen.
Evidence collector axiom-production-evidence-mixed-v1-20261108.service was
verified active, PID 632175, exit status 0; it copies progress every five minutes
and collects/verifies the final archive. No machine power action is authorized.

Parent production evaluation remains open: finish remote mixed workload,
reopen and evidence collection. Next executable action: monitor remote via
/mnt/nvme1/axiom-production-continuation-20261104/monitoring-20261107/poll.py
and mixed-resume-v1/collector-status.json. Do not restart Rocks, tune settings,
rerun controls, or reset either retained database. Local transaction run remains
PASS; 10B growth remains blocked by validated 2 TiB capacity, not authorized to
resize. Earlier main integration remains dd5a91482f9352df1f054b439e35531fe3506945.

2026-11-08T05:11Z: ROCKS5B LOAD COMPLETE; TWO-HOUR MIXED MEASUREMENT RUNNING.

Same v2 unit/controller637780/worker638010, invocationb14142d4701f411d85c7c67c2c1634e1.
Exactly5,000,000,000 successful load INSERTs/8397.589970s=595,408.923/s; load was
139.960minutes. Same process transitioned directly into M0:7200000; no close,
reopen, fullscan or configuration change at the boundary. First35.000967s:
6,393,351logicalops=182,662/s; allfour operationclasses, no inserts or failedcalls.
Load peakRSS10,920,640KiB; current10,242,796KiB. Provisional earlymeasurement only.
Workload should end around07:11UTC, then existing WaitForCompact cleanup,
postdiskcheck and bounded10000-read reopen. No finalPASS or comparison win yet.
Artifacts:/mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-5b-v2; loadcompletion savedresults/load-complete.json.

Remote same mixed unit/controller206512/worker208220 stillRUNNING at5B records:
7,677,892,021logicalops/17083.000143s=449,446/s; recent435,425/s, nofailures.
Four-hour and5B-operation snapshots saved as provisional, not finaltestPASS.
Both stages use50%read/30%update/10%scan/10%clientRMW with96callers. Preserve
comparisonlimits inplan.json: RocksasyncWAL vsAxiom5msfsync, differentdevices/
backends, freshRocks vsagedAxiom, RSSmeasurednotmatched. No engine changes.

Next executable action: monitorboth every40–50s with/mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-5b-v2/poll.py through
Rocks7200s completion/cleanup/reopen, validate finalcounters and archiveevidence;
remote continues originaldeadline withitscollector. Do not stop or reset either
run, altersettings, reruncontrols or shut down anymachine. Parentproductionplan
remainsopen. LocaltransactionPASS andNVMe1cleanup evidence remainpreserved.

2026-11-08T03:44Z: BOTH TRACKED RUNS CONTINUE; ROCKS HALFWAY LOADED.

Local Rocks v2 controller637780/worker638010:2,506,707,396 of5B fresh load
records/3211.000398s=780,662 inserts/s cumulative, recent538,067/s. RSS6,059,284KiB,
peak6,113,028KiB. FreeNVMe1 bytes1,297,902,084,096. No reported failures; actual
worker1048576 file limit confirmed and previous failed-load boundary passed.
Two-hour M0 measurement has NOT started; it follows the full5B load automatically.
Unit axiom-ycsb-eval-rocks-mixed-5b-v2-20261108.service, invocation
b14142d4701f411d85c7c67c2c1634e1; no stop requests apply. Artifacts/mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-5b-v2.

Remote mixed controller206512/worker208220:5,306,658,372 logicalops /
11853.00014s=447,706/s cumulative, recent479,346/s. Fixed5B records, no failures.
Passed3continuoushours and5Blogicalops; both saved as provisional progress,
not finaltestPASS. Original campaign deadline and finalboundedreopen unchanged.
Next executable action: monitorboth using/mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-5b-v2/poll.py every40–50s;
finish fullRocksload then7200smeasurement/cleanup/calibration/reopen; retain
all logs/results. Remote collector stillhandlesarchive. No configuration tuning,
extra trials, rawNVMe2 reset or machine shutdown. Parent evaluation remains open.

2026-11-08T02:49Z: ROCKS LAUNCH FILE-LIMIT ERROR CORRECTED; REPLACEMENT V2 ACTIVE.

First local Rocks run v1 FAILED before measurement:704,980,411 successful load
inserts/658.195234s; native Put and cleanup reported Too many open files. Cause:
new launcher omitted the historical process file limit, inheriting soft1024
(hard524288), whereas recorded5B Rocks baseline requires1048576. This was a
launcher error, not a completed5B result or an Axiom change. Service exited1,
MainPID0 verified before cleanup; all run evidence and native Rocks metadata/logs
retained in rocks-mixed-5b-v1. Incomplete database payload removed under existing
authorization. No stop request was issued/carried forward; old service alreadydead.

Replacement: /mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-5b-v2
unitaxiom-ycsb-eval-rocks-mixed-5b-v2-20261108.service, controller637780/ticks451655870,
invocationb14142d4701f411d85c7c67c2c1634e1, started2026-11-08T02:49:16Z.
Restored actual process soft/hardRLIMIT_NOFILE1048576 via scoped prlimit for this
controller; preflight asserts it before calibration/database creation. Recorded
/proc limits verified1048576/1048576. User manager/systemwide limits unchanged.
Same exact binary, library, allocator, engine/memory/compaction/cache/storage,
5B dataset and7200-second mixed schedule. Prior native fixture reused unchanged.
New6h workload-service cap only; never machine shutdown. Current phase diskcheck,
then automaticload/M0/cleanup/diskcheck/10000readreopen. Monitor with v2/poll.py.
Remote Axiom remains running:3,801,201,197ops/8552.000158s=444,481/s at02:49Z.
Parent tasks remain open. No further diagnostic/optimization cycle is queued.

2026-11-08T02:35Z: LOCAL ROCKSDB 5B LOAD + TWO-HOUR MIXED RUN LAUNCHED.

User explicitly authorized deleting old NVMe1 database payloads, preserving run
logs/reports, then selected a two-hour measured RocksDB run. Removed old PostgreSQL,
MyRocks, RocksDB/Axiom payloads, file pools and database-only compressed snapshots;
retained all surrounding evidence and copied snapshot manifests before unmount.
Cleanup receipts: /mnt/nvme1/axiom-production-continuation-20261104/nvme1-database-cleanup-20261108. Free space reached1,718,032,498,688B,
above the unchanged1.5TiB launch floor. Local rawNVMe2 database was not touched.

Run artifacts: /mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-5b-v1
unit axiom-ycsb-eval-rocks-mixed-5b-v1-20261108.service
controller636469/ticks451572465, invocation4733c985b021409ba5a8be3ce8232c04,
started2026-11-08T02:35:22Z, boot76719836-41fb-42f6-85ec-126b4e77e315.
Current phase calibration-before; automatic fresh5B load -> M0:7200000 -> cleanup
-> disk check -> bounded10000-read reopen. Six-hour service limit only; no machine
shutdown, poweroff or instance action. Do not apply any older stop request here.

Same current common mixed driver as remote Axiom:50%read/30%update/10%scan/10%
client read-then-update, zero inserts, Zipfian, uint64be hashed keys,120B values,
scans1..100,16loaders/96callers. Qualified Rocks engine library unchanged SHA
c68ea1f7cd2a41fe49d460c0b284ace837f24c8c049bda6ad61f2e2e7b00f8d3;
qualified frozen Rocks adapter rebuilt against current common headers. Native
binary20824b717f798670bd3af31dbde20170b7ea786ce99e4053df00f33a1f56a534.
O3/jemalloc, meta_direct_microcache64KiB, direct I/O, established compaction and
WAL-on/sync=false settings preserved onNVMe1XFS/AWS22D22BE5C29CCA82A. Small10k
fresh-load/M0/reopen fixture PASS; runtime config exactly matches recorded5B
Rocks WAL-on baseline. Fixture is not representative performance evidence.

Comparison limits: Rocks async WAL has no Axiom5ms fsync cadence; different devices
and storage backends; RSS not equalized; fresh Rocks vs aged Axiom. Do not claim
matched durability or completed performance before final results.
Remote mixed unit/controller206512/worker208220 continues independently at5B;
3,419,434,784ops/7712.000142s=443,391/s as of02:35Z; no failures reported.
Monitor both every40–50s with /mnt/nvme1/axiom-production-continuation-20261104/rocks-mixed-5b-v1/poll.py. Parent production test and evaluation
remain open. Current remote mixed final deadline unchanged; no10B capacity change.

2026-11-08T00:45Z: FUTURE SHORT LOCAL ROCKSDB COMPARISON REQUESTED; CONTINUE REMOTE MONITORING.

User wants a limited-duration local RocksDB comparison at5B using the current
mixed traffic, eventually; no immediate benchmark launch was requested. Record
as a pending follow-up, not a running or automatically scheduled service.
Match logical50% read/30% update/10% scan/10% client RMW, zero inserts, Zipfian,
hashed uint64be keys,120B values, scans1..100 uniform and96 workload callers.
Preserve the established RocksDB engine/resource/storage configuration. Reuse
qualified artifacts and disclose any durability/memory/storage differences;
historical WAL-off Rocks results are not a matched durability comparison with
the current WAL-on Axiom run. Do not change settings implicitly. Separate the
5B database preparation time from the short measured workload duration; no
second day-long workload. Duration remains to be selected when preparing it.
No build/run/raw reset/remote interruption is part of this backlog entry.

Remote mixed-final-5b remains active under controller206512/worker208220:
352,389,629 logicalops/1121.00022s,314,352.863/s cumulative; recent481,077/s.
No reported failures. Continue40–50s progress updates and automatic collection.

2026-11-08T00:26Z: LOCAL THREE-HOUR TRANSACTION TEST PASS; REMOTE RESUMED WITH MIXED TRAFFIC AT5B.

Local final evidence: /mnt/nvme1/axiom-production-continuation-20261104/transaction-production-3h-v2/results.
549,498,549 measured committed transactions / 10,800.008948832s =50,879.453/s;
2,038,843 expected conflicts; zero empty deliveries. Final aggregate/sample and
reopened validations PASS, final reopen76.889s, process exit0, raw permissions
restored. Final counters including warmup imply4,324,244,512 table rows and
4,644,821,819 KV entries (tiny schema metadata excluded); not a full row scan.
Peak client RSS12,628,072KiB. Same raw device and established transaction profile.
The completed local DB is retained; no next heavy local benchmark is queued.

Remote v6 completed3h A at1B:16,469,667,791ops/10,800.004064s =1,524,968.666/s.
Growth then inserted exactly4,000,000,000 keys successfully, final5B. Measured
conservative10B requirement3,767,964,532,736B >2,198,753,771,520B usable; no10B
launch or pool-size change. User then requested mixed traffic now and at later
scale. New fixed-keyspace profile M0 is50% reads,30% updates,10% scans,10% client
read-then-update, zero inserts. RMW is two KV calls, not an atomic transaction.
Logical operations and engine calls are reported separately. Same96 callers,
allocator/cache/memory/routing/compaction/raw2TiB and qualified engine core.

Previous exact unit axiom-ycsb-eval-static-production-scale-v6-20261107.service,
controller11352/ticks3854290, invocation1b41ee1c045a4b80a1e9fee60c33e6c2, was
stopped using the guarded script bound at2026-11-08T00:23:43Z. Its final A-at5B
is USER_REDIRECTED/INTERRUPTED, not PASS. Earlier completed stages remain valid.
Old evidence archive copied/hash verified locally, SHA
8de87ae7956565d05dbda440179dbe7f2f15e7332bf18d520ac7e60267558fbb.
That stop request does not apply to the replacement.

Replacement: /home/ubuntu/axiom-production-mixed-v1-20261108 on54.165.139.5,
unit axiom-ycsb-eval-static-production-mixed-v1-20261108.service,
controller206512/ticks5501725, invocatione72697466d704d55b81a96de33972729,
started2026-11-08T00:24:32.949544Z, samebootf45bbe5a-3592-468b-b813-279ec2654660.
Bounded10000-read handoff PASS. Active stage mixed-final-5b, worker208220/
ticks5508739 executing mixed traffic at00:26:46Z; all four operation types
present, zero inserts/failures in the initial sample. Original campaign end1794167403.4021018
(2026-11-08T19:50:03Z) retained; final bounded reopen follows. No fresh ingest,
raw reset, machine shutdown or fresh24h budget. Native binary SHA
9e1177938b6539a62abec7a85b6f2afda195c47f27047de53cc30dd9380b1079;
core SHA7c577beb25accd6c7c24964efde92aca50b0143498bcf34c23d7a6ed2b726eba unchanged.

Qualification: focused native fake-driver lifecycle/fixed-keyspace cases PASS;
real10k-record directory fixture load/mixed/reopen PASS;15 protocol/controller
checks PASS. Fixture rates are not representative claims. Bundle frozen and
hash checked before execution; resume refuses incomplete growth, changed
configuration/namespace/boot, changed previous controller and extended budget.
Artifacts: /mnt/nvme1/axiom-production-continuation-20261104/mixed-resume-v1.
New local collector axiom-production-evidence-mixed-v1-20261108.service,
PID632175/invocation00195e42f3ab400797ff43165772230a. Existing monitor poll.py
now tracks controller206512. Give progress every40–50s while monitoring.
Next: monitor mixed traffic and final validation, collect evidence, retainDB.
No24h result claimed yet.10B capacity and wider release decisions remain open.

Prior main integration0fecad1f05a9c979fa6952e6d0237795c83f7272 was committed and
pushed as explicitly requested without viewing the remote URL. Earlier historical
"no push" text below is superseded. This checkpoint accompanies the validated mixed tooling main integration.

2026-11-07T20:53:40.833893+00:00: USER AUTHORIZED COMMIT TO MAIN; LOCAL THREE-HOUR TRANSACTION RUN LAUNCHED.

Remote A at 1B remains RUNNING in the same v6 unit/PID11352/worker11674:
5743169888 ops / 3749.000077 s, 1531920.450798113 ops/s
(provisional). Three-hour A -> 5B -> conditional10B progression remains automatic.

Local transaction production lifecycle: /mnt/nvme1/axiom-production-continuation-20261104/transaction-production-3h-v2
unit axiom-ycsb-eval-relational-production-3h-v2-20261107.service, controller 555251/ticks 449519140,
invocation 1a22ac860ec740ccb6bc60fc3880c48c, boot 76719836-41fb-42f6-85ec-126b4e77e315.
Native PID 555313/ticks 449519939. Fresh full-device reset
on raw /dev/nvme2n1, serial AWS648C7147E0B6DA632, existing 2 TiB pool. Actual
profile unchanged: 999,561,142 initial entries, 16 loaders, 96 transaction callers,
600 s warmup, durable five-business-operation mix, rolling bottom, cache/memory/
routing/workers/allocator unchanged. Explicit sustained duration 10,800 s; one
final close/reopen with existing exact commit totals and sampled business checks.
RuntimeMaxSec21600 limits this workload service only; never machine shutdown.
No local run completion/performance claim yet. Final binary SHA
5eca6939f81159d8083135d0ab80ba24e5555b1ff6f3de993007c436f54b6658.

New harness qualification: 16 real-native configuration cases PASS; recorded
complete business-state trace and concurrent/reopen fixture PASS; bounded pool
fixture proves empty start, dirty pool/capacity refusal and data-preserving reopen.
First v1 launch refused an obsolete retained-root-metadata guard BEFORE data
creation; reset PASS, failure evidence retained. Fixed shared workload guard to
require empty fresh pool and only its own namespace on reopen. v2 replaces v1;
no stop request applies. Core changes were not needed for this harness correction.
Native build consistently AXIOM_INSTRUMENT=0, Release O3/march=native/glibc.

User requests all validated advances committed to main. Main is an ancestor of
this branch; preserve unrelated untracked files in its /home/ubuntu/axiom-cpp
worktree. Integrate by commit plus fast-forward, no push. Qualification index:
bench/checkpoints/20261107-production-readiness/validation.json. Ongoing sustained
runs, deferred 40M model volume and wider release decisions remain explicitly open.

2026-11-07T20:19:12.601835+00:00: SUSTAINED TEST DIRECTION CLARIFIED; RESTART-HEAVY 40M MATRIX DEFERRED.

User asks to run production traffic for hours with only a few database closes
and reopens overall. The short randomized model intentionally gives lifecycle
operations high frequency; multiplying that mix into 40M steps is not the
sustained production acceptance approach. Updated production_readiness_plan.md
section 6.2 and model-testing.md: retain bounded model/directed recovery tests;
defer the historical 40M volume target, without marking it completed. Do not
reintroduce the one-sample 15-day estimate as a prerequisite/resource blocker.
Normal traffic cannot establish rare transaction/snapshot/crash semantics;
retain their focused checks and address concrete gaps rather than repeat counts.

The active remote campaign already matches the requested pattern. Same unit
axiom-ycsb-eval-static-production-scale-v6-20261107.service, PID 11352,
worker 11674/start ticks 3856124 on 54.165.139.5. State RUNNING, phase a-1b:
2615446164 completed operations in 1719.00008 seconds,
1521492.7529264572 ops/s cumulative; provisional, not final acceptance.
Requested 3h A at 1B -> grow to 5B -> conditional 10B and sustained traffic
continue automatically, with database closes only at stage boundaries.
Local collector remains tracked as axiom-production-evidence-v6-20261107.service.
No runtime code/profile changes, interruption, extra benchmark, raw reset or
machine power action. The machine must remain running. Parent production open.

2026-11-07T19:50:38.849541+00:00: FRESH 1B LOAD PASS; REMOTE SCALE CONTROLLER ACTIVE.

Load completed exactly 1,000,000,000 successful inserts, native exit zero,
3,905,490 inserts/s, 258.685 s including cleanup. Full-device reset and empty
2 TiB pool verified; effective configuration matched the retained baseline.
Load evidence copied locally and its command/log/reset hashes verified.

Remote root /home/ubuntu/axiom-production-scale-v6-20261107 on 54.165.139.5.
Scale unit axiom-ycsb-eval-static-production-scale-v6-20261107.service; main PID 11352,
start ticks 3854290, invocation 1b41ee1c045a4b80a1e9fee60c33e6c2,
boot f45bbe5a-3592-468b-b813-279ec2654660, started 2026-11-07T19:49:58Z.
Handoff verification PASS: 10,000 reads, 13.483 s including reopen/cleanup.
Three-hour A at 1B is RUNNING, worker PID 11674/start ticks 3856124. First
9-second sample: 14,152,507 operations, 1,572,487 ops/s; provisional only.
Next automatically grow to 5B, conditional 10B and remaining sustained workload.
No full campaign result yet. Same database preserved across all these stages.

Tracked local evidence collector axiom-production-evidence-v6-20261107.service,
PID 550335, invocation f7bb321557784baa89f21a26d669323a, is active.
Local receipts and live status: remote-production-v1/restart-v6 under the
continuation artifact root. The workload deadline remains Nov 8 23:35 UTC;
NO shutdown/poweroff/cloud-instance stop is authorized, including on failure.
The running controller advances the campaign and the collector copies evidence;
this is an actual tracked continuation, not a promise of unstarted work.
Parent production remains open. Full model matrix remains unexecuted; its
single-sample serial estimate is not an established runtime requirement.

2026-11-07T19:47:05.785134+00:00: REMOTE RESTART LAUNCHED; MACHINE MUST REMAIN RUNNING.

Remote ubuntu@54.165.139.5 is reachable using the previously verified host key.
Prior assistant-created shutdown timer/service are absent, and the pending OS
shutdown was canceled and its absence verified before launch. No machine power
action is authorized. The workload-only deadline remains 2026-11-08T23:35:00Z.

The instance restart replaced raw /dev/nvme2n1 (serial AWSA6DB90CDF490F1E86);
both old pool header pages were zero. Started a fresh lifecycle with full physical
discard, the established 2 TiB pool, and unchanged validated engine/profile.
Root /home/ubuntu/axiom-production-scale-v6-20261107; initial load unit
axiom-ycsb-eval-static-production-load-v6-20261107.service
PID 3402, start ticks 3827233, invocation
30638ebde92442c2a8a3081bcdf9975b, boot f45bbe5a-3592-468b-b813-279ec2654660.
Native binary SHA e2791f9a0b4c8ac719462c37665dafab75f02ba15b17fa1444ca380474eab32e.
Local receipt: remote-production-v1/restart-v6/bootstrap-launch.json under the
continuation artifact root. Initial 1B load RUNNING; not yet a completed result.
After exact successful load, bootstrap automatically starts the qualified scale
controller: 3h A at 1B, grow to 5B, conditional 10B within existing capacity,
remaining sustained workload and final bounded reopen check. Database retained.

User asked about the reference model and 15-day estimate. Clarification: model
is test-only C++ ordered maps. The 15.3676-day number is a linear serial estimate
from ONE 2,002-step/66.388-second sample, not an established required duration.
That sample includes 179 reopens, 149 flushes, 149 compactions, 130 family
recreations and repeated full-key/snapshot/iterator checks. No per-step timing
attributes the total cost. Do not claim 40M ordinary database calls take 15 days,
or treat this single-sample projection as a demonstrated resource blocker.
Full matrix remains unexecuted; acceptance criteria have not been reduced.
Parent production objective remains open. No commits, pushes or subagents.

2026-11-07T09:42:31.553017+00:00: ADDITIONAL LOCAL PRODUCTION COVERAGE DELIVERED; ENGINE/PROFILE UNCHANGED.

historical-runmeta-corpus-v2 PASS:24new corpus seeds from12unchanged real metadata
files:8version3 pinned-main2acfe68 and4version8 current clean/interrupted rewrites.
Native verify_runmeta_corpus accepts all24;26total corpus seeds plus100000generated
inputs PASS metadata/codec/heap ASanUBSan, other dependencies native.26recorded
sparse SST extent fixtures support actual metadata stat checks; no record payload
or physical-device simulation claim. tests/fuzz/runmeta.cpp only fixture extension;
new helper, verifier, provenance+extenttable andoptionalCMake target added to
worktree. Originalgolden/crash/rewrite hashes unchanged. v1failedfixture lacked
required SST extents and correctly rejected firstseed; originalfailure preserved.
FinalinputbinarySHA c0b571da81aeea1b1094131d2d63e89302fa4e12fde9a0ed94e8eed4d34a2e15.

compaction-power-loss-v1 PASS sixnew actual-SST-output loss cases using finalnative
core7c577beb25accd6c7c24964efde92aca50b0143498bcf34c23d7a6ed2b726eba.
Drop/subset/tear atdirtydata sync1/2: restoreddata pages21/6,11/4,1/1 respectively.
Setupacknowledges3family puts/deletes/merge/range-delete/reinsert, thenflush+close+
reopen BEFORE arming; active memtable empty, so postarmSSTwrites arecompaction.
Allacknowledged state andsecondreopen PASS. ThreeexistingFlushloss cases PASS
on samebinary (9/6/1actualdatapages restored). Selectedoutputsyncsonly, not every
source-retirement/directory/device failure. Extendedtest_flush_power_loss.cpp,
wrapperoperation/boundaryargs andsixnewCTestentries. CMake9registrations verified,
wrappercompactiontearboundary2 executedPASS. Existingfixture/resource settings
unchanged; no rawdevice touched. No broadsanitizer/benchmarkrerun.

Scalecontroller12testsPASS/current restart-v5 remainsprepared/notdeployed,
binarye2791f9a unchanged. Packagesv7 remainqualified (onlytest/controller/docs
changed thisturn). Remote54.175.191.160 stillSSHtimeouts; attemptedcancellation
connection didnotreachhost. Neverclaim remote machinebudgettimer canceled.
Oldlocalpowerautomationdisabled; latestuserNOAUTOMATICMACHINESHUTDOWN overrides
allolderhardoffinstructions. Firstremoteaction requiresverifiedtimer/pending
shutdowncancellation; thenboot/device/rawstate/knownkeyspacechecks beforetests.
No currentbuild/test/benchmark/collector active. No commits,pushes,subagents,
engine,allocator,workers,memory,cache,routing,compaction orstorageprofilechange.

Parentproduction OPEN. Localboundedupgrades/concurrency/parser/powerloss/package
checks delivered with scopes above; no exhaustivecrash guarantee. Outstanding
remote1B→5B/conditional10B sustainedscale result (prior1B3hPASS earlierbinary;
growthfailed), full40Mmodel matrix~15.37serialdays/resource decision, wider
portableCPU/distributions/licenseownership/signing decisions. Reuseaccepted
checks; do not manufactureanotherbroad rerun or start15dayexclusivejob silently.
Next executable remoteaction needsinstance/currentIP. Relevantindependentlocal
coverage completedabove; remaininglarge-campaign/releasechoices require concrete
resources/ownerinput. Currentstatus summaryadded atopproduction_readiness_plan.md.

2026-11-07T09:28:57.756888+00:00: SCALE CONTROLLER DELIVERED/LOCALLY QUALIFIED; REMOTE STILL UNREACHABLE.

New bench/production_scale_protocol.py and bench/run_production_scale.py use
explicit growth JSONL, exact count/frontier validation and successful native
exit before progression. Twelve protocol/process tests PASS in
production-scale-controller-v1; retained native131077insert output accepted.
Configuration drift, staleboot, partial growth, active/enabled shutdown timer,
incomplete/duplicate output, failed process and exhausted budget are rejected.
Requested1B3h→5B→conditional10B order and existing capacity policy preserved.
No engine/native binary change, no benchmark, raw reset, shutdown, retry or
remote deployment. Controller keeps database on success/failure. Older known
shutdown scripts remain disabled; remote timer cancellation STILL UNVERIFIED.

Current restart-v5 archiveSHA4ad9975c03fb6fedade77b4cfa1dbf36bd5bddd12608631b14fe9d2f18210e5e, binary unchanged
e2791f9a0b4c8ac719462c37665dafab75f02ba15b17fa1444ca380474eab32e.
restart-v4 nowSUPERSEDED_DO_NOT_DEPLOY. v5 plan requires fresh currentboot,
shutdown-cancellation and known1Bkeyspace evidence before any native launch;
no initialload or launchwrapper fabricated while remote state is unknown.
LatestSSH54.175.191.160 timedout. No active remote/local test currently.

Next independent local task: extend run-metadata input corpus with retained
pinned-main and current rewrite files from already-qualified upgrade fixtures,
then bounded input qualification. Existing TSan lock-order warning already has
mutual-exclusion proof in tombstone-gc-progress-v1/tsan/lock-order-assessment.json;
do not reopen it or suppress/relabel its original failure. Parent production
OPEN: remote scale and larger model/resource/release choices remain outstanding.
No commits,pushes,subagents or validated-setting changes.

2026-11-07T09:12:55.125080+00:00: USER PROHIBITS AUTOMATIC MACHINE SHUTDOWN; OVERRIDES EARLIER DEADLINE-POWEROFF INSTRUCTIONS.

Never power off/stop a machine or cloud instance, or schedule that action, without
a new explicit user instruction for that specific action. Recorded in home and
repository AGENTS.md. A runtime/cost limit does not authorize machine shutdown.
Keep existing workload time bounds; do not infer permission to extend workloads.

Local prior collectors/launch scripts disabled at remote-production-v1/collect.py,
launch-remote.py andscale-v2/collect.py; their exact former source and hashes retained
in no-machine-shutdown-20261107/status.json. Original collector unit is inactive,
MainPID0/loadnotfound; no local shutdown timer found in checked system/user units.
Remote54.175.191.160 still times out overSSH. Prior assistant-created remote
axiom-machine-budget-20261107.timer(service /usr/sbin/poweroff atNov8 23:35UTC)
MUST BE CANCELLED and cancellation verified before any test restart. Cannot claim
remote cancellation while host unreachable. Latestuser prohibition supersedes
all earlier instructions to preserve/recreate that machine-shutdown timer.

restart-v3 is SUPERSEDED_DO_NOT_DEPLOY. Current restart-v4 prepared, not deployed,
archiveSHA 69235280a0ab40fec97fa8dc6cadaca28b59e85d07cd6f999845075db6c828ad.
Qualified binary unchangedSHA e2791f9a0b4c8ac719462c37665dafab75f02ba15b17fa1444ca380474eab32e; no new build/test needed.
Profile forbids machine shutdown and keeps deadline as workload deadline only.
Includes syntax-checked cancellation helper and collector with no shutdown path.
Next: externalinstance start/newIP; cancel and verify earlier shutdown timer and
pending OS shutdown FIRST; then inspect boot/device/database state and establish
known keyspace before resuming requested scale stages. No benchmark is active,
no stop request targets a benchmark, no raw reset or engine/config changes.
Parent production work remains OPEN with the prior recorded passed/unfinished
gates. This user instruction is a machine-control constraint, not cancellation
of the production objective. No untracked background execution promised.

2026-11-07T05:05:44.342278+00:00: LOCAL COMPLETION CHECKS PASS; REMOTE SCALE BLOCKED ON INSTANCE START.

Parent production objective remains OPEN. No benchmark, build, test or collector
is currently running. No user stop request applies. No commit, push, deployment,
subagent, allocator/worker/memory/cache/routing/compaction/storage change.

- Old-format work: interrupted-upgrade-v5 PASS all six Directory/pool cases,
  full one-million-key verification and current rewrite/reopen. Flush loss v2,
  focused final concurrency TSan and 30-minute mixed stress remain qualified.
- Final SST reader qualification v3 PASS:16 allocation-bound cases,8 cross-file,
  32 padding cases and60seed corpus plus100000generated inputs. Six native gates
  passed on the preceding bounds fix; final padding change has directed/generated
  coverage. Reader/parser ASanUBSan, remaining dependencies native. Failed
  allocation control, old archive-member mistake, link-only failure and six-byte
  zero counterexample remain preserved. Final core SHA 7c577beb25accd6c7c24964efde92aca50b0143498bcf34c23d7a6ed2b726eba.
- Final growth driver: growth-driver-final-v1 PASS. Explicit CMake fixture target,
  delayed caller beyond old65536 window, uint64 bounds/error cleanup, loader and
  final binary reopen/read all132077 fixture keys. Prior native append of131077
  to1000 also PASS. Final YCSB SHA e2791f9a0b4c8ac719462c37665dafab75f02ba15b17fa1444ca380474eab32e.
- Packaging v7 PASS, version0.1.0+local20261107.5, final reader core included.
  Identical tar/deb payload, relocated loader, shell, reload/certificate restart.
  Daemon7335088bytes; tar6348925/deb5008834. Native CPU/Ubuntu qualification only.
  Tar SHA08842d93e402a24c1fa556b9f22183a636b9ef8cb5fc960f03dba229b87d7bf0;
  deb SHA731168e9741146f0c00c58d526b8c62059e8a3a81fe5bd893aa649d6b2c1966b.
- A/E comparison closed with limits in concurrency-ae-assessment-v1/assessment.json
  and20261107-concurrency-performance-review.md. A1548470/s(-0.793%). E current
  172498/172704vs historical182071; exact old executable now168393. Recent fixes
  not isolated as cause; no all-axis non-regression/speedup claim. Original failed
  guards remain failed, latency/RSS/routing/FPR/I/O/cleanup visible. Latest reader
  corrections postdate those measurements. No additional A/E reruns queued.

Remote54.175.191.160: three hours at1B passed16,416,340,154 reads/updates(~1.520M/s)
then grow5B failed after acknowledgement-window exceptions and signal11. Not a
5B/10B/24h PASS. That remote binary predates later concurrency/reader changes.
Collector copied and verified55,401,515B archiveSHA
9ceb96b0985cedfe480fa297f51765fbd82cedf6a82b53a23c33a8596c4d0305 then scheduled
shutdown04:43:45UTC. Collector now inactive. Latest SSH check timed out(port22).
Partial growth may have written records; raw persistence and contiguous keyspace
are unknown. Do not assume untouched1B, reset blindly, or reuse old stop requests.

Concrete restart payload PREPARED, NOT DEPLOYED:
remote-production-v1/restart-v3/axiom-scale-restart-v3.tar.gz,
SHA 16a858a48ef7b883bef521e00eb60e283083da6c92ccc3ee3fb9319dfef4cdc9, bytes27941919.
Contains final tested executable/runtime, unchanged profile, source/evidence and
replacement collector which never issues a power command. Syntax/loader checked;
collector not remotely exercised. No launcher/reset included pending known state.
Original hard deadline2026-11-08 23:35UTC remains unchanged. External instance
start is necessary; SSH cannot power on the stopped host and no cloud-control
access is available. New IP may be required. NEXT after start: verify newboot,
CPU/runtime/device serialAWS852839EEBB55A42C8/physical3750000000000/logical2TiB,
existing deadline timer and raw/database state; establish a known keyspace before
same-lifecycle1B→5B/conditional10B continuation. If new lifecycle is necessary,
use existing full physical reset/empty-start protocol and requested stage order.

Remaining acceptance: remote sustained scale/resource result; full40M model
matrix not launched(estimated15.37serialdays, resource decision outstanding),
broader historical/layout and crash-boundary coverage not claimed exhaustive;
portableCPU/distributions, source/license ownership and signing/release choices.
Bounded production checks do not mark the parent complete. User-facing next step
is external instance start/newIP; do not promise untracked background execution.

2026-11-07T04:49:15.512782+00:00: REMOTE 1B PASSED THREE HOURS; GROWTH HARNESS FAILED; HOST SHUTDOWN SCHEDULED AFTER COLLECTION.
Remote v2 completed exactly10800.004369s: READ8,208,122,768 + UPDATE8,208,217,386,
16,416,340,154 operations (~1.520M/s), valid true, cleanup2.89803s; still1Brecords.
Next grow-5b worker172747/ticks1771332 exited-11 at04:42:03Z. Log contains repeated
"Not enough window size" from legacy YCSB AcknowledgedCounterGenerator (65536 slots).
ClientThread catches utils::Exception and calls exit(1) while other threads run;
segfault follows exceptions, exact signal attribution not proven without core.
No growth completion; final observed progress0, not proof no inserts reached DB.
Controller preserved DB/no reset, restored root:disk0660 and stopped. Collector
copied55,401,515-byte archive and verifiedSHA9ceb96b0985cedfe480fa297f51765fbd82cedf6a82b53a23c33a8596c4d0305,
then scheduled remote shutdown04:43:45Z. SSH attempt rejected by pam_nologin.
Collector inactive/MONITORING ended COLLECTED_SHUTDOWN_SCHEDULED. Raw DB persistence
across host shutdown NOT established. Do not assume remote active or restart old
collector/old stop requests. Restart needs external instance action/newboot check.
Original hard machine budget Nov8 23:35UTC must not be extended.
Local archive remote-production-v1/scale-v2/production-evidence.tar.gz and
collected-grow-5b.log/command.json; earlier sealed remote binary lacks3concurrencyfixes.

New growth driver PREPARED live third_party/YCSB-cpp/core/growth_driver.{h,cc},
ycsbc main opt-in growth.records dispatch, tests/test_growth_driver.cpp. Exact
uint64 disjoint per-caller append ranges, ordinary adapterInsert, no intermediate
readable-key frontier/window, workersjoin beforecleanup onfailure. Preserves96
clients/engineprofile. Needs compilation/directedfake delayed>65536,overflow/error
checks andnativeappend/reopen qualification; no remote restart/newbundle yet.

Erepeat finished172704/s (-5.145% oldbaseline),RSS+0.947%,routingBPE+0.02843,
physicalreadbytes-0.076%,scanmean+1.215%,p99+4.819%,p99.9+9.543%,cleanup+0.355%.
Mostworkersfinishedbeforetail~8active ycsbthreads; compactionidle. FirstEhad+29%
postloadmergeinputs. completion-thread-review-v2 corrects v1zero-line alignment;
neveruse v1baseline(loadmisaligned). Bothcandidate guardsremainvisible.
ACTIVE exact retained oldbinary control: concurrency-e-old-control-v1,
unitaxiom-ycsb-eval-static-concurrency-e-old-control-v1-20261107.service,
PID518533/ticks443686621,start04:41:04Z,invocation2b3045f883804355b01799d588826309.
Sameacceptedoldbuild/profiles/fullrawresets, no source changes. Purpose distinguish
old/new code vs current compaction/finalworker variability. Finishreview, no broader
rerun campaign. No stoprequest, no concurrentheavytests.

record-input-bounds-v1 negative CONFIRMED16attempted4GiB allocations from4KiB SSTs,
interceptedbeforeallocation. Live sorted_run_reader CopyStreamBytes nowbounds count
bybuffered+remainingrunpayload withoverflow-safe pagecomparison; borrowedfastpath
untouched. Initialfixcontrollerwrong archive membername leftoldobjectfirst; record
FAILED preserved. fixed-v2 correctly replaces sorted_run_reader.cpp.o; PASS16negative
+8validcrossfile cases,coreSHA c3a00f698ee8c57c04dba245db698f8703929c6d148682b9b2efd2ce6d7eba82.
New fullrecord fuzz target prepared tests/fuzz/sst_record.cpp+CMake. Broadernative/
ASanUBSan generatedqualification andpackage refresh pending. Latestpackagingv6 still
priorqualifiedcore, doesnotinclude readerfix. ParentOPEN; full40Mmatrix/resource,
broadercoverage/releasescope ownerdecisions remain. No commits/pushes/subagents.

2026-11-07T04:34:19.640466+00:00: SIX INTERRUPTED UPGRADES + FLUSH LOSS + FOCUSED TSAN PASS; E REPEAT ACTIVE.
First concurrency-ae-v3 finished both raw lifecycles/reopens/full physical resets.
Overall sequence FAILED performance guards; do not relabel it PASS. A 1,548,470/s
vs 1,560,850 (-0.793%), RSS -3.175%; E 172,498/s vs 182,071 (-5.258%), RSS +6.101%.
measurement-review.json retains latency, routing BPE/FPR, physical I/O and cleanup.
E post-load completed merge inputs 919,356,954 vs 712,498,550 (+29%); middle merge
15.84s vs 6.07s. Physical scan bytes +0.69%; supports timing explanation, not proof.
13 routing/governor/allocator files identical to accepted source; final layouts differ.

local-finish-v1 PASS_LOCAL_SEQUENCE_REVIEW_REQUIRED, PID499012/ticks443607613,
unit axiom-production-local-finish-v1-20261107.service,
invocation56454e128e2f4d728016652ba085f093, start04:27:54.378874Z, finish04:30:26.973187Z.
Independent correctness proceeded with performance_accepted=false. Original waiting
flush-v1/TSan-v1/upgrade-v4 controllers failed upstream gate, ran no checks, preserved.
flush-power-loss-v2 PASS: 3 actual SST-loss modes (9/6/1 data pages restored),
all acknowledged values + second reopen; 6 overlay contracts, 18 WAL +18 registry PASS.
manual-generation-closure-v1/tsan-final-v2 PASS all3directed concurrency cases,
whole-engine TSan/no suppressions. Prior unrelated full-suite warning not relabeled.
interrupted-upgrade-v5/qualification/status.json PASS all6 Directory/pool cases:
before/after early fragment registration plus one completed L0 slot0/span1 in K2.
Unmodified pinned old archive; full1M-key model/current rewrite/reopen, golden/crash
images unchanged. Selected boundaries only. Packages v6 and mixed30min remain PASS.

ACTIVE axiom-ycsb-eval-static-concurrency-e-repeat-v1-20261107.service,
invocation04ae91ed84a7497c8e80a1dec61ddf34, PID508759/ticks443617365,
start2026-11-07T04:29:31Z; sequence-status.json and tracked-service.status under
concurrency-e-repeat-v1. Exact same binary326b677597d09bc829c9a6524ca87e8606acca80ec4fa7eb1cc5d4abc830a5fb,
no rebuild/tuning, unchanged 1B/30M E and full raw nvme2 physical resets. One repeat
tests reproducibility; final MEASURED_REVIEW_REQUIRED requires manual all-axis review.
No benchmark stop request applies. No concurrent heavy local work.

Remote scale-v2 remains RUNNING phase a-1b, sample 2026-11-07T04:33:31.683835+00:00,
15689909041 reads/updates at 1519015/s, still1Brecords.
Exact unit/PID69928/ticks687895/boot unchanged; collector active. 3h1B ends~04:41:16Z,
then sameDB growth5B/conditional10B, unchanged2TiB. Nov8 23:35UTC hardoff retained.
Remote earlier binary does not contain later3concurrency fixes. Parent OPEN.
Next finish E repeat review, remote growth/resource assessment, remaining production
coverage. Full40M model matrix (~15day serial estimate) not launched; broader
parser/crash states and portableCPU/license/signing/distribution decisions remain.
No commits/pushes/subagents/settings changes.

2026-11-07T04:15:55.895623+00:00: FOLLOW-UP CHECKS QUEUED BEHIND ACTIVE A/E.
Local A/E v3 exact identity and raw lifecycle from previous entry unchanged.
A load completed3,893,720/s versus3,898,650/s baseline (-0.126%); run latest
755,188,375/1B at490s (~1.541M/s). Provisional, not final acceptance.

After A/E: existing flush-power-loss-v1 waits exact v3 PASS, then compiles/runs
new3actual-SST-loss cases,6overlaycontracts and retained18WAL+18registry cases.
After flush PASS: axiom-final-concurrency-tsan-v1-20261107.service,
invocation71ede156fde64872aa9deb11ef0bb5b1,PID487539/ticks443486920,
start2026-11-07T04:07:47.459122Z. manual-generation-closure-v1/tsan-final-v1/status.json
WAITING_FOR_FLUSH_RECOVERY. Reuse full-instrumented prior archive,refresh only
finaldatabase.cpp and directedtest,run3newconcurrencychecks without suppressions.
Do not call previous full TSan suite PASS; its old lock-order report is retained.

Then axiom-interrupted-upgrade-v4-20261107.service,
invocationabbe6c16fe41401b992ef84890d8517c,PID488549/ticks443505255,
start2026-11-07T04:10:50.807560Z,interrupted-upgrade-v4/status.json waits exact
TSanidentity/PASS. Extend qualified test-only oldprobe wrapper to NotifyL0Complete:
one same-valuewrite+ForceFlush yields slot0/span1 in unchangedK2; receipt requires
onlyonecomplete slot beforeexit90. Sixcases total: prior4before/afterfragment plus
Directory/pool openL0. Source/commands frozen, notyetcompiled/tested. Pinnedold
archive andfixture unchanged. No heavy jobs overlap benchmark lock.

Remote v2 unchanged RUNNING A1B, last13.824B operations at1.516M/s; same1Brecords.
Collector+Nov8 23:35UTC hardoff remain active. Next finishA/E comparison,queued
checks,thenremote1B→5B/conditional10B resource/scale result. ParentOPEN. No commits,
pushes,subagents,tuning or benchmarkstop request.

2026-11-07T04:06:31.996526+00:00: CURRENT/LEGACY RECOVERY AND PACKAGES PASS; LOCAL A/E ACTIVE.
api-model-input-v2 PASS: 146 valid byte programs,1052model steps,all12classes,
whole-engine ASan/UBSan; original link-only failure retained. poolregistry18PASS,
Directoryregistry8PASS with actual new/old rename outcomes. packaging-v6 PASS,
version0.1.0+local20261107.4 includes all3concurrencyfixes; tar/deb identical,
relocated loader/shell/reload/certificate restart integration PASS. No deployment.

interrupted-upgrade-v2 FAILED_UNREACHED: fold-specific crash hook not entered by
ordinary fixture compaction. v3 replaces only test interception with GNU ld wrapper
of exact pinned RegisterCompactedRun ABI; old engine archive/settings unchanged.
interrupted-upgrade-v3/qualification/status.json PASS four Directory/pool before/
after cases at actual fragment registration (complete=false), full1Mkeychecks,
currentrewrite/update/addition/reopen; sealedgolden+crashimages unchanged. Not all
fragment/source-retirement/openL0 boundaries. v3unitb6a459d863374720a2ee75e3171ef384
completed. post-mixed-v2 status remains FAILED at originallegacyattempt; preceding
individual passes valid. No failed record overwritten/relabelled.

ACTIVE local axiom-ycsb-eval-static-concurrency-ae-v3-20261107.service,
invocation69195f6dc0be4b1d8f0c30dc9c586063,PID476894/ticks443442964,
start2026-11-07T04:00:27.891660Z. concurrency-ae-v3/sequence-status.json;
tracked-service.status exactstopguard. Top tracked timestamp normalized to the
existing helper's UTC whole-second Z format, receipt retained, identity unchanged.
VerifiedRelease buildPASS;YCSBSHA326b677597d09bc829c9a6524ca87e8606acca80ec4fa7eb1cc5d4abc830a5fb.
Astarted04:01:33,worker479470/ticks443450475; last878.5M/1Bloaded at230s.
A1Bops thenE1B/30Mops,retainedacceptedcontrols;unchangedprofile/rawnvme2/2TiB.
Pre-lifecyclefullphysicaldiscard+emptyformat receipts retained;no stoprequest.
Failedv1/v2waitcontrollers never started builds/raw runs; stops don't applyv3.

ACTIVE waiting axiom-flush-power-loss-v1-20261107.service,
invocation33df7caeb384482694f8f49f452cf3a6,PID485335/ticks443471569,
start04:05:13.945611Z; flush-power-loss-v1/status.json WAITING_FOR_AE exactidentity.
Preparedtest-onlySSTlogicalwrite tags+physicaloverlay mustproveactualSSTpageslost;
then3Flushdrop/subset/tearcases,6overlaycontracts,18retainedWAL+18registrycases,
CTestregistration. OwnsbenchmarklockonlyafterA/Efinishes. NOTyetcompiled/tested.
No enginechanges. Sourceinspection confirmscurrentio_uringpaths READonly; SST
asynchronouswritersuseordinarywrite/pwrite. Don'tlistnonexistentwritepathasgate.

Remotev2unchangedunit/PID69928/ticks687895/boot1c3834c2-4be0-438f-bee2-461000fa01fe,
collectoractive. Last13.086Bops,1.515M/s,still1Brecords.3hphaseends~04:41:16then
sameDB5B/conditional10B;hardoffNov8 23:35UTCretained. ParentOPEN;nextreviewlocalA/E,
qualifynewflushcoverage,completefocusedfinalconcurrencychecksandremoteresource/
scaleassessment. Full40Mmodelmatrix~15dayserialresourceissueandreleaseownerchoices
remain; no tuning,commits,pushes,subagents or remote reset.

2026-11-07T03:55:36.910392+00:00: MIXED30MIN PASS; API LINK FIX QUALIFYING; RECOVERY/PACKAGES/A&E TRACKED.
Mixed-stress-v4 PASS: 1,195,654 checked steps,642 concurrent maintenance cycles,
32 callers,1800s requested/1809.07s including final model+reopen. All12 operation
classes per caller; no worker or maintenance errors. Sampled RSS after5min
116440–136988KiB, sampled HWM143692KiB. assessment.json records bounded scope.
Latest native core remains manual-generation-closure-v1/libaxiom_core.a; no
production/config changes since qualification. Remote binary lacks these fixes.

API v1 FAILED AT LINK before test execution: missing C++ UBSan runtime symbols
__ubsan_vptr_type_cache and __ubsan_handle_dynamic_type_cache_miss_abort.
All compiled objects succeeded; v2 reuses sealed objects and explicitly links
matching Clang21 C++ runtime. No sanitizer checks disabled. Link and seed corpus
now PASS; generated programs active. V1 failure/logs and failed dependent
controllers preserved. No v1 local raw run/reset occurred.

ACTIVE sequence axiom-production-post-mixed-v2-20261107.service,
invocation e2922bf92d1841a78ff2be6e20c3ffbb,PID435811/ticks443407856,
started2026-11-07T03:54:36.805948Z. post-mixed-v2/status.json gates v4 identity
then api-model-input-v2,registry-power-loss-v1,production-registration-v2,
package-concurrency-link-v1,source-notices-v3,packaging-v6,
registry-directory-loss-v2,interrupted-upgrade-v2. Stops on first failure.
Current-format recovery precedes interrupted pinned-main compatibility; no raw
storage in these small correctness fixtures. All heavy work uses benchmark lock.

ACTIVE waiting benchmark axiom-ycsb-eval-static-concurrency-ae-v2-20261107.service,
invocation5b7c9cc04734499c9bd7dd5066633f9d,PID439567/ticks443410253,
started2026-11-07T03:55:00.781236Z. concurrency-ae-v2/sequence-status.json;
tracked-service.status is exact stop guard. Requires exact post-mixed-v2 PASS,
then unchanged Release profile,1B A/1B ops and1B E/30M ops, retained accepted
pressure-snapshot A/E controls. Full raw nvme2 physical discard between independent
lifecycles, same2TiB pool. No local benchmark/reset started yet. Old failed v1
identities/any previous stop request never apply to these replacement services.

Remote axiom-ycsb-eval-static-production-scale-v2-20261107.service unchanged
PID69928/ticks687895,invocation43783aac40c04bddb5c7427332e2441f;collector active.
Last12.047B operations at1.512M/s; still1B records. Expected3h stage end04:41:16Z,
then sameDB5B/conditional10B. Hard poweroff Nov8 23:35UTC unchanged.
NEXT review API result, advance/debug queued recovery and compatibility tests,
review packages and localA/E; monitor remote growth/resources. Parent remainsOPEN:
full40M modelmatrix(~15dayserialestimate),broaderphysical-loss/historical-layout
coverage and finalrelease decisions remain. No commits,pushes,subagents or tuning.

2026-11-07T03:30:42.326673+00:00: MANUAL GENERATION FIX QUALIFIED; V4 MIXED RUN AND FOLLOW-UP CONTROLLERS ACTIVE.
manual-generation-closure-v1/qualification-status.json PASS: four directed
empty/absent active-buffer cases with WAL on/off, forced writer-lock independence,
full publication suite, ingestion closure, manual compaction, and separate
manual-wal-status.json PASS. Prior-core negative and v3 failed database preserved.
Latest native core manual-generation-closure-v1/libaxiom_core.a contains snapshot
rotation, GC progress and manual generation closure. No configuration changes.

ACTIVE local correctness: axiom-mixed-correctness-32-v4-20261107.service,
invocation 8c68f1ae9bf94a228751d6d66ba217c7, controller3985999/ticks443165445,
worker3986000/ticks443165484, start2026-11-07T03:14:13.051486Z. Same32callers,
seed29,1800s,16keys/caller,12000maxvalue,8MiBfixture. Status mixed-stress-v4/
long-status.json; resources.jsonl sampler. Expected end03:44:13 plus verification.
Last601040 checked steps/322maintenancecycles at912s, still progressing.
V3 stop request belongs only to FAILED v3; no stop request applies to v4.

ACTIVE post sequence: axiom-production-post-mixed-v1-20261107.service,
invocation7f79ce6518e44a0d9a95b1cc01d49d25, PID4115573/ticks443202096,
start03:20:19.217300Z. post-mixed-v1/status.json WAITING_FOR_MIXED, exact v4
identity required. On PASS runs: API/model ASan/UBSan inputs; 18 pool registry
create/drop-intent page-loss cases; native/fuzzer registration; server relink;
new source notices; packaging-v6/version0.1.0+local20261107.4 qualification.
Each failure stops sequence, no retry. Package source snapshot includes latest
qualified core sources. The API/registry targets remain UNQUALIFIED until run.

ACTIVE additional Directory registry controller:
axiom-registry-directory-loss-v1-20261107.service,
invocation05a47ebd2fbd4845b4b6932b8489979c, PID112078/ticks443255875,
registry-directory-loss-v1/after-post.py waits for exact post sequence success,
then compiles/runs8temporary-loss/truncation and pre/post-rename recovery cases.
Both source wrappers are test-only. No claim of general namespace/flush/io_uring
power-loss coverage. No representative benchmark configuration or raw changes.

Remote v2 unchanged RUNNING a-1b: PID69928/ticks687895, existing exact unit and
boot identity. Last9.810B reads/updates at1.521Mops/s, one-billion-record DB.
Expected1B stage end04:41:16; then same-database5B/conditional10B growth.
Collector and2026-11-08T23:35UTC hard poweroff retained. Remote binary lacks the
three new local concurrency fixes: its performance does not qualify them.
Parent production OPEN. Large40M model matrix (~15dayserial estimate), broader
power-loss/upgrade/performance gates and release decisions remain. No commits,
pushes, subagents, config drift or local raw resets.

2026-11-07T03:11:21.523715+00:00: MIXED30MIN FAILED_STALLED; MANUAL GENERATION CLOSURE FIX BUILDING.
Local correctness v3 stalled at195765 modelsteps/104maintenancecycles, unchanged
for>10minutes. Exact unit axiom-mixed-correctness-32-20261107.service stopped after
PID3856040/ticks443031395, worker3856041/ticks443031433 and invocation
ec6b08e2879e4d9aaa8d818d97c9e29b verification. Evidence/DB preserved under
mixed-stress-v3; long-status=FAILED_STALLED, failed-stop-request.json records
request UTC. This was a small correctness fixture, not a representative benchmark.
Stacks+live state: oldestL0gen15990 onlyslot0/span1; newer15991..15993 full,
flusher15994 waitsallocation, closed_before15991 butsealed_l0_before0; no manual
scheduler pause (manual_compaction_active=false). ForceFlush closing empty/absent
active skipped trailing positions without publishing/normalizing sealed cohort.
Directed previous-core negative reproduces exact missingclosure failure at
manual-generation-closure-v1/negative.log. Fix publishes seal underactiveownership,
uses existing hazard+queue census forclosure independent of blocked writer,
normalizes before waitingfor successorallocation. No config/budget/TRLMap change.
ACTIVE build manual-generation-closure-v1/build-fix.py: directedempty/absent×
WALon/off+reopen, thenfullownedpublication suite. Next qualifyMixedv4shortDir/pool,
thenactual30min32caller. Never call v3 accepted. API model remainsunqualified;
update its source+long gate tofinalfix beforeexecution. Packagesv5 omitconcurrencyfixes.
Remotev2 remainsRUNNINGa-1b, exactPID69928/start687895/unit unchanged. Last8.127B
read/updateops5358s,1.517Mops/s,RSS2570256KiB. Same1BDB, later5B/conditional10B;
no stop/reset applies. Collector+Nov8 23:35UTC hardpoweroff unchanged.
ParentproductionOPEN; full40Mmodelmatrix notlaunched (~15dayserialestimate).

2026-11-07T02:57:34.831662+00:00: BOTH MIXED BLOCKERS FIXED; ACTUAL30MIN RUN ACTIVE.
Native GC independence and full publication suite PASS at tombstone-gc-progress-v1/
fix-status.json. Prior-core directed GC negative preserved. mixed-stress-v3 short
Directory PASS10,866steps/5maintenancecycles/25.510s and pool PASS15,395steps/
8cycles/21.448s including reopen. Same32callers15s, existing fixture unchanged.
TSan refreshed all6 changed core TUs on qualified full-instrumented base. New
snapshot-rotation and GC-progress tests PASS without suppressions. Full-suite
exit66 lock-order warning in UNCHANGED IndependentSnapshotReaders seed setup;
reproduced on prior namespace core. Outer batch_write_mutex_ shared/exclusive
ownership excludes the reported opposite inner orders. Evidence in tsan/status,
focused-status,lock-order-assessment and prior-independent-readers.log.
Do not call full TSan suite PASS; no production workaround/suppression applied.

ACTIVE local user unit axiom-mixed-correctness-32-20261107.service,
invocation ec6b08e2879e4d9aaa8d818d97c9e29b, start2026-11-07T02:51:52Z.
MainPID3856040/ticks443031395, workerPID3856041/ticks443031433.
Controller mixed-stress-v3/run.py long; long-status.json; seed29,1800s,32callers,
16keys/caller,12000maxvalue,Directory,existing8MiB fixture. Internal deadline+120s
watchdog, unit RuntimeMax1930s. Holds benchmark lock. Expected end~03:21:52Z plus
verification. Preserve first failure; no automatic retry. Latest162,565steps/
236s,87concurrent maintenance cycles; NOT final PASS.
Native5new CTest registrations and parent Clang parser targets registered PASS
at mixed-registration-v1/status.json. Initial runner lacked clang in PATH;
retained failure, used existing pinned clang++21. No install or repeated tests.

NEXT light preparation of API byte-program/model target while long test holds
lock. New tests/fuzz/api_model.cpp + parent CMake target,16seed programs; frozen
at api-model-input-v1/source, NOT compiled/tested. Fixed16byte instructions map
operations/fields, existing16key/2snapshot/12000byte fixture with WAL/Directory;
retains input+replay trace+database on failure and removes only own successful
fixture. After long PASS qualify API target, refresh packages with new core and
complete remaining relevant production coverage/resource/performance gates.
Remote v2 unchanged A1B unit/PID69928, collector active; last6.744Bops/4448s,
1.516Mops/s. Same3h1B->5Bnormalgrowth->conditional10B,hardoffNov8 23:35Z.
No stop/reset request. Parent OPEN; no commits/pushes/subagents. Full40M model
matrix remains unlaunched/resource decision pending. Latestpackagesv5 do not
contain the two new concurrency fixes; refresh only after qualification.

2026-11-07T02:47:13.144373+00:00: SECOND MIXED-TEST BLOCKER CONFIRMED; GC PROGRESS FIX BUILDING.
Snapshot fix directed/fullpublication PASS; mixed-stress-v2 then reached2154ops,
manualmaintenance0 and stalled. Original qualification timeout135s preserved.
Captures stall-stacks-root.log: manualCompactRange->TombstoneGcBefore waits
active_set_mutex; range-delete holds it inTakePreparedMemtableSet awaiting
preparer memory; flush needs fullL0 drained; background merges paused bymanual.
Firstunprivilegedattachdenied; sudo read-only stackcapture succeeded. Follow-up
owner-field capture lost racewithwatchdog, not useful evidence; no extra rerun.
New --tombstone-gc-progress-only forced ownership test FAILS on snapshot-onlycore
exactly "tombstone collection waited for writer admission ownership".
Candidate src/database.cpp uses existing hazard/refcount pin foractiveGCcensus,
retainsqueue/metadata order and oldsequencebound. Vectorappend precedesAddReader,
RAIIclearhazard protectsallocationfailure. No tuning/memorybounds/TRLMchange.
ACTIVE exec57990 tombstone-gc-progress-v1/build-fix.py; onlydatabase.cpp.o replaced,
then directedGC andfullownedpublication suite. NEXT ifPASS linkmixed-stress-v3,
shortDirectory+pool qualification, then30min32caller workload; failures mustbe
resolvedbeforelongrun/packages. Currentpackagesv5 lackthese2newconcurrencyfixes.
Remotev2 unchangedactive3hA1B; last5,814,903,699ops/3848s,1,511,149.5ops/s,
RSS2,472,636KiB,noerror. BinaryremainsoldWALqualified; nonewfixdeployedmidrun.
Collector/hardpoweroff2026-11-08T23:35Z retained; no stop/reset applies.
ParentproductionOPEN; large40Mmodelmatrixnotlaunched/resourceissuepending.

2026-11-07T02:40:02.720834+00:00: MIXED TEST EXPOSED SNAPSHOT ROTATION BUG; DIRECTED FIX PASS.
Original mixed-stress-v1/short-directory exitedSIGABRT1.917s. GDB reproduced
snapshot4151 in table[4150,4163], protected floor4164. Original failure/database
and snapshot-capture.log retained. Earlier point reservation can finish in an
unprotected successor after non-fencing snapshot's pre-drain owner check.
New deterministic test uses existing cut hook, realForceFlush, delayed test-peer
point reservation/installation; prior engine fails exactly "snapshot kept a cut
whose successor has no protected history". Negative executable/log preserved.
Fix src/database.cpp rechecks active owner AFTER earlier-writer drain; changed
owner releases tentative cut/pin then uses existing fresh fenced initialization.
No writer hot-path, engine settings, memory layout or TRLMap change.
snapshot-rotation-v1/fix-status.json PASS directed0.115s +existing full owned
publication/snapshot suite1.467s. Onlydatabase.cpp.o replaced in latestcore.
New docs decision and CTestsnapshot_rotation; newstressdriver test-only.
ACTIVE exec26656, mixed-stress-v2/run.py qualification:32callers15sDirectory then
pool; after PASS start30minDirectory with exactsame fixture/qualifiedcore.
Do not launch long run or package this fix until its qualifications pass.
Earlier GDB attempt timedout in a different paused-progress schedule; preserved,
not called PASS. Mixed test still NOT accepted; productionparent remainsOPEN.
Remotev2 remainsRUNNINGa-1b, unchangedunit/PID69928/start687895; no stop/reset.
Last5,223,141,819ops/3418s,1,528,128ops/s,RSS2,761,372KiB. v2collector active,
3h1B then5B/conditional10B, hardpoweroff2026-11-08T23:35Z. No commits/subagents.

2026-11-07T02:32:27.571169+00:00: PACKAGES AND COMPLETE METADATA INPUT TARGETS PASS; MIXED TEST BUILDING.
- metadata-input-v1/status.json PASS100k range-sidecar and100k complete runmeta
  inputs. Parser/codec/heap objects instrumented; remaining engine dependencies
  native. No broader instrumentation claim.
- package-metadata-link-v1/status.json PASS full runtime log reload/certificate
  replacement/restart integration against qualified metadata-count/WAL/logger core.
- packaging-v5/status.json PASS, version0.1.0+local20261107.3; same relocated
  loader/shell/reload/restart checks. Daemon7,335,088bytes. NativeCPU local unsigned
  artifacts, no deployment/publication. source-notices-v2 records21 components,
  Axiom/Rinne missing license declarations remain explicit.
  TarSHA42230f3711c88d2ab320a8ce0f8d432c91cdc002bc0e74fb0f0f32d925c001fd
  debSHA202c0d4d4d189a287c8734200c664e954dbedd516eb3c7eb5a09d087c0437c5d
- model-scale-v1/status.json PASS seed10001,2000requested+2final checked steps,
  66.388077sec. Full40million-step serial matrix projects15.3676days from this
  one sample; estimate only. Matrix NOT LAUNCHED, gate remains open. User told.
- ACTIVE mixed-stress-v1/build.py (exec78277): test-only32-caller mixed driver,
  disjoint independent models, cross-thread monotonic version reads, snapshots,
  iterators, batches, two transaction modes, concurrent flush/compaction, reopen.
  Same existing small fixture; no raw access/representative settings changes.
  Next qualify short Directory+pool cases, then tracked30min32-caller check;
  finish CMake registration. This does not replace conflict-model coverage.

Remote v2 same unit/PID69928/start687895/inv43783aac40c04bddb5c7427332e2441f,
worker71033, a-1b: 4662345265ops/3058.000196s,
1524638.6ops/s, no reported error. 3hA1B then normal inserts
through5B, conditional10B within same2TiB. Collector remains MONITORING;
hardpoweroff2026-11-08T23:35Z unchanged. No stop/reset request applies.
Parent production objective OPEN; no commit/push/subagent. Continue remaining
bounded coverage, resource assessment and release gaps without repeating accepted
benchmark/sanitizer suites. Legacy-upgrade interruption remains lower priority.

2026-11-07T02:17Z: CURRENT FILE-READER HARDENING CONTINUES; REMOTE A1B ACTIVE.
Delivered since prior checkpoint:
- certificate-restart-v1/assessment.json accepted: packaged daemon planned restart
  replaced server certificate/key and client CA; same named principal retains
  data/namespaces/session/transaction/retry receipts; removed issuer rejected.
  This is the documented restart workflow, NOT online certificate rotation.
- registry-input-v1/registration/status.json PASS five changed CTest registrations.
- options-input-v1/status.json PASS100k complete OPTIONS envelope/payload/pointer
  inputs, focused ASan/UBSan; short/EINTR equivalence, all failed output fields
  preserved, runtime clock/policy preserved, registry TTL authoritative, writer
  roundtrip. No production OPTIONS change. Seed corpus and docs added.
- source-notices-v1 collected21 components/source-file manifests/runtime notices.
  Missing top-level license declarations for Axiom/Rinne are recorded, never
  inferred. New server/packaging/collect_notices.py; optional --source-notices
  validates executable/runtime/tree hashes. packaging-v4/status.json PASS,
  executable/runtime/protocol identical to v3; metadata payload only changed.
  TarSHA cc138a1e7399d49db27b2ec34c60897863afbb5ead642bccf6044bc0ccc04ea4;
  debSHA d2beff34814c29b22b6465cabbbd2b61f6d319092a8c71480b4939a11033c40f.
  These packages precede the metadata fix below and need refresh after acceptance.

Confirmed NEW-TO-INVESTIGATION preexisting recovery bug: checksummed tiny .rmeta
could advertise format-valid huge counts before vector allocation. Directed
new-wrapper negative proof intercepted32GiB SST-id,160GiB chunk,96GiB separator,
48MiB range allocations before actual allocation; old output remained unchanged.
Evidence runmeta-input-bounds-v1/{decision.json,negative-2.log,negative-fixture}.
Fix src/bucket_metadata.cpp checks conservative encoded minima against actual
remaining file bytes before reservations. No allocator/settings/TRLMAP change.
New tests/test_runmeta_input_bounds.cpp + CMake; expanded file-input model count
cases. runmeta-input-bounds-v1/status.json PASS: directed case,7 metadata/range/
physical-extent fixtures, Directory+pool200-case complete-file inputs. First
runner only lacked old test objects; compile-from-frozen-source continuation
passed. Qualified archive at same root/libaxiom_core.a; incorporates WAL+logging.

ACTIVE local exec55144, metadata-input-v1/run.py:100k range-sidecar +100k complete
runmeta generated inputs. Parser/codec/heap objects instrumented; unchanged
qualified native engine filesystem dependencies not instrumented. Live sources
new tests/fuzz/{range_tombstone,runmeta}.cpp and CMake wiring; not yet accepted.
NEXT: reap55144, fix demonstrated failures if any; finalize docs/registration;
relink daemon/package against metadata-fixed core only after acceptance. Continue
production parent: broader model/stress and remaining crash coverage, resource
qualification. Do not claim full plan complete from these bounded checks.

Remote remains same v2 unit/PID69928, worker71033, same1B database and config;
3hA1B then5B growth and conditional10B within existing2TiB. Collector v2 and hard
poweroff2026-11-08T23:35Z unchanged. No stop request or raw reset applies.
Latest observed2,431,281,491operations/1598s at1,521,453/s with no reported errors.
No full24h PASS yet. No commits/pushes/subagents or new permission request.

2026-11-07T01:57Z: RUNTIME LOG RELOAD AND UPDATED LOCAL PACKAGES VERIFIED.
logging-reload-v1/status.json PASS: server logging/config, pure-C callbacks,
core logger and real-daemon integration. Focused TSan logging reload PASS with
no suppressions. First C-test link attempt put C API object in the wrong archive;
original failure retained; corrected separate libaxiom_c.a passed. No engine
failure was hidden. Reconfigure validates before atomic updates, retains sink,
and accepts only level/slow threshold; SIGHUP rejects every other config change.
Current log/CAPI source docs updated. No remote benchmark configuration change.
packaging-v3/status.json PASS: WAL reader + logging core, identical extracted
native-CPU tar/deb, relocated loader, installed shell lifecycle and runtime reload.
Daemon7,335,088bytes. TarSHA763749dbd52cd23e681e4ced8e94d50ea3a0c12c161b42478ed596117c40f7d6;
debSHAa9841004c25315f3867d3bd827222291bb762d89fd0666e81bddc7a6e3fe2c4f.
Local unsigned packages; no install/deploy/publish/commit.
Current registry input target PASS100k Clang ASan/UBSan inputs at registry-input-v1/
status.json. Actual full reader; current-format checksum repair reaches semantic
validation; full/short+EINTR reads agree, rejected input preserves old state,
accepted registry roundtrips through actual writer/reopen. No production code
change; current CMake registration/doc updates in progress.
Remote v2 A1B remains active, same unit/PID69928 and collector as preceding entry;
latest captured1,132,881,353ops/758s at1,494,566/s, no reported error. Same3h1B->5B
normal insert growth->conditional10B plan and hardpoweroff2026-11-08T23:35Z.
Parent production objective OPEN. Next finish registration/docs, then remaining
server certificate lifecycle/release work and bounded coverage as needed. Avoid
repeating accepted benchmarks/broad sanitizers. Remote test result still pending.

2026-11-07T01:49Z: CURRENT RECOVERY FIX QUALIFIED; SERVER LOG RELOAD IN PROGRESS.
WAL buffered reader PASS: directed 20,003 -> 31 reads on 1,977,051 bytes;
native WAL tail/coverage/replay, Directory+pool crash model, 100k differential
buffered/unbuffered ASan+UBSan parser inputs. Evidence root/wal-read-buffer-v1/
qualification.json. Test-link setup failures retained, final qualification PASS.
Same remote 1B DB handoff improved from 501.814s to 16.938s (retained WAL differed:
299,352,064 vs 233,885,696 bytes; not an exact matched speedup comparison).
Scale-v1 unit PID63219 was guarded-stopped at request2026-11-07T01:40:40Z;
stop-for-scale.json says STOPPED_FOR_RECOVERY_READER_FIX. Evidence archive SHA
89ef3f4bf03e2af7d0aa31eada2d279bfbe7fd96281dd9850d528f41116b9a82 verified locally.
No device reset: same loaded lifecycle preserved.

ACTIVE remote: /home/ubuntu/axiom-production-scale-v2-20261107,
unit axiom-ycsb-eval-static-production-scale-v2-20261107.service,
PID69928/start687895/invocation43783aac40c04bddb5c7427332e2441f,
launched2026-11-07T01:40:52.126006Z, worker71033 (a-1b).
Binary SHA2d6992a66d4f1b24f32c9116e48fca11f02a1256cfcebfbb08684a9aae3ca89b.
Bundle SHA0f8a5117fb9e25c060c20957a7e5f69005c5bb492125d4dfd38ee0c0253ab21d.
3h A1B in progress, then normal INSERT growth to5B, conditional10B capacity
check inside unchanged2TiB pool, remaining24h wall campaign, final bounded
reopen and full raw reset. Configuration unchanged. No stale stop applies.
Local collector axiom-production-scale-v2-collector-20261107.service ACTIVE,
invocationd5455c8033134f5eac750e1661d5e971; older collectors deliberately stopped.
Hard remote poweroff remains2026-11-08T23:35Z; normal verified-copy shutdown
is earlier. This is an active test, not a completed24h PASS.

Local next: finish/test runtime logging SIGHUP reload (only level/slow threshold,
all other settings rejected and existing sink retained). Files logger.h/c.h,
logger.cpp/c_api.cpp, server config/logging/daemon and directed tests edited.
Then refresh packages with qualified WAL+logging core and continue remaining
production work. Existing packaging-v2 is stale for these new changes.
Legacy-format interruption checks remain lower priority per user steering.
Parent production objective remains OPEN. No commits/pushes/subagents.

2026-11-07T01:37:44.562491+00:00: USER STEERING AND ACTIVE RECOVERY FIX.
User changed remote campaign to a few hours at1B then grow sameDB to5B,
possibly10B; machine budgetstill1-2days. Also approved continuing local current-
format recovery, then remaining production work. Legacy format upgrade crash
checks are explicitly lower priority; do NOT resume that proposed task first.

Original24h A fullyloaded1B then ran~349s/~539Mops at~1.548M/s before authorized
schedule handoff. Old exactunitPID49341/start552825/invocationa743062c1cfc47abaee4dcfbdb83a548
stopped via bench/stop_tracked_ycsb_run.sh atrequest2026-11-07T01:28:53Z.
RawDB preserved as SAME lifecycle. Originalpartialrun/archive SHA checked local
remote-production-v1/production-evidence.tar.gz; stop-for-scale.json overrides
controller's expected SIGTERM FAILED state. Do not call partialrun24hPASS.

ACTIVE remote replacement: /home/ubuntu/axiom-production-scale-20261107,
user unitaxiom-ycsb-eval-static-production-scale-20261107.service,
PID63219/start618044/invocation649c9a745e324fb7a7ff24efce9b32f1,
started2026-11-07T01:29:13Z. Worker63236 startedhandoff-verify01:29:14Z.
Same original1B namespace/rawNVMe2 remote serialAWS852839EEBB55A42C8.
Stageplan:10kreadhandoffcheck,3hA1B,4BnormalINSERTs->5B,then capacitydecision;
10B requires room for projectedallocateddata+fullcompactionoutput+observedoverhead
withinexisting2TiB; ifnot,continueA5Bforrest24hcampaign. Final10kreadreopen,
postrunfullphysicalreset. No engine/configchanges forscale.
Existing timedphase driver gained explicit phase.resume=true opt-in; defaultfresh
pathunchanged, no reinsertion. Directedguards/64bitfrontier andnative1000+4000
insert/reopen/all5000readfixturePASS. Binary81db9315bfc355758a017a783363dea30ffa69f75d8082c7bc567fd0d02ec233.
Local newcollectoraxiom-production-scale-collector-20261107.service active,
invocation0f830bf6b28f49ca915668b32210fa13; oldcollector stopped deliberately.
Both root-level hardpowerofftimer2026-11-08T23:35Z andnormalcopied-evidence-poweroff
remainactive. Oldstoprequest neverappliestonewunit.

CONCRETEBLOCKER: handoffreopen spendsminutes beforeforegroundwork onretainedWAL
validation/replay. Catalogshows2WALfiles total299352064bytes. Readonly GDBstack
in remote-production-v1/scale-v1/reopen-stack.txt identifies thread63241:
WalFlushCoverage::ValidateRetainedLogs -> wal_frame::Read -> File::ReadAt
32-byteheaders/recordpayload -> storage::pread -> rawpool4KiBbounce ExactIO.
9.56GBphysicalreads/2.28Msyscalls observed for~299MBWAL, laterRSS~1.7GiB.
This is not completed workload time. Debugger copiedwithprivate libraries;
no remotehostpackage upgrades orbenchmarkconfigchanges.

FIX IMPLEMENTED locally, building/qualifying before remotehandoff:
include/wal_frame.h,src/wal_frame.cpp: additive5argRead withboundedsequentialcache;
existing4argsymbol preserved; rounddownfromcallerreadallowance/filelength.
src/wal_flush_coverage.cpp andsrc/database_wal.cpp pass EXISTING configured
wal_max_bytes_threshold (65536representative). Checksums/callbacks/tailrepair
semantics unchanged; no TRLMap/hotwrite/defaultconfigchange.
Newtests/test_wal_read_buffer.cpp + CMake registration; tests/fuzz/wal_frame.cpp
buffered/unbuffered differentialoutcomes+callbackdigest,100kinputsplanned.
root/wal-read-buffer-v1/build-status.json PASS; nativearchive/ycsb ready.
DirectedtestPASS1,977,051bytes:20,003directreads->31bufferedreads; exactinput
once, identicalrecords, shortreads/EINTR andchecksumrejectionPASS.
Qualification exec11067 ACTIVE: native WALtail/coverage/replay + Directory/pool
SIGKILLmodel + focusedClang100kASanUBSan differentialparserinputs. Firstattempt
onlytestlinkfailed because oldtestobjectabsent; failure retained, testobjectsnow
compiledexplicitly; directedPASS reused, no repeated broadsuite.
NEXT: reap11067; fixanyactualfailure; qualify anddeploybufferedreader intoNEW
sealedreplacementbundle/unit, guardedstopexactcurrent63219 onlyifstillneeded,
preserveDB/evidence. Verify actualsame1BstartupI/O/recovery and3hloadstage start,
then continue current-format recovery/server/release productionparent (OPEN).

2026-11-07T01:18:48Z: USER AUTHORIZED IMMEDIATE PRODUCTION LOAD; replacement launched.
The previous sequential small reliability fixture was explicitly stopped by user
direction, NOT completed for 24 hours and NOT an unexplained test failure.
Old unit axiom-longterm-20261106-v1.service, PID6231/start98458/invocation
451bb30788e4456db0c8a6a9190ac36c: stop request2026-11-07T01:09:59Z, stopped
01:10:57Z. 28,747steps/155cycles,2successfulcrash-reopens,1saved-copy check.
Archive copied locally at root/remote-longterm-v1/small-run-evidence-v1.tar.gz,
SHA51907a94cb107a2ddc942b4bb5e769e3f4437284997bc4f346dac809e166b7b3.
The old stop request MUST NOT apply to the replacement.

New remote production lifecycle: 54.175.191.160,
/home/ubuntu/axiom-production-20261107; user systemd unit
axiom-ycsb-eval-static-production-24h-20261107.service; PID49341/start552825,
invocationa743062c1cfc47abaee4dcfbdb83a548; launch01:18:21Z; worker49588/start553529.
Raw /dev/nvme2n1 remote serialAWS852839EEBB55A42C8: full physical discard
3,750,000,000,000bytes and empty 2TiB format verified PASS before loading.
Logs/reports/builds on separate root EBS. Exact accepted A configuration/env,
1B records,16loadclients,96runclients,50/50reads/updates,zipfian,120Bvalues.
Existing unmodified phase driver phase.schedule=A:86400000, insert_budget0,
seed20260925 runs continuously 24h after fresh load; phase metrics differ from
legacy count-based benchmark, so no claim of exact throughput comparability.
No forced-crash schedule in this production workload. End checks: complete
24h/count/error validation, native read counters, single10kread clean reopen,
post-run full raw reset. First failure preserves raw DB, no automatic test retry.

Binary5cb4bcfcae931a520474de3ec10dd4818fa9c30ed91d84197cfbc0fe5d31b156:
accepted unchanged YCSB source freshly compiled at existing O3 settings against
namespace-v1 headers and qualified decoder-fix enginearchive
abe418f8a56b7ac9417edf363b87f48ad10a54148e3880505907198aec3fed38.
Matching qualified dependencies/Rinne, native CPU profile unchanged; bundled
exact tested liburing. Formatter original sealed inputs verified before relocation.
Local evidence/tooling/build/config receipts: root/remote-production-v1/.

Actual lifecycle mechanisms running: remote persistent user unit (linger enabled),
30hservice cap; local user unit axiom-production-collector-20261107.service,
PID3791525/invocation4487d8deca6b47d2b86c53d547b944ff, polls every60s and copies
live evidence every5min. On completion/failure it retrieves final archive,
verifies SHA and boot/bundle/service identity, records copy receipt and schedules
remote poweroff +1min. Remote fallback timer axiom-machine-budget-20261107.timer
powers off2026-11-08T23:35:00Z (<48h from original boot), no auto extension/retry.
Remote boot_id1c3834c2-4be0-438f-bee2-461000fa01fe.
At01:18:38Z load44.18M records /9s (~4.91M/s provisional), no error.
Next action: monitor 1B load completion/24h workload start; then assess complete
run evidence, resource trends and final verification when collector finishes.
Parent production objective remains OPEN; launch is not a 24-hour PASS.

2026-11-07T01:04:50.304339+00:00: USER RUNTIME CONSTRAINT: remote machine should run
for only about one or two days. Do not plan two sequential 24-hour campaigns plus
setup, or extend/retry automatically beyond that budget. User asks whether the
small reliability run leaves production-load testing outstanding: yes, its
sequential 16-key correctness driver is not sustained production-load evidence.
The plan requires one 24-hour mixed reliability run, not two mandatory 24-hour
runs. Recommended scheduling is to preserve this bounded small-run evidence and
prioritize a single representative long run within the total machine budget;
this recommendation has NOT stopped/replaced the existing run. No new stop
request, production-load launcher or instance-shutdown schedule exists yet.
At2026-11-07T01:03:24Z the active small run had elapsed1.013h,25587steps,
2verifiedcrash/reopens,1verifiedsavedcopy, stateRUNNING. Unit/MainPID/invocation
remain axiom-longterm-20261106-v1.service/6231/451bb30788e4456db0c8a6a9190ac36c.
Remote uptime4631.75s then (~1.29h). Production-load preparation must preserve
validated settings/rawNVMe2/full reset/artifacts elsewhere, bound data growth and
include load/verification time in the budget. Process completion alone does not
stop cloud-instance billing; never claim a shutdown is scheduled without one.

2026-11-07T00:39:05.671324+00:00: Current production-test delivery and package refresh PASS.

1. Concurrent combinations: root/concurrent-model-v1/assessment-v1.json accepted;
   8 cases, 128 rounds, 1,038 complete snapshot observations, replay and four
   registrations/wrapper passed. No production engine change. Exact scope above.
2. Complete-file inputs: root/file-input-model-v3/assessment-v1.json accepted;
   Directory/pool x seeds17/29, 200 iterations per format, WAL/rmeta/rdel/registry/
   OPTIONS. Actual readers report required corruption errors, preserve checked
   output state and inputs, enforce complete WAL prefixes and reject oversized
   checksummed lengths. v1 original pool fixture write failure retained; v2
   persisted each replacement before reuse and passed; v3 additionally checks
   exact metadata corruption error and passed. No pool-size/settings change.
   Executions59574 failure,98830 v2 PASS,15051 v3 PASS,60323 registration PASS reaped.
   Four concurrent + two file CTest registrations and pool wrapper PASS at
   file-input-model-v3/registration-v1/status.json.
3. Complete WAL generated-input target: root/parser-tests-v1/wal-v1/assessment-v1.json
   accepted,100000 inputs with coverage/ASan/UBSan, strict and tolerant-tail
   policies. Actual parser with test-only read-only memory file; real backend
   reader tests are separate above. Exec55345 reaped0. Remaining full-file
   coverage-guided targets, historical metadata versions and arbitrary API/history
   coverage remain OPEN; no full-production-complete claim.
4. Current local packages: root/packaging-v2/status.json PASS. Daemon relinked
   from unchanged qualified server objects against the previously qualified
   varint-fix archive (SHA abe418f8a56b7ac9417edf363b87f48ad10a54148e3880505907198aec3fed38).
   Exact input/link receipt root/package-varint-link-v1/status.json; original
   namespace build and packages unchanged. Exec41972 relink/21022 packaging reaped0.
   New 0.1.0+local20261107 tar/deb payloads identical after extraction; relocated
   loader and installed shell/daemon restart integration PASS. Daemon unchanged
   size7,322,800bytes. TarSHA0aae7bcf0cad53447dd34f1744b9ff11b7b6e385e18d291a79cd38b1699f455c;
   debSHA3d48cce20eb12ed989372659946c546bce6ccb3d818b35a7dee74a4131f111c7.
   Native CPU/Ubuntu runtime profile preserved; unsigned/unpublished local builds.

Remote long-run still RUNNING: 15394 operations,
83 cycles, 1 verified crash/reopens,
0 saved-copy checks as of 2026-11-07T00:38:47.891099+00:00.
Host54.175.191.160, unitaxiom-longterm-20261106-v1.service, MainPID6231/ticks98458,
invocation451bb30788e4456db0c8a6a9190ac36c; current worker25250.
Expectedfinish2026-11-08T00:02:39Z. First scheduled recovery passed. No stop request.
The service continues independently of SSH; it stops and preserves first failure.

Parent production plan remains OPEN. The requested bounded concurrency extension
and subsequent file-input/package tasks are delivered. Remaining acceptance:
finish remote24h and assess resource trends; complete broader parser/model/power-
loss/upgrade coverage as recorded, plus server settings/certificate lifecycle and
wider release work. Preserve existing benchmark evidence and profiles; no blanket
A/E or sanitizer rerun. No commit, push, host install, raw-device change or subagent.
Docs updated in model-testing.md and tests/fuzz/README.md. Source checks and
whitespace checks passed. Next execution must retain the active remote identity
and continue the outstanding production work without reopening completed tests.

2026-11-07T00:27:40.976687+00:00: Bounded concurrent transaction combinations delivered and accepted.
Evidence root/concurrent-model-v1/assessment-v1.json: 8 Release cases, 128 rounds,
1,038 complete snapshot observations, seeded program replay, four CTest
registrations and pool wrapper PASS. Build/test exec37105 and registration72495
reaped0. Live tests/test_model_concurrent.cpp, run_concurrent_model.py and CMake
entries reuse unchanged shared model fixture and qualified parser-fix archive.
No production engine/settings/performance changes. Tests combine competing and
independent commits, reads retained after savepoint rollback, pessimistic versus
optimistic validation, cross-family mutations, snapshots, ordinary range/batch
writes, flush/compaction and clean reopen. Full arbitrary-history/stress coverage
is not claimed; existing transaction benchmarks and focused tests remain valid.

User explicitly says continue delivering, no audit loop. NEXT already started:
complete-file input correctness tests for WAL recovery, run metadata/range
sidecars, registry and OPTIONS. Reuse existing focused corruption cases; extend
with seeded malformed/truncated files and verify outputs/input immutability.
No new engine fix hypothesized. Remote 24h test remains active under unit
axiom-longterm-20261106-v1.service on54.175.191.160, MainPID6231/ticks98458,
invocation451bb30788e4456db0c8a6a9190ac36c, expectedfinish2026-11-08T00:02:39Z.
Last observed7809ops/42cycles without failure at00:20:47Z. ParentproductionOPEN.

2026-11-07T00:03:31.073487+00:00: THE REMOTE 24-HOUR DATABASE RELIABILITY TEST IS RUNNING.
Host ubuntu@54.175.191.160; unit axiom-longterm-20261106-v1.service;
MainPID 6231, controller start ticks 98458,
invocation 451bb30788e4456db0c8a6a9190ac36c; worker PID 6234.
Service started Sat 2026-11-07 00:02:37 UTC.
Workload began 2026-11-07T00:02:39.099874+00:00; expected finish about 2026-11-08T00:02:39.099874+00:00,
plus the final operation/verification/close. No stop request exists.

Remote root /home/ubuntu/axiom-longterm-20261106:
- bundle/ contains the sealed worker/controller and tested liburing runtime.
- long-run-v1/status.json and events.jsonl track progress; worker-NNNN.log retains
  each generation's engine output. controller-long-v1.log has concise progress.
- launch-long-v1.json records exact argv/environment, unit and process identity.
- Restart=no: a failure is retained and stops execution; SSH disconnect is safe.

The fresh short-check-v2 passed 1,312 operations in seven cycles, two actual
SIGKILL/reopens, one saved-copy verify/open, and final model/close checks.
Original incomplete 45-second check remains FAILED and preserved. SSH exec30831
was reaped exit0; long-service launch exited0. First long-run cycle has completed
without mismatch; first-progress.json retains that observed running status.
The 24-hour result and resource trends are NOT yet accepted.

Scheduling: duration86400, crash1800, saved-copy3600, command timeout180,
seed103, ops200, keys16, snapshots2, values12000, cycle period1. This remains the
established small correctness fixture (256 MiB file-backed pool), not a 1B/raw
performance test. Database/allocator/worker/routing/memory/compaction settings
are unchanged. Remote raw NVMe devices remain untouched. This host is free for
remaining development; no local benchmark or sanitizer campaign is running.

Local evidence root /mnt/nvme1/axiom-production-continuation-20261104:
remote-longterm-v1/assessment-v1.json accepts only the short remote check and
records the active service; launch-long-v1.json and both short-check logs/status
are preserved locally. parser-tests-v1/assessment-v1.json accepts the bounded
parser fix/checks; registration-v1/status.json accepts current CMake generation.
Usage/scope docs updated: docs/production/model-testing.md and tests/fuzz/README.md.

Parent production plan remains OPEN. Next actions: inspect the exact active
remote unit/status as needed, preserve its final result and review RSS/file/space
trends after completion; a failed result requires investigation with original
artifacts retained, never automatic rerun. Independent development can continue
with remaining file-parser coverage and service/release work. Reuse accepted
A/E evidence and avoid blanket rebuild/sanitizer campaigns. No commits/subagents.

2026-11-07T00:01:34.079869+00:00: Remote reliability setup is active on ubuntu@54.175.191.160,
root /home/ubuntu/axiom-longterm-20261106. The supplied private-key file was found
at /home/ubuntu/axiom-longterm-keypair.pem and is mode 0600; no key contents are
recorded. CPU model/count/flags and main runtime libraries match; the existing
qualified liburing is bundled because the remote installed version differs.
Bundle manifest and loader checks passed. No remote raw device was formatted or
used. This is the existing small pool-file correctness fixture, not a 1B run.

Local artifact root /mnt/nvme1/axiom-production-continuation-20261104:
- parser-tests-v1/assessment-v1.json accepts four 100,000-input parser checks and
  the uint32 varint overflow correction, with seven native checks. The one-byte
  path's machine code is identical. No new A/E performance claim. Complete file
  parser coverage remains open.
- parser-tests-v1/registration-v1/status.json PASS: current CMake generates the
  long-test and upgrade executables and registers varint_bounds; random-input
  targets remain OFF by default. Configure only, no broad test/build rerun.
- remote-longterm-v1/short-check-v1 FAILED its required-event check: the 45-second
  schedule ended after two cycles and one successful crash/reopen, before a
  saved-copy check. Original status/logs retained; no data mismatch observed.
- Fresh remote short-check-v2 is running via local SSH exec30831: duration180,
  crash60, checkpoint90, timeout180; unchanged fixture/binary, seed103, ops200,
  keys16, snapshots2, value12000, cycle period1. First crash/reopen and saved-copy
  verification passed; awaiting final close/status.

Next execute prepared remote launch-long-v1.py ONLY after short-check-v2 passes.
It verifies bundle hashes then starts axiom-longterm-20261106-v1.service for
86400 seconds, restart checks every1800 and saved copies every3600, output
long-run-v1, exact fixture unchanged. No long service has launched yet. It runs
independently of SSH and stops on first failure; no automatic retry. Capture
unit/MainPID/start ticks/invocation/start and expected completion in next entry.
Parent production plan remains OPEN; no benchmark stop request, no commits or
subagents. Main-machine raw NVMe2 remains untouched. Plain-language progress
updates continue; this is ordinary database reliability work.

2026-11-06T23:42:25.755182+00:00: USER STEERING: use plain language; stop unexplained jargon. User proposes separate SSH machine for24h reliability test so thishostremainsavailableforotherdevelopment. AGREED: no24h testhere; no remotemachinecreated/connected orhostdetailsprovided. Continueotherproductionworklocally. Longtestplacementmustpreservethisdirectionthroughhandoffs.

Long-running testworker/controller prepared and shortlifecyclechecksPASS atroot/model-soak-v1/assessment-short-v1.json. Live tests/test_model_soak.cpp,run_model_soak.py;frozenbuild-v2testbinary+controller. Directory45.53s/2428ops andpool47.43s/2986ops,each2SIGKILL/reopens+2checkpointverify/opens,allmodelchecksPASS. Build5786/70678 andruns70270/36053reaped0. Shortresultsnot24hqualificationorproofRSSflat. Noactivejob, no benchmark/stoprequest;rawNVMe2unchanged. Needfinishdocs/configurechecknewsoaktarget/legacyupgrade target later; enginearchiveunchanged. NEXT independentwork: parser malformed-input testing (productionplan6.6), tools/compiler absent; UbuntuClang21package metadata saved root/parser-tests-v1/toolchain/packages.json, no downloads/install yet. Need isolatedextractionoffNVMe2, focusedparser-onlyinstrumentation; donotrunexcludedexacttargets database_nowal_rotation,fuzzer,zstreamtest. Initial fourcandidateparserareas: varint32/64, recordtags/pageheaders, WriteBatch; no fileswritten yet. NoCybersecurityframing—ordinaryDBcorrectness.

2026-11-06T23:31:11.596933+00:00: Pinned-main legacy upgrade PASS/accepted at root/upgrade-main-v1/assessment-v1.json. Exact 2acfe68e0e8397decf969c46c7cfc0e9e1d6255b built Release O3, jemallocOFF; old/current probe fixture settings matched before DBcreation. Each Directory/pool-file fixture has1Moriginalkeys andrecordedper-keychecksumlist;oldverifyPASS,currentall-originalverify+updates/additions+CompactRange+allv2record/pageformatinventory+1,001,000keyreopenPASS. Preservedgoldenfiles/checksumsSHA256unchanged. Oldbuildexec61806reaped0;probe-v1linkfaileddueinheritedCLItestobjects,probe-v2reusedcompiledoldprobeandcorrectstorage-targetlink;28563reaped0. qualification-v1runnerJSONlogparsefailedpreDB,correctedqual-v2allPASSexec18952reaped0. Nativecurrentarchiveunchanged. Live tests/legacy_upgrade_probe.cpp,run_legacy_upgrade.py;CMakelegacy_upgrade_current added. Scopeonlylegacy nativekeyspace,cleanclosedmultitierfixture;notpublicCFmigrationorinterruptedmerge/openL0crashfixture. Next executable task: mixedsoakworker/controller withboundedcycledgeneration,periodicSYNC+SIGKILL/reopen, hourlycheckpointverify+open,andRSS/file/space telemetry; qualifyshortschedulebefore24htrackedrun. FullproductionparentOPEN. Noactivejob/stoprequest;NVMe2untouched.

2026-11-06T23:22:00.361113+00:00: Bounded WAL page-loss model accepted at root/model-random-v1/power-loss-v1/assessment-v1.json. 18 Directory/pool-file batch/transaction cases (drop/subset/tear; pool dirty-sync boundaries1/2) allPASS;3 independent overlay contract modes retaincompletedsyncacrossdescriptoralias/partialpagewrites;25 model/crash/powerloss CTestregistrations and2newwrappersPASS. Executions99189build,74285qualification,81645overlaycontract,83613registration allreaped0. Test-only linker wrappers in tests/support/power_loss_overlay.*; no productioncode/configchanges. Documentation docs/production/model-testing.md states exactboundedcoverage,unsupportednamespace/flush/io_uring-write/full-devicecoverageandremaininglarge-seed/fuzz/upgrade/soakgates. Minimizernonreproductionstate corrected,syntaxchecked;notqualifiedagainstobservedenginefailure. ParentOPEN. NEXT productionqualification: pinned-main upgrade fixtures and parser-fuzz/mixedsoak support; reuseexistingchecksumcompatibilityevidencewhereapplicable,donotclaim itcoversmain2acfe68 or24hsoak. Noactivejob/stoprequest, no rawchanges.

2026-11-06T23:15:12.591390+00:00: Process-crash model bounded qualification PASS/accepted at root/model-random-v1/crash-v1/assessment-v1.json. Six SIGKILL cases (Directory/pool-file; acknowledgement counts 1/7/31), exact mixed trace replay, CTest six registrations and crash wrapper all PASS. Build exec75115, qualification93238, registration45559 reaped0. Shared tests/support/model_fixture.h retains prior model behavior, extends existing-open constructor; test_crash_model.cpp checks legal atomic prefix >=last acknowledged synchronous write and <=last submitted operation. Parent drains acknowledgement pipe after SIGKILL, verifies actual signal; no partial batch/commit accepted. No native engine rebuild/settings change or benchmark repeat. NEXT implement test-only power-loss overlay at physical write/sync boundaries for bounded WAL batch/transaction recovery on Directory/pool-file, explicitly separate from namespace/flush/full-device coverage. Production parent remains OPEN: broader model seeds, power-loss, upgrade/fuzz/soak and service/release work. No active job or stop request; NVMe2 untouched/empty.

2026-11-06T23:05:40.917858+00:00: Mixed public-API model harness bounded qualification PASS/accepted atroot/model-random-v1/assessment-v1.json. Live tests/test_model_random.cpp +tests/run_model_fixture.py +4CTestregistrations added. Frozen test_model_random-v1.cpp built/linkedagainstunchanged namespaceReleasearchive (build-v1.json;exec55290reaped0).8cases x202ops allPASS (Directory/pool-file x WALon/off x normal/streamed routing), qualification-v1/status.json;exec46060reaped0. Fulltrace replay andPythonwrapperPASS, configure-onlyCTest4registrationsPASS atregistration-replay-v1/status.json;exec3709reaped0. No native rebuild/config/perfclaim. Testincludesbinary/emptykeys,point/multiget,seek/forward/reverse,boundedpinnediterators,snapshots,put/delete/range/merge,crossCFatomicbatchserialization,optimistic/pessimistictx/savepoints/abort,catalogdrop/recreate,flush/compact/reopen. No mismatchfound. tests/minimize_model_failure.py PREPAREDONLY, exactsameerror boundedddmin, requiresrecordedfailure; notexecuted.

NEXT implement process-kill model gate reusingtest-onlyreference helpers. Parentforks beforeDBopens;childreports BEGIN/ACK foratomicwriteprograms;killafterselectedackcount,drainallreports;reopen mustmatchlegalmodelprefix >=last acknowledgedSYNC and <=lastsubmitted(opcanbeunacknowledged). Preserveallacknowledgedsynceffects/atomicbatch+commit; distinguishin-flightunknown outcome fromrollback. Filtertrace tosinglemutations/crossCFbatches/transactions (catalog crash boundaries alreadytargeted separately). ExistingcorrectnessfixtureoptionsandDirectory/poolfile only; no rawNVMe/benchmarkchanges. Needfactor modelhelpersinto tests/support/model_fixture.h withoutbehaviorchanges andadd test_crash_model.cpp,qualifyfocusedgate. Fullpower-loss/upgrade/fuzz/soak and wider service/release work remainOPEN. No activebuild/test/benchmarkorstoprequest currently; no commits/subagents. Continueupdates40-50s andauthorizedwork.

2026-11-06T22:53:37.657272+00:00: Shell accepted at root/shell-v1/assessment-v1.json;27SDK/shellcontracts+installedentrypointrealdaemonrestartPASS;READMEusagecomplete. LocalReleasepackagingQUALIFIED atroot/packaging-v1/status.json,exec66065reaped0. Tar/debidenticalpayloads;relocatedRPATH/privatecorrectedgrpc+actualshellDBrestartPASS. Daemon7322800bytes (~6.98MiB),tar6037709bytes,deb4780970bytes. Buildscriptlive server/packaging/build_package.py+README;nativebinaryreusedO3DNDEBUG/marchnative,settingsunchanged,norebuild/hostinstall/serviceactivation. ArtifactsunsignedlocalnativeCPUUbuntu26.04packages; portablebaseline,RPM/OCIexecution,fulllicenseSBOM/signing/publicdistribution remainOPEN. No repositorylicensefound; doNOTinventone. Scripts/SDK/internalpackagingdeliveryisnotfullproductionqualification.

Parent OPEN. Completedcurrentsequence:parallelverifier/importstall,OP4,OP5qualifiedA/Ewithretainedcaveats,namespaces,Python/GoSDKs,shell,localtar/debpackaging. Remaining servicecertificate/configlifecycle and wider release work retained; next engineeringgate mixed-operation reference-model/crash/upgrade harness (plan6.2-6.9), no blanket sanitizer or benchmarkrepeat. Readplanrequirements beforeimplementation; existing targetedtests don'treplacecombinedmodel orpower-loss/24hsoak. No benchmark/stoprequest;NVMe2empty,logs/source/buildsNVMe1; no commits/subagents/configchanges. Continueupdates40-50s.

2026-11-06T22:49:47.191717+00:00: Python/Go SDKs ACCEPTED at sdk-preparation-v1/assessment-v1.json and applied29filesunderliveclients. Python21contracts+realRPCrestartPASS;Go11top-levelcontractchecks(plus7scanvariants),gorace,vet,realRPCcrash/restartPASS; exec6159reaped0. BindingregenerationexactPASS atdelivery-v1/regeneration.json. Native/serverdocsupdated. Nextaxiomshimplementedlive (shell.py/shell_state.py,entrypoint,6focusedtests,shell_integration.py). Shellqualification-v1PASS viaqualify-shell-v1.py,exec30397reaped0:27SDK/shellcontractchecksandinstalledentrypointactualdaemonrestart/scriptfailure/receipt/txn/namespacesPASS. Wheel/mnt/nvme1/axiom-production-continuation-20261104/shell-v1/qualification-v1/dist/axiom_native_client-0.1.0-py3-none-any.whlsha192ded03c5d7406371191a9722be9e025814eb2234848091592c26c989742e3a. ShellREADME/assessmentpending; coreSDKqualificationpreserved, liveclientsmanifestnowextendedbyshell.

ACTIVEworkpackagingqualifiednamespaceReleasebinarywithoutnative rebuild. ReleaseO3DNDEBUG,marchnative,userallocatorprofileunchanged. Existingservercmake_install.cmake installsaxiomd+correctedprivategrpc+proto with$ORIGIN/../lib/axiom. Needfreshartifactprefix,stripcopies,recordexactlibraryclosure/packageconstraints,relocation+shellintegrationtest,tar/deb; nohostinstall/deploy. dpkg-debavailable,rpmbuild/dockerabsent(toolinggapnotengineblocker). Parentproduction/evaluationOPEN; no benchmark/stoprequest/configchange/commits/subagents. Continueupdates40-50s.

2026-11-06T22:38:33.402114+00:00: Namespace administration ACCEPTED at root/namespace-administration-v1/assessment-v2.json:20Release/20ASan/20TSan(18native+2privateRPC)PASS; completion-v3PASS22:34:10Z exec41923reaped0. Original runner failures retained, no rebuild/config/native changes. Python SDK qualification PASS at root/sdk-preparation-v1/python-v3/status.json:21contractcases +actualdaemon mTLS/binarydata/batches/scans/transaction staging/commit/restart/namespace ID/retry tests. Wheel built and tested from installed artifact. v1failedhostensurepipabsent; v2isolatedbootstrap/build/20contractsPASS thenintegration caughtTX IDlength64vsactual32; v3correctsclient+fixtureandaddsregressiontest. Bothfailurespreserved. No native edits. Go SDKsource now client.go/session.go/scan.go/transaction.go+go.mod staged; generatedbindings/tests/depsqualificationpending. Pythonpackage notyetappliedlive. NextGo qualification, SDKdocs/integration/application, then shell/packaging/rest. ParentOPEN; no benchmark/stoprequest/configchange/commits/subagents.

2026-11-06T22:33:38.302043+00:00: Namespace Release20/20 and ASan20/20 PASS. Original TSan configure/build succeeded, then runner failed before tests because loader.audit received uring['path'] instead of complete path/SHA identity. Original FAILED tsan-v1/qualification-v1/completion-v2 preserved; exec63862 reaped1. No native source/config/build changes. New qualify-namespaces-tsan-v2.py continues exact original binaries with corrected helper argument; tsan-v2 tests active (15/18PASS at22:33Z). ACTUALLY ACTIVE finish-namespaces-v3.py PID3695765/ticks441471068/exec41923, started2026-11-06T22:31:48.921178+00:00; completion-v3/status.json. Then prepared rpc-tsan-v2/script.py (BUILD remains tsan-v1/build, evidence tsan-v2+qualification-v2), assess-namespaces-v2.py. No namespace acceptance yet. Continue without rebuild/full-suite rerun; preserve failures.

SDK preparation only: staged Python session/transaction/scan retained-receipt implementation, 20 contract cases, exports/pyproject, shared clients/tests/daemon_fixture.py and Python real-RPC/restart integration.py prepared and AST parsed; not generated/installed/executed/applied. Module base github.com/Virtue-innovations/axiom-cpp/clients/go; Go implementation pending. Execute SDK dependencies/generation/tests only after namespace acceptance. User asks continue prod plan; acknowledged already active. Parent production/evaluation OPEN, next namespaces->Python/Go SDK->shell/packaging->remaining plan. No benchmark/stop request; rawNVMe2 empty, all artifactsNVMe1; no config changes/commits/subagents.

2026-11-06T22:19:31.343882+00:00: OP5 independent ownership ACCEPTED with pressure-snapshot candidate at root/performance-op5-ownership-ae-v1/assessment-v1.json (sha aee1647003d29657a26d083a6a10389f596ff14a470546c2777370f3290b54d7). OriginalpoorOP5benchmarkattemptNOTaccepted/relabelled. Acceptedcandidate source root/op5-e-regression-v1/pressure-snapshot-v1/source-v1 manifestbbe45aa4d29edc921750d8314d79552987d5a1f370d973479509c10b381a1d9e. FullOP5correctnessreused +24focusedpressure/7ReleaseintegrationPASS. CandidateAfinished22:17:56Z fullnative/reopen/fullphysicalrawreset/permissionsPASS, exactunitinactive/MainPID0/exit0. A1560850/s640.677s vs1557570 (+0.2106%), load3898650/s256.499s(-0.7530%rate),native+0.0997%,RSS2364880KiB(-0.9773%),BPEexcl10.2032491(-2.6027%),FPR6.5773%vs6.4729%,false72454vs71724,cleanup2.01682s. E182071/s/404064808960physicalscanbytes/RSS2103376KiB/BPE9.23662228 nearbaseline aspriorentry. Candidatecomparisonroot/op5-e-regression-v1/candidate-ae-comparison-v1.json. all_axis_no_regression_claim=false,parentfalse: retainEmaxscan1.092616s, slightlyhigherA FPR, historicalcleanupandrunnercaveats; no exactpressure-arithmeticcausalityclaim. UserlatestEreasonable,maybecompactiontiming; doNOTinsertextraE/controlcycle.

ACTUALLY APPLIED namespace22-fileoverlay viaapply-namespaces-v2.py22:18:46Z; inheritedacceptedcandidate (pressurefixpreserved). Frozennamespace source-v1 manifest01239bf4e7a78bdc0dd632931ad4d26a649a905b7b757f049b0e71a91a44fff9, capture-v1.json APPLIED_NOT_YET_QUALIFIED. Liveoverlayapplied, NOTaccepted yet. ACTUALLY ACTIVE finish-namespaces-v2.py PID3634709/ticks441392714/exec63862, started2026-11-06T22:18:45.557566+00:00, phase native. Nativecontrollerqualify-namespaces-v1.py PID3634714/ticks441392847, currentlyReleasebuild. Scope20focusedRelease/ASan,18nativeTSan+2privateRPC; nofullsuite/YCSBrepeat. ControllerthenRPC/assessautomatically. Monitor40-50s; iffailurepreserveexecutedattempt/frozeninputs, fixspecificissue andcontinue; don'tstopatsubtask. No benchmarkactive, NVMe2empty/root:disk0660, no stoprequest.

Next finishnamespacequalification/assessment, thencompleteSDKs/shell/packaging andrestproduction/evaluation. SDKpythonstageddraft remainsincomplete; priorcontracts/dependencyplansunchanged. ParentOPEN; no commits/pushes/subagents. Noheavyindependentworkbesideactivebuild/tests; lightpreparationpermitted.

2026-11-06T22:05:48.579135+00:00: Candidate E pressure-snapshot-e-v1 COMPLETE22:01:15Z, full native/reopen/fullphysicalNVMe2reset/permissionsPASS; unitinactive/MainPID0/exit0. E182071ops/s164.771s (oldhistorical184669:-1.4068%, matchedprofile182460:-0.2132%); physicalscanbytes404064808960/28501569scans=14176.932B/scan (-0.0133%vsold); logical19796.2B/scan,runs2.82822; postloadmergedrecords712498550 vsoldprofile727429824/newprofile971623872. RSS2103376KiB (+0.5374%vsold), BPEexcl9.23662228(-0.06615%), FPR6.0408%/false62307, cleanup1.5957s,reopen13.0921s,native422.8941s. assessment.json accepted_e_candidate=true ONLYadvanceA; parent/all-axisfalse. Caveat maximumscan1.092616s vsold0.11305s/profile0.17026s; p99/p99.9/p99.99 nearbaseline. No causalityproofthatpressurearithmetic causedpriorlayout; userlatest agreesmaybecompactiontiming andlatestEreasonable. No furtherunchangedEcontrolcampaign.

ACTUALLY ACTIVE A1Bload+1Bwork samecandidate/config: unitaxiom-ycsb-eval-op5-pressure-snapshot-a-v1-20261106.service, main3623830/ticks441293975, invocationb820167dd26d4ec281cf34d4a9308452, native3623896/ticks441294932, started2026-11-06T22:02:18.005196+00:00. Packetroot/op5-e-regression-v1/pressure-snapshot-a-v1. Pre-fullrawresetPASS, loadat652.9M/1B170s by22:05:17. No stoprequest. FinishA/reopen/reset/inactive, assessfloor>1.5M plusresource/latency; NOaggregateOP5assessmentyet. Keep40-50supdates andnoheavyworkbesidemeasurement.

PreparedUNEXECUTED root/apply-namespaces-v2.py +finish-namespaces-v2.py: inheritfinalacceptance candidate_source.directory/manifest/manifest_sha256 ratherthanoldOP5source, verifyliveacceptedpressurefiles, thenapply22stagednamespacefiles andexistingfocusedqualification/RPC. Aggregateperformance-op5-ownership-ae-v1/assessment-v1.json must supplycandidate_source andaccepted_op5_ownership_candidate=true ONLYafterAassessment. Oldcontrollerspreserved; executev2 afteracceptance. Namespace/SDKstillstaged/unqualified,parentOPEN. E maxlatencycaveatretainedforproductionlatencywork; don'tturnitintoanotherbroadprofilingloop.

2026-11-06T21:54:10.781225+00:00: Pressure-snapshot candidate qualification complete:24focusedRelease/ASan/TSan +7ReleaseintegrationPASS. ExactbenchmarkbuildPASS21:52:27Z. Originalbuild_and_check.py/receipt retained FAILED solely finalverificationCLI typo exit2; exec76118reaped1. Separatefinish_checks.py/completion.json PASS21:53:32Z verifiessealedbuild/source withoriginalreceipthashes; no build/testrepeat. Frozen source differsqualifiedOP5 ONLY io_account.h +test_io_pressure_lifetime.cpp; otherownershipfixespreserved. Specificweight-normalizationmechanismstillcandidate, notproven.

ACTUALLY ACTIVE representative candidate E: unitaxiom-ycsb-eval-op5-pressure-snapshot-e-v1-20261106.service, main3615657/ticks441241990, invocation512ab05be6ea44f28070a7c3c0f100af, native3615714/ticks441242941, started2026-11-06T21:53:38.156058+00:00. Packetroot/op5-e-regression-v1/pressure-snapshot-e-v1, buildpressure-snapshot-v1/build. Pre-fullphysicalNVMe2resetPASS, phase load-and-run; sealednewrawprobehelpertools, exactbenchprofile. No stoprequest/no heavyconcurrentwork. FinishE/reopen/fullreset/inactive thencomparephysicalI/O/topology/rate/RSS/routing/FPR/cleanup; ifrecoveredvalidateA>1.5M, otherwisecontinueregressioninvestigation. OP5 notaccepted, namespace/SDKgatesremainclosed,parentOPEN. Monitor40-50s.

2026-11-06T21:52:00.043268+00:00: Pressure-only diagnostic isolate-pressure-v2 complete PASS21:48:33Z: E185646/s161.598s,406094438400 physical bytes/28495610 scans=14251.123B/scan,2.8277runs/scan,3finalruns,1idleL0close. Fullreopen/prepostreset/permissionsPASS; unitinactive/MainPID0/exit0. RetainingOP5 transfer/callers/recyclers witholdpressure recoversoldE rate andphysicalbytes, narrowingpressurebranch withoutprovingtheexactmechanism. Comparisonroot/op5-e-regression-v1/component-comparison-v1.json; priorfailurespreserved.

Implemented candidate pressure-snapshot-v1: include/io_account.h samplescappedrawfraction/max tier/foldnumericvalues underregistrationlock, normalizesafterrelease; eachownerretained,caller sumsaturates,exactcapacityratio selection uses128bitproducts, noallocation/configchange. tests/test_io_pressure_lifetime.cpp addsretirementduringcapturedsample anddifferentcapacity/overflowchecks.24focusedpressuretestsPASSRelease/ASan/TSan, sealsPASS. Livechangescaptured intofrozen source-v1copiedfromqualifiedOP5; ONLYthose2filesdiffer. Nootherproductionengineedits. Candidate NOTaccepted.

Build/integratedcontrollerACTIVE pressure-snapshot-v1/build_and_check.py PID3605927/ticks441228477/exec76118, started21:51:23Z. ExactO3/profileverifiedbuildthen7Releaseintegrationtests. KNOWNcontrollerfinalverificationCLItypo(--verify instead of--verify-only --output) detectedafterlaunch; preservecontroller/failedreceipt, letbuild/testsfinish, thenperformseparatecorrectbuilder.verifycompletionreceipt; doNOTrerunbuild/testsforCLIfailure. Nextfresh Eacceptancepacketusesthefixedrawprobehelper, fullphysicalNVMe2resets/unchangedsettings; evaluatephysicalI/O/topology/rate/memorythenAifjustified. No benchmarkactive/no stoprequest. ParentOPEN, namespaces/SDKstagedunchanged. Keep40-50supdates.

2026-11-06T21:42:34.445768+00:00: isolate-pressure-v1 FAILED BEFORE NATIVE: own format triggered transient udisksd PID2269120; immediate fuser refusal. Discard+format completed, permissions restored; original failure immutable. No benchmark result exists forv1. Fixed benchmark lifecycle tool in live bench/raw_pool_lifecycle.py: after own format only, bounded30s wait for observed open users, recording each refusal; every attempt reruns full device guard; all other errors and every pre-destructive check fail immediately. Five focused tests PASS under lock. No daemon/host/engine/config changes. New isolated tools sealed at isolate-pressure-v2/attempt.json; executed old tools untouched.

ACTUALLY ACTIVE retry SAME pressure-isolation binary/build (no rebuild): unitaxiom-ycsb-eval-op5-isolate-pressure-v2-20261106.service, main3596411/ticks441165664, invocation84faf125a19145d28ffa12351aecadb1, native3596469/ticks441166617, started2026-11-06T21:40:54.894225+00:00. Packetroot/op5-e-regression-v1/isolate-pressure-v2. Pre-reset PASS; native load active. v1 unitfailed/MainPID0. No stop request. Finish E/reopen/reset/inactive then compare physical scan bytes, merged records and topology. Pressure versus transfer cause remains unresolved; OP5 performance unaccepted; parent OPEN. Maintain40-50s updates.

2026-11-06T21:39:43.508242+00:00: First component isolation isolate-io-v1 native E/reopen complete:189743ops/s,158.109s,370682507264 physical scan bytes/28499677 scans,3 final runs and1 idleL0close. Its full post-run discard+format completed but immediate fuser guard caught transient udisksd PID2269120. Original FAILED record preserved. Separate cleanup-recovery-v1/status.json PASS21:35:46Z verifies empty2TiB catalog, exclusive exact device, original reset seals and restoredroot:disk0660; daemon already released device, no host changes. This supports I/O branch without establishing pressure versus transfer or proving causation from one topology.

ACTUALLY ACTIVE pressure-only isolation: root/op5-e-regression-v1/isolate-pressure-v1; unitaxiom-ycsb-eval-op5-isolate-pressure-v1-20261106.service, main3596247/ticks441155879, invocation819cdc30f2134556a2cc3a1f85417e0a, started2026-11-06T21:39:17.030254+00:00. Build PASS21:37:42Z binary9a996c93ac7fe92695d73cd37c2e241340f4f02c081d4d8f32af283f67e52958. Only pressure registration/accounting restored to OP4; OP5 caller tracking,recyclers,explicit transfer ownership retained. Isolated source, NOT production candidate. Exact validated benchmark settings/full physical rawNVMe2 pre/post reset; no sanitizer repeat or heavy concurrent work. No stop request. Monitor40-50s, finish lifecycle, compare physical scanbytes/post-load merge work/topology before throughput. Then identify and fix ownership-preserving cause; do not declare OP5 accepted on diagnostic. Parent production OPEN; namespace/SDK staging unchanged.

2026-11-06T21:28:43.537854+00:00: isolate-io-v1 build COMPLETE PASS21:26:16Z, exec9324reaped0; build/formattermanifestsPASS. ACTUALLY ACTIVE single-DB diagnostic since21:27:14Z: unitaxiom-ycsb-eval-op5-isolate-io-v1-20261106.service MainPID3585509/ticks441083604, invocation5d064124edac4a0c981b3cba252ffffe, controller3585510, native3585569/ticks441084555. Packetroot/op5-e-regression-v1/isolate-io-v1. PrephysicalNVMe2resetPASS, phase load-and-run; at21:27:53Z130420971/1Bloadin30s. No stop request. This retainsOP5CallerSlack/recyclers withOP4I/Opressure/transfer ONLYin isolatedfrozen source. NOTa productioncandidate, doNOTrestoreknownmultipleDBI/Olimitationslive. Exactbenchprofile, no perf/BPF overheadforthiscausalrun, no sanitizerrepeat.

Next monitor40–50s, finishE30M/reopen/fullphysicalreset/permissions, checkexactserviceinactive, comparephysicalscanbytesandpostloadmergework first. I/Opressure/transfer versus caller/recycler partition decidesnextspecificfix/check; no broaderaudit ornextproductionstagebeforeOP5acceptance. No heavywork besideactivebench. Decisionstateupdated. ParentOPEN; allpriorprofiles/data/caveatsretained.

2026-11-06T21:26:54.524900+00:00: Matched OP4 profile COMPLETE21:18Z, all lifecycle/reopen/fullrawreset/permissions PASS; exactunitinactive/MainPID0/exit0.182460/s164.419s versus historical184669 and OP5profile166747/179.913s. Physicalscanbytes405652549632,28499502scans; final3runs,3optional folds,1idleL0close. OldCPUleaf/kernel reports complete at root/op5-e-regression-v1/profile-op4-v1. Later CPUleafmix, device meanlatency241.66us vsOP5242.54us, meanphysicaldepth115.42vs115.55, 12sclientrunning317.09svs317.18s/blocked622.37vs618.40/runnable241.61vs245.16 essentiallysimilar. Main difference: postloadmergedrecords727429824old versus971623872OP5; producerphases old0.90+5.27+0.27+31.62s vsOP50.61+2.10+14.12+34.56. Extra earlywork delayscheaperscantopology. FirstOP5 stillmorephysicalI/O(+9.69%vsoriginal); profiledOP5+3.19%; remaincentral. No ownershiprootcauseisolated; do NOT dismiss asnoise oracceptOP5.

ACTUALLY BUILDING diagnostic root/op5-e-regression-v1/isolate-io-v1, controllerPID3582379/ticks441071273/execsession9324, started21:25:10Z. source-v1 copies qualifiedOP4source-v3 plus ONLY OP5 CallerSlack/recyclers (5wholefiles incl2tests, selectedrecycler Database.cpp/h hunks). I/Opressureandtransferfiles exactlyOP4; checks/manifest/plan retained. Liveworktree/frozensources unchanged. ExactbenchmarkO3/config reused via build_ycsb_verified; lockheld, no benchmarkactive. Diagnostic ONLY: oldI/O hasknownmultipleDBlimitations; MUSTNOTinstallasfix ordeclareownerqualification. Existingcomponentqualificationreused, nofullsanitizer reruns.

Next executable: wait/reap9324, verifybuild/formattermanifest PASS; prepared isolate-io-v1/run_e.py ASTcheck, then systemd-run unitaxiom-ycsb-eval-op5-isolate-io-v1-20261106.service withWorkingDirectory=packet, StandardOutput/Errorappend:packet/sequence.log, KillModecontrol-group, TimeoutStopSec90, /usr/bin/python3 -B packet/run_e.py. E1B/30M unprofiled singleDBcomponentdiagnostic, exactprofile/fullNVMe2prepostreset. Logidentityimmediately, monitor40–50s. Ifload/postloadextraI/O disappears pursueI/Oownershipcomponent; ifremains pursuecaller/recycler. Do not stopatfailedcandidate or reprofileunchangedhotpaths. Parent OPEN; namespace/SDK staged/unqualified asbefore; no commits/subagents. UseremphasizesgreaterI/Oper scanmustnotgetlostinCPUdiscussion.

2026-11-06T21:12:56.658545+00:00: Requested currentOP5 E profile COMPLETE (profile-e-v1) all lifecycle/reopen/fullphysical reset/permissions PASS21:05:14Z; unitinactive/MainPID0/exit0.166747/s,179.913s,peakRSS2261072KiB; finalized3runs,3optional folds,0idleL0closes. CPU889038samples/lost0, core/RinneFPstacks usable, BPF3windows timings/device maps noerrors. Userstackerrors mainlykernelI/Oworkers, somecollisions; harness/liburing upperFPchains oftenunknown, retaincoverage caveat. WholeCPU reports *-cpu-leaf.txt, kernel-analysis-v1.json, later-e-stack-attribution.json. Offline defaultinline perf reportattempt was stoppedONLYafterbenchmarkinactive dueexpensiveexpansion; cpu-detail-attempt-v1-rejection.json marksoriginal *-cpu-detail.txt unusable despiteinterruptedperfreturn0. New --no-inline --call-graph none reportscomplete. Never claimoriginalreportcomplete.

I/O IS CENTRAL per latestusercorrection. Exactcache-excluded scan bytes from final[axiom-io-foreground]: OP4old404114178048/28501250scans=14178.823B/scan; firstOP5443246686208/28499264=15552.917(+9.6912%); profiledOP5416966025216/28499001=14630.900(+3.1884%). Meanphysicalwave service332.263us/380.105us/341.846us. Logicalpagebytes19831.6/23121.1/20492.2include cache. Evidence root/op5-e-regression-v1/scan-io-attribution-v1.json. Morework+service matters; summedservice not wall. Profilelaterallocator/free18.535%CPU mostlybenchmarkDecode/results, smallerengineMemCursor/HeapEntry; PrepareMemory7.87%, mutex3.079%OrderIndex. No enginefixchosen. Extra optionalmergekeys old~705M versusprofile~965M; load-endstate differs. Needdifferentiate existingtopologyvariation fromownershipeffect, notoptimizeharness.

ACTUALLY ACTIVE matchedOLD OP4 Eprofilecontrol, afterrequestedcurrentprofilecomplete: root/op5-e-regression-v1/profile-op4-v1; unitaxiom-ycsb-eval-op4-e-profile-control-v1-20261106.service MainPID3574019/ticks440986468 invocation58825eb52eef453ea4de24856b37a806 native3574080/ticks440987458. Started~21:11Z. Exactacceptedoldbinarya3bc3993f273bce04c3739e89c858ca345421849720349b908c111e32f731efb, sameCPU/BPFcapture/windows/currenttooling, unchangedvalidatedsettings,fullNVMe2pre/postreset. No rebuild/sanitizers/sourcechanges. This specificcontrol testswhetheroldbinaryreproducesextraI/O/topology/CPUcost; oldhistoricEhasnofullprofile, earlierdifferentbinaryvariationcontrolsinsufficient. Userinformed. No stoprequest. Monitor40–50s, thenfinalize/verifyinactive, generateCPUleafreportsandkernelanalysis forOLD usingnewoutputpaths, comparephysicalI/O/compactionfirst. Do notmarkOP5accepted yet. ParentproductionOPEN, namespaces/SDKstageunchanged.

2026-11-06T20:58:22.479095+00:00: Original OP5 E/A COMPLETE; exact unit inactive/MainPID0/exit0, both native/reopen/full raw reset/permission lifecycles PASS. Final A1547830ops/s vs1557570 (-0.6253%);646.066s vs642.024;RSS2314032KiB vs2388220 (-3.1064%). A meets user's >1.5M threshold; user says A not affected materially. Routing A BPEexcl11.0669815 vs10.4759063 (+5.642%), negative FPR5.2266% vs6.4729%; lower total RSS does not imply equal routing memory. E162001 vs184669 remains UNACCEPTED. Comparison performance-op5-ownership-ae-v1/comparison-op4-v1.json written; NO accepted OP5 aggregate assessment yet.

ACTUALLY STARTED requested CURRENT E profile20:57:19Z: root/op5-e-regression-v1/profile-e-v1; unit axiom-ycsb-eval-op5-e-profile-v1-20261106.service MainPID3565033/ticks440904136, invocation9e7990156740493fa61f1bb1ee0a396a, controller3565036, native3565094/ticks440905087. Exact existing qualified OP5binary f3cff3ae291e938b1bdfa741802af4a6029e0c9e66bcf1c74e980dbaf18d141f, no rebuild/settings/sanitizer rerun. CPU99Hz FP cgroup capture started20:57:29; retained core/Rinne frame pointers and symbols. BPF wait/device windows at800Mload(8s), Ebegin(12s), E100s(12s), blockedstack1-in128, map/stack diagnostics; whole native device/thread snapshots. Raw stacks symbolization/CPU decode deferred until benchmark lifecycle done. Profile overhead included; this is diagnostic, not unprofiled acceptance. Full physical NVMe2 pre/post resets; prePASS. All artifacts NVMe1.

Next monitor40–50s through requested Eprofile, actualcapture validity and reset; inspect coverage/errors and attribute extra scan work. Parent OPEN, no stop request. Do not run proposed OP4 control ahead of this explicitly requested profile. Namespace/SDK staged only as prior checkpoint. No subagents, commits, builds or unrelated tests beside active measurement.

2026-11-06T20:50:35.403172+00:00: OP5 E completed PASS lifecycle20:39:23Z but PERFORMANCE UNACCEPTED:162001/s versus OP4 184669/s (-12.275%);185.184s versus162.453s, RSS2207992KiB versus2092132KiB. Scan bytes/scan23121.1 versus19831.6; runs/scan3.61392 versus2.83080;3optional folds versus2, final4runs versus3. Load-end topology/routing differs before scans; root cause not isolated. Do not call all variation a regression proof or excuse it as noise. Investigation decision/evidence at root/op5-e-regression-v1/decision.json and retained-analysis-v1.json.

ACTUALLY ACTIVE: original OP5 E/A unit axiom-ycsb-eval-static-op5-ownership-ae-v1-20261106.service MainPID3545766/ticks440748372 invocation79fc23d042b444dd8d90dd21cb2c5c87; A controller3553933 began20:39:23Z. A load3923720/s; at20:49:48Z work549667655/1B in360s (~1.527M/s). A slowdown near138–154s coincides with large compaction; baseline similar compaction310–323s. Final result pending. User sets explicit A acceptance floor >1.5M ops/s. Finish workload/reopen/full reset, inactive check and compare-op5-ae-v1.py. No stop request.

LATEST USER ORDER: after A, rerun CURRENT E build WITH A PROPER PROFILE. This supersedes proposed unchanged OP4 control as next run; no old control first. Preserve exact profile, qualified current binary, full physical NVMe2 pre/post resets, artifactsNVMe1, no engine change/build/sanitizer rerun. Prepare capture covering CPU, waiting/runqueue, actual device I/O and compaction/layout timing; verify usable stacks/coverage and report overhead. User also says E's expected startup/compaction behavior need not be repeatedly narrated. Reuse accepted ASan/TSan results; no per-trial full reruns.

Parent production/evaluation OPEN; OP5 correctness accepted but performance NOT accepted. Namespace22files remain STAGED/unapplied/unqualified; Python SDK draft incomplete/uncompiled at sdk-preparation-v1/staged (transaction scan/commit/abort, exports/packaging/generated proto/tests/Go remain). Do not apply next-stage work while OP5 performance unresolved. Monitor40–50s; no heavy independent tasks beside benchmark.

2026-11-06T20:31:52.401187+00:00: OP5 correctness COMPLETE PASS at root/op5-ownership-v1/assessment-correctness-v1.json:362 eligible per mode (Release362, ASan362, TSan359native+Go1+RPC2), all final seals PASS. Finish controller exec85225 reaped0/PERFORMANCE_LAUNCHED. User says not to rerun ASan/TSan before each trial; reuse this completed qualification for E and A, no sanitizer reruns between arms.

ACTUALLY ACTIVE E/A: root/performance-op5-ownership-ae-v1, unit axiom-ycsb-eval-static-op5-ownership-ae-v1-20261106.service, MainPID3545766/startticks440748372, invocation79fc23d042b444dd8d90dd21cb2c5c87, launched20:31:21Z; sequence controller3545768. E run began20:31:22Z, phase pre-run-reset at20:31:31Z. No stop request. Verified Release build/formatter manifests PASS;3raw-lifecycle fixtures PASS. Frozen OP5source-v1 manifest6c60a714c04de019d7660231c5d6059286c3f29e8007d7c9374c72e99392a1c2 unchanged. E1Bload+30M thenA1Bload+1B, exact retained OP4 profile, full physical NVMe2 discard/fresh empty2TiB format before/after each lifecycle; artifacts NVMe1 only.

Monitor packet/progress.py every40–50seconds through workload/reopen/reset, then verify inactive exact service, run root/compare-op5-ae-v1.py, assess actual results with retained OP4 E cleanup-failure/recovery and FPR/RSS caveats. Need write performance-op5-ownership-ae-v1/assessment-v1.json only from completed evidence, accepted_op5_ownership_candidate true only if justified. Then prepared root/finish-namespaces-v1.py applies staged22-file namespace/CAPI overlay and focused qualification; SDKs/shell/packaging and broader production/evaluation remain OPEN. No full-model verifier repeat, no heavy build/test/archive beside measured runs.

2026-11-06T20:28:29.034563+00:00: User direction: do NOT rerun ASan and TSan before every trial. Reuse accepted results for unchanged source/dependencies; sanitizer reruns must answer a relevant memory/lifetime/concurrency question and be targeted. E/A trials reuse the completed ownership qualification with no sanitizer rerun between arms; later trial/fix cycles must not automatically restart all sanitizer gates. This changes verification cadence, not engine/benchmark configuration or acceptance correctness.

OP5 native qualification COMPLETE PASS_SELECTED_NATIVE_SCOPE_EXTERNAL_CASES_PENDING at20:27:37Z. Release362, ASan/UBSan362, TSan359 native plus68focused all PASS; final rolling_sizing224.63s. exec40015 reaped0. ACTUALLY STARTED root/finish-op5-v1.py at20:27:53Z, exec85225; exact PID/ticks/phase in op5-ownership-v1/completion-v1/status.json. Runs only remaining separate Go/RPC -> combined assessment -> E/A launch. No benchmark launched yet, no stop request. Parent production/evaluation remains OPEN; namespace/SDK work staged/prepared as prior checkpoint, not applied/qualified.

2026-11-06T20:20:42.740738+00:00: OP5 qualification v2 ACTIVE PID2735585/ticks440283411/exec40015, TSan full304/359 PASS at20:20:04Z; Release362/ASan362/focusedTSan68 PASS. No reported failure, benchmark, or stop request. Current full phase began20:05:39Z; crash/rolling/compaction cases active. Next remains finish native then execute prepared root/finish-op5-v1.py (Go -> RPC -> combined correctness -> exact1B E thenA). No source/config drift. Parent OPEN.

Namespace stage now22 files including additive C ABI ensure/ensure_dropped bindings and C admin regression; copied bases tracked in namespace-administration-v1/preparation-v1.json. Do not apply before OP5 E/A acceptance. Prepared/unexecuted root/finish-namespaces-v1.py sequences apply-namespaces-v1.py -> qualify-namespaces-v1.py -> namespace RPC runner -> assess-namespaces-v1.py. Focus20 Release/ASan and18nativeTSan+2privateRPC; no full suite/full-model repeat. Scripts syntax-checked only. Requires performance-op5-ownership-ae-v1/assessment-v1.json accepted_op5_ownership_candidate=true; that assessment does not yet exist. Namespace sources and tests remain uncompiled/unqualified.

SDK preparation only at root/sdk-preparation-v1: dependency-metadata-v1.json records official PyPI/Go metadata, no downloads/install/build (Python3.14.4, Go1.26.8 host; candidate grpcio/tools1.85.1, protobuf7.36.2; Go grpc1.85.0/protobuf1.36.12/plugin1.6.2). Keep isolated SDK dependencies; qualified C++ stack unchanged. retry-contract-v1.json and conformance-cases-v1.json capture14 scenarios including sticky uncertainty, exact retained bytes/token, client-state restore, staging/commit receipts and terminal scans. SDK implementation/execution follows namespace acceptance; not delivered yet.

2026-11-06T20:08:05.178043+00:00: OP5 qualification v2 ACTIVE PID2735585/ticks440283411/exec40015. Release full362 PASS; ASan/UBSan focused68/full362 PASS. TSan focused68 PASS and native full126/359 PASS at20:07:22Z, no failure reported; current full phase started20:05:39Z. Frozen source-v1 manifest6c60a714c04de019d7660231c5d6059286c3f29e8007d7c9374c72e99392a1c2 unchanged. No benchmark active or stop request. Next finish native, reap exec40015, run prepared root/finish-op5-v1.py for Go, RPC, combined assessment and exact-profile1B E thenA with full physical rawNVMe2 resets. Do not repeat accepted parallel full-model lifecycle. Parent production/evaluation remains OPEN.

Namespace administration remains STAGED ONLY at root/namespace-administration-v1/staged, not applied/compiled/qualified. Preparation includes exact-ID idempotent CF APIs; one bounded durable session intent; recovery before expiry/pruning; failed-command recovery/readiness latch; list/create/drop RPCs with separate optional namespace_admin grant defaultfalse; pagination and metrics. New tests now cover crash boundaries, uncertain barrier replay, corrupt intent rejection, live/startup expiry, independent data progress, checkpoint recovery, RPC restart, grant separation, bounds and stale-ID drops. CMake/main wiring and docs prepared. Preserve base hashes; apply only after OP5 E/A acceptance, then focused qualification. No deployed config changes. User clarified each same-process DB should independently own TRLMap/routing; confirmed this is existing architecture and OP5 fixes supporting ownership, not a routing/config change.

2026-11-06T19:53:58.008521+00:00: OP5 qualification v2 ACTIVE PID2735585/ticks440283411/exec40015. Release full362 PASS and ASan focused68 PASS; ASan full361/362 PASS at last observation, final rolling_sizing active. TSan and separate Go/RPC still pending. No benchmark active, no stop request. Frozen source-v1 manifest6c60a714c04de019d7660231c5d6059286c3f29e8007d7c9374c72e99392a1c2 unchanged. Next finish native then execute root/finish-op5-v1.py (PREPARED, NOT EXECUTED) to run Go, RPC, combined assessment and start-op5-ae-v1 in order; completion-v1/status.json is created on execution. It refuses incomplete native gates.

Prepared E/A packet performance-op5-ownership-ae-v1 preserves exact OP4 baseline settings and E-first/A-second full physical resets. New compare-op5-ae-v1.py validates candidate complete lifecycles against OP4, including its original E failure + separate cleanup recovery. Packet raw_pool_lifecycle adds only failed-command argv/exit/stdout/stderr to diagnostics; guard/reset behavior unchanged, original executed packets unchanged. Same diagnostic change is live in bench/raw_pool_lifecycle.py, outside frozen source. Existing three raw lifecycle fixture tests are copied into packet/tools/tests and run under benchmark lock by starter before build; no new configuration.

Independent next-stage preparation: namespace-administration-v1/staged holds COPIES ONLY, not applied to live repo or qualified. Base hashes at preparation-v1.json, design/readthrough root/namespace-administration-*-v1.json. Added conditional exact-id catalog APIs (preserve registry format, settle idempotent durability), one bounded intent in owned session CF bridging catalog to session receipt, recovery before expiry/pruning, pending-session close/expiry rejection, readiness signal, admin list/create/drop RPCs, bounded pagination and command metrics. Tests are INCOMPLETE/UNEXECUTED: conditional CF test and namespace ordering/crash fixtures staged, remaining expiry/failure/concurrency/checkpoint/RPC tests and CMake/main/docs still pending. Do not claim this implementation accepted or compile it beside active qualification/benchmark. Apply after OP5 E/A acceptance with base-hash verification. Parent production/evaluation remains OPEN.

User asked production progress and clarified multiple databases: explained OP5 means multiple independent DB instances WITHIN ONE PROCESS; separate processes already isolate this memory, and current axiomd remains one DB process with CF namespaces. This is a status clarification, not a pause or new scope. Continue current task and report every40–50seconds.

2026-11-06T19:25:25.517474+00:00: OP5 integrated Release focused68/68 PASS, including caller_slack, database_owner_isolation, io_transfer_ownership, layout_corruption and memtable_slot_storage. Full Release currently360/362 PASS; no failure seen. Controller qualify-op5-v2.py PID2735585/ticks440283411/exec40015 remains ACTIVE, source-v1 manifest6c60a714c04de019d7660231c5d6059286c3f29e8007d7c9374c72e99392a1c2 unchanged. Finish Release/ASan/TSan then prepared Go/RPC gates and assess-op5-correctness-v1.py. Full-model verifier already accepted; do not repeat it.

Prepared NOT EXECUTED: root/start-op5-ae-v1.py and performance-op5-ownership-ae-v1 packet. It inherits exact OP4 tools/settings and requires complete OP5 correctness before finalizing/building/launching established1B E then A. Baseline OP4 E retains original FAILED post-format guard plus separate cleanup recovery PASS; do not erase caveat. New comparison script still pending. No benchmark active or stop request. Continue administration/client SDK/shell/packaging and remaining production/evaluation after OP5; parent OPEN.

2026-11-06T19:17:12.235495+00:00: OP5 qualification v1 FAILED before compilation: new runner tried to resolve build targets from CTest JSON, which omits command for unbuilt executables. Original failed logs/status remain immutable; no engine result from v1. Corrected root/qualify-op5-v2.py derives61 target names for68focused cases from generated CMake declarations, preflight PASS at op5-ownership-v1/runner-preflight-v2.json. Source-v1 and manifest6c60a714c04de019d7660231c5d6059286c3f29e8007d7c9374c72e99392a1c2 UNCHANGED.

V2 ACTUALLYACTIVE PID2735585/ticks440283411/exec40015; status op5-ownership-v1/qualification-v2.json, mode dirs release-v2/asan-v2/tsan-v2. Currentstate=RUNNING, phase=focused-build. Original v1 exec93732 reaped exit1. Finish same68focused/full eligible native gates, scopedGo/RPC, then1B E/A with fullrawresets; restproduction remainsparentOPEN. No benchmark active/no stop request. Earlier entry reporting v1ACTIVE was superseded by this observed runner failure. Do not edit frozen/executed attempts.

2026-11-06T19:13:12.847909+00:00: OP5 ownership combined candidate FROZEN and qualification ACTIVE. root=/mnt/nvme1/axiom-production-continuation-20261104. Source op5-ownership-v1/source-v1; manifest 6c60a714c04de019d7660231c5d6059286c3f29e8007d7c9374c72e99392a1c2; capture-v1.json/overlay-v1.patch retain31 explicit overlay files over exact qualified OP4source-v3. Four slices: CallerSlack live per-owner scope chain; multi-owner pressure registration/caller/relief/telemetry; per-owner/request numeric transfer capability retained through scans, reader prefetch, page queues and WAL rotation; per-DB slab/object recycler bundle retained by generations with original caps and owner-specific metrics. No TRLMap representation or validated configuration changes.

Isolated gates PASS: caller-v1 negative-old-header plusRelease/ASan/TSan; pressure-v1 eight cases per mode24PASS; transfer-v1 scheduler accounting three modesPASS. These do NOT replace integrated qualification. Added database_owner_isolation and io_transfer_ownership plus extended layout-corruption and memtable-slot regressions. Full combined controller root/qualify-op5-v1.py ACTIVE PID2735079/ticks440276314/exec93732; status op5-ownership-v1/qualification-v1.json. Release68focused then full362eligible, ASan same, TSan68focused+359native with Go/privateRPC separately pending. Three forbidden tests remain excluded. Native flags/config/environment/worker counts unchanged. Initial /tmp quota headroom36229508096B; artifactFS741GiB available; no storage setting changed. All inputs frozen; do not mutate executed attempt. No raw benchmark active, NVMe2 empty; no stop request.

Next finish integrated gates, correct any demonstrated failure using a new frozen attempt, then scoped Go/RPC and established1B E thenA on completely reset raw NVMe2 against retained OP4 baseline. Do not repeat completed full-model verifier lifecycle. Continue SDK/admin/shell/packaging and remaining production/evaluation after OP5; parent OPEN. OP4 completed acceptance/caveats and E cleanup reconciliation remain in previous checkpoint. Do not stop after a gate or benchmark. Give progress every40–50seconds.

2026-11-06T18:49:31.596728+00:00: OP4-v17 qualification and representative 1B E/A COMPLETE; accepted with explicit caveats at /mnt/nvme1/axiom-production-continuation-20261104/performance-op4-v17-ae-v1/assessment-v1.json. Correctness covers all360 eligible cases per mode (Release359 original plus corrected exact-native fixture; ASan360; TSan357native+Go+2RPC). A throughput+0.10%, peakRSS+2.75%, routingBPE+3.18%; E throughput+6.84%, peakRSS-5.94%, FPR6.056% versus3.933%. Same-binary historical E pair establishes preexisting FPR variation, not equivalence or a quality-neutral memory win. No all-axis no-regression claim. Original E post-format exclusivity-check FAILED remains immutable; separate cleanup recovery PASS verifies completed discard/format plus later exact empty pool. A continuation PASS, service inactive/MainPID0/exit0. RawNVMe2 empty, root:disk0660 restored. No benchmark active or stop request.

OP5 ownership implementation ACTIVE. First candidate include/caller_slack.h replaces one overwritable TLS owner/depth with scope-funded live owner frames, bounded completed-call timing cache, move and early-outer-exit handling. Tests add A/B/A, exceptions, held threads, moves, reused address and zero-clock checks. Focused negative-old-header then Release/ASan/TSan runner ACTIVE at root/op5-ownership-v1/caller-v1/qualify.py (exec4028); this is isolated header qualification, combined engine gates pending. Capture and design: caller-v1/decision.json, root/op5-ownership-design-v2.json, op5-ownership-readthrough-v1.json. Next finish caller tests then per-database pressure/transfer/recycler ownership with unchanged configuration; qualify combined candidate and continue SDK/admin/shell/packaging and remaining production/evaluation. Parent OPEN. No completed gate is permission to stop.

2026-11-06T18:33:10.684176+00:00: OP4 A continuation remains ACTIVE, no stop request. Unit axiom-ycsb-eval-static-op4-v17-a-cont-v1-20261106.service PID2720795/ticks439978608/invocation1e0dd137f0074ff8aa91d8cdb8140707; controller2720797. A load completed3,928,230/s; workload488,892,591/1B at310s (~1.577M/s), provisional. Monitor root/progress-op4-a-v1.py every40–50seconds.

Prepared/unexecuted NEW comparison root/compare-op4-ae-v2.py validates A continuation and explicitly reconciles E cleanup from root/op4-e-cleanup-recovery-v1/status.json; writes performance-op4-v17-ae-v1/comparison-scan-v2-v2.json. Original E failure and frozen compare-scan-v2-v1.py stay unchanged. E measured184,669/s versus172,842/s; peakRSS2,092,132 versus2,224,312KiB; FPR6.056% versus3.9328%, routingBPE9.24273663 versus9.73446373. Do not call the lower RSS/BPE an isolated quality-neutral memory win.

Existing evidence context root/op4-e-fpr-context-v1.json verifies two earlier E runs used EXACT SAME binaryf96c0c2581166a88dfd9f6f7cacdc593cfe1f0518b0622d25b0a4f4636621393 and identical configuration/environment/properties, but FPR3.9479% versus6.0514%. Current high FPR therefore resembles preexisting variation; no new regression attribution or5%-target-compliance claim. No repeat/control experiment selected ahead of remaining work.

OP5 read-only design expanded in root/op5-ownership-design-v2.json (plus earlier caller/readthrough records). CallerSlack and IoScheduler/IoScope implementation/tests fully read; recycler MemtableSet constructor/destructor/header and DB retirement/failed-construction lifetime reviewed. Transfer propagation through all explicit owners still needs final scoped review before edits. No OP5 source changes or tests while A runs. Finish A/reopen/reset, verify inactive identity, run comparisonv2 and final OP4 assessment, then implement OP5 and remaining production plan. Parent OPEN.

2026-11-06T18:23:40.652477+00:00: OP4 E workload/reopen completed successfully: load3,892,520/s, E184,669/s, native421.927335872s, peakRSS2,092,132KiB, reopen13.104950708s. Original E/sequence status remains FAILED because the post-format one-shot fuser guard refused; full physical discard and fresh format had already completed. Native exits0, all read-failure counters0, configuration matched. The original check discarded stdout/stderr, so transient holder/cause is UNKNOWN.

Cleanup reconciliation COMPLETE PASS at root/op4-e-cleanup-recovery-v1/status.json (script reconcile-op4-e-cleanup-v1.py): exact old service inactive/MainPID0, current fuser empty, identity/exclusivity/fresh-empty2TiB pool verified, root:disk0660 permissions restored, all original E artifacts unchanged. No repeated E workload or reset. Original failed reset/summary must not be rewritten or called an originally clean lifecycle. Future comparison must explicitly combine original completed discard/format with this later verification.

A-only continuation ACTIVE in root/op4-a-continuation-v1 via sequence.py, unitaxiom-ycsb-eval-static-op4-v17-a-cont-v1-20261106.service, PID2720795/ticks439978608/invocation1e0dd137f0074ff8aa91d8cdb8140707, started18:23:04Z. Original E/A unit failed/MainPID0/invocation40043b7bd9e846298b0665a37383874e; no stop request applies. A uses EXACT original frozen tools, qualified binary, baseline properties/environment and original A namespace/output performance-op4-v17-ae-v1/a1b. It performs full physical pre/post resets. Monitor root/progress-op4-a-v1.py every40–50seconds. No other heavy work.

Next finish A lifecycle, verify inactive service, make a NEW comparison/assessment that retains the E failure and uses its separate cleanup receipt; original compare-scan-v2-v1.py cannot accept that component completion and must remain unchanged. Then implement OP5 and continue production parent. No engine changes or rerun experiment inserted. Parent OPEN.

2026-11-06T18:13:59.267712+00:00: OP4 E/A representative sequence ACTIVE. Unit axiom-ycsb-eval-static-op4-v17-ae-v1-20261106.service started18:12:50Z, MainPID2712488/ticks439917200, invocation40043b7bd9e846298b0665a37383874e. Starter exec35449 reaped exit0; benchmark/formatter builds PASS. E controllerPID2712490; E1B load started about18:12:59Z and reached134,270,099 inserts at30s. Full physical3750000000000-byte discard, correct device serialAWS648C7147E0B6DA632, empty2199023255552-byte logical pool PASS before E.

Packet /mnt/nvme1/axiom-production-continuation-20261104/performance-op4-v17-ae-v1. Monitor progress.py every40–50seconds. E30M workload operations follows this1B load, then its reopen/cleanup/reset; A1B load/1B workload follows automatically after complete reset. Same accepted configuration, source-v3 and retained scan-v2 baseline. No stop request applies, no other heavy work. On terminal sequence PASS and inactive service, run compare-scan-v2-v1.py, inspect complete lifecycle/resources/routing/FPR/latency and write final assessment. Then implement OP5 ownership and continue production parent, which remains OPEN. Current Go/RPC/full correctness PASS evidence is in the preceding entry.

2026-11-06T18:12:07.133100+00:00: OP4 combined correctness PASS at op4-v17-current-v1/assessment-correctness-v1.json:360 eligible cases covered per mode. Release coverage remains359 original full-suite passes plus the exact-native corrected parallel_flush fixture, not a new all-green full run. ASan360 full PASS; TSan357 native +1 Go +2 private-stack RPC PASS, clean logs and final seals. Go exec59807, RPC exec17797 and assessment exec93266 all reaped exit0. Frozen source-v3 manifest fff57941a07297ca7ae24616d5bdf969676105cb0a4d6138f246f20a15118fec.

Required E/A starter ACTIVE: root/start-op4-v17-ae-v1.py, PID2709991/ticks439910653/exec35449; output op4-v17-current-v1/ae-start-v1/status.json. Packet performance-op4-v17-ae-v1 plan finalized; Release benchmark BUILD started18:11:44Z. After build it launches axiom-ycsb-eval-static-op4-v17-ae-v1-20261106.service and records exact identity. E1B/30M operations then A1B/1B operations, same baseline configuration, full physical pre/post discard and empty2TiB format per lifecycle. Compare retained performance-scan-buffer-v2-ae-v1 with compare-scan-v2-v1.py; no new baseline. No stop request. No other heavy job during this sequence. Parent OPEN: finish performance assessment, then implement OP5 ownership, followed by remaining production work; do not stop after these checks.

2026-11-06T18:09:04.851832+00:00: OP4 native qualification COMPLETE. Release covers all360 cases through359 original passes plus the exact-native corrected parallel_flush fixture; original failed run is preserved. ASan/UBSan42 focused and360 full PASS. TSan42 focused and357 full PASS; final rolling_sizing223.07s. All saved complete logs clean and final input seals PASS. qualification-v4 controller exited0; exec11737 reaped. Frozen source-v3 unchanged.

Go C-API TSan gate ACTIVE via root/qualify-op4-go-v1.py, output op4-v17-current-v1/go-tsan-v1, PID2706616/ticks439892950/exec59807. This adds only the previously reviewed exact resolver-library entry to the runtime allowlist, with unchanged native binaries and Go command. Next execute rpc-tsan-v1/script.py --execute --attempt 1 --native-status-sha256 <completed tsan-v4/status.json SHA>, then assess-op4-correctness-v1.py and start-op4-v17-ae-v1.py. Required order remains1B E then A on fully reset raw NVMe2, then OP5 and remaining production work. OP5 read-only preparation includes root/op5-ownership-readthrough-v1.json. No OP5 code change, no raw benchmark active, no stop request. Parent OPEN; monitor every40–50seconds.

2026-11-06T17:46:06.431104+00:00: OP4 TSan42/42 focusedPASS with clean complete diagnostic log; full native build ACTIVE since17:45:29Z, then357selected native cases. Qualification-v4 samePID2186276/ticks439546057/exec11737, frozen source-v3 unchanged. ASan42focused/360fullPASS and Release360componentPASS retained. Prepared/unexecuted downstream: root/qualify-op4-go-v1.py; op4-v17-current-v1/rpc-tsan-v1/script.py --execute --attempt 1 --native-status-sha256 <completed tsan-v4/status.json hash>; root/assess-op4-correctness-v1.py; root/start-op4-v17-ae-v1.py. Combined assessment andE/Afinalizer require completedGo+RPC too. Existing private dependencies reused exactly. OP5 read-only design records op5-preparation-v1.json andop5-caller-slack-design-v1.json preserve next implementation; noOP5code changes beforeOP4performance. Monitorprogress-op4-v1.py4 every40–50seconds. ParentOPEN; no newrawbenchmarkorstoprequest.

2026-11-06T17:38:27.256060+00:00: OP4 ASan/UBSan COMPLETE PASS42focused/360full, no sanitizer reports, final_input_sealsPASS. Fullsuite started17:23:25Z, finished tests~17:37:20Z; replay_bulk154.48s, rolling_sizing126.89s, active-route error/healthy close404.06/406.93s allPASS. No second fullRelease run; retainedRelease359original+correctedparallel_flush proof covers360. TSan focused BUILD ACTIVE since17:37:47Z in tsan-v4, same qualification-v4 PID2186276/ticks439546057/exec11737. Frozen source-v3 unchanged. Next finish42focused/full357nativeTSan (3permanent+Go/RPCexcluded), executepreparedGo andRPC gates thencombinedassessment; onlythenstart1BEthenA. All root scripts/paths remain as precedingcheckpoint. Monitor progress-op4-v1.py4 every40–50seconds. ParentOPEN, no benchmarkorstoprequest.

2026-11-06T17:21:59.929523+00:00: OP4 ASan/UBSan42/42 focusedPASS with clean saved full logs; full sanitized build then360case fullsuite ACTIVE in qualification-v4, samePID2186276/startticks439546057/exec11737. Current source-v3, no new production changes. Release component360casePASS retained. Monitor with /mnt/nvme1/axiom-production-continuation-20261104/progress-op4-v1.py 4 every40–50s, inspect failure list not only final lines. Next finish ASan/full then TSan/focused/full. Prepared/unexecuted assess-op4-correctness-v1.py now requires all native modes plus Go and privateRPC; E/A finalizer requires that combined PASS, so gaps cannot silently carry forward. Execute qualify-op4-go-v1.py after native completion; RPC script requires --execute --attempt1 (actual syntax --attempt 1) and completed tsan-v4/status.json SHA. Runtime dependencies unchanged. Then assessment, start-op4-v17-ae-v1.py, monitor E1BthenA1B againstretainedscan-v2 withfullresets. OP5 bounded handoff saved root/op5-preparation-v1.json, implementationnotstarted. Parent production/evaluationOPEN. No rawbenchmark active, no stoprequest.

2026-11-06T17:11:19.355564+00:00: OP4 qualification-v4 ACTIVE, PID2186276/ticks439546057, exec11737; ASan then TSan. Current frozen source-v3/source-v3-manifest.json, capture-v3.json. v3 full Release ended359/360PASS; only parallel_flush fixture failed because its anonymous pending IDs cannot bind an L0 generation under the already-accepted whole-range allocator. AllocateForL0 is byte-identical to pre-OP4 scan-v2. Corrected fixture reserves same-generation L0 siblings then removes unused sibling markers; all4 aligned/streamed/rollover/funded cases PASS against exact v3 native engine (op4-parallel-flush-fixture-recheck-v1/status.json). release-reconciled-v1/status.json PASS covers359 original passes plus corrected complete fixture, with original FAILED fullsuite retained; no fresh-all-green claim or needless fullRelease rerun. Source-v3 differs from source-v2 only tests/test_parallel_flush.cpp; both OP4 source fixture repairs leave production/configuration bytes unchanged. Source-v2 completion fixture recheck remainsPASS. New v4 runs full focused+selected ASan/TSan with same settings. Six runner tests alreadyPASS. Deferred Go script qualify-op4-go-v1.py and RPC private-stack script op4-v17-current-v1/rpc-tsan-v1/script.py PREPARED ONLY; both updated to source-v3/tsan-v4 and require native completion. Prepared E/A starter and packet use source-v3/qualification-v4, no benchmark launch. Finish sanitized gates, scoped Go/RPC, established1B EthenA, then OP5 and rest; parentOPEN.

2026-11-06T17:01:04.510641+00:00: OP4 qualification v3 ACTIVE, PID1962584/ticks439481710, exec97173. Source-v2/source-v2-manifest.json +capture-v2.json differ from original OP4 snapshot ONLY in tests/test_uring_completion_identity.cpp. v2 focused Release ended41/42PASS: cached-prefix injector refused legitimate EOF before injecting bad CQE. Diagnostic-v1 proved fixture shape refusal; first fixture correction handled short positive reads but still rejected zero-byte EOF; diagnostic-v2 directly observed pread offset4096 len12288 result0, no accepted reads/bad CQE. Final fixture preserves zero/short payload and holds pipe until owner observes bad CQE. op4-completion-fixture-recheck-v2/status.json PASS against exact original native libraries; all direct/point/cached-prefix/iterator/MultiGet/isolation/drain/reopen cases PASS. Original failures preserved. No production or configuration change in fixture repair. v3 inherits41 original focused passes plus corrected complete fixture proof for Release, then fresh full Release build/tests; ASan and TSan retain focused/full gates. Six runner tests pass. First two qualification attempts and all diagnostics remain immutable. Prepared E/A packet/start-op4-v17-ae-v1.py now point to source-v2 and require qualification-v3 PASS_SELECTED_NATIVE_SCOPE_EXTERNAL_CASES_PENDING. No benchmark launched. Go/RPC native TSan exclusions remain pending; prior Go resolver dependency correction and private-stack RPC scripts are available, preparation only. Finish current native gates, resolve those scoped external checks, then established1B E/A and OP5/rest; parent OPEN.

2026-11-06T16:49:57.120830+00:00: OP4 qualification ACTIVE via qualify-op4-v17-current-v2.py, PID1923032/ticks439411593, exec6763; op4-v17-current-v1/qualification-v2.json. Six runner tests PASS; release focused build active, then focused/full release, ASan and selected native TSan. v1 failed only because the inherited source snapshot omitted the two runner tests (zero discovered, no engine build/test); v2 freezes the exact accepted runner and existing live tests separately under runner-tests-v1 with manifest. Engine/source unchanged. tmp-quota-recovery-v3 PASS: 61 identified inactive old fixture roots, 25,108,475,904 allocated bytes archived and byte/metadata verified before removal; uid /tmp headroom45,888,814,080 bytes. No quota or storage setting change. OP4 E/A packet performance-op4-v17-ae-v1 PREPARED ONLY: preserved baseline tools/config and E1B thenA1B; finalizer rejects before completed native qualification. Parent remains open; finish OP4, then OP5 preserved design at older checkpoint, SDK/admin/packaging and remaining production work. No benchmark running or stop request.

2026-11-06T16:42:00Z: Parallel full-model verification ACCEPTED; packet /mnt/nvme1/axiom-production-continuation-20261104/parallel-verification-v1. assessment-parallel-raw-1b-v1.json accepted_parallel_verifier=true. Both complete 1.5B-key models, exact 500M writes, deletion/reopen, raw physical pre/post discard, empty pool and restored permissions/core pattern PASS. Service axiom-ycsb-eval-relational-parallel-verify-raw-1b-v1-20261106.service inactive/MainPID0/exit0; no stop request. First/reopened scans 363.198503/363.052318s versus same-engine serial 1368.721194/1356.340860s (~73% shorter); native lifecycle 1908.595962 versus3911.949227s (-51.211%); peak RSS5237800 versus5257472KiB (-0.374%); worst1000-write batch50.756055 versus50.731376ms. Same engine/configuration; eight independent half-open ranges share one snapshot, complete-keyspace coverage and exact values, bounded per-worker metadata, drain-before-release on errors. Avoided verifier string copies also contribute; not an isolated worker-scaling or engine-throughput claim. Release/ASan/TSan verifier fixtures, negative protocol checks and raw8M fixture PASS. Earlier intermittent abort, A query-FPR and E variation caveats remain open.

OP4-v17 reviewed overlay NOW APPLIED after acceptance, capture /mnt/nvme1/axiom-production-continuation-20261104/op4-v17-current-v1/capture.json APPLIED_NOT_YET_QUALIFIED. Frozen source merges accepted import/scan/verifier with completion identity, layout publication, cooperative routing dispatch and cache-close failure handling; no configuration changes. Accepted parallel runner and validation helpers also installed. Next executable action: archive/verify only identified inactive completed /tmp test fixtures to recover uid quota, then qualify-op4-v17-current-v1.py (Release/ASan/TSan focused plus retained native gates). No representative benchmark running. Do not repeat completed full-model lifecycle without a new question. Follow OP4 qualification with established 1B E then A performance checks, then OP5 ownership and remaining SDK/admin/shell/packaging, recovery/fuzz/upgrade/soak and broader production/evaluation work. Parent objective OPEN; CI is not a prerequisite.

2026-11-06T16:34:25.247732+00:00: Parallel verification FIRST full1.5B model PASS in 363.198503076s versus serial1368.721193958s (-73.464%). Artifact parallel-verification-v1/assessment-first-model-partial-v1.json. Same full1B serviceMainPID1892843/native1892910, invocation7bca0eb156f04cdea86e3295a1052b15; no stop request. Raw-pool reopen0.914724s and destination reopen16.6981s; SECOND full1.5Bmodel ACTIVE since about16:33:38Z. Writer500Mcomplete, maxbatch50.756055ms versus50.731376ms, p50/p99bounds256us/1024us unchanged. Import315.304s, maintenance44.2744s. Firstmodel had fast opening and slower final range; report complete6min3s result, not early throughput projection. Final acceptance/resources/resets pending.

Continue40–50s monitoring progress-parallel-raw-v1.py 1b. After fullstatusPASS and serviceinactive: compare-parallel-raw-v1.py measure-parallel-raw-1b-v1, inspect resources, then assess-parallel-raw-1b-v1.py. This finalizer is prepared/unexecuted; preserves separate full-run core restoration receipt. Original full serial control remains reused. Next production controllers PREPARED/UNEXECUTED at root prepare-op4-v17-current-v1.py and qualify-op4-v17-current-v1.py; capture refuses execution before accepted parallel assessment. Reviewed OP4overlay patch24a24c1c applies cleanly to current live files (read-only check); all four new fixtures and patch read. Capture uses qualified scan-v2 fullsource + qualified parallel5files + exact accepted runner helpers + reviewedOP4hunks, preserves unrelated live files and checks current hashes before installing. Qualification preserves native-v16r5 config/env, new4tests plus retainedfocused, then fullRelease/ASan and nativeTSan with explicit existing externalRPC/Go exclusions retained as incomplete. Scripts parsed only; inspect required tests/targets at actual configuration. Do not mutate active/frozen inputs or start heavywork before benchmark cleanup. After verifier acceptance execute these and continue parent production; do not stop here.

2026-11-06T16:07:54.834471+00:00: Parallel verifier raw fixture COMPLETE/PASS, serviceinactive/MainPID0/exit0, full physical resets/permission restoration/core-pattern restoration PASS. assessment-parallel-raw-fixture-v1.json qualifies representative execution. Both full12Mmodels1.57251s/1.59781s versus9.5194s/9.38116s (-83.48%/-82.97%); native14.758814s versus30.242555s (-51.20%); RSS635712 versus666276KiB (-4.59%); raw occupancy identical. Small fixture does not establish representative performance.

Full1B+500M candidate ACTIVE since16:07:39Z: axiom-ycsb-eval-relational-parallel-verify-raw-1b-v1-20261106.service MainPID1892843/ticks439166102/invocation7bca0eb156f04cdea86e3295a1052b15. Packet parallel-verification-v1/measure-parallel-raw-1b-v1; tracking-parallel-raw-1b-v1/tracked-service.status; no stop request. Same plan9d2bc97f1a9c36292a87899d12e9786edff264da73526087f6a80e8d2cabc59e and frozen source-v1, exact same scan-v2 engine archives; candidate explicitly8verificationworkers versus reused serial control scan-buffer-fill-v2/measure-scan-raw-1b-v3/candidate. All engine/writer/settings unchanged. Monitor40–50s using progress-parallel-raw-v1.py 1b; finish complete lifecycle/resets, compare-parallel-raw-v1.py measure-parallel-raw-1b-v1, preserve new core restoration receipt and final assessment. Then apply staged OP4-v17 onto current engine and qualify; continue production plan. Do not stop after verifier. No heavy work or sealed input changes during measurement. Earlier abort/FPR/E caveats and parent production objective remain open.

2026-11-06T16:05:59.530757+00:00: Parallel verification is now the explicitly authorized next task, followed by the rest of the production plan (OP4-v17 first). The engine remains the qualified scan-v2 implementation. New bench/parallel_model_verify.h partitions the ENTIRE keyspace across eight independent iterators under one shared snapshot, bounded O(workers) verifier metadata, exact byte model, complete range exhaustion and join-before-release on all errors. Tests include held-worker independence, concurrent-mutation snapshot consistency, boundary/gap extras, missing/wrong values, worker failure and reopen. Release/ASan/TSan PASS; parallel-verification-v1/qualification-v1.json and harness-v1-release/status.json PASS. No engine or allocator/resource policy changes, no new A/E rerun required for a harness-only change.

Raw fixture ACTIVE: axiom-ycsb-eval-relational-parallel-verify-raw-fixture-v1-20261106.service MainPID1890974/ticks439153117/invocation61725eb69f0f40dab02ee2049a6d32d7, launched16:05:29Z. Packet parallel-verification-v1/fixture-parallel-raw-8m-v1; tracking-parallel-raw-fixture-v1/tracked-service.status; no stop request. Frozen plan9d2bc97f1a9c36292a87899d12e9786edff264da73526087f6a80e8d2cabc59e. Both8M+4M arms, same engine/profile, serial versus explicit8worker verification. Preflight10checksPASS including historical fullcontrol seals, identical libraries and rejection of protocol drift. Complete physical rawNVMe2 pre/post discard, original2TiB capacity, all artifactsNVMe1. Exact-path core forwarding temporarily active for new candidate; service ExecStopPost restores original pattern and per-run restoration receipt must be retained.

Next executable actions: monitor every40–50seconds with parallel-verification-v1/progress-parallel-raw-v1.py fixture; after statusPASS and serviceinactive run assess-parallel-raw-fixture-v1.py, then submit-parallel-raw-v1.py 1b. Reuse accepted scan-buffer-fill-v2/measure-scan-raw-1b-v3/candidate as historical SERIAL control; do not rerun it. Full1B+500M candidate must finish both full1.5Bmodels, source checks, maintenance/reopen/closes and resets; compare-parallel-raw-v1.py measure-parallel-raw-1b-v1. Keep RSS and lifecycle comparisons explicit; this is verifier-protocol improvement, not a new engine speedup. After acceptance, immediately rebase/qualify staged OP4-v17 then continue OP5 and remaining production work. Parent objective remains OPEN; prior intermittentSIGABRT, variableA-FPR/Econtrol and broader production gates remain unresolved. No heavy build/test/archive during measured runs. Preserve frozen/executed artifacts.

2026-11-06T14:33:24.929221+00:00: Scan-v2 representative acceptance COMPLETE, with caveats retained. Full raw packet scan-buffer-fill-v2/measure-scan-raw-1b-v3/status.json PASS; exact service axiom-ycsb-eval-relational-scan-buffer-raw-1b-v3-20261106.service inactive/MainPID0/ExecMainStatus0. Historical main1842212/ticks438185454/native1842294/invocationc79a395e05db474eab90d4152e5ade3d; no active run or stop request remains. Complete physical NVMe2 post-reset/empty logical pool and permissions PASS. Original kernel core pattern restored; native-core-capture-v1/run-1b-v3-restoration.json preserved. The installed exact-path helper is inactive. No crash occurred; this does not resolve earlier intermittent source-load SIGABRT.

Immutable final assessment scan-buffer-fill-v2/assessment-scan-raw-1b-v3.json SHA c0c15af23fb2b0b7d8115d047d74baf35484596f40695f06b05a23a01892afaf, state VERIFIED_SCAN_IMPROVEMENT_AND_IMPORT_STALL_FIX_RETAINED_WITH_CAVEATS. Comparison measure-scan-raw-1b-v3-comparison-raw-v1.json and execution log preserved. Both full1.5B models PASS:1368.721194s/1356.340860s versus1752.073604s/1725.702380s (-21.880%/-21.404%). Native3911.949227s versus4737.389581s (-17.424%); primary363.019218s versus370.260431s (-1.956%). All500M writes, worst1000-writebatch50.731376ms versus51.102365ms; p50/p99 histogram bounds256us/1024us unchanged. Source deletion/state/reopen, actual raw-pool/destination reopen, natural maintenance, identical profile/env and all reset/ownership checks PASS. No fresh full control was run; accepted gate raw1Bv3 candidate reused with seals.

Resource outcomes: wait4RSS5257472 versus5249140KiB (+0.159%); userCPU-4.292%, systemCPU-11.394%, readblocks-9.882%, writeblocks-10.362%, rawpeakoccupied600330731520 versus604619407360B (-0.709%). Quiescent/reopened physical routes1.5B, zero reclamation/obsolete-file errors. Routing BPE excluding fences10.714538496/10.67960704 versus10.69695232/10.4091956053; preserve observed variation, not identical routing memory or point-FPR claim. Post-second-model maintenance0.826845s versus65.203708s varies within same maintenance policy, so not every saved lifecycle second is isolated to paired reads. Destination reopen16.893036s versus16.500453s. Scans still substantial at22.5minutes; improvement does not eliminate full model cost.

Scan-v2 live src/database_scan.cpp, tests/test_scan_buffer_fill.cpp and CMakeLists.txt exactly match qualified frozen source; all96 focused checks, both negative controls, 1B EthenA and8M/4M raw fixture PASS. A/E assessment retains E+3.005% versus original gate but-4.162% versus faster repeated old-gate control; A+1.254%, tail/reopen/cleanup variations, candidate A queryFPR0.064904 versus0.05 configured target and variable prior A observations. Broad scan-v1 performance rejected; no long raw validation for it. V2 runner first failed only old report-root allowlist before device access; v3 runner changes only that path. Native remains v2. Preserve all failed/frozen artifacts. No configuration tuning or TRLMap algorithm/contract change.

Current import-stall and paired-buffer scan implementation/qualification scope is verified. docs/production/ingest.md records mechanism, accepted results, caveats and focused-fixture versus final-full-model testing. Do not repeat these completed full models without a new concrete correctness/performance question. Parent production/evaluation is NOT complete: prior intermittent SIGABRT, E/FPR variation and broader production gates remain open. Next production implementation action is the previously staged OP4-v17 error-surface overlay, still unapplied, followed by OP5 ownership and SDK/admin/shell/packaging, then remaining crash/model/fuzz/upgrade/performance/soak/replication work in the established plan. No OP4 mutation, new optimization, benchmark or background continuation was launched here. Native-v16r5 full qualification context unchanged: Release348/ASan348, TSan345/346 with Go launcher dependency blocked; CI is not a prerequisite to the independent implementation work. Preserve existing user execution order and configuration.

2026-11-06T14:07:32.605822+00:00: First full1.5B model PASSED in 1368.721193958s versus gate 1752.073603717s (-21.880%). Artifact scan-buffer-fill-v2/assessment-first-scan-partial-v3.json. Source1B range deletion0.0360225s and Flush0.0185079s passed; actual raw-pool reopen0.827163s, destination reopen16.893s. Second full1.5B model underway about14:07:00Z. Peak sampled RSS so far5259040KiB, not final wait4 high-water. Still same service/MainPID1842212/native1842294/plan/source, no stop request. Six-minute import stall remained fixed, worstbatch50.731376ms and primary363.019218s.

Continue40-50s monitoring via progress-scan-raw-v3.py 1b. Finish second model, reopened source check, maintenance/closes/fullphysical raw reset/permission restore and core-pattern restoration, then compare-scan-raw-lifecycles-v2.py measure-scan-raw-1b-v3. Preserve new full-run restoration receipt and write final NEW assessment only after complete PASS. Do not extrapolate early155MB/s rate: scan tail was slower and total measured reduction is21.88%. Full scan remains a substantial operation; this is one final candidate lifecycle, not a requirement after every small test. No heavy work or sealed input edits. Earlier abort/FPR and E caveats/production parent remain open.

2026-11-06T13:45:10.981710+00:00: Full scan candidate v3 import/writes/maintenance COMPLETE. All500M writes; worst1000-write batch50.731376ms versus accepted gate51.102365ms; p50/p99 histogram bounds unchanged256us/1024us. Import317.991559s, natural maintenance44.315203s, primary warmup+writes+import+Flush+maintenance 363.019217807s versus 370.260430901s (-1.956%). Partial artifact scan-buffer-fill-v2/assessment-import-partial-v3.json. Load340.993s and export451.246s near gate340.962/449.833s.

First full1.5B model underway since about13:43:52Z. Same tracked full-run unit axiom-ycsb-eval-relational-scan-buffer-raw-1b-v3-20261106.service MainPID1842212/ticks438185454, native1842294, invocationc79a395e05db474eab90d4152e5ade3d; no stop request. Native identity retained in packet. Final scan speedup/correctness/reopen/resources/reset pending. Monitor40-50s with progress-scan-raw-v3.py 1b. Finish both full models, source deletion/state checks, actual pool/destination reopen, full raw reset/permissions and exact core-pattern restoration; then compare-scan-raw-lifecycles-v2.py measure-scan-raw-1b-v3 and NEW assessment. Preserve full-run restoration receipt. No heavy work or sealed-input edits. Parent scan/evaluation/production and prior abort/FPR/E caveats remain open; six-minute write stall independently fixed and now retained in this candidate so far.

2026-11-06T13:24:41.202263+00:00: Raw scan fixture v3 COMPLETE/PASS, service inactive/MainPID0/exit0, full models/reopen/resets/permissions PASS and original core pattern restored; fixture-v3-restoration.json preserved. assessment-scan-raw-fixture-v3.json permits representative run. Candidate scans 9.4746s/9.49589s versus control12.4048s/12.5094s (-23.62%/-24.09%); native29.9787s versus36.3208s (-17.46%); RSS675824 versus721764KiB (-6.36%); raw occupancy identical; primary3.69997s versus3.71665s. Worst1000-write batch5.912ms versus5.108ms, p50/p99 histogram bounds unchanged. Small fixture does not establish 1B performance.

Full candidate ACTUALLY LAUNCHED13:24:12Z: axiom-ycsb-eval-relational-scan-buffer-raw-1b-v3-20261106.service, MainPID1842212/ticks438185454, invocationc79a395e05db474eab90d4152e5ade3d. Packet scan-buffer-fill-v2/measure-scan-raw-1b-v3, tracking-scan-raw-1b-v3/tracked-service.status, submit-scan-raw-1b-v3.json. No stop request. Same plan1894f927869d0b357e18307840679445cff0d824611bfca1a542749237d70d6b and v2 native; runner v3 report-root correction only. Exact1B source+500M writes, unchanged settings, full physical rawNVMe2 resets. Completed gate raw1Bv3 candidate reused as control with seals; no fresh full control. Core helper /usr/local/sbin/axiom-core-scan-v2 active only for exact new binary; ExecStopPost restoration required and new full-run receipt must be preserved.

Next: monitor progress-scan-raw-v3.py 1b every40-50s, finish full lifecycle, then compare-scan-raw-lifecycles-v2.py measure-scan-raw-1b-v3. Assess both full1.5B scan times, exact writer-batch latency, all fixed-work/end-to-end/resource/routing/cleanup endpoints before accepting scan v2. No heavy builds/tests/archives or sealed-input changes during run. Do not claim scan win from fixture or terminate a viable run prematurely. Import stall already verified fixed separately; earlier intermittent SIGABRT/FPR variation/E caveats/production parent remain open.

2026-11-06T13:22:28.182650+00:00: Raw fixture v2 startup failed before DB access/result creation because copied runner retained old ingest report-root allowlist. Preserve failed tracking/log and raw-runner-path-correction-v1.json. Core pattern restored; fixture-v2-restoration.json retained. No native candidate failure or data touched. New runner-scan-v3 changes exactly that report-root path; engine/binary/config unchanged. New measurement-plan-scan-raw-v3.json SHA 1894f927869d0b357e18307840679445cff0d824611bfca1a542749237d70d6b; seven read-only control-reuse checks PASS.

Replacement raw fixture v3 ACTIVE since 13:21:14Z: axiom-ycsb-eval-relational-scan-buffer-raw-fixture-v3-20261106.service, MainPID1840252/ticks438167585, invocation0a61c2e4f851487ab4d0de7fd02346a3. No stop request. Native control actually running; import and exact4M writes done by13:21:50Z, full12M models pending. Monitor scan-buffer-fill-v2/progress-scan-raw-v3.py fixture. After fixture status PASS/service inactive execute prepared assess-scan-raw-fixture-v3.py; it validates complete models/lifecycle/reset/core restoration and writes assessment-scan-raw-fixture-v3.json. Then submit-scan-raw-v3.py 1b launches prepared full candidate measure-scan-raw-1b-v3, reusing completed gate raw1Bv3 control. New helper still named axiom-core-scan-v2 and scopes exact v2 native binary; ExecStopPost restores original. Preserve fresh restoration copy per run. Native scan source remains v2, all96 checks and A/E qualified; only runner/orchestration is v3. No heavy work during run. Parent scan-performance/earlier abort/FPR variation/production still open; import-stall fix separately verified.

2026-11-06T13:20:01.199519+00:00: Scan v2 A/E complete and assessed. Both 1B arms passed correctness, reopen, full physical raw resets, permissions and all nine comparisons; service inactive, MainPID 0, exit 0. Candidate E 172842 ops/s (+3.005% vs original gate, -4.162% vs fresh old-gate E control), RSS 2224312 KiB (-0.034% vs original). A 1556010 ops/s (+1.254%), RSS 2324312 KiB (-3.884%). A query FPR 0.064904 exceeds configured 0.05 but is within prior available A observations; original gate A metric was suppressed. Retain tail, cleanup, reopen and older E baseline caveats in performance-scan-buffer-v2-ae-v1/assessment-v1.json; no statistical equivalence or long-scan speedup claim. Assessment explicitly permits raw validation.

Fresh raw harness built and capability checked; measurement-plan-scan-raw-v2.json SHA 3923fe19406e7c475c3c24be2ecd6147779ae4fe2ce118b91e4d3754ed84ee1c, all seven historical-control reuse checks PASS. Raw fixture ACTUALLY LAUNCHED at 13:19:15Z: axiom-ycsb-eval-relational-scan-buffer-raw-fixture-v2-20261106.service, MainPID 1840172, ticks 438155712, invocation e668eec4c6594cdc9390a0176a674f82. scan-buffer-fill-v2/fixture-scan-raw-8m-v2/status.json and tracking-scan-raw-fixture-v2/tracked-service.status. No stop request. Both arms 8M+4M exact work; original settings and full physical pre/post reset per arm. Exact new candidate core artifact routing active on NVMe1, ExecStopPost restores original kernel pattern. Preserve per-run restoration receipt. No heavy work or sealed-input changes while measuring.

Next executable action: monitor fixture every 40-50s, verify both full models/reopen/reset/permissions with compare-scan-raw-lifecycles-v2.py load_arm, write NEW assessment-scan-raw-fixture-v2.json. Only after PASS launch already prepared full candidate via submit-scan-raw-v2.py 1b; reuse completed gate raw 1B v3 control, no fresh full control. Complete full candidate lifecycle and compare intended scan effect/resources before accepting scan code. Broad scan v1 performance rejected, no long models run for it. Import stall fix separately verified at 1B (worst 1000-write batch 51.102ms versus prior 380.955s). Slow scan, E/FPR variability, intermittent prior source-load SIGABRT and production/evaluation parent remain open.

2026-11-06T12:49:50.753843+00:00: Scan-v2E/A ACTUALLYLAUNCHED12:49:14Z afterfreshO3buildPASS. Unit axiom-ycsb-eval-static-scan-buffer-v2-ae-v1-20261106.service,MainPID1821075/ticks437975659,invocationb33f544ee28a4ca6bb6f734146689037; packetperformance-scan-buffer-v2-ae-v1/progress.py andsequence-status.json, per-armtracked-service.status. Starterresumeexec39453completedLAUNCHED/reaped0; PID1818586finished. Firstfailedlauncherremainsimmutable,all96nativechecksPASS. No stoprequestapplies. E1B/30M firstthenA1B/1B, fullphysicalpre/postresets,originalsettingsunchanged. No heavybuild/test/archive orsealed-inputeditswhilemeasuring. Monitor40-50s. AfterbotharmsfullPASS+inactive run9compare-*.py scripts,reviewallmetricsincludingFPRandmissingroutevalues,writeNEWassessment-v1.json with explicit proceed_to_raw_validationdecision. Do not assumequalification==performanceacceptance. Rawv2toolsreadybutunexecuted; fullcontrolgate raw1Bv3reuse,raw8Mfixturethen1B/500Monlyifviable. Corehandlerv2preparednotinstalled; originalkernelpatternactive. Importstallverifiedfixed; longscan/performance/FPRvariation/earlierabort/productionparentOPEN.

2026-11-06T12:48:54.723615+00:00: Scan-v2qualification COMPLETE/PASS12:46:55Z,96/96focusedchecks,finalsource/inputsealsPASS; exec16469reaped0. BothnegativecontrolsPASS. FirstA/Elauncher FAILEDfinalize beforeplan/build/launch: finalizerkept relative scan-buffer-fill-v1 directory while requesting qualification-scan-v2.json. Originalstart-scan-ae-v2.py/statusscan-ae-start-v1 andfinalize-plan.py retained;exec46982reaped1. This was orchestrationpathfailure,notengine/testfailure.

VersionedcorrectionEXECUTING: performance-scan-buffer-v2-ae-v1/finalize-plan-v2.py pointsrightdirectory; scan-buffer-fill-v2/start-scan-ae-v2-resume.py,newstatusscan-ae-start-v2/status.json,exec39453,PID1818586/ticks437969136. FinalizationPASS12:48:09Z,plan/toolssealed; freshO3buildACTIVE. Samequalifiednative/source5d7ff4cd9fc840c606cb2125a3f6e2cbd04d97fce0463a6ad1e8c2539804fd92,settings/config/jobs32. No retestingneeded. Newunit axiom-ycsb-eval-static-scan-buffer-v2-ae-v1-20261106.service stillpendinglaunchatthischeckpoint. Monitoractualstate;EthenAfullrawresets,nofurtherheavyworkonmeasurement. After9comparisons,NEWassessmentmustexplicitlydecide proceed_to_raw_validation beforepreparedrawtoolsrun. Parentstallspecificfixverified; scan/E/FPRvariation/abort/productionOPEN.

2026-11-06T12:40:02.566765+00:00: Scan-v2 Release32/32 and ASan/UBSan32/32 COMPLETE/PASS; TSanBUILDactive. SamequalificationPID1761708/ticks437861998/exec16469. StartupPID1762267/ticks437862625/exec46982 stillWAITING_QUALIFICATION at scan-buffer-fill-v2/scan-ae-start-v1/status.json; no v2A/Eserviceyet. Allsource/scriptartifacts executed arefrozen. Source manifest5d7ff4cd9fc840c606cb2125a3f6e2cbd04d97fce0463a6ad1e8c2539804fd92; bothnegativecontrols andsmokePASS. E/Apacketpreparedwith9comparisons, auto finalization/build/EthenA onlyafter96PASS.

V2rawtoolingNOWPREPARED,NOTEXECUTED within scan-buffer-fill-v2: build-harness-scan-v2.py,prepare-scan-raw-plan-v2.py,check-scan-control-reuse-v2.py,prepare-scan-launches-v2.py,track-scan-raw-fixture-v2.py,track-scan-raw-1b-v2.py,progress-scan-raw-v2.py,compare-scan-raw-lifecycles-v2.py andrunner-scan-v2. Source/corequalificationpathsverifiedv2; fullcontrolstill acceptedgate raw1Bv3candidate. Newexplicitgate requires performance-scan-buffer-v2-ae-v1/assessment-v1.json field proceed_to_raw_validation=true in harnessbuild,planpreparation andruntimepreflight, plus bothnegativecontrols. Never set this merelyforcorrectnessPASS. Plannedoutputs fixture-scan-raw-8m-v2 andmeasure-scan-raw-1b-v2; units axiom-ycsb-eval-relational-scan-buffer-raw-fixture-v2-20261106.service and ...-1b-v2-20261106.service. Fullphysicalresets/fixedconfigretained; no rawplan/binary/launchyet. raw-preparation-v2.json recordsAST/seals. axiom-core-scan-v2.py preparedonly fornewexactharnesspath,NOTinstalled/enabled; originalkernelpatternactive. Rawcomparison/acceptanceafterA/E remainsgated. No moreoldEcontrolrepeatloop. Parentstallfixverified,scan/Equality/FPRvariation/abort/productionOPEN.

2026-11-06T12:32:08.542514+00:00: Single unchanged-gate E control COMPLETE/PASS12:25:05Z, unitinactive/MainPID0/exit0.180349ops/s/166.345s, native423.336818s, RSS2157880KiB. Comparedwith scan-v1: controlthroughput+17.6445%, native-6.6733%,RSS-3.4305%. ControlFPR0.060514 exceedsconfigured0.05target, versus scan-v1 0.039395; do not callqualityequivalent. Runs/scan2.86971,decodedpages4.64084. BothcomparisonsPASS; immutable performance-gate-e-control-v1/assessment-v1.json rejects scan-v1performance without claiminginternalcause. No more control-repeatloop; scan-v1rawlongmodelSKIPPED.

NEXT CANDIDATE IMPLEMENTED/FROZEN/SMOKEPASS: scan-buffer-fill-v2. source-scan-v2 manifest5d7ff4cd9fc840c606cb2125a3f6e2cbd04d97fce0463a6ad1e8c2539804fd92, three-fileoverlayongate. scan.cppb412479ef4c4e1570abc9e7a0905fa0d9d8e95f8bb8bedba55970a81e82fcd61, test9bb80e5232bed84040b971df671b866bb962ad97b2e4edce82ac383212267157, CMakeunchangedfromscanv1. IssueWave selects template once byexistingpersistentflag: bounded Scan oldplanner; continuingiterator pairedfillonly. No fields/resources/config/TRLMap/lifetimechanges. Fixture adds exactboundedmodel/submission assertion. BothnegativecontrolsPASS: oldgatefailmissingiteratoroverlap; rejectedscanv1failboundedsubmission. Fixedfixture/fullsmokePASS12:30:11Z; exec42884reaped0. Frozenexecutedsources/scriptsneveredit.

Qualification ACTIVE: qualify-scan-v2.py,PID1761708/ticks437861998,exec16469,scan-v2-qualification/status.json;Releasebuildactiveat12:31:40Z;32testsmode,ASan/TSanpending. Sameestablished24jobs/config/env. A/E starter ACTUALLYWAITING: start-scan-ae-v2.py,PID1762267/ticks437862625,exec46982. IMPORTANTstatusdirectory retainedname scan-ae-start-v1 WITHIN scan-buffer-fill-v2; do notlookforscan-ae-start-v2. Newfutureunit axiom-ycsb-eval-static-scan-buffer-v2-ae-v1-20261106.service; NOTlaunchedyet. Prepared packetperformance-scan-buffer-v2-ae-v1,9retainedcomparisons (includingrejectedscanv1 andfreshgateEcontrol),newboundednegativeevidence. After96PASS automaticallyseal/freshO3build/E1BthenA1B. Monitor40-50s. Rawtoolingcurrentlyonlypreparedinoldscan-buffer-fill-v1; STILLNEEDSadaptationtov2andexplicitperformanceviabilitygatebeforelaunch. Oldscancorehandleruninstalled/originalkernelpatternactive. Importforegroundstallverifiedfixed; longscan/E/FPRvariation/earlierabort/productionparentOPEN. Seev2decision-v2.json.

2026-11-06T12:17:51.563739+00:00: Scan A/E COMPLETE/PASS; original sequenceinactive/MainPID0/exit0. All7comparisons executedPASS and scan-buffer-fill-v1/assess-scan-ae-v1.py executed; immutable performance-scan-buffer-v1-ae-v1/assessment-v1.json stateCORRECTNESS_PASS_E_PERFORMANCE_UNRESOLVED. A1B643.179s/1554780ops/s (+1.1739% vs gate), native-0.6558%, peakRSS2342744KiB (-3.1218%). Aload257.945s; cleanup0.482188s. E153300ops/s (-8.6407%), native+3.3928%,RSS+0.4255%; E lower than all7retainedreferences. Bothfullresets/reopen/config/errorsPASS. Do not call scanperformanceaccepted or Edeficitnoise.

ONE UNCHANGED GATE E CONTROL ACTUALLY ACTIVE since12:17:27Z: axiom-ycsb-eval-static-gate-e-control-v1-20261106.service, MainPID1750484/ticks437784972, invocation82b5233e9d6b4d07bd8fa7242e4b4766. Packet performance-gate-e-control-v1; sequence-status.json,progress.py,e1b/tracked-service.status,launch-identity.json. Uses exact retained performance-ingest-gate-v1-ae-v1/build (NO rebuild), oldsource-gate-v1; unchangedE1B/30Mproperties/env/config/rawdevice/fullresets. No stoprequestapplies. Monitor40-50s, noheavywork. AfterPASS/inactive, run compare-original-gate-v1.py and compare-scan-candidate-v1.py in controlpacket, assess throughput, native/cleanup/resources and per-scan source/page work. Selectnextaction per scan-buffer-fill-v1/e-control-decision-v1.json; noautomatic repeatedcontrolloop. Rawlong-model remains ONHOLD untilviabilitydecision; rawtoolingnotexecuted. Importstallalreadyverifiedfixed; scan/E/abort/productionparentOPEN. docs/production/ingest.md nowdocumentsverifiedgate/rawresult andcaveats; gitdiffcheckPASS, activeplanhasno live-worktreeinputs.

2026-11-06T12:08:45.612535+00:00: Scan candidate E1B COMPLETE/PASS (reopen/cleanup/resets/errors/configuration), but performance NOT ACCEPTED:153300ops/s vs gate167799 (-8.6407%); fullnative453.6075 vs438.7224s (+3.3928%); RSS2234536 vs2225068KiB (+0.4255%). Scanavg615.89 vs555.46us, max434372.61 vs1345323.01us. Runs/scan3.63261 vs2.91617 (+24.57%), decodedpages5.42432 vs4.65269 (+16.58%); read-minus-decoded0.21822 vs0.21976, so extra unused prefetch is not supported by these counters. Cause of layout/work difference remainsunestablished. assessment-e-partial-v1.json retained under scan-buffer-fill-v1.

A ACTIVE in same sequence unit/MainPID1730730/ticks437638557. Loaded1B at3.8768M/s; at12:08:18Z completed251836737/1B mixedops,160s. No stoprequest. Continue40-50smonitoring; noheavywork. AfterfullA/reset/inactivestate, execute7AEcomparison scripts then prepared scan-buffer-fill-v1/assess-scan-ae-v1.py. Rawlong-model run ON HOLD pending E performance assessment. New decision e-control-decision-v1.json and prepare-e-control-v1.py PREPARED ONLY: exactly one E1B/30M control reusing unchanged prior gate binary/build, sameconfig/fullresets; no rebuild, A repeat or longmodel. Discriminates reproducible scan-specific deficit from contemporaneous old-binary slowdown/live-run work variation. If oldgate remainsfaster or inconclusive, keepcandidateunaccepted and constrain/redesign beforelongmodel; no repeated-controlloop. User informed. Raw8M/fulltools remainprepared, notexecuted. Originalkernelcorepattern stillactive; newscopedhandlernotinstalled. Importstallverifiedfixed; scan/E/abort/productionparentOPEN.

2026-11-06T11:53:40.361718+00:00: Scan E/A sequence ACTUALLY LAUNCHED11:53:03Z after all96focusedtestsPASS and freshO3buildPASS. Unit axiom-ycsb-eval-static-scan-buffer-v1-ae-v1-20261106.service, MainPID1730730/ticks437638557, invocation1b8f992100014c4baf7d875c2a4f0fa2. Starter PID1696472 completedLAUNCHED; exec65815 reaped0. Packet performance-scan-buffer-v1-ae-v1; sequence-status.json and progress.py, per-arm tracked-service.status forexactidentity. NOstoprequestapplies. E1B/30M first, thencompletephysicalreset,A1B/1B; unchanged configuration/env/properties/rawNVMe2/2TiB. Build ycsbSHA c624d8ecd7d2638bdc1121a9b51d518ad0432d7d002d58f9e52f2cbc8a09887d, formatter712699cc2fbab6a6f82e16db63890f9384afdf0bf85b20f5d2e4c3504de90245. No heavy builds/tests/archives or sealed-input edits during measurement;40-50sprogressupdates. Aftercomplete run7preparedcomparison scripts and NEW assessment before preparedraw8M/full1Bfollowup. Stallfixverified; scanperformancecandidateunmeasured, parentOPEN.

2026-11-06T11:52:23.386167+00:00: Scan qualification COMPLETE/PASS11:51:57Z:32/32Release,32/32ASan/UBSan,32/32TSan; final input/source sealsPASS, qualification-scan-v1.json. Same frozen source manifest1de0c5077475287d3b547d1a797cbbd8f4b5c574453cc50afd7403e5990429cc. Old-core negative control alsoPASS (expected specific failed dependency assertion). Qualification PID1670786 finished; exec19456 reaped. This establishes correctness/dependency coverage, not speedup.

Actual A/E starter PID1696472/ticks437570224/exec65815 advanced fromwaiting toBUILD11:51:58Z; finalizerPASS, plan/tools nowsealed. Do not edit those files. Fresh verified O3 build uses unchanged reference/args/jobs32; it will launch E1B/30M thenA1B/1B, fullphysicalpre/postresets, unit axiom-ycsb-eval-static-scan-buffer-v1-ae-v1-20261106.service. Once running no heavy builds/tests/archives. Monitor40-50s; afterward7comparisons and NEW assessment before preparedrawfollowup. Scoped core handler axiom-core-scan-v1.py preparedonly, NOTinstalled/enabled; originalkernelpattern remainsactive. Rawfixture/fullnotlaunched. Importstall alreadyverifiedfixed; slowiterator/performanceacceptance/earlierabort/productionparent OPEN.

2026-11-06T11:50:02.923311+00:00: User asked whether the stall is gone. Answered YES for verified 1B/500M import test: worst 1000-write batch 380.955s -> 51.102ms, versus original control 50.528ms; all500M writes and both1.5B models/reopen/resets PASS. This does not claim that long scans or broader production work are done. Continue authorized scan work; no stop request.

Scan qualification remains ACTIVE: PID1670786/ticks437531293, exec19456. Release32/32 and ASan/UBSan32/32 PASS; TSan built and first3 tests PASS, small-cache variant active. Normal scan passed under TSan; instrumentation increases runtime (Release8.68s). No inferred hang. Actual A/E starter launched11:41:40Z: PID1696472/ticks437570224, exec65815, scan-ae-start-v1/status.json WAITING_QUALIFICATION. It will seal/build/launch E1B thenA1B only after all96 PASS. Future unit axiom-ycsb-eval-static-scan-buffer-v1-ae-v1-20261106.service; no service launched yet.

Raw scan tooling PREPARED ONLY under scan-buffer-fill-v1: unchanged raw harness build linked to fresh scan-v1-smoke/build core; runner-scan-v1 copies validated runtime with exact32-test qualification gate; prepare-scan-raw-plan-v1.py explicitly reuses completed measure-gate-raw-1b-v3/candidate, not original preoptimization control. check-scan-control-reuse-v1.py, prepare-scan-launches-v1.py, track-scan-raw-fixture-v1.py, track-scan-raw-1b-v1.py, progress-scan-raw-v1.py and compare-scan-raw-lifecycles-v1.py prepared/AST PASS. No raw plan, binary or launch yet; raw-preparation-v1.json records scope. Next finish qualification/A-E, interpret7 retained-reference comparisons, build raw harness, validate control reuse,8M raw fixture then1B/500M full candidate. Keep fixed settings/completephysicalresets and no heavy work during measurements. Prepare scoped core-artifact routing for new binary before full raw run; original kernel pattern currently restored. Prior SIGABRT and E caveats remain open. Parent production/evaluation OPEN.

2026-11-06T11:40:52.106381+00:00: User asked whether half-hour reopen checks are needed after every test. Answered NO: actual pool/destination reopen0.96/16.5s; ~29min stages were exhaustive1.5B model scans. Continuing exhaustive scans on already rejected stall candidates wasted time. Working requirement: use focused small correctness/recovery fixtures for iteration; reserve full-scale model/reopen acceptance for a viable final candidate. Do not keep long verification running after an established rejection solely to finish a failed experiment; preserve rejection evidence and exact tracked-stop safeguards. No weakening of final correctness or representative settings; no blanket repeated large rerun campaign. User then asked whether stall is gone: answered YES for measured billion-record case (381s->51ms max batch, all500M writes and both1.5B models/reopenPASS). Questions did not stop continuing scan work.

Scan smoke and old-core negative control COMPLETE/PASS11:34:27Z; exec65877 reaped0. New fixture0.84s; old core failed specifically second independent slab read waited for first refill. Qualification ACTIVE via qualify-scan-v1.py, PID1670786/startticks437531293, exec19456. Release32/32PASS11:37:21Z (~37s tests after build); ASan BUILD active since11:37:25; TSan pending. source-scan-v1 frozen manifest1de0c5077475287d3b547d1a797cbbd8f4b5c574453cc50afd7403e5990429cc unchanged. Never edit executed source/scripts/reports. Next finish modes; fix actual failures with new version if needed.

Prepared only: ../performance-scan-buffer-v1-ae-v1 packet copied validated gate tools; new finalize-plan.py, sequence.py, progress.py,7 retained-reference comparison scripts,build-command.json,preparation.json. start-scan-ae-v1.py under scan-buffer-fill-v1 created/ASTchecked, NOT EXECUTED. Future unit axiom-ycsb-eval-static-scan-buffer-v1-ae-v1-20261106.service, E1B thenA1B, unchanged baseline property/env/config,32 buildjobs,fullphysical pre/postresets. Plan/tools seals/build/launch do not yet exist; finalizer refuses until qualification aggregatePASS. After qualifying, execute prepared launcher, monitor and assess E/A before representative scan validation. No needless repetition of accepted gate raw run. Earlier abort and E caveats remain open; gate corepattern restoration alreadyverified. Parent production/evaluation OPEN.

2026-11-06T11:34:32.353718+00:00: Gate raw1B v3 COMPLETE/PASS; both full1.5B models, exact500M writes, source-delete/reopen/state, actual raw pool/destination reopen, full physical pre/post resets and permissions PASS. Unit axiom-ycsb-eval-relational-ingest-gate-raw-1b-v3-20261106.service inactive/MainPID0/exit0. Native1614697 finished; old Main1614633 inactive. Original kernel core_pattern restored, NEW native-core-capture-v1/run-v3-restoration.json PASS/fresh. No stop request was issued. Comparison+assessment executed PASS; reports measure-gate-raw-1b-v3-comparison-raw-v1.json and assessment-gate-raw-1b-v3.json (state VERIFIED_IMPORT_STALL_REDUCTION_WITH_OPEN_CAVEATS).

Verified foreground result: max completed1000-writebatch51.102365ms vs original control50.527731ms, prior rejected copy380.955363s and group157.695070s; p50<=256us unchanged, p99 bound<=1024us vs<=512us retained as caveat. Primary370.260431s vs1153.243432s (-67.894%); fullnative4737.389581s vs5251.686134s (-9.793%); peakRSS5249140 vs5306560KiB (-1.082%); userCPU-9.366%,sys-15.554%. Read/write blocks+11.406/+12.306%; rawpeak604619407360 vs600273059840B (+0.724%). Quiescent/reopened routing1.5B entries, BPE10.69695232/10.409195605 excluding fences, zero reclamation/obsolete bytes. First/second full models1752.073604/1725.702380s: slow iterator remains unresolved. Reopen pool0.961633s,dest16.5005s; post-secondscan maintenance65.2037s. This successful run does not resolve earlier intermittent SIGABRT. Gate A/E Ethroughput/tail caveats remain. Parent production/evaluation OPEN, specific multi-minute foreground stall reduction now verified.

NEXT SCAN CANDIDATE ACTIVE BUILD: artifacts ../scan-buffer-fill-v1. freeze-scan-v1.py COMPLETE11:33:15Z, frozen source-scan-v1 manifest1de0c5077475287d3b547d1a797cbbd8f4b5c574453cc50afd7403e5990429cc. Exactly3-file overlay on qualified gate: src/database_scan.cpp815fe1ca987f0d5d89c6dceb6dee6559de6fc664a390bfdc4612c45ea42f01ea; new tests/test_scan_buffer_fill.cppbfebd364a30a10df28a10804ac9f468ffdaf1f8b499494abeaabfdfa666d83fe; CMakeLists9e2dc77211604b4a2c967cb150fa956f2c3b3c525613899375278b9f9a947748. Frozen executed source/tools must never be edited; new versions for failures/fixes.

check-scan-v1.py running since11:33:18Z, PID1667986/startticks437520050, execsession65877; tracking-check-scan-v1.json. ConfigurePASS; fresh Releasecore+test BUILD in scan-v1-smoke/build. Same native-v16r5 config/env/24buildjobs and benchmarklock. It next links identical new fixture against qualified old gate core, requires exact serial-read failure, then runs fixed fixture. Candidate UNQUALIFIED. New test covers held physical submission, full aligned/unaligned and straddling20KB models, deferred corrupt-page prefix, seeks/directions, shutdown/reopen. No new data slabs/workers/cache/routing knobs; two existing slabs fill together only after a full forward group is consumed; no cross-call pending I/O. See decision-v1.json. If failure preserve packet, inspect actual failure, new source/script version. After smoke/negative PASS run prepared qualify-scan-v1.py (32 focused tests/mode, Release reuses this fresh smoke build; ASan/TSan fresh). Then unchanged1B E followedbyA FIRST, before raw fixture/fullscan comparison using retained suitable control. A/E/raw tooling still TO PREPARE. Do not insert a diagnostic/rerun campaign. Continue40–50s updates and carry parent scope.

2026-11-06T11:02:17.405453+00:00: Gate raw1B v3 first full1.5B model PASSED in1752.073604s (29m12s); source1B range deletion0.036273s and source Flush0.018986s complete at11:01:32Z. Same tracked unit/MainPID1614633/native1614697, no stop request; remaining source maintenance, close/reopen, second full1.5B model, final source check and full raw reset/permissions/core-pattern restoration. Import/writer primary measurements unchanged (worst batch51.102365ms, primary370.260431s); final acceptance still PENDING. Continue40–50s monitoring.

Prepared (not executed) ingest-compaction-performance-v1/assess-gate-raw-1b-v3.py runs AFTER compare-gate-raw-lifecycles-v2.py measure-gate-raw-1b-v3. It checks complete lifecycle, serviceinactive, original kernel core pattern and fresh restorationreceipt, then NEW assessment. Scan prep is complete: scan-buffer-fill-v1/freeze-scan-v1.py -> check-scan-v1.py (fresh Release smoke + same new fixture linked against qualified old gate core) -> qualify-scan-v1.py (32 tests/mode; Release reuses that fresh smoke core, ASan/TSan fresh). Three scripts AST PASS only; all native scan draft UNCOMPILED/UNTESTED. No script launched. Freeze refuses until gate full PASS/accepted assessment and benchmarklock available. Only live CMake change versus frozen gate is the new scan_buffer_fill registration, verified. Final A/E priority and raw configuration/reset rules remain. Earlier abort/E caveats/slow iterator/production OPEN.

2026-11-06T10:48:53.474307+00:00: Gate raw1B v3 remains ACTIVE, first full1.5B model underway since10:32:20Z; no stop request. Foreground worst completed1000-writebatch51.102365ms and primary370.260431s saved in gate-performance-partial-v2.json. Quiescent route count1.5B, BPE10.69695232 excluding fences, zero reclamation errors/obsolete bytes. Final correctness/reopen/resource/reset acceptance PENDING.

Separate SOURCE PREPARATION ONLY for the already-open slow scan issue: docs in artifact ../scan-buffer-fill-v1/decision-v1.json. Live src/database_scan.cpp drafts paired reads into both existing slabs after a full forward group is consumed; no extra data slab, worker, configured depth, cache or TRLMap changes. Preserve borrowed fields before overwrite, and only demanded request failure invalidates current read; speculative suffix failure is checked at its boundary. New tests/test_scan_buffer_fill.cpp and CMake registration draft actual paired-submit hold/negative-control, exact aligned/unaligned and large-value models, valid-prefix corruption, seeks/direction, shutdown/reopen. UNCOMPILED/UNTESTED. Live source was byte-identical to frozen gate before draft; active sealed plan has no live-worktree inputs. No measured input modified and no native build/test/archive ran.

Prepared freeze-scan-v1.py and qualify-scan-v1.py in that artifact directory; AST only PASS. Freeze requires active raw state PASS plus final assessment and acquires benchmark lock. Fresh modes use exact native-v16r5 configuration/environment;32 focused tests per mode, targets mapped explicitly for variants. Still need smoke/negative-control tooling, static review and then freeze/build ONLY AFTER current gate full lifecycle/comparison/assessment/reset/core-pattern restoration. Never substitute scan prep for finishing gate acceptance. Temporary exact-harness core handler still active, ExecStopPost restores; verify receipt. Intermittent abort/E caveats/slow iterator/production remain open.

2026-11-06T10:33:40.358568+00:00: Gate raw 1B v3 import and all 500M writes completed. Worst completed 1000-write batch 51.102365ms versus control 50.527731ms, previous copy 380.955363s and group 157.695070s. Histogram p50 <=256us unchanged; p99 <=1024us versus control <=512us. Import 325.260075s; natural maintenance 44.292318s; fixed warmup+writes+import+Flush+maintenance 370.260431s versus 1153.243432s (-67.894%). Foreground stall reduction measured, NOT final acceptance. Use gate-performance-partial-v2.json (v1 has an invalid inferred last-write-time field; direct timings unchanged).

Same active unit axiom-ycsb-eval-relational-ingest-gate-raw-1b-v3-20261106.service, MainPID1614633/ticks437035802, invocation696e7a0c78e54cc5ab81ee55870b2687, native1614697/ticks437038080. First full 1.5B model began about10:32:20Z. Finish both complete models, source checks/deletion, actual raw-pool/destination reopen, reset/permissions, then compare-gate-raw-lifecycles-v2.py measure-gate-raw-1b-v3 and NEW final assessment including batch latency and resource bounds. No stop request applies. No heavy work or frozen input edits during measurement. Report every40–50s. Temporary kernel core handler remains active with exact-unit ExecStopPost restoration; verify original pattern restored and preserve NEW run-v3 restoration receipt on exit. Intermittent SIGABRT remains unresolved; E performance/tail caveats and slow public iterator remain open, as do production/evaluation parent objectives.

2026-11-06T10:13:10.173274+00:00: Crash-onlydiagnosticv2 full1Bloadcompletedwithoutabort; declaredloadendpointstopviaexactguard, WINDOW_ENDED/reset+permissionsPASS10:08:02Z, exec39512reaped0. PriorGDBload343salsonoabort. These areinconclusiveforintermittentSIGABRT,notperformance. No rootcause/fixclaim.

Corecapture repairedasartifactroutingONLY: root-owned /usr/local/sbin/axiom-core-v1 forwards originalapport/args; setsAPPORT_COREDUMP_DIR to ingest-compaction-performance-v1/native-core-capture-v1/cores ONLYforUID1000 andexactharness-gate-v2/probeexecutables. DirectprobePASS; immutableprobe-restoration.json saved. /proc/sys/kernel/core_pattern currentlytemporarilyrouteshelper; originalpattern in native-core-capture-v1/status.json. User-unitExecStopPost sudohelper --restore restoresoriginalonexit; MUSTverifyandpreservelaterrestorationreceipt. Allotherprocesses retainoriginalapportbehavior. Noengine/environment/configchange. Corefiles/logs onnvme1,neverrawnvme2.

FULL1B/500M replacementv3 ACTIVE: axiom-ycsb-eval-relational-ingest-gate-raw-1b-v3-20261106.service MainPID1614633/ticks437035802, invocation696e7a0c78e54cc5ab81ee55870b2687. Samefrozenplan b8d64883718a363083bb039d1083a8bc86c5622c1de5e16163fffeee4323f5ef,runner-gate-v2,harness-gate-v2SHA91157200f1a1b44eb9efb3b61511a6ef3b2983a403f4100680bcdaf69ab96d3b,fixturev2PASS,controlreused. NoGDB/preload. Tracking tracking-gate-raw-1b-v3/tracked-service.status; result measure-gate-raw-1b-v3/status.json; submit-gate-raw-1b-v3.json includesexactlaunch+capture/restorationhook. progress-gate-raw-v3.py 1b. NO stoprequestapplies. Monitor40–50s; ifabortrecursinspectretainednativecorebeforeanotherlaunch. Otherwisefinishoriginalfullimport/write/maintenance/models/reopen/reset acceptance. Compareusing compare-gate-raw-lifecycles-v2.py measure-gate-raw-1b-v3; newassessmentinclmaxcompletedbatch. Parentstall/unresolvedabort/Eperformancecaveat/slowiterator/productionOPEN. Noheavyworkduringmeasurement.

2026-11-06T10:03:11.673233+00:00: GDBdiagnosticv1 endedatdeclared450s viaexactguard (assistantdeadline,notuserstop),WINDOW_ENDED/fullphysicalreset+permissionsPASS10:01:11Z; exec40402reaped0. Full1Bload343s,noabort; nofailurestack/noresolution. Service1600347inactive. Do nottreatasvalidperformance.

Crash-onlydiagnosticv2 ACTIVE: unit axiom-ycsb-eval-relational-ingest-gate-abort-diag-v2-20261106.service MainPID1607458/ticks436972394,invocationbc0f54558bf2445a955d74ef4335ad9b,started10:02:02Z,native1607516 (ticksinstatus). diagnose-gate-abort-v2.py usesSAMEfailedharness-gate-v2binary/profile/1Bargv withpreviousabort-trace-v1.so LD_PRELOAD andnewtracepath; noGDB. Diagnostic-onlyLimitCORE0 avoidsfailedOSdump; tracecapturesactualSIGABRTcallerstack. Watcherwatch-gate-abort-diag-v2.py exec39512 stopsviaexactguard afterloadcompletionor450s(noabort),orletsabortcapturecleanupfinish. Filesdiagnose-gate-abort-v2/status.json,tracked-service.status,native.log,abort-stack.log. Fullphysicalpre/postresets/permissions. No userstoprequest. Nextinspectcapturedstack+ownershipandfixspecificrootcause; no blindrepresentativererun. Ifwindowdoesnotreproduce,recordinconclusiveandselecttargetednextevidence. Parentimportstall/Eperformancecaveat/slowiterator/earlierabort/productionOPEN; report40–50s.

2026-11-06T09:55:00.253286+00:00: Full gate raw1B-v2 FAILED withSIGABRT(exit-6) during sourceLOAD~74s, beforeimport/writerwork. No validity/latency result. Post-run fullphysicaldiscard/empty2TiBformat/permissionsPASS09:50:01Z, unitfailed/MainPID0. OSapport attemptedcoredump but abortedwrite anddeletedfile; no usablecore. Previousgroup06:31SIGABRT remainsunresolved; no commoncauseproven. DoNOTblindlyrerun.

Boundeddebugger diagnosticACTIVE: unit axiom-ycsb-eval-relational-ingest-gate-abort-diag-v1-20261106.service,MainPID1600347/ticks436921118,invocation520e102c67eb4535b60c9a2b8a536d81,started2026-11-06T09:53:29Z; GDB1600406/ticks436921913. Scriptdiagnose-gate-abort-v1.py anddiagnose-gate-abort-v1/status.json/tracked-service.status/gdb.log. SAMEfailedharness-gate-v2binary+1B/500Margv/profile,onlypaths+GDBdiffer;noacceptedmeasurement. CaptureSIGABRTthreadbtfull45+allbt16 thennormalquit/reset. Watcherwatch-gate-abort-diag-v1.py exec40402 bounds450s; ifnocapture itrecordsassistantdeadline-stop andusesexactguard,notuserstoprequest. No userstopapplies. Aftercaptureinspectstack/ownership,implementtargetedfix+regressiontest; preservegate-v1source/A-E/failedpackets. Parentimportstall/Eperformancecaveat/slowiterator/earlierabort/productionOPEN. Report40–50s.

2026-11-06T09:49:06.617209+00:00: Gate rawfixturev2 COMPLETE/PASS; both8Msource/4Mwriter fullmodels/sourcechecks/rawpool+destreopen/fullphysicalresets/permissionsPASS. Serviceinactive/MainPID0/exit0. Assessment-gate-raw-fixture-v2.json usesvalidatedreaders. Candidatefullnative36.545778s vs39.342423; primary3.649121s vs7.390129; peakRSS714968 vs733720KiB; rawpeak5100273664Bsame. Worstcompleted1000-writebatch5.660469ms vs5.961579ms (bothp50<=256us,p99<=4096us); no-completion interval includes writer exhaustion and is NOT batchlatency. Harnessv2 rawargumentpreflightPASS. Engine/source/A-Eunchanged.

FULL1B/500M CANDIDATE ACTIVE: axiom-ycsb-eval-relational-ingest-gate-raw-1b-v2-20261106.service MainPID1597763/ticks436888616,invocation3cf362692e9b43aba9edc149057638dc. Tracking tracking-gate-raw-1b-v2/tracked-service.status; result measure-gate-raw-1b-v2/status.json; launch-gate-raw-1b-v2.json/submit-gate-raw-1b-v2.json. PlanSHAb8d64883718a363083bb039d1083a8bc86c5622c1de5e16163fffeee4323f5ef. Exactvalidatedcontrol measure-raw-1b-v2/candidate reused; nofresh1Bcontrol. RawNVMe2/2TiB/fullphysicalpre/postreset/LimitCOREinfinity/allsettingsunchanged. NO stoprequest applies. Monitor progress-gate-raw-v2.py 1b every40–50s. Finish import+exactwrites+naturalmaintenance,bothfull1.5Bmodels,actualrawpool/destreopen,sourcechecks,finalreset/permissions. Thencompare-gate-raw-lifecycles-v2.py measure-gate-raw-1b-v2 andnewassessmentinclwriter-summarylatency. Do notclaimparentstallfixedfromfixture. Eperformance/tailcaveat,slowfullscan,earlierSIGABRT,production/evaluation remainOPEN. Noheavyworkduringmeasurement.

2026-11-06T09:45:12.867601+00:00: Rawfixture gate-v1 FAILED09:41:53Z beforecandidateDBcreation: wrong sibling range_move_live.h selected when recompiling identical .cpp from engine-source directory; unknown --raw-device. Control8M/4M fullmodel/reopenPASS42.319s. Bothpostresets/permissionsPASS; old1594545 unitfailed/MainPID0. Assessment-gate-raw-fixture-v1.json preservesfailure. Correctedbuild-harness-gate-v2.py compiles original validatedraw harness at originalpath (explicitlyseals rawhelper) usingfreshgateheaders/archive; parse-onlyrawargumentpreflightPASS; buildPASS/exec81570reaped0. Noengine/source/qualification/A-Echange orrerun.

Fixturev2 ACTIVE: axiom-ycsb-eval-relational-ingest-gate-raw-fixture-v2-20261106.service MainPID1595752/ticks436869664,invocation4f4591d52a184161a05eb2c1947fe4c9. Newplan measurement-plan-gate-raw-v2.jsonSHAb8d64883718a363083bb039d1083a8bc86c5622c1de5e16163fffeee4323f5ef;7reusechecksPASS; allv2inputssealed. Exec94766reaped0. Tracking-gate-raw-fixture-v2/tracked-service.status; fixture-gate-raw-8m-v2/status.json; progress-gate-raw-v2.py fixture. No stoprequest; LimitCOREinfinity/fullphysicalresets/unchangedsettings. NextbothfixturearmsPASS thenpreparedlaunch-gate-raw-1b-v2.json (notv1) /track-gate-raw-1b-v2.py; raw1B/500M candidate reusesfullcontrol. Parentstalls/Eperformancecaveat/slowiterator/earlierabort/productionOPEN.

2026-11-06T09:41:13.129824+00:00: Gate A/E COMPLETE/PASS09:36:45Z, serviceinactive/MainPID0, allfullphysicalresets/reopen/config/readerrorgatesPASS/root:disk0660. SixcomparisonreportsPASS; assessment-v1.json stateCORRECTNESS_PASS_PERFORMANCE_CAVEATS_CONTINUE_IMPORT_VALIDATION. E167799ops/s, load258.187s/run178.786s/cleanup1.65063s/native438.722359s/RSS2225068KiB. A1536740ops/s, load256.593s/run650.728s/cleanup0.496093s/native908.157489s/RSS2418236KiB. VsgroupE-3.3065%,A-0.1475%,RSS-1.4715/-2.1543%; Evsfirstpreopt-0.3486%,repeat-7.5044%,raw-read-15.5503%. No equivalenceclaim. Emaxscan1.345323s exceedsall6baselines; unresolvedtailconcern, avg/p99closetogroup. EfinalroutingBPE9.7537189exfences/FPR0.039479/40267falsecandidates. A finalrouting/FPRsuppressedbydocumentedshutdownrollback-requires-reopen (alsoseeninpriorruns); do notsubstitute reopendata or infernewbug. Source/modelsreopenPASS.

FreshrawharnessBUILD PASS from qualifiedgate fullcore, unchangedharnesssourceandcompilerflags; exec69678reaped0. Preparedplan measurement-plan-gate-raw-v1.jsonSHA30421bbd58ebcee63f232d2f48fbf9131fd169449568081f265d63c9af3e0860;7controlreusechecksPASS. Plan/runner/harness/launchinputs nowFROZEN, neveredit. Raw8M/4MfixtureACTIVE: unit axiom-ycsb-eval-relational-ingest-gate-raw-fixture-v1-20261106.service,MainPID1594545/ticks436841148,invocation6f44c5aab80d4967b797d0bd82798742,started09:40:19Z. Tracking tracking-gate-raw-fixture-v1/tracked-service.status; result fixture-gate-raw-8m-v1/status.json; progress-gate-raw-v1.py fixture. ServiceLimitCORE=infinity, unchangedengine/profile, fullphysicalpre/postresetsforeacharm. Submitexec77073reaped0. No stoprequest.

Nextfinishbothfixturearms/fullmodels/reopen/reset,inspectlatency/gates; launchprepared1B/500M candidate via launch-gate-raw-1b-v1.json/tracker withLimitCORE=infinity, reusedvalidcontrol. Monitor40–50s, nootherheavywork. Foregroundmulti-minutestall stillunverifiedat1B; Eperformancecaveat,slowiterator,earlierabortandproductionremainOPEN.

2026-11-06T09:21:58.049383+00:00: Gate E1B/30M COMPLETE/PASS09:21:01Z, errors0/reopen/fullphysicalpostreset/permissionsPASS. Load258.187s, run178.786s=167799ops/s, cleanup1.65063s, peakRSS2225068KiB. Vspriorgroup173537ops/s: throughput-3.306%, RSS-1.472%; load-0.198%. Scanavg555.46us vs555.61, p995861.38us same, p99.9=18432us vs18317.31; p99.99=35913.73 vs34013.18; max1345323.01us vs169345.02us. Worstscanoutlierrequiresreporting; no equivalence/win claim. Full6baselinecomparison/assessment waitsA.

A1B/1B nowACTIVE, sameunit1575256/ticks436678960/invocation1921acd92be44d32a711d5c2ead80032, Acontroller1583390, started09:21:01Z, nativeidentity{'native_pid': 1583451, 'native_start_ticks': 436727309}. FullphysicalpreAreset required/runnerchecks. No stoprequest. Monitor40–50s, no nativeworkduringmeasurement. AfterAcomplete fullcomparisons/assessment then preparedgate raw8M/full1B validation; parentimportstallandproductionOPEN.

2026-11-06T09:13:55.441472+00:00: Gate-v1 fresh verifiedO3 build PASS; 1B E/A sequence ACTIVE since09:13:07Z. Unit axiom-ycsb-eval-static-ingest-gate-v1-ae-v1-20261106.service, MainPID1575256/ticks436678960, invocation1921acd92be44d32a711d5c2ead80032, Econtroller1575259, Enative1575315/ticks436679909. Packet performance-ingest-gate-v1-ae-v1; sequence-status.json ande1b/tracked-service.status authoritative. Startup exec33871 andqualification48516 both reaped0. Full physical pre-E reset/empty2TiBstart PASS. Eloaded50,776,379 at10s; A notstarted. NO stoprequest applies.

No native edits/builds/tests/archives during measurement. Use packet progress.py, report40–50s, finish E1B/30M thenA1B/1B with fullphysical resets perarm. After sequencePASS/inactive, execute6comparisons and write NEW assessment; then preparedgate rawharness/plan/reuse/launchprep,8Mfixture and1B/500M candidate using validcontrol. Gate qualification99focusedPASS, sourcebf021e5a3349e60580735a65bbc69f1434a073674a71fa50770c29122e53eff3; representative speedup/foregroundstall acceptance stillpending. Slowiterator/earlierabort/production/evaluation OPEN.

2026-11-06T09:12:46.917022+00:00: Gate-v1 qualification COMPLETE/PASS:33Release/33ASan/33TSan in fresh native builds, finalinputsealsPASS; old-gate negativecontrol reproduced idle+queued+sleeper at33660rounds, fixed500000handoffsPASS in everymode. Aggregate qualification-gate-v1.json; manifest bf021e5a3349e60580735a65bbc69f1434a073674a71fa50770c29122e53eff3. This is99focusedchecks, not a new full native suite or speedup claim. Qualification exec48516 complete (reap result). TSan replay passed within its established fixturedeadline.

A/E continuation exec33871/PID1501115 ACTIVE BUILD: plan/tools sealed and fresh verifiedO3 build running in performance-ingest-gate-v1-ae-v1. Future unit axiom-ycsb-eval-static-ingest-gate-v1-ae-v1-20261106.service not yet launched. Afterbuild automatically E1B/30M thenA1B/1B with exactbaseline settings, rawnvme2/2TiB and fullphysical pre/postresets. Monitor40–50s; no edits/builds/tests/archives during measurements. FollowingE/A:6comparison scripts plus NEW assessment-v1.json, then preparedgate rawharness/plan/reusecheck/launchprep, raw8Mfixture and1Bcandidate. No userstoprequest applies. Parent importstall/slow scan/earlierabort/production/evaluation remain OPEN.

2026-11-06T09:00:30.003097+00:00: Gate-v1 Release33/33 and ASan/UBSan33/33 now PASS with finalinputsealsPASS; ASan complete08:59:24Z and logs clean. ASan replay_bulk PASS156.18s under unchanged180s timeout (activeCPU; no gatehang). Fresh TSan build ACTIVE since08:59:27Z; exact established native environment/liburing and24buildjobs. Same qualification48516/PID1496871 and E/A continuation33871/PID1501115 waiting. No representative run active, rawnvme2 remains empty/root:disk0660. Finish33TSan then fresh verifiedO3 and E1B->A1B; compare/assess before preparedgate rawfixture/1B. Parent import-stall improvement, slowiterator, unexplainedearlierabort andproduction/evaluation remain OPEN.

2026-11-06T08:53:08.454141+00:00: Gate-v1 fresh Release33/33 PASS, finalinputsealsPASS. ASan fresh build ACTIVE (24/33 test binaries built), followed by TSan; same qualification exec48516/PID1496871 and A/E waiting exec33871/PID1501115. Gate raw followup is PREPARED ONLY: runner-gate-v1 plus build-harness-gate-v1.py, prepare-gate-raw-plan-v1.py, check-gate-control-reuse-v1.py, prepare-gate-launches-v1.py, track-gate-raw-fixture-v1.py/track-gate-raw-1b-v1.py, compare-gate-raw-lifecycles-v1.py, progress-gate-raw-v1.py. New rawharness recompiles unchanged source against fresh gate headers and links fresh gate-v1-release/libaxiom_core.a; obsolete inline-gate objects must not be reused. No rawharness build/plan/launch yet; E/A must finish and be assessed first. Future rawservice needs LimitCORE=infinity. Failed slot E assessment-v1.json now explicitly reconciles stale parent sequence RUNNING status with exactstop, failedarm, postreset and inactiveunit; it is invalid for performance. Parent stall/slow scan/earlierabort/production/evaluation remain OPEN.

2026-11-06T08:46:54.510645+00:00: Gate handoff fix IMPLEMENTED/FROZEN source-gate-v1, manifest bf021e5a3349e60580735a65bbc69f1434a073674a71fa50770c29122e53eff3 (4125files). Three-file overlay vs slot: pressure_io_gate.h atomic ordering, new test_pressure_io_gate_handoff.cpp, CMake registration. SC publication CAS + ownership CAS(success/failure) + idle retirement store + post-retirement arrival load prevent two-location lost wakeup; unchanged same-pipeline load-only fast path, weighted finite batches, stack-node lifetime, completion independence and all resource settings. Old source-slot gate reproduced exact idle+queued+sleeper failure at33660rounds; gate-v1 same test PASS500000rounds in0.265s. Negative-control and smoke evidence retained, no representative performance claim.

Fresh qualification ACTIVE via qualify-gate-v1.py exec48516/PID1496871/ticks436508905; gate-v1-qualification/status.json authoritative. Full fresh axiom_core builds using exact native-v16r5 CMake/environment/dependencies,24buildjobs,33selected tests serially in Release/ASan/TSan (19slot/import plus14gate/scheduler/I/O). No old inline-gate objects reused. Release build active; not yet a qualification PASS. Forbidden tests remain unexecuted.

Tracked continuation ACTIVE: start-gate-ae-v1.py exec33871/PID1501115/ticks436515806 WAITING_QUALIFICATION. Prepared packet performance-ingest-gate-v1-ae-v1, future unit axiom-ycsb-eval-static-ingest-gate-v1-ae-v1-20261106.service. It waits qualification then seals, fresh verified O3 benchmark build32jobs, E1B/30M thenA1B/1B, unchanged rawnvme2/2TiB/full physical resets. No A/E service launched yet. Prior failed slot run stopped/reset as below; no user stoprequest. After correct E/A complete compare6valid baselines and write assessment; then successor gate raw8M/full1B import validation. Old prepared slot rawtools must not run their obsolete binary. Parent objectives remain OPEN; report40-50s.

2026-11-06T08:41:51.701605+00:00: Slot-v1 A/E FAILED during E load around219.6M/1B, ~319inserts/s, zero compaction I/O. A NOT STARTED. Debugger capture diagnostic-e-load-owner-v2 proves idle PressureIoGate(selecting=4), one published merge-read node, selected=false/selector=false, sleeping with no active selector. Gate source unchanged from prior grouping candidate. This is a lost admission wakeup, not a valid throughput result or evidence attributing it to slot allocation. GDB08:33:38 and08:38:50 attachments make this run diagnostic.

Exact failed run STOPPED through guard: unit axiom-ycsb-eval-static-ingest-slot-v1-ae-v1-20261106.service, historical MainPID1494587/ticks436423094, native1494647/ticks436424043, invocation377f859443fc442d8004189995b8e265. Agent-initiated execution-failure stop receipt stop-stalled-e-v1.json; not a user stop request. Stop exec87500 reaped0. Unit inactive/MainPID0; post-run full3.75TB physical discard, empty2TiB format and permissions PASS08:39:44Z; root:disk0660. No representative run active. Preserve frozen slot-v1 source/binary/reports; do not reuse its packet.

Next: fix publication/selector-retirement ordering in a NEW gate-v1 overlay, reproduce lost handoff in bounded focused fixture, qualify scheduler+slot/import correctness with established profiles, then NEW fresh verified O3 E1B/30M and A1B/1B FIRST. Only after successful A/E compare: raw8M model/reopen fixture, then1B/500M import with valid reused control. Existing raw slot scripts are prepared, unexecuted, and now require successor source/harness qualification. Parent foreground-stall, slow full scan, earlier unexplained SIGABRT, production/evaluation remain OPEN. Preserve all established settings and40–50s updates.

2026-11-06T08:31:48.099707+00:00: Slot-v1 qualification COMPLETE/PASS at08:29:23Z: exactly19Release/19ASan/19TSan, finalinputsealsPASS; held-import negativecontrolPASS. Aggregate qualification-slot-v1.json; source manifest575d2d724c5326d3201d0eb1f4451b56d2ee71d04a1b4db9781040a7a108f10c. Continuation exec8263 reaped0. This is focused qualification, not a new full native suite or representative speedup claim.

Fresh verified O3 build PASS. Slot A/E sequence ACTIVE: unit axiom-ycsb-eval-static-ingest-slot-v1-ae-v1-20261106.service, MainPID1494587/ticks436423094, invocation377f859443fc442d8004189995b8e265, started08:30:29Z. Packet performance-ingest-slot-v1-ae-v1; sequence-status.json/tracked-service.status authoritative. Startupcontroller exec36969/PID1437403 LAUNCHED (reap if needed). ycsbSHA5e441688fc340a9ed93bfb7dfda3c644b79134775fc966dcc49f8e7ba3e64497, formatterSHA2fbe3f8d0b7a31e18747312133b77f2ac673c93b1984012cfcc435b9fa78dbc6. No stoprequest applies. E1B/30M thenA1B/1B, exact established settings/rawnvme2/2TiB and fullphysicalreset pre/post eachlifecycle. At08:31:08 Eloaded126318423/1B at30s.

No native edits/builds/tests/archives during A/E measurement. Monitor progress.py and report40-50s. After sequencePASS/serviceinactive run6prepared comparison scripts and NEW assessment-v1.json; then prepared slot rawharness link/plan/reusegate/launch prep, raw8Mfixture and1Bcandidate reusing validcontrol. Use corelimit infinity for new rawservice. Parent foregroundstall is fixed in deterministic tests but unaccepted until representative latency/resources; prior groupedcandidate rejected157.695s, earlierSIGABRT and slowiterator stillOPEN. Production/evaluationOPEN.

2026-11-06T08:18:40.952461+00:00: Slot-v1 negative control PASS: unchanged group binary failed the new held-import multi-wrap test as expected after30s, confirming it catches the dependency. Same test on slot-v1 Release PASS in1.166s, with all4 WAL/rollback variants and full/reopen models. All19 Release tests and all19ASan/UBSan tests nowPASS with finalinputsealsPASS. TSan ACTIVE (1/19 at08:18:20Z, grouped import test running). Frozen source/inputs unchanged; no representative improvement claim yet.

Controllers remain exec8263/PID1436300/ticks436068329 (qualification), exec36969/PID1437403/ticks436080736 (waiting qualification then freshO3+1B E/A). No A/E service launched yet. Finish19TSan, allow tracked build/launch, monitor40-50s. Next after A/EPASS:6 prepared comparisons plus NEW assessment, then prepared raw8M and1B candidate; include service corelimit infinity. Prior grouped latency rejection/earlier unexplainedabort/slowiterator remain open. Parent objectivesOPEN.

2026-11-06T08:04:10.583176+00:00: Grouped raw1B v2 COMPLETE/PASS; native lifecycle4726.231146s, both1.5B models1738.62/1717.03s, rawpool/destination reopen0.847146/16.4394s, source-state checks, final full physical reset and permission restoration PASS. Unit inactive/MainPID0/exit0; watcher48653 reaped0. Final comparison measure-group-raw-1b-v2-comparison-raw-v1.json and assessment-group-raw-1b-v2.json COMPLETE. REJECTED_FOREGROUND_LATENCY_REGRESSION:157.695s batch vs50.528ms, despite fixedwork1153.243->390.264781s(-66.159%) and fullnative5251.686->4726.231s(-10.005%). PeakRSS5306560->5471552KiB(+3.109%); CPUuser-10.422%,sys-16.432%; input/output blockcounts+11.372/+12.303%; rawpeak600273059840->605168861184B(+0.816%). Quiescent/reopened routing BPEexfences10.695284/10.404382, exact1.5B routes, zero reclamation/obsolete errors. No pointFPR measurement. Prior groupedv1 unexplained SIGABRT remains unresolved.

Slot candidate now FROZEN and qualification ACTIVE since08:02:56Z via continuation exec8263/PID1436300/ticks436068329. source-slot-v1 manifest575d2d724c5326d3201d0eb1f4451b56d2ee71d04a1b4db9781040a7a108f10c,4124entries, eight-file overlay receipt. Never edit these source or executed scripts/results. slot-v1-qualification/status.json stateRUNNING; new held-import negative control runs against unchanged group binary first, then19 Release/19ASan/19TSan. No performance claim for new candidate yet.

A/E continuation exec36969/PID1437403/ticks436080736 remains WAITING_QUALIFICATION. AfterPASS it builds exact O3 profile and launches prepared1B E thenA. No A/E service yet, no stoprequest. After6 comparisons and new assessment, prepared raw8M fixture then1B candidate; rawlink includes qualified groupTRLMap plus new database/allocator/ingest. Rawsettings/completephysicalresets unchanged. Parent stall, slow scan, abort, production/evaluation remain OPEN; report40-50s.

2026-11-06T07:34:17.819893+00:00: Grouped v2 first1.5B key/value model PASS1738.62s. Actual rawpool reopen0.847146s and destination reopen16.4394s PASS; secondfull1.5B model now active since07:32:32Z. Existing run identity/no-stoprequest unchanged; latency rejection157.695s and unexplained earlierabort remain open.

A/E continuation is now ACTIVE WAITING_QUALIFICATION, not merely prepared: start-slot-ae-v1.py, exec36969, PID1437403/ticks436080736, status slot-ae-start-v1/status.json. It waits for slot qualificationPASS (and refuses failed predecessor controller), then finalizes the prepared packet, performs fresh verified O3 build, launches E1B/30M thenA1B/1B under axiom-ycsb-eval-static-ingest-slot-v1-ae-v1-20261106.service. This service is NOT yet launched. Preserve exact baseline configuration/raw full resets. Continue monitor40-50s. Qualification controller exec8263/PID1436300/ticks436068329 still waits for current full lifecycle before any heavy work. After future A/Ecomplete run6 comparisons and assessment before prepared rawfixture/1B followup. Parent objectives OPEN.

2026-11-06T07:32:09.227547+00:00: Next generation-allocation candidate is IMPLEMENTED in live source, NOT YET compiled/tested. Eight-file overlay: CMakeLists, bucket_id_allocator.h, database.h, bucket_id_allocator.cpp, database.cpp, database_ingest.cpp, recovered_l0_cohorts.cpp and new ingest_generation_progress.cpp. Preferred modulo placement remains; fallback requires an entirely free existing range, sibling binding persists until final retirement, routing uses actual bucket ID, recovery rejects mixed/split logical ownership. No TRLMap layout, resource setting, worker, geometry or storage change. Test holds import before commit and forces3 configured physical cycles of independent Write/Flush, with WAL on/off, rollback, old snapshot and complete/reopen models. Allocator tests cover fallback/retirement/capacity/nonmodulo recovery/split rejection.

Actual continuation ACTIVE: continue-slot-v1.py, exec8263, PID1436300/ticks436068329, status slot-v1-continuation/status.json, stateWAITING_GROUPED_LIFECYCLE. It waits for exact grouped-v2 lifecycle PASS plus service inactive/MainPID0, verifies sealed live overlay/script hashes, runs NEW full comparison and assessment, freezes source-slot-v1, runs held-import regression negative control against old group binary, then19 focused tests in Release/ASan/TSan. No heavy work while waiting. These sealed native overlay files and controller inputs must NOT be edited; failures require versioned correction. No new source manifest/binaries/qualification yet.

A/E packet performance-ingest-slot-v1-ae-v1 is PREPARED ONLY: fresh verified O3, E1B/30M thenA1B/1B, exact baseline properties/environment/storage/full resets. start-slot-ae-v1.py prepared but NOT launched. After qualificationPASS launch it, inspect6 comparisons and write new assessment before raw followup. runner-slot-v1 plus build-harness/prepare-plan/control-reuse/launch/tracker/progress/compare scripts are PREPARED, not executed. Harness must link new ingest/database/allocator objects plus qualified group-v1 TRLMap. Raw8M fixture then1B/500M using valid historical control; service core limits infinity for diagnostic retention, no debugger/preload. Current grouped-v2 unit1398416/native1398479/watcher48653 remains ACTIVE in full first1.5B model; no stoprequest. Preserve prior157.695s latency rejection and unexplained v1 abort. Parent write-stall/scan/production/evaluation OPEN; report40-50s.

2026-11-06T07:17:23.295699+00:00: Grouped raw1B v2 has a confirmed157.695070027s completed1000-write batch (valid control50.527731ms); all500M writes completed, import317.141386176s. Candidate FAILS foreground-latency acceptance despite aggregate improvement. Partial evidence assessment-group-raw-1b-v2-partial-v1.json; full1.5B model/reopen/secondmodel still ACTIVE, not yet a correctness PASS. Same unit axiom-ycsb-eval-relational-ingest-group-raw-1b-v2-20261106.service, MainPID1398416/ticks435779943, invocationf531529dbba94d4c847b48a28080ec45, native1398479/ticks435782240, watcher48653. No stop request applies. Prior v1 unexplained SIGABRT remains unresolved.

Next implementation: fixed modulo L0 allocation ties next writer generation to imported level1 even when other ranges have retired; logs show flush-ID waits until imported bucket15 is promoted/retired. Keep preferred modulo assignment but allow another ENTIRELY free configured physical range, preserving one logical generation per physical level, current four levels/eight IDs per level, logical sequence/slot chronology, whole-level retirement and TRLMap representation/observers. Route callers must use actual allocated/claimed bucket range; .l0gen already persists logical identity separately. Recovery must reject both mixed ages in one physical range and split generations across ranges. Add allocator/recovery cases plus public held-import multi-wrap progress, rollback and reopen models.

Measurement-plan input seals were checked: ZERO live-worktree inputs. This supersedes the earlier blanket no-edits note ONLY for light live-source/test/document preparation; executing source-group-v1, binaries, plan, runner and reports remain frozen. No builds/tests/archives or other heavy work until benchmark lock is free. Monitor40-50s, finish full lifecycle and final raw reset, then final comparison/assessment; qualify next source and perform1B E/A before further import benchmarks. Parent write stalls, slow scans, abort incident, production/evaluation OPEN.

2026-11-06T06:44:17.901549+00:00: Grouped raw1B v1 FAILED before import: native1390221 aborted SIGABRT(-6) after3.8225s during source load/first compaction; no stack or source error logged. All post-reset/permission restoration PASS. Old service MainPID0/failed, watcher25540 reaped0. assessment-group-raw-1b-v1.json preserves failure; it is not an import/performance result and the correctness incident is NOT fixed. No source/engine changes made in response to an unknown cause.

Bounded diagnostics COMPLETE: diagnose-group-load-v1 (exec11742 reaped0) same binary20M/10M under GDB completed full models/reopen with NO_ABORT_REPRODUCED; diagnose-group-load-v2 (exec43650 reaped0) original1B args with crash-only handler,60s window intentionally ended with NO_ABORT_IN_WINDOW. Both full physical resets/permission restoration PASS. These do not exonerate candidate or establish a cause. Installed apport ignores core retention with softlimit0. core-capture-check-v1 PASS validated standalone deliberate abort, core saved and readable in GDB. Source/configuration unchanged; no diagnostic preload or debugger in the resumed measurement.

Grouped raw1B/500M replacement v2 ACTIVE: unit axiom-ycsb-eval-relational-ingest-group-raw-1b-v2-20261106.service, MainPID1398416/ticks435779943, invocationf531529dbba94d4c847b48a28080ec45, started06:43:17Z. tracking-group-raw-1b-v2/tracked-service.status; result measure-group-raw-1b-v2/status.json; submit-group-raw-1b-v2.json; watcher exec48653 with progress-group-raw-v2.py. ONLY service crash-artifact softlimit changed from0 toinfinity; binary26bf8633e24266a7ad6456c46222f1953c0d38519df902189b1d4376a7fa03be, planSHA1b84e286c134d77c944697b3fc475400230127a7bab4369531ebbff7ce88ee9f, engine settings, workload, native env, rawdevice and reusedcontrol all unchanged. A/E and rawfixture remain valid for these unchanged inputs. New wrapper/unit/result names; never overwritev1. No stop request applies.

This retry answers missing import/writer-latency question and captures core if failure recurs; successful retry must NOT be described as fixing original unexplained abort. Cores saved outside rawdevice under/var/lib/apport/coredump; isolate by exact nativePID/start identity and inspect only matching dump. Follow full lifecycle/models/reopen/resets, report40-50s. No native builds/tests/archives/edits during measurement. Parent stalled writes, slow public-iterator scans, unexplained SIGABRT, production/evaluation OPEN.

2026-11-06T06:32:05.580575+00:00: Grouped raw8M/4M fixture COMPLETE/PASS; both full12M models/raw-pool reopens/source checks/whole physical resets/permission restoration PASS, control native lifecycle40.2137s and grouped36.2942s. Fixture unit inactive/MainPID0/exit0; watcher90084 reaped0. Small fixture establishes correctness, not representative improvement.

Grouped raw1B/500M candidate ACTIVE, exact unit axiom-ycsb-eval-relational-ingest-group-raw-1b-v1-20261106.service, MainPID1390158/ticks435708220, invocationd010bf48b8244425b389ff5a521a5c2f, started06:31:20Z. Submit receipt submit-group-raw-1b-v1.json; tracking-group-raw-1b-v1/tracked-service.status; results measure-group-raw-1b-v1/status.json; read-only watcher exec25540. Plan measurement-plan-group-raw-v1.json SHA1b84e286c134d77c944697b3fc475400230127a7bab4369531ebbff7ce88ee9f. Historical control measure-raw-1b-v2/candidate reused explicitly after exact evidence/profile/binary/model/reset gate; no fresh control. Reconstruct nativePID from candidate/native-identity.json once present. No stop request applies.

Continue source1B load -> native bundle -> import with fixed500M writes -> Flush/natural maintenance -> full1.5B model -> source deletion/close/actual rawpool reopen -> secondfull1.5B model -> final whole physical reset/permission restore. Raw nvme2/2TiB and all established settings unchanged. Check completed-batch latency, not stale no-completion age after writer exhaustion; reject six-minute blocking despite any aggregate speedup. After finalPASS run compare-group-raw-lifecycles-v1.py measure-group-raw-1b-v1 and NEW assessment. New ingest-route-prepare/ingest-routing timing lines separate preparation,original-order observers,grouped insertion. No native builds/tests/archives/edits during measurement. Report40-50s. Parent stall and separate ordered-iterator scan bottleneck,production/evaluation OPEN.

2026-11-06T06:28:37.960100+00:00: Group-v1 A/E COMPLETE/PASS at06:25:33Z; unit inactive/MainPID0/exit0, watcher22560 reaped0. E173537/s (+1.277% copy,-12.662% rawread,+3.059%/-4.341% preoptimization pair); A1539010/s(-1.391% copy,+0.030% preoptimization). Native434.377582/911.820295s; RSS2258300/2471480KiB(+8.051%/+5.021% copy,+3.686%/+2.887% preoptimization). E BPEexfences10.06139,FPR3.9409%; A10.19121,4.8959%. Both reopen, configuration, zero-error and all4 whole physical resets PASS. Five comparison-*-v1.json reports and assessment-v1.json retain mixed latency,CPU,storage,resource/routing variation; no equivalence or memory-neutrality claim. Candidate remains unaccepted pending representative import stall/resource evidence.

Grouped raw harness link COMPLETE/PASS (exec38940 reaped0); plan measurement-plan-group-raw-v1.json SHA1b84e286c134d77c944697b3fc475400230127a7bab4369531ebbff7ce88ee9f, explicit reused historical control measure-raw-1b-v2/candidate. Control reuse7/7 PASS; preparation exec7267 reaped0. New runner-group-v1/bench source and13x3 qualification/A/E seals now executed and frozen.

Raw8M/4M fixture ACTIVE: axiom-ycsb-eval-relational-ingest-group-raw-fixture-v1-20261106.service, MainPID1388155/ticks435689500, invocationa8ba204631934e3bb99da1403baf746d, started06:28:13Z. Submit receipt submit-group-raw-fixture-v1.json; tracking-group-raw-fixture-v1/tracked-service.status; fixture-group-raw-8m-v1/status.json. Read-only progress watcher exec90084. No stop request applies. Finish both fixture arms/full models/raw reopen/resets, then launch prepared launch-group-raw-1b-v1.json explicitly; do not start representative run before fixturePASS/inactive. Raw2TiB nvme2 only, complete physical resets, unchanged configuration, no builds/tests/archives/native edits during measurements. Report40-50s. Parent stall/scan/production/evaluation OPEN.

2026-11-06T06:02:17.656460+00:00: Group-v1 1B A/E sequence ACTIVE after verified O3 build PASS. Unit axiom-ycsb-eval-static-ingest-group-v1-ae-v1-20261106.service, MainPID1368795/ticks435531953, invocationadef2a4a3ca94e8195c5af0e07b60819, started2026-11-06T06:01:57.785722+00:00. Packet performance-ingest-group-v1-ae-v1; sequence-status.json/tracked-service.status authoritative. Startup controller exec98598 reaped0; receipt ingest-compaction-performance-v1/group-ae-start-v1/status.json LAUNCHED. No stop request applies. E1B/30M first, then A1B/1B; raw nvme2/2TiB, whole3750000000000B physical reset before/after each lifecycle, exact established settings.

Native source source-group-v1 remains frozen and qualified13/13 in Release, ASan/UBSan, TSan; no native edits/builds/tests/archives during measurement. Monitor progress.py and report40-50s. After sequence PASS and service inactive, execute five prepared compare-*.py scripts and write NEW assessment-v1.json before any grouped import execution. Raw follow-up scripts/runner are prepared but not launched. Then grouped8M fixture and grouped1B candidate using completed valid historical raw control. Parent stall, scan, performance and production work OPEN.

2026-11-06T06:01:11.151928+00:00: Group-v1 qualification COMPLETE/PASS at06:00:51Z: exactly13 focused Release,13ASan/UBSan,13TSan; all final input seals PASS. Exec37083 reaped0. Aggregate qualification-group-v1.json, source-group-v1 manifest b5ad822d53ea37b3c48ed0d94251f88ceeb0db10af083af9b0af8ae4a6909681. This is focused qualification, not a new full native suite or a performance result.

Tracked A/E continuation exec98598/PID1358658/ticks435457827 is BUILD. Status group-ae-start-v1/status.json. It seals performance-ingest-group-v1-ae-v1, performs verified fresh O3 build with unchanged reference settings, then launches exact planned unit axiom-ycsb-eval-static-ingest-group-v1-ae-v1-20261106.service. Reconstruct service identity on launch; no stop request applies. Run E1B/30M then A1B/1B before grouped raw import work. Raw nvme2 only, whole physical resets,40-50s user updates. After completion run five prepared comparisons and NEW assessment; then execute prepared grouped raw harness/plan/reuse-gates/fixture/representative candidate. Parent foreground-stall and scan improvement OPEN; copy-only rejected, grouping unaccepted until representative latency/resource/lifecycle measurements.

2026-11-06T05:50:12.005482+00:00: Group-v1 focused qualification remains ACTIVE: Release13/13 PASS, ASan/UBSan12/13 PASS with replay_bulk running, TSan follows. No failed test reported. Qualification controller exec37083/PID1344608 remains authoritative at group-v1-qualification/status.json. Frozen group source and executed tooling remain unchanged.

A/E continuation is now actively tracked, not just prepared: start-group-ae-v1.py, exec98598, PID1358658/ticks435457827, status group-ae-start-v1/status.json. It waits for qualification PASS, then runs prepared finalize-plan.py, verified O3 build-command.json, and launches axiom-ycsb-eval-static-ingest-group-v1-ae-v1-20261106.service. State currently WAITING_QUALIFICATION; no A/E service is active yet. Reconstruct exact service PID/ticks/invocation from its launch status when it starts. E1B/30M then A1B/1B; unchanged settings and whole physical raw nvme2 resets. Monitor and report40-50s.

Raw grouping follow-up tooling is PREPARED, not executed: runner-group-v1/bench with exact13-test/three-mode grouping preflight; build-harness-group-v1.py links both qualified ingest.o and trl_map.o ahead the existing raw harness; prepare-group-raw-plan-v1.py, check-group-control-reuse-v1.py, prepare-group-launches-v1.py, track-group-raw-{fixture,1b}-v1.py, progress-group-raw-v1.py, compare-group-raw-lifecycles-v1.py. No grouped raw plan/build/launch yet. Gates require completed A/E and interpretation first, then raw8M both-arm fixture, then raw1B candidate using the same validated measure-raw-1b-v2/candidate control. No new control run. Parent foreground-stall/scan/performance/production objective OPEN; copy-only remains rejected for380.955s write batch.

2026-11-06 05:43:15 UTC: Copy-v2 raw1B lifecycle COMPLETE/PASS at 05:40:59Z; unit inactive/MainPID0/exit0, watcher51255 reaped0. Both full1.5B models PASS (1713.28s and1694.31s), actual pool/destination reopen0.651912+16.0738s, source delete/reopen checks, full physical post-reset and permission restoration PASS. Report measure-copy-raw-1b-v1-comparison-raw-v1.json and NEW assessment-copy-raw-1b-v1.json reject copy-only candidate for380.955s worst1000-write batch versus50.528ms. Primary fixedwork1153.243->796.412s(-30.94%); full native5251.686->5025.957s(-4.30%); wait4 peakRSS5306560->5089756KiB(-4.09%), sampled5093804KiB. CPUuser+7.32%,sys+10.43%,I/O blockcounts+21.62/+22.88%,rawpeak600273059840->628085489664B(+4.63%). Quiescent/reopened routing BPE9.66734/9.65256 versus10.76219/10.75663; point FPR not measured. Exact1.5B routes and no reclamation/obsolete errors. The improvement in aggregate time does not excuse foreground latency. Scan I/O problem remains OPEN.

Grouping candidate is now FROZEN/EXECUTING, not a mutable draft. source-group-v1 manifest SHA b5ad822d53ea37b3c48ed0d94251f88ceeb0db10af083af9b0af8ae4a6909681,4123entries, eight-file overlay on source-copy-v2 (see source-group-v1-receipt.json). No source/config changes after freeze. Qualification ACTIVE via qualify-group-v1.py, exec37083, controller1344608/startticks435408588, started05:41:24Z. Status group-v1-qualification/status.json and group-v1-{release,asan,tsan}/status.json. At05:42:46Z Release passed new external_hash_partitions, new ingest_grouped_routes, ingest_copy and ingest; running ingest_concurrency. New algorithm tests passed conservation/skew/duplicates, mmap buffer bounds, error cleanup and ownership, directory/prewritten-pool backing, exact HLL/sample and candidate equivalence. New >1Mi-record public import test passed held preparation with independent writes/Flush/snapshot progress, complete models, rollback and reopen. These establish correctness properties, not representative speedup or stall removal.

Coordinator automatically completes13 focused Release tests,13ASan/UBSan,13TSan using recorded native-v16r5 environment including die_after_fork=0, then writes qualification-group-v1.json. Preserve any failure and frozen source; corrections require a new source/run version, never mutate executed evidence. Build ingester and TRLMap objects, link existing qualified foundation overrides and archive. No representative benchmark is active now; raw device is reset and permissions restored.

Next A/E packet PREPARED ONLY: performance-ingest-group-v1-ae-v1, unit axiom-ycsb-eval-static-ingest-group-v1-ae-v1-20261106.service. tools/sequence/progress/five comparisons/build-command/preparation/finalize-plan.py are prepared and syntax parsed. No plan/tool seal, build or launch yet. After qualification PASS: run finalize-plan.py, execute build-command.json (fresh verified O3/32buildjobs), launch sequence E1B/30M then A1B/1B FIRST. Preserve exact established config and complete physical resets. Then compare all five retained references and write NEW assessment before raw8M fixture and raw1B grouped import. New grouped raw harness/plan/runner are NOT prepared yet; adapt prior copy runner with explicit same valid historical control reuse and exact source/qualification/A/E gates. Do not insert a fresh control without a concrete comparability question. Parent performance/production/evaluation OPEN; keep40-50s updates and continue authorized work.

2026-11-06 05:20:50 UTC: Copy-v2 raw1B lifecycle remains ACTIVE, second full 1.5B readback. First model PASS in 1713.28 s; raw-pool reopen 0.651912 s and destination reopen 16.0738 s. At 05:20:11Z the second check had run 477 s, RSS 2951780 KiB. Same unit axiom-ycsb-eval-relational-ingest-copy-raw-1b-v1-20261106.service, main 1288666/ticks 434899449, native 1288726/ticks 434901574, invocation 48a4f5ed579c48458d9d28c2b7995222. No stop request applies. Finish model/source check/full reset/permission restoration, then run prepared compare-copy-raw-lifecycles-v1.py measure-copy-raw-1b-v1 and create NEW final assessment. Copy-only performance remains REJECTED for 380.955-second writer batch despite 30.94% lower fixed-work duration. Parent performance/production/evaluation OPEN.

Latest user explicitly said continue; the six-minute stall is unacceptable. Earlier questions clarified import is Axiom-to-Axiom range transfer, distinct from reopen; normal startup is about 17 s in these retained runs, while the 27-minute model scans are additional verification. Ordinary public Write batches would change atomic import/sequence/TTL behavior. Existing native insertion machinery can be reused without weakening those contracts.

Next candidate is DRAFTED in live source, not built, tested, frozen or accepted: bounded external hash grouping. Files: include/external_hash_partitions.h (new), include/external_run.h, include/trl_map.h, src/database_ingest.cpp, src/trl_map.cpp, tests/test_external_hash_partitions.cpp (new), tests/test_ingest_grouped_routes.cpp (new), CMakeLists.txt. First hash partition pass occurs before L0/sequence reservation; oversized children split depth-first; each leaf uses the existing batch insertion and unchanged 1Mi-hash allowance. Original-order cardinality/duplication observations are separate, insertion skips duplicate observations; configured delta and small imports retain old path. Scratch remains database storage on raw nvme2; approximately 8 GB first-pass hash payload at 1B, with recursive overlap to measure. New timing lines separate partition preparation, original-order observation and grouped insertion. No worker/configuration changes. Private whole-map construction was considered but not implemented. Exact old per-function time remains unmeasured; do not claim an established routing-kernel speedup.

Draft tests cover full hash/duplicate conservation, skew including identical hashes, mmap buffer bounds, source/corruption/truncation/missing-file/insertion errors, cleanup and exclusive-name ownership, directory plus bounded prewritten-pool backend, exact HLL registers/counts and duplicate sampling, live candidate equivalence, delta refusal, >1Mi-record public import with held preparation and independent writes/snapshot progress, full models, rollback and reopen. No tests have run. git diff --check passed. Continue source review/fixups and prepare qualification tooling. Freeze a NEW composite based on source-copy-v2 with only these eight native/test/CMake paths after the current measured lifecycle releases the lock. Then compile changed ingest/trl objects and focused Release/ASan/TSan gates using established profiles (TSan must inherit recorded die_after_fork=0); preserve failures. Required fresh 1B E then A precede new raw import benchmark. Reuse suitable completed control, retain latency/RSS/routing/FPR/resource/lifecycle acceptance.

Earlier blanket ban on live native editing during measurements is superseded only for source preparation: checked active sealed plan has no live-worktree inputs. Frozen executed artifacts are untouched; native builds/tests/archiving remain deferred until benchmark lock release. New decision appended to docs/production/continuation/20261105-ingest-compaction-performance-decision.md. Separate normal iterator scan I/O bottleneck remains OPEN. Keep 40-50s progress updates.

2026-11-06T04:55:00Z: Copy-v2 is REJECTED AS-IS for foreground latency. Import completed in 478.741 s versus 1105.83 s; fixed warmup + 500M writes + import + flush/natural maintenance took 796.412 s versus 1153.243 s (-30.94%). This is NOT an accepted improvement: the worst completed 1000-write batch took 380.955 s versus 50.528 ms; histogram p50/p99 bounds doubled from 256/512 us to 512/1024 us. All 500M writes eventually completed. Evidence: ingest-compaction-performance-v1/copy-performance-partial-v1.json and copy-stall-observation-v1.json. Full correctness lifecycle remains RUNNING, first 1.5B destination model began about 04:43:22Z; at 04:53:05Z elapsed 583 s, RSS 5093800 KiB. Final peak RSS, both full models, actual pool reopen and post-reset are not yet established.

Same exact active run: axiom-ycsb-eval-relational-ingest-copy-raw-1b-v1-20261106.service, controller 1288666/startticks 434899449, native 1288726/startticks 434901574, invocation 48a4f5ed579c48458d9d28c2b7995222. No stop request applies. Watcher exec 51255; fresh one-shot progress-copy-raw-v1.py 1b. Finish the current lifecycle and run the prepared compare-copy-raw-lifecycles-v1.py; preserve failures and create a NEW final assessment. All configuration and whole physical nvme2 resets remain mandatory. Do not alter frozen source, binaries, runners, plans or executed reports; no native edits/builds/tests during the measurement.

Latest user questions answered: the 27-minute stages are exhaustive benchmark model checks using the normal public ordered iterator; the iterator I/O limitation is a separate unresolved engine issue. The 381-second event is a foreground write blocked on free L0 generation capacity, not disk capacity. Import reserves a whole generation before constructing 1B routes and publishing; faster copying now overlaps this interval with remaining foreground writes. Repeated chunk rebuilding in PutHashBatch is a concrete candidate for the expensive routing work, but per-function elapsed attribution has not been instrumented. Do not invent an exact split. Latest file question: this is Axiom-to-Axiom range import, about 129 GB of SST key/value files, full-hash .trl witnesses and metadata/checksums; synthetic 16-byte keys/100-byte values, 1B source records plus 500M destination writes. Database bundle is on raw nvme2; artifacts elsewhere.

Parent performance/production/evaluation objectives remain OPEN. Next bounded work is to remove or shorten the import generation/routing dependency without changing generation isolation, durability, TRLMap representation/FPR, or memory bounds. Existing compact observations are sufficient to reject copy-only candidate; no gratuitous control or rerun campaign. Read-only implementation analysis continues while frozen correctness lifecycle runs. User questions did not cancel or replace the parent task. Keep updates every 40-50 seconds.

2026-11-06T04:18:21.759381+00:00: Raw8M copy fixture COMPLETE/PASS04:15:12Z, both full12M models/reopens/fourfullphysical resets/permissions PASS. Control39.913s vs candidate35.222s full verified; ingest6.113s vs1.733s. Small fixture only, no representative speedup claim. Unitinactive/MainPID0/exit0, watcher67649 reaped0.

Fresh raw1B copy candidate ACTIVE: unit axiom-ycsb-eval-relational-ingest-copy-raw-1b-v1-20261106.service, MainPID1288666/startticks434899449, invocation48a4f5ed579c48458d9d28c2b7995222, start04:16:32Z. Native1288726/startticks434901574, started after full3750000000000B discard and empty2TiB proof. Tracking tracking-copy-raw-1b-v1/tracked-service.status; result measure-copy-raw-1b-v1/status.json; watcher51255 prints40s. Explicit sealed historical control is measure-raw-1b-v2/candidate, now linked under newpair/control; no newlargecontrol ran. No stop request applies. Finish1Bload->bundle->importwith500Mfixedwrites->naturalmaintenance->full1.5Bmodel->actualpoolreopen->full1.5Bmodel->fullphysicalreset. Then execute compare-copy-raw-lifecycles-v1.py measure-copy-raw-1b-v1 and interpret allresource/lifecycle endpoints. Performance/production/evaluation parent OPEN.

Latest user asks why the27-minute low-bandwidth operations were serial. Answered from retained evidence: full1.5B verification uses one public iterator; average106-107MiB/s (low intervals40MiB/s), devicequeue~0.70, all250ms samplesinflight<=1, CPU0.32-0.34cores. Source unchanged across qualifiedv16r5/rawcommon/copyv2:16KiB per-run read groups, twoexisting slabs, blocking ReadScanPages/PreadBatchWithWork eachrefill. This is an unresolved engine scan-I/O bottleneck, not solely model CPU overhead. No newprofile/run needed. Saved reproducible analyze-long-scan-v1.py -> long-scan-findings-v1.json. User question did not stop or replace currentcopycomparison. Next investigate continuousread-ahead within existingbuffers and source/descriptor/session/cancellation lifetimes; no config changes, no native edits/builds/tests during the active measurement. Keep this issue open and preserve it through handoff; do not label the slowverification acceptable because correctnesspassed. Continue40-50s userupdates.

2026-11-06T04:13:32.145199+00:00: Copy-v2 A/E COMPLETE/PASS04:11:04Z, all four resets/reopens/config/errors PASS, unit inactive/MainPID0/exit0, watcher72331 reaped0. New assessment performance-ingest-copy-v2-ae-v1/assessment-v1.json retains E171349/s (-13.764% vs preceding198697, within earlier168386-181413), A1560720/s (+0.318% vs preceding), peakRSS2090028/2353312KiB (-2.367%/-1.409%). E native434.044s (+6.109% preceding, +2.270% earlierrepeat); A904.730s (+0.637% preceding, essentially sameNov4). E FPR6.0655%, BPE9.31546; A FPR6.6062%, BPE10.21484. Mixed latency/CPU/storage/reservations preserved in four comparisons; no unconditional performance or equivalence claim. No blind E repeat queued; changed external-copy path is not called by YCSB.

New harness-copy-v2-release link PASS, exec18741 reaped0. measurement-plan-copy-raw-v1.json SHA8abea228d0efb16667e672f18755ab4f1bb847c4c6e2eeadb11e1cd006c5ec9d frozen. Read-only reuse qualification7checks PASS (exact completed control accepted; six altered cases rejected). Plan/launch preparation exec59662 reaped0. Runner-copy-v2 is now executed/frozen; do not edit.

Raw8M fixture ACTIVE unit axiom-ycsb-eval-relational-ingest-copy-raw-fixture-v1-20261106.service, MainPID1286567/startticks434877419, invocationc32356f032db4e6cab84bc0c1ec883de, started04:12:52Z. Tracking ingest-compaction-performance-v1/tracking-copy-raw-fixture-v1/tracked-service.status; results fixture-copy-raw-8m-v1/status.json; watcher67649. Existing read candidate is control, new ingest.o candidate. Full physical pre/post clears, exact established options. No stop applies. After both fixture arms PASS and unitinactive, submit already-sealed launch-copy-raw-1b-v1.json through track-copy-raw-1b-v1.py. It runs only fresh copy candidate and reuses fully verified measure-raw-1b-v2/candidate with exact provenance; no fresh large control. Then compare-copy-raw-lifecycles-v1.py measure-copy-raw-1b-v1, interpret all endpoints/resources; performance acceptance and broader production remain OPEN. Continue40-50s updates, no native builds/tests/archives during measurement.

2026-11-06T04:04:05.724827+00:00: Copy-v2 A/E still ACTIVE, same unit axiom-ycsb-eval-static-ingest-copy-v2-ae-v1-20261106.service MainPID1267494/startticks434725558, watcher72331. E COMPLETE/PASS03:55:22Z with all30M operations, 10K reopen, full physical pre/post resets and restored permissions. E171349ops/s, load3889480/s, peakRSS2090028KiB; below immediately preceding198697 but within earlier168386-181413 range, no final pair interpretation yet. A native workload active after load3829750/s, about299M operations at190s/1.57M per second. No stop applies.

Next-phase PREPARATION ONLY in ingest-compaction-performance-v1: build-harness-copy-v2.py; runner-copy-v2/bench with verify_copy_comparison.py; prepare-copy-raw-plan-v1.py; check-copy-control-reuse-v1.py; prepare-copy-launches-v1.py; track-copy-raw-fixture-v1.py and track-copy-raw-1b-v1.py; compare-copy-raw-lifecycles-v1.py; progress-copy-raw-v1.py. All13 Python files syntax-parsed, no controller/new harness/raw run executed. Runner explicitly gates same qualified source and completed A/E, full exact profile, sealed historical control + actual old models/reopens/reset evidence, and old process absence. Representative control is measure-raw-1b-v2/candidate, reused with original timestamps via explicit link; fixture executes both arms. Plan/harness/output/launch descriptions do NOT yet exist. After A/E: run four prepared comparisons and NEW assessment-v1.json, then link harness, seal measurement plan, run bounded read-only reuse-gate check, prepare launches, run raw8M fixture, then fresh raw1B candidate. Preserve settings and report every40-50s. Parent optimization and production/evaluation OPEN.

2026-11-06T03:49:00.986011+00:00: Copy-v2 qualification COMPLETE:7 Release,7ASan/UBSan,7TSan PASS; sanitizer logs clean; exact-fixture serial negative control PASS. Receipt ingest-compaction-performance-v1/qualification-copy-v2-v1.json. Original copy-v2-tsan attempt FAILED due omitted established TSAN_OPTIONS die_after_fork=0; unchanged binaries passed all7 using exact native-v16r5 recorded environment in copy-v2-tsan-continuation-v1. Both failures retained; no suppressed/rewritten run. Exec80132 reaped0; oldcontinuation3694 reaped1.

Fresh verified O3 YCSB build PASS, exec39268 reaped0. New A/E sequence ACTIVE: unit axiom-ycsb-eval-static-ingest-copy-v2-ae-v1-20261106.service, MainPID1267494/startticks434725558, invocation336b49dec1964413b494298a292fdedd, started03:47:33.819598Z. Packet performance-ingest-copy-v2-ae-v1; exact tracked-service.status and sequence-status.json authoritative. Source source-copy-v2 unchanged, manifest bceb6fc56fb30bfa05836e629fbd4ab6139360c3e389da6e4a40dffe6537f50c. E1B/30M then A1B/1B FIRST, full physical pre/post resets, same settings. Read-only progress watcher exec72331 prints40s updates. No stop request applies; old1095428 stop is inapplicable. Monitor40-50s, no native edits/builds/tests/archives during measurement.

After A/E complete/compare: build new raw range-move harness linking qualified ingest.o onto existing raw candidate; then raw8M model/reopen/reset fixture and raw1B candidate. Reuse completed measure-raw-1b-v2/candidate as unchanged control via explicit validated runner/report provenance (not implemented yet); do not repeat88-minute control gratuitously. Parent optimization/production/evaluation OPEN.

2026-11-06T03:41:51.505514+00:00: Import copy candidate v2 implemented/frozen in ingest-compaction-performance-v1/source-copy-v2; manifest bceb6fc56fb30bfa05836e629fbd4ab6139360c3e389da6e4a40dffe6537f50c,4120 entries. Exactly3 differences vs source-raw-common-v2: src/database_ingest.cpp, new tests/test_ingest_copy.cpp, CMake registration. Uses unchanged validation worker limit, inferred from manifest SST count; all checksummed/fsynced copies join BEFORE metadata load and all readers. Separate copy/validation buffers; no settings/TRLMap changes. Live target matches frozen source. V1 FAILED and preserved: metadata loader checks physical SST existence, so its earlier metadata-first staging order was invalid. V2 corrects ordering without weakening checks.

V2 Release7/7 PASS and ASan/UBSan7/7 PASS, final input seals PASS; sanitizer log scan clean. Exact same new overlap fixture linked to unchanged serial ingest fails precisely held=1 sibling=0 result=OK, so negative-control receipt PASS at copy-negative-v2/status.json. ThreadSanitizer qualification ACTIVE via qualify-copy-v2-continuation.py, exec3694; mode status copy-v2-tsan/status.json, overall copy-v2-continuation.json. PriorRelease exec43916 reaped0; failedv1 exec90989 reaped1. No representative benchmark active; raw nvme2 empty/root:disk0660 from completed raw1B pair.

Next: finish TSan and scan logs; finalize qualification receipt. A/E packet performance-ingest-copy-v2-ae-v1 PREPARED ONLY (tools/sequence/progress/build-command/preparation), no plan/seal/build/launch yet. After qualification finish final plan/tools seals, verified fresh O3 build using unchanged build_ycsb_verified.py, baseline reference and32 build jobs; run E1B/30M then A1B/1B FIRST, full physical pre/post reset per arm and40-50s reporting. Only after A/E: raw8M correctness fixture for new copy binary, then raw1B candidate. Reuse completed measure-raw-1b-v2/candidate as matched unchanged control if runner/report provenance is implemented and verified; do not gratuitously rerun that control. No raw-copy harness/runner/plan prepared yet. Existing report assessment-raw-1b-v2.json records prior completedpair (primary+0.760%, full-0.695%, RSS+0.329%), not meaningfulspeedup. Parent optimization and production remain OPEN; CI independent.

2026-11-06T03:25:02.566320+00:00: Raw1B v2 comparison COMPLETE/PASS; final reset/permissions PASS03:23:46Z, unit inactive/MainPID0/exit0, watcher87180 reaped0. Candidate full verified lifecycle5251.43s vs5288.18s (-0.695%); fixed work through natural maintenance1153.2434s vs1144.5487s (+0.760%); wait4 peakRSS5306560 vs5289144KiB (+0.329%). All model/reopen/four resets/config/routing-bounds gates PASS. No meaningful end-to-end speedup established. Reports: ingest-compaction-performance-v1/measure-raw-1b-v2-comparison-raw-v1.json and assessment-raw-1b-v2.json. A/E priority COMPLETE/PASS. No active native run or stop request. Next execute import-copy-decision-v1: remove serial independent-file copying using the unchanged validation concurrency limit and a complete-copy barrier, qualify correctness/memory, then A/E-first representative validation. Parent optimization/production/evaluation remain OPEN.

2026-11-06T02:56:35.654995+00:00: Candidate raw1B FIRST full1.5B model verification PASS in1650.72s (control1676.84s). Source1B DeleteRange/check complete; both DBs and raw pool closed, actual pool reopened1.10955s and destination reopened15.7991s. Durable lifecycle3591.22s vs3615.46s. SECOND full1.5B destination model verification now active; same1131193 controller/1187917 native, watcher87180. Final source reopen/check, closes, full physical reset and permissions still required. No overall result/acceptance yet. Read-only import-copy-decision-v1.json records the next bounded optimization after this pair; no native edit/build/test during measurement. Preserve A/E-first order for future changed binaries. Parent remains OPEN.

2026-11-06T02:41:36.158530+00:00: Candidate raw1B remains ACTIVE, same controller1131193/ticks433521911 and native1187917/ticks434055880; service survived tool-server restart unchanged. Current read-only watcher exec87180 supersedes lost watcher65021. Candidate import1105.83s, all500M writes acknowledged, Flush0.000007549s, natural maintenance46.6868s; first full1.5B verification underway, sampledRSS5309076KiB. Preliminary import+maintenance ~0.8% longer, no demonstrated improvement. Finish both full model checks, actual raw-pool reopen, source-delete check, final full physical reset and permission restoration. No stop request; old1095428 stop is inapplicable.

New report-only script ingest-compaction-performance-v1/compare-raw-lifecycles-v1.py prepared, syntax checked, not executed against active pair. It requires final PASS and validates raw reset/empty-start/model/reopen/profile/memory evidence; generates a new comparison-raw-v1 artifact without changing older reports. A/E priority already COMPLETE/PASS. No native edits/builds/tests/archives during measurement. Continue reporting every40-50s. Parent optimization remains OPEN; after final comparison choose next action from measured bottleneck, do not accept a speedup from this preliminary result.

2026-11-06T01:56:47.553464+00:00: Raw1B baseline/control COMPLETE, model/reopen PASS, full physical post-reset and permission restore PASS at01:55:44Z. Control: load342.622s, export450.002s, import1096.78s, fixed500M writes complete, Flush0.000008735s, natural maintenance46.9991s, destination1.5B model verification1676.84s, verified lifecycle5288.18s. Native exit0, wait4 peakRSS5289144KiB (sampled RSS peak about5291948KiB); raw pool peak occupied600361140224B. No candidate comparison yet; do not call optimization accepted.

Candidate ACTIVE native1187917/ticks434055880, started about01:55:57Z after its own full3750000000000B discard and empty2TiB pool proof. Same controller/unit1131193/ticks433521911, invocationcd66b735fa54444c83e1211075df7b05. Tracking ingest-compaction-performance-v1/tracking-raw-1b-v2/tracked-service.status; results measure-raw-1b-v2/status.json. Read-only progress watcher exec65021. Continue candidate load -> bundle -> import with500M fixed writes -> Flush/natural maintenance -> full model/delete/close/raw-pool reopen/model -> final full reset. Report every40–50s. No stop request; old stop on1095428 never applies. No native edits/builds/tests/archives during measured run. After both arms pass, NEW raw-aware comparison must include all phases, exact work, model/reopen/reset, RSS, routing bounds, FPR where measured, pool peaks, and import scratch-read overlap. Prior directory100M is not a raw baseline. A/E priority already COMPLETE/PASS; see performance-raw-read-ae-v1/assessment-v2.json and earlier checkpoint. Parent optimization/production/evaluation remain OPEN.

2026-11-06T00:27:22.425884+00:00: User-prioritized 1B A/E COMPLETE/PASS at00:24:10Z. E198697ops/s (prior168386/181413), A1555770ops/s (+1.119% vs1538550, +0.381% vsNov4). PeakRSS E2140700KiB (prior2178016/2130152), A2386952KiB (prior2402140; Nov4+3.08%). Full4 resets/reopens/configuration/errors gates PASS; unit inactive/MainPID0/exit0, root:disk0660 restored. Complete comparison and limitations: /mnt/nvme1/axiom-production-continuation-20261104/performance-raw-read-ae-v1/assessment-v2.json. E FPR6.0514% vs5.6410/5.6213 while BPE9.2691 vs9.6347/9.6140; no identical-quality claim. A final routing metrics intentionally suppressed by shutdown rollback-requires-reopen, durable_sources_retained=1; 10K reopen passed. No new native bug inferred or gratuitous rerun queued.

After fulfilling A/E order, resumed the already-qualified raw1B fixed-work import comparison, unchanged binaries/configuration/scale. ACTIVE unit axiom-ycsb-eval-relational-route-read-raw-1b-v2-20261106.service, MainPID1131193/ticks433521911, invocationcd66b735fa54444c83e1211075df7b05, started2026-11-06T00:26:57Z. Tracking /mnt/nvme1/axiom-production-continuation-20261104/ingest-compaction-performance-v1/tracking-raw-1b-v2/tracked-service.status; result /mnt/nvme1/axiom-production-continuation-20261104/ingest-compaction-performance-v1/measure-raw-1b-v2/status.json. New v2 namespace/result only; earlier interruptedv1 preserved and NOT a valid comparison. Old stoprequest23:55:21Z applies ONLY to old1095428, never to1131193. Control then candidate, each1B source+500M fixed writes, rawnvme2/2TiB, full physical reset pre/post. Report every40–50s and continue through both arms/model/reopen/reset. No native edits/builds/tests/archives during measurements. Adapt raw comparison report after completion; earlier directory100M is limited mechanism evidence, never the raw baseline. Parent optimization, production and comprehensive evaluation remain OPEN.

2026-11-06T00:01:43.200135+00:00: A/E sequence ACTIVE after verified fresh Release build PASS. Unit axiom-ycsb-eval-static-route-read-ae-v1-20261106.service, MainPID1111681/ticks433367394, invocation187271113b3a44d98bdabdaa19a29df8, started2026-11-06T00:01:12.202276+00:00. Packet /mnt/nvme1/axiom-production-continuation-20261104/performance-raw-read-ae-v1; tracked-service.status and sequence-status.json authoritative. E1B/30M then A1B/1B. Whole physical nvme2 reset before/after each arm, established2TiB capacity, settings unchanged. Binary b10857e5e01323d9fde2884949fe9042bae4e8438dd66a8766f3039622c8e1f0; formatter d9ae3d831be9fcd4ae0a8ad0d6968ebd98418e071e5559ac50177aa38f274129. No stop request applies to this replacement. Report every40–50s; no builds/tests/archives/native edits. Import experiments deferred until these requested checks finish; parents remain open.

2026-11-06 00:01Z preparation: Latest explicit user order: 1B YCSB E then A FIRST, before any further import/range-move experiment. Raw import unit axiom-ycsb-eval-relational-route-read-raw-1b-v1-20261105.service (MainPID1095428/ticks433253550, invocation3be6f40636674150a61b29b2e5912a25) stopped via exact guarded request2026-11-05T23:55:21Z; STOPPED receipt23:55:54Z. Full3750000000000B discard/empty2TiB reset PASS; root:disk0660 restored, MainPID0. Interrupted control export is NOT a performance result; candidate never ran. Old stop applies only to that identity.

Fresh verified Release YCSB build active from qualified source-raw-common-v2 under performance-raw-read-ae-v1 (exec85872), same O3/settings/harness. Next launch the frozen sequence there: E1B load/30M operations then A1B load/1B operations, raw nvme2, complete pre/post physical reset for each arm. Planned unit axiom-ycsb-eval-static-route-read-ae-v1-20261106.service is not yet launched. Monitor and report every40–50s. No tuning, other experiments, or native work during measurements. Compare both pre-optimization E results plus A and retain Nov4 baseline; parent optimization/production/evaluation remain OPEN. Further import testing is deferred behind A/E.

# Active parent objective: continue the production plan

## Raw 1B comparison active — 2026-11-05 23:42Z

Raw8M fixture PASS both arms at23:42:13Z; all4 whole-device pre/post resets and
permission restoration PASS, complete key/value models and real pool reopens PASS.
Raw-launch exec27539 and harness-link exec84681 reaped0. No directory launch.

ACTIVE unit axiom-ycsb-eval-relational-route-read-raw-1b-v1-20261105.service,
MainPID1095428/ticks433253550, invocation3be6f40636674150a61b29b2e5912a25,
started23:42:13Z; baseline native1095494/ticks433255459. Exact tracking at
ingest-compaction-performance-v1/tracking-raw-1b-v1/tracked-service.status; results
measure-raw-1b-v1/status.json. Native profile explicitly raw /dev/nvme2n1,
1B source +500M writes, unchanged memory/workers/allocator/routing/compaction.
Pre-reset PASS: full3750000000000B physical discard, empty2TiB pool,
2198753771520B available after fixed metadata reservation. Only DB files on raw.
Reports/source/builds on nvme1. No stop request applies to this service.

Monitor40–50s and finish both arms with full cleanup; no native source edits,
builds/tests/archives. Compare raw control/candidate together, never against the
old directory100M. Existing compare-lifecycles-v1.py assumes directory cleanup;
after completion adapt a NEW raw report version to verify raw-lifecycle/reset
receipts and report exact pool peak bytes separately from artifact filesystem
growth. Candidate performance is still unaccepted; broader parent remains OPEN.

## Raw correctness pair active; raw 1B follows automatically — 2026-11-05 23:40Z

User's nvme2 correction is binding. No directory representative run may launch.
Old directory launcher cancelled before service creation; cancellation applies
only to PID1084198/ticks432928904, never to these replacements.

Raw fixture unit axiom-ycsb-eval-relational-route-read-raw-fixture-v1-20261105.service,
MainPID1093414/ticks433239347, invocation9e8891364e7e44a7b65097f7368266e9,
started23:39:51Z. Control native1093488/ticks433241434. Tracking and result:
ingest-compaction-performance-v1/tracking-raw-fixture-v1/tracked-service.status,
fixture-raw-8m-v1/status.json. Full physical pre-reset PASS, exact nvme2 serial,
empty established2TiB pool. 8M source/4M writes, unchanged representative engine
settings; this is a correctness fixture, not performance acceptance.

Raw-launch coordinator exec27539/PID1093405 waits for fixture PASS and service/lock
release, then submits axiom-ycsb-eval-relational-route-read-raw-1b-v1-20261105.service.
Status raw-launch-v1/status.json, controller prepare-launch-raw-v1.py. Planned raw1B
result measure-raw-1b-v1; reconstruct exact identities after launch. No stop request
for either raw service. Monitor40–50s; no builds/tests/archives/native edits.

Concrete compatibility gap fixed equally in both arms: SstFileWriter now uses
storage abstraction for exclusive directory creation, dense-lane renaming and
bundle listing. Nested Mounts inherit the actual pool device's transfer limit;
the logical host path would otherwise select256KiB instead of nvme2's128KiB.
No resource capacity, worker, allocator, routing or compaction policy changes.
source-raw-common-v2 is the five-file overlay on source-common-v1, qualified by
sst_file_writer/range_export/ingest/storage_pool, all4 PASS in Release and ASan.
The expanded pooled SST test checks missing/file parents, duplicate output,
encoding, rollover, corruption, parallel renames, exact checksums, no host escape,
physical-device capability inheritance and real pool reopen.

Final harness-raw-v2-release links identical raw-common-v2 storage/SST objects and
common-v1 db.o into both arms; candidate alone adds read-v2 compaction.o. Frozen
runner-raw-v2 passed6 focused controller tests, rejects representative filesystem
fallback and performs whole-device pre/post reset with permission restoration.
Only a/, b/, bundle/ database namespaces are allowed in the pool; artifacts remain
outside. measurement-plan-raw-v1.json seals every input and requires this exact
fixture's PASS before1B. Parent optimization and full production remain OPEN.

## Raw NVMe correction required by user — 2026-11-05 23:24Z

User reaffirmed that representative Axiom runs belong on raw nvme2. The directory
import benchmark and its capacity preparation violated that direction. The
historical 100M directory comparison is retained as limited mechanism evidence;
it is not a raw-device performance result or a control for the upcoming raw pair.

Queued directory launcher PID1084198/ticks432928904 was cancelled at23:25:04Z
against the23:24:35Z request, before any service/native launch. Exact unit remains
not-found/inactive/MainPID0; cancellation receipt is
ingest-compaction-performance-v1/cancel-directory-launch-20261105T232435Z.json.
This cancellation does not apply to a future raw replacement. Unneeded retention
compressor PID1086231/ticks433140220 stopped before original replacement;
postload-28 original remains intact. Capacity coordinator exited; completed
postload-1/pool-image/postload-27 verified replacements remain retained.

Shared harness-raw-v1 uses the existing enclosing storage::Mount for source,
destination and exported bundle, then actually closes/reopens the pool. No engine
object or allocator/worker/memory/routing/compaction setting changes. Runner now
rejects representative directory fallback, samples nvme2 and uses existing
whole-device pre/post reset with empty2TiB proof and permission restoration.
Reports/builds remain on nvme1. Raw8M correctness pair must pass before raw1B
source +500M writer pair. Build session72870 active at23:29Z. Parent optimization
and broader production remain OPEN; no raw benchmark has started yet.

## 1B launch queued behind protected-image retention — 2026-11-05 22:48Z

Active first retention exec50184: retain-database-image-v1.py postload-1,
retained-postload-1-pair-v1/status.json (173GB original). Root capacity continuation
exec53663/PID1084197/ticks432928790, status capacity-1b-v1/status.json, waits for
first image PASS then selects among pool-image/postload-27/postload-28 with
sufficient worst-case staging. Each target retains exact protected contents at
same path after full verification. Stops once810GB free (benchmark guard remains
800GB). No raw action or data-image deletion without verified replacement.

Queued launch exec73677/PID1084198/ticks432928904, started22:48:07Z,
launch-1b-after-capacity-v1.status.json. Waits for capacity finalPASS and lock release,
then submits axiom-ycsb-eval-relational-route-read-1b-v4-20261105.service using
track-1b-v4.py and launch-1b-v4.json. No1B native run yet; no user stop request.
Do not apply old run identities or any historical stop request to this launch.

The100M read-phase result is promising but full verified lifecycle was1.72% longer.
Candidate remains unaccepted; next requested scale is1B. All engine/benchmark
settings and binaries stay fixed. Monitor current retention/queued launch; once
1B runs, give40–50s progress and no edits/builds/tests/archives. Broader parent open.

## 100M pair complete; 1B capacity retention active — 2026-11-05 22:46Z

V4 service inactive/MainPID0/exit0; pair PASS22:42:04Z. Full report
measure-100m-v4-comparison-v1.json. Fixed writer/import/flush/natural-maintenance
interval44.8171->41.8030s (-6.73%); verified lifecycle426.749->434.093s (+1.72%);
peakRSS1774320->1760572KiB (-0.77%). Both full models, all reopens/drains,
shutdown routing receipts and DB cleanup PASS. No accepted overall speedup.
Read effect is concrete: imported100M route read2.62218->0.485564s,23 peak issued
reads, identical10074112B memory peak/12500000B cap, exact same route counts,
scratch bytes and map debt. Sort unchanged3.417->3.429s. Candidate load/export
and verification were longer; reopen scan device ops1143005->1183573 with same
150M logical records/final tier counts, so no universal/no-regression claim.
V3 rejected collector-run timing also shows phase variation; retain it as context,
not a complete resource-qualified baseline. Next is larger1B, not another100M sweep.

Old v3 control DB was itself model/reopen verified and inactive; only disposable
DB bytes retired under standing authority. All rejected measurement logs, metadata,
source and receipts remain; retirement-v1 PASS. Free289GB after cleanup.
Protected historical images remain protected: retain-database-image-v1.py passed
an isolated three-file full byte/metadata/mount/replacement fixture. Its postload-1
run is active now, status retained-postload-1-pair-v1/status.json. It verifies
complete original and mounted image inventories concurrently before retiring only
the duplicate original. Original paths preserved read-only; explicit restore command.
No image data may be discarded without verified replacement. Target800GB plus
headroom for1B, same backend/memory/worker/configuration. Next pool-image if staging
free>342GB, otherwise another173GB image first. No raw action or stop request.

1B v4 inputs already sealed: track-1b-v4.py, launch-1b-v4.json,
measurement-plan-v4 SHAada117571a7d8b24671b4ad84dbbc8f33b45ba66fa06b7a64de2326fc66d8fcf.
Use source-read-v2 compaction.o, common-v1 db.o, harness-v3 range-move.o unchanged.
Native candidate and control settings must remain identical. Read candidate not
accepted yet; parent optimization and broader production/evaluation remain open.

## 100M v4 control verified; candidate active — 2026-11-05 22:35Z

V4 control verified426.749s, native wall426.963s, ru_maxrss1774320KiB, fixed50M
writes. All models/reopens/close drains and resource/measurement receipts PASS;
unique control DB cleanup succeeded. Collector fix retained wait4 receipt.
Candidate native1078725 active, fresh100M load; same controller1073468/unit
axiom-ycsb-eval-relational-route-read-100m-v4-20261105.service, invocation
21df638fd4894e8aa083e2ee4c3c27e3. Exact native identity in candidate/native-identity.json.
No stop request; do not run builds/tests/retention or edit code until native pair
finishes. Use progress-v1.py with in-memory v3->v4 result-path substitution.
Next compare full v4 pair; if viable prepare1B capacity with unchanged settings.

## Representative100M v4 active; collector exit fix — 2026-11-05 22:27Z

V3 native control PASS426.287s, both full models/reopens, all four clean shutdowns.
Collector still rejected final /proc/io PermissionError before zombie state;
old collector's immediate zombie check was insufficient. wait4 resource receipt
and guard completion missing, so do not accept v3 as a complete baseline. Native
DB/evidence retained at measure-100m-v3 and original unique DB root. No candidate
v3 was launched. V3 service failed/inactive; no user stop request occurred.

New collector uses bounded exit grace and actual wait4 on exact PID/start-ticks,
retaining real exit code and rusage; live denial/identity mismatch still fail.
Three targeted process tests PASS (exit0 and7 with resources; live child timeout;
wrong identity). No engine or C++ harness rebuild/settings change. Frozen runner-v4,
collector-v4-qualification, measurement-plan-v4 SHA
ada117571a7d8b24671b4ad84dbbc8f33b45ba66fa06b7a64de2326fc66d8fcf.
Same harness-v3 Release control/candidate binaries and fixed-work endpoints.

Active unit axiom-ycsb-eval-relational-route-read-100m-v4-20261105.service,
invocation21df638fd4894e8aa083e2ee4c3c27e3. Exact MainPID/ticks/startUTC in
tracking-100m-v4/tracked-service.status; result measure-100m-v4/status.json.
No source edits/builds/tests/archives during run. progress-v1.py hardcodes v3;
for monitoring substitute measure-<scale>-v4 in memory or read v4 packets directly.
Next finish full v4 pair, compare-lifecycles-v1.py measure-100m-v4, then protected
image retention and1B v4 if candidate viable. Raw device untouched. Broader parent
still open; rejected controller run does not complete performance optimization.

## Representative100M v3 active — 2026-11-05 22:17Z

Devops v4 retention PASS22:16:25Z; free299456512000B. Original/source/results
fully retained at same absolute paths in verified68.33GB image; duplicate retired.
Exec41094 and queued-launch exec85759 both reaped0. Benchmark auto-submitted
unit axiom-ycsb-eval-relational-route-read-100m-v3-20261105.service, controller1067930,
started22:16:34Z; native control1067934. Exact identities/invocation/start ticks in
tracking-100m-v3/tracked-service.status and measure-100m-v3/control/native-identity.json.
No stop request. Profile/backend/allocator/memory/workers unchanged; no raw action.
Control loaded100M in35.385s and is exporting. Equal50M foreground writes per arm;
natural maintenance and all verification/close/reopen drain endpoints included.

No code edits, builds, tests, retention, or other heavy work during measurement.
Monitor40–50s with progress-v1.py. Next finish both arms and run
compare-lifecycles-v1.py measure-100m-v3; do not infer speedup from an incomplete
arm or small fixture. Larger1B still required if candidate viable, using prepared
lossless image retention for800GB guard. Broader production/evaluation remains open.

User side questions answered: Release compile commands are O3/DNDEBUG/native,
no sanitizers; g/frame pointers remain for profiling. Current Release server113.4MB
with symbols,7.17MB stripped copy; engine executable87.9MB/6.07MB. Originals unchanged.
Receipts binary-size-inspection-v1; DuckDB official1.5.6 Linux CLI61.9MB measured
from release ZIP as rough feature/linkage-dependent context. These questions did
not pause or cancel the optimization.

## 100M launch queued behind retention — 2026-11-05 21:53Z

Root exec85759 runs launch-100m-after-retention-v1.py. Exact pending-launch
PID/start-ticks are in its status JSON. It waits for retained-devops-v4 final
PASS and lock release, then submits pinned unit
axiom-ycsb-eval-relational-route-read-100m-v3-20261105.service using track-100m-v3.py
and launch-100m-v3.json. No representative native run yet; no stop request.
Retention exec41094: native-v7-v4 PASS; devops68.33GB image is verifying against
292.40GB original. Both smaller builds recovered46GB. Final fixture-v3 PASS.

Prepared but unexecuted retain-database-image-v1.py retains only four fixed
protected historical images at original paths. It compresses then concurrently
compares complete original/image SHA inventories and metadata, avoiding an
unnecessary pre-compression original hash; verifies image seals before retiring
only the duplicate original. Requires worst-case staging room and benchmark lock.
Use after100M only if candidate remains viable and1B capacity is needed. Start
postload-1 (173GB) so staging fits, then pool-image if free>342GB, else next173GB
image. Stop retention once800GB benchmark guard has headroom. Never delete these
protected images without their verified replacement. Raw device remains untouched.

## Final fixture PASS; representative preparation — 2026-11-05 21:42Z

fixture-8m-v3 PASS both 8M/4M fixed-work arms including all close/reopen drains,
full models and four clean routing shutdown receipts per arm. Native wall times
35.051s control/35.054s candidate; fixture correctness evidence, no speedup claim.
Final measured inputs: read-v2 compaction.o + shared common-v1 db.o + shared
harness-v3 range-move.o, sealed measurement-plan-v3. Release and ASan engine
nine gates and common six gates each PASS; representative100M/1B still required.

Active sequential retention: native-v7-asan-v4 then devops-v4 using cached full
inventory. Archive v4 explicitly passes the target path to the mount helper;
native-v5 completion already PASS. No measured run or raw action, no stop request.
Next launch track-100m-v3.py with launch-100m-v3.json under its pinned service,
after150GB capacity guard and retention has released benchmark lock. Then recover
800GB for1B without changing backend or validated engine settings.

## Common lifecycle fixture v3 active — 2026-11-05 21:40Z

Common property/endpoint qualification PASS6 tests each Release/ASan; fixture8M
v2 passed both complete models/reopens. Reopened source can itself start cleanup,
so shared harness-v3 adds natural drain after reopen and after verification scans.
Engine read-v2 and common db.cpp object unchanged; only shared benchmark object
rebuilt, equal link commands except candidate compaction.o. Measurement-plan-v3
SHA1309a1925fa81215b593ca3c076bc1d1aa7eaf39939a1ac3eb455285d22eed06.
Fixture-v3 active; no representative run or raw action, no stop request.

Native-v5 ASan retained at same path in 4.68GB squashfs (was27.85GB).
Original/image full byte checks passed; reusable helper default path was stale,
so final promotion failed safely with both copies retained. Explicit-path and
image-SHA recovery finish-native-v5-retention-v2.json PASS; duplicate retired.
Archive controller v4 fixes explicit path. Next retain native-v7 ASan, then
cached-inventory devops; recover150GB for100M and800GB for1B, no setting changes.

## Shared measurement endpoint corrected — 2026-11-05 21:31Z

Read-v2 engine qualification remains PASS (Release/ASan nine gates each).
Small fixture-8m-v1 failed in unchanged control: manual CompactRange cannot
claim an underfilled non-bottom cohort. Do not retry blindly or alter the engine
scheduler. Common harness now waits on native CompactionQuiescent after writer
join and Flush, with background-error checks. The new read-only facade property
and harness are frozen in source-common-v1; build-common-v1.py is qualifying
both control/candidate linkages. Runner-v2 also tolerates /proc/io permission
loss only for the same child verified exited, preserving actual native failure.
Old fixture/source/runner/results remain immutable and retained. No representative
run, raw-device operation, or stop request. Next: finish common qualification,
run fresh 8M fixture, recover capacity losslessly, then equal-work 100M and 1B.

## Final read candidate qualified; fixture active — 2026-11-05 21:22Z

Packet ingest-compaction-performance-v1: read-v2 Release and ASan each PASS9
focused gates with final source/input seals. Deliberately serialized reader
negative control correctly fails independent-I/O progress. measurement-plan-v1.json
and launch100M/1B packets prepared, neither representative run launched.
Fixture8M source/4M fixed writer operations is active, status fixture-8m-v1/status.json.
No raw-device action or stop request. Final engine source is source-read-v2.

Devops archivev1 failed read permissions; v2 completed full byte inventory but
compression ran out of staging space. Originals intact; mksquashfs removed its
incomplete output. Nativev16r5 ASan v4 archive remains completed. Next after
fixture: archive smaller native-v7-asan and native-v5-asan builds with the prepared
archive-retained-artifacts-v3.py, then devops using its completed inventory.
Do not repeat source hashing unnecessarily; all replacement image bytes and the
original still receive full verification before original retirement. Recover
150GB for100M and800GB for1B; profile/backend unchanged. No speedup claim yet.

## Import/compaction optimization active — 2026-11-05 21:06Z

User authorized improvement across scales, preserving TRLMap behavior and memory
efficiency. Decision: `20261105-ingest-compaction-performance-decision.md`.
Packet `/mnt/nvme1/axiom-production-continuation-20261104/ingest-compaction-performance-v1`.
Sort-prefix candidate rejected: improved prefix 7, regressed prefix 11; exact
original sorter/tests restored. No representative timing claim.

Current candidate overlaps independent external route-scratch reads with existing
workers and unused bytes below the transfer's previous peak reservation. Joins
all reads before route mutation; no tuning, capacity or routing changes.
read-v1 Release/ASan nine affected tests each PASS. source-read-v2 is frozen but
not built: explicitly preserves original fatal private-extent invariant policy
and adds a redundant memory-cap assertion. Native builds/tests remain serialized.
Fixed-work harness gives both arms keys/2 foreground writes and a public manual
compaction endpoint; original stop-on-import behavior remains the default.

Active retention: root session42370, archive-retained-artifacts-v2.py devops,
status retained-devops-v2/status.json. First attempt only failed inventory on a
root-owned perf.data; no source replaced/deleted. V4 ASan archive promotion PASS,
exact native-v16r5-asan build paths retained read-only; freed about28.5GB.
Do not build/test/benchmark while retention owns benchmark lock. No measured
run or new stop request. Next: finish retention, qualify v2, run sealed fixture
and matched100M/1B lifecycles with unchanged directory profile; retain larger
historical images losslessly if needed for the1B capacity guard. Raw device is
untouched; any later raw A/E lifecycle still requires full reset. Broader
production and evaluation objectives remain open; CI is not a dependency.

User correction and renewed authorization, 2026-11-04: completing a handful of
features is not permission to stop. Continue the agreed production sequence;
report completed substeps as progress. GitHub registration is not a dependency.
Only a user pause/redirection, completed parent acceptance, or a concrete blocker
requiring user input/external change can end execution. Do not narrow the parent
objective to the next implementation batch.

## User-directed ingest flush investigation: mechanism identified — 2026-11-05 20:29Z

User requested figuring out the26.21->40.84s import-plus-flush observation.
Saved evidence identifies the specific owner: candidate has three >10s L0 ID
allocation stalls. Its imported100M-record bucket8 is retired by a13.90s
compaction (destination bucket35), releasing the reused physical generation.
Only1,399,218 additional routes appear during the17.433s Flush; the stall is
generation reuse behind imported-run maintenance, not writing100M new records.
ForceFlush waits for queued/in-flight flushes; AllocateForL0 rejects a newer
logical generation while the old generation occupies that physical routing
slot. Whole-level retirement/reset makes that isolation necessary for the
current representation. This does not prove the representation cannot improve.

Baseline has no allocation-stall messages and adds775,398 routes during its
0.494s Flush. Its first imported-run compaction remains active at Close, with
routing-requires-reopen=1 and no I/O error. After reopen it completes in18.37s.
Candidate reaches first Close with zero compactions and routing-requires-reopen=0.
Thus26.21vs40.84 does not compare the same completed maintenance; differing
53.491Mvs47.829M concurrent writes also confound whole-lifecycle comparisons.
The longer final Flush is real. Neither an overall56% regression nor an
optimization win follows from this pair. Original performance-not-accepted
assessment remains retained; it is not silently relabeled as a pass.

Evidence root: /mnt/nvme1/axiom-production-continuation-20261104/ingest-flush-investigation-v1.
decision.json records the question; analyze.py executed successfully against
saved logs/phase records and exact historical allocator source; findings.json
pins inputs and precise log lines. No native build, run, reset, source change,
configuration change or new agent was started. docs/production/ingest.md now
correctly describes this measured result instead of saying it is unmeasured.

The explanation is established; eliminating the bulk-import generation-reuse
latency remains an optimization obligation, not a completed fix. A future
performance acceptance must use equal writer work and a common maintenance
endpoint. Do not bypass generation isolation, add capacity or defer measured
work merely to improve the Flush number. The wider production parent and
deferred qualification remain open; A/E results below are unchanged.

## Requested E/A performance measurements complete — 2026-11-05 19:50Z

The E-only identical-binary repeat completed PASS at19:50:13Z, including10K
reopen, full physical pre/post reset, empty final2TiB pool and permissions.
Its service is inactive, MainPID0, exit0; no benchmark remains active.
Repeat workload181,413/s, +1.393% versus historical178,921/s and+7.736% versus
first current168,386/s. Load3,894,460/s (-1.306% vs historical); peak RSS
2,130,152KiB (-3.723%). Main native lifecycle including cleanup424.410s vs
historical423.444s (+0.228%); cleanup2.022s vs1.786s, reopen15.111s vs13.073s.
Repeat routing BPE excluding fences9.61395214 vs9.63287486; FPR5.6213% vs5.7624%;
peak allocated storage+1.033%, retired pinned bytes0. A remains1,538,550/s
(-0.730%), with higher RSS/update latency/routing BPE/FPR retained in the report.

Conclusion: meaningful variation occurred with identical code/settings. The
first E throughput deficit did not reproduce, so it is not established as a
code regression. No statistical equivalence, isolated attribution to the last
lock-scope fix, or blanket resource/latency acceptance is claimed. Do not start
another blind repeat or replace these observations with a performance-win claim.
Final assessment: /mnt/nvme1/axiom-production-continuation-20261104/performance-v16r5-assessment-v1.json.
All three comparison JSON files retain phases, latency and resource evidence.

The user's current questions about the1% difference and the unrelated25->40s
ingest result have been answered with measured distinctions. The broader
production parent remains OPEN. Deferred Go/RPC qualification, remaining OP4
implementation then OP5, and the separately unaccepted ingest work are not
completed by this benchmark. Preserve the user's instruction against audit
loops and configuration changes in subsequent work.

## Historical: full E/A complete; E repeat active — 2026-11-05 19:42Z

performance-v16r5-ea-v3 completed both lifecycles PASS at19:38:12Z; its unit
is inactive, MainPID0, exit0. Both 10K-read reopens, counters, configuration,
whole-physical pre/post resets, empty final pools and permission restoration
passed. comparison.json preserves all measured phases and resource changes.
Load throughput E3,941,760/s (-0.107%), A3,850,180/s (-1.097%). Workload
throughput E168,386/s (-5.888%), A1,538,550/s (-0.730%). Peak RSS E2,178,016KiB
(-1.559%), A2,402,140KiB (+3.740%). Native elapsed including cleanup changed
423.444->434.984s for E and904.719->913.210s for A. E cleanup1.786->2.384s,
A2.148->3.222s. Do not claim blanket performance acceptance or a causal regression.
User explicitly noted that a1% difference can be run-to-run noise; agreed.

E saved traces locate a10.30s later opening large-compaction completion against
10.49s extra workload time. Preceding bucket32 merge output differs83,274,944
vs222,839,568 routes and6.58vs13.41s total. Large bucket40 merge differs
652,033,042vs666,394,225 routes,35.75vs37.53s total. Those are unequal work
and timing despite identical settings, not isolated proof of slower code.
A routing BPE excluding fences10.314405->10.6361967 and measured negative FPR
6.495%->7.2172%; keep these and higher update latency in the resource assessment.

ACTIVE: performance-v16r5-e-repeat-v1, one E-only repeat using the identical
already-built v16r5 binary and unchanged1B/30M configuration. decision.json
records the question: measure within-binary variability before attributing the
historical difference to code. Full reset before/after; no A repeat, retuning,
builds or source edits. Unit axiom-ycsb-eval-static-op4-v16r5-e-repeat-v1-20261105.service;
MainPID1011876; invocation54771e4c4bee4a7a8957ccff2d49633a;
started2026-11-05 19:42:32UTC. No stop request. Tracked status is
/mnt/nvme1/axiom-production-continuation-20261104/performance-v16r5-e-repeat-v1/e1b/tracked-service.status.
Monitor its progress.py every40-50s. After PASS, compare-historical.py and
compare-repeat.py preserve comparisons against old E and the first current E.
Review startup/cleanup/latency/RSS/routing/FPR/storage, not throughput alone.
Go/RPC reconciliation remains deferred; broader production work is unfinished.

## Historical: user-directed 1B E/A comparison active — 2026-11-05 19:21Z

The user explicitly directed proceeding to the regression fix's representative
1B E/A performance comparison and stopping further audit work ahead of it.
Go/RPC reconciliation and aggregate qualification are deferred, not completed.
Release and ASan/UBSan passed all 38 focused and 348 full tests with final input
seals. Native TSan finished 37 focused passes and 345/346 full passes; its sole
failure was the Go launcher dependency refusal described below. Session15337
was reaped with exit1. The original failed receipt remains unchanged.

ACTIVE packet: /mnt/nvme1/axiom-production-continuation-20261104/performance-v16r5-ea-v3.
Unit: axiom-ycsb-eval-static-op4-v16r5-ea-v3-20261105.service.
Started 2026-11-05 19:14:29 UTC; MainPID992165;
InvocationID be12ee4fbf8e4f19ad41da06cc2386e7. No stop request applies.
The exact-profile build from frozen qualified-source-native-v16r5 passed;
ycsb SHA256 83f62f892d1c8045ea8af4ccbf0c473bf240ee055fba2a6a04e9a0782541310b.
E runs first (1B load/30M operations), then A (1B load/1B operations).
Configuration is unchanged. Each arm fully resets the physical raw device
before and after its lifecycle; all artifacts are on nvme1. E has completed
its load at 3,941,760 ops/s and reached 20.29M/30M workload operations.

NEXT: monitor progress.py with regular user updates; no builds, tests, engine
edits or compression during measurement. After both lifecycles, run compare.py
against the existing clean-device baseline and assess throughput, latency,
cleanup, RSS and routing/storage bounds. A side question does not stop monitoring.
The unrelated 100M range-ingest experiment is not evidence about this E/A pair.
The full production parent remains unfinished; do not resume extra audit work
ahead of this user-directed performance result.

## Historical: V16r5 TSan Go launcher refusal isolated — 2026-11-05 19:08Z

ROOT SESSION15337 IS STILL ACTIVE. Full TSan latest345/346 completed:344PASS,
sole failure rocksdb_c_go8.89s; rolling_sizing remains active. All37 focused
cases passed with zero diagnostics. Do not launch another gate before final
seals and session reap. The full native result will remain FAILED if this is
the sole failure; never relabel its receipt as PASS.

Exact failure is the Go pre-execution auditor refusing libresolv.so.2, before
any Go test ran. ELF/ldd logs are native-v16r5-tsan/go-runtime-audit/go-819049-*.
The Go ELF correctly selects private observable liburing. Original auditor
allowed only the closure of native test_rocksdb_c; that omits Go's resolver.
Evidence chain: upstream_test.go imports testify/require; require.go imports
net/http; installed /usr/lib/go-1.26/src/net/cgo_unix_cgo_res.go is selected for
cgo && !netgo && (linux || openbsd) and requests-lresolv. GCC static-TSan spec
was inspected and does NOT request it; do not misattribute it to static TSan.
Exact /usr/lib/x86_64-linux-gnu/libresolv.so.2 SHA
924c1db5376e0cd15556d5cd5e3881355b4ca79a8fee079b86843f3cfd2bf652.

Prepared UNEXECUTED native-v16r5-go-runtime-v1. Decision SHA
dda4a0413eaa4b5c3185c179a1a7443ee1274c63ba23e7b3be8ac7fd57b535e0.
Audit code is byte-identical dd65fe729968bfe60ed153ea04bc3a9395699bac543839ab0439e3d1f93776c8;
only context adds exact resolver path/hash. Recheck controller reviewed:
recheck.py8530408ff31e8af9777e5ba6ed9e4e1513c17e73eaae454371dd7ce2b3f66855.
It requires completed original FAILED345/346 solely from Go pre-exec refusal,
all37 focused PASS, no sanitizer diagnostics, final seals PASS. It seals every
native .o/.a, native binaries/dependencies, source, compiler, link command,
static TSan runtime and metadata; uses a separate CTest registration preserving
actual registered Go command, working directory, timeout1800 and sanitizer/
allocator flags. Only GOFLAGS auditor context/output path changes. Original
build and receipts never edited. Requires actual Go success and exact runtime
audit before/after input seals. Execution AFTER original session15337 reaped:
python3 .../native-v16r5-go-runtime-v1/recheck.py --execute --attempt 1
--native-status-sha256 ACTUAL_FINAL_ORIGINAL_TSAN_SHA

Strict reconcile.py5516f9f6cb27e67e0639198c1e36a9786425240693b1992270e258abc34be482
checks original sole failure and345 actual passes plus actual unchanged Go
recheck; it preserves original FAILED state and labels346 as covered cases.
No source/configuration/compiler/suppression change, no blanket allow-list.
First inline evidence preparation rejected an anticipated Go build-tag string
before writing files; actual observed selected Linux tag was then pinned.

Superseding prepared controllers (UNEXECUTED, root delta-reviewed):
rpc-tsan-v16r5-recheck-v2/script.py4273a55f14e8f54fb06050fdcb58bb01476d4e5877f12d79a5c79657c8d73928;
aggregate-native-v16r5-v2.py cfdc2749adf9f1f08e65c14e34d0dd2e06e2bfa20dc0e2b2898cccb52eae4b56.
Only strict Go reconciliation/history/gating changes; RPC link/run/settings and
all source/native/input checks retained. DO NOT execute old RPCv1/aggregatev1.
After Go recheck PASS/final seals/reaped0: RPCv2 --execute --attempt 1
--native-status-sha256 ORIGINAL_FINAL_TSAN_SHA; then aggregatev2 1.

Prepared performance-v16r5-ea-v2 replaces unexecuted v1 to pin new aggregate.
Plan3c3f9f6c1bb7bbe97fcde7034efa32597edf6c8b3f61c6e9ea71feb7eff6f6e4;
sequencef91348f19f80136b8e4903a40725dcec2b171256f1d6e98cd618bd4263361cae;
tools manifest7a930c33c84bf2742e49a4eb3e991ab1c7ae20dba19d9c956d7d803be8c335d7.
Only output/unit/namespace/version and qualification-controller pin changed;
source v16r5, builder/runner/raw lifecycle, baseline bytes/config/scale unchanged.
Unit axiom-ycsb-eval-static-op4-v16r5-ea-v2-20261105.service; namespace template
axiom-op4-v16r5-v2-{e1b,a1b}.20261105. No build/run/reset started. Review final
performance v2 delta before launch. Keep18 live witnesses frozen until aggregate.

Next: finish current TSan, reap and inspect final sole failure/seals; exact Go
recheck; RPCv2; aggregatev2; performance v2 build and E then A. If original full
suite has any other failure, investigate it before using this narrow recovery.
The full parent plan and earlier ingest performance rejection remain open.

## V16r5 focused TSan PASS; full suite active — 2026-11-05 18:48Z

Same root session15337 ACTIVE. All37 focused TSan cases PASS with zero
sanitizer diagnostics; the previously failing trl_fused_allocation_failure
passed29.50s. Full build and selected-binary loader checks passed. Native full
suite is running: latest44/346 completed, all passed; final log/Go runtime/
input seals remain. Continue same controller, do not start private RPC early.

User asked how earlier performance testing went; answered in commentary and
continued active work (no pause/stop). Prior100M ingest remains performance
NOT ACCEPTED. Import25.7161->23.4057s, final flush0.493766->17.433s, so
IMPORT PLUS FLUSH26.209866->40.8387s. These are not whole-lifecycle totals:
verified lifecycle454.838->425.349s performed53,491,000->47,829,000 concurrent
writes, so less verification work confounds apparent lifecycle/resource gains.
Original report reread at range-move-v7-comparison/report.md. Valid historical
clean E/A baseline remains178,921/1,549,870ops/s; no new E/A run yet. Neither
that old pair nor forthcoming E/A closes the unresolved ingest performance work.

## Full v16r5 ASan/UBSan PASS; TSan active — 2026-11-05 18:38Z

ASan/UBSan completed38/38 focused and348/348 full cases, zero sanitizer
diagnostics and final input seals PASS. Root session58853 reaped0. Receipt
native-v16r5-asan/status.json SHA
067259a8d27242ec7f9525fc8f7c29e83babc8cc0a046d78fec93e834569fdf6.
replay_bulk169.87s (original180s RUN_SERIAL); rolling_sizing143.51s (original600s).
Fresh Release remains38/348 PASS with receipt2b47da1048c8e0581ea56e6a7cd68562e0442214c0f1610acd964b8575cc6755.

Read-only native-v16r5-storage-preflight-tsan-v1.json PASS: artifact free
22,945,624,064bytes, tmp user quota headroom28,676,402,176bytes. Quotas unchanged.
ACTIVE root session15337, launched18:38:01Z:
python3 /mnt/nvme1/axiom-production-continuation-20261104/qualify-native-v16r5.py tsan
Require37 focused/346 native full cases, selected-binary and Go execution loader
audits, zero sanitizer reports and final seals PASS, then reap0. Next exact
command is rpc-tsan-v16r5-recheck-v1/script.py --execute --attempt 1
--native-status-sha256 ACTUAL_COMPLETED_NATIVE_TSAN_SHA. Reap RPC successful,
then aggregate-native-v16r5-v1.py 1, benchmark build from prepared plan, tracked
representative E then A and comparison. No benchmark build/run/reset has started.
All18 live witnesses remain frozen. The production parent objective is open.

## V16r5 ASan/UBSan full suite347/348 passing — 2026-11-05 18:35Z

Same active root session58853; full build PASS and347 of348 full cases PASS,
no reported failures. replay_bulk passed169.87s under unchanged180s RUN_SERIAL
deadline; fullbench118.76s and database_close_compaction_active_routes453.98s
passed. The final case is still running; full sanitizer-log check/final seals
and process reap remain. Do not launch TSan until this controller completes.
Source and all18 live witnesses remain frozen. No performance run has started.

## V16r5 focused ASan/UBSan PASS; full build active — 2026-11-05 18:20Z

Same root session58853 remains ACTIVE. Configure/focused-build and all38
focused ASan/UBSan cases PASS; sanitizer-log check passed with no diagnostics.
Full build is running (latest58%). Require all348 full cases and final input
seals, reap0 and recheck capacity before TSan. Release remains fully qualified
under receipt2b47da1048c8e0581ea56e6a7cd68562e0442214c0f1610acd964b8575cc6755.
No new source/configuration edits or benchmark runs. Parent plan remains open.

## Full v16r5 Release PASS; ASan/UBSan active — 2026-11-05 18:06Z

Release completed38/38 focused and348/348 full tests, final input seals PASS.
Root session81199 reaped0. native-v16r5-release/status.json SHA
2b47da1048c8e0581ea56e6a7cd68562e0442214c0f1610acd964b8575cc6755.
Original full test/build/controller settings retained; no skipped failure or
replacement-case accounting in this fresh run.

Storage preflight native-v16r5-storage-preflight-asan-v1.json PASS:
57,291,538,432artifact-free bytes;31,624,510,464tmp-user quota headroom bytes.
ACTIVE root session58853, launched18:06:11Z:
python3 /mnt/nvme1/axiom-production-continuation-20261104/qualify-native-v16r5.py asan
Require38/348 plus sanitizer-log review and final seals; reap0, check capacity,
then native TSan37/346 -> private RPC2 -> aggregate -> benchmark build -> E/A.
Keep all18 live witnesses frozen. Performance remains unmeasured.

## V16r5 focused Release passed; full build active — 2026-11-05 18:00Z

Same root session81199 remains ACTIVE. Input checks/configure/focused-build
passed; all38 focused Release cases passed with no failures. Full build is
running (latest progress68%). No full-suite result or final seals yet. Continue
same controller through348 full tests and final seals, reap it, recheck storage,
then ASan -> TSan -> RPC -> aggregate -> exact representative E/A. Performance
remains unmeasured and source/live18 witnesses remain frozen.

## Full v16r5 Release qualification active — 2026-11-05 17:51Z

Both completed ASan build archives are verified, mounted at unchanged absolute
paths, and complete. V3 promotion PASS/final input seals PASS; session62877
reaped0 at17:50:19Z. Final receipt
artifact-compressed-build-v3/promote-attempt-001/status.json
5c7803ed4d05d2c6124c3a7dd00c83ff12c06c8a05e6075797537f672fda3007.
Restore if ever needed with pinned artifact-compressed-build-v3/restore-v2.py
--execute --attempt 1 --promotion-attempt 1 --promotion-sha256
5c7803ed4d05d2c6124c3a7dd00c83ff12c06c8a05e6075797537f672fda3007.

Read-only native-v16r5-storage-preflight-release-v1.json PASS: artifact free
71,443,709,952bytes and tmp user quota headroom34,545,896,448bytes. Quotas,
engine settings and benchmark raw storage unchanged.

ACTIVE root session81199, launched17:50:44Z:
python3 /mnt/nvme1/axiom-production-continuation-20261104/qualify-native-v16r5.py release
Status native-v16r5-release/status.json. Monitor with monitor-native-v16r5.py
release. Require all38 focused/all348 full cases, final seals PASS and process
reaped0; then recheck storage and run the prepared ASan mode, followed by TSan,
private RPC, aggregate, exact benchmark build and tracked E/A. Keep18 live
witnesses frozen. No performance run has started; parent objective remains open.

## Second archive replacement active — 2026-11-05 17:44Z

V3 copy completed VERIFIED_COPY_ONLY; session68849 reaped0. All5709 files,
34,289,972,648logicalbytes matched before/mounted/after inventories. Copy receipt
bf14ac8124a2a1c1be3cd87dd3afe802504eb277c251e486715874e38715093e;
image5,777,723,392bytes, SHA3ae6aab4baaebed4782e7eacd2dd60343f621af7d7ca15300ec4951afdd2fd6f;
inventory481d83c52ac6980844c1046f6e234848cf22efa34316acce52d15584343ecc53.
Renderer v3 completed, session92610 reaped0. Root reviewed complete helper
deltas from the successful v2 workflow: only fixed target paths and exact
image/copy/inventory/prior-status/helper pins changed; algorithm unchanged.
restore-v2.py9158365f6e7d4817eeb8efd0052371b262e3a03a03008c87b96ad16c78d9e381;
promote-v2.py4fba280bb14471613624d64b97af644c99d8c4f4e146e3a887048f09615cce4b.

ACTIVE root session62877: artifact-compressed-build-v3/promote-v2.py --execute
--attempt 1, started17:44Z. Require PASS/final seals and reaped0 before fresh
Release qualification. No other build/test/archive/benchmark is running.
Read-only quota check17:42Z: /tmp user hard106,393,992,192bytes,
used71,848,095,744bytes, headroom34,545,896,448bytes. Quotas unchanged.
Recheck both artifact free space and tmp quota before/between native modes.

## V16r5 performance packet ready; second archive active — 2026-11-05 17:41Z

Archive v2 promotion PASS, final input seals PASS, replacement verified and
original retired. Root session39574 reaped0. Final receipt:
artifact-compressed-build-v2/promote-attempt-001/status.json
9d8a9e7affa3e1150cd1b31d94351f7fed21ffd5f24f5857ba6ab018788888cb.
Free artifact space42,922,541,056bytes. The same absolute build path now serves
verified exact file contents from the read-only image. Restore only if needed:
python3 artifact-compressed-build-v2/restore-v2.py --execute --attempt 1
--promotion-attempt 1 --promotion-sha256 9d8a9e7affa3e1150cd1b31d94351f7fed21ffd5f24f5857ba6ab018788888cb
(resolve relative controller path under the artifact root).

Archive v3 preparation is ACTIVE in root session68849, started17:39:43Z;
latest state VERIFYING, no error. Original native-v16r4-asan-r1/build remains
retained. Reap successful copy, run render-compressed-build-controllers-v2.py v3,
review helpers, then promote attempt1. Do not start qualification during archive.

Prepared and reviewed performance-v16r5-ea-v1, NOT EXECUTED. Only source/output/
namespace/unit/version pins changed from the prepared v16r4 packet. Builder,
runner and raw lifecycle bytes equal frozen v16r5 source and valid baseline
inputs verify. Original E then A configuration, scale and lifecycle unchanged.
Plan3fe1981306b5f112c3d085f1c08de37c02d1207d296c7a4b67f518d631c44ad6;
sequence76ebd91e17d914a7d12e5524bd0eeeecdf171b0ac22317a602ee7fccf9538220;
tools manifest e307973c81b9abadb8df7e815d2990968078cae76a1ba147f8eda1d2bfaecd3a;
comparison01c7867da4f0c641acd5749f53786bc48a615ccd1582e492eaecfbcb040fb005.
No performance build, service launch or raw-device action has occurred.
Read-only full-matrix monitor-native-v16r5.py supports release/asan/tsan,
SHA d851dcd8d46be9466c0083ab277ab1bbf6e7dd33e404ae25730d8fdb277f324b.

Next: finish v3 archive, verify artifact/tmp quota headroom, run v16r5 Release,
ASan, TSan, private RPC and aggregate in that order; then exact benchmark build,
tracked representative E/A and comparison. Parent production plan remains open.

## V16r5 captured; artifact recovery precedes full qualification — 2026-11-05 17:30Z

All three exact correction modes PASS: Release b873e80e9134fd4ff5c6f33c7ff30e50da446d5dd20da56266d82ae90fb1c346;
ASan ec3319dc728cacd3e544676e739bf1bd427e1dc9eb81df8f6d28fbfc0bc52f93;
TSan b29e024d9f4d1795fa6a53e614c8cc5c012a88817495211b1b00362247d2a470.
Each5/5, no sanitizer reports, original native inputs sealed. Sessions33180,
8977 and84000 reaped0. All observed width-acquisitions34/publications1/
still-frozen0/wrong-cause0. Original v1 fixture compile failure stays retained.

Exactly three verified files applied live and frozen as qualified-source-native-v16r5,
4116files; capture session53484 reaped0. Capture672a9a5943eb614f60dd573c9747367bca923c64eafba818f4f796dcc0ddab5b;
manifest a63f1b04c474ae7725ce69185d6301c74f9736588c518f685a93a266c9f5bb51.
Capture controller84e0f1b97826fae3877c98534b271e209ab0184398d02292276ceb4dd0b01ea3;
provenance2113364b4420db402b7bdc56f09f90b4050e706202e90e381047c38a62ea0fbb.
All18 live witnesses now freeze through qualification. No unrelated v17 work applied.

Fresh full controllers prepared and root delta-reviewed, UNEXECUTED:
qualify-native-v16r5.py de5318e148a0499d87a6e4c199663e2e42685b576b3bdeab37f3afb2ac972c72;
native-v16r5-loader-audit.py dd65fe729968bfe60ed153ea04bc3a9395699bac543839ab0439e3d1f93776c8;
rpc-tsan-v16r5-recheck-v1/script.py8f32793624acde3dd50880bae4f65fdffbe55f40a104b8a14268c27869244af7;
aggregate-native-v16r5-v1.py fcabbd5f7e54ef3900854417a937411ff3944f36f3697d52a38d0358675ff223.
Required order remains Release38/348 -> ASan38/348 -> nativeTSan37/346 -> RPC2
-> aggregate -> representative E/A. Same build/test bodies, flags, deadlines,
concurrency and exclusions. Do NOT use obsolete v16r3/v16r4 continuations.

Artifact free space was15,446,007,808bytes, insufficient for the roughly59GB
fresh native matrix. Only completed build evidence is being losslessly archived,
at unchanged absolute paths; no raw-device or runtime configuration action.
artifact-compressed-build-v2/prepare.py bd44209c7c1560f9e5db4f43245f6adde6cb94898234568be102ae178850a8fd
completed VERIFIED_COPY_ONLY, session48382 reaped0. Source native-v15r2-asan/build,
5625files/33,029,814,609logicalbytes, image5,561,958,400bytes SHA
0d49dcf04feb3a194e829e9b794990c39db26016332dcc1e13acb8654e7af424.
Copy receipt35c7c8f84bc971f38f48c8a34d29af36466fd4c7c042f8e66c9fb610d8cf8503;
original PASS status62497a2b9c51e9ca671e522a4b293d35d14bc87407801e43cbd69b5775059dbc.
Root reviewed fixed-target restore3fbfe017a984e984eaf634b845fb46ee889fa98e11bb201397b0723c839c702a
and promotionec7b52a067246a423df099c03c940f59aa0e1a0650876480a0650cabc433e64a.
ACTIVE session39574: v2/promote-v2.py --execute --attempt 1; latest phase
VERIFYING_REPLACEMENT, original renamed but still retained. Includes source/
replacement full inventories, metadata/xattrs, all affected capture inputs,
root read-only open/mapping checks, rollback before deletion, pinned restoration.
DO NOT overlap new qualification or another archive with this active lock holder.

Next after promotion PASS/seals/reap0: run already reviewed
artifact-compressed-build-v3/prepare.py025948b00cbfb9e0d4e88d4486c51a4b22944f134ccbf10cae4e2d0b0c7c72d7
for native-v16r4-asan-r1/build(34,308,861,952allocatedbytes). Retains original
PAS Sreceiptf9f2293da915a7fdee9b240373aded044eb6758fec77154a29e9146cfa847880.
Then render fixed controllers using render-compressed-build-controllers-v2.py v3,
review deltas and promote freshattempt1. Renderer v2 used session99039 reaped0.
It pins capturev16r5 and verified copy/image/source receipt; templates are the
previous verified archive workflow plus inactivity checks. Archive timestamps
retain integer-second precision, all file bytes/modes/owners/symlinks preserved.
After BOTH promotions PASS, check free space and /tmp quota, then launch fresh
qualify-native-v16r5.py release. Benchmark v16r5 preparation is still to be
versioned from the existing unexecuted v16r4 plan; no benchmark build/run yet.

## Lock-order Release proof PASS; ASan recheck launched — 2026-11-05 17:09Z

V1 recheck session18431 reaped1: both compaction objects compiled; fixture
failed to convert this libstdc++ native_handle_type(void*) to pthread_rwlock_t*.
Failure retained with final seals PASS, statusd26552b31e369286ec4f32db5d18fe5d9b5b78314f8c08009e449f261f2579e8.
V2 changes only that fixture cast; source580b59f1276acee9315c20b0a16ed5770abf7ad737bfbc3517efd61048d27316
and CMake/control remain identical. Fixtureb24a13720c6916c692ca9207a9503300534c9e783c4b8df0ceed73dc45382b69;
review125a70cede4851c2e290131d00ce1600118cc7bb9b3a849b284adbdbbda4b7cd.
V2 controller838ebf8f91e007f278d3674872a1f20bda333a19be5a8620736c0788c7118d6d
reuses the exact successful Release compaction objects and retains v1 failure.

V2 Release session33180 reaped0. Negative old-path control failed the intended
observed-lock assertion; corrected5/5 tests PASS8.43s, actual publication count1,
width-acquisitions34, still-frozen0, wrong-cause0, final input seals PASS.
op4-inline-failure-lock-order-v2/recheck-release-v1/status.json SHA
b873e80e9134fd4ff5c6f33c7ff30e50da446d5dd20da56266d82ae90fb1c346.
ACTIVE root session8977: v2/recheck.py asan. Next TSan mode only after ASan
PASS/seals/process exit0, then minimal corrected-source qualification and E/A.
No live source application, benchmark build/run, raw-device action, tuning or
unrelated staged-fix application has occurred.

## TSan lock-order failure; exact correction check launched — 2026-11-05 17:05Z

Nativev16r4 TSan session66876 reaped1. Focused36/37 passed; sole failure
trl_fused_allocation_failure reports lock-order inversion: producer admission
route_mutex -> AcquireSweepWidthFreeze in PublishedRelocationMapTransientUpperBound,
versus ExecuteInlineRouteWork's allocation-error catch taking route_mutex while
still holding its shared width freeze. Full build/suite and RPC never started.
Final input seals PASS. Original status retained unchanged, SHA
39f0949ac781b089fa595f50e600a6daa831b7a687f9299d8ac124e98386fced.
ASan38/348 and Release component348 proofs remain as recorded below, but the
candidate is NOT qualified and performance has NOT been measured.

Isolated correction op4-inline-failure-lock-order-v1 (not applied live): each
failing relocation still calls explicit-owner BeginFailure before cooperative
join; parent keeps width freeze through all child mutations. Exception
publication moves after that freeze unwinds, before journal/working guards
release their storage/credits. No healthy-path work or settings added. Existing
fused fixture now wraps actual pthread rwlock read/unlock to observe current-
thread width ownership at a cold error-publication hook. It retains all original
direct/epoch/streaming model, close, recovery, retained-debt and deadline checks.
Old-path control has only that identical notification added at the old location.
Review5f8474406ca0afb6e9147c03018c0cca41bc1e62fd6133fe242fd53200f59f8e;
source580b59f1276acee9315c20b0a16ed5770abf7ad737bfbc3517efd61048d27316;
fixture dcd426853107490234b5b272004bab816f1766427e94f8c91a5550a5a6c13764;
CMake2b3c91c817e189a6b67edb18fa728baa84a30595d75de809953940d499923f1c
changes only this fixture's two pthread linker wrappers.

ACTIVE root session18431: op4-inline-failure-lock-order-v1/recheck.py release.
Controller e319f3b590104296b1cd632564036252649b28f6ea1611172f867940914f9380.
Uses existing v16r3 Release objects/archives, recompiles only compaction+fused
fixture, and links replacement compaction ahead of immutable original archive
with link-map validation. Negative --streaming control must fail with observed
still-frozen>0 and original ENOMEM, corrected five complete cases must pass:
trl_fused_allocation_failure, database_io_close, compaction_error_boundary,
compaction_executor, compaction_dispatch_failure. Same script asan then tsan
requires predecessor PASS and final seals, reuses their exact native builds;
TSan also audits the qualified private mapping-library closure. Do not overlap.

Next: finish exact Release -> ASan -> TSan correction checks; on PASS capture
the minimal corrected source and complete required native/RPC qualification,
then version the prepared strict E/A sequence for that qualified source.
The existing performance-v16r4-ea-v1 is prepared/unexecuted and must not be used
to benchmark a different source or bypass the failed gate. No raw reset/build/
benchmark has occurred. Four unrelated v17 fixes remain staged only. Parent
production plan and the prior100M ingest performance issue remain OPEN.

## ASan qualification PASS; native TSan launched — 2026-11-05 16:44Z

ASan root session42216 reaped exit0. native-v16r4-asan-r1/status.json is PASS,
final_input_seals PASS, no sanitizer reports, SHA256
f9f2293da915a7fdee9b240373aded044eb6758fec77154a29e9146cfa847880.
Focused38/38 and full348/348 passed; bulk replay170.65s within180s, rolling
sizing142.81s within600s. No source/configuration/deadline changes.

ACTIVE root session66876: qualify-native-v16r4-v2.py tsan, native-v16r4-tsan.
Controller daf6ff879927750a325d7052c8bec557e791658996e247e7b023d1f38feac8af.
Next:37focused/346full -> private RPC2 -> aggregate -> exact E/A build/run.
Do not advance before final seals and completed process exit0. All18 live
witnesses remain frozen. Before launch, artifact free20,444,028,928 bytes and
/tmp quota headroom34,561,190,912 bytes; limits unchanged. Read-only monitor
monitor-native-v16r4.py SHA9c6c1d1c1276d369c682c1355a7c4f0a9db687fe06ccd8285c244300f4791620
accepts asan/tsan and parses padded CTest counters correctly.

## Performance sequence prepared — 2026-11-05 16:27Z

Native TSan/RPC and aggregate precede the benchmark build and tracked E/A run.
Do not advance early or change configuration, deadlines or concurrency.

Prepared/reviewed performance-v16r4-ea-v1/plan.json
beca2cc9744e919de53a519000aef981e64c53712fcb2ab40789359ec45d468a;
sequence.py c39fbb8ca43ab2c605fe42bd822b04f08c8b0c726d6de4646e94c81fc28c5d98.
Uses exact baseline clean-device/{e1b,a1b}/plan.json and existing valid summaries,
1Bload/E30M/A1B, reference /mnt/nvme1/axiom-repair-20261104/build/cmake.
Copied runner/builder/raw lifecycle tools are byte-identical to frozenv16r4;
input preflight PASS. Build argv is in plan, jobs32 as the established builder.
NO benchmark build/launch or raw reset yet. After aggregate PASS use that argv,
then a fresh tracked user unit
axiom-ycsb-eval-static-op4-v16r4-ea-20261105.service running sequence.py with
PYTHONDONTWRITEBYTECODE=1. Record actual PID/start/invocation then monitor
progress.py every40–50s. No inherited stop request applies to this unlaunched run.
Sequence rejects a non-PASS or wrong-source aggregate; each arm uses whole-device
pre/post resets and strict pre-open baseline configuration matching. All artifacts
stay on /mnt/nvme1. compare.py is prepared, unexecuted; compares total native and
reopen time, load/run/cleanup, latency, RSS, routing BPE/FPR and storage peaks,
requires matching plans and raw reset evidence, and emits MEASURED_REVIEW_REQUIRED
rather than manufacturing a win from one pair. Existing100M ingest result remains
performance-unaccepted and cannot be closed by A/E results.

## V16r4 Release component PASS; ASan active — 2026-11-05 16:17Z

Scratch recoveryv2 PASS, session30608 reaped0. Verified19,762 files/201 known
completed fixture roots in126,016,690-byte archive, SHA
70a7abae7764fd17e524b502ae30209973d651397189d4a2f8b8a78cb8535990.
Retired40,405,663,744 allocated bytes only after complete readback/source and
inactive-owner checks. Receipt83c642c52edcd5fcd1640b89a1185978e62bd10397f49cab4dd60fa69c97f2b7.
All quota limits unchanged. No raw-device action occurred.

Complete unchanged-native Release recheck FAILED347/348, session63188 reaped1,
final input sealsPASS, status04fda10d52071fb31d378ff067e5c0679a735dec2d81379216c0aa26ee8bdc4c.
Only bottom_epoch_crash_recovery failed: its old assertion required zero map
debt immediately after Shutdown, while the documented raw observer contract
keeps the routing map and its real charges alive until physical retirement.
Observed scratch0/transient0/debt225229/gate225229 with joined workers and
retained33,554,432-byte workspace. Production RetireTerminalRouting destroys
the map before returning debt/workspace; do NOT free it under live observers
or zero accounting early. All57 other quota-era failures passed unchanged.

Fixture-only correction in op4-crash-fixture-routing-retirement-v1 validates
joined workers, zero scratch/transient, retained same map pointer, truthful
bounded debt with reopen state, then zero ALL routing/gate/workspace charges
after observers leave and the real destructor helper retires the map. Existing
crash boundaries, config, data/reopen/continuation and scratch checks unchanged.
Reviewd69b1fc92f512d5d79b01e98939203d894dbc5a8c9b2a33b0dea6073b5ddec2b;
fixturea3fef05b00ec90d85573ecf3292e397e3f34355a0c7ed39d79cd32a9f7acc6b5.
Exact-native recheck7/7PASS: all5 fixture aliases plus database_io_close and
actual governor retirement/destruction. Session78717 reaped0, status
7ffc756d74fb4a613e3b05d18abbb8efae378d207d440aecf6c2564e8a05eccf;
controller10932df9b128d54dfd794a2a23fa1648ef477610cd141b0ddecc67fe6f3e4e4d.

Exactly that fixture applied live and capturedv16r4; all native source unchanged
fromv16r3. Capture90699 reaped0, receipt
b5598f2fa234dd3fe0ae21f9e375c7d2059d14f1c464a612291e1885eebae7c5;
manifestdf0d12e9d51d5a71d9922fdb8418f99a47449957786551336a5c912a32ee7812,
4116files,18live witnesses frozen. Provenance helper
bc7edd8b6e589b47c22be5c4c10a4e9da0925aa6d9a1f2895588e338ab5f4839.
Release component receipt PASS combines343 unchanged full cases+5 corrected
fixture aliases, retained38focused; it does NOT relabel either failed full run.
qualification-release-native-v16r4-v1.json SHA
d9e0f1a90234c96e5d51ddf0d5139cf81f7a1fd5ee627d984c03bee46e7151e5;
controllerabba4f32b1ae50979bfeff24b434dfece5ee9daea7e0ad4865289ce472a8a705,
session33584 reaped0.

ACTIVE root session42216: qualify-native-v16r4-v2.py asan, output
native-v16r4-asan-r1. ConfigurePASS; focused build running. Controller
daf6ff879927750a325d7052c8bec557e791658996e247e7b023d1f38feac8af.
The first v16r4 ASan setup attempt was mistakenly launched while Release
component verification still held the lock. It failed before any build/test;
immutable native-v16r4-asan/status.json
f223e62cf2964b9f05e5105929edd84f80b2cbe5e9219cea81fd0b52a449057e.
No permissions, config or tests were changed to proceed; v2 preserves that
failed setup and uses a fresh ASan output. Do not execute superseded v16r3
sanitizer/recheck-success helpers or originalv16r4 qualifier.

Next required order: ASan38/348 -> nativeTSan37/346 -> privateRPC2 -> aggregate,
then exact representative E/A performance at the established configuration.
Prepared/reviewed RPC rpc-tsan-v16r4-recheck-v1/script.py
4677b126f8e575db90f95e53712ddbb89ba87cbfef823ddc1fb327430181d2ce;
aggregate-native-v16r4-v1.py
e006ef88263fa15df9a791c04ee8674534b39deabceb88d37716e42b3661ee7f.
Native TSAN uses native-v16r4-tsan, same controller-v2 and qualified mapping
observer/Go executable audits. No new suppressions or native gate changes.
Parent remains OPEN. Four-fix v17 overlay remains staged onv16r3 only and must
preserve this fixture correction if rebased later. No performance run/build is
active; preparing its tracked E then A sequence is the next independent work.

## Release quota failure; performance remains unqualified — 2026-11-05 15:52Z

V16r3 Release session1493 reaped1. Focused38/38 PASS; full290/348 PASS,
58 failures, many explicitly EDQUOT. Original status49cab2f55e9f54d537d0c1bd571bfe405ada7a4e7025e430123fcbae47cb01fa
and saved untruncated logs remain immutable; final input seals PASS. Direct
read-only quotactl_fd confirms uid1000 hard limit103900383 KiB with106393989120
bytes used. No quota, fixture, engine, concurrency or timeout changes.

Root scratch recoveryv2 is ACTIVE session30608: 201 known completed test
fixture directories (19,762 files,40,405,663,744 allocated bytes) from2026-11-05,
exact fixture prefixes mapped to repository tests. Compressed archive is outside
/tmp and off raw NVMe. Complete content/metadata archive readback and source
revalidation plus root read-only open/mapping checks precede retirement. v1
failed before mutation because /proc/1212/cwd required privileged inspection;
v2 performs only that inspection with sudo. Controller
e6a75d541a282febc34784847d29187e1d11265cec8a6010568bf9b4144940f3.
No original failure is being relabeled or discarded.

Prepared recheck-native-v16r3-release-v1.py reruns the complete348 cases against
the unchanged native build, preserving original Testing scratch and all saved
failure evidence. It checks identical command/property membership, environment,
all objects/archives/executables, frozen source, and recovered quota headroom.
Only output destinations change. Launch only after archive recovery PASS; then
versioned ASan/nativeTSan/RPC/aggregate continuation needs the explicit separate
Release recheck predecessor. Original qualify-native-v16r3.py cannot advance
from its failed Release status.

Latest user constraint: performance MUST be validated before accepting current
changes or applying more live work. Original valid clean-device baseline is
/mnt/nvme1/axiom-repair-20261104/clean-device/{e1b,a1b}. Preserve1B loaded
records,E30M workload operations,A1B workload operations, all allocator/worker/
memory/cache/routing/FPR/compaction/storage settings. Candidate representative
E then A follows correctness, with whole-device reset between independent
lifecycles and logs/reports only on /mnt/nvme1. No benchmark is active or built.
Do not use failed v16r2 as a performance reference. Existing100M ingest result
remains CORRECTNESS_PASS_PERFORMANCE_NOT_ACCEPTED; A/E cannot erase it.

Four-fix batch rebased only in isolated op4-v17-overlay-v2, review
2e6909674e181ba02062702031b3d5f363097649a6334eb8262d10de37e49c6d;
identical reviewed17-file patch, basev16r3,4120files. No build/test/live
application. Parent OP4/OP5 and full production sequence remain OPEN.

## Corrected Release qualification ACTIVE — 2026-11-05 15:24Z

Route-stop correction exact-native recheckv3 PASS session92183 reaped0:
op4-epoch-route-stop-recheck-v3/status.json
8dbf91a43faab6a8e72c65dcd3120b439d50d7e709c6bdbcdd8efee62a2fd973.
Old+hook control reproduced SIGABRT at WaitBottomEpochRoutes under GDB.
Corrected healthy/ENOSPC cases verify joins, exact close result, repeated close,
route/workspace retirement and full point/scan/tombstone reopen model. All13
selected complete tests PASS, including all11 original failures, full default
database_io_close and fused-allocation failure coverage. Final input seals PASS.
Recheckv1 failed before compilation due a mismatched comment in the control
generator; v2 compiled and reproduced SIGABRT but its log predicate required a
hook name suppressed by the fixture's first-eight-event logger. Both failures
remain immutable. V3 reuses the identical pinned compiled objects and captures
the actual negative abort stack; no extra recompilation or altered predicate
inside the test. Candidate review05aed1c9ff938a5f58cd991d1751d49a78dc5afc02f116448bf9bce1f0deeea1.

Exactly src/compaction.cpp and tests/test_database_io_close.cpp are now applied
live and captured as v16r3; all17live candidate witnesses must remain unchanged
through qualification. Capture session43166 reaped0; receipt
7007b751750ca1a420091fbdccca56c8bd533365d081158955a3798a80542624,
manifest24b550663b30289309b2606f1217ebc0bc193327a64a6ea38a57b1be589a9849,
source4116files. Capture controller00b7b824473fb7e4c0749d83e630667118d9824065f0a5e6c450a51190a89037;
provenancec2aea5415c0895b13c383883fa637e4c17819a466e43f83c762c59950e9e57e6.
Rendering session26184 reaped0. Root reviewed complete qualifier/RPC/aggregate
deltas; build/test bodies/settings/deadlines/selections unchanged. Controllers:
- qualifier600cbeb5db77e9c9c3005fe93f3064854f1ec8ea8974ebf154706dd9f34fe042
- loaderdd65fe729968bfe60ed153ea04bc3a9395699bac543839ab0439e3d1f93776c8
- RPC412599761c722ed769b273b30af79980d544aa81178d4beda8cc7f8cfdaf1532
- aggregate537caea3fbb96f1ef8f08074606be48b93639ae139d73e36c1883bc234a8907a

ACTIVE root session1493: qualify-native-v16r3.py release. ConfigurePASS,
focusedbuild running. Required order Release38/348 -> ASan38/348 -> native
TSan37/346 -> private-stack RPC2 -> aggregate. Never advance on a failed gate.
Monitor-native-v16r3.py handles CTest subprocess-abort formatting correctly;
read-only check against old failed suite reports348complete/337passed/11failed.

The following four-fix batch is being rebased in isolated staging only onto
frozenv16r3. New prepare-op4-v17-overlay-v2.py retains identical reviewed hunks
and configurations; old overlayv1 stays immutable. No successor native build
or live application is authorized ahead of the active qualification.
Parent OP4/OP5/administration and full production plan remain OPEN.

## Release regression isolated — 2026-11-05 15:09Z

V16r2 Release FAILED: focused38/38 PASS, full337/348 PASS with11 subprocess
aborts. Session87701 reaped1. Final input seals PASS; failed status SHA256
844f4aa687bdafd17bfb799fad5bc8337fb2a11ffd60d6ec7b78b384acda08ad.
ASan/nativeTSan/RPC/aggregate must not advance against this failed predecessor.
The read-only monitor's line parser omitted subprocess-abort lines; final counts
come from saved JUnit/full CTest output, not that provisional parser.

Exact unchanged-native diagnosticv1 compaction_filter did not reproduce under
GDB (session82617 reaped0). Diagnosticv2 shared_pipeline_cache DID reproduce:
WaitBottomEpochRoutes abort at compaction.cpp:4839 after healthy shutdown,
io-errno0. Session38583 reaped0; both diagnostic final input seals PASS.
Evidence: op4-v16r2-release-abort-diagnostic-v2/gdb.log. No broad rerun selected.
Cause: the new ScheduleBottomEpochRoutesLocked terminal-owner guard can return
without admitting consumers/successors. The empty/joined batch has no callback
exception; WaitBottomEpochRoutes then incorrectly asserts ordinary completion.

Staged op4-epoch-route-stop-candidate-v1 changes only src/compaction.cpp and the
existing test_database_io_close.cpp. After accepted batch Wait, propagate the
explicit batch owner's stop/error before normal-completion assertions. Preserve
durable sources, joined lifetimes and conservative route debt until retirement.
Add deterministic joined-producer/before-route-admission hook and healthy/ENOSPC
close/reopen cases with the existing WAL-on FixtureOptions unchanged.

Targeted causal/control recheck ACTIVE session31160:
op4-epoch-route-stop-recheck-v1/script.py. Compiles old+hook control and corrected
compaction object plus fixture with original flags, reuses all other native
objects/archives. Expected control abort; corrected full default fixture and
all11 original failed cases plus fused-allocation boundary must pass. All original
source/native/test evidence remains sealed. Current live16candidate files are
unchanged; no v16r3 capture yet. Four-fix v17 overlay stays isolated pending this
regression. Next: verify targeted result, then corrected full qualification.
Parent production plan, OP4/OP5 and later administration sequence remain OPEN.

## Release focused gate PASS — 2026-11-05 14:46Z

V16r2 Release remains ACTIVE session87701. Configure/focused build/focused
38/38 tests PASS; full build has started. Full348-test result and final input
seals remain pending. Continue root monitoring; do not launch ASan until this
entire Release gate PASS. Current source/runtime/configuration remain frozen.

Following four-fix overlay merged in isolated staging, no live/native changes:
op4-v17-overlay-v1/review.json
ff1e4ce55e6f251dd973568a886c8fed0e8a0bfafa5127b1757ea5bb2b0191d4;
combinedpatch24a24c1cc01447cc7c9bd9351e5a8dfb3ce17b41ed2af4d575283870f6440d0a.
13 existing paths changed, four fixtures added,4120total sourcefiles and355
expected registrations. Foreground completion, layout publication, route
dispatch allocation and cache Close candidates all have independent static
peer PASS. Shared-file hunks merged cleanly; exact requested layout/cache
registrations were added. Root review and separate peer receipts are retained
in op4-v17-overlay-v1/root-review.json. Candidate remains unqualified and
must not enter the running v16r2 source. Original failed receipts remain intact.

## Active Release qualification — 2026-11-05 14:37Z

V16r2 Release gate ACTIVE root session87701, qualifier
f71542f2c969ec36830fdc09ac7b6ba4be928ecf2e61ee15c3a140f4dc5680e8.
Status native-v16r2-release/status.json. Source4116files, registered351,
focused38, full348 excluding exactly database_nowal_rotation/fuzzer/zstreamtest.
Root owns serial native execution under the benchmark lock. Next on PASS:
ASan/UBSan38/348, nativeTSan37/346, two private-stack RPC cases, finalaggregate.
Do not advance on failure. The original v16r1 focused35/38 and three exact-native
fixture PASS receipts remain explicitly retained. No benchmark active.

Archive promotionv2 PASS session28824 reaped0, final_input_sealsPASS,
receipt6f960cccb5d50391f73ad77e81721a918074e8f332f17356ce06a22907c25b6d.
All6395entries/5514files, root metadata, exact empty xattrs, image and30 affected
foundation seals verified at original absolute build path. Only the verified
redundant original was retired. Free artifact storage now78.8156GiB. Failed
promotion001 and successful rollback remain unchanged. Compressed older ASan
build remains read-only mounted at native-v13r2-asan/build; its original failed
test receipt stays FAILED. No engine setting or raw-device change.
Restoration instructions and exact pinned command are in
artifact-compressed-build-v1/restoration-instructions.json. If a reboot removes
the mount, restore-v2.py validates/remounts the exact image; missing/changed paths
fail qualification. No new persistent system service was installed.

Later foreground/layout/route/cache candidates remain separate. Route dispatch
packet now has independent full static peer PASS, still no native execution.
Cache candidate is under reciprocal peer review. Parent OP4/OP5 and complete
production sequence remain OPEN.

## Qualification preparation — 2026-11-05 14:31Z

V16r2 capture PASS session96111 exit0. Capture receipt SHA256
3655f381a9c07428c6de4ea12805a6daa9ad2a8ffcd8e45669d6082a9ddd5be6,
manifest56bda049d15cddf6e437021f1de073f7f3b869cd6cae2419e56f05c43ba5f10f.
Rendering PASS session3244 exit0. Exact controllers:
- provenance9666169efea09fe59bd9c8e03d4fdddc8b67be9b4a7e073424f8e92eab4e412d
- loaderdd65fe729968bfe60ed153ea04bc3a9395699bac543839ab0439e3d1f93776c8
- qualifierf71542f2c969ec36830fdc09ac7b6ba4be928ecf2e61ee15c3a140f4dc5680e8
- RPC7e3fc1d833e16d7eb8006e5749e45f8f68b98ce27b28d5096484e20f89bf44bd
- aggregate1dcf03d46c4935a11a1f7d4c89496b0d0a56e5c273336801478fb425b13d9355
No nativev16r2 build/test executed yet.

Reviewed archive promotionv2 ACTIVE session28824, attempt002. Executed controller
394e86f1203366e4d539aa05ce7e158591cfe199068f5bea04aa23f051f67e23,
restore64187f563f9e9c9f54802f518c55ecf66ca2627590fd478f7bfa2761952ad3a0;
independentreview3780084c175d6fc55f31489bc5c116ab4aba3edda5ada498e7f0cf07905e01e5.
The only correction accepts EOPNOTSUPP on the exact pinned read-only SquashFS
mount when the original attribute set is empty and both format sentinel and
pinned unsquashfs prove no xattr table/IDs. All other errors still fail.
Original failed promotion/rollback evidence retained unchanged. After promotion
PASS, root runs qualifier release, then asan, then tsan, RPC and aggregate.

Route dispatch candidate frozen separately, peer review pending:
op4-route-cooperative-dispatch-candidate-v1/candidate.json
e67989014e6acbc1852b9964be868ba1c3cc6c1ba2e24085ede3eb47694f3e56,
patch7841b3d3800771e8e285ccf8ad9b00915e608ad3358afb2a9ba1c8e7741ac06e.
No live/native changes. Cache-close candidate remains in staging. Transient
agent capacity failures were retried for the same existing assignments/models.
No new agent or model override was requested. Parent production plan OPEN.

## Latest checkpoint — 2026-11-05 14:25Z

Archive promotion attempt001 FAILED before retirement, session44980 reaped1.
Receipt53f50d60015a6037a9804f21cea368bd95b05bfe8d9fd63ae76b12094c6aa03f;
tracebacklogc902be08a1db809b44845dbe2a79337923bcd6c530c34da443d435bd9ee132ef.
Mounted content inventory passed, but SquashFS root listxattr returned EOPNOTSUPP.
Original attribute set was empty; image metadata reports zero xattr IDs.
Rollback RESTORED_ORIGINAL and full original/affected-seal checks passed; no
original bytes retired. Agent prepares minimal versioned promotion/restoration
handling only this exact pinned empty-attribute image. Original failed attempt
and executed controllers stay immutable. Current native execution idle.

V16r2 source capture ACTIVE root session96111. Frozen capture controller
3823b49c02b0606d1e163f5d95ae602dd7814f1e910f4b02f37131afdd770760;
rendererafd1083346b7e31de9d2367b940455e2da20f316b03e15c719f10fcdf7c74d2f;
provenancea14f1a4dc94290c49502b52fc5862e3c72b39781cd2db3936783afccca7d2c3c.
Expected new manifest56bda049d15cddf6e437021f1de073f7f3b869cd6cae2419e56f05c43ba5f10f.
Final template review9040ff52a4d88d5cf6ed35bd142e80c2c47385b53252549b5c168a2e779631a2.
Root will render after capture PASS, complete archive promotion, then execute
serial Release/ASan/nativeTSan/RPC/aggregate. All three fixture corrections have
already passed complete exact-native rechecks, and only those three sourcefiles
change from frozenv16r1. Later production candidates remain staged separately.

## Current storage and next bounded candidates — 2026-11-05 14:21Z

Archive promotion ACTIVE session44980. Reviewed promote.py SHA256
cb9d9ca2c70199dd66f6a647ed2ef3aee7b4941e76dab2355c1769137e708793;
restore.py e8a702b3cf6aa5828b99b6d1632582e95f0ea67d8dbc5e79becaca9830028ff9.
Status artifact-compressed-build-v1/promote-attempt-001/status.json currently
VERIFYING_REPLACEMENT: original renamed to pending-original-attempt-001 but
retained; exact same-path read-only image mounted. All required full inventories,
30 affected foundation seals, original failure receipt and image seals must pass
before redundant original retirement. Root has not launched v16r2 gates yet.

Frozen later layout packet: op4-layout-publication-candidate-v1/candidate.json
0ed218e56c1ad8cdd1b238278bc3fb93e41f78a90211d2f049180ba8abd15af4,
patchd1bb0702d0834a418d3b97a6f905a48e801ff1223b780ff415a14306f12636c5.
Seven production files plus fixture; exact errors, append-before-publication,
EOF-only repair and prepublication allocator reservation/quarantine. Peer review
and static patch checks pass; no live edits or native execution. Requires CMake
registration described in packet and later merge with foreground candidate.

Two additional bounded candidates authorized for staging only:
- Foreground_completion: RunCooperatively dispatch bad_alloc must latch the
  immutable batch owner's ENOMEM before joining accepted children; otherwise
  their environmental I/O retries can prevent that join. Preserve exact enqueue
  bookkeeping, all accepted ordinals and buffers through drain, unrelated owner
  health and existing nonallocation exception semantics. Real allocator refusal
  at batch/deque creation, retrying held child and post-release join fixture.
- Durable_sessions: StopPageCacheThread's legitimate MADV_DONTNEED failure can
  escape Shutdown before WAL/flush/compaction/preparer joins, while facade Close
  records closed. Catch exact reclaim errors after locks unwind, preserve first
  cause (including failed construction), latch/notify and continue existing drain.
  Partial discard invalidates keys while retaining full charge until actual
  unmap. Existing WAL-on shared_pipeline_cache fixture, actual failed discard,
  held accepted I/O, joined Close and complete recovery required. Generic munmap,
  refcount and unknown-owner invariants remain unresolved.
Neither candidate changes current v16r2 source/configuration or test sequence.

## Completed fixture corrections — 2026-11-05 14:16Z

All three complete exact-native fixture rechecks PASS, original core/source and
object/archive/input seals unchanged. Fused default case session35798 reaped0,
1.9256seconds, statusf5c26b65de9f1cbd85443a5aeb32903aadbf57494c9b91af5caadce184ef7a40.
Direct first/second allocation, explicit/ownerless attribution, actual manual
native bottom epoch with synchronous WAL/recovery, and streaming partial fusion
with accepted held sibling/debt/recovery all completed. Retirement and completion
PASS receipts are recorded below. Original v16r1 focused35/38 remains FAILED.

Root applied exactly the three reviewed fixture files to live source after
checking all16 old live witnesses against their captured hashes. Receipt
v16r2-live-fixture-application-v1.json SHA256
82099a6265fec5865764540de9d05c7b1d4b1a6f30121b1ec146d31f82232a7d.
All13 other live candidate files unchanged; frozen sources, native builds and
old receipts untouched. Next_snapshot now freezes v16r2 provenance/capture/
render templates using all three accepted exact-native results. Root next
executes capture/render, then serial Release/ASan/nativeTSan/RPC/aggregate.
First complete the reviewed space-recovery promotion once its controller is
ready. Native execution currently idle; compressed verified copy remains mounted
at its own path and the original older build remains intact.

## Current execution — 2026-11-05 14:14Z

Fused native epoch fixture v2 passed root and independent static review.
Packet op4-fused-native-epoch-fixture-v2/candidate.json SHA256
f3cfa471df5c2084875396159c01c7b585c841a38b5698a2d9428883343b605a;
fixture d7955f97800cd60f7f2677d1fece87d34b6752872764a8122e3687e420dc2959.
The default full-fixture exact-native check is ACTIVE session35798 under
native-v16r1-fixture-recheck-v1/trl_fused_allocation_failure/attempt-001.
Compile passed; link/test and final seals remain pending. Native v16r1 source,
core/archive objects and original35/38 failure remain immutable. Minimal
completion and retirement corrections have passed their exact-native checks.

Copy-only compressed archive preparation session48251 reaped exit0. Receipt
artifact-compressed-build-v1/status.json SHA256
37d17fca61251600ac4fa52e3aee8d7d209103a084ed7768d02f3093d8c4fd8c
state VERIFIED_COPY_ONLY. Original5514files/31,169,052,214bytes match complete
mounted archive and fresh original inventories. Image5,244,850,176bytes SHA256
18b11db7fda9645a926179b074f0494fcb96821adffa2d56f29a256e36c89af8.
Original remains in place; no bytes retired. Independent protocol review
855c4a0a48bdc30d110105710d35928574b37bc254b5b7cfbaedad922b93a113.
Next_snapshot prepares inert fixed-target promote/restore controllers: require
fresh full compare, durable image/manifests, reversible rename, exact same-path
read-only mount and full compare/30 affected foundation seals before retiring
the verified redundant original. No persistent service/engine configuration
change; missing archive mount fails closed and an exact restoration helper is
provided. Root serializes promotion after the fused check finishes.

V16r2 drafts retain unchanged engine code, test commands/counts and all previous
failed receipts; only three fixtures differ. Root reviewed capture/provenance,
qualifier/RPC/aggregate deltas. Wait for fused result before freezing/applying.
Later route-pipeline failure and layout-publication candidates remain separately
staged; neither enters the current six-fix snapshot. Parent plan remains OPEN.

## Active preparation — 2026-11-05 14:09Z

Fused correction uses the exact existing WAL-on BaseConfig(path,4) from
geometric_deepening, with native stable-bottom input construction. Public Options
is inherently rolling and cannot exercise the original singleton-bottom claim.
One tier2 source is below the unchanged K2 trigger; optional folding is disabled
by the established native fixture default, so construction is deterministic.
The fixture will invoke the actual nonrewrite native tier claim with automatic
claims paused and require real bottom-epoch diagnostics and allocator failure.
No configuration tuning or public/production configuration change is made.

V16r2 capture/render/provenance/native/RPC/aggregate drafts are prepared but
unfrozen and unexecuted pending fused packet and complete exact-native recheck.
Root reviewed the fixture-only capture and native qualification delta; native
commands and counts remain unchanged except new snapshot paths/provenance.

Space recovery: read-only duplicate-block inspection session2328 exit0 found
only34.3MB matching in6.055GB; rejected as inadequate. Root started lossless
copy-only compressed archive preparation session48251, currently COMPRESSING.
Controller artifact-compressed-build-v1/prepare.py SHA256
cd15580874111dadbd5d655cf14d4b6e60d99c00c8968441e85e1a4165005280.
Source native-v13r2-asan/build has5514files/31,169,052,214bytes. Original source,
status and gate evidence remain untouched. Complete mounted-image/source hashes,
paths, symlinks, modes and owners must match before any separate promotion or
retirement is considered. Next_snapshot independently reviews storage promotion
and recovery protocol. Raw database NVMe remains untouched. No native test is
running; archive controller currently owns the execution lock.

## Fixture correction progress — 2026-11-05 14:01Z

Both complete exact-native fixture checks PASS; all source/object/archive/input
seals remain PASS. Retirement attempt001: session38233 exit0,0.444418s,
status1a8e9cce8b192e3fd86ea159f530dd6971319501887b3a05510ddcd3e1a90787.
Completion attempt001: session54041 exit0,0.0103394s,
status3c0fe37e0e0c362ae492a86d8e8d047db399b42d3510a1632d00da2cf6c7a9ed.
Original v16r1 focused35/38 remains FAILED. Fused setup investigation found
public Options selects rolling tiers, so its stable-singleton-bottom assertion
is impossible. Foreground_completion now stages the native epoch arm using an
existing WAL-on geometric correctness fixture, preserving source/output/WAL,
actual fused allocator refusal, shutdown joins, debt and full-model reopen.
Direct and streaming arms remain intact. No native run currently active.
V16r2 templates are in preparation only; wait for fused packet and exact check.
Artifact volume has55GiB free, close to the previous53.8GiB full three-mode
build total. Root is checking evidence-preserving space recovery; raw NVMe
remains exclusively for database lifecycles and is not an artifact destination.

## Latest execution checkpoint — 2026-11-05 13:58Z

V16r1 Release focused gate FAILED 35/38. Session75193 reaped exit1;
status SHA256 2bfea0218e4f851eb33cc1ea533c3c6837a29ef987c52982e79862d965886e80.
Configure and focused build passed; final input seals passed. Full Release,
ASan/UBSan and TSan have not run. Preserve the original frozen source/build,
controller and failure evidence. The three failing new fixtures are
trl_fused_allocation_failure (seed reaches tier1, not resident bottom),
compaction_read_completions (byte counter compared with request count), and
trl_retirement_allocation_failure (inconsistent unified K in periodic setup).

Minimal staged completion and retirement corrections are ready; fused topology
correction remains under investigation. Root reviewed the fixture-only controller
native-v16r1-fixture-recheck-v1/script.py, SHA256
1d7bc1ff5304d1f4ea6248fb656e69bda0770f2e82b86bfc42b3ff90fae7bc40,
and launched the complete retirement fixture, active session38233. It compiles
only the staged fixture, preserves all original core objects/archives and runs
one complete default case with the original settings. Next: complete all three
exact-native rechecks, then fixture-only v16r2 snapshot and serial qualification.
Do not advance a sanitizer mode against this failed predecessor. V15r2 component
qualification remains PASS, with its original failures explicitly retained.

Foreground completion v2 remains separately staged/reviewed. Layout publication,
truncated-tail repair and prepublication allocator reservation are being staged;
peer review now checks reservation ownership and ambiguous append quarantine.
These later candidates do not replace the current six-fix qualification.
Parent production plan, OP4/OP5 and performance acceptance remain OPEN.
No raw-device run or reset is active; validated engine settings are unchanged.

## Previous execution checkpoint — 2026-11-05 13:35Z

V15r2 component foundation is PASS. Final aggregate
`qualification-native-v15r2.json` SHA256
e574e1c9fa18b6a9aae9dcf3cd0e51d64ca4bf8554249d7b4f1a12c9cb74b684;
controller57917a56991479abcc370bdbbea335079ea4378707a3749473ac325e35d306a4,
session16864 exit0. Coverage:342Release,342ASan/UBSan,339originalnativeTSan
passes plus exact relational recheck, and both private-stack RPC cases.
Original TSan/RPC failures remain explicit. RPC reconciliationv2 PASS:
e380422cbc28cb6eccc3c459c82eccac857fa383ec15fe8b0864b1fc59b3e0e4,
session85252 exit0, exact one-path relocation and all other seals revalidated.

V16r1 capture PASSED, session21105 exit0; controller
c9dd5811e8784ebc7c073079912c1f49ffbd3f50556bbb850b893f39e5a934cd;
capture-native-v16r1.json SHA256
115a9d0408683ddf8b9e6cb285336b789cbb7dbcdc368fc727565140bf967860.
It combines the six engine candidates plus reviewed Go runtime-path correction
from three sealed packets. Manifest
bd7ff10c715b97126389faf8875c337e780f49648e4dfe73fe72776feaa9d6c5.
Rendering completed, session79599 exit0, renderer4ffb5ea38e2262d788593469107b329f9894302da97d6ea61cb45765c496ee2f.
Root launched Release qualification, ACTIVE session75193; status
native-v16r1-release/status.json, configurePASS and focused-build active.
Qualifier9511c9314f5a6edc868d346fdb0c25500524ae38cc5141854d56b8ee86966e83;
loaderdd65fe729968bfe60ed153ea04bc3a9395699bac543839ab0439e3d1f93776c8;
RPC8cbd1ae2003f5ec6fc3a16c7c4df7f7b05fe783677a549dd3198b4f0cf1afd05;
aggregatev1d76700e13112257bd2731e7d30bd8e1cce1e64a7586f2f2f64f5b3c637e296dc
is retained but superseded for future execution by reviewed aggregatev2
0f22e274787657f913d00e9c089bd1da3e4a672ab21260e478f32685d4af906e
(reviewaec2d5121917801870dafe4c6e71bda95bd070c5baa387c9bd4d51b83f34101c).
Root owns serial execution: Release then ASan then nativeTSan thenRPC/aggregate.
Keep all16livecandidate paths unchanged through these gates. Next_snapshot
prepared versioned finalaggregatev2 to retain exact live-drift witnesses while
binding permanent dependency seals to their identical immutable packet/source
copies; future source edits must not invalidate completed historical evidence.
No native rerun or executed-artifact mutation is part of that correction.

Foreground completion candidate is staged separately at
op4-foreground-completion-candidate-v1/candidate.json,
c582864081bea253816ea9d16f4ace2a772e466af572deeed1583bb4458755ef.
Five files, no live integration/build/test; peer review found two fixture issues
(private accessor use and an insufficient abort diagnostic witness), corrected
in stagedv2. Reviewed candidatea118536434c02afeab20d91f96200516caf5108e9ae28c173b417fa3d8f439b3,
reviewaf0cb0443e4dc341931770c635fc238970a30f7682fc9ff3adbfd0c3da05fe72,
fixture4fdc33402ee3a305064fb1eb783f66ecc2d2a4cb1ff26411fd38690f9ddcbb66.
Scoped production ownership/drain review found no other static blocker. It is
not part of the v16r1 snapshot. Durable_sessions now stages the concrete layout
publication/truncated-tail fix; foreground_completion examines the bounded
route-pipeline failure/accounting boundary. No live edits/native runs by either.
OP4/OP5 and
the full production plan remain OPEN. No raw-device benchmark is active.

## Earlier execution checkpoint — 2026-11-05 13:25Z

Native TSan composite v2 PASSED, session4551 exit0; receipt
`qualification-tsan-native-v15r2-v2.json` SHA256
ae2be6b30851c76c8d30e9868fb40e4a669061c9b6cad0d33a7e56683726ee29.
It retains the original339/340failure and exact relational recheck PASS.
RPCv2 attempt001 completed both cases clean (health2.322s/integration13.254s)
and all4 daemon logs, but its receipt is FAILED because its own registration
command overwrote native/build/Testing/Temporary/LastTest.log before final seals.
Session26690 exit1; receipt7ceea40df2fc4e0339be7b2c7980a506521c169bee67dcd54b9a82af6f7b4fed.
All805 original inputs are unchanged; among5173 dependencies only that scratch
log changed. Its exact original bytes remain in saved full-tests-LastTest.log,
SHA0f1000425119d134b05a5b928c0677204ad81805d0e4001b72a732497ca7de3e.

Root is reconciling this single evidence-path change without rerunning tests
or rewriting the failed receipt. Reconciler v1 failed its canonical-library
path assertion: sealed symlink names versus loader's versioned targets. All82
such paths resolve to the same sealed libraries. Versioned v2 resolves paths,
rejects conflicting hashes and retains v1/controller/execution evidence.
V2 controllera7288b6bb6320916c353c6e6b9e381046bae4e8cffb6bac10b08ce7b0567963a
is awaiting bounded peer review/execution; final aggregate is still unexecuted.
No native test or benchmark is active. Do not rerun completed gates merely to
repair reporting; final qualification requires the exact reconciled evidence.

Next v16r1 capture now includes a necessary two-file Go harness correction:
the runner had dropped CMake runtime paths, causing the Go executable to load
an installed DSO despite linking a private one. Root reviewed/applied the staged
patch;21Python contract tests pass. Prepared packet0bb064627a4f78f08a73c8924800415e93cfffd86c62543cce9bd92fea4f1f73;
root-reviewf7d59de7f82fc691de78b80b04db4bfcc9c413249aa85fe0580a85932ee9f490.
The six engine candidates remain unchanged. Capture expects10changed+6added,
4116files;351registered/348Release-ASan/346nativeTSan+2RPC. Future native TSan
alone uses the qualified observed liburing via CMake URING_LIBRARY and verifies
actual ELF loading, including a Go test-local execution auditor. Release/ASan
and production/benchmark configuration stay unchanged. Future RPC uses sealed
post-build registration instead of mutating completed CTest scratch files.

Foreground completion-owner containment is the next staged production fix,
owned by foreground_completion in an external packet; no live changes/builds
yet. It addresses extra stale/foreign/duplicate CQEs and cached-prefix error
masking, while missing/forged-current identities remain unresolved. OP4/OP5,
the administration sequence and the parent production plan remain OPEN.

## Earlier execution checkpoint — 2026-11-05 13:13Z

The exact native relational TSan recheck v5 PASSED in 213.619 seconds, with
the original application objects, archives, source, test settings and timeout.
Session 97397 reaped exit 0; final input seals PASS. Receipt:
`op4-relational-tsan-mapping-recheck-v5/attempt-001/status.json`, SHA256
04253271d61611f13956ba9db852bfbf21b73eed56fc1ced11861e163837a2d7.
All saved logs are diagnostic-clean and contain the complete functional PASS.
Only the private exact-version liburing mapping wrappers and local linkage
changed. The library is not fully compiler-instrumented; production runtime and
engine/benchmark settings are unchanged. Original full TSan remains FAILED,
339/340, and will be retained alongside this separate passing recheck.

Mapping control v5 PASSED all three arms. Raw partial-page reuse produced four
expected reports; whole-page raw and partial-page observed mappings were clean.
All arms verified disjoint physical lifetimes, all mapped bytes and a separate
authentic ring read/drain. Receipt SHA256
f330b813245611ddcfb9b33677a7cc399be5a8f578f0447553ba63ed33264c05.
The ordinary shared-file control does not claim actual CQ-address reuse.
V1-v3 failed setups and v4's inconclusive no-report result remain recorded.
Debugger evidence established that v4's trivial-byte vector destruction filled
TSan trace history; v5 retains exact allocator calls and omits that tracing.

Composite controller v1 failed its report-validation preflight, session 23666
exit 1: it incorrectly required WaitGroup in every original report, while the
two CQE reads use HarvestAcceptedGroup. This is a controller predicate error,
not a new native failure. Preserve the executed controller; durable_sessions
prepares versioned v2 with exact original report validation. Then root executes
composite, the two private-stack RPC tests, and final aggregation in order.
No native test or benchmark is active at this checkpoint.

The next snapshot v16r1 combines all six reviewed candidates from the two sealed
packets: fused allocation, eager widening, migration retirement, per-SQE
completion identity, staging mmap refusal and WAL rotation path exhaustion.
Capture is prepared but unexecuted; expected 4116 files, 351 registered tests,
348 Release/ASan and 346 native TSan plus two RPC cases. Next_snapshot prepares
inert gates while root resolves the predecessor record. OP4, OP5 and the parent
production plan remain OPEN. User's correction concerns task classification;
this remains ordinary database engineering and is not a pause or scope change.

## Earlier execution checkpoint — 2026-11-05 12:43Z

No native test or benchmark is active. Original v15r2 TSan remainsFAILED339/340.
Mapping control v3 also FAILED setup, before any read:17oldallocationpages
were absent, then the real io_uring fixed-address alias returnedEINVAL.
Session11149 reaped1, finalsealsPASS; receipt
166fd28f27f08e49c3872e009f596a8274576a2bcefd1266bbe5f16597b701d8.
Controller7f16dc967d36aef8c1dfee728914b338dc47f7da7715656ecdedb2c07c89c162;
fixturec926d2754ad3d3def3275b4c08d8431b2121f8a52e06b18338e89aa499241e22;
adapter3ed20e1f258d3185b14ab5335cde1f193aaf4e5ca956ce48c8ae6dcb8f450de5.
Kernel7.0 upstream io_uring/memmap.c explicitly rejects any nonzero address
in io_uring_get_unmapped_area (lines313-314), consistent with observedfailure:
https://raw.githubusercontent.com/torvalds/linux/v7.0/io_uring/memmap.c
No further ring placement experiments. All3failedsetups stay immutable.

Next v4 control decomposes the proof: exact same raw/observed wrappers map
an ordinary shared file at the freed allocator tail, prove17pagesabsent,
read/check all2112newmappedbytes and exactoffset12/64/76values, then perform
an authentic4096byte read through a separate unchanged actualring. Whole-page
raw and partialobserved mustpass; partialraw mustemit only exactoldallocator/
ObserveSharedMapping diagnostics. This proves generic mapping-history behavior,
NOT actualnativeCQaddressreuse. Exactunchangednative relationalrecheck remains
mandatory to connect realpath. Durable_sessions ownsnewfixture; rootcontroller/
execution; qualification_continuation preparesinertv4recheck+composite/RPC/final
continuations requiring actualpassedproofs. Nothing qualifiedbythis preparation.

Root selected one nextsnapshot containingall6reviewedlatercandidates, avoiding
another unnecessaryfullqualificationcycle: fourcandidatepacket plus later
stagingmmap/WALpath packet. next_snapshot preparesinertv16r1capture only with
exactpacketprecedence+source/configdrift rejection; no capture/build/run yet.
Parent productionobjective/OP4/OP5 remainOPEN. User reiterated this isdatabase
engineering, notcybersecurity orpenetrationtesting; no pause/scopechange.

## Earlier execution checkpoint — 2026-11-05 11:51Z

No native test or benchmark is active. Original v15r2 TSan remains FAILED
339/340, with relational_layer the sole failing case; Release/ASan passed342.
The v2 mapping diagnostic also FAILED setup before any accepted read; this is
not a causal verdict. Attempt001 receiptSHA
47cac2a042c923c3adbbdf79b6dfe013f55c7cf08465d8e25cfd030ed14c83f7,
session32341 reaped1, finalsealsPASS. Required warm-ring adjacency was absent:
old0x7ffff684f000/end0x7ffff6860000 versus warmSQEs0x7ffff7ea7000.
Both failed setup attempts remain immutable. Do not retry address heuristics.

Next concrete action is reviewed external diagnostic v3: retain a normally
initialized real ring, prove the exact allocator's17pages unmapped, then map a
second shared alias of that ring at the freed tail with MAP_FIXED_NOREPLACE.
Reject collision/address mismatch, never overwrite an existing mapping.
Retarget every SQ/CQ mapped pointer while retaining original SQEs, complete one
real file read/full byte model/token/drain, then restore original mappings and
cleanup after joined threads. Main fixture object identical; two tiny adapters
use exact raw/observed source wrappers. Three fixed cases remain raw-partial,
raw-whole-page, observed-partial. This tests the mapping-lifetime mechanism;
actual unchanged-native relational recheck still required before qualification.
Root owns controller/execution; durable_sessions writes fixture/adapters only.
No production source, allocator, workload or storage configuration changes.

Two background-agent requests were flagged by automatic platform screening
while reviewing ordinary local C++ mapping diagnostics; user was told this
appears mistaken and Daybreak is not required for the project. No user pause
or scope change. Parent production sequence remains OPEN and authorized.

## Earlier execution checkpoint — 2026-11-05 11:32Z

V15r2 native TSan finished FAILED:339/340 full passed, onlyrelational_layer
failed269.61s with3 data-race reports despite its complete WAL-on functional
PASS marker. Full1363.59s, focused31/31PASS112.00s, finalinputsealsPASS.
Session48119 reaped1. Final statusSHA
8637bf6c88b75d554a166aed097d8092bd21b68e50f87713d21b466308f9a070.
No native test or benchmark is currently running. Do not run original RPC/
aggregate or v16 gates against this failed predecessor.

Authenticated liburing2.14-1 source acquisition PASS; receipt
8f1d70cb346fde7eb08b2e129c2549a575735f5f58f189a8f9aeaf1a3eef0693,
session20224 reaped0. Debian already uses--use-libc, but x86 mapping syscalls
still bypass libc unconditionally. The mode-switch explanation was refuted.
Private diagnostic patch replaces only__sys_mmap/__sys_munmap bodies with
same-version generic libc-equivalent wrappers, preserving arguments and
negative-errno contract. Patch90e484abeea2a617740cf44d50633b8ad4612b3f843cd4af2d05613f95e6efe8.
Matched rebuilt raw/observed pair PASS build+ABI+headers+config+input seals;
no host install, no sanitizer code instrumentation or engine/config change.
Builder445b027b8a62001432b800fc0c10dc5a28cca77109273e49f66e40f0e407c660;
session96249 reaped0; liburing-libc-mapping-v1/runtime-receipt.json SHA
63205967ca7ec4b33f6db59aa2b11a9136fe414cadea5b38ec2a535851998b8b.
Raw DSO9aa1212136704fad36a717eb6292e0d5f8c0d580d3304807ef3baed1299f112e;
observed807db7b6ae7dd4a68d79685983463e0883e2dc1d4289f9e176115916cddfc4f1.
Installed original compiler invocation is unavailable; rebuilt raw is not
claimed byte-identical. Paired flags/source isolate the two-wrapper patch.

First causal diagnostic FAILED setup, not a race verdict. Controller
uring-mapping-lifetime-v1/script.py695621c52d5feeae1c204216fccc8d6ff1ae7df8cf66405c82a2fde64a389c1e,
fixture90050a3ff8b17112716a1c652627588ec0c001e5470f147beb8bd5b95af62865,
attempt001 receiptca3cd06f8aed4ac8f02ae79d09c37efbc9beb047dbd7a3b44c9bde69ce33aca5,
session50780 reaped1/finalsealsPASS. Raw partial exited2/ERANGE beforeanyread:
old0x7bcd028a8000/end0x7bcd028b9000, CQ0x7bcd03aa7000(size2112),
SQEs0x7bcd028b8000(size4096) reused freedtail instead of requiredCQtail.
Strict CQ precondition rejected the run; no classification as false positive.
Durability derives next deterministic address check from actual placement;
no random retries or silent acceptance weakening. Executed v1 stays immutable.

Prepared exact-native recheckop4-relational-tsan-mapping-recheck-v1/script.py
SHAe96970c31025e31a466f83babb54a04931fe09ce16582d7d7baf0c08707871f5
is inert and currently requires successful three-case causal proof. It relinks
only unchanged relational fixture/native objects to private observedliburing,
localDT_RPATH only, exact original1440s and existingTSan properties/flags,
all failed evidence and object/DSO/source seals retained. Version/update inert
proof-contract only after actual next diagnostic is accepted; no native rerun
before then. Root reviewed complete controller, peers agree.

Later staging mmap/WAL path fixes are both reviewed, registered, unexecuted and
preservedop4-staging-wal-path-v1/review.json SHA
79b2924398de82a7b66f7de61b5ed41cd20c06012254930ad46ab647741a1b38.
This packet is outside four-candidatev16 overlay. Foreground CQE and geometry
plans remain read-only. Parent objective/OP4/OP5 remain OPEN; continue work.

## Earlier execution checkpoint — 2026-11-05 11:13Z

V15r2 native TSan full suite is still ACTIVE, session48119, but acceptance has
FAILED pending investigation: relational_layer failed269.61s with3 data-race
reports. At11:13:37Z there are204passes/one failed test; full suite continues to
preserve complete evidence. Focused31/31PASS112.00s. Do not start the original
RPC/aggregate or v16 gates against this failed predecessor. Release32/342 and
ASan32/342 remain PASS; ASan receipt62497a2b9c51e9ca671e522a4b293d35d14bc87407801e43cbd69b5775059dbc.
Reports copied verbatim toop4-tsan-ring-race-v1/report-01.txt through03.txt;
source full-tests.log remains live and receives its final seal after CTest.
All3 reports: foreground UringRead CQ-memory reads versus prior writes from
WriteSstableTrlSegment's MmapLargeAllocator compression vector at the same
virtual mapping. Actual liburing is /usr/lib/x86_64-linux-gnu/liburing.so.2.14,
SHA20a49d28d1563f16ddc1e4470fd6ca3a8383ccee3501c0943df3b0c6a468de2c.
Durability and c_api agents investigate actual mapping lifecycle/DSO interception
versus genuine lifetime corruption. No false-positive classification, new
suppression, rerun or tuning change is authorized by this evidence alone.

Four-candidate v16 overlay is preserved and unexecuted:
op4-v16-overlay-v1/review.json SHA
1be33237b09d4d995633ad2d5f583c39d67ed562d26c0f10babd9d59a8868379.
Contains only7existingpaths+4newfixtures; sourcecapture has NOT run. Inert
reviewed capture8e44a652d9c8665c336f954133f5793aedcb488ca068949789f179db83c4e97d,
renderer43bc5c4ff7350db8e31e67ff9a5b4e549017c79ea7cd16aaeea4e4c1bb0fb725,
qualifier-templatec54fa92a01f6b5d14c6e1d2bccc5b548c3cfa662005bd0e6aefb449ff505cd16,
RPC-templatee1dbd0b5abc1b3bf988ae1acfcd123b5165d48fa005e06e4e6b56fbfdab9b032,
aggregate-template58dd0a0751c231501c22460ce70c04c9150662a5ecabe64ef975f8d6cffb8783
correctly require completedv15r2 qualification. Keep these inert/unchanged;
version any necessary qualification correction and retain original failure.

Later live work outside the overlay: staging mmap refusal before child locking,
sourceae2d7f8b90f506fa6b3c023e43b95fdb9ab877a7027263877420f9e1d1db7742,
fixture3d11c0c8a480d785c61deb395b507df26249bd5da5101c655815b299477828d8,
peer-reviewed but not registered/executed. Root's RotateWALAsync long-path
candidate is also live/unqualified: reject overlarge marker before successor
path publication, latch ENAMETOOLONG then record WAL failure and return through
existing manual handoffs. Durable_sessions owns its new fixture (not complete).
Foreground UringRead failure conversion and native geometry remain read-only
plans, paused for the actual gate-failure investigation. No raw device run.
Parent production plan and OP4/OP5 remain OPEN; root continues authorized work.

## Earlier execution checkpoint — 2026-11-05 10:59Z

V15r2 ASan/UBSan PASS:32/32 focused and342/342 full, full suite889.74s,
no sanitizer reports, final input sealsPASS. Session27714 reaped0. Status SHA
62497a2b9c51e9ca671e522a4b293d35d14bc87407801e43cbd69b5775059dbc.
V15r2 native TSan is ACTIVE, session48119, started10:59Z with the unchanged
qualifierb893aa7b922b566ece1a5473718036213c3d851c3e45df1bc01def06053c0440.
Next complete31focused/340full native cases, then2 private-stack RPC cases and
aggregate. Release already passed32/342. Root alone executes under benchmark
lock; no representative benchmark or raw-device operation is active.

Four later candidates remain outside this frozen run: fused allocation,
eager-widen allocation, periodic/final migration retirement allocation, and
per-physical-SQE read completion identities. First three review packets are
preserved; retirement packetop4-retirement-allocation-v1/review.json SHA
5783b92527247cc4715e1dfd06255d6aace8179f0e3ab952d7761b04ca3a935c;
sourcef4804361249c99c16a66d951f7f4938da7037f3608ceadc20fd218498359763d;
fixturea54522677c57a742b1e9a999316298402aee5957864a00ef0fa21b6574ddd6de.
All four tests are registered in live CMake. Completion fixture final peer is
in progress: actual kernel NOP CQEs plus held pipe reads, healthy continuation,
no continuation after terminal state, legacy/explicit owner lifetime, parked
Wait and exact worker destructor-join witnesses. pthread_join needs actual
RTLD_NEXT interposition/export (as existing startup fixture), not GNU --wrap
of a shared-libstdc++ call. Root applied the required CMake linkage.

Next snapshot preparation uses sealedv15r2 plus only7 existing source/CMake
changes and4 new fixtures (4114files,349registered,36focused or35nativeTSan,
346Release/ASan and344nativeTSan+2RPC). It must require completedv15r2
qualification before Release execution. No live snapshot acceptance yet.
Parent production objective, OP4/OP5 and administration sequence remain OPEN.

## Earlier execution checkpoint — 2026-11-05 10:34Z

V15r2ASan/UBSan is ACTIVE, session27714, started10:31:47Z using frozen
qualifierb893aa7b922b566ece1a5473718036213c3d851c3e45df1bc01def06053c0440.
At10:47:52Z focused32/32PASS74.42s and fullsuite220passes/no failures so far;
fullbuild finished. Final sanitizer acceptance still pending complete logs.
Release is PASS32focused/342full, status96c42feba3ca14055e78cfabeb07054e4a5b230f090c82e1578c1a6de6f8bee1.
Collector controlv2 attempt001 finished EXPECTED_FAIL with the exact old lost
detached-segment assertion/exit1 and finalsealsPASS; controller session21055
reaped0, receipt6fdb7f44d806293274b23d0c5e5ff1ff25581bbe361093aa0db0dd85a583d5f1.
No broad old-core or single-hunk comparison is claimed. Next finish ASan, then
nativeTSan and private-stackRPC serially; monitor complete logs, not only tails.

Later eager-widen source+fixture peer-reviewed and preserved in
op4-eager-widen-v1/review.json SHA
4c8b131a866f3d43d93cb55aed216d39ffb2529cb8312a592aead7d07a7cf5ba.
Source3676f175f55a8583233e6c5eb46e642c382ea815a25f3844ffe760edc6edadb3,
fixture3e0e1c3ab07e22e261b7dd72d22b030259a61e5eec961f0f67d8ff1dc154e8e0,
liveCMake0e141cbc206b198d656ebd3aae5b6a527a90593c3b86bef305d895f621a3b4bb.
Newtest120s, exactactualsplit allocation/childfree/pin wrappers; lazy retry and
direct native source/WAL/fullmodel assertions, no default eagergovernor claim.
It and the preserved fused candidate are unexecuted and outsidev15r2.

Next finite live work: inspect common periodic/final migration collector
bad_alloc after published flips (generic old-layout rollback still unsafe),
and peer/design per-SQE unique completion identities for compaction reads.
Current public tokens are reused by partial-read continuations, so stale CQEs
can falsely retire a later physical borrower. Unique bounded operation identity
must retain real accepted buffers through authentic completions and explicit
owner lifetime. Missing/forged-current IDs and accepted>prepared still lack a
proven kernel-quiescence barrier: queue_exit/synthetic credits/cancel response
are not drain proof. Do not claim bounded recovery for those unresolved cases.
Parent production plan and OP4/OP5 remain OPEN; no representative run is active.

Later live review at10:48: migration collector caller catches are implemented
but unexecuted (src/trl_map.cppf4804361249c99c16a66d951f7f4938da7037f3608ceadc20fd218498359763d).
Only eager periodic Reclaim and common final Collect bad_alloc become terminal;
shared/lazy collector retry is unchanged. Final empty-vector reserve occurs
before detach, so the suspected final-reserve detached-owner leak was ruled
out. Actual final reserve test uses small eager widening; ReLa's joined helper
usually already reclaimed its victims. Periodic fixture needs one population
per each32physicalsegments to reach unchanged16-segment cadence with actual
half-parent flips; detached empty skeletons do not increment flips. Fixture is
being corrected before freeze/execution, including real RCU reader predating
detachment and exact full model. CMake registration remains pending.

Compaction read completion identity implementation is in progress. Peer approved
bounded per-SQE descriptor/generation ledger and explicit SubmitOwned, retaining
legacy Submit synchronous-only owner lifetime. Reader now accepts explicit
completion owner at Open (defaultnull), only MergePartition passes its joined
invocation; Close drains before resetting it. Default standalone readers keep
legacy immediate-only ambient policy. Tests use extra actual bufferless NOP
CQEs while genuine pipe reads remain held; no synthetic CQ memory. Source and
fixture not yet frozen or runtime-qualified. Root serializes all execution.

## Earlier execution checkpoint — 2026-11-05 10:31Z

V15r2 Release PASS:32/32focused and342/342full, fullsuite213.02s, all final
inputsealsPASS. Session76372 reaped0. Status SHA
96c42feba3ca14055e78cfabeb07054e4a5b230f090c82e1578c1a6de6f8bee1.
One already-prepared collector regression control is ACTIVE, session21055:
trl-rela-collector-negative-v2/script.py SHA
e4877ccd04a0c73b9a22e92692240ccf1b0fedabe37ada288f94f7896d70357e,
attempt001. It substitutes only the pinnedv13r2 core archive into the passing
v15r2fixture link and requires exact exit1/lost-detached-segment assertion;
all other failures are inconclusive. No broad old-core claim. Next reap that
single control and immediately execute v15r2ASan, then nativeTSan/RPC gates.
Current component qualification and parent production plan remain OPEN.

## Earlier execution checkpoint — 2026-11-05 10:20Z

V15r2 Release is ACTIVE, session76372, started10:18:41Z, root-only under the
benchmark lock. Frozen source4110files manifest
00f4bf06f76590bce6f32a21a175c13c7afebc424c1e5ad816267dce5a9fccef;
capture receipt c47eb4e05a1deca4697c845f6ea6fdaf4b222fc7829c37e0ed0751d62f9949c8.
Source is exactly sealedv15r1 plus three passed fixture artifacts; live fused
source/CMake/docs are excluded. All three exact-native rechecks passed:
dense0011.56758s/bf53bb5168e8fc6247d78450eb40a933a75c2ca442062450e595bfc263a396fd;
scalar0011.61871s/c9427102ecd48a4d1446a54591be5a05d0c3ef4d6343e1c152fa442f7a0b8de4;
ReLa0032.33453s/fe8107ea6c9b5ff16a02e14fd6cba58aa8aa8f265b8c38b334e069092f6365b8.
Sessions75252/16036/11327 reaped0, finalsealsPASS, no reports. ReLa observed
actual256entries/BSP11/LA1 and targetK13/optimalBSP11 before real refusal.
Failed original29+3 and ReLa001/002 remain explicitly retained by the capture.

Rendered frozen controllers: qualifier
b893aa7b922b566ece1a5473718036213c3d851c3e45df1bc01def06053c0440;
RPC90c9725eeea648e547349dadc99da77f0917e1746751bdda982c65f7ef23566a;
aggregateb357dadda0c7581080c5c1d3c102082bfa79623a9e77170f211fbc4a8cffc6d8.
Full gates remain32focused/342Release+ASan,31focused/340nativeTSan+2RPC;
sameconfiguration/exclusions/deadlines. Next finish Release then serial ASan,
nativeTSan and private-stackRPC; never launch against a failed predecessor.

Later fused candidate exact4files preserved in op4-fused-allocation-v1;
review.json SHA079b8fafe30263d0d5a149f45b7827968634550f4deec6ed4c4436b798d5f9c6.
It includes newCMake test registration180s like existingyoung_run_fold and is
peer-reviewed, unexecuted. Next live narrow candidate is eager one-bit widening
bad_alloc at SplitRepackWidenedChunk: parent-local cleanup must unlock the eager
parent and propagate typedterminal, retaining already-flipped mixed authority.
Lazy retry contract and general migration rollback remain separate; no native
default-governor eager coverage is claimed. No representative benchmark active.
Parent production plan, OP4/OP5 and later administration remain OPEN.

## Earlier execution checkpoint — 2026-11-05 10:14Z

V15r1 failed focused Release remains immutable (29passes/3failures). Corrected
fixtures are being compiled/relinked against its exact unchanged native build
by trl-fixtures-v15r1-release-recheck-v1/script.py SHA
f0fbd0070f1ddc9e44b02b0b71810fbddf69fee1216b74b6afb4a8d3369b07ce.
Every attempt keeps source/native archive/object membership+hashes, original
failed evidence, runtime libraries, flags/wrappers and120s deadline sealed.
No native or configuration changes have been made to resolve these failures.

Dense attempt001 PASS1.56758s, status SHA
bf53bb5168e8fc6247d78450eb40a933a75c2ca442062450e595bfc263a396fd,
fixture3e1139a81a1abf1b82f3812056d359b621de7a695ddb4425a45e0223d4559e30,
session75252 reaped0, finalsealsPASS. Original singleton expectations after16
duplicate witnesses were wrong; correction asserts exact multiplicity and full
restored image. Automatic epochs bypass per-record removal, so native scalar
and dense arms use the existing paused realDB direct exact-provenance
CompactRuns protocol with the same configured geometry, actual immutable native
owner and joined error propagation. Dense retainedsource/output/WAL/fullreopen
checks passed. Scalar correction is next for exact-native execution.

ReLa attempts001/002 FAILED before fault admission, with finalsealsPASS and
sessions11222/47895 reaped1. Receipts respectively
4a2daca7950eeb0ac04cd929f2e275a760abe8f4df7623c38f906743a511150f and
38e271857066f8569e5ab52df9728d1ed9c444bbb866f08fd1e0d786096cf0aa.
Original one-run birth was already settled. Two128-key runs created quotient
work too: actual256entries/distinct258, BSP10/LA2,targetK13,optimalBSP11.
StopLevelLoadWorkers resets its flag afterjoin; stoppedness is !thread.joinable.
The next correction partitions the same256keys208+48, deriving the width-only
transition from the existing cost model: firstbirthK12/BSP11, thenK13/BSP11.
Strict actual-layout preconditions remain mandatory; no new acceptance yet.

After all3rechecksPASS, capture v15r2 from frozenv15r1 plus only the three passed
fixture artifacts (not the live tree), retaining every failure. Then execute
fresh Release/ASan/nativeTSan/RPC gates. Later fused source/fixture remain
separate and unexecuted. Parent plan/OP4/OP5 remain OPEN; no benchmark active.

## Earlier execution checkpoint — 2026-11-05 10:03Z

V15r1 Release FAILED at the focused gate:29/32 passed. Session62846 reaped
exit1; native-v15r1-release/status.json SHA
348b46621e00cf268054d538636fb2dc986d1faf3f9c6cbb621c4be5c9a553fd,
finished10:01:43Z, final input sealsPASS. Full Release and sanitizers did not
start. Failed cases:trl_remove_failure (automatic compaction used source-domain
retirement and never reached the injected scalar preparation allocation),
trl_dense_remove_failure (expected first corruption diagnostic, then route
repair assertion), trl_rela_failure (native governor fault was not observed).
All original logs/JUnit/source/controller remain immutable. Next: correct the
three deterministic fixtures after tracing their actual native paths, recheck
against the unchanged native build, then continue full qualification. No engine
configuration change or assertion relaxation is authorized by these failures.

Frozen v15r1 qualifier SHAe69207bd2567945670478d10b7ebeeceba990baa327a8379ba4e9fd199526f4e.
Prepared unexecuted RPC script SHA
94bb0b08d8d56add8dc76d0dcd55640a47f64a5df87b7e0cfccb720a7964789e;
aggregate SHAcc0a2d65fca58fb097e39477ff3069960d930cb2c8b98521b00ad85241ba18e8.
They cannot accept the failed native gate. Fused allocator source/fixture remain
later live work excluded from this snapshot. OP4/OP5 and parent production plan
remain OPEN. No benchmark is active; root owns all executions under the lock.

## Earlier execution checkpoint — 2026-11-05 09:53Z

V13r2 component qualification is PASS, not parent completion. Final receipt
qualification-native-v13r2.json SHA
7b7c1ff8d8f3c0acc6c4a65e3f4db8a40c97cf9bdd33ced1a3dedbed9927a8e2,
completed09:52:29Z via aggregate-native-v13r2-v3.py. Release334/334; ASan covers
334 through333 original passes plus unchanged isolated replay. Native TSan
covers332 through331 original passes plus the corrected fixture linked to exact
unchanged native archives. RPCv3 attempt001 passed both cases with exact private
dependencies, four daemon logs and all final sealsPASS; status SHA
26a9dc2933253ed44b18975b48f51d2d3558ad5a9afd0b6157de667a7033862b.
Both original full sanitizer failures and the first fixture's four TSan warnings
remain explicit failed history. No clean parallel sanitizer rerun is claimed.

Fixture recheckv2 passed6.94893s, session47735 reaped0, no reports, finalsealsPASS.
Its status SHA
7c89b7413249021ef98485954d7d9d664c84640e877e4a842eef8b295edbee4f;
TSan compositev2 SHA
73f21c217805d0886fa24aeb0e433049565df64a60c925e66ffb966731c7a823.
RPC session35784 and aggregate session74197 were both reaped exit0.

Next frozen source v15r1 captured09:48:08Z,4110 files, manifest
5b362324309b42afbde7980ce9faf1341a38b3105acc3b044eb698088a790584.
It is exactly v15 plus tests/test_invariant_policy.cpp SHA
f581f4fff4691f7f91dc98d33bc255496fdb8f6dd933b4a8423912aa959975ca.
The eight prepared correctness fixes are in this combined snapshot; later fused
allocator/partial-publication changes remain separate live work. Next execute
v15r1 focused/full Release, ASan/UBSan, native TSan and exact private-stack RPC
gates after controller review. Counts32/32/31 focused,342/342/340+2 full; engine
settings and test deadlines unchanged. No benchmark is active. OP4, OP5 and the
remaining production sequence remain OPEN; GitHub registration is not required.

## Earlier execution checkpoint — 2026-11-05 09:46Z

Native v13r2 TSan finished07:22:55Z: focused23/23, full331/332; only
invariant_policy failed its opt-in child assertion. Session76315 reaped exit1
at09:34 after the user's continuation. Original status SHA
bb65541a863a219e4102ef92db3ffa27c0b52aad69281d48220aca13992df052,
final input sealsPASS. All four saved test logs contain no sanitizer reports.
The first fixture correction retained metadata ownership across a public read;
its exact-native recheck passed functional assertions but generated four TSan
lock-order warnings, so it FAILED and remains preserved. Packet
invariant-policy-v13r2-tsan-fixture-recheck-v1, status SHA
b31b8e15144f50ec798e0a76db3d588c57289412b9fa7ac4fd1f846262edb90e,
session67598 reaped exit1, final input sealsPASS. No native archives changed.

The reported cycle is native compacting_mutex -> metadata writer -> fixture
public facade family lock -> native BeginShutdown compacting_mutex. Correction
r2 keeps the proven pause/drain and metadata lease on a dedicated fixture helper
thread while main invokes the actual public read with no fixture/native lock.
Release/join precede Close on every path. No suppression, native configuration,
timeout or production change is part of this fixture correction. Next: freeze
the reviewed fixture, create immutable recheckv2, run against exact v13r2 native
archives, then version the TSan composite/RPC/final aggregate with all failures
retained. Prepared earlier aggregate/RPC scripts are not executable acceptance
for either failed native or failed fixture run.

Combined v15 captured4110 files09:39:32Z, manifest
3c9644aa296433d0c8ab836c785eb4e3356f8d26b2fd28480c848f194c1bc4cd.
It contains the prior five fixes plus dense removal, source-domain retirement,
and read-request token admission; all are peer-reviewed, not runtime-qualified.
V15 still includes the first fixture correction and must receive an explicitly
versioned fixture-only successor before qualification. V14/v14r1 and their
controllers remain unexecuted, superseded preparation. The next combined gate
requires32/32/31 focused and342/342/340+2 full cases (345 registered, three NEVER
exclusions), with ASan replay RUN_SERIAL and the same180s deadline.

Later live work: finite fused destination allocator refusal and its inline/
bottom accepted-worker and conservative-debt envelope is now being implemented
after the v15 capture; it is excluded from v15. No representative run is active.
Parent production plan, OP4/OP5 and later administration remain OPEN.

## Earlier execution checkpoint — 2026-11-05 07:16Z

Parent production plan remains OPEN; OP4 is active, followed by OP5 and the
administration/client/release sequence. GitHub registration is not a dependency.
Root owns every build/test under `/mnt/nvme1/.axiom-benchmark.lock`; no benchmark
is active and the raw benchmark device is untouched.

Current gate: native-v13r2-tsan, session76315, running
qualify-native-v13r2-tsan-continuation-v1.py. All23 focused tests passed; complete
native suite currently has277 passes and one failure. Root initially watched
the log tail and missed the first-case invariant_policy failure; progress
monitoring now scans every completed case and reports actual passes separately.
Finish and reap its actual exit. The fixture releases its metadata writer lease
after publishing the deliberately broken read view; background compaction can
then replace that view before the faulted read. A deterministic fixture lease
correction is being prepared and peer-reviewed, with actual fault/opt-in abort
assertions retained. Do not execute the prepared RPCv2/aggregatev2 scripts
against a failed native gate: they correctly require PASS and must be versioned
for any exact-native fixture recheck. The exact v13r2 Release result is334/334; ASan
coverage is333 original clean passes plus unchanged isolated replay PASS165.61s
under its original180s limit. Original full ASan FAILED result remains retained.
Composite receipt qualification-asan-native-v13r2-v1.json SHA
7e451a8f1fd9c0d2e82bfbed54982fb75ad4a78bea9a32f02ef2bdef708b3d42.

Next frozen source: v14r1,4107 files, manifest
1da8923b36d4656c79baf5dd422fc193faad54fd7814282cdd79c9553499b6e0.
Includes cold barrier lifetime, sidecar errors, scalar removal, width-only ReLa
and collector ownership, metadata identity exhaustion. ASan replay scheduling
alone is serial; workload and180s deadline remain unchanged. Unexecuted scripts
are prepared and peer-reviewed: qualify-native-v14r1.py SHA
610fac33cd610ba35d28f36f4825575352c1b5cbd716be635b410ec268a28ed4;
rpc-tsan-v14r1-recheck-v1/script.py SHA
9f6c578f926b04ab394203d6d0117fce39a0526b70edafcdbb4ade827f3ebc32;
aggregate-native-v14r1-v1.py SHA
01aaa98428183d42816d1b74f2fe10c63f69e4d9d68ea7127228d8330f04f892.
They require29/29/28 focused cases and339/339/337+2 full coverage. Do not claim
execution or qualification from prepared scripts.

Later live changes remain separate: dense removal and published-source-domain
failure handling are frozen and peer-reviewed; their two tests are registered
but unexecuted. Full trl_map.cpp SHA
c39ee46a9b7e82c8d8e6e6f73a8317720253eb697fc26d9a3e93944083f51573;
dense fixture SHA
e97a8ea44c35a3bff7e372397518302d32299edcef64d6afd38eef4ae634405b;
source-domain fixture SHA
bca458ece67e9b6f9b042bbd69b010ad91a2a527eeb515d6065f5dd5099d35a8.
Source-domain proof is op4-source-domain-v1/review.json. Token exhaustion and
collision in CompactionReadPipeline are prepared for peer review, preserving all
accepted buffers and IDs; compaction_read_tokens is registered, wrapped _Znwm,
timeout90, with actual supported kernel reads required and no skipped pass.
Fused allocation/partial publication debt is the next
bounded read-only review; foreign/duplicate CQE ownership and broader OP4 remain
open. Do not conflate any of these live candidates with the running v13r2 gate.

## Required sequence and state

1. Durable authenticated sessions and retry receipts: component gates PASS.
2. Bounded network transaction sessions: component gates PASS.
3. Remaining C API parity/compatibility and operability: native C KV/logger ABI
   and RocksDB C shim plus selected exact Rust/Go cases pass 7 tests. HTTPS
   metrics and real setup-denied io_uring fallback pass initial gates. Full
   logger conversion, error handling and ingest concurrency remain open.
4. Namespace administration, remaining authentication/audit/certificate lifecycle,
   Go/Python SDKs, shell, service/release packaging and operational docs: OPEN.
5. Model/fuzz/crash/power-loss/upgrade/performance and tracked 24-hour soak gates:
   OPEN. These must pass before production qualification is claimed.
6. Replication/failover, then dependent operational/sharding work: OPEN.

The first foundation was verified (293 release, 5 ASan/UBSan, 3 native TSan),
with evidence under /mnt/nvme1/axiom-server-20261104. Those passes are a baseline,
not acceptance of newly added sessions or the full production plan.

## Current decision and next executable action

Session receipt and user mutation share the existing atomic cross-CF batch.
A registered session belongs to an authenticated principal, accepts ordered
request numbers and fingerprints, retains one bounded receipt, and rejects
stale/mismatched/expired identities. Same-session calls serialize; independent
sessions do not acquire a global write lock. Capacity/lifetime limits are explicit
server configuration, never engine retuning. Unknown session IDs are never
implicitly recreated. Internal metadata is inaccessible to user namespace APIs.

Native commit can publish before its WAL sync fails. A visible receipt alone
must not turn an uncertain SYNC result into success. DB::SyncWAL exposes the
existing empty synchronous batch barrier; sticky errors remain failures until
recovery. Injected faults/crashes must prove receipt and data recover together.

Creating a CF and its first marker is not atomic. An immutable SERVER_IDENTITY
sidecar, bound to the database IDENTITY and a random owner, is synced before
creating the reserved CF. Restart may resume that exact initialization intent;
unknown/mismatched ownership is refused. Checkpoint/backup must include this DB
metadata before session support is accepted. It is not a report or log.

Root: server/HTTPS telemetry, integration and all build/test orchestration.
durability_barrier: range-only compaction correctness fix, then ingest drain redesign.
durable_sessions: remaining Database-owned logging conversion and sink tests.
c_api_parity: C/shim docs, then reachable error-path classification and next fix.
Native SyncWAL + checkpoint/server identity tests passed (2/2). Sessions plus
four native C API tests passed (5/5, 4.23s); includes actual failed sync,
receipt/data crash recovery, bootstrap ownership and concurrent session expiry.
Evidence: /mnt/nvme1/axiom-production-continuation-20261104/native-status.json and
sessions-c-api-status.json. Earlier admin test failed a no-TTL timestamp
expectation, fixed to native semantics with an additional exact TTL-clock check.
Transaction manager/config/authenticated RPC gate passed (3/3, 3.60s).
Frozen source under qualified-source-sessions passed ASan/UBSan 12/12 and native
TSan 10/10; system gRPC is not TSan-instrumented. Exact evidence and boundaries:
/mnt/nvme1/axiom-production-continuation-20261104/qualification-sessions.json.
Compatibility gate PASS 7/7 (7.84s), evidence compat-fixed-status.json and
compat-fixed-tests.log. Frozen source qualified-source-compat and manifest retain
the exact selected upstream Rust and Go test bodies, fixture adaptations and
broader package gaps; no full-binding compatibility claim. Build fixes included
upstream iterator constness and MultiGet output-array initialization; Go kept
the pinned upstream indirect dependency, with no version upgrade.
Initial operability native gate passed 13/15: logger, actual EPERM/ENOSYS
io_uring setup denial, and existing storage/recovery gates passed. HTTPS fixture
CA lacked required key usage; fixing the CA (not relaxing validation) produced
a passing complete server integration recheck (6.05s), including bounded queue,
deadlines and response framing. Evidence http-recheck.log.
The ingest test first fails as expected on frozen pre-change code when an
unrelated same-family key is owned (ingest-baseline-test.json). Candidate then
exposed a valid range-only compaction abort: zero point routes were incorrectly
rejected while range retention was active. Compaction fix plus new retained-
range/empty-SST/crash regression is ready; it does not manufacture route budget
or weaken inputs. Next native gate must verify it and the original concurrency
test, updated logger serialization/conversion, and server command histograms.
Native-v2 build initially rejected two Snapshot/nullptr comparisons in the new
fixture; changed to the public explicit bool conversion. The corrected native
gate passed 22/22 (27.81s), including empty-cohort compaction, ingest hull
concurrency, logger cross-instance record serialization, retained history and
crash cases, shutdown, and authenticated HTTPS command histograms. Evidence:
native-v2-fixturefix-status.json and native-v2-fixturefix-tests.log; frozen source
is qualified-source-native-v2 plus the fixture override manifest. Original
compile failure remains recorded. This is a focused release gate.
Work now executing: ingest generation sealing to remove unrelated flush drain;
accepted/published io_uring prefix completion before synchronous fallback;
logger owner propagation beyond Database; daemon JSON sinks and slow logs.
Daemon JSON/rotating-file logging, zero/disabled slow thresholds, sink ownership
and failure counters passed 4/4 (6.25s), including actual TLS daemon restarts.
Frozen source qualified-source-server-logging, manifest and server-logging-status.json
retain this component proof against the prior native-v2 engine. The live tree
also adds native cold error/retry/closing properties and Health readiness for
actual sticky WAL errors; this later work is not covered by that logging pass.
Native-v3 captures accepted-prefix/rollover I/O, logger context propagation,
ingest durability overlap, and the readiness change. Its regression fixtures
passed the corrected gate: original 36/39 passed, and all three fixture rechecks
passed against the exact same native archives with source hashes unchanged.
The three original failures remain recorded: crash fixture forked after a
shared worker pool existed (fresh exec fixed that); native cohort fixture
omitted its encoded family-key-space marker; the no-WAL metrics assertion
predated the always-present WAL-error gauge. The old core failed both causal
regressions at the intended assertions (ingest waited for predecessor SST;
io_uring reset before accepted read completion). Evidence native-v3-status.json,
native-v3-tests.log and native-v3-fixture-recheck/status.json.
Native-v3 also passed real sticky-WAL Health readiness, error metrics, independent
DB isolation and reopen recovery; ordinary and SQPOLL partial submission plus
32-bit tag rollover; snapshot/transaction/shutdown and both RPC exporters.
Later live work (not qualified by native-v3): complete logger record conversion,
escaping Mount's owning logger lifetime, stream-format error containment,
compaction async transport degradation/drain and corrupt-reader EOF propagation.
Prepare the next frozen source and broaden to full release and sanitizer gates.
The ingest candidate now seals generations without the unconditional full flush:
WAL-backed imports sync the captured predecessor WAL boundary, and WAL-off imports
wait only for predecessor flush durability before publication. Representative
performance acceptance remains open. The new matched directory benchmark preserves
the historical 100M/100-byte/WAL-off/default engine profile; baseline and candidate
must differ only in database_ingest.cpp. Writer acknowledgments and full durable
lifecycle are reported separately because concurrent work counts can differ.

Native-v4r1 focused 8/8 passed; full release finished 312/315 on 2026-11-05.
Replay bulk/parallel failures were obsolete stderr stream capture; the new fixture
uses the explicit logger without weakening representation assertions. The server
transaction failure exposed Stop racing expiry retirement; cleanup owners now
serialize only their retirement section, outside session-validation I/O and all
foreground calls. The held-sweeper regression fails on the unchanged v4r1 archive
at the intended assertion (stop-sweep-causal-negative/status.json).
Next frozen gate also includes persistent accepted-uring completion drain during
close intent, checked startup layout corruption and constructor pressure-pointer
cleanup. New Go runner preserves sanitizer flags and explicitly scopes native
TSan cgo coverage; its 10 parser tests passed. Next: focused regressions, complete
release and sanitizer qualification, then the sealed ingest comparison. Continue
the complete operability/administration sequence afterward. No production claim.
Native-v5 focused 15/15 and full release 318/318 passed (199.96s full suite).
Source qualified-source-native-v5 contains 4077 sealed files. ASan/UBSan finished
316/318 (663.65s); only Go/Rust compatibility fixtures failed. Go first rejected
the `cc` alias, then exposed two omitted upstream option destroys. Rust omitted
its options destroy and Get-result free. Fixture-only cleanup retains exact
upstream assertions/methods and native leak detection. Same-binary native ASan
compatibility rechecks now pass; qualification-native-v5-asan.json combines the
original suite and asan-compat-recheck-v2/status.json, with all original failures
retained. The Go compiler alias is accepted only for the same binary/target/version.
Parser tests passed 14/14. The two rechecks verify all original native link inputs
and source hashes remain unchanged. Native TSan is deferred to the combined newer
snapshot; the waiting v5-tsan-r1 controller was identity-checked and canceled before
any build/test (native-v5-tsan-r1-cancellation.json).
Evidence native-v5-status.json, native-v5-full-junit.xml and per-mode status.json.
Coverage does not instrument system gRPC/OpenSSL or the Rust fixture; cgo's
native TSan mode does not claim Go race or full cross-language coverage.
Later live work is separate: checksum-valid malformed-record status/lease cleanup
and WAL failed-stream/ring-reclamation/descriptor-drain hardening. These are not
qualified by native-v5. General read-only background error/Resume and invariant
error-state policy remain open; close/reopen is not a substitute completion claim.
Native-v6 frozen 4082 files and built its core, but the focused gate failed to
compile the new WAL fixture because WriteBatch lacked its defining header.
The original attempt remains native-v6-status.json. Peer review then caught a
WAL sync callback convention mismatch: storage callbacks return positive errno,
ordinary fd code translates it to -1/errno. That narrow correction and a real
sync-worker regression are being added before native-v6r1 capture. The frozen
Get/scan tests cover six checksum-valid malformed forms, missing/zero/short SSTs,
EIO distinction, all public read shapes and owner cleanup. Scheduler sampling now
holds its existing registration mutex through borrowed counter dereference; tests
hold the exact unregister/replacement boundary and protect retired memory.
The WAL candidate preserves all reserved producer cells, sticky first failure,
no ambiguous Directory reflush, no false durable prefix, and accepted descriptor
ownership through Close. Next execute corrected combined release/sanitizer gates,
then build-range-move-pair.py and the sealed representative pair. Do not substitute
another optimization campaign before that accepted ingest validation.
Temporary DB scratch from completed v5 gates was removed only from the recorded
new-owned directory census; receipt tmp-native-v5-cleanup.json. Logs/results and
preexisting/later scratch remain intact.
Native-v6r1 focused release finished 11/14. Original failed packet is immutable:
native-v6r1-status.json and focused JUnit/log. Sanitizers correctly stopped with
PREDECESSOR_FAILED before building. WAL handoff fixture incorrectly expected a
legacy partial-page footer to finish while its node's shared write lock was held;
using the actual framed database WAL preserves all held-job/error/drain checks.
Exact-native-archive recheck passed (native-v6r1-wal-fixture-recheck/status.json).
The coverage-close assertion expected a retry even after the automatic coverage
worker had already made WAL failure sticky; current prompt failure and Close
drain require explicit status checks, with true foreground retry checks retained.
Coverage-close exact-native-archive recheck passed as well
(native-v6r1-close-fixture-recheck/status.json): waiting=0, drained=1, both statuses
exact ENOSPC. The failed Get test is a genuine native bug: diagnostic-only logger
overlay reproduced SortedRunReader's initial missing-SST stat failure losing its
error, then the unpartitioned compaction merge aborting on substituted EIO.
Evidence native-v6r1-get-diagnostic-recheck/status.json and run.log; the earlier
gdb pass does not excuse the failure. Initial reader stat/open checks must retain
error classification and use the established terminal compaction unwind for
required-file corruption. Deterministic background and foreground coverage is
being added, preserving ordinary environmental retry policy and engine settings.
Native-v7 is now frozen (4082 files) and running the focused/full release gate;
ASan/UBSan then native TSan are queued on passing predecessors and the same lock.
Evidence native-v7-status.json, native-v7-asan/status.json and
native-v7-tsan/status.json. The initial-reader fix preserves ordinary stat/open
retries and latches terminal corruption before unwinding compaction ownership.
The two new real-worker missing-SST regressions require terminal Corruption before
external Close, all worker/I/O/route joins, unchanged source SST bytes, and full
point/scan/tombstone/empty-value recovery. Foreground malformed-read tests pause
existing compaction claims, capture actual healthy SST bytes, damage/check/restore
while held, and retain strict errors and lease cleanup. No resource retuning.
Pre-Open whole-page truncation still needs authoritative expected-extent validation;
this bounded fix does not claim that broader corruption gate. Keep this explicit
with the remaining OP-4 program after the accepted ingest validation.
Bounded follow-up design found existing authority without a new disk format:
BucketMetadata.sstable_ids maps SST ordinals and persisted ChunkEntry intervals
[start_page_index, max(end_page_index, readable_end_page_index)) give minimum
required readable pages, including continuation tails. Intersect those intervals
with each 16384-page ordinal slot (legacy readable=0 uses end). Do not infer
required length from bitmap padding, run-wide totals, or assume all interior SSTs
are full: partition outputs have valid short interior files and gaps. This is
preparation only; no expected-extent implementation or new qualification claim.
Once release/sanitizers pass, build-range-move-pair.py builds the matched sealed
baseline/candidate and qualifies the exact harness before representative execution.
External tracking and analysis helpers are being prepared under the evidence root;
no representative run has started and no raw device has been accessed.
Native-v7 focused release passed 15/15 (24.14s); the complete release build/suite
finished 320/321 (199.07s). This includes the real missing-SST background worker paths,
checked foreground records, WAL failure/ring/descriptor drain, pointer lifetime,
durability/recovery and server Health. The sole failed test explicitly expected
SIGABRT for a clipped matching record. Its corrected fixture preserves the same
seed/header-crossing/candidate/extent manipulation and now requires exact EILSEQ,
cleared outputs/reset sequence, released leases, and original value after repair.
Exact-native-archive fixture recheck passed; native-v7r1-status.json records all
321 cases verified through the original suite plus that recheck, preserving the
original failure. qualified-source-native-v7r1 differs from v7 only in
tests/test_database_get_boundary.cpp; core/link input hashes are unchanged.
The initial v7 sanitizer queues stopped before building due to the failed
predecessor. Corrected v7r1 ASan/UBSan is running; native TSan follows via
native-v7r1-asan/status.json and native-v7r1-tsan/status.json. Full sanitizer
acceptance remains pending. Release/fixture and sanitizer controllers are actual
running/queued mechanisms; no representative performance arm is running yet.
Update: native-v7r1 ASan/UBSan passed 321/321 in 671.52s. Native TSan is now
finished: 319/321 in 1179.01s, with server_health and server_integration FAILED.
Do not run combine-native-v7r1.py or claim the complete TSan gate passed.
Health has 43 data-race reports plus one finished-gRPC-thread leak; integration
has 183 race reports and stops before later TLS/daemon cases. No report contains
an engine src/include frame. Loaded system gRPC/Abseil/Protobuf DSOs have zero
TSan imports, whereas application/native objects are instrumented. Cross-library
publication remains inconclusive, not blanket false-positive proof. Review found
coherent detached TimerState ownership/context locking and no proven application
lifetime race. Requalify with instrumented same-version dependencies, no blanket
suppression, retaining the failed original.
Health fixture had an independent teardown gap: its intentional _exit skipped
gRPC object destruction. Corrected helper destroys RPC owners first while leaving
the failed native DB alive and unclosed through _exit. qualified-source-native-v7r2
differs from v7r1 only in tests/test_server_health.cpp. The corrected fixture passed
Release and ASan/UBSan against exact unchanged archives; evidence
health-teardown-recheck-v1/status.json. No native change or new profile.
Private dependency acquisition is authorized under rpc-tsan-dependencies-v1:
grpc source 1.51.1-8ubuntu1, protobuf 3.21.12-15ubuntu1.1, abseil 20260107.0-4.
Use signed Ubuntu source indexes and distro patches, preserving debian9 namespace
separately from core lts_20240116. No host package/config installs or version
upgrades. Root serializes builds/tests and relinks unchanged application/core
archives to instrumented shared dependencies; audit loaded paths and instrumented
symbols. Re-run the two RPC tests plus their necessary linked coverage before
aggregating final r2 qualification and starting the accepted ingest comparison.
Same-version instrumented dependency build/inspection passed at 02:01 UTC:
98 private DSOs, 774 installed public headers byte-identical to the distro,
matching SONAMEs/namespaces, and unchanged native archives. Evidence
rpc-tsan-dependencies-v1/dependency-receipt.json; final driver build_dependencies_r3.py.
The first attempt lacked CMake's unbuilt protoc target-library reference; the
second exposed one distro header omitted by upstream CMake installation. The
final driver references the actual matching host build-tool library (forbidden
from runtime dependencies) and stages the authenticated byte-identical header.
Original failed attempts remain recorded. RPC runtime requalification is next;
this dependency build alone does not establish a race-free application.
Focused RPC TSan v2 completed: corrected Health PASS with no diagnostics;
integration advanced through initial authenticated TLS operations then failed
with one CRYPTO_THREAD_lock_free/write_lock report when the anonymous client
exited. The unchanged system OpenSSL runtime is not instrumented, and the trace
cannot yet distinguish library synchronization visibility from cleanup/exit
ordering. No application change or suppression is justified by this trace alone.
Evidence rpc-tsan-recheck-v2/attempt-001/status.json and retained daemon logs;
all input seals PASS. The earlier v1 recheck stopped before tests because its
loader audit required an identical DSO set. v2 explicitly permits only the 13
observed same-version private Abseil logging/flags dependencies, with paths,
hashes and direct NEEDED parents recorded; no original dependency was removed.
Next instrument exact installed OpenSSL 3.5.5-1ubuntu3.7 privately, preserving
providers/configuration and native/application objects, then resolve the TLS
report and finish affected RPC gates. Original gRPC dependency packet is immutable.
OpenSSL private build/inspection passed with exact3.5.5-1ubuntu3.7 and privately
extracted authenticated jitterentropy3.6.3-1 amd64v3 prerequisite. All142 headers,
policy/provider paths, compiler-selected OSSL_TSAN_BUILD and lifetime flags match;
assembly/static jitter/optional external modules remain explicit coverage limits.
Evidence rpc-tsan-openssl-v1/openssl-receipt.json; original parser/direct-link
inspection failures are retained. RPCv3 still FAILS integration (Health PASS):
full trace proves main OPENSSL_cleanup writes default_context_inited while an
EventEngine worker frees SSL_CTX. This is a real process-exit lifetime race.
Subchannel releases its init reference in its destructor body before TLS-owning
members; EventEngine's independent AVL-node ownership cannot guarantee ordering.
The source fix moves matched ownership into a KeepsGrpcInitialized base, whose
destruction follows every member, and exports a patch capability. Exact two-file
gRPC patch is server/deps/grpc-1.51.1-subchannel-lifetime.patch. Patched TSan runtime
build/inspection PASS at rpc-tsan-grpc-lifetime-v1/receipt.json; original dependency
packet remains immutable. Production private-runtime builder/CMake/package linkage
is in progress so this will not remain a test-only dependency correction.
Live daemon now blocks signals before constructing a process runtime owner that
outlives all RPC objects, and requires the patch capability. The client fixture
has the same matched owner and a held SSL_CTX_free/shutdown-release regression.
Next execute original-runtime causal negative then patched full RPC integration,
using frozen four-file overlay rpc-lifetime-qualification-v1/overlay-manifest.json,
then focused Release/ASan and production-build linkage checks. Native engine
source/archives and benchmark profiles remain unchanged. Do not run any v7r2
aggregate helper: its supposed final RPC gate failed and the source now advances.
Prepared external helpers: run-range-move-tracked.py and
analyze-range-move-pair.py under the evidence root. Intended matched build packet
range-move-v7-pair-build, measurement range-move-v7-pair, tracking
range-move-v7-tracking, user unit
axiom-ycsb-eval-relational-ingest-v7-20261105.service. These are not launched.
Prepared launch arguments are range-move-v7-launch-plan.json: baseline then
candidate, 100M source/window, unchanged profile, one writer, 1000-entry batch,
120s natural-pressure warmup deadline, 3600s complete-arm deadline, 150GB free-space
guard (capacity allowance, not an engine setting). Recheck capacity at launch.
Builds/tests serialized under the benchmark lock.

RPC lifetime qualification update, 2026-11-05: patched full TSan integration
and Health passed, with all four daemon logs retained and no sanitizer reports,
at rpc-lifetime-positive-v1/status.json. The first held-TLS causal negative
also passed on the old runtime, so that fixture did not distinguish the bug;
rpc-lifetime-qualification-v1/attempt-001 remains FAILED as a causal proof.
A separate actual Subchannel member-destruction regression is prepared to
test the ownership invariant without an independent EventEngine init reference.
Production private-runtime v1 built but failed the Release daemon link:
its NDEBUG mode omitted three debug-form symbols needed by distro gRPC++.
rpc-lifetime-release-asan-v1/attempt-001 retains this failure; no runtime test
ran in that attempt. Correct the dependency compilation to the authenticated
distro mode and verify its symbol compatibility before repeating RPC gates.
This dependency correction does not change engine or benchmark settings.

RPC correction now has all affected component proofs: corrected production
runtime at grpc-runtime-release-v2/axiom-grpc-runtime.json preserves the distro
no-NDEBUG ABI and passes its gRPC++ imported-symbol check. Complete Release and
ASan RPC integration passed at rpc-lifetime-release-asan-v2/attempt-001; actual
CMake link/install and packaged loader passed at cmake-install-001, including
rejection of an unpatched runtime. Structural v3 passed both old-failure and
patched-success pairs under TSan and production compilation modes. Earlier
structural attempts retain their loader and missing-construction-ExecCtx failures.
No application or engine change was needed for those fixture corrections.

Aggregate v7r4 correctly rejected a hidden diagnostic in the original TSan
suite: storage_append_sync was marked Passed by CTest but four intentional
crash children reported finished, unjoined fixture threads. Full JUnit and
LastTest.log inspection found no other diagnostics in nominal passing cases;
the correct original count is 318 clean cases, one warning-bearing pass and
two failed RPC cases. ASan's original 321 cases are clean. The storage crash
fixture now starts and joins its data worker inside completion, preserving
write-start and crash-publication ordering; its separate overlap test remains.
A synchronous callback candidate was rejected before execution because it
would reacquire the same shared file gate recursively. Final fixture source is
qualified-source-native-v7r6; focused three-mode requalification and the final
aggregate precede the already-prepared ingest comparison. Native source,
archives and benchmark configuration remain unchanged. Parent work is active.

The three-mode storage fixture and aggregate now PASS. Final evidence is
qualification-native-v7r6.json; this combines the original full suites and
focused corrections, not a new full-suite run. The matched ingest pair built
and passed both focused test sets and both complete 10M correctness lifecycles.
The initial builder invocation rejected the older v2 manifest's wrapper shape
before building; build-range-move-pair-r2.py checks its snapshot identity and
the actual files map, preserving the failed invocation and original script.

ACTIVE 100M baseline-then-candidate comparison: started 2026-11-05T03:18:54Z,
user unit axiom-ycsb-eval-relational-ingest-v7-20261105.service, controller
1439051/start ticks 425913599, invocation 64e921c596c94520a6b6516aa25a14b7.
Tracking is range-move-v7-tracking/tracked-service.status; measurement packet
range-move-v7-pair; sealed builds range-move-v7-pair-build. Root monitors with
range-move-progress.py every 40–50 seconds. No stop request applies to this run.
Do not start competing builds/tests/profilers or change frozen run inputs.
Finish both full value/reopen/cleanup lifecycles and analyze the achieved writer
work honestly before moving to OP4 committed-SST extent validation. No raw
device is involved in this directory-backed comparison.

Original tracked pair stopped with a postprocessing error at 03:26:33Z:
baseline native exit0/PASS completed all21 phases, but the runner attempted to
parse legacy stdout diagnostics as JSON. Original packet/service failure remain
immutable; candidate had not started. Parser correction accepts typed JSON
records from mixed stdout and rejects malformed record-looking lines. Seven
saved-output and rejection checks PASS; no baseline measurement was repeated.

ACTIVE continuation started 2026-11-05T03:37:11Z, user unit
axiom-ycsb-eval-relational-ingest-v7-continue-20261105.service, controller
1444730/start ticks426023301, invocation7643990a20e24f7a8ec00cc8f22cac33.
Tracking range-move-v7-tracking-r2/tracked-service.status; results
range-move-v7-pair-r2. Baseline recovery receipt PASS: full original evidence,
native identity/measurement guard and source/binary seals rechecked, all metrics
unchanged, baseline VERIFIED and its owned DB files removed. Candidate alone
is now running with the same native binary/settings/arguments, fresh paths and
the narrowly qualified parser correction. Driver records both actual runner
versions and an AST proof that only the parser changed. New tracked identity
has no stop request. Monitor with range-move-progress.py using explicit r2
result/tracking arguments; the default paths describe the stopped original.
Analyze the completed r2 packet with analyze-range-move-pair-r3.py once frozen
review is complete. Do not treat the original parse failure as a native failure
or rewrite its preserved failed records. Parent and next OP4 work remain open.

Matched pair COMPLETE at 2026-11-05T03:44:34Z. The continuation unit is inactive,
MainPID 0, exit 0. Both native arms are VERIFIED, both cleanup receipts REMOVED;
no representative benchmark is active. Analysis passed all evidence checks at
range-move-v7-comparison/{comparison.json,report.md}. Baseline native measurements
were recovered without rerunning; the original controller failure remains intact.
Import was 25.7161s baseline versus 23.4057s candidate, but final flush was
0.493766s versus 17.433s. Import plus final flush therefore grew from 26.209866s
to 40.8387s. Candidate acknowledged 47,829,000 concurrent writes versus 53,491,000;
verified lifecycle 425.349s versus 454.838s includes less model-verification work.
The producer-selected maximum batch latency grew from 50.8665ms to 152.712ms;
both histogram p99 upper bounds were 1.024ms. These are one-pair observations,
not exact phase-attributed per-operation percentiles or a general latency SLO.
Correctness/concurrency gates pass; representative performance acceptance is
NOT established. Do not advertise the shorter import or lifecycle as a win,
attribute the lower RSS to an optimization, or close the performance obligation.
No new profiling/rerun campaign is selected ahead of the required next work.

ACTIVE next work: OP4 committed SST minimum-extent validation. Persisted chunk
intervals and SST ordinal slots define the minimum readable length; validate
recovery, fragment-local images and readers (including explicit-codec compaction
and trimmed subsets). Preserve valid short interior files, gaps and unpublished
physical tails. Retain immutable metadata ownership across progressive rebasing.
Add whole-page truncation regressions that require Corruption, drain and recovery
after repair, with no route retirement or resource-policy changes. Root alone
executes builds/tests under the benchmark lock. General read-only background
error/Resume and invariant policy, then OP5, remain next in the parent sequence.

OP4 extent candidate frozen at 2026-11-05T04:01:03Z: qualified-source-native-v8r1,
4089 files, manifest SHA aa42850d8326acf45afa27c5762fd6c5622078f94fc868e6d466dbe29441ce33.
One accounted compact map per source run retains ordinal minima without pinning
retired fence images; recovery validates fragment-local coordinates before
assembly, and all production reader callers carry the correct ordinal context.
Legacy readable-zero chunks remain supported. Nonempty unchunked flat fence
bytes explicitly return operation_not_supported instead of inventing a dense
physical extent; active persisted formats are chunked.
The first old-core background control reached route population mismatch and
SIGABRT before its planned assertion; sst-extent-causal-negative-v1 remains
FAILED as that assertion-based proof. A separate bounded public-Open control
passed the causal negative at the exact assertion: old core accepted one missing
committed page with all retained checksums valid. Evidence
sst-extent-open-negative-v1/status.json is EXPECTED_FAIL; physical source was
restored before closing the wrongly opened control DB. No old-core rerun.
Root is executing qualify-native-v8r1.py release under the benchmark lock;
native-v8r1-release/status.json tracks focused build/tests then full Release.
Focused ASan/UBSan and TSan follow only passing predecessors; no new external
dependency qualification is claimed by this native extent gate. No configuration
changes, raw-device actions, commits or performance claims.

Extent v8r1 focused 35/35 PASS; full Release finished 320/323, with three replay
fixtures rejected because their declared one-page SST was a one-byte placeholder.
Original failed status/JUnit/logs remain unchanged. v8r2 differs from v8r1 only
in tests/test_replay_bulk.cpp: replace that placeholder with the existing valid
page fixture, retaining all replay geometry, representation and witness assertions.
All three exact-native-archive rechecks PASS at replay-extent-fixture-recheck-v1.
The identical public-Open causal fixture also PASSes on the corrected native build
(sst-extent-open-positive-v1), rejecting truncation and recovering all128 values.
native-v8r2-release/status.json aggregates 323 verified Release cases; it is not
a fresh complete-suite run. Frozen source manifest SHA
f1939e81d4efcfef94d5fe9f747e0d081df2c35aa025ca4c770803a966a6c916.
qualify-native-v8r2.py asan is now active; 38 focused checks include corrected
replay fixtures, followed by the same native TSan scope on a passing predecessor.

Separate LIVE next work (not covered by v8 qualification): recoverable background
error/read-only admission and explicit Resume. Retained failed-step retries keep
their original timing; one borrowed job token per coordinator proves completed
work before Resume can clear the latch. Reads remain available for recoverable
errors; accepted mutations and I/O finish/drain. WAL, terminal corruption and
uncertain SST/directory fsync failures remain reopen-only. Buffered metadata
failure retries rewrite the complete retained image, never just a consumed sync
error or remaining write suffix. Native admission parking must avoid missed
wakeups and avoid a new global mutex on the healthy per-write path. API, Health,
metrics and deterministic fault tests are in progress; parent work remains open.


Background-error candidate frozen separately at 2026-11-05T04:28:21Z:
qualified-source-native-v9, 4093 files, manifest SHA
f6c8dfaaf46019d7e79bcc50c493f3e8e99e2087664f6c752ffbc9cd830b99cf.
It is UNQUALIFIED until its own gates pass; v8 evidence does not cover it.
Prepared qualify-native-v9.py runs the 12 focused Release/ASan tests (11 native
TSan), then complete Release and ASan suites and native TSan excluding only the
forbidden three cases plus server_health/server_integration. Those two RPC TSan
cases require fresh v9 binaries relinked against the already-qualified private
instrumented runtime/dependencies; no dependency upgrade, rebuild or suppression.
The prepared controller verifies exact focused-test membership, source seals,
configuration and full test logs. Root first finishes v8r2 ASan and TSan.
As of 04:36Z v8r2 ASan has 22/38 passes, including the active-route fault case;
its healthy-stop active-route case is running within its existing timeout.
No other build/test runs concurrently. Next after v9 qualification: remaining
OP4 invariant policy, then OP5 per-database state isolation. Bounded read-only
reviews can proceed during the current gate; they do not establish qualification.


Later LIVE v10 work is distinct from frozen v9: three physical file-number
reservation callers (flush, compaction, ingest) must propagate the allocator's
sticky failure into the owning database terminal error, preserving exact errno,
source/WAL authority and accepted-work drain. Allocation fails before output
bucket/producer/staging creation; existing joined cleanup owns the sources.
Standalone allocator semantics and reservation size remain unchanged. The new
fixture will trigger both first and later reservations through the real allocator,
including actual automatic compaction, bounded Close, independent DB and reopen.
Broader OP4 policy remains unfinished: frozen-v9 inventory has 568 actual abort
calls and 8 terminate calls across production code, with overlapping FATAL logs.
A shared policy and safe owner-specific unwind are required; replacing aborts
with exceptions through noexcept/destructors or losing I/O completion credits is
not acceptable. Root keeps the v8/v9 evidence immutable while this next slice is
implemented and reviewed; only root launches serialized gates.

OP5 preserved design (not implemented): live-owner registration, maximum of
per-owner normalized flush/merge pressure, summed callers and unchanged process
outstanding foreground work. Per-request immutable transfer limit and captured
charge; no capacity, weighting or scheduling-cadence change. The retained original
handoff in the 2026-11-04 rollout agrees with this design. A separate concrete
CallerSlack bug must also be fixed: its single TLS owner state is replaced by a
nested call to another DB, so the outer scope can decrement a fresh slot and
leave its original active count stuck. Scope must retain its exact owner/frame,
slot and timing; same-DB fast-path and nested A/B/A regression are required.
Shared physical resource coordination and per-process diagnostics must be clearly
distinguished from mutable database correctness/configuration state. OP5 remains
later in the agreed sequence; read-only inventory is preparation, not completion.


Extent v8r2 ASan/UBSan completed 38/38 with clean full test logs at
2026-11-05T04:46:24Z. Native TSan launched at 04:47Z under the same shared lock;
exec session92936, packet native-v8r2-tsan. Root must finish it, run the prepared
aggregate-native-v8r2-sanitizers-v1.py, then execute qualify-native-v9.py release,
asan, tsan and the separately frozen rpc-tsan-v9-recheck-v1/script.py. The latter
requires its actual completed native status SHA and a fresh attempt. Frozen RPC
script SHA f6b92108f09215971688e836b73e487c1dceacff13f099fca8c81b16ada085c1.

File-number-only v10 frozen 2026-11-05T04:50:38Z, 4094 files, manifest SHA
4c0ccb27358cf84ad61b213c295a40946a8e45d133351b7c62380f0150466d7d.
The only six changes from v9 are the three caller branches, new fixture, CMake
registration and this checkpoint. test_file_number_failure has ten real producer
cases; its final WAL assertion captures an acknowledged WAL-only sentinel's
current framed log after SyncWAL, not already-covered older logs that may retire.
Prepared qualify-native-v10.py has 12 focused checks in each mode after v9;
no v10 build or test has run. Do not claim a full v10 suite.

Later LIVE v11 policy work has begun after that immutable v10 capture. Native
owner handles helper/config/constructor/foreground paths; API owner handles
Options/C setter/mapping/runtime-options preservation; compaction owner handles
audited normal failure boundaries and full worker joins. Literal false defaults
are identical across builds, with explicit test opt-in. Ordinary storage errors
never consult the abort policy. True invariants latch permanent EILSEQ and use
typed unwind only where locks, buffers and callbacks are proven safe; no global
sink/policy, resource retuning, per-record allocation or new per-Get TLS scope.
Inventory evidence op4-invariant-inventory-v1/inventory.json SHA
0e99abac29f7cf2bbf80551942b83997802c2aa8a33c7356cc68b657b8d10d22
classifies all 576 explicit abort/terminate calls (60 data/I/O/resource envelopes,
505 internal contracts, 11 explicit verification/test guards) and 169 overlapping
FATAL lines. Its plan.txt gives finite TRL mutation/migration/provenance,
executor/noexcept/accounting and accepted-CQE ownership batches. None is closed
merely by adding the shared policy. OP5 static inventory also found global
recycler-cap overwrite and DB-labelled process metrics in addition to the
scheduler/CallerSlack issues; those remain queued after OP4.

V9 Release FAILED its focused gate at 2026-11-05 05:40Z: 11/12 passed,
background_error timed out at its registered 90-second limit. Original packet
native-v9-release is retained unchanged; its session91064 was reaped exit1.
No v9 ASan/TSan or later queued gate was started. The source-lock cycle is
confirmed by background-error-v9-diagnostic-v2: fixture-only progress markers,
unchanged native/C archive seals, last marker before CreateColumnFamily, then
the bounded 15-second diagnostic timeout. Diagnostic-v1's gdb attachment was
rejected by ptrace and supplied no stacks; it is not confirmation evidence.

Flush retains shared family ownership while the injected SST write retries;
CreateColumnFamily waits for exclusive family ownership before checking
Writable. Drop and checkpoint have the same admission ordering. The selected
fix is cancellation-aware exclusive admission using the existing native event,
with family-release notifications and post-acquisition registry/Writable checks.
Keep Flush's lifetime/retirement lease; no unlocked mutable registry access and
no always-on transaction key tracking. First transaction activation is a separate
bounded review, not permission to weaken read/validation contracts.

V12 is frozen UNQUALIFIED: qualified-source-native-v12, 4101 files, manifest
0b7da7fe6da7c25e5645f169dbe82f5b93bfcd97741dd21ff1b12e552d140de9,
capture 2026-11-05T05:43:22Z. It includes scalar route allocation handling,
exact dense-prefix accounting, joined batch starts, scratch error propagation,
checked native result boundaries and executor admission-failure notification.
Three new tests and the extended compaction fixture have source peer review;
none has executed. V10/V11/V12 frozen packets remain evidence of distinct
candidates, not passing qualifications. After correcting the actual v9 blocker,
root will capture and qualify the combined source with focused plus complete
Release/ASan/native TSan and private-stack RPC gates. This supersedes executing
the unstarted intermediate controllers; do not relabel their candidates PASS
or silently discard the original failed result.

Extent v8r2 native TSan completed 38/38 with clean saved test logs; controller
exit 0 and qualification-native-v8r2.json aggregate PASS verified at 05:35Z.
That receipt combines the prior 323-case Release aggregate with 38 ASan/UBSan
and 38 native TSan focused tests. It is not a fresh full sanitizer suite or a
performance/production-completion claim. The subsequent v9 Release gate failed
as recorded above; its unstarted later gates are superseded by combined v13.

V11 captured at 2026-11-05T05:26:28Z: qualified-source-native-v11, 4098 files,
manifest SHA 2ccc24484eb247676b61cb1b5fa9527713f6b9560b4f8939e3eefebac5d0a64e.
Its 24 changed paths relative to v10 are recorded in source-native-v11-freeze.json.
Terminal initiating errors now publish before retry wakeup; ownerless CompactRuns
has a local context that outlives all accepted work. The final waiter/worker
regressions and source peer reviews are complete, but no v11 build/test has run.
Prepared qualify-native-v11.py and rpc-tsan-v11-recheck-v1/script.py were queued
after v9 and v10, and were later superseded by combined v13 without execution.
At the capture time 05:26Z v8r2 TSan was 32/38 passed; parallel replay was running.
Live v12 work is now released for scalar route allocation refusal, the next
checked compaction errors and native flush/compaction result boundaries. Those
future edits do not modify the frozen v11 evidence or count as qualified.

At 2026-11-05 05:23Z, extent v8r2 native TSan has 30/38 passes, including
both long active-route compaction shutdown cases; replay_bulk is running.
No current test failure or concurrent build/test. Continue the existing gate,
then its aggregate, v9 full modes and private-stack RPC recheck, v10 focused
modes, and the queued v11 candidate. The prepared v11 controller selects 16
focused tests and complete suites; it has not executed or established a pass.

Live v11 now includes native startup failure cleanup, real partial thread-start
and replay faults, PageWritePool partial construction joins, and exact mmap
ownership cleanup on allocation failure. New CMake registrations are
invariant_policy, trl_read_failure, database_start_failure and
compaction_error_boundary. TRL ordinary reads own exact chunk locks and pins,
and the governor reports terminal errors to native admission waiters. Public
runtime policy preserves the caller's choice through options loading without
changing serialized OPTIONS. Checked compaction errors join accepted range work
and preserve committed source authority. Final review identified ownerless
CompactRuns needing an invocation-local retry context, and terminal error
publication needing to precede retry wakeup. Those narrow fixes and their
deterministic sibling-drain regression are the last live changes before capture.
This candidate is UNQUALIFIED and broader OP4 remains open.

The next selected mutation correction is TRL InsertFromHash allocation refusal:
current initial allocation/reallocation return-zero branches can leave a bitmap
bit set and silently return after dropping the route. Preparation verified that
the actual allocator preserves the old handle on return-zero. Defer bitmap
publication until successful insertion, make chunk lock/pin ownership unwind-safe,
and propagate terminal ENOMEM after joining all accepted batch lanes. Earlier
chunks and route witnesses can already be published, so whole-call rollback or
retry is not valid. Keep this work separate from v11's frozen source. No new
worker thresholds, allocator mode, or routing settings are authorized.

At 2026-11-05 05:56Z the combined v13 candidate is ready for capture. FamilyMutex
notifies only armed administrative waiters on every family lease release;
Create/Drop/Checkpoint and post-Prepare ingest use cancellation-aware exclusive
admission, safe atomic checks before locking, and registry/write checks afterward.
The new fixture exercises already-latched and waiting-before-fault arrivals,
normal successful Flush unlock, prepared-ingest cleanup, and Close retaining the
actual in-flight write buffer until completion. First-ever transaction activation
remains open: its existing exclusive activation must still drain writers that
entered before key tracking. A separate Flush lifetime lease is under bounded
review to remove that dependency without changing transaction semantics.
qualify-native-v13.py will run 24 focused Release/ASan cases, 23 native TSan,
then complete registered suites with documented exclusions and a separate exact
private-stack RPC TSan recheck. Failure artifacts and input seals are retained
for every outcome. No v13 execution or pass is claimed by this source checkpoint.

V13 captured 2026-11-05T05:57:08Z, 4102 files, manifest
27c038fbddc43ece077f468a515c2732ac87c29f954d35d8b81ebd99c2833794.
Its Release core compiled but the focused build failed: test_trl_read_failure
passed a const uint64_t pointer to mutable PutHashBatch. No tests executed.
native-v13-release retains failed status, logs and PASS final input seals;
session81316 was reaped exit1. V13r1 copies exactly that frozen source with only
the fixture's local hash made mutable. Manifest
43f7400f3d43e880d99a8cd297b55322de906f4e73b5fe93d782ce7299c9d854,
capture 06:00:53Z; all native source is identical. Release is running via
qualify-native-v13r1.py, session98539. Registration is 337 total, 334 allowed;
the later native TSan selection is 332 plus separate two-case RPC qualification.

Live follow-on first-activation fix is source-reviewed, not qualified: Flush and
empty Write/SyncWAL register a cold native-lifetime guard while holding families,
then release the registry lease. Close announces shutdown, obtains exclusive
families, and joins cold guards before native retirement. Completion never needs
families. Actual pre-activation writers retain their existing drain and conflict
tracking semantics; Get and nonempty writes do not touch the cold counter.
Dedicated first-activation and adapted family-admission tests are in progress.
Manual compaction, Drop and admitted mutations retain their family ownership.
Next finite OP4 slice is routing sidecar codec/resource failure: detached witness
consumption prevents whole-operation retry, so terminal owner notification must
precede producer cancellation/joins; buffered full-image I/O retry is preserved.
Remaining inventory op4-remaining-v13-v1 records 547 explicit abort/terminate
sites, including the one opt-in dispatcher, with 546 unconditional sites still
requiring classification/conversion or explicit verification-only treatment.

V13r1 Release focused gate finished 21/24; background_error and the new family
admission regression both passed. Three failures retained unchanged in
native-v13r1-release (final input seals PASS, session98539 reaped exit1):
invariant_policy's batch took the fast active-shard path, trl_insert_failure
aborted in NotifyShutdownIoFailure, and database_result_error proved a second
same-input compaction claim after terminal error. Exact-binary gdb diagnostic
trl-insert-v13r1-abort-diagnostic-v1 captured the flush-worker abort stack; unlike
the earlier attach attempt, launch debugging worked. Binary unchanged, session
48882 reaped exit0; this is diagnostic evidence, not a qualification.

V13r2 captured 2026-11-05T06:12:31Z from frozen v13r1 plus exactly six files,
manifest b6c18f4faddaea1a2fe41a0255ec63095ac109fa30febd1baef3cb392f4ff91b.
Rolling TRLMap construction now passes its native owner (the two other constructor
branches already did); the fixture checks all three. Compaction rechecks terminal
state under the claim mutex before new ownership mutation; its regression holds
two real stale candidates and still requires exactly one output/error. The
governor fixture seals its seeded active generation under the held lock, proves
no WAL admission, then requires Corruption before unlocking. The sixth file is
the immutable internal TRLMap owner accessor used by the ownership assertions.
No cold-lifetime or sidecar work is included. Release running through
qualify-native-v13r2.py, session3888; later modes require its passing predecessor.
Do not run superseded v13/v13r1 sanitizer or RPC scripts.

The separate cold-lifetime candidate and both adapted family/new first-transaction
fixtures are now source-reviewed and frozen for a later gate. Live CMake registers
first_transaction_barrier (axiom_core, wrapped write/pwrite, timeout120). Work
continues on the sidecar codec/resource envelope and ordinary scalar removal
ownership; migration worker containment is a bounded read-only design next.

V13r2 Release completed PASS: focused 24/24 and complete 334/334 (206.09 seconds),
saved test logs clean and final source/controller/external seals PASS. Session3888
reaped exit0 at 06:23Z. ASan/UBSan is running on the exact same frozen source via
qualify-native-v13r2.py asan, session15569. Native TSan then exact private-stack
RPC TSan remain required; no combined sanitizer qualification yet. Prepared
rpc-tsan-v13r2-recheck-v1/script.py SHA
8285a933d702e4bed70e6ebb72fe7e0fd04fdc77d02f54f17bb551a29b473733 and
aggregate-native-v13r2-v1.py SHA
73e4a83694d86bcbb034129643bb6ad077983eecfcca42db337d08cf16ee221a
retain both failures, exact correction history, fixed dependency pins and full
334/334/332+2 membership. Preparation is not execution or a pass.

Later source-reviewed sidecar candidate is frozen, not executed: helper SHA
35c2ff968878cdac2b73f94b76b41cd585a0bd32974652966128a51b5c55c6cd,
test_trl_segment_failure SHA
764cca9cf0a2ca0554fe74c81edf1057a25919e006d533f518c382a670d24f71.
Bound map context is primary; a distinct explicitly supplied invocation owner
also receives terminal error before sibling drain, while unrelated implicit
ambient context stays isolated. Encoded Zstd bounds and allocation failures are
checked before consumption/publication; whole buffered-file rewrites remain.
Cold-lifetime fixture hook clears now occur only after joined Close, preserving
callback storage through native worker shutdown. This fixes a test-only null
argument replacement race without changing the production hook contract.
Current owners: root gates/CMake/checkpoints; durable_sessions ordinary scalar
removal and exact native allocation-origin fixture; c_api_parity width-only ReLa
repack ownership/partial-authority terminal retention; durability_barrier reviews
then one bounded native invariant boundary. No whole-migration rollback or broad
generic exception conversion is authorized by these scoped implementations.

At 2026-11-05 06:49Z v13r2 ASan/UBSan completed with focused24/24 PASS and
full333/334 PASS; replay_bulk alone timed out at180.037 seconds. Session15569
reaped exit1, final input seals PASS. The original failed packet remains intact.
replay-bulk-v13r2-asan-isolated-v1/script.py runs that exact binary and registered
test alone, retaining TIMEOUT180 and the same allocator/environment. It verifies
the complete original334-case membership, all333 other passes, clean sanitizer
logs, source/controller/binary/dependency seals before and after. This is a
diagnostic, not permission to rewrite the original failed full suite or infer a
cause from progress alone. Session67891 is active; no other build/test is running.
Native TSan and exact private-stack RPC TSan remain required. Existing CMake
already applies its established factor6 to TSan test timeouts; no test timeout,
engine setting or benchmark setting was changed for the isolated ASan check.

The later five-path candidate is peer-reviewed and prepared, not executed:
cold Flush/SyncWAL lifetime and first transaction activation; sidecar codec and
owner cancellation; ordinary scalar removal with pinned ownership and accepted
worker drain; width-only ReLa preserving mixed authority plus collector cleanup
after RCU exit; and metadata FD-cache incarnation exhaustion with postcommit
ingest terminal notification. The sidecar fixture final SHA is
c67ae927ea01684f6f1eaf3816af66891e91a413137e07896d0e7a67818cdfa0;
its native metadata checks distinguish provisional markers from published run
metadata. New ReLa fixture SHA
7a08edb095c7a26dd11cdf7019dba6527116ebd3b30b7dde90efdf9e4854002d;
metadata fixture SHA
32f65477ed5a8a06c59cf055449c7cadbb02f9f830450719ee0d7ec4f0224d31.
All five new CTest registrations use separate small correctness profiles.
Root owns all build/test execution and integration. Next finite source reviews
cover dense removal/refresh and published provenance ownership; their findings
do not authorize blanket throws through noexcept or partial rollback contracts.

At06:53:26Z the unchanged-binary isolated ASan replay passed in165.61 seconds,
exit0, final input sealsPASS; session67891 reaped. Receipt SHA
40f4ee5f7c9d2e4a33c0e5001c40b0199aa0c1edb5f0e6368503d875d1b1c526.
This supports a333-original+1-isolated composite, never an all-green original
suite. Versioned continuation scripts are being prepared for the exact v13r2
native TSan and private-stack RPC gates; original scripts/results remain intact.

Later candidate v14 captured4107 files, manifest
5d1cb3978df4c74689a547363aa78aa2a8d3d358df54b5f0cf80f327724f10cc,
and remains UNEXECUTED. V14r1 copies exactly v14 plus one CMake scheduling fix:
ASan replay_bulk RUN_SERIAL, retaining its180-second deadline, workload and all
assertions. It changes no engine/fixture worker or resource settings. Captured
06:54:54Z, manifest
1da8923b36d4656c79baf5dd422fc193faad54fd7814282cdd79c9553499b6e0.
Next source work is separate: dense removal bounds/RAII and published-domain
retirement error ownership. Frozen v14r1 does not include those later edits.

At06:56Z the v13r2 ASan composite executedPASS, receipt
qualification-asan-native-v13r2-v1.json SHA
7e451a8f1fd9c0d2e82bfbed54982fb75ad4a78bea9a32f02ef2bdef708b3d42.
The original FAILED status remains immutable. Native TSan is running via
qualify-native-v13r2-tsan-continuation-v1.py (SHA
fdcb0da9e0fff777e67077fbe5cfc42c36ad17e76cd62188ed5ae26844a6052f),
session76315, with that exact predecessor receipt. Its source/build/test settings
and the existing TSan timeout factor6 are unchanged. Root runs all tests serially
under the benchmark lock. Private-stack RPC recheck and final aggregate scripts
are being adapted before execution; no v13r2 full TSan pass is claimed yet.

## Preserved constraints

No engine or benchmark allocator, worker, memory/cache, routing/FPR, compaction
or storage profile changes. Correctness fixtures remain explicitly small and
separate. No raw-device measurement is running. All source/build/log/report
artifacts stay off /dev/nvme2n1. Independent raw lifecycles require complete
physical reset before/after with identity/empty-start/permission evidence.
Graph and index-heavy relational comparisons remain explicitly deferred.
Never execute database_nowal_rotation; full CTest excludes it and zstd fuzzers.
No commits/pushes requested. Preserve existing repair/foundation work.
