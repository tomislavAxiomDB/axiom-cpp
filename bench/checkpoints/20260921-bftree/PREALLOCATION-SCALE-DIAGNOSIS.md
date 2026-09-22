# Preallocated Bf-Tree: scale, I/O amplification, and RSS headroom

Observed 2026-09-21 20:18 UTC. This is a partial-load diagnosis, not a completed
5B result. The parent WAL-off comparison remains unfinished and running.

20:45Z SUPERSEDING LIFECYCLE UPDATE: user approved the exact replacement stop
and single-database retirement. Old bwy6tded/A is stopped/incomplete, its logs
retained and its sole disposable database deleted. New8GiB p5ygpuju/A and exact
successor queue3g72540n are active. See BUFFER8G.md for current IDs, tests and
early comparisons; the pending-approval language below is historical only.

## 20:38Z update: 8 GiB requested; no replacement started yet

User now says: "Ok also we can just run at 8gib then - close enough".
Interpreted explicitly in commentary as an 8 GiB native buffer, not total RSS.
Runner/validator support is implemented in the repository, leaving all active
frozen inputs and the native binary unchanged. Explicit profile
`buffer8g_rss11p3g_20260921` preserves the old 3.3 GiB non-buffer allowance:
RSS watchdog ceiling is 11.3 GiB, NOT a predicted HWM or an equal-memory claim.
The new profile is limited to WAL-off 5B A; defaults and earlier profiles remain
4 GiB / 7.3 GiB. Native settings differ only in buffer capacity.
27 tooling tests PASS, including propagation to per-arm properties/specs,
larger-budget enforcement, legacy validation, and rejection of undeclared or
mismatched buffer/RSS profiles. No native rebuild or new benchmark launched.

Execution is waiting for a precise lifecycle/storage decision, asked in chat:
"May I stop and replace the current run, delete only its reproducible 1.25TiB
test database to make room, and retain all logs and profiles?"
No response/stop authorization has yet been received. Do not apply any old stop
approval. Current database identity: device 66310, inode 7812761978, one link,
owned by ubuntu. Only ~200 GiB NVMe1 free; a new 1.25 TiB reservation cannot fit
alongside it. No payload has been deleted. If approved, timestamp/bind the stop
to bwy6tded/A's exact service identity, use the tracked helper, verify all native
processes gone, preserve incomplete-result evidence, then retire only that
identity-checked private database file. Old follower must halt before rebinding
a new follower to the replacement; reuse the prepared Axiom and Rocks packets.

After that decision, executable preparation (same qualified native binary/gate):

```sh
python3 /home/ubuntu/axiom-main/bench/checkpoints/20260921-bftree/campaign_bftree.py prepare /home/ubuntu/axiom-bftree-gate.20260921.lybt516o --wal-enabled false --preallocate-bytes 1374389534720 --buffer-gib 8
```

### Metadata owners: settled capture establishes both paths, not their speedup

Read-only captures in the live arm directory:

- `diagnosis-xfs-metadata-owners.bt/.txt`: raw kprobe acquisition/release pairing
  failed the hold-time sanity check (sum exceeded the exclusive window). Do NOT
  use those hold totals. Blocking-return coverage and attach/detach boundaries
  are possible sources; exact cause was not established.
- `diagnosis-xfs-metadata-fentry.bt/.txt`: typed fentry/fexit improved coverage,
  but exposed 247 overlap and 201 missing-entry events during the unguarded
  attach/detach window. Do NOT use as clean owner-share evidence.
- `diagnosis-xfs-metadata-settled.bt/.txt`: typed fentry/fexit, three-second
  attach settling period, explicit three-second armed window, disarm before
  detaching. Exact inode/device filter across all threads and kernel workers.
  This is the usable capture; records below supersede the tentative owner data.

Observed window 3.000000354 s, zero overlap/owner-mismatch/unmatched-release
counters. Six acquisitions lacked entry timestamps (calls already in flight at
window start); they still had valid acquisition/hold observations. One conversion
lock was still held at capture end. Counts/hold sums:

| Owner path | Acquisitions | Matched releases | Summed holds | Summed acquisition waits |
| --- | ---: | ---: | ---: | ---: |
| Read access-time updates | 20,222 | 20,222 | 0.072029318 s | 20.555755732 s |
| Write timestamp updates | 17,557 | 17,557 | 0.064127285 s | 18.979540798 s |
| Unwritten extent conversion | 4,761 | 4,760 | 0.125842309 s | 1.384273185 s |

Timestamp paths account for 88.81% of exclusive acquisitions; their holds average
about 3.6 microseconds, while acquisition waits average about one millisecond.
Conversion holds average about 26.4 microseconds. Summed matched exclusive holds
are 0.261999 s over the three seconds. Instrumentation is included; shared-reader
holds and scheduling/handoff costs are not fully attributed by this owner-only
capture. This supports a high-frequency metadata lock queueing/handoff issue,
NOT a claim that the whole benchmark is dominated by time spent inside an owner.

Current native IoUringVfs opens O_DIRECT|O_RDWR|O_CREAT, without O_NOATIME; the
mount is relatime. Suppressing redundant access-time updates on the private
benchmark database is an evidence-backed next candidate, distinct from buffer
size. It would not eliminate write timestamps or conversion. No file flags,
mount options, native code, prewritten payload, or live config were changed.
Do not combine that change silently with the requested 8 GiB-only comparison.

## Exact active run and scope

- Root: `/home/ubuntu/axiom-bftree-5b.20260921.bwy6tded/runs/A`.
- Unit: `axiom-ycsb-postload-native-bftree-a-5b-bwy6tded.service`.
- Native PID 97658, start ticks 43062647; service PID 97650, ticks 43062637.
- Started 19:50:24Z. No stop request applies to this replacement.
- 5B load / 1B A, 96 clients, 142-byte serialized key/value pairs,
  hashed insert order, 4 GiB native circular buffer, 16 KiB leaves,
  WAL OFF, snapshots OFF, direct data I/O, 1.25 TiB startup fallocate.
- At 1620 seconds: 774,149,193 inserts, 477,870/s cumulative,
  285,942/s last 60 seconds. RSS/HWM 4,987,224 KiB = about 4.76 GiB.
- Successor queue `axiom-wal-off-followups-20260921-izya36vk.service`
  is active, PID 98673, WAITING_FOR_BFTREE as of 20:17:23Z. After validated
  completion: Axiom -> Splinter -> Rocks, under the existing guards.
- User asked for explanation of degradation, memory, and amplification.
  No new stop, native-buffer patch, or replacement run authorized by these
  questions. No engine changes made for this diagnosis.

## Measured amplification

From run.log operation heartbeats and run-cpu-io.tsv sector counters. Milestone
times interpolate 10-second heartbeats; device samples are nearest in time.
Host-device bytes include filesystem/other device traffic, not a per-file trace
or SSD-internal NAND writes. Denominator is 142 logical bytes per inserted pair.
These are interval values, not full-load averages or final cleanup-inclusive WA.

| Insert interval | Inserts/s | Read B/insert | Write B/insert | Host write amplification | Total R+W amplification |
| --- | ---: | ---: | ---: | ---: | ---: |
| 100-200M | 951,357 | 1,230.685 | 1,381.142 | 9.726x | 18.393x |
| 200-300M | 621,813 | 2,226.105 | 2,265.837 | 15.957x | 31.633x |
| 300-400M | 492,599 | 3,071.592 | 2,992.647 | 21.075x | 42.706x |
| 400-500M | 411,803 | 3,802.385 | 3,607.036 | 25.402x | 52.179x |
| 500-600M | 346,068 | 4,757.142 | 4,423.499 | 31.151x | 64.652x |
| 600-700M | 313,350 | 5,527.458 | 5,043.566 | 35.518x | 74.444x |

Device millisecond/queue/await fields are deliberately excluded: earlier
comparisons found non-monotonic or implausible timing counters. Sector counts,
CPU ticks, and operation counts are independently usable. Two brief BPF captures
perturbed the active run; do not portray instrumented intervals as unperturbed.

Confirmed native dependency: eviction_callback -> try_merge_mini_page ->
load_base_page_mut (reads a leaf-sized temporary buffer) -> merge -> dirty
LeafEntryXLocked::drop (writes the entire temporary buffer). Splits can add work.
Source: pinned ca6130715eeba872682747852b5da2cde32838aa, tree.rs and
mini_page_op.rs. A 16 KiB rewrite amortized over four 142-byte inserts is already
28.85x write traffic, before other work. This is an illustration, NOT a measured
batch-size histogram. Increasing random-insert fanout with a fixed buffer is
consistent with fewer inserts amortizing each leaf merge; exact contributions
from eviction, growth, splits, and retries are not individually measured here.
Preallocation removes an EOF serialization edge, not this read/modify/write work.
Do not call the entire degradation unavoidable or pure device saturation.

## Remaining filesystem waits: a different lock

One 5-second capture at about 20:12:54Z, retained beside the active run as
`diagnosis-xfs-all-locks.bt` and `.txt`; process identity checked before attach.
Kernel 7.0.0-1012-aws; mount is XFS rw,relatime. Lock modes verified against
upstream xfs_inode.h: IOLOCK exclusive/shared = 1/2; ILOCK = 4/8.

- Zero captured exclusive IOLOCK acquisitions: no observed return of the old
  EOF-gap IOLOCK convoy in this capture.
- Shared IOLOCK entry-to-return time: 0.784167 summed thread-seconds.
- Exclusive inode-metadata ILOCK: 49.571170 summed thread-seconds acquiring;
  stacks are touch_atime and file_update_time_flags/kiocb_modified.
- Shared ILOCK: 131.667466 summed thread-seconds acquiring; stacks are read/write
  iomap extent lookup. Captured exclusive hold time totals only 0.141691 seconds.
- Capture follows the process's threads/io-workers, NOT all filesystem kworkers
  or xfs_ilock_nowait acquisitions. Thus it does not establish all blocking
  owners or prove that timestamp updates cause all metadata waits. Unwritten
  extent conversion is a candidate, not yet established.
- Entry-to-return time includes scheduling and instrumentation. Summed thread
  time is NOT elapsed critical-path share. No lost-event warning observed.

If another filesystem optimization is pursued, the next discriminating check
is inode-filtered owner/hold attribution including completion kworkers and
nowait paths. That distinguishes timestamp serialization from extent conversion;
do not blindly replace fallocate with a 1.25 TiB prewrite or change mount options.

## Why not a 6 GiB buffer under the 7.3-7.5 GiB RSS target?

The upstream Config validator and CircularBuffer constructor both require a
power-of-two capacity; logical-to-physical addressing uses capacity-1 bit masks.
This is not just an adapter restriction. Four GiB is the largest stock supported
buffer below the total-process target; eight GiB alone exceeds that target.
Inner nodes, page mapping, allocator state, and per-thread resources are outside
the buffer and grow during load. Current 4.76 GiB RSS is not a 5B HWM forecast.

The source itself describes power-of-two capacity as a modulo convenience.
Arbitrary capacity is a possible native improvement, not a fundamental limit,
but requires wraparound/concurrency/recovery tests and disclosure as a modified
baseline. Merely removing validation is incorrect. No such change was made.

Parent acceptance is unchanged: finish valid, bounded, WAL-off 5B/A results for
the engines, retaining incomplete candidates and caveats. The active detached
run and successor queue continue. Rocks still needs its 1.5 TiB startup free-space
guard satisfied; no authorization to retire retained payloads has been received.
