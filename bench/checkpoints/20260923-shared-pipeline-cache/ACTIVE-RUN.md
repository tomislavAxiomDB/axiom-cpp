# COMPLETE: A and B/C/D original-policy evaluations

FINAL2026-09-23T14:09:47Z: B,C,D all completed/PASS; no active benchmark remains.
See BCD-RESULTS.md, BCD-ACTIVE.md final section and campaign RESULTS.md.
Both unnecessary forecast shedding and idle full-generation reservations remain
unfixed; UNRESOLVED-POLICY.md records evidence and intended near-full608MiB
read-only cache behavior. No codechange/commit/push/resize was made in this sweep.
Historical A/B/C/D launch/monitoring notes follow; do not relaunch old runs.

2026-09-23T12:07:15Z: B launched; C/D queued in detached coordinator. See
BCD-ACTIVE.md for identities and parent acceptance. The previous interpretation
below that B/C/D was only a discussion was wrong; the user explicitly corrected
it and requires actual results for all three. Do not stop short again.

Requested shared pipeline / obligatory-floor cache: correctness-qualified and
now measured at5B+1B A. Stopping at the smoke test was premature; the user asked
us to actually run it. Full candidate completed exit0/PASS,07:36:50Z.
The pressure/retention policy is overly aggressive and remains an identified
improvement; this run does not establish a workload ceiling or optimized policy.

Final native qualification completed at 2026-09-23T06:45:42Z, exit0/PASS.
Packet: /home/ubuntu/axiom-shared-cache-smoke.20260923.v0EEjrLf
Unit: axiom-ycsb-native-calibration-shared-cache-v0EEjrLf.service
Runner1122353, native1122380; both absent, unit inactive/MainPID0.

Full candidate launched 2026-09-23T07:01:02Z:

- Packet: /home/ubuntu/axiom-shared-cache-1x.20260923.wgcngt8y
- Unit: axiom-ycsb-postload-shared-cache-1x-wgcngt8y.service
- Runner1123496/startticks55726391; wrapper1123765;
  native1123768/startticks55733375, started2026-09-23T07:02:11Z.
- Qualified binary SHA b157e5b9b7b47359316821c2007b7d92a5edf06cf366745defeba4a4399bccd4.
- 5B fresh load + 1B A, 16/96 clients, 1x11,960,320-byte shards and608MiB pipeline,
  64KiB obligatory floor, sharingON, WALoff, 2.5% target FPR, rolling bottom and
  oversized incoming folding. Direct raw NVMe2, same guarded2TiB scratch range.
- Primary completed control: /home/ubuntu/axiom-fpr-1x-half.20260923.qqjfpyrg.
- Raw predecessor: completed quarter-FPR packet; only its disposable raw DB
  replaced. Root-resident logs/source/results preserved.

Verified inactive/MainPID0, all three tracked processes absent, no raw-device
holders, permissionsroot:disk0660 restored, all manifestsPASS. No stop request,
no unchanged control, no commit/push requested. Preexisting dirty work preserved.

Load3.47056M/s; A1.60176M/s (+1.0% vs half-FPR control); cleanup9.75555s;
HWM8.608761GiB. All2990 sampled joint boundsPASS, terminal loans0. Effective
live non-L0K38, FPR1.7988%. See FULL-RESULTS.md and root packet RESULTS.md.

User asked why gains were small and why capacity was returned without pressure.
Evidence: average loan47.455MiB, zero40% of sampled A time,0.925% page-cache
hit rate;23 forced reclaims cost46.6ms total. Most sampled capacity decreases
occurred without forced reclaim. The250ms advisory net-allocation forecast
double-protects already-reserved growth and mistakes lumpy retirements for
pressure; immediate shrink and delayed regrowth reduce useful retention.
Actual memtable admission already reclaims before granting, independent of
this heuristic. No engine change was made during/after this frozen candidate.

Latest user asked about B/C/D effects, not to launch a sweep. Explained C is
the cleanest stable-cache test; B has fewer updates, D has latest-key memtable
locality. These are unmeasured expectations. No B/C/D run queued/launched.
Next decision should preserve the above limitation: correct the advisory
pressure signal/retention (with batched-retirement tests) and/or explicitly
evaluate requested read-heavy candidates; do not relabel A as a stable608MiB
cache test. All artifacts/code/logs on root; raw DB remains disposable.
