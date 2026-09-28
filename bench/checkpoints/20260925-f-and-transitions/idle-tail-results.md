# Bounded idle-tail policy — 5B result

Completed2026-09-26T01:00:49Z, native exit0, validation and permission restoration
PASS. Original, analysis, locality and comparison manifests independently PASS.
Result root: /home/ubuntu/axiom-idle-tail.20260926.iowxiq_w
Arm: runs/axiom-on-iowxiq-w; binary
6377dd51beb76003ba172c66be58bae07bd48cc8fa29d4dec7667a8621ef2e93.
Old ON/OFF controls: /home/ubuntu/axiom-moving-locality.20260925.0kljrx8r.

Same fresh5B,16load/96read clients,WALoff,608MiBpipeline,64KiB obligatory cache,
2.5%targetFPR,three300sC phases,theta0.8,seed2026092503. Only new engine policy
is opt-in `axiom.page_cache_idle_tail_policy=retain-bounded`. Default remains
`drain`. This retains a dirty active partial memtable; it is NOT a separate KV
cache and does NOT resize live memory reservations. Existing frozen summary's
generic LOCALITY.md introduction describes the original controls; this document
states the candidate's actual changed-engine scope.

| Metric | Old sharing ON | Sharing OFF | Retain-bounded |
|---|---:|---:|---:|
| Load inserts/s | 3,601,214 | 3,563,595 | 3,585,967 |
| Original Gets/s, full300s | 455,995 | 473,258 | 493,140 |
| Reversed Gets/s, full300s | 540,112 | 585,065 | 595,149 |
| Return Gets/s, full300s | 499,421 | 473,141 | 493,420 |
| Whole-process RSS HWM GiB | 8.070477 | 7.913174 | 8.008823 |
| Cleanup seconds | 7.093830 | 8.963240 | 8.237840 |

Candidate exact counts147941969/178544699/148025854. Return rate493419.513333;
one live commentary table incorrectly carried provisional493403 into the final
row. This exact final count/rate supersedes it; the1.2%relative conclusion is
unchanged. Load1394323874us; workload900001331us. All calls successful, insertion
frontier4999999999. Candidate READp99/p999us424/559,406/522,423/556.
Final60srates493353/595137/493484. No sustained transition dip under the declared
three10s-window rule; this is not a claim of instantaneous adaptation.

## Interpretation and bounds

Reversed gain versus oldON10.19%; versusOFF1.72%. Return versus oldON-1.20%.
Original full-phase gain is confounded: oldON overlapped97.627GBcompactionreads/
95.905GBwrites, candidate none. OldON's settled original499627Gets/s versus
candidate493353 is about1.26%lower, not an unconditional read improvement.
Single trials with independently timed loads/topologies; no statistical claim.

Tail reservation382730240bytes(365MiB) remains fully charged. Sampled populated
active storage308398920bytes(~294MiB), prepared and immutable storage0 throughout
the settled read phases. Cache loan254607360bytes(242.8125MiB) stays stable, versus
636518400bytes(607.03125MiB) in oldON. Maximum sampled joint reservation exactly
637534208bytes; memory bound PASS. No reclaim was needed in this read-only test.
Shutdown released both cache and memtable reservations to0. The small directed
tests, not this read-only arm, establish write-return/reclaim/pinned-reader and
full-admission incomplete-cohort progress; do not claim5Bwrite-burst coverage.

Reversed device reads549.630GiB versus oldON548.793GiB: effectively similar
device traffic but10.2%more successful Gets. ProcessCPU20.183us/Get versus21.176
oldON. ReturnCPU24.126us/Get versus22.532oldON. These support the residency
explanation but do not identify every Get's source; no per-memtable-hit counter
was added. Effective routingFPR2.2963%(22963/1Mnegativeprobes),23214falsecandidates;
target remains2.5%. Zero workload compaction I/O and zero optional close claims.

## Decision

Keep the policy as a tested opt-in: the targeted reversed-popularity deficit is
removed in this trial while correctness/budget/cleanup requirements hold.
Do not promote it as a universal default or a full KV-cache implementation.
The small original/return difference and CPU tradeoff remain explicit.
12focused/61regression tests and native content/reopen/10Mqualification PASS.
Parser-only `threadcount` failure and subsequent root-headroom preflight failure
are preserved in nj8x__44 and0cghtv8b respectively; neither ran a5Bbenchmark.

Requested candidate implementation/representative test is complete. The parent
comprehensive evaluation is NOT complete. Next scheduled stage remains common
offered-load/latency curves; repetitions, scan sensitivity and later stages are
still open. No commit/default change/push has been requested.
