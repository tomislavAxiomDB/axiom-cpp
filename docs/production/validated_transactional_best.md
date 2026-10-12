# Validated transactional best: 52,663.949024 commits/s

The completed fresh `axiom-relational-snapshot-cut.20261009.162114` run is the
best measured Axiom total-throughput checkpoint: 11.707% above the preceding
committed 47,144.641597/s and 0.822% above retained batched Rocks52,234.724766/s.
These are independent trials; the small Rocks margin is not a significance claim.
The parent throughput, latency and compaction-stall work remains active.

Unchanged representative configuration: 999,561,142 seed records, 96 transaction
callers, 16 loaders, 600 seconds recorded warmup and 1800 measured seconds; glibc,
608MiB pipeline, approved worker/routing/FPR/cache/compaction settings, shared
cache enabled and raw `/dev/nvme2n1`. No new representative Rocks control.

Protected-history snapshots capture and retain their cut without gating later
independent writer publication. Read cuts remain reclamation owners but do not
count as unpublished writer images. Clock-checked group membership excludes
later reservations. Initial history protection, owner-change fallback and TTL
retain guarded capture. The implementation also retains private exact-key-owned
preparation/publication, multiwriter latest-read epochs, signaled publication
waits and bounded published narrowing, all qualified together in this source.

All-attempt measured means in ms: NewOrder1.600944, Payment0.569006,
OrderStatus3.241545, Delivery3.634032, StockLevel14.336761. The first four beat
retained Rocks; StockLevel is 57.046% slower. Aggregate mean1.813647ms improves
on Rocks1.827350ms; p99/p99.9 are17.825791/33.030143ms versus12.845055/25.165823ms.
The minimum one-second interval is1,954.513/s during severe deep compaction;
there were no zero-commit intervals. This checkpoint does not resolve stalls.

Mixed CPU29.601961 cores /0.558615ms per commit (7.094% more CPU/commit locally),
peak RSS5.040401GiB, close1.159906s, reopen64.419043s and final-close1.124565s.
Read/write33895.525/8338.983B per commit. Final routing2,467,010,320B over
1,959,839,221 physical routes /10.070256bits per entry excluding fences;
duplicate routes, stale probes, reclamation errors and obsolete file bytes zero.

Validation: deterministic frozen-prior failure and independent publication/read
cut success; clean66 core checks; actual disabled-uring snapshot and transaction
models; four finite async-pwrite EIO/retry; consistent full ASan/UBSan and leak
checks; both bounded adapter models/history/reopen/96-caller fixtures and
unchanged production preflights. Fresh updated/reopened exact counters and
10,000 sampled relations passed. All403 qualified source hashes,1434 frozen
files and14DSOs matched; native, service, sampler and supervisor exited cleanly.

Full report: `bench/workloads/results/20261009-transaction-snapshot-cut.md`.
Decision: `docs/production/snapshot-cut-decision.md`. Reproduction uses committed
profiles and the frozen packet's `experiment.json`, `launch-command.json` and
qualification scripts. Complete root archive `completed-snapshot-cut.tar.zst`
under `/home/ubuntu/axiom-evidence/20261008-model-costs`:62,737,248B,
SHA25618689fe97bda0772a0648718ebb0706e8db9c775a745fe783ca5ab6c50e5dad7,
full byte comparison PASS. Preserve the raw pool and its validated settings.

Next authorized work: remove the singleton cross-level migration dependency
with per-level ownership and local authority coordinates, sharing the existing
temporary allowance. Prove held-deep/shallow progress and both completion orders,
then qualify and run fresh representative Axiom-only proof. StockLevel and tails
remain separate obligations. No configuration change or new Rocks run.
