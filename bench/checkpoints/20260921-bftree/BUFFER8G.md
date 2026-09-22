# Bf-Tree 8 GiB buffer replacement, 2026-09-21

SUPERSEDED 21:46Z: p5ygpuju/A was intentionally stopped per fresh user request
21:40:55Z, its partial results retained/hashed, and only its disposable data
file retired. New ACTIVE 64 GiB run is cvdblfnf/A, start 21:46:06Z.
See BUFFER64G.md for exact current identities and next actions. All older
"active" and "approval pending" entries below are historical. The stop
request is consumed and does not apply to the 64 GiB replacement.

## Current exact state (20:45Z)

User approved an 8 GiB native buffer and then explicitly approved stopping
the current 4 GiB run, deleting only its reproducible test database, retaining
logs/profiles, and starting the replacement. This is a larger-memory tier, not
an equal-RSS claim against Axiom. Actual RSS/HWM must be reported.

ACTIVE root: `/home/ubuntu/axiom-bftree-5b.20260921.p5ygpuju`.

- Controller: `axiom-ycsb-native-calibration-bftree-sweep-p5ygpuju.service`,
  started 20:43:33Z, PID 115033, start ticks 43381528.
- Arm: `runs/A`, unit `axiom-ycsb-postload-native-bftree-a-5b-p5ygpuju.service`,
  started 20:43:33Z, service PID 115040 / ticks 43381539.
- Native PID 115048 / ticks 43381550; wrapper 115047 / same ticks.
- Database: `/mnt/nvme1/axiom-bftree-5b-p5ygpuju-A.2mmdeg_c/database`.
- No stop request applies to this replacement. Prior approval is consumed.
- 5B load / 1B workload A, 96 load/run clients, original 142-byte pairs,
  hashed insert order, 16 KiB pages, min4/max2048, IoUringBlocking, WAL OFF,
  snapshots OFF. Startup-only adapter fallocate 1.25 TiB, included in timing;
  observed allocation duration 0.271684 s. No prewritten/zero-fill shortcut.
- Only native setting changed: buffer 4 -> 8 GiB. Native binary unchanged:
  SHA256 `7471f8a43b03676293047ec2d4714c3074b49ab158bacdcd626b8732bcefc17f`.
- Memory profile `buffer8g_rss11p3g_20260921`: 8,589,934,592-byte buffer;
  RSS/HWM watchdog 12,133,282,611 bytes (11.3 GiB), retaining the old 3.3 GiB
  non-buffer allowance. This is a safety ceiling, NOT a predicted HWM.
- No swap, 64 GiB NVMe floor, 384 MiB root floor, seven-day deadline remain.
- Live native configuration and direct-I/O descriptor check PASS. Data/WAL
  file-cache residency zero in samples. No native/compiler rebuild this turn.
- At 110 s: 214,258,637 loaded, 1,947,806/s cumulative, 1,332,292/s last60s;
  observed process RSS/HWM 8,588,380 KiB (about 8.19 GiB).

ACTIVE detached successor queue:
`/home/ubuntu/axiom-wal-off-followups.20260921.3g72540n`.
User unit `axiom-ycsb-wal-off-followups-20260921-3g72540n.service`,
started 20:44:28Z, PID 115676, ticks 43386993. WAITING_FOR_BFTREE.
Bound to the new exact service/native identities; after validated completion:
Axiom -> Splinter -> Rocks. Reuses prepared Axiom packet iqbcm8b3 and qualified
Rocks build 3bf400ox; Splinter qualification remains before its full arm.
No automatic retry, stop, or deletion. Failure/replacement halts the queue.
Rocks' 1.5 TiB startup free-space rule is unchanged and will still require a
future explicit payload-retirement decision if retained data prevents launch.

## Stop/deletion sequence: old bwy6tded/A only

- Approval first observed 20:39:56Z; exact receipt in old arm:
  `STOP-REQUEST-20260921T203956Z.json`.
- Tracked stop helper stopped old service 97650; native 97658 and wrapper
  97657 gone. Controller HALTED 20:40:36Z; old successor izya36vk HALTED
  20:40:38Z without launching another engine. These were expected consequences
  of an intentional user-requested replacement, not a database-error finding.
- Last heartbeat: 1,116,654,037 inserts / 3010 s = 370,981/s; last60s 213,815/s.
  Last sampled native HWM 5,572,997,120 bytes. No A phase or normal cleanup;
  explicitly INCOMPLETE_NOT_A_5B_SCORE, not a completed benchmark or final HWM.
- Removed ONLY `/mnt/nvme1/axiom-bftree-5b-bwy6tded-A.ty6_l6k8/database`,
  after validating service inactive/PID0, dead processes, directory identity
  (device66310/inode7812761976), and regular file identity
  (device66310/inode7812761978, uid1000, one link, size1374389534720).
- Deletion completed by 20:42:25Z; not recoverable, but reproducible. XFS freed
  the extents asynchronously. First preparation correctly rejected insufficient
  space before creating/launching a replacement. By 20:42:54Z available space
  was 1,589,288,443,904 bytes; preparation then succeeded.
- All root source, binary, logs, samples, diagnostics and receipts retained;
  28 stopped-arm artifacts hashed in `stopped-results.sha256`, verification PASS.
  Deletion receipts: `SCRATCH-REMOVAL-INTENT.json` / `SCRATCH-REMOVED.json`;
  incomplete result: `STOPPED-RESULT.json`. No other payload deleted.

## Early matched-count evidence, not a steady-state/full-score claim

10-second heartbeat interpolation with nearest 250 ms device samples:

| Metric | 4 GiB bwy6tded | 8 GiB p5ygpuju |
| --- | ---: | ---: |
| Time to 200M inserts | 154.380 s | 99.424 s |
| 100-200M inserts/s | 951,357 | 1,600,078 |
| 100-200M host read B/insert | 1,230.685 | 432.769 |
| 100-200M host write B/insert | 1,381.142 | 535.693 |
| 100-200M CPU us/insert | 10.894 | 5.689 |

Important: the 8 GiB buffer was still filling during part of 100-200M (sampled
RSS 5.68 GiB at100M, 8.17 GiB at200M). More deferred work is possible; verify
later fixed-memory intervals and eventually normal cleanup before claiming
a sustained improvement. Host-device counters include filesystem traffic,
not per-file or NAND accounting. Device millisecond/await counters omitted
because earlier samples contained non-monotonic/implausible timing values.
No fresh control was launched. The old run is an intentionally stopped partial
load and was briefly profiled, not a final score or exact adjacent control.

### 20:46:57Z: next interval after initial buffer fill

At200s,301,064,039 loaded:1,505,320/s cumulative,887,340/s last60s;
current RSS/HWM8,687,788KiB (~8.29GiB). Interpolated300M point:

| Metric | 4 GiB bwy6tded | 8 GiB p5ygpuju |
| --- | ---: | ---: |
| Time to300M | 315.200 s | 198.821 s |
| 200-300M inserts/s | 621,813 | 1,006,073 |
| 200-300M host read B/insert | 2,226.105 | 968.857 |
| 200-300M host write B/insert | 2,265.837 | 1,137.961 |
| 200-300M CPU us/insert | 14.236 | 8.6005 |

About1.62x interval throughput,49.8%fewer host-write bytes,39.6%less native
CPU/insert. Unlike100-200M, both runs' buffers were already fully resident at
the start of this interval. This supports more effective aggregation at this
scale, not merely unused RAM filling. Still not a5B result or cleanup-inclusive
claim; rates continue falling with database size. All original caveats apply.

### 20:57Z: advantage persists through 600M, rates still declining

At 790 s, 670,660,458 loaded: 848,937/s cumulative, 487,769/s last60s;
observed RSS/HWM 9,117,872 KiB (8.70 GiB). The system controller and arm
remain active with the same identities; the user successor service remains
WAITING_FOR_BFTREE. No swap, about 200 GiB NVMe free and 1.30 GiB root free.

| Load interval | 4 GiB inserts/s | 8 GiB inserts/s | Speedup | 4 GiB host write B/insert | 8 GiB host write B/insert | 4 GiB CPU us/insert | 8 GiB CPU us/insert |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 300-400M | 492,599 | 780,308 | 1.584x | 2,992.647 | 1,622.734 | 15.9631 | 10.5890 |
| 400-500M | 411,803 | 662,576 | 1.609x | 3,607.036 | 2,021.547 | 16.9030 | 11.6604 |
| 500-600M | 346,068 | 583,441 | 1.686x | 4,423.499 | 2,433.670 | 18.9868 | 13.1777 |

Time to 600M: 1,049.999 s with 4 GiB versus 649.298 s with 8 GiB.
During 500-600M, host reads were 4,757.142 versus 2,412.698 B/insert;
host writes fell 45.0% and native CPU per insert fell 30.6%.
The buffer increase improves work per insert at matched scale, but does not
eliminate increasing I/O amplification or the declining rate. No prediction
that the latest rate is steady-state. The 8 GiB tier uses more actual RSS;
this is not an equal-memory comparison or a completed 5B result.
Same interpolation, host-I/O, prior profiling and incomplete-control caveats.
The comparison helper was extended to later milestones in memory only;
no native, runner, frozen input, mount or file-flag changes were made.

### 21:10Z: first billion loaded; matched benefit remains

At 1,590 s, 1,008,766,224 loaded: 634,444/s cumulative, 402,746/s last60s;
observed RSS/HWM 9,405,732 KiB (8.97 GiB). Still the same active load, no
configuration changes. Latest controller/queue checks at 21:09Z were healthy,
with no swap, ~200 GiB NVMe free, ~1.30 GiB root free and WAITING_FOR_BFTREE.

| Load interval | 4 GiB inserts/s | 8 GiB inserts/s | Speedup | 4 GiB host write B/insert | 8 GiB host write B/insert | 4 GiB CPU us/insert | 8 GiB CPU us/insert |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 600-700M | 313,350 | 504,097 | 1.609x | 5,043.566 | 2,853.623 | 19.8304 | 14.1166 |
| 700-800M | 289,752 | 452,374 | 1.561x | 5,583.664 | 3,195.137 | 20.4456 | 14.8610 |
| 800-900M | 264,225 | 414,840 | 1.570x | 5,991.582 | 3,518.555 | 21.0891 | 15.4033 |
| 900M-1B | 250,731 | 391,605 | 1.562x | 6,307.824 | 3,708.734 | 21.5686 | 15.9622 |

Interpolated time to 1B: 2,491.554 s (41m31.6s) with 4 GiB versus
1,565.145 s (26m05.1s) with 8 GiB. Cumulative throughput 401,356 versus
638,919/s. Last matched 100M uses 41.2% fewer host-write bytes and 26.0%
less CPU per insert; host reads 7,060.384 versus 3,929.599 B/insert.
8 GiB write amplification is now ~26.1x relative to 142 logical bytes,
versus ~44.4x for 4 GiB. The benefit persists, but amplification still grows.
This remains a partial load, not a 5B result or cleanup-inclusive score.

### Interpretation requested by user: updates, fixed widths and memory ratio

User asks whether the paper's update efficiency reflects existing records and
a relatively stable tree, the cache/data ratio, and fixed-width keys/values.
Source confirms a specific fast path: `src/nodes/leaf_node.rs:1101-1134`
finds the existing key and, if old value length >= new length, copies the
new value into its old storage and returns without consuming new page space.
If the value grows, lines 1131 onward require fresh space and move the record;
insufficient space returns false. This applies when the record is found in
the page being modified; a missing mini-page record can still need insertion.

Do NOT infer zero splits or zero disk I/O for same-size updates. The native
mini-page merge performs a conservative capacity check before applying its
records (`estimate_merge_size` / `merge_mini_page`, lines 1783/1826), and the
dirty base-page drop path writes a full leaf page. No split-frequency
measurement was collected, and no engine changes were made.

Paper section 6.1: 200M initial 32-byte records (16-byte key, 16-byte value),
2 GB cache, Zipf 0.9, warmed runs; sections 5.4/6.3 describe existing-key
updates. Rough logical memory/data ratio ~30%, versus 8 GiB / 710 GB ~1.2%
at our target 5B (about 6% at 1B). This is a ratio illustration, not physical
tree occupancy. Both effects can matter and interact; no quantitative
attribution of the published/live performance gap has been established.

Fixed-width remains a valid shared baseline, not evidence of performance
under variable-size workloads. Future size-distribution evaluation must
distinguish (a) different sizes across keys that stay constant per key from
(b) values growing/shrinking across updates. Variable key lengths affect
fanout/comparison/metadata, but an ordinary value update preserves the key.
Control mean live bytes, RSS, operation mix/locality and use identical
generated operations across engines. Do not silently change the running
fixed-width arm: the adapter currently explicitly enforces its fixed schema.
The upcoming A phase has existing-key updates, but also changes operation
mix/locality from load, so it is not a clean isolation of the overwrite effect.

Primary sources:
- https://vldb.org/pvldb/vol17/p3442-hao.pdf
- https://github.com/microsoft/bf-tree/blob/ca6130715eeba872682747852b5da2cde32838aa/src/nodes/leaf_node.rs

### 21:19Z: monitoring remains active; last matched control interval

User explicitly reiterated continuous monitoring: do not end the active turn
with another provisional status, and side questions do not end monitoring.
Keep waiting/polling with the provided interruptible wait mechanism, reporting
phase/count/cumulative and recent throughput every 40-50 seconds. Stop only
for completion, explicit redirection, or a concrete blocker needing a choice.
This request grants no stop/restart/deletion or benchmark-configuration change.

At 2,120 s, 1,188,010,815 loaded: 560,382/s cumulative, 312,845/s last60s;
RSS/HWM 9.2694 GiB. Same active system controller/arm/native identities and
user successor service. No errors, swap or data-file cache residency; ~200.14
GiB NVMe free and 1.30 GiB root free. Queue still WAITING_FOR_BFTREE.

The final full matched 100M interval supported by stopped bwy6tded/A is
1.0-1.1B: 227,298/s with 4 GiB versus 355,602/s with 8 GiB (1.5645x).
Host read B/insert: 7,711.677 vs 4,405.588; host write B/insert:
6,854.017 vs 4,140.814 (39.6% lower); CPU us/insert: 22.5379 vs 16.6564
(26.1% lower). Time to 1.1B: 2,931.506 vs 1,846.358 seconds. The new
interval's host-write amplification is ~29.16x relative to 142 logical bytes.
Do not extrapolate the partial old control into larger measured comparisons.
No new profile, control, native build or configuration changes were made.

### 21:36Z: 30% loaded; larger-budget proposal NOT yet authorized

At 3,180s, 1,503,538,575 / 5B loaded: 472,811/s cumulative, 289,527/s
last60s; RSS/HWM 9.4617 GiB. Same p5ygpuju/A identities, active guards and
3g72540n successor. No errors/swap, ~200.14 GiB NVMe free, 1.30 GiB root.
Continuous monitoring remains explicitly requested; do not end the turn for
a side question or because another progress milestone was reached.

User asks about a substantially larger cache as a separate performance/memory
comparison tier. Suggested 64 GiB native buffer, with actual total RSS/HWM
reported separately. At 5B x 142 B (661.24 GiB logical data), native buffers
8/32/64/128 GiB represent ~1.2/4.8/9.7/19.4% of logical bytes. 32 GiB at 5B
has the same rough buffer/data ratio as 8 GiB at 1.25B, where interval rates
are already ~300k/s. This is only a sizing heuristic, not a throughput
prediction. Host MemTotal 265,984,983,040 B; MemAvailable ~248,826,912,768 B
(~232 GiB) at 21:35Z, so 64 GiB is feasible. Native power-of-two rule checked.

Asked in ordinary chat whether to replace p5ygpuju/A with 64 GiB, preserving
all measurements and retiring ONLY this run's disposable database. No reply
yet: NO new stop/deletion authority, NO replacement launch, NO runner/engine
configuration change. Prior bwy6tded stop/deletion approval stays consumed.
Continue the 8 GiB run and monitor while waiting for this optional decision.
If approved, bind the new request timestamp to p5ygpuju/A's exact identity,
use the tracked stop helper, preserve/hash its partial result, implement/test
an explicit larger memory tier, and bind any successor queue to the new run.
Do not infer a minimum required cache or all-workload collapse from partial
load curves; keep the future variable-width study separate.

## Verification / next action

27 tooling tests PASS: explicit memory tier, unchanged workload properties,
per-arm buffer/RSS propagation, larger guard enforcement, rejection of
undeclared/mismatched tiers, legacy validation, direct-I/O/WAL policy,
exact-identity stops and follow-up queue checks. `git diff --check` PASS.
No commit/push requested or performed; unrelated dirty worktree preserved.

Continue monitoring p5ygpuju/A and compare later matched-count intervals,
without extrapolating the old control past 1.1B. Follow the 5B load and 1B A
to normal completion; watch actual HWM against the approved 11.3 GiB guard
without assuming metadata growth is linear. Keep filesystem timestamp optimization separate:
the settled profile in PREALLOCATION-SCALE-DIAGNOSIS.md identifies high-frequency
timestamp metadata locks, but no O_NOATIME/file-flag/mount change was made here.
Parent objective remains valid WAL-off 5B/A results for all four engines;
the current run and tracked queue, not this early comparison, carry it forward.
