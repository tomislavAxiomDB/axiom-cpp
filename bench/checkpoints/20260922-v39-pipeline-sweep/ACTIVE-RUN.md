# Active V39 memory sweep

## COMPLETE — verified 2026-09-23T01:03Z

The requested parent task is complete: 1x, 4x and 8x each finished a fresh 5B
load + 1B A, compared with the existing 2x. Implementation is committed as V39
e27b360. Final results are in RESULTS.md and comparison.json beside this file,
also copied to /home/ubuntu/axiom-v39-sweep-continuation.xx2oxkev/.

Continuation state COMPLETE at 2026-09-22T23:40:19Z. Its controller and all child
units are inactive, their exact original PIDs absent. Raw /dev/nvme2n1 is closed,
root:disk 0660. No stop request or outstanding benchmark exists. Do NOT relaunch
or resume anything from the historical instructions below.

Final 4x: load 4.60981M/s, A 1.78080M/s, RSS HWM 9.416229GiB, FPR 5.8357%.
Three LIVE runs retain fingerprint K36 versus global K37; others are K37.
Final 8x: load 4.60337M/s, A 1.83905M/s, RSS HWM 12.213825GiB, FPR 3.5683%,
every live run K37. Neither 4x nor 8x invoked the oversized fold. No claim that
this policy caused those speedups, or that it eliminates all fingerprint lag.
No extra compaction or engine change was made to improve a final measurement.

4x ended 23:11:25Z; runner885587/ticks52736196, native885792/ticks52743250.
8x started 23:11:38Z, ended23:40:06Z; runner907012/ticks52909986,
native907139/ticks52916951, wrapper907136; unit
axiom-ycsb-postload-v39-8x-axiom-a-5b-20260922-b076c5df.service.
Both native/service exit0, validationPASS, permission_restorePASS. All original
and analysis manifests verified. 1x's separate checker correction remains
explicit; original failure artifacts have not been overwritten.

Evidence limitation: 8x historical merge ledger cannot reconcile one input
population because flush-event history is incomplete. Saved in
runs/8x/merge-work-ledger-gap.json; no full per-input work aggregate claimed.
Independent CPU/I/O/HWM/throughput/FPR and final native-width/population checks
remain valid. No database reopen was used for any analysis.

Remaining policy limitation, NOT unfinished sweep work: 4x has one-bit live K
lag and FPR above the nominal 5% target. A separate implementation change would
need explicit scope and its own correctness/performance acceptance criteria.

---

Historical checkpoint notes follow; they are not current execution authority.

CURRENT AUTHORITY (updated 2026-09-22T22:43Z):
/home/ubuntu/axiom-v39-sweep-continuation.xx2oxkev/campaign-status.json
Continuation USER unit axiom-ycsb-v39-pipeline-sweep-5b-20260922-b076c5df.service,
started 22:42:33Z, controller PID 885537. Active arm 4x, USER unit
axiom-ycsb-postload-v39-4x-axiom-a-5b-20260922-b076c5df.service, result
/home/ubuntu/axiom-v39-sweep-continuation.xx2oxkev/runs/4x, started 22:42:40Z,
runner PID 885587/start ticks 52736196. Native PID885792/start ticks52743250,
wrapper885789; load started22:43:50Z. Executing binary hash verified, fresh replay
0 files/hashes, exact4x both memory budgets, WALoff/cache65536/policyON verified.
No stop request applies. 8x is queued automatically after validated 4x.

1x is COMPLETE, native exit0, ordinary summary PASS, corrected policy PASS.
Its original service exit1/validationFAIL are retained: the frozen checker
counted seven untouched pre-allocation retries as missing commits. The old
controller halted normally on that postprocessor failure at 22:41:43Z. The new
packet preserves a separately hashed predecessor-revalidation.json, requires
unchanged original evidence and exact inactive identities before scratch reuse.
No native rerun or engine change occurred. Source/tool commit 6e1329d.

1x final: load 3.47983M/s (1436.85s), A 1.59075M/s (628.633s), cleanup7.50786s,
RSS HWM7.891380GiB, FPR3.5683%, routing11.131459BPE excluding fences.
Every LIVE run K_eff37 == K_GLOBAL37. Original result remains in the old root
runs/1x; comparison-vs-2x.json, geometry.json, merge-work-ledger.json,
live-run-effective-k.json, oversized-fold-audit.json, load-device-bandwidth.json
have been generated from preserved logs. One disclosed historical allocation
proxy; no missing lineage or rejected profiles (1033 jobs,1032 route profiles).
Load wrote3874.508GiB vs2x3308.694GiB (+17.1%), read3142.730GiB.

NEXT: monitor the continuation every40-50s; verify new native identity/config;
let 4x and 8x finish with their normal cleanup/validation, then generate the
four-point comparison and commit final checkpoint. Earlier launch details below
are history, not the current active authority. Do not re-prepare or relaunch 1x.

User objective: complete fresh 5B load + 1B workload A at 1x, 4x and 8x BOTH
memtable/pipeline sizes under V39, compare with the completed 2x point, and commit
the implementation. Commits completed: e27b360 (V39 implementation) and bb5a2cc
(sweep tooling) on perf/rolling-oversized-incoming. Main untouched, no push asked.

Campaign root: /home/ubuntu/axiom-v39-pipeline-sweep.20260922.i_0w_yek
Controller user unit: axiom-ycsb-v39-pipeline-sweep-5b-20260922-047fd06a.service
Controller started 2026-09-22T22:05:46Z; PID 836569; start ticks 52514789.
Live authority: campaign-status.json in the campaign root.

Order: 1x -> 4x -> 8x. Children are separate tracked services. The controller
checks exact completed identity, validation, permissions and hashes before a
successor; failed/ambiguous arms halt the queue and preserve evidence. No retry.

Initial active arm: 1x
- Result: campaign root / runs/1x
- User unit: axiom-ycsb-postload-v39-1x-axiom-a-5b-20260922-047fd06a.service
- Tracked started_utc: 2026-09-22T22:05:47Z
- Service PID 836605, start ticks 52514874
- Native PID 836789, start ticks 52521839; wrapper PID 836786.
- Fresh load started 2026-09-22T22:06:56Z after the retained fresh-format proof
  and 60-second quiet interval. Executing binary hash was verified through /proc.

No stop request applies to this campaign or any of its children. The old
19:51:26Z stop request applied only to abandoned ucv4han1, never these launches.
Any future stop must bind the then-active child status path, unit, PID and request
time and use the copied stop_tracked_ycsb_run.sh, not a bare systemctl stop.

Measured binary SHA256:
3d1b151679abe9ce436c44e9112275d87b868891b82e231d8287280d4148fc74.
Source snapshot commit bb5a2cc49d26645e4fbb2412b9296fed4edeabd1; engine commit
e27b36054ff116625be8439878b0e88d2f77d7bb. The same tested binary is hardlinked in
each packet. 16/96 clients, WAL off, 64KiB micro-cache, no extra profilers.

Next: keep monitoring the active child with its progress.py every 40-50 seconds,
report phase/completed operations/cumulative and recent rate, and let the
controller advance only after verified completion. After each arm, use preserved
logs to obtain final live-run effective fingerprint K vs K_GLOBAL (exclude empty
IDs), FPR, routing BPE, HWM, CPU/device work, latency and load/A/cleanup. A zero-fold
arm is valid if no eligible ratio occurred; do not force compaction or claim zero
lag in advance. The 2x qg94hep9 result is already complete, do not rerun it.

All inputs, source snapshots, executable, run logs and results are on root.
Disposable raw scratch from the exact verified predecessor can be reformatted by
the guarded child only. Root headroom was recovered by losslessly compressing one
unused RocksDB .a build artifact; no results or source were removed.

## Update 2026-09-22T22:31Z

1x native load completed: 5B / 1436.85s = 3.47983M/s. Workload A is active;
65.136M / 1B at 40s, 1.628M/s. Native identity remains 836789 / 52521839.

The frozen postprocessor has a proven retry-counting bug: eight identical claim
prints precede a single allocation and commit (seven untouched retries). The
source prints claims before settling source migration / output preparation,
both of which may release an untouched claim. No engine failure is observed.
DO NOT edit the live packet. Expect original validation=FAIL/exit=1 after the
native success if this is still the only issue, and the original queue HALTED.

Checker/tool-only commits: 3c68d81, a933920, 6e1329d. Eleven tests pass, including
rejection of native failure, canonical proof roundtrip and unchanged runner
guards. Engine remains exactly e27b360 / the same binary SHA above.

Next executable action AFTER the native benchmark and original controller exit:
`python3 -B bench/checkpoints/20260922-v39-pipeline-sweep/continue_sweep.py --prepare /home/ubuntu/axiom-v39-pipeline-sweep.20260922.i_0w_yek`
Run that from this worktree. It refuses any failure other than the exact proven
checker error, requires native exit0 + ordinary summaryPASS, and preserves all
original files. It creates a separate root packet for ONLY the remaining 4x/8x.
Inspect its printed root/unit, then launch a USER systemd Type=exec --collect
service with that unit invoking `python3 ROOT/continue_sweep.py --run` (no stop of
old controller/benchmark; both must already be inactive). Track its new live
campaign-status.json and exact child identities. Keep original 1x checker
failure visible alongside the supplementary revalidation, never relabel native
or service exit status. Finish all arms and their live-K/FPR/resource analysis.
