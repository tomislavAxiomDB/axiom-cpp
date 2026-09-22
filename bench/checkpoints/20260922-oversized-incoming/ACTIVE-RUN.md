# Oversized-incoming candidate: completed run

Parent objective: keep pre-balancing size-tiered mechanics, but absorb a lone
small rolling-bottom resident when incoming payload pages are at least 4x its
size. Verify throughput, total merge work, routing/FPR quality, and memory
against the existing fresh-incoming-K baseline. No cohort balancing or rejected
CPU/replay experiments are included; the existing exact-carry policy is unchanged.

## Tracked identity

- Result: `/home/ubuntu/axiom-oversized-incoming-A-5b.20260922.qg94hep9`
- User systemd unit: `axiom-ycsb-postload-oversized-incoming-axiom-a-5b-qg94hep9.service`
- Started: `2026-09-22T20:50:57Z`
- Service/runner PID: `804555`, start ticks `52065912`
- Native YCSB PID: `804701`, start ticks `52072902`
- Binary SHA256: `3d1b151679abe9ce436c44e9112275d87b868891b82e231d8287280d4148fc74`
- Live authority: the result directory's `tracked-service.status`.
- No stop request applies to this run. The 19:51:26Z stop request applies only
  to the abandoned predecessor `ucv4han1`, not this replacement.

The launch is a fresh 5B load followed by 1B workload A, 16/96 clients, 2x
memtable/pipeline sizes, WAL off, 64KiB micro-cache, and raw direct I/O.
All 22 regression gates passed before launch. Source, executable, configuration,
logs, and manifests are on the root filesystem; only reproducible build files
are on NVMe1. No extra profilers are attached to this comparison.

## Terminal result

Completed 2026-09-22T21:22:40Z: validation PASS, exit 0, service inactive/collected,
both tracked PIDs gone, device no longer open and restored to root:disk 0660.
Input and completed-result manifests verified. No benchmark remains active.

5B load: 4.10724M/s (+2.03% versus fresh-K control); 1B A: 1.64993M/s (-2.23%).
Combined load/A/cleanup: 1832.05117s (-0.58%). FPR: 3.5683% versus 5.6711%.
All live runs end at effective fingerprint K=37, equal to global TRLMap K=37;
the control retained a 433M-record K=34 run. The candidate's sole 2.916B-record
bottom run is fresh K=37. Empty reusable registry IDs are excluded from live debt.
Routing BPE excluding fences: 10.54648; HWM: 8.26667GiB. Device writes rose 3.76%.
This is the requested roughly matched runtime / improved fingerprint-quality
trade, not a demonstrated WAMP reduction or repeatable speedup.

Full result: `/home/ubuntu/axiom-oversized-incoming-A-5b.20260922.qg94hep9/FINAL-RESULTS.md`.
No engine source was changed during or after the benchmark; only read-only
analysis tooling and checkpoint documentation were added. No commit/push was
requested. Main remains untouched. No additional workload is queued.

The launch packet's PREPARED_NOT_LAUNCHED marker is historical frozen input;
do not confuse it with the live tracked-service status or mutate its hash.

## Live observations (2026-09-22, not final results)

At load t=460s the candidate had 2,277,869,089 inserts versus the existing
control's 2,181,274,059 (+4.43%), before any new-policy claim. This is direct
evidence of timing/geometry variation predating the intervention; do not
attribute all final throughput difference to the oversized fold.

By the 21:04:56Z check the new policy had admitted its first fold: source tier 3
to bottom tier 4, physical resident 57, four ordinary source runs (no exact
carry for this job). Incoming 87,803,535 data pages / resident 16,349,370 pages
= approximately 5.37x. Completed-run reconstruction gives the resident
457,780,560 records. The preceding 760s heartbeat was 3,640,031,114 inserts.
This is a claim, not yet a completed fold or proof of a performance win.
