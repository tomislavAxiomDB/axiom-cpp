# Static mixed traffic and current-loader controls

Parent: comprehensive evaluation authorized2026-09-23. The written plan and
ACTIVE.md track all later stages; completing this queue does not finish it.

Question: what happens when all five YCSB operation classes run together, and
what is the sharing-on/off difference with the CURRENT loader? Old E/F baselines
cannot answer the latter. User authorized the proposed plan including controls.

No engine or common-driver changes in this stage. Reuse binary SHA256
124572f07efedae7ad9dc9fa1d5a1d0cb050d850b3aa493011151fe618674174 with its frozen
source,38gates and sanitizer qualification. New artifacts only configure profiles,
validate logical accounting, check sharing-off explicitly and track the queue.

M1:50% point Read,20% Update,10% new Insert,10% client RMW,10% Scan; Zipfian,
uniform scan length1..100. RMW is the existing Read/Update sequence, one logical
transaction without an atomicity guarantee. At completion, extra wrapper calls
above native Run operations equal the number of RMW transactions exactly.
Subtract those from READ and UPDATE to recover pure operation counts. Every
failed call remains a validation failure. Do not invent end-to-end RMW latency.
Mid-run M1 transaction estimates divide calls by1.1 and MUST be labeled estimates;
native final throughput/counts are exact. E/F progress retains exact accounting.

Run order: qualify-M1-on/off(each10Mload+20Mtransactions), M1-on/off(eachfresh5B+
1Btransactions), E-off(fresh5B+200M), F-off(fresh5B+1B). All16load/96workload,
608MiB pipeline,64KiB obligatory cache, WALoff,targetFPR.025,currentrollingbottom
and oversizedincomingfold. Existing repaired E/F sharing-on results provide the
initial same-loader controls; repeated headline trials remain a later stage.

Preserve all original raw-device serial/capacity/mount/holder/lock/permissions,
process identity/start-tick, predecessor manifest and native validation guards.
Only explicit10Mqualification or5Bscale allowed. No retry/restart/stop authority.
Advance only after native exit0, exact counts, no read/scan errors, joint bound,
protected floor, workspace/fold checks, terminal drain and restored permissions.

All new inputs and output artifacts remain on root EBS. Root capacity was freed
by lossless compression of3inactiveAugustperf captures; decompressed hashes match
all original bytes. Archive record:
/home/ubuntu/axiom-eval-evidence-archive.20260923.lGvBJaji/archive.log.
Redundant raw copies are on NVMe, but root .gz files are sufficient to restore.

Acceptance: both qualifications pass before any5Barm; complete all four full arms
with resource/latency/cache/topology analyses and candid comparison limitations.
Failure rejects that run/candidate only: diagnose, correct tooling or engine only
as supported by evidence, qualify, and continue the authorized parent objective.
