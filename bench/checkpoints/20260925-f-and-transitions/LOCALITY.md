# Moving-popularity comparison

User authorization2026-09-25: execute the next moving-hot-set evaluation; use a
published or established workload when possible. Parent evaluation remains open.

## Published basis and deliberate differences

Wu et al., **Orthus: A New Model for Caching in Storage Systems**, FAST2021,
Section6.3.2 and Figure12b:
https://www.usenix.org/system/files/fast21-wu-kan.pdf
Their read-only YCSB-C experiment uses Zipfian theta0.8 and changes popularity
from the beginning to the end of the keyspace at10s. This supplies a published
abrupt-locality-change design, not a standard new YCSB workload letter.

Our scaled adaptation: fresh5B records,16load/96workload clients; three300s C
phases, forward -> reverse -> forward. The return phase and longer periods are
our choices. Keep theta0.8, record format, memory settings and operation mix fixed.
Use the existing YCSB rank sampler over exactlyN=5B initially loaded logical IDs;
reverse means ID=N-1-rank. Key encoding remains the existing hashed uint64be,
so hot records are scattered in physical sorted-key order. This is changing
key popularity, NOT a contiguous physical hot range or exact paper reproduction.
There is no hard hot/cold cutoff: all loaded IDs have nonzero request probability.
No claims of real production traces or exact cross-engine request streams.

## Invariants and implementation

All adapters share the same code, seed2026092503, fixed loaded keyspace, schedule,
phase admission clock and returned-value accounting. Zero inserts/updates/scans
during workload. No generator reset, database reopen, forced drain or sleep at
workload phase boundaries. A request retains its admission phase/mapping even
if it completes after a transition. Splinter retains its disclosed load-to-run
reopen before phase1, changing background worker settings as previously qualified.
Generator normalization uses existing YCSB's one-time exact O(N) sum; record its
initialization time separately, include it in process wall time, never claim it
as throughput work. Constant sampler memory; no5B-element permutation table.

Engine libraries unchanged: reachable-routing Axiom, qualified direct-I/O Rocks,
scan-lock-fixed Splinter. Axiom ON/OFF608MiB pipeline,64KiB obligatory floor,
global targetFPR2.5%; Rocks64KiBblockcache; Splinter6GiBunifiedcache. WALoff.
New common binaries require directed malformed-input/rank/seed/key-validity,
read-only/lifecycle/accounting gates, native content+reopen checks, and10M
short three-phase qualifications before5B. Build/qualify outside measurement.

## Measurements and acceptance

Keep full phase averages, per-phase HDRp50/p95/p99/p99.9, one-second completion
rate and coarse interval tail bounds (not exact percentiles), bytes, CPU,
device traffic, memory/loans/reclaims, background work and cleanup. No cold
window omitted. All count/error/return-byte and lifecycle checks must pass.

For each shift, report the preceding60s average and subsequent nonoverlapping
10s windows, plus final60s. Define descriptive recovery as the first three
consecutive10s windows reaching90% of the new phase's final60s rate. If it does
not occur, report not reached; this threshold does not establish steady state.
Report immediately recovered/no sustained dip when applicable. Reject recovery
time as an explanation if endpoint instability or background work dominates.
Report latency windows alongside rates. Full traces remain authoritative.
Cache occupancy/hits are used only where actually exposed; do not invent
per-key turnover counters. One trial per arm, no statistical-significance claim.

## Execution and storage

Serial tracked detached queue: AxiomON -> AxiomOFF -> Rocks -> Splinter.
Verify exact completed burstSplinter predecessor before raw reuse. Retire only
the exact completed burstRocks DB after owner/inactivity/metadata archive checks;
logs/results stay onroot. No outstanding benchmark stop request. Preserve all
source/binary/config/output hashes onroot and restore rawpermissionsroot:disk0660.

After completion, moving-popularity coverage closes this selected Stage2 test,
not the whole evaluation. Next planned stage: offered-load/latency curves;
scanmix/range sensitivity and other plan stages remain open.
