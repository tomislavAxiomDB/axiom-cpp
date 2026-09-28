# Close-time optional admission — verified 2026-09-25

## Representative 5B result — complete and validated

At 2026-09-25T04:17:07Z the requested fresh 5B load plus 1B mixed/sharing-OFF
test completed. Full report and immutable evidence:
`/home/ubuntu/axiom-close-m1-off.20260925.0ci6i5wg/RESULTS.md`.

| Metric | Previous OFF h33245gg | Close-fix OFF 0ci6i5wg |
|---|---:|---:|
| Load inserts/s | 3,630,760 | 3,572,510 |
| Mixed logical tx/s | 431,692 | 440,241 |
| Cleanup seconds | 80.6138 | 7.69942 |
| Mixed including cleanup tx/s | 417,175.307661 | 438,754.400476 |
| Whole-process RSS HWM GiB | 7.933037 | 7.914658 |
| Workload CPU us/tx | 39.769870 | 39.308780 |
| Measured negative-query FPR % | 2.3345 | 2.3350 |

Same frozen runner/settings: 16/96 clients, 608 MiB pipeline, fixed 64 KiB
cache, sharing OFF, WAL off, target FPR 2.5%. Cache borrowing stayed zero.
Independent random streams and resulting topologies, not paired-seed trials:
the foreground +1.98%, inclusive +5.17%, and load -1.60% are observations,
not a statistical or close-gate-caused foreground speedup claim.

Close acceptance PASS: 270 optional admissions before close and zero after;
no cleanup compaction I/O. The required final flush wrote 25,796,608 bytes
(24.6015625 MiB). Native exit0, exact counts, operation/error, memory/workspace
and route-population checks PASS. All complete emitted transient profiles had
zero violations; one incomplete profile and five missing historical input-log
records remain disclosed in the reports. Final non-L0 populations agree with
native routing; reconstructed live TRLMap K37/38, global K38. Routing memory
is 10.935671 bits/physical entry excluding fences.

Permissions restored root:disk0660 at04:16:57Z; native validated completion
04:17:01Z; reporter COMPLETE04:17:07.955605Z. Both tracked services are inactive,
MainPID0. Input, manifest, completed-results, analysis-results and predecessor
SHA256 checks PASS. No engine/helper/config/build changes during measurement;
no new control, stop, retry, successor, commit or push.

## Historical launch record

Update03:14:29Z: representative test now RUNNING, not just proposed.
`launch.json` binds fresh5B +1B mixed/sharingOFF to
`/home/ubuntu/axiom-close-m1-off.20260925.0ci6i5wg`, detached benchmark unit
`axiom-ycsb-eval-static-close-5b-off-0ci6i5wg.service` and automatic reporter
`axiom-ycsb-eval-static-close-report-0ci6i5wg.service`. Runner3376346/ticks71647089.
The exact previous runner is unchanged; same608MiB/64KiB/16-96/WALoff/.025
settings, new qualified40152fdd...3366f engine. Existing h33245gg is the control;
no new control/retry/successor. Monitoring continues through cleanup/validation.
Prior implementation-only completion status below is historical.

User request: no new optional work admitted during close. This fixes the
lifecycle boundary exposed by the completed v10 mixed sharing-off run; it does
not change the active-workload scan policy. The 5B result above now verifies
this lifecycle change at the requested scale.
No commit or push was requested or performed. Existing dirty v10 work is retained.

## Contract and implementation

`Database::BeginShutdown()` irreversibly closes optional compaction admission for
this instance. The flag is published under `compacting_mutex_`, the same mutex
used to recheck eligibility and claim both optional disk folds and voluntary L0
generation closes. A stale topology/L0 plan therefore cannot cross this boundary.
The mutex is released before any I/O, ownership wait, flush or join.

`Shutdown()` calls this first, before stopping the cache thread or forcing the
final flush. The Axiom YCSB adapter also calls it at last-owner Cleanup entry,
before telemetry and sampler joins. No shared YCSB driver changes were made.
The caller must have stopped foreground clients, as the adapter does; this is
not a new concurrent-write/close API contract.

Already-claimed jobs retain their publication, reader-drain and reclamation
obligations. Required final flushes and tier promotions still run. The separate
worker-stop flag is not set early. Ordinary ForceFlush does not close admission.
The gate resets on construction/reopen, is not persistent, and changes no tier
capacity, routing bits, FPR policy, cache budget or memory reservation.

This prevents *new* optional close-time merges, not the cost of finishing a
merge claimed before close or the cost of required durability work.

## Verification

`qualify.py --attempt 2` rebuilt the engine, adapter and all selected test
executables, then passed **53/53 gates in 195.04s**, with source hashes unchanged.
The focused close test separately passed in 3.84s. See
`qualified-close-attempt2-{result,sources}.json` and the corresponding logs.

New `close_optional_compaction` fixtures exercise:

- A real Shutdown held on final-flush ownership while strong scan pressure stays
  eligible: no new sibling compaction; workers remain available to drain.
- Stale voluntary L0 plans rejected after BeginShutdown, with required full-L0
  promotion still succeeding.
- A previously admitted sibling merge held by an old-reader lease: close waits
  for that lease and finishes the job rather than canceling it.
- Sharing off/WAL off and sharing on/WAL on; final insert/overwrite visibility
  after reopen; mandatory pipeline reservation release and route-memory bounds.

Attempt1 passed52/53, including the new close regression, but the older
rolling_sizing test reported "sizing drain stalled" before Shutdown. Preserve
that failing log. The instrumented full test subsequently passed under gdb.
Its polling helper contained an independently reproducible bug: after observing
true it sampled a volatile predicate again and could return false. The retained
`poll-reproducer-before.log` shows first=1, final=0, elapsed_ms=1 for a
deterministic false/true/false sequence. Both affected test helpers now return
the successful observation, with always-run deterministic guards. No deadlines
or engine/model/lease/memory assertions were weakened. This establishes the
helper defect, not the exact unrecorded interleaving of the original failure.
The entire suite passed after this correction; no production behavior was
changed to accommodate the failing test.

## Native adapter checks

Both checks used the rebuilt native YCSB adapter, unique directory-backed NVMe
fixtures,100k load inserts and200k logical E transactions,4 load/8 workload
clients,8MiB pipeline/96MiB resident budget,64KiB mandatory cache,sharing on,
WAL off. Inputs are in `native-smoke.properties`. These deliberately small
checks are not comparable to the 5B benchmark or its memory footprint.

Production-governor check (`native-governor-smoke.log`): add
`axiom.trlmap_governor_fill=0.785` and `axiom.align_small_records=true`.
Exit0;189,905 scans plus10,095 inserts; all read/scan/database/decode errors0.
Five optional admissions before Cleanup and zero afterwards. Cleanup had zero
compaction read/write bytes and completed the final partial flush (221,184
write bytes). Governor settled after400ms; total adapter cleanup0.607641s.
Fixture: `/mnt/nvme1/axiom-close-adapter-governor.EcffCK`.

Earlier default-fill-disabled check (`native-smoke.log`): exit0; same admission
property and zero operation errors, but the independent post-Shutdown routing
telemetry wait hit its120s limit (cleanup120.303s). Do not count it as a settled
routing qualification. A pre-existing non-governor telemetry edge is visible in
code: DrainLazyWidenMigration marks the governor unsettled, while the normal
end-of-pass settled refresh runs only for positive governor fill. This separate
issue was recorded, not fixed or concealed by changing the close admission gate.
Fixture: `/mnt/nvme1/axiom-close-adapter-smoke.9IgTzS`.

All logs, properties, samples, manifests and this checkpoint are on root EBS.
Build and disposable database fixtures are on NVMe. Neither the raw benchmark
device nor previous result databases/binaries were modified. The old frozen
mixed-off binary SHA remains
`ac433c1dd11fb631fe87ca43c4e233628657960b8f8a8b81bf8918ca0bbb2796`;
the newly qualified binary SHA is
`40152fdd419176f6c6fa505a1a33c36aa39fd32ab316c718c5b1a2974103366f`.

## Remaining scope

This close-admission correction is verified, including the completed 5B result
above. No benchmark, test process or automatic successor remains running.
The comprehensive evaluation remains open in
`../20260923-comprehensive-evaluation/ACTIVE.md`; this checkpoint does not mark
that larger matrix complete. The disabled-governor telemetry flag is a recorded
separate follow-up, not an outstanding close-admission failure.
