# Shared pipeline cache: representative evaluation

The parent objective is an implemented, verified pipeline-sharing cache with a
non-reclaimable 64KiB capacity floor. Correctness qualification alone did not
finish the requested delivery: full-scale performance remains to be evaluated.

Question: can idle, unreserved pipeline capacity serve useful reads without
starving memtable admission or adding an end-to-end load/cleanup regression?
The replacement dependency is exact original memtable admission -> bar loans ->
detach cache slab under its shard copy lock -> physically discard -> return
charge -> grant. It does not wait on disk I/O, publication, RCU or a sampler tick.
Held-copy tests prove other shards/fold admission can proceed independently.

Use the qualified binary b157e5b9b7b47359316821c2007b7d92a5edf06cf366745defeba4a4399bccd4:
5B fresh load + 1B A, 16/96 clients, WAL off, 1x memtables/pipeline (608MiB),
64KiB protected floor, sharing enabled, rolling bottom and oversized incoming
folding, 2.5% target FPR, the same direct raw NVMe2 2TiB scratch range.

Reuse /home/ubuntu/axiom-fpr-1x-half.20260923.qqjfpyrg as primary control:
3.41398M load/s, 1.58592M A/s, cleanup9.96618s, HWM8.559738GiB.
It has the same reserved flush-workspace source changes. No fresh control,
profiling, RSS cap, host retuning, commit or push. Dynamic cache capacity must
not be mislabeled as a 64KiB-only-cache run. Whole-process RSS is measured, not
assumed from the pipeline reservation bound.

Require ordinary operation/configuration/error/cleanup gates, all observed
memtable+cache charges within608MiB, separate fold bound, stable floor, correct
slot/slab accounting and zero loans on shutdown. Report actual activation,
growth/shrink, forced write reclaims, cache counters, latency, CPU, I/O, HWM,
routing geometry/BPE/FPR and end-to-end time. A negative result rejects only
this candidate/policy; identify the relevant mechanism and continue within scope.

The only destructive preparation replaces the verified completed quarter-FPR
raw database. Its root-resident results/logs/source stay intact. Exact terminal
identity, device identity, no holders, benchmark lock and permission restoration
are retained from the existing guarded runner. There is no stop request.
