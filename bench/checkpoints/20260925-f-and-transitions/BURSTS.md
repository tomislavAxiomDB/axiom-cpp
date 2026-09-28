# Short write bursts: next authorized continuous-workload experiment

Question: does borrowed pipeline cache yield promptly to short write bursts and
regrow during read-only recovery, without writer stalls, long request tails, or
unnecessary sustained shedding? Compare useful work and transition costs across
the three engines; Axiom sharing OFF is the mechanism ablation for this new
workload, not an adjacent rerun of a completed control.

Fresh 5B, 16 load / 96 workload clients, WAL off, unchanged qualified settings:
C300s -> A30s -> C150s -> A30s -> C150s -> A30s -> mixed300s -> C300s.
C is 100% Get; A is 50% Get / 50% update. Mixed is 50% Get,20% update,
10% insert,10% client Read-then-Update,10% scan. Zipfian; scans uniform1..100.
Fixed seed2026092502; equal seeds do not imply identical concurrent histories.
There is no engine close/reset/drain at any workload boundary. The three write
bursts have equal duration, not equal achieved writes. Compare that work openly.
Splinter retains its disclosed postload worker-pool reopen before first C.

Use frozen Axiom reachable-geometry SHA26bc2954...372e39e6 on both sharing arms,
the same qualified Rocks/Splinter binaries and Splinter scan-lock repair as the
completed first sequence. Axiom608MiB pipeline,64KiBfloor,target globalFPR2.5%;
Rocks64KiBblockcache;Splinter6GiBunifiedcache. No engine/harness rebuild or tuning.
Eight phases use more phase-scoped histogram storage than the previous five;
report actual histogram bytes and full-process HWM, with all engines charged.

Qualify the eight-phase shape on fresh10M directory/file scratch with4load/8run
clients (2s C / .5s A /1s C /.5s A /1s C /.5s A /2s mixed /2s C).
Reuse previous content/reopen and held-operation gates for the unchanged binaries.
All four native schedule/count/error/lifecycle qualifications must PASS before5B.
Reject missing metrics, failed reads/scans, wrong mix/seed/configuration or lost
histogram/accounting samples. No performance claims from this functional check.

Measure phase and interval useful throughput, per-class latency/late tails,
CPU/device work, HWM, cache loan/reclaim counts/time, foreground admission waits,
flush/merge work and final cleanup. Do not call a five-minute endpoint steady
state. Read-only recovery can improve from hot updated keys in normal memtables
as well as borrowed cache; do not infer cache-only causality from throughput.

One measured arm at a time in detached tracked services. Preserve immutable
inputs/results on root; bounded disposable storage on NVMe. Normal completion
only, no automatic stop/retry. The first predecessor is the exactly proven final
Splinter status-append incident from pycz0c0q; preserve its original manifest and
verify the narrow proof, every measurement hash and finalization receipt before
scratch reuse. New Splinter restore is idempotent after its original permission
and idle checks, so ExecStopPost cannot invalidate the completed status digest.
Reclaim only the exact completed Rocks scratch DB after owner/inactivity/open-file
checks and verification of its retained metadata archive; never remove evidence.

This is not moving-locality coverage. Moving hot sets, offered-rate curves,
scan-mix/range sensitivity, memory and variable-record frontiers, production-
derived workload, aging, durability and repetitions remain open parent work.
