# Completed opt-in graded K=2 candidate

**COMPLETED 2026-09-22T06:49:21Z, exit 0 / validation PASS.** Final result:
3.76364M load/s (+7.43%), 1.56891M A/s (-1.24%), 8.91463s cleanup,
8.10564GiB peak RSS. Total phase time improved 4.36%. Final results, comparison
and analysis are in the run root's `FINAL-RESULTS.md` and JSON reports.
Input/result checksums verified; raw permissions restored; no benchmark active.

Final FPR is 5.9643% vs 3.5683%, with the same configured 5% target and K37.
The actual per-run witnesses explain the difference: candidate large runs were
created earlier and remain K36; control large runs have regenerated to K37.
FC_NOW=0.063 matches observed false candidates=0.062660. This is the existing
temporal-regeneration lifecycle, not proof of missing bits or an instantaneous
5% hard contract violation. The earlier defect inference was premature. The
endpoint does NOT establish equal measured accuracy or cycle-average FPR;
rolling mode may extend debt residence time. No headroom/forced-fold policy
change or new run was made based on this snapshot. Mode stays opt-in.

The authorized initial implementation/test is delivered with measured tradeoffs,
not a universal win. If continuing optimization, retain the routing-work counts
and investigate a specific requested next objective; do not rerun controls,
force bottom work back in, or add fingerprint bits merely to prettify one endpoint.

## Historical run identity and checkpoints

Parent objective: remove singleton-bottom rewrite work without weakening routing,
fingerprint quality, memory bounds or recovery; measure original 608 MiB profile.
Implementation and 30 targeted correctness/recovery/legacy tests pass. Performance
acceptance remains open until the full representative run and comparison finish.

- Result: `/home/ubuntu/axiom-bottom-k2-A-5b.20260922.sch528h3`
- Unit: `axiom-ycsb-postload-bottom-k2-axiom-a-5b-sch528h3.service`
- Started: 2026-09-22T06:15:14Z; load started 06:16:24Z.
- Service PID/start ticks: 399357 / 46811615.
- Native PID/start ticks: 399608 / 46818590; wrapper PID 399605.
- Binary SHA256: `880ce22d36cd23f11d309c70ae9f3adfabaa4e33a202bfe490bb71381ad47360`.
- No stop request applies. Prior stop requests are exhausted and unrelated.

Fresh 5B load / 1B A; WAL off; 16 load / 96 A clients; 64 KiB microcache;
11,960,320-byte per-shard target; 637,534,208-byte pipeline; rolling_bottom=1;
otherwise original control properties/environment. Opt-in only, not pure K=8.
No whole-tree rebuild. No shared YCSB harness changes. No commit requested.

Predecessor Splinter candidate completed/PASS 06:05:59Z. Its disposable database
scratch was replaced at 06:15:23Z; all root results/logs preserved. Raw NVMe2
serial AWS648C7147E0B6DA632, 2 TiB Axiom arena. Detached runner owns benchmark
lock, validates identities, restores root:disk 0660 on exit, and validates final
counts/errors/configuration/telemetry. Never use a bare systemctl stop.

Next: monitor/report each 40-50 seconds using result `progress.py`, check genuine
2->4->8 transitions, then final hashes/validation and `bench/compare_fold_policy.py`
against `/home/ubuntu/axiom-wal-off-A-5b.20260921.iqbcm8b3` (3.50345M load/s,
1.58854M A/s, 7.39883 GiB HWM, load WA ~5.90). Include cleanup, CPU/I/O, routing
BPE excluding/including fences, negative-query FPR and memory-bound checks.
Reject a false win that shifts cost into cleanup or weakens correctness.
Do not launch another Splinter tuning arm before this requested Axiom work.

## Completed load / open acceptance (06:42 UTC)

Load finished: 5B / 1328.50s / 3,763,640 inserts/s, versus control 1427.16s /
3,503,450/s: +7.43%, 98.66s saved. Sampled load reads 2721.22 vs 3167.14 GiB
(-14.08%); writes 3435.01 vs 3901.08 GiB (-11.95%); CPU 26132.96 vs 26779.22
seconds (-2.41%). Full A and cleanup acceptance remains open. At 240s, A has
383,647,168/1B calls at 1.59853M/s. Peak RSS so far ~8.10 GiB vs 7.39883;
this extra memory is the explicitly intended selector/throughput trade, not
a rejection criterion by itself. Keep actual bounds/FPR/recovery checks.

Earlier 2B/3B prefixes (+4.3% / approximately tied) did not establish final
performance. Completed-load counters establish actual net I/O savings; no
claim that all costs vanished or that the old forecast was guaranteed.

Read-only route-work accounting now covers all 980 baseline and 962 candidate
completed-load profiles, including known diagnostic interleaving. Inserts and
removals each fell 18.717B -> 17.975B (-3.96%). Counted packed resident-entry
reads across insert/remove changed 261.135B -> 259.860B (-0.49%); result-entry
writes 258.548B -> 259.654B (+0.43%). Allocation bytes there fell only 1.36%.
These are repeated entries processed, not distinct keys, bytes, or on-CPU
samples. They establish that routing work did not fall in proportion to data
I/O, not a complete exclusive attribution of CPU time. Ordinary promotions
cannot reuse resident routes in the same way the old singleton fold could.

Heartbeat-defined load time below 1M/s: 360s -> 240s; below 100k/s: 240s ->
200s; longest below 100k/s: 60s -> 50s. Near-stalls remain. No claim these
windows alone identify a wait owner. Results and scripts:
`load-comparison-resources.json`, `load-route-work.json`,
`load-windows-final.json` in run root; `route_work.py` and `load_windows.py`
here. Route parser self-tests pass; no engine/harness edits during this run.

Next executable action: continue A monitoring every 40-50s, verify final
validation/hash/cleanup, run full `compare_fold_policy.py`, and record decision.
Do not end at the positive load result before the requested full run completes.
