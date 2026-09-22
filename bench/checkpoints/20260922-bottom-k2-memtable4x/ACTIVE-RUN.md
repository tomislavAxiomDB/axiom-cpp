# Completed: rolling-bottom, BOTH memory settings at 4x

## Final checkpoint, 2026-09-22 08:15:40 UTC

EXITED / exit0 / validation PASS / raw permissions restored, input/manifest/
completed hashes verified. Load **4.61338M/s**, A **1.78334M/s**, cleanup
**9.78964s**, whole-process RSS HWM **9.40116GiB**. Against 8x/8x: load -1.83%,
A -4.37%, HWM -22.84% (2.78249GiB saved), total load/A/cleanup +42.91904s.
Result/FINAL-RESULTS.md and comparison-vs-rolling8x-baseline.json contain full
evidence. Endpoint FPR **6.7276% vs 4.7296%**, explained by older K35/K36
witnesses with unchanged global/field K37; do not claim equal actual accuracy.
257 complete transient profiles, no incomplete lines or violations; all
pipeline reservations finish at zero. No engine/config change during run.

User has now requested **2x for BOTH settings next**. Continue preparing and
running that fresh 5B load + 1B A candidate with this exact completed run as raw
predecessor; no stop request applies. Preserve all 4x evidence on root. Root
free ~791MB is below the unchanged launch floor once another binary is copied;
reclaim byte-identical frozen executable duplication without deleting logs or
changing paths/checksums. Do not weaken the disk-space guard. Historical
RUNNING snapshots below do not mean this 4x run remains active.

## Latest checkpoint, 2026-09-22 08:08 UTC

5B load completed in **1083.80s at 4.61338M inserts/s**: 1.83% slower than
8x/8x (1063.92s, 4.69960M/s), 19.88s longer. A started **08:06:09 UTC**;
at 100s, 178,536,294/1B operations, 1.785M/s cumulative, 1.808M/s latest minute.
RSS HWM so far **9,857,828KiB = 9.40116GiB**, not the final peak yet.
No stop request. Keep monitoring A and cleanup; do not end at load completion.

Saved result JSONs: load-windows-vs-rolling8x.json,
load-route-work-vs-rolling8x.json, load-resources.json. Load device reads
2108.394GiB, writes 2850.860GiB, CPU 24905.14s; enclosed sample coverage
1083.014/1083.80s. Ignore raw millisecond-derived device_weighted_queue, which
can wrap; final comparison excludes it. All 239 emitted load route profiles
accepted (control 122): output/inserted/removed routes 14,104,687,496 vs
13,905,357,592 control. Near-zero heartbeat time (<100K/s) 190s vs 170s;
longest stretch 60s vs 110s. Two depth appends and empty-tier regrades have
reached 8/8/8/4/2. Existing full-L0 Put gate remains unchanged, not fixed.

Parent request: measure the effect of reducing both memtable size and pipeline
budget from 8x to 4x original. User explicitly corrected a pipeline-only
interpretation BEFORE any candidate launch. Never revert to 8x memtables.

- Result: `/home/ubuntu/axiom-bottom-k2-memtable4x-A-5b.20260922.qface_sk`.
- Unit: `axiom-ycsb-postload-bottom-k2-memtable4x-axiom-a-5b-qface-sk.service`.
- Started: 2026-09-22T07:46:56Z.
- Service PID/start ticks: 470660 / 47361769.
- Native PID/start ticks: 470854 / 47368736; wrapper PID 470851.
- Load started: 2026-09-22T07:48:05Z.
- Binary SHA256: `880ce22d36cd23f11d309c70ae9f3adfabaa4e33a202bfe490bb71381ad47360`.
- No stop request applies. Do not inherit any historical stop request.

Fresh 5B load then 1B A, WAL off, 64KiB point microcache, 16 load / 96 A clients.
Memtable target **47,841,280 bytes/shard** (45.625MiB); pipeline
**2,550,136,832 bytes** (2432MiB). Both exactly 4x original, half the previous
8x/8x settings. Rolling-bottom, FPR policy and all other config/environment
unchanged. No engine/source change or shared-harness edit.

The exact-config mutation test passes, including rejecting 8x in either field,
wrong rolling mode, WAL activity/policy and wrong cache slots. The same frozen
binary's source and 30 prior passing engine gates were copied, not rebuilt.
Frozen input and predecessor hashes PASS; runner diff inspected: only labels,
both memory args and exact validator expectations changed. Root free after
launch 819,642,368 bytes; monitor space, never delete logs/results.

Control/exact predecessor:
`/home/ubuntu/axiom-bottom-k2-memtable8x-A-5b.20260922.gonlbvju`, completed
07:35:13 UTC exit0/PASS, prior service 451130/47123400 and native
451366/47130366, unit inactive. Full load 4.69960M/s, A 1.86484M/s, cleanup
11.25760s, RSS HWM 12.18364GiB. Its source, raw logs, final comparisons and
analysis checksums remain intact on root. Only its scratch DB was replaced:
discard/format completed 07:47:05 UTC, fresh_header PASS. Raw NVMe2 serial
AWS648C7147E0B6DA632, 2TiB Axiom arena. Runner owns benchmark lock and restores
root:disk 0660 on exit; never use an unguarded systemctl stop.

Runtime AXIOM_CONFIG confirms both exact 4x byte values, rolling_bottom=1,
WAL disabled, and cache 65536 bytes / 16 slots. At 20s, 138,046,069 records;
6.902M/s is an early prefix only, not the full-load result.

Next: keep monitoring through
all 5B + 1B A and cleanup with 40-50s user updates. Report completed operations
and cumulative/recent rates. A short window does not establish the result.
On completion validate hashes/exit/memory bounds and compare using
bench/compare_fold_policy.py with the completed 8x rolling control. Save full
CPU/I/O, HWM, latency, routing BPE excluding/including fences, actual endpoint
FPR, cleanup and low-write-window analysis. Record losses or gains honestly;
this experiment changes the memory operating point, not the engine's rules.

Known unresolved issue unchanged: full L0 can hold Put admission at roughly
320/s for 16 clients (50ms gate) despite available memtable headroom while
downstream merges run. Prior evidence is in control/STALL-NOTE.md. No fix was
included in this candidate; do not claim the pipeline change removed the gate.
