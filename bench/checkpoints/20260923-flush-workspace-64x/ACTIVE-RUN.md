# COMPLETED: 64x funded flush workspace

Requested fresh 5B load + 1B workload A + cleanup finished normally
2026-09-23T03:35:21Z. Native exit 0, service success, validation PASS.
See RESULTS.md for the full same-binary comparison and limitations.

Root: /home/ubuntu/axiom-flush-workspace-64x.20260923.4qjz_rki
USER unit: axiom-ycsb-postload-flush-workspace-64x-4qjz-rki.service
Tracked start 03:06:59Z; runner 979891/start_ticks 54322124.
Native 980057/start_ticks 54329096, wrapper 980054; load started 03:08:09Z.
Service inactive/dead, all tracked PIDs absent, raw device closed and
permissions restored root:disk 0660. No stop request applied to this run.
Historical stopped-old-32x authority is exhausted and MUST NOT be reused.

Exact same binary as completed fixed 32x:
b97845e6dee10ac3d87b5508da10baeafd50a962842d5c6bfc75943bb5200652
Base a2de03a plus archived uncommitted reserved-flush-workspace patch.
No C++/harness/host changes for this arm. Both budgets 64x:
765460480 bytes/shard (730MiB), 40802189312 bytes pipeline (38GiB),
adaptive 32 to 16 shards, 16 load / 96 A clients, WAL off, 64KiB microcache.
Raw /dev/nvme2n1 serial AWS648C7147E0B6DA632, guarded 2TiB disposable scratch.
Rolling bottom / oversized-incoming ON; no RSS cap or profiler.

Final load 5.42031M/s (922.457s), A 1.65751M/s (603.313s), cleanup 105.796s.
Total 1631.566s versus 32x 1422.72854s: 208.83746s / 14.6787% more elapsed.
Load +2.50%, A -22.45%; final kernel HWM 45.655941GiB versus 26.646324GiB.
Whole CPU +9.83%, device reads +11.25%, writes +14.43%.
The 495GB-planned-input bottom merge overlapped A for 210.161s.
A recovered to 2.4025M/s in a clean 60s post-merge window; that is not the
official full-A rate. Cleanup contained an 83.208s, 237GB-planned-input merge.
Final geometry differs materially; do not claim an identical-work comparison.

Final live runs: L0 run8 919186 entries; tier1 run32 114561405;
tier2 run40 1619431758; bottom run49 3386074656. All live fingerprint K37,
global K37, no K lag. FPR 3.5683% vs 32x 5.3123%; routing 10.217945 bits
per physical entry excluding fences vs 11.190370. Better final compactness
does not negate the measured full-cycle slowdown. No TRL-file access/reopen.
Oversized policy claims/commits 0/0; no speedup attributed to that policy.

105/105 observed admissions parallel, 104 above old 512KiB, zero fallback;
required <= owned allowance. 15 complete transient profiles, zero violations.
Pipeline peak exactly 38GiB; no live reservations or immutable sets at exit.
Existing 19 engine gates reused; 2 runner tests passed.
Input/manifest/completed-results hashes verified; post-run artifacts in
analysis-results.sha256. Full source/binary/results are on root, not local NVMe.

This requested 64x measurement is complete. No additional run is queued.
No commit/push requested or performed. Underlying admission/compaction windows
remain unresolved; the workspace fix removes only the observed serial fallback.
Current parent scope was the requested 64x comparison, not another unbounded
optimization campaign. Preserve these identities and facts in future handoffs.
