# COMPLETED: rolling-bottom with 2x memtables AND 2x pipeline

**Completed 2026-09-22 08:53:03 UTC**, exit0 / validation PASS. Full 5B load
4.14743M/s (1205.57s), 1B A 1.69128M/s (591.269s), cleanup 8.23384s,
RSS HWM 8.243297577GiB. Service inactive/MainPID0; device root:disk0660;
input, manifest, predecessor and completed checksums verified. No stop request
was issued; no process was killed. No new run is queued. User's requested
2x/2x point and comparison are complete; do not relaunch or modify the engine.

Final four-setting reports and FINAL-RESULTS.md saved under the root below.
Actual 2x FPR is 9.4415%, false candidates .100364, BPE10.473074298 excluding
fences. Global/field K37, old deepest witnesses K35 over 2.87963B entries;
FC_NOW=.101 matches measurement, pending/drift zero. Not equal-actual-FPR
comparison; no fingerprint-policy change. 513 complete profile bounds checks,
zero incomplete or violations. Pipeline peak at budget, all reservations zero
at finish. 2x vs 1x: +10.20% load, +7.80% A, +.13766GiB HWM, subject to that
accuracy caveat. 4x/8x remain faster with higher HWM. Raw 2x DB remains intact.

Historical launch/progress notes follow ("still running" statements below
are superseded by the completed state above).

Parent objective: map the requested 2x/2x point after completed 1x, 8x and 4x.
Do not stop at launch or an early throughput window. Finish fresh 5B load + 1B
A + cleanup, verify and save comparison with existing controls. No new control.
User clarified during monitoring: this is a throughput-versus-memory experiment,
not an attempt to eliminate the existing admission stall mechanism. Report slow
windows as contributors to the result, not a failed acceptance criterion.

Load completed: 5B / **1205.57s / 4,147,430 inserts/s**, +10.20% vs rolling
1x, -10.10% vs rolling 4x, -11.75% vs rolling 8x. A started **08:43:02 UTC**,
still running with 96 clients. Do not stop at the completed load. Peak RSS at
08:44:16 was 8,643,724KiB (provisional whole-process HWM, not a final result).
Saved load-resources.json, load-windows-four-settings.json and
load-route-work-four-settings.json under the result root. All 478 completed
load route profiles parsed; load device read 2516.195GiB / write 3270.124GiB,
summed CPU 24555.36s over 1204.741831s enclosed sample coverage. Final report
must still include full A, cleanup, HWM, latency, BPE/FPR and validation.

- Result: `/home/ubuntu/axiom-bottom-k2-memtable2x-A-5b.20260922.iklidnrm`.
- Unit: `axiom-ycsb-postload-bottom-k2-memtable2x-axiom-a-5b-iklidnrm.service`.
- Started: 2026-09-22T08:21:47Z.
- Service PID/start ticks: **493834 / 47570892**.
- Native PID/start ticks: **494026 / 47577858**; wrapper PID 494023.
- Fresh format finished **08:21:56Z**, fresh_header PASS; load started **08:22:56Z**.
- Binary SHA256: `880ce22d36cd23f11d309c70ae9f3adfabaa4e33a202bfe490bb71381ad47360`.
- No stop request applies. Never carry a historical stop across launches.

Memtable bytes/shard **23,920,640**; pipeline **1,275,068,416**; both 2x
original. Rolling-bottom on; WAL off; 64KiB point cache; 16 load / 96 A clients;
all other properties/environment unchanged. Exact-config mutation gate passed,
input and predecessor hashes PASS, runner diff inspected. Same tested binary
and frozen source/30-gate evidence; no rebuild or engine modification.

Exact completed predecessor/control:
`/home/ubuntu/axiom-bottom-k2-memtable4x-A-5b.20260922.qface_sk`, finished
08:15:40 UTC, exit0/PASS, unit inactive; service **470660 / 47361769**, native
**470854 / 47368736**. Load 4.61338M/s, A 1.78334M/s, cleanup 9.78964s,
HWM 9.40116GiB. FINAL-RESULTS.md and comparison-vs-rolling8x-baseline.json plus
analysis-results.sha256 saved. Only its scratch raw DB may be replaced by the
new runner; all 4x results/logs/source remain on root. Other controls:
8x `/home/ubuntu/axiom-bottom-k2-memtable8x-A-5b.20260922.gonlbvju`
(4.69960M/s load, 1.86484M/s A, 12.18364GiB HWM),
1x `/home/ubuntu/axiom-bottom-k2-A-5b.20260922.sch528h3`
(3.76364M/s load, 1.56891M/s A, 8.10564GiB HWM).

Root-space handling: verified byte-identical frozen 4x and 8x executables were
deduplicated with hardlinks, preserving both paths/checksums and reclaiming
46,940,160 bytes. New 2x binary is also hardlinked. Never overwrite a frozen
binary in place. No logs/results deleted or moved to NVMe. Root free before
launch ~836MB; unchanged launch floor 768MiB passed. Monitor root space.

Raw target /dev/nvme2n1, serial AWS648C7147E0B6DA632, 2TiB Axiom arena. Runner
owns benchmark lock, proves fresh formatting, waits 60s quiet, restores raw
root:disk 0660 on exit. If an explicit stop arrives, bind status/unit/PID and
request UTC then use bench/stop_tracked_ycsb_run.sh; never bare systemctl stop.

Next executable action: read preparation/status, verify native runtime config,
then poll result/progress.py. Give 40-50s updates (never >60s) with phase,
completed ops and cumulative/recent rates. On completion run
bench/compare_fold_policy.py against 4x, optionally existing 8x/1x as needed;
reuse load_windows.py / route_work.py under the bottom-k2 checkpoint. Verify
exit/hash/CPU-I/O/HWM/latency/routing BPE/FPR and transient reservation bounds,
then save final report on root. Raw device weighted-queue counter may wrap:
use sector/process counters, not that helper field.

Known unresolved issue remains unchanged: full-L0 Put admission can enforce
50ms/client waits even with memory headroom, while downstream merges work.
4x load <100K/s time 190s vs 8x 170s; longest 60s vs 110s. Do not claim the
memory setting removes this gate. Actual FPR differs by regeneration stage:
4x had K35 deepest and mixed K36/37 penultimate witnesses, predicted FC_NOW=.071
matching observed .070683, global/field K37 unchanged. No speculative headroom
or forced fold was added. Preserve endpoint caveats in the 2x comparison.

Runtime config verified after launch: memtable_bytes_per_shard=23920640,
memtable_pipeline_budget_bytes=1275068416, rolling_bottom=1, wal=disabled,
page_cache_bytes=65536 with 16 slots. Proceed with monitoring, not another
preparation/audit. First 10s heartbeat was interleaved with a partition log;
use later complete heartbeat lines, do not manufacture a first-window rate.
