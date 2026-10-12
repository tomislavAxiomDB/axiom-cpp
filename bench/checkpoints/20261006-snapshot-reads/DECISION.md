# Reverse historical seek: bounded source advancement

Parent: complete M3-M8 functionality and performance. M4 read components and
M5 families passed focused functional gates; their performance is not accepted.

Candidate packet `yinqtv6x` qualified all three native/model cases. Its 1M-key
representative completed fill and two retained-snapshot churn rounds. The
oldest snapshot's 10K Get and MultiGet phases and 1K forward scans completed,
but the first reverse phase was still running after the process had read
4,484,071,424 bytes. The main thread was waiting for io_uring; no profiler was
used. The exact native pid 2844955/start ticks 168022965 was stopped through a
validated pidfd at 2026-10-06T06:59:49Z. The packet records the stop and failure;
the bracket's post calibration continues. This is not an accepted measurement.

The reverse cursor selects each run's next visible key before entering the
merge. If a run has only versions newer than the snapshot, one seek exhausts
that run. A mixed run can also drain many invisible keys even when another
run already has the winning predecessor. The forward merge instead sees each
key in order and applies the read boundary there.

Change: skip point cursors whose complete sequence envelope is newer than the
read boundary (retain their independently filtered range-marker images). A
reverse group with no visible version returns its key with an invisible
sequence to the merge, which skips it in global key order. Retain at most one
page's reverse offsets and one group's scratch, with no per-key side index.

Acceptance: exact oldest/middle/current model results, a deterministic newer-
run/mixed-run predecessor fixture with bounded page reads, both routing modes,
then the revised workload's fixed qualifications. An accepted end-to-end
performance result and the older M3/RD-6 guardrails remain separate obligations.

Gate77 passed all five component tests (35.05s). The 4096-future-key fixture
reads one page for a wholly newer run and two for a mixed run, on both route
backends. Seek now requests one result; subsequent sequential steps refill
the existing bounded window. Cross-SST groups and snapshot/family models pass.
Post calibration completed 07:01:20Z: Rmax 387.5 MiB/s, Wmax 3167.5 MiB/s,
frontier 1.283; pre values were 393.9/3329.0 MiB/s and 1.221. These do not make
the stopped native workload a completed performance result. No representative
repeat is queued. Next rebuild and run the corrected fixed model cases.
