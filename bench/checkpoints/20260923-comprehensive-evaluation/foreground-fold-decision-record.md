# Foreground-traffic optional folding — 2026-09-23

## Follow-up authorized 2026-09-24, after the active M1-off run

06:56Z second merge completed391.79s, output5,031,430,737records. The completed
on run ended with THREE penultimate runs totaling94,793,611records, whereas
off triggered the second rewrite with FOUR totaling67,608,891. At a roughly
matched601.89M logical-transaction prefix (calls/1.1), on had48earlyL0closes
versus105off;102of off's105closed at two filled slots. Median tier1 output
was2,765,202.5on vs1,221,317.5off; median tier4 output20,818,202on vs8,880,574off.
The two prefixes were1540s/1670s, not equal time or identical request streams.
This directly locates the cohort-size divergence upstream. Cache-dependent
foreground demand/service and wall-clock quiet guards can affect admission;
the current logs do not isolate each contribution. No need for another profile
to establish the size/count error itself. User explicitly agrees relative
sizing should keep run formation/promotion sane, preserving write progress.

Second occurrence at 06:47:00.593Z (~1706.6s mixed) confirms repeated depth
growth, not just the initially balanced bottom pair. A 67,608,891-record
penultimate cohort (18,354,723 + 16,736,027 + 16,434,032 + 16,084,109)
triggered bottom inputs 4,994,242,408 + 67,990,463 (73.45:1), output bucket81,
740,532,674,560 physical input bytes. The immediate optional promotion into
the final slot had 2,467,823,616 input bytes. Sharing-on had no second bottom
merge during its full 1B. Treat schedule divergence as part of the observed
ablation result, not proof of a pure cache-hit effect or run-to-run causality.
User reconfirmed the required post-run fix. Add this second geometry to the
deterministic regression cases. The oversized-incoming safeguard covers the
OPPOSITE direction (large arrival beside a small resident), not this case.

Observed dependency: optional tier-3 merge of 4,465,766 + 4,383,839 records
produced 8,521,679 records, filling the fourth penultimate slot. The other
three residents held 21,646,333 + 8,896,461 + 8,696,039 records. This 47,760,512
record cohort made the full two-run bottom eligible to deepen and merge
2,743,317,264 + 2,250,925,144 records (680.412 GiB physical input). The bottom
merge took 397.89s in sharing-off; sharing-on had the same induced event,
679.435 GiB input and 387.74s. This is not bottom sibling imbalance.

Question: can undersized cohorts grow via resident folding instead of
exhausting run slots and forcing a disproportionate deeper rewrite?
User's intended shape: for a four-way tier, roughly four component runs per
one next-tier run, with slack for updates/dedup and normal transient geometry.
Count-based eligibility is mechanically consistent today but not sufficient
evidence of size pressure. Singleton-only CanGrowYoungPreterminal does not
cover rolling mode; rolling oversized-incoming handling protects a different
case (one small bottom resident versus a much larger incoming sibling).

Next discriminating check: identify the existing age-safe resident-fold path
usable with a full rolling penultimate tier, including its temporary run-ID,
claim, publication, crash and drain invariants. Then implement size-aware
fold/promotion selection, pricing the downstream cascade as well as the local
job. Do not merely suppress bottom merges and deadlock write admission, or
rewrite an ever-growing resident for every tiny arrival. No whole-tree
regrading, routing-memory expansion, persistence-TRL reads, or benchmark-driver
changes. Source/design work only until the current run finishes; frozen
running/queued controls remain unchanged.

Acceptance: deterministic 47.76M-versus-4.994B regression chooses bounded
upstream coalescing without premature deepening; appropriately sized demand
still promotes and drains; concurrent reads/writes, crash/reopen, routing/FPR,
and memory bounds hold. Representative fresh-5B mixed measurement must count
all compaction, cleanup, foreground latency, I/O and HWM; deferring the same
rewrite to cleanup is not success. Reuse current sharing-on/off evidence as
appropriate; do not spend a new control without approval. No fix implemented
or speedup claimed yet. User explicitly requested this work AFTER the current
run, with continued monitoring in the meantime.

21:42Z candidate COMPLETE/PASS. Exact1B mixed431,642tx/s, cleanup8.04348s;
fresh5B load3,480,620inserts/s; processHWM10.061348GiB. Final report:
/home/ubuntu/axiom-foreground-fold-5b.20260923.rddeylcr/RESULTS.md.
206optional claims,107idle folds; full-workload8.02runs/scan,10.03pages/scan
including cache,0errors. Device reads5477.819GiB/writes1493.603GiB;
47.952CPUus/logical tx. All live reconstructed non-L0 runs effectiveTRLMapK38,
negative-queryFPR1.8375%, routing10.769875bits/physical entry excluding fences.
Activation and lower scan fan-in are verified; clean performance acceptance is
NOT established. Matched~484.2M prefix is+4.5%tx/s but~23.8xdevice writes,
worse point/scanp99,CPU/tx and HWM; see matched-prefix-foreground-20260923.md.
The completed1B candidate cannot be compared as a paired full run to the
user-stopped baseline. Induced capacity cascade and optional-job serialization
below remain actionable issues. No engine edits since candidate freeze.
Splinter now measures the same logical mix serially; do not build while it runs.

21:13Z further failure mode OBSERVED, candidate still running; no stop request.
At620s it had391,083tx/s versus366,066baseline at the same elapsed mark(+6.8%).
Then source-tier3 optional promotion at1790197860913687us merged only
1,375,989,760input bytes into the last penultimate slot (four runs). That made
TierWantsMerge(5) true: immediate upstream full, bottom alreadytwo runs.
rolling-bottom-deepen source5->new6 at~21:11:02Z then began bucket73 with
729,538,011,136input bytes. This is an induced capacity cascade, not the direct
small job priced by PlanScanFolds. No optional bottom-claim log was necessary.
The small promotion's cost/rank did NOT include this downstream rewrite.
At820s overall364,607tx/s/recent205,603, HWM9.492GiB. Win not established.
Code: PlanScanFolds checks output_has_room, but not whether consuming its last
slot triggers an already-full deeper cohort. Singleton-bottom mass/young-value
guards do not protect this rolling4->2 topology. No source changes made for
this second issue; running source remains the frozen foreground-byte candidate.
Next decision: retain full candidate evidence and quantify this induced work;
fix optional coalescing/capacity interaction without altering required write
progress or reviving rejected routing representations. Candidate activation
alone and the prior short fast window are not acceptance evidence.

Current update21:05Z (older notes below are chronological evidence): all44
rebuilt gates PASS; policy ASAN/UBSAN PASS; native10M+20M qualification PASS
at713,547tx/s, cleanup1.456s. Full fresh5B candidate rddeylcr started20:34:50Z,
load completed1436.53s/3,480,620inserts/s; mixed1B workload is RUNNING.
Three early disk-fold claims, then a fourth deep fold, establish real5B policy
activation. At matched80s the candidate was221,751 versus355,358tx/s baseline:
fewer physical scan pages(9.14vs13.34), but much more background I/O and worse
foreground latency. Admission alone is NOT an improvement.
At240s it was188,020tx/s cumulative; one long deep optional merge prevented
other optional jobs whileL0 accumulated20runs. This is a remaining scheduler
serialization/response-time issue, not absent scan demand. Do not claim it is
algorithmically necessary merely because IdleFoldEligible forbids overlaps.
After deep publication, smallL0 closes/folds ran. At320s candidate was252,493tx/s
cumulative and545,758tx/s over60s; last-minute scans consulted6.88runs and
6.63physical pages versus the baseline's~16runs/~14physical pages overall.
Do not declare victory from that fast window: retain initial compaction cost,
point-read tails, memory/cleanup and representative matched-prefix/full results.
Native and frozen run inputs are unchanged. Latest exact identities and queued
Splinter successor are in ACTIVE.md. Parent evaluation remains unfinished.

Question: why does the mixed workload traverse16.6runs/scan while optional
coalescing never starts? Parent evaluation remains unfinished; no run stop request.

Evidence: current frozen mixed sharing-ON run is
`/home/ubuntu/axiom-eval-static.20260923.31r5rjbe/runs/M1-on`, native1648642,
startticks60253225. At20:05:43Z scans read1992.52MiB/s versus2465.96MiB/s
device reads; compaction reads12.16/writes9.84MiB/s. Thus compaction consuming
the device is rejected as the current explanation. No optional admission log.

Code dependency: TryCompactOneTier -> IdleFoldEligible -> ObserveScanFoldPolicy
-> wait-time scan share>50%, healthy-window gate, then3s since flush/merge
publication -> global candidate ranking -> exact claim revalidation -> normal
compaction execution/publication. Quiet timestamp is NOT set on every Put.

Read-only /proc/PID/mem snapshot at20:09:15Z (PID/ticks/exe verified, offline
DWARF offsets, two identical224B policy reads, no ptrace attach/stop): share
0.3065855897; scan/point summed-wait pressure25.26474/57.14207; CPU0.41173;
service ratios1.06298/1.08693; healthy windows0; recent scans true; no active
flushes/compactions or queued flush; publication age0.25145s. Both share veto and
quiet timer block. CPU/service headroom was healthy. Evidence survives geometry
changes, so old evidence-reset bug is not the cause.

Requirement clarified by user: use actual foreground operation traffic and
bytes. Existing ratio excludes background work but uses the wrong units. Do not
replace the50%wait veto with an unexplained arbitrary byte-share veto. Estimate
avoidable scan demand from operation rates/fan-in/foreground bytes; retain
point-read competition and resource safety separately. Necessary scan payload
is not all avoidable. Background I/O may constrain execution, never inflate
foreground demand. Required write progress, route visibility, durable publication,
RCU/claim lifetimes, topology ranking and memory bounds must remain intact.

Next: read policy callers/tests and accounting boundaries; implement focused
traffic-based policy and regression tests, with source-only work during measured
baselines. Build/qualify outside measured intervals; compare candidate at5B with
this preserved baseline, including cleanup, topology and memory. No performance
claim until representative results. Do not mutate frozen running/queued units.

20:22Z source candidate (not yet built/run): demand uses per-database foreground
physical read bytes, with scan count/fan-in estimating removable startup reads.
Necessary continuation payload does not multiply relief. Keep the existing
scan-vs-point preference, now explicitly comparing avoidable scan B/s against
point-read B/s, not a wait-share threshold; this is a conservative byte-balance
heuristic, NOT a claim that50%is a theoretically optimal admission boundary.
Full read+write cost still ranks all legal candidates; headroom is separate.
The3s quiet guard is local to active L0 early-close, not immutable disk folds.
New always-on scan device-byte scalar costs8B per DB and one atomic per issued
wave; no per-key state, cache growth, routing change or new foreground lock.
Existing Get physical-page counter is reused; untimed builds retain Get counts.

Tests staged: equal traffic/op counts with reversed wait times must give equal
demand; instrumentation off agrees; mixed6Gets/scan with17runs must admit;
long-scan continuation does not earn extra removable-byte credit; larger point
bytes at fixed op counts change pressure; background/global-other-instance byte
counters cannot contaminate DB-local demand; memtable/cache hits cost no device
bytes; real young-resident folds must finish within30s with a60s L0 quiet timer.
Existing topology, required-write, bounded memory, concurrent read/publication,
reopen and crash-boundary tests remain. git diff --check PASS, tests UNRUN.

20:27Z first integration attempt REJECTED: pure-policy/accounting/idle gates
passed, but preterminal and young-run tests did not admit valid folds. Their
removable-startup-byte share was~42%, while total foreground scan traffic was
larger. Conflating traffic mix with target relief was wrong. V2 uses actual
scan/Get physical byte rates for demand; separately prices removable startup
pages against complete rewrite cost. Necessary payload contributes traffic,
not invented removable work. No test fixture scan/Get mix was weakened.
The byte-majority preference remains an explicit conservative heuristic, not
a mathematically optimal universal threshold. Service/CPU guards are separate.

20:30Z V2 six focused gates PASS, including original concurrent young/giant
publication, bounded routing, continued writes, reopen and crash boundaries.
The60s quiet-timer regression completed within20s. Full44-gate rebuild and
execution underway. Four mocked exact-stop-guard tests PASS. No performance
claim. User stopped baseline20:23:22Z; stop completed20:23:38Z, artifacts
checksummed separately. Old static and Splinter coordinators inactive/HALTED;
no successor ran. Native candidate qualification then fresh5B mixed is next.
