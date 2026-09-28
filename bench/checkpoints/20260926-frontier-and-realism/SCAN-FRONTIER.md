# Scan-heavy memory frontier: queued successor contract

Question: do the same larger-cache budgets that help point/mixed traffic also
help95%-scan E, and what happens to response latency, scan rows/bytes, CPU and
compaction work? This completes the missing endpoint of the initial cache study;
it is not an extra adjacent control for C or mixed.

Run after the equal-mean variable-record queue, not concurrently. Reuse the
already-qualified cache-frontier binaries/library and helpers; no engine change
or new compilation. One short fresh10M E-shape qualification per engine first.
The cache configurations themselves were qualified by the preceding frontier.
If any prerequisite or correctness/generator gate fails, halt this successor,
preserve the failure and diagnose it. Never stop another benchmark or skip a gate.

Nine fresh5B arms: baseline/intermediate/larger cache point × AxiomON/Rocks/Splinter.
Capacities are the previously declared points: Axiom64KiB/4GiB/8GiB obligatory
floor plus sharing; Rocks64KiB/2GiB/6GiB (shard bits0/6/6); Splinter6/10/14GiB.
Report actual whole-process HWM, not a nominal-RSS cap. Same608MiB Axiom pipeline,
.025FPR, default idle-tail drain, same native/background settings, directIO/WALoff,
16load/96service workers, constant120-byte field,8-byte key,14-byte encoding.
Rocks larger caches couple bytes with suitable sharding; disclose this as before.

Workload E=95% scans/5% inserts, scan length uniform1..100, Zipfian initial loaded
key domain. Five consecutive180s phases at25k/50k/100k/150k/200k offeredtx/s,
independent Poisson arrivals, seed2026092601, bounded65536queue. No artificial
post-load quiescence or reopen between rates. Preserve post-load debt and rejected
inserts; same offered stream does not imply identical accepted mutation history.
The programmed mean94.5M offered operations stays below the historical200M E
operation budget; it is a time/rate curve, not a fixed-count closed-loop result.

Reuse closed-loop E as context, not an exact offered-load control. Plot complete
latency/throughput curves and real memory/I/O/CPU, including failures/rejections,
preparation and cleanup. Scan tx/s must be accompanied by returned rows/bytes;
retain the same scan correctness/EOF and native scan-count checks. Higher cache
points below saturation at200k establish only a lower bound, not their capacity.

This leaves scan-length/mix sensitivity, missing Gets, production-derived mixes,
aging, crash/durability and headline repetitions open. No completion claim.
