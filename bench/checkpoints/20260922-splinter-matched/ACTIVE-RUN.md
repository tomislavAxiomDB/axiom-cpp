# Active matched-memory Splinter candidate

- Parent task: tune and complete a matched-memory 5B load / 1B A WAL-off
  comparison against Axiom8x's 11.8363 GiB whole-process peak RSS.
- Result root: `/home/ubuntu/axiom-splinter-matched-A-5b.20260922.way3xcfk`
- User unit: `axiom-ycsb-postload-splinter-matched-a-5b-20260922-way3xcfk.service`
- Started UTC: `2026-09-22T05:26:09Z`
- Service PID / start ticks: `365354` / `46517150`.
- Configuration: 9472 MiB cache, 512 MiB memtable, WAL off, O_DIRECT;
  checkpoint 4352 MiB (inactive with WAL off); 20 load / 96 workload clients.
- Exact-config 1M-load/100k-A close/reopen smoke: PASS. Nine acceptance-gate
  unit tests: PASS. Engine binary/library unchanged from the completed control.
- Predecessor: completed Axiom8x raw database. Its first 1128 GiB was discarded
  at 05:26:14Z; its result/log artifacts remain unchanged. Payload is not recoverable.
- This is a detached tracked runner. No stop request applies to this run.
- Next executable action: monitor `progress.py`, `tracked-service.status`, live
  process VmHWM and eventual `summary.json`; report progress every 40–50 seconds.
  Validate terminal status, cleanup, hashes and restored permissions; compare
  final HWM and throughput to the existing 6 GiB Splinter control and Axiom8x.
- A larger checkpoint distance was rejected as an ineffective WAL-off knob,
  not as an untested tuning hypothesis. No final speedup or memory match yet.

If interrupted, reconstruct the exact native PID/start ticks from
`tracked-service.status`. Only the identity-bound tracked-run stop guard may
terminate the benchmark. Earlier BF-tree cleanup-stop requests are stale and
do not authorize stopping this candidate.
# Completed

This run completed at 2026-09-22T06:05:59Z with exit 0, validation PASS and
permission restoration PASS. Load 3,747,630/s; A 1,015,190/s; peak RSS
13.3839035 GiB. Full interpretation and comparison are in the run root's
`FINAL-RESULTS.md` and `comparison.json`. No stop request was issued.
The identity below is historical, not an active process.
