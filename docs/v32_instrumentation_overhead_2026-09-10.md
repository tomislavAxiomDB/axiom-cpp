# V32 instrumentation overhead: measured scope and remaining uncertainty

This records the user's profiling-overhead question during the replacement
`nodiscard` C run. No settings changed, no instrumentation was disabled and
no uninstrumented benchmark was launched. Continue the existing queue;
the question does not authorize reconfiguring its active run.

## External samplers

Retained CPU evidence:
/mnt/nvme1/axiom-v32-nodiscard-cdef-2b-launch.6hj0AIEn/profiling-overhead-cpu.json.
Across 37.96 seconds, the service group used 16.836 cores on average, YCSB
16.782, and external processes 0.053782 core: approximately 0.32% of YCSB's
CPU. This is an observed interval, not proof that instrumentation has zero
throughput or tail-latency effect.

External sampling consists of 250ms process-status RSS and process/device-stat
sampling; 1s iostat, pidstat and thread-state walks; and 10s queue lifecycle
polling. Light mode disables perf, not these samplers. The RSS sampler can
also copy full `smaps` at eligible high-water snapshots, including every five
seconds on a high plateau. Bash self-CPU alone misses forked helper costs;
YCSB's `time.log` excludes sibling samplers. Sampler output shares NVMe1.

## Internal work is not included in that external percentage

Code inspection found the combined memory/routing sampler performs two full
`TRLMap::GetMemoryBreakdown` walks per normal cycle, three at an RSS peak,
holding RCU protection throughout each walk. Normal cycles perform four
fence walks under the bucket-metadata shared mutex. Memtable statistics also
take active-set, flush-queue and shard shared locks. The sampling path reads
`smaps` once and may call `mallinfo2` during up to eight ledger-pairing retries,
plus up to eight peak-snapshot retries.

The ledger's own capture timer averaged 59.6ms across 941 samples, totaling
56.08 seconds of capture wall time during 391.8 seconds. This excludes the
preceding routing walk, `smaps` and peak handling: it is neither total
instrumentation overhead nor CPU time. Unnamed YCSB thread 1609230 used
0.4368 core in the measured interval; its creation pattern fits the combined
sampler, but that TID-to-role binding was not proven.

Other enabled work includes `AXIOM_INSTRUMENT=1` per-read `IoScope` statistics
and YCSB's shared measurements object (`core/ycsbc.cc:142` onward). All DB
wrappers share that object, and `hist_report_atomic` updates shared histogram
bucket/total state per operation. No throughput benefit from changing these
paths has been measured.

## Deferred candidates, not implemented changes

Keep cheap operational counters. Coalescing duplicate snapshots, reducing
the cadence of heavy snapshots, and thread-local histogram accumulation are
possible candidates for later evidence-backed work. Their correctness,
accounting coverage and representative performance still require validation;
the current results cannot be converted into a claimed recoverable speedup.
