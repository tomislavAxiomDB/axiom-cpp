# Worker-count scaling decision

Parent Stage3: complete service-worker sweep16/32/64/96 for read-only and mixed
offered-load curves. Reuse the validated96-worker arms from hh85prv6/nvzgpgtk;
do not repeat them merely for adjacency. Question: how does concurrent service
capacity change throughput, tails, overload and CPU/memory at fixed arrival rates?

Change only service workers:16,32,64. Keep16 load workers; same qualified frozen
native binaries,6x180s rate grids, seed2026092601, queue65536, record format,
fresh5B, directI/O/WALoff and all cache/background-worker settings. Splinter
background counts stay32load/16run; do not retune them for each client count.
Axiom uses sharingON/default tail drain,608MiB pipeline,64KiB floor,FPR.025;
Rocks64KiB microcache; Splinter6GiB cache. These are not process RSS caps.

Order:16 then32 then64 service workers; C then mixed at each count; Axiom,
Rocks,Splinter serially.18 new arms, not18 independent repetitions. Retain
post-load debt and continuous increasing-rate history exactly as in96-worker
curves. No quiet interval after load. Report changing accepted mutations under
overload, worker-dependent memory, elapsed cleanup, and run-to-run topology
variation. Do not attribute every difference to workers from single trials.

Runner-only changes: explicit thread/runthread/validation/status fields;
Splinter native client validator compares recorded counts with driver config,
still enforcing16 full-scale load workers. Exact-anchor checks and shell syntax
gates cover all3engines x3counts x2profiles. Wrong-client fixtures must fail.
Use existing native content/reopen tests without rerunning unchanged behavior;
qualify new client counts on10M C/mixed/C for all3engines before5B, checking
exact success/arrival/histogram/byte accounting and replay hash equality.

Each large arm must complete native/result/permission checks before its
successor. Same offered stream hash must match its96-worker profile. Producer
p99>100us flags unqualified points, never silently an engine-only tail claim.
No engine optimization, new control, commit, push or automatic stop/retry.

One detached serial coordinator; root EBS evidence guard and exact predecessor
identity. Reclaim only the immediately previous completed Rocks DB with the
existing owner/device/open-FD/metadata guard; preserve all evidence. Durable
lossless archives of inactive builds provide headroom, never the only NVMe copy.
Parent remains unfinished after this sweep; next stages include memory frontier,
variable records, production-derived mixes, aging, crash/durability and repetitions.
