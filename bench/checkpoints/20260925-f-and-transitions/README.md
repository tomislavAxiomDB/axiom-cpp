# F sharing comparison, then continuous workload transitions

User authorization 2026-09-25: "Let's finish F's sharing comparison, and then
do target 3 next." Target 3 refers to the preceding user-facing schedule:
read-only -> write-heavy -> scan-heavy -> mixed -> read-only on one open DB,
not the differently numbered offered-load section in the expanded plan.

Execution order: F OFF -> F ON -> continuous-phase driver qualification ->
5B continuous-phase Axiom ON/OFF, RocksDB, SplinterDB. The standalone scan-
fraction sweep is deferred by this explicit ordering. Do not finish the parent
task after F or a driver build; execute and validate the requested transitions.

F uses the qualified close-fixed engine SHA256
40152fdd419176f6c6fa505a1a33c36aa39fd32ab316c718c5b1a2974103366f.
Each arm starts fresh at5B and runs1B logical F transactions,16/96 clients,
608MiB pipeline,64KiB obligatory cache,WAL off,targetFPR2.5%. Only borrowing
changes. RMW is a client Read then Update, one transaction/two engine calls.
The existing F ON837,992tx/s was measured with pre-v10 policies/loader topology;
do not combine it with a new OFF arm as a clean sharing-only result. The latest
user approved finishing this comparison after that gap was explicitly explained.
This is a matched configuration pair, not identical random requests or a
statistical repetition. No engine/harness tuning is part of the F measurement.

Exact initial raw predecessor: close/M1/OFF0ci6i5wg, native3376636,
runner3376346/ticks71647089, unitstatic-close-5b-off-0ci6i5wg,
exit0/validationPASS04:17:01Z,permissionsrestore04:16:57Z,reportCOMPLETE.
All new raw-use guards require successful completed identities and manifests;
there is no current stop request, automatic retry, or stop authority.

F acceptance: exact logical counts and underlying calls, zero operation errors,
memory/route bounds, terminal drain, restored permissions, measured throughput
including cleanup, latency, whole-process HWM, FPR and cache loans. Preserve all
results regardless of direction. Engine source/results remain on root EBS.

Transitions need common-driver changes, reproducible seeds and per-phase
logical counts/latency; keep the DB open and preserve background work across
boundaries. Qualify on small disposable state before any5B arm. Full definition
and invariants must be recorded before running; no builds during measured F.

PebblesDB side question: recommend a later algorithmic baseline; not launched
or inserted into this requested sequence. SOSP17 FLSM targets rewrite reduction;
public POSIX path inspected2026-09-25 uses buffered reads/mmap writes, so OS page
cache and WAL semantics need explicit matching before comparison. Sources:
https://www.cs.utexas.edu/~vijay/papers/sosp17-pebblesdb.pdf
https://github.com/utsaslab/pebblesdb/blob/master/src/util/env_posix.cc

Current: F OFF/ON detached serial campaign launched04:40:45Z.
Root `/home/ubuntu/axiom-f-sharing.20260925.a0yqq3lt`; coordinator unit
`axiom-ycsb-eval-static-f-pair-a0yqq3lt.service`, PID3441443.
OFF unit `axiom-ycsb-eval-static-f-pair-a0yqq3lt-f-off.service`, runner3441454 /
ticks72164686; native3441846/ticks72171678,wrapper3441843. FreshheaderPASS;
load started04:41:55Z. Four offline lifecycle/accounting guards PASS.
OFF completed05:26:19Z/PASS: 3,541,590 load inserts/s,805,641 F tx/s,
8.27611s cleanup,800,303.404624tx/s inclusive,7.912807GiB whole-processHWM.
ON launched05:26:33Z after OFF validation/report. Runner3495901/ticks72439512,
native3496178/ticks72446498,wrapper3496175. ON load completed1401.66s at
3,567,210inserts/s; actual1B F workload began~05:51:04Z and is active.
No stop request or tuning. The user reiterated ON rerun approval; this is that
matched arm, not a request for an additional duplicate run.

Common-driver implementation and tools now exist (see TRANSITIONS.md) but
remain unbuilt/unqualified while F measures. Exact phase boundaries, persistent
clients, bounded acknowledged inserts, all RNG families seeded, logical versus
engine-call counts, useful returned bytes, final HDR and interval coarse latency
buckets, native content/reopen gates, serial tracked runners and reports.
No automatic successor beyond F is installed yet. After F, archive only the
three exact inactive compiled objects via archive_transition_headroom.sh (every
byte retained compressed on root), and reclaim only the completed old Rocks M1
scratch DB via reclaim_transition_scratch.py (all results/logs retained).
Then build_phases.py NEW_ROOT, qualify_phases.py BUILD_ROOT, and
transition_campaign.py --launch BUILD_ROOT. These MUST actually run and pass
before claiming qualification or launch. Do not end at F completion.
