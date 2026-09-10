# V28: aggregate flush service, not a configured-worker multiplier

Parent objective remains improving load throughput and avoidable low/medium-I/O
windows with unchanged TRLMap structure, witness quality, routing memory and
transient bounds. V28b is now the verified working baseline (final results below).
The preceding V27 baseline loaded2B in815.185s at2.45343M/s,
cleanup7.13271s, CPU10136.44s, RSS3623672KiB. It saved17.270s of foreground load
and18.043s including cleanup versus V26. Full calibration finished EXIT0 at
14:18:15UTC; post R322.2/W3343.5, mixed133.5R+3258.0W=3391.5MiB/s.
See `flush_io_gaps_2026-09-10.md` for exact frozen binary, results and profiles.

V27 final ledger has1915 complete305-column rows; logical=physical2B,
duplicate/staging/retiring/migrating0, all live reservations0, RSS/VA
reconciliation0 and stability1.308 streamed merges,0 transient violations,
max gate157570420B. Raw routing2417010080B (9.66804032BPE), plus logical fences
2651431305B (10.60572522BPE). Negative-probe FPR.063246, mean false candidates
.065358. The completed286GiB V27 store was removed after verifying exact path,
EXIT0, inactive unit/MainPID0 and absent runner1120038/YCSB1120421;626GiB free
afterwards. Logs/profiles/frozen source and binary remain. Store deletion is
not recoverable there.

## Why this candidate

V27 still spends345.42 sampled seconds in flush production outside higher-
priority merge stages, including198.62s below1GiB/s and138.70s at1–3GiB/s.
An inspected1.4s production window has1–2 active primary flush jobs, other
workers asleep, .91GiB/s and9.34cores. This is limited active parallelism, not
proof that all flush producers wait on a saturated disk. The608MiB pipeline
cannot fund eight large sets simply because eight workers are configured.

The old estimator averaged individual flush bytes/duration and fed that value
to one global client pacing clock. Its relaxed read/modify/store updates could
also overwrite each other. Correct aggregate service semantics are a concrete
candidate; they are not proof of a performance win. A separate same-page copy
fast path is deliberately NOT part of V28.

## Implementation contract

`FlushServiceRateEstimator` is externally serialized fixed scalar state,
at most128bytes, with no normal-path heap allocation. A global union-busy clock
advances while any physical flush batch owns work. Each completed successful
job contributes its observed bytes/duration across its completed interval to
an exponentially weighted numerator; the denominator integrates busy time
once. This is reconstructed completed-job service, not speculative progress.

The first successful duration defines q, with the prior1ms measurement minimum.
The characteristic horizon is `tau = -q/log(7/8)`, reproducing the old1/8 EWMA
forgetting over q. It is frozen while jobs overlap and may change only on an
idle boundary, preserving the previous unrounded rate. Unfinished/failed jobs
credit no bytes; failures/zero-duration jobs never refresh the success stamp.
Tokens are start positions, not unique IDs; the owning RAII guard guarantees
exactly-once finish. Mixed-duration simultaneous first completions may select
different initial horizons; this is not claimed order-independent.

Database integration starts at `FlushMemtableSets` ownership and finishes with
the existing `ImmutableSetGuard`, only after successful metadata publication,
reader drainage, source destruction and reservation release. Early/shutdown
returns finish with zero credit. The new mutex holds only clocks/scalars/atomic
publication, never I/O, ownership waits, or other DB locks. `Put` still takes
no estimator lock. Cold opt-in completion logs are outside the mutex but have
nonzero observation cost.

The existing stale-rate halving uses the latest successful duration directly,
independent of the epoch-frozen smoothing horizon, not one job's bytes divided by
aggregate rate (which would incorrectly shorten it as concurrency increases).
Configured floor, L0 divisor, memory reservation and physical run gates are
unchanged. No routing code, geometry or memory funding changes in V28.

## Completed validation and new working baseline

V28b tracked EXIT0 at14:48:52UTC; unit inactive/MainPID0 after post calibration.
Load2B in745.795s (2.6817M/s), cleanup7.23054s, inclusive753.02554s.
Versus V27: throughput+9.3042%, inclusive throughput+9.2018%,69.390s foreground
and69.29217s inclusive time saved. Versus V26 at the start of this optimization
sequence: throughput+11.6198%. These are observed completed-run comparisons,
not a repeated-run confidence interval. No reference reruns were performed.

User8055.59+system2176.85=10232.44 CPU seconds,0.947% more than V27 despite
the shorter elapsed time: this candidate improves overlap, not total CPU work.
Peak RSS3645604KiB=3.4767189GiB,21.41797MiB above V27 (+0.605%).
Minor faults699305010. Maximum insert stall23.20288973s versus21.00507443s:
the large-compaction hard stop remains and its maximum did NOT improve.

1628 complete305-column ledger rows; settled logical=physical2B, all
duplicate/staging/retirement/migration debt0, all live memtable/workspace/route
reservations0, RSS/VA reconciliation0; routing/bucket-metadata/run-I/O stability1.
327 streaming merges,0 transient-cap violations,max gate148650958B.
Raw routing2494169040B=9.97667616BPE, with logical fences2727482619B=
10.909930476BPE. Raw routing is73.5845MiB higher than V27 (9.66804032BPE),
still the same broad BPE class; representation, configured quality and transient
bounds are unchanged, but the live geometry/populations are not identical.
FPR.061115, mean false candidates.063080, versus V27 .063246/.065358.

V28b emits2554 flushes versus2392 in V27; all2B records emitted successfully.
The final major merge populations also differ. Do not attribute differences
between particular merge durations solely to the estimator. Equal2B end-to-end
throughput and complete bandwidth bins are the relevant acceptance measures.

Post calibration R373.5/W3360.4MiB/s, mixed116.9R+3258.9W=3375.8MiB/s;
the mixed frontier did not improve over the reference. Standalone random reads
were faster than V27 in both pre/post samples, retained as a device-variation
caveat. That microbenchmark is not a sequential-compaction bandwidth ceiling.

All30 CTests and the refined100M+1M-E gate passed before the representative run.
The frozen V28b packet and completed logs/profile are retained, as is the V27
fallback packet. Source changes are included in this checkpoint; the wrapper now
identifies V28b as the existing baseline rather than requesting another control.
The2B store is retained. No benchmark or build is active at this handoff.

Original acceptance: independent analytic overlap/serial/partial/burst/idle/failure and
numeric tests; existing admission, flush, migration/recovery/scan and memory
checks;100M+1M-E gate; one2B candidate with250ms sampling against completed V27.
No new control. A local estimator correction alone does not complete the parent
performance objective. If rejected, retain V27 and execute the next supported
candidate without requiring another user prompt.

## Initial gate and timeout correction

Initial V28 packet `/mnt/nvme1/axiom-streaming-v28-aggregate-flush-engine.5W0MVSpr`;
SHA256 `0ba611a1736d8f125ca62296ddf52d44e1e4cf345f3f22e06bbb938dcf8d23e0`.
Gate `/mnt/nvme1/axiom-streaming-v28-aggregate-flush-gate.20260910T142545Z.NIT7z8`
completed EXIT0 at14:26:44UTC:31.9893s load (3.12605M/s),25.3363s workload
(39469.1/s),1.66239s cleanup.949849 scans/47991235items, all error counts0.
All30 preceding CTests passed in8.66s with AXIOM_TRLMAP_VALIDATE=1.

Before the2B run, completion logs exposed an unnecessary coupling: the smoothing
horizon and timeout both retained the first successful261ms duration through
a continuously busy epoch. Later job durations can grow. The corrected Sample
publishes the already-tracked latest successful duration (min1ms) as the timeout,
while retaining exactly the same frozen-tau rate calculation. Failures and
zero-duration completions change neither success stamp nor timeout. This is a
candidate refinement, not a failed correctness gate or a new reference control.

The initial gate's216 complete ledger rows settled at logical=physical100050151
with no migration/staging/retirement/duplicate debt, no live memtable/workspace
reservation or RSS/VA reconciliation gap. RSS935196KiB, CPU538.77s. Its15GiB
store was removed after verifying EXIT0, inactive unit/MainPID0 and absent
PIDs1158963/1158969. Evidence and frozen packet retained; store not recoverable.

## Refined V28b validation and representative run

Rebuilt successfully; all30 CTests again passed in8.66s with validation enabled.
The added sentinel test keeps one busy epoch open while successful durations
change250ms→800ms→400ms, with failure/zero-duration callbacks interleaved:
the independent rate oracle retains the same250ms smoothing quantum, but the
published stale timeout follows each successful duration.400ms silence after
the800ms job causes no halving. No other rate/ownership/geometry changes.

Frozen packet `/mnt/nvme1/axiom-streaming-v28b-aggregate-flush-engine.Yew6iyb9`:
binary SHA256 `9780bf1508c06953d5a2391864b9d6c7c4c9676dfb6ee113f44a8ed1c54c98c0`;
source patch SHA256 `46666a858fe0dd27026b41a164020916f654a73cec96ca80bbe31c81940c43a7`.

Gate `/mnt/nvme1/axiom-streaming-v28b-aggregate-flush-gate.20260910T143114Z.mBR5V1`
completed EXIT0 at14:32:10UTC.100M load30.6358s (3.26416M/s);1M workloadE
24.0963s (41500.1/s), cleanup1.3494s. Scans949983/48006422items, all errors0.
RSS874288KiB, CPU424.75+115.05=539.80s.202 complete305-column ledger rows,
settled logical=physical100050017; no debts/live reservations/reconciliation
gaps, route stability1.18streaming merges,0 cap violations,max gate8388510B.
Observed gate load+13.2% versus V27, but RSS is higher than V27's gate; verify
representative2B memory rather than assuming a constant high-water mark.

2B candidate launched14:33:16UTC (runner started14:33:17):
`/mnt/nvme1/axiom-streaming-v28b-aggregate-flush-2b.20260910T143316Z.Hbkv56`;
unit `axiom-ycsb-range-e-streaming-v28b-aggregate-flush-2b-20260910T143316Z.service`,
runner1174536.16clients,0cache,608MiB pipeline, same routing geometry, exact-K
and250ms light profiling; full pre/post calibration. No reference rerun.
No builds/tests/executable-source edits while this representative run is active.

YCSB PID1174783; profile
`/home/ubuntu/axiom-profiles/axiom-streaming-v28b-aggregate-flush-2b.GbvCQO7M`.
Load began14:34:48UTC. Pre calibration R381.2/W3354.1MiB/s;
mixed136.9R+3258.6W=3395.5MiB/s. Mixed frontier consistent with V27; standalone
random reads faster, retained as a device-variation caveat rather than ignored.

## Interim matched elapsed windows: first60s and first280s

Read-only integration of the existing files, without another profile or control.
V27 ledger epoch1789048981.235; V28b epoch1789050888.354. Both samplers miss
approximately the initial1.03s. Windows end at epoch+60 or epoch+280;
the latter was analyzed after V28b passed320s, safely behind live phase tails.
These are interim matched-time observations, not completed-load results.

| Window | Metric | V27 | V28b |
|---|---|---:|---:|
|First60s|Keys|176901154|195737913|
|First60s|Sampled seconds|58.963592|58.966101|
|First60s|Below1GiB/s seconds|11.750349|5.000585|
|First60s|1–3GiB/s seconds|20.712935|25.500153|
|First60s|At least3GiB/s seconds|26.500309|28.465363|
|First280s|Keys|725095286|808163479|
|First280s|Sampled seconds|278.963592|278.966101|
|First280s|Below1GiB/s seconds|68.502357|38.250629|
|First280s|1–3GiB/s seconds|83.998877|104.467538|
|First280s|At least3GiB/s seconds|126.462358|136.247935|

At280s V28b has11.456% more keys. Combined time below3GiB/s falls9.783067s;
excluding the first60s, the elapsed60–280s interval still improves7.820521s.
Thus this signal persists beyond startup, although much of the severe-low
improvement still shifts to medium bandwidth rather than full disk saturation.
Whole-window combined I/O3.198125→3.362396GiB/s, process cores13.249163→14.660104,
disk busy67.316919→70.975228%. This is higher useful activity at a higher CPU
occupancy, not a claim of lower CPU cost or equal work at the same elapsed time.

For first280s, default disjoint merge-producer time123.505964→134.935707s and
drain-only time17.537774→19.496127s. More keys mean different compaction progress;
these durations must not be presented as normalized costs of the same merge.
Optional flush priority subdivides only otherwise-unclassified intervals:

| First280s flush classification | V27 | V28b |
|---|---:|---:|
|Production classified seconds|116.102194|106.836714|
|Production below1GiB/s seconds|51.123751|25.036637|
|Production1–3GiB/s seconds|61.526856|78.021176|
|Production combined GiB/s|1.137504|1.278650|
|Production process cores|9.846614|11.354911|
|Routing classified seconds|7.110383|6.070206|

Raw direct flush-production trace overlap independently measures concurrency,
including production hidden beneath higher-priority compaction categories.
First60s active union51.664834→57.078525s, mean jobs while active1.509658→1.775383,
max3→4. First280s active union229.055667→245.874884s, mean jobs while active
1.491292→1.736885, max4 in both. Averaged over all280s, active production jobs
increase1.219960→1.525201. These counts come from timestamped production spans,
not immutable bytes, memory reservations, or configured worker counts.

Reproduce with `bench/analyze_axiom_io_phases.py RUN PROFILE --flush-phases
--start EPOCH --end EPOCH_PLUS_WINDOW`. Samples are interval averages clipped
at boundaries; precedence is classification, not exclusive CPU/I/O ownership.
No executable source, build, test or benchmark was changed for this analysis.

## Completed V28b load: fewer low/medium windows at equal2B work

The database process completed EXIT0:2B inserts in745.795s (2.6817M/s),
cleanup7.23054s. V27 took815.185s plus7.13271s cleanup. Foreground load saves
69.390s, throughput+9.3042%; inclusive time822.31771→753.02554s saves69.29217s,
throughput+9.2018%. Full-service post-calibration subsequently completed EXIT0
at14:48:52UTC; no executable edits/builds/tests accompanied the measurement.

GNU time CPU10136.44→10232.44s (+96.00s, approximately0.95%), peak RSS
3623672→3645604KiB (+21.417969MiB). The throughput result is not being presented
as a CPU reduction. The advisory estimator uses more useful concurrent service
inside the unchanged hard memory/admission limits.

Default whole-load bounds: V27 Unix1789048981.235..1789049796.420;
V28b Unix1789050888.354..1789051634.149. Covered intervals814.148592s and
744.761101s; both miss approximately their first1.03s. These bounds inherit
the memory-ledger epoch approximation described above.

| Combined read/write bandwidth bin | V27 seconds | V28b seconds | V28b minus V27 |
|---|---:|---:|---:|
|Below1GiB/s|273.652862|152.259429|-121.393433|
|1–3GiB/s|211.739667|261.988116|+50.248449|
|At least3GiB/s|328.756063|330.513557|+1.757494|
|Combined below3GiB/s|485.392529|414.247545|-71.144984|

Thus low/medium-bandwidth duration falls materially with actual end-to-end
improvement, not merely with a lower kernel timer. Some severe-low time still
moves into medium bandwidth; this is not continuous saturation. Average sampled
I/O2.881696→3.084485GiB/s, process cores12.419771→13.704890 and busy percentage
63.326999→67.391579. Threshold bins classify all sampled device traffic, not
exclusively SST writes or the operation responsible for the active phase label.

| Default disjoint phase | V27 seconds | V28b seconds |
|---|---:|---:|
|Merge producer|324.713718|328.172129|
|Drain without producer|59.697035|57.634318|
|Metadata|6.255627|6.257650|
|Retirement|15.735823|16.947670|
|TRL width rewrite|3.407889|4.172499|
|None of these categories|404.338500|331.576836|

Optional flush classification subdivides the final row, with unchanged
produce→route→sort→prepare-route→prepare→commit precedence:

| Flush category | V27 total seconds | V28b total seconds | V28b below1GiB/s | V28b1–3GiB/s |
|---|---:|---:|---:|---:|
|Produce|345.421844|295.092515|100.817408|184.957646|
|Route|28.319978|20.784045|12.814084|6.989898|
|Sort|9.389371|5.691053|1.964631|3.353127|
|Prepare-route|0.091747|0.054930|0.019475|0.032349|
|Prepare|1.603657|0.894172|0.480042|0.335204|
|Commit|1.685497|0.817150|0.414265|0.328673|
|Remaining none|17.826405|8.242971|5.261815|2.305978|

Production-classified I/O1.061968→1.198889GiB/s, process cores9.383822→10.856768,
busy43.651142→47.362789%. Its below1GiB/s duration198.620896→100.817408s is
almost halved; its medium duration138.700759→184.957646s increases.

Raw direct flush-production intervals, including those hidden by higher-priority
merge labels, confirm increased concurrency. Active union628.322107→597.362637s;
summed production948.431146→1031.874072worker-seconds; mean jobs while active
1.509466→1.727383; mean over the whole foreground load1.163455→1.383589;
peak4 in both. Foreground-intersecting production spans2391→2551, while complete
run totals including cleanup are2392→2554. This is a genuine geometry/scheduling
difference: compare equal2B completion, not an assumption of identical physical
flush batches or compaction inputs. Counts are from traces, not reserved bytes.

### Final large V28b merge, identified by population

The relevant occurrence emits400636032 routes into854851344 resident routes
(1255487376 involved), run.log32320–32368, currently named bucket-32. V27's
corresponding late merge emits428356144 into910275376 residents, so raw timing
differences are not an isolated same-work speedup. Both use128 batches,
1024 inner tasks,8 mutation lanes and4 fill lanes. V28b whole merge25.22s,
split-demand65.23 summed worker-seconds and insertion84.57 summed worker-seconds.

| Final V28b phase | Exact seconds | Combined GiB/s | Process cores | Busy percent |
|---|---:|---:|---:|---:|
|Producer|20.326153|5.895860|11.996022|95.354140|
|Drain|2.328863|0.810141|17.876771|45.294123|
|Metadata|0.523110|0.107233|0.322331|83.052436|
|Retirement|0.979720|0.158145|0.615254|75.023027|

All producer samples exceed3GiB/s. The drain still spends2.263073s below1GiB/s,
so the late routing tail is not eliminated. Phase-clipped interval averages
also include concurrent jobs and boundary effects; they are not per-job I/O.

Exact reproducible Unix windows: producer1789051511.246005..1789051531.572158;
drain1789051531.572165..1789051533.901028;
metadata1789051533.907562..1789051534.430672;
retirement1789051534.433919..1789051535.413639. Pass these using
`--window NAME:START:END` to the analyzer with the run/profile pair above.
