# Independent point-write acknowledgement

The author explicitly requested stopping g4ogsit5 and rerunning without its
global completion barrier at 2026-10-05T21:02:38Z. The guarded stop completed;
FAILED/143 is intentional SIGTERM, permission restoration passed, both service
units are inactive and their recorded PIDs are gone. The stop authority applies
only to that rejected prototype, never to this replacement.

The previous decision/evidence is in `../20261005-semantics-visibility/DECISION.md`.
Its CPU profile attributed 33.59% of sampled CPU to the new completion and
registry mutexes. The source correction removes completed-prefix publication,
per-write slot scans, waiting and broadcasts. An ordinary Put/Delete now enters
admission, announces its per-writer reservation, writes WAL/memtable as before,
clears its memtable hazard, clears its reservation and returns. Registration
takes a mutex once per thread/domain; subsequent record completions do not.

Reclamation still scans outstanding reservations before memory/run coverage.
A delayed older writer therefore protects a tombstone without delaying a newer
write's acknowledgement. No per-key memory or TRLMap representation/bound changed.
Atomic batches and snapshot reads remain unavailable and need their own proven
publication design. This correction does not relax an exposed atomic-batch API.

Focused build/tests-22 passed: write_sequence_domain, database_delete and
database_scan, 3/3 in 10.36 seconds. The Delete test seeds an existing value,
holds an older reservation, requires the newer Delete to finish and be visible,
then checks tombstone coverage through flush, late publication and clean reopen.

Full qualification passed at
`/mnt/nvme1/axiom-semantics-point-qual.20261005.d3xmej5y` (driver log is the
same path plus `.driver.log`): all 52 gates in legacy and paced modes passed,
as did native content/grow-shrink/six-reopen and 10M offered accounting/generator
checks. Artifacts were verified/exported to the same basename under
`/home/ubuntu`. Six stopped-predecessor mutation checks pass. The dry packet at
`/home/ubuntu/axiom-semantics-point-dry.w156ph3b` produces a runner identical
to the established paced runner. No performance claim yet.

ACTIVE candidate root: `/home/ubuntu/axiom-semantics-point-run.20261005.x9lk3szy`.
Native run under `growth.growth-x9lk3szy/runs/axiom-on-growth-x9lk3szy`;
native unit `axiom-ycsb-eval-static-phases-growth-x9lk3szy-axiom-on.service`.
Started 21:14:53Z, service PID 2253476/start ticks 164529482. Native PID 2253646,
start ticks 164536446, wrapper 2253643. Coordinator
`axiom-ycsb-semantics-point-x9lk3szy.service` tracks the full run and reporting.
Binary SHA256: `169a4c6cb81da838a0a1a07e86723fcf1c2d12bb21be0610b7abace3e77c0902`.
Fresh 5B + six 20-minute phases; compare only to existing v4 clr6tdyu/vdpeyybi.
At 21:16:28Z, 103,534,115 loaded in 25.004733s (4.141M/s), an early provisional
observation rather than the completed-load gate. No stop request exists for it.
Preserve the original workload, settings, resource limits and first-2-TiB bound.
M3-M8 remains the parent objective; do not end after this candidate.

Provisional matched 100M-600M load interval, sampled at 21:19:38Z from the
existing phase and CPU/I/O logs (no profile or additional workload):

| Metric | Corrected x9lk3szy | Rejected g4ogsit5 | v4 clr6tdyu | v4 vdpeyybi |
|---|---:|---:|---:|---:|
| Inserts/s | 3,543,181 | 1,668,966 | 3,460,563 | 3,438,750 |
| Native Insert mean, us | 3.334 | 8.562 | 3.354 | 3.480 |
| Process CPU us/insert | 5.770 | 10.205 | 5.747 | 5.777 |
| Kernel CPU us/insert | 1.262 | 4.698 | 1.278 | 1.271 |

The extra synchronization cost has cleared in this early interval. This does
not establish the final load, resource, mixed-workload or M3 acceptance gates.
Exact endpoints and source paths are preserved in the active campaign root's
`load-100m-600m-diagnostic.json`; CPU samples use nearest interval endpoints.

Completed load and first phase, observed 2026-10-05T22:07:07Z:

- The native log reports 5,000,000,000 inserts in 1837.43s, 2.7212M/s. Existing
  controls report 2.712394687M/s and 2.686904063M/s. The load-rate guardrail passes.
- The first 100k-offered phase drained 119,991,714 completions, zero rejections.
  Its cumulative completed-Get response mean is 0.251885623ms, within the two
  controls' 0.227372..0.274174ms range. This is derived from the live offered
  sample at elapsed1226.271214674s; final histograms and whole-run validation
  remain pending.
- The 200k phase is active. The remaining five phases, final resource/read-
  amplification checks, cleanup and validation still determine this candidate's
  outcome. No replacement-run stop request exists.

At 2026-10-05T22:36:27Z, a matched-time comparison of the first 350k phase:

| Metric | Corrected | v4 clr6tdyu | v4 vdpeyybi |
|---|---:|---:|---:|
| Phase elapsed seconds | 585.682009434 | 585.823938827 | 585.681116088 |
| Completed | 200,794,128 | 203,259,712 | 203,240,080 |
| Completed/s | 342,838.14 | 346,963.82 | 347,014.91 |
| Rejected | 4,199,177 | 1,754,503 | 1,752,897 |
| Rejected percent | 2.04844548 | 0.85567587 | 0.85510068 |
| Completed-Get response mean, ms | 20.54539695 | 14.35970347 | 13.62122768 |

The author explicitly accepted the displayed performance differences
(received before the 22:37:29Z status check). Stop investigating
this slowdown and proceed with semantics. This accepts the observed comparison;
it does not waive correctness/memory bounds or accept arbitrary later results.
No benchmark stop was requested. Finish the existing run without another
profile, control or repeat. The 200k phase also drained 240,032,187 completed,
zero rejected, mean Get0.136043222ms versus controls0.134491/0.134620ms.

Prepared while the measured engine stays frozen: an unbuilt separate
`bench/workloads/` queue/delete driver and the concrete fallback-reclamation
follow-up in `docs/production/point-delete-followup.md`. Both remain work to
execute after the benchmark, before completing the remaining M3 features.

Completed phases observed at 2026-10-05T23:06:48Z (whole run still active):

| Phase | Candidate completed | Candidate rejected | Candidate Get mean, ms | Existing v4 Get means, ms |
|---|---:|---:|---:|---|
| First 350k | 413,271,872 | 6,763,531 | 19.191812749 | 15.913700 / 15.360200 |
| 500k | 434,310,497 | 165,670,141 | 181.274447422 | 180.762000 / 181.202000 |

The controls completed 435,518,149 and 434,462,072 in the 500k phase, with
164,462,489 and 165,518,566 rejections. Candidate peak RSS sampled at 23:02:20Z
was 9,434,500 KiB; the larger completed control peak was 9,430,588 KiB. These
are phase and provisional resource observations, not whole-run acceptance.
The return-350k and final-200k phases, cleanup and final gates remain required.
