# Requested full-scale routing regression

User explicitly requested regression-testing the reachable-geometry fix on a
5B mixed workload on 2026-09-25, after its 57-gate/sanitizer qualification.

Run fresh 5B load + 1B logical mixed transactions, sharing ON, 16 load/96 workload
clients, 608 MiB pipeline, 64 KiB separately funded cache floor, target FPR .025,
WAL off, rolling bottom/oversized incoming/v10 scan policy/close admission fix.
Mixed = 50% Get, 20% overwrite, 10% new insert, 10% client Read+Write RMW,
10% scan; uniform scan length 1..100 and Zipfian key selection.

Use the already-qualified binary 26bc2954...372e39e6 retained in
/home/ubuntu/axiom-reachable-gates.20260925.149ge8pz/bin/ycsb. No rebuild, tuning,
or fresh control. Retain the exact qualified static mixed runner and validators.
Default static harness is used; opt-in phased mode stays disabled.

Freeze ONLY the independently scoped transition coordinator (PID3560768), not
the active OFF benchmark (runner3654697/native3654974). Once OFF completes and
validates, launch this regression in its own tracked detached service. After
regression completion, cleanup, validation and report, release the unchanged
coordinator to run its original Rocks and Splinter arms. Record this interposed
raw-device owner explicitly. No stop authorization, automatic retry, or hidden
candidate substitution in the comparison campaign.

Acceptance: full requested counts, native exit0, zero observed operation/scan
decode failures, memory/workspace/cache-contract validation, final topology vs
routing population agreement, zero optional admissions after close, provenance
and raw-device permission restoration. Report load and mixed throughput, cleanup,
CPU, RSS HWM, FPR/effective K/routing BPE, and I/O. Runtime checks are not an
exhaustive content audit of all 5B keys; directed content/reopen tests already
passed separately. A slowdown must be reported/investigated, never hidden.

Existing sharing-ON reference: /home/ubuntu/axiom-pressure-m1-5b.20260924.ddn7her8,
load3.654450M/s, mixed491350tx/s, cleanup7.421060s, HWM8.233589GiB. It uses the
same workload/settings but predates close-admission and the opt-in phase driver.
Independent streams/topologies and one trial prohibit claiming an isolated
causal effect or statistical significance. The recent continuous mixed phase
is not a full1B mixed control because preceding C/A/E phases changed its history.

Keep logs, results, source/gate provenance and the binary on root EBS. The raw
database is disposable under the user's standing permission; source/results
are not. Follow through the actual run and report, not just queue creation.
