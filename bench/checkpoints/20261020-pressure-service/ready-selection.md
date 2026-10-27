# Pressure-weighted ready-request selection

2026-10-21: requested same-revision E, A, TX, B, C, D, F sequence complete.
All runs exited normally, completed the requested counts/durations, passed their
post-run/reopen checks, and were archived. B/C/D/F each used a fresh1B-key load
and1B logical operations with the same qualified KV configuration. No engine,
settings or harness change occurred between arms. Changes remain uncommitted.

| Workload | Load inserts/s | Logical ops/s | Read p99 / p99.9 us | Peak RSS KiB | Routing bits/entry, no fences | Negative-query FPR |
|---|---:|---:|---:|---:|---:|---:|
| B | 3,793,450 | 863,569 | 361.73 / 481.02 | 2,088,144 | 10.510534 | 4.7682% |
| C | 3,806,170 | 478,756 | 504.83 / 1700.86 | 2,138,552 | 10.413309 | 4.9549% |
| D | 3,840,810 | 1,211,090 | 271.36 / 419.33 | 2,061,244 | 10.645928 | 6.8931% |
| F | 3,804,180 | 805,223 | 382.98 / 922.62 | 2,132,412 | unavailable | unavailable |

F's read latency is the underlying Read call, not end-to-end read-modify-write
latency. Its1B logical operations comprised500012431 pure reads and499987569
RMWs; the underlying counts were1B Reads and499987569 Updates. Early progress
commentary wrongly counted Read+Update calls as logical operations (~1.21M/s);
the corrected final rate is805223 logicalops/s. The final-result parser and
completion checks already used logical client completions. The observer
correction and raw counters are preserved.

B/C/D/F cleanup took2.14621/2.30238/2.25238/0.693793s. Separate reopen-and-10k-read
validation processes took27.848/26.482/29.528/30.300s including their closes;
these are not pure Open durations. F canceled an unfinished compaction on
terminal close, retained durable inputs and reconstructed routing on reopen.
This path already exists in committed HEAD. The driver deliberately suppressed
F's final FPR and settled routing-memory readings, also after validation close.
No live sample is substituted for the missing final measurements. F's short
close therefore does not establish lower total maintenance cost. All298 complete
logged F merge transient peaks stayed within bounds (one incomplete log line).

A/D FPR6.6892%/6.8931% exceed the configured5%target. Their logs retain33bit
routes while the current target is35; D retains349158624 at33bits in level6,
and level4 also has some values at33bits. The unchanged governor's stable-value
precision mechanism can retain older widths until regeneration. This is a
recorded quality concern, not accepted away or isolated as a throughput cause.
B/C FPRs are4.7682%/4.9549%. F's FPR remains unavailable.

TX held81862.305 measured commits/s (+11.65%v12,-1.78%v15), and80065.740 over
warmup+measurement (+8.46%v12,-3.61%v15). TX p99.9 was19398.655us (+27.59%v15);
all loaded/updated/reopened models passed. Its final live memory walk overlapped
2048 migration flips; exact BPE is unavailable. All458 complete logged merge
transient peaks satisfied their bounds. That does not replace final exact BPE.
E140436ops/s was3.70xv15 and10.28% belowv12; A1513350ops/s was+8.43%v12 and
-2.45%v15. The prior E load/tail/RSS costs below remain part of joint review.

B/C achieved474720/472017 device reads/s, despite863569/478756 logicalops/s:
B required0.549721 disk reads/logicaloperation, C0.985926. C recorded zero Get
admission wait. The work per operation explains almost all of that rate gap;
these observations establish neither a hardware ceiling nor an old-engine
speedup. No matched v12/v15 BCDF controls were identified; historical5B controls
have different scale/settings and are not used for percentage gain claims.

249Release,42pressure-integration and141ASan/UBSan tests are covered as described
below, with focused scheduler TSan PASS.438 worktree engine/include/test/driver/
CMake files match the qualified source exactly. No repeated qualification suite
was inserted ahead of the ordered workloads. All source, logs and run archives
are preserved under the existing R/P roots. Raw device permissions are restored;
no benchmark remains active. Final unconditional acceptance is not claimed:
A/D routing quality, F/TX missing final routing readings and the recorded latency
costs remain visible. The broader optimization objective remains open.

Reports: `joint-assessment-v16.json`, `assessment-bcdf-v16.json`,
`bcdf-v16-b-c-device-comparison.json`, `validated-source-check-v16.json`.
All six KV and the TX per-run archives plus the qualified source/binary archive
are in `/home/ubuntu/axiom-pressure-service-results.20261020/`.


2026-10-20T22:48Z: v16 E, A and TX completed; B/C/D/F ordered next.
No engine changes since the qualified frozen source. No commit requested yet.

| Complete workload | v12 | v15 | v16 | v16 vs v12 | v16 vs v15 |
|---|---:|---:|---:|---:|---:|
| E operations/s |156,532|37,996.9|140,436|-10.28%|+269.60%|
| A operations/s |1,395,750|1,551,420|1,513,350|+8.43%|-2.45%|
| TX measured commits/s |73,321.8|83,346.4|81,862.3|+11.65%|-1.78%|
| TX full warmup+measurement commits/s |73,818.9|83,063.4|80,065.7|+8.46%|-3.61%|

All three completed normally and passed their post-run/reopen checks. They use
unchanged respective KV/TX settings. Independent requests and compaction timing
mean single runs establish observed results, not a precise causal decomposition.
E recovery meets the user's stated range for continuing A/TX validation.

Costs remain visible: E load -9.77%, scan p99 +43.59%, p99.9 +83.14%, whole-process
RSS +7.21% versus v12. A load -9.21% versus v12. A's final negative-query FPR
0.066892 exceeds the configured0.05 target; bottom resident routes retained
33-bit precision while the governor target reached35, a pre-existing mechanism
also observed in v14. No FPR setting changed, and no causal allocation of A's
2.45% v15 gap is claimed. TX p99.9 19398.655us (+21.31%v12,+27.59%v15),
p99 7340.031us (samev15), whole-process RSS5682084KiB (+0.29%v12,-8.35%v15).
TX close/reopen1.28335/83.69359s; full phase costs are included in the reports.

TX's final live memory walk overlapped2048 chunk migration flips. The source
explicitly labels that non-atomic old/staging walk an upper bound and omits BPE.
The initial assessment wrongly treated a dirty reading as an engine failure;
its script/log/summary/controller status are preserved in R/P
`tx-v16-assessment-attempt1`. Corrected read-only assessment
`assess_relational_v16_v2.py` retains the raw2764448016-byte upper bound and
reports final exact BPE unavailable, with no numerical byte/BPE comparison.
All458 complete logged per-merge transient peaks stayed within their limits;
that evidence does not supply an exact steady-state whole-map memory reading.
All model checks passed; duplicate routes, stale probes, reclamation errors,
and obsolete file bytes were zero. No engine/harness/test changes or TX rerun.

User's latest order: after TX, B -> C -> D -> F on this revision. Each uses a
fresh1B load and1B logical workload operations,16/96 clients, same validated
KV settings. B launched22:47:34Z under
`axiom-ycsb-eval-static-b-scan-feedback-b-v16-NaYd4v.service`, service PID867279.
Controller867260/exec62824 and observer exec87383; plan SHA
b70d1f51187c84600fcdbfc7c18ba1716be54d364fe44a07f5f6610942895045.
No benchmark stop authorization. Final joint review remains pending B/C/D/F.
The broader performance objective is not marked complete.


2026-10-20T21:19Z qualification complete:
Routing-admission repair passed all249 release and42 pressure integration tests.
Its deterministic concurrency regression also passed ASan/UBSan. Full sanitizer
suite completed with140 unchanged passes and one test-clock failure: a required
compaction's real monotonic timestamp made the accounting test's synthetic
1ns-based observations stale. Gdb captured both timestamps/callers. Corrected
test advances from max(monotonic_now,last_sample); all counter equality,
isolation, cache/value and stale-observation assertions remain unchanged.
Corrected CTest PASS0.67s;141 sanitizer tests now covered without rerunning the
140 unchanged passing tests. Engine/configuration unchanged by clock repair.
Attempt4 archive SHA
d846e57cb7fd14f09747e6bd83ba3ece6d15c74bfa4b80cafb7a45ff2530da06.
Current manifestd67976ce10b41a1232a355c49335b9e16583b6646e9b640c1c3ca77b4a3da3a4.
Preparation821133/exec30479 builds/checks exact benchmark profiles, then E only.
Continue E recovery -> A -> TX; no intervening optimization once E recovers.

2026-10-20T21:03Z correctness blocker and repair:
V16 attempt2 timed out in streaming_route_finish_crash_recovery (247/248
release passes;42/42 pressure integration passes). Replaying the whole test
and resuming a copy of its saved database did not reproduce the timing.
Code inspection found writer admission waiting inside RCU while an
encoding-only empty-level birth holds admission closed across synchronize_rcu.
Forced production ordering reproduced a permanent circular wait; captured
stacks name PublishIndependentEmptyLevelMutationLocked and LevelWriterGuard.
The new trl_writer_admission regression FAILS on the unchanged attempt2 engine.
It pauses the real publication and the writer's first admission wait through
link wrappers, not production hooks. Publication must complete while the
blocked writer remains paused; resumed insertion must preserve the route and
use the new eleventh lookahead bit.

Repair: register the per-level writer outside the RCU section, then obtain a
fresh mutation snapshot. Shared width admission preserves the value's level
identity across the short lookup/registration boundary. Existing writer gate,
source-retirement exclusion, chunk locks and reclamation protection remain.
All three batch writers share the corrected ordering; no Get path changed.
This exact race predates v16. It is a demonstrated viable cause of the original
failure, but the original timed-out process had no stacks, so attribution to
that particular occurrence is not established.

Attempt2 source/logs/failing recovery binary and reproduction preserved in
qualification-v16-attempt2.tar.gz (SHA
3016896e643814a78c7beb20a9cb5ec6351b199f4b2f37abd45bc554c783e0c4).
Attempt3 frozen manifest
45eda39b0837cbe60733c0ea778accec16078a61ba3bbec1cf8dc45a42fb3f56.
Validation owner668812/exec11192. No E/A/TX16 has launched.
Next: deterministic regression, recovery/full gates; then E recovery -> A -> TX.

Parent objective: improve pressure scheduling while preserving the validated KV
and transactional performance, correctness, durability and memory contracts.
Latest user order (19:55Z): after the existing TX15 run, fix scan feedback and
recover reasonable E performance first. Then run A, then TX, on the recovered
revision without intervening optimization changes. Preserve get-heavy gains.
The accepted baseline is commit 01f0278. No new baseline/control run is planned.
User clarification: transactional performance is the priority. E need not reach
150k operations/s; a modest reduction may be acceptable and must be reported.
Complete A, E and TX for v15 before further performance changes or acceptance.
At19:01Z the user explicitly directed the new A launch to proceed, then E
and transactional mode. No pending launch was blocked and no process stopped.
The preceding decision to revise the scheduler before obtaining v14 E/TX
measurements was acknowledged as the wrong ordering after the user's requests.
User clarified that independent optimization is appropriate when delegated;
later explicit feedback and guidance immediately govern the remaining work.
Prior autonomy does not authorize continuing a detour after that guidance.

Observed dependency: workload A spent 4,753 summed thread-seconds waiting for
admission. Most of the sampled slow-window wait depended on particular older
compaction reads finishing, although other reads completed. No measurement
established that this condition represented device capacity.

Change authorized by the user: select ready I/O by pressure and transfer cost,
instead of withholding replenishment until older operations finish.

The first candidate separates ready-request ordering from device-depth control.
It retains existing caller, cursor-buffer, worker and ring bounds; it adds no
capacity or configuration constant. Hardware tag counts are not a productive
depth measurement. Published ready requests are selected by weighted virtual
finish time in finite groups, preserving FIFO order within a pipeline. All
requests in a group, including zero-pressure requests, are selected before new
arrivals. No service debt survives an empty ready queue.

Scope of this policy: it orders admission, not kernel execution or completion,
and does not guarantee device bandwidth shares. If ready contention is too
infrequent for pressure to have useful influence, the candidate is insufficient;
that result must not be described as successful pressure scheduling.

Dependency chain: producer prepares the same request and owns the same buffer;
it publishes a small stack node only if admission selection is contended; a
producer selects ready requests without doing I/O; selected producers submit
through their existing synchronous or asynchronous paths; completion returns
the original accounting charge; existing publication, durability, buffer reuse,
retry and shutdown dependencies remain. No shared mutex is taken by every
request, no completion barrier and no extra I/O worker are introduced.

Acceptance checks:

- Deterministically hold an older operation while independent requests reach
  their execution boundary repeatedly.
- Verify pressure and transfer cost change selection order; preserve per-pipe
  FIFO, finite-arrival fairness including zero pressure, and lost-wakeup safety.
- Preserve exact charge return on short/error completions and scan waves,
  WAL/established flush exemptions, parallel admission, shutdown and recovery.
- Run release, pressure integration and sanitizer gates without allowlists.
- Compare candidate A, E and transactional results to retained v12, preserving
  effective settings and complete lifecycle/resource evidence. Measure actual
  contention/selection as well as admission and I/O time. Ordering alone is not
  evidence of a performance improvement.

Current state: v13 passed all gates after preserving its initial disk-exhausted
sanitizer attempt. Full A completed at1,398,290 ops/s versus retained v12
1,395,750 (+0.182%); load was slower. This is not accepted as the final fix.
Whole-run admission rose from16.78 to29.26us/disk read. Normal-window capture
showed43.2% of reads contended but only1.78% competed with another pipeline.
Maintenance reads competed more often (39.94%); distinguish these denominators.

V14 admits same-pipeline requests concurrently while no ready work is queued.
Publishing a competing request closes sharing; before detaching ready requests,
the owner changes to exclusive mixed selection. A deterministic test holds the
admission owner and requires independent callers to proceed, then publishes
maintenance and requires pressure ordering. No resource capacity is added.

Initial v14 qualification failed two tests. The continuation-read test checked
raw files after reopen could create a promotion output beside its input; its
identical geometry assertion now runs while closed, and reopened byte/value
checks retain normal background activity. No settings or assertions changed.

The upper-level merge test exposed a production stall, reproduced1/12 at the
same sanitizer concurrency. The unfinished range waited29.24s inside the older
per-merge byte limiter before its idle writer could receive data. Its minimum
rate was86.6154 bytes/s, derived from caller idleness; no device capacity
measurement justified it. Source, failed binaries/logs, diagnostic stacks and all
outcomes are retained in qualification-v14-attempt1.tar.gz with a verified receipt.

Corrected v14 exposes pressure-mode merge I/O to the shared selector without
those earlier rate/share and range delays. Per-merge accounting and optional-work
classification remain, along with every configured worker/buffer/memory bound.
Other scheduler modes retain their previous merge pacing. A new deterministic
test holds one request outstanding and verifies that a zero earlier rate/share
cannot withhold the next ready request; exact accounting and returns are checked.
The original merge test keeps its assertions and30s deadline unchanged.

Corrected source manifest:8a36c1695b17e39380651aa2dfacd9c5f412a650002e6aac2d37e98bf9dc6d3d.
Full qualification attempt2 passed at18:21:57Z: focused macro-off/ASan/UBSan/TSan,
248 release,42 pressure integration,140 ASan/UBSan tests. Owner
qualify_corrected_v14.py, PID181346/exec22105, is building the exact benchmark
profiles and checking their models before archiving and launching A.
A14 completed normally18:42:17Z in packet ready-v14.OWdN0s. Full load257.823s/
3,878,620 inserts/s; full A662.695s/1,508,990ops/s, +8.1132% vs v12.
Cleanup2.15851s; peak RSS2,069,500KiB. All1B operations and separate10k
reopened reads/decode passed. Archive and assessment are preserved. E/TX
have not run on this candidate, so this is an A result, not joint acceptance.
Settled-close negative-query FPR was6.6753%; separate reopen measured2.8710%.
Both measurements remain visible. V12 A/reopen had no comparable final probe.

The normal-A capture wait-diagnostic-183158 measures15.922us admission per disk
read (v13 normal28.572us),5.2 sampled sleepers and78.8 issued reads. However,
29.13% of admissions contend while only0.0684% participate in mixed ready
selection. Later periodic samples show callers waiting with no compaction I/O
outstanding. Repeatedly claiming an idle selector creates a same-pipeline queue;
handoffs then keep that unnecessary queue alive. No correctness requirement
needs a priority decision between those otherwise independent callers.

V15 retains read-only same-pipeline sharing after selection becomes idle.
A published request or active mixed selector disables that path. The hint
follows actual admission and conveys no resource capacity, favored priority,
or historical service debt. Existing pressure/cost/FIFO/lifetime tests remain;
new checks require idle same-pipeline callers to create no selection work.
Only the gate and its test differ from frozen corrected v14.
Frozen v15 manifest:a46c8be9a33447942785372af30d0c9b73052ce1c84cc183fc5dab8618752ce4.
At18:59:12.79Z, focused macro-off/ASan/UBSan/TSan,248 release,42 pressure
integration and all140 ASan/UBSan tests passed. Total qualification832.96s.
The exact KV/TX benchmark profiles are now building; their small native
configuration/model checks follow. Full suites qualify this engine revision
once and are not repeated separately for each benchmark executable or workload.
Current owner continue_ready_v15.py PID346387/exec63568 will complete A15.
Matrix owner complete_matrix_v15.py PID346467/exec35350 then completes E15
and TX15 for joint review. No performance change is planned before those
three results. No build/test load overlapped A14.

A15 completed normally19:19:15Z:1,551,420ops/s (+11.1531% vs v12,
+2.8118% vs v14), cleanup2.30513s, peak RSS2162936KiB. All1B operations
and the separate10k reopened read/decode checks passed. Whole-A point-read
admission fell from16.7750us to0.074326us per disk read; average admission
waiters fell6.63452 to0.03278. A normal20s capture had zero sampled waiters.
Mean read latency120.06us,p99421.63us; p99.91340.41us slightly exceeds
baseline1332.22us. Settled routing10.24783bpe excluding fences, measured
negative-query FPR4.7438%, zero duplicates. Both full cleanup and archive
verification are complete; assessment-kv-a-v15.json retains comparison caveats.
E15 launched automatically19:19:55Z on the exact same revision, packet
ready-e-v15.jxuHSQ; full TX follows. No intervening optimization or rebuild.
Joint acceptance is still open.

E15 revealed that admission ordering alone does not establish effective
priority under continuous scan traffic. At matched100s it completed4.018M
operations versus retained v12's10.845M; at230s9.220M/30M. A read-only20s
capture found no sampled admission sleepers, scan I/O scope1.422ms,
compaction-write I/O scope1.326s and WAL-write scope0.953s; CPU about4 cores.
Kernel stacks found14 threads blocked inside direct pwrite. This is evidence
of writes delayed after admission, not a demonstrated device-capacity limit
or an acceptable performance tradeoff. Capture and kernel stacks are in the
E packet and will be archived with its full result.
Follow the explicit order: finish E then TX without another implementation
change. Assess the complete matrix before selecting the next correction.

User's next design direction,19:32-19:34Z: outstanding scan work should feed
back into compaction pressure; the scan/Get balance must continuously change
how strongly compactions are driven. This secondary feedback was useful in
the preceding implementation and must be integrated into the clean mechanism.
Discussion only so far; no engine edit or change to the E -> TX order.

Code evidence: ScanFoldPolicy::Observe measures per-database scan/Get device
bytes and estimates removable startup-page work. OptionalIoShare contains
mix/interference feedback, but pressure mode bypasses the older execution
limiter. PressureFullness combines Gets/scans into one caller fullness and
takes max(tier debt, fold relief). FoldReliefScope sets the relief fraction
once at an optional job's start, then clears it on exit. The ongoing I/O
priority therefore lacks the continuously changing scan/Get contribution.
Proposed direction: current outstanding scan demand raises the priority of
compaction that removes that demand; account full read+write cost, reduce the
contribution as benefit disappears or competing Get demand rises, preserve
independent required-space pressure. This is a proposal, not a tested fix.
It must be coupled to effective submission selection: today's near-zero ready
contention proves that a weight-only change cannot by itself control service
already queued at the device. Avoid inventing an arbitrary depth or claiming
that admission order provides bandwidth shares.

Next implementation decision, under review while TX15 runs:

- E's small optional merge admitted10.55GB over309.63s. It then started a much
  larger merge that remained unfinished at close. Captured writers were already
  inside direct I/O; another priority value at the existing selector alone
  cannot resolve their lack of service.
- Keep the fast path for independent Gets. Make current outstanding scan work
  feed additional pressure into compaction that actually removes physical scan
  work; decrease that contribution when point demand rises or benefit disappears.
  Required space progress remains independent. No workload-name conditions.
- The useful distinction from v12 is progress by a pipeline versus completion of
  particular old requests. Returning real transfer service from another request
  in that pipeline must permit further independent work. Returning its accounting
  charge must never return the held request's charge or release its buffers.
- A candidate secondary scan feedback mechanism can bound scan replenishment
  relative to that actual compaction progress, while preserving ready selection
  and unrestricted independent Get submission. This is a proposed design, not
  implemented or accepted. Its control must use live demand and useful relief,
  not fixed sleeps, an invented device depth, or historical credits.
- Tests must cover continued Get progress with a held write; a stalled
  compaction cannot be passed by unbounded scan replenishment; later completed
  compaction transfers permit progress despite an older held request; full
  initial producer concurrency; declining scan demand; and exact short/error
  accounting. Preserve existing recovery/publication/memory assertions.

The relevant published scheduling distinction agrees with the local evidence:
ordering requests before dispatch does not alone regulate the service received
by requests executing concurrently. See FlashFQ section4.2,
https://www.usenix.org/system/files/conference/atc13/atc13-shen.pdf .
Its fixed throttling threshold is not a proposed Axiom setting.
The next representative test is E, then A and TX only after E has recovered.
No implementation or build begins before the current TX run is resolved.

Implementation decision prepared while TX15 finishes:

- Keep ready selection and the independent Get path. Add per-database feedback
  between physical scan waves and compaction reads/writes, using the existing
  maximum-transfer-size accounting. It must not mix another database's demand
  or completions into this feedback.
- Track how far completed scan transfers have advanced relative to completed
  compaction transfers, separately for reads and writes. Current removable
  scan work, discounted by competing foreground traffic, determines the
  relative pressure. Stop scan replenishment only when this weighted lead
  exceeds the compaction work already outstanding. This bounds bypass of a
  stalled pipeline without inventing a device depth or waiting for a particular
  old request. Later compaction completions reduce the lead immediately.
- Charge completed scans rather than first admissions, preserving the initial
  producer concurrency. Do not accumulate unused compaction credit. Discard
  stale lead when the relevant work drains. Existing producer buffers still
  bound all submitted and waiting work.
- Observe compaction ownership through its existing OptionalCompactionIo
  permits: reads release after actual completion; writers release before buffer
  reuse/publication. Preserve all error, retry, cancellation and drain behavior.
  These hooks never delay compaction or its completion workers.
- Refresh the scan/Get contribution from per-database observations while a
  merge runs. Register each active merge's direct run reduction, with balanced
  lifetime accounting, rather than setting one global hint at job start and
  clearing another job's contribution on exit. Target selection still prices
  the complete read+write work, including any resident run.
- A pending physical scan wave remains demand even when no wave completes in
  a sampling interval. Otherwise admission control would erase its own pressure
  signal and repeatedly reopen unrestricted scans. Preserve the last observed
  scan demand only while physical scan work remains outstanding; current Get
  traffic must still reduce its relative contribution.

Focused checks will cover bounded bypass of a held write, later completion
despite an older held operation, full initial scan concurrency, separate read
and write progress, changing demand, instance isolation, exact release, and
lost wakeups. Existing Get-independence tests remain unchanged. The implementation
and representative performance are still unverified; E15's write-starvation
measurement is the reason for this change, not evidence that it will succeed.

An A14 reporting bug initially expected only interrupted-close metadata.
The parser now accepts either that record or actual settled memory/FPR rows,
requiring the relevant evidence. Original failed report and waiting-coordinator
refusals are preserved; the benchmark and reopen were not rerun.
