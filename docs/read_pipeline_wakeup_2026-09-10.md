# V26: interruptible compaction read-submission wakeup

Parent objective: further verified CPU/I/O efficiency and throughput improvement
within the existing routing structure and memory bounds. V26 now has a completed
2B improvement over the V24 (`d0a1e03`) reference and is the next working baseline.
V25's split kernel
reduced local large-merge CPU/work but its full 2B load was 0.89% slower; it
is not a promoted throughput win. Details and preserved run identities are in
`efficiency_candidates_2026-09-10.md`.

V26 adds only the I/O wake correction atop the current V25 candidate. Use both
existing full runs as references; never launch another control to compare it.

## Dependency removed

Previously the sole read worker entered `io_uring_wait_cqe` when its pending
queue was momentarily empty. A new Submit notified a different condition
variable, which could not interrupt that kernel wait. The new read could
therefore wait for an unrelated prior read to complete before being issued,
despite spare ring capacity. This was an avoidable submission dependency, not
a statement that the entire machine was idle or that this explains all lost
bandwidth.

The worker now polls both the ring's completion readiness and a nonblocking
eventfd. Submit signals an empty-to-nonempty pending transition under the
existing mutex; destructor signals stopping. The worker nonblocking-harvests
at most the existing capacity of completions, submits pending work, and polls
only if neither can advance. It drains the wake signal BEFORE its final
locked queue check. A publication before that drain is discovered by the
queue check; a publication afterward leaves a readable event across poll.

## Preserved invariants

- One ring owner, one I/O worker; same SQ/CQ capacity, tokens and buffers.
- IoScheduler admission remains on the submitting range worker.
- Each completion settles its grant once before exposing token completion.
- Buffer/fd lifetime still extends through Wait/CollectPrefetch and reader Close.
- Worker shutdown drains issued/pending reads before destroying ring or wake fd.
- No change to persistent files, SST ordering, metadata durability, routing
  publication, TRLMap structure, FPR or transient-memory accounting.

The removed condition variable is replaced by one fixed eventfd and a constant
diagnostic bool witnessing the final queue check. No per-request or per-record
storage is added. This patch does NOT eliminate the single submitter's large
read-buffer page-fault cost; it removes only the completion-only wake dependency.

## Regression and validation

`test_compaction_read_pipeline` first blocks an io_uring read on an empty pipe
and observes the worker's final idle decision. It then submits an independent
direct file read, which must complete while the pipe stays empty. Finally it
writes the pipe, proving that completion-only readiness also wakes the worker
without another submission. Further checks cover 32 idle transitions,
duplicate-token rejection, existing capacity-one saturation and scheduler
settlement, and destructor draining of an outstanding un-Waited request.
Failure cleanup closes the pipe before worker join; a 30s process alarm also
covers final idle shutdown. The host executed this test without skipping.

Focused build/test passed. Main rebuilt YCSB and the relevant targets, removed
one premature test-alarm cancellation, rebuilt that target, and all 20 selected
tests passed in 8.86s. Logs:
`/tmp/axiom-v26-read-wake-build.log`,
`/tmp/axiom-v26-read-wake-final-test-build.log`,
`/tmp/axiom-v26-read-wake-tests.log`.

Frozen engine: `/mnt/nvme1/axiom-streaming-v26-read-wake-engine.cDxaV8XC`, SHA256
`178468d7e01244721b465cfcd3d458149c780bfe5ec828d232e5dd397727cf1b`.

Gate: `/mnt/nvme1/axiom-streaming-v26-read-wake-gate.20260910T101659Z.Jqkagx`;
EXIT0 at10:18:00 UTC. 100M load35.5969s /2.80923M/s, 1M-E24.4434s /
40,910.9ops/s, cleanup1.30314s. CPU431.18+118.19=549.37s; RSS852,400KiB.
949,953 scans /47,955,895items, zero scan/DB/decode errors. All229 memory
rows have305columns; settled logical=physical100,050,047, with no duplicate,
staging, retiring, migration or live-reservation debt and zero reconciliation
gaps. All17 merge caps hold (peak8,384,002B). FPR.045258 / meanfalse.046331,
matching prior gates. Rawrouting100,781,664B, pluslogicalfences111,321,301B.
This gate is not evidence of a load speedup over V24.

Full2B candidate launched10:18:29UTC:
`/mnt/nvme1/axiom-streaming-v26-read-wake-2b.20260910T101829Z.u78vc3`,
unit `axiom-ycsb-range-e-streaming-v26-read-wake-2b-20260910T101829Z.service`.
YCSB PID1076154; profile
`/home/ubuntu/axiom-profiles/axiom-streaming-v26-read-wake-2b.X2VsmytY`.
Same16clients, zero cache, 608MiB pipeline, 250ms light profile, pre/post
calibration and frozen-source rules. Precal Rmax332.6/Wmax3372.7,
mixed R141.3/W3258.4MiB/s. At200s532.49Mkeys: essentially even withV24,
4.64% ahead ofV25. Those interim differences were not a final conclusion.

## Completed 2B result

Full tracked EXIT0 at10:35:33UTC after post-calibration; unit inactive,
MainPID0/success and YCSB PID absent verified. The V26 store is retained.
No build, tests or executable-source edits overlapped either measured run.

| Metric | V24 reference | V25 split only | V26 split + wake |
|---|---:|---:|---:|
| Load seconds | 847.085 | 854.659 | 832.455 |
| Inserts/s | 2.36104M | 2.34011M | 2.40253M |
| Cleanup seconds | 5.8583 | 6.07031 | 7.90549 |
| Inclusive seconds | 852.9433 | 860.72931 | 840.36049 |
| User CPU seconds | 8236.15 | 8353.26 | 7953.53 |
| System CPU seconds | 2289.61 | 2283.52 | 2258.50 |
| Total CPU seconds | 10525.76 | 10636.78 | 10212.03 |
| Peak RSS KiB | 3642484 | 3633732 | 3623756 |
| Minor faults | 720656759 | 718786601 | 719452230 |
| Maximum recorded insert seconds | 26.52477850 | — | 23.57198848 |
| Raw routing bytes | 2414279168 | 2423375952 | 2418231008 |
| Raw routing + logical fences bytes | 2648745891 | 2657745433 | 2652683618 |
| Query FPR | .063326 | .063234 | .063279 |
| Mean false candidates | .065443 | .065348 | .065393 |

Against V24: load throughput +1.75745%, inclusive throughput +1.49731%,
total CPU -2.98059%, RSS -18.289MiB (V26 peak3.455883GiB). Against V25:
load throughput +2.66729%. Cleanup increased and is explicitly included:
the gain did not disappear into deferred cleanup. This is a modest observed
end-to-end gain from one candidate run, not a claim of eliminated stalls,
continuous device saturation, or statistical separation of every source of
run-to-run variation. Existing baselines were reused; no fresh control run.

All1,937 memory rows have305columns. At settled, logical=physical routes=2B;
duplicates, staging, retiring and migrating values all zero; all live memtable,
workspace, routing scratch/debt/transient/gate reservations zero. Physical RSS
and VA reconciliation gaps zero. Route-memory, fence, bucket metadata and run
metadata stability flags all one. All309 streaming merge profiles respect their
own cap; peak route gate155,784,843B. Raw routing BPE9.672924032; with logical
fences10.610734472. Do not confuse these raw-byte ratios with the TSV's separately
accounted physical-routing BPE field.

Read service: capacity64, peak issued28, submitted=completed1,134,351, active0.
Routing pool:24 workers, submitted=completed359,298, active0, peakactive24,
peakqueued37; worker-wall2790.543365193s / worker-CPU2270.787415640s;
queue-wait45.649495310s, maxqueue237.345678ms. Scratch live0, peak4,440,457,216B;
physical writes55,862,165,504B and reads55,962,935,296B. The read-buffer fault
population is essentially unchanged, as expected: wake correction is not
prefaulting or buffer retention.

Postcal Rmax325.4/Wmax3373.9, mixed R135.8/W3258.1MiB/s, combined3393.9,
random-read p99solo367us/mixed545us. Mixed bandwidth stayed close to pre-cal;
the random-read/sequential-write calibration is NOT the merge bandwidth ceiling.

The final large merge uses bucket35 in V26, NOT bucket32 (IDs recycle and
different cohorts land in them). Match by population: output426,192,336,
resident913,273,648;128 batches,8 mutation lanes. Producer22.502261s,
routing drain2.26s, total27.41s, retirement~.96s; insertion87.24 summed
worker-seconds / ordinary hold17.89s, migration demand68.60s. Versus V24's
matching final merge, local split/insertion savings remain substantial, but
producer elapsed is essentially unchanged. The completed earlier430M-class
merge in V26 bucket32 has only486M residents and must not be mislabeled as
the final913M-resident fold.

Decision: retain the independently verified split kernel and wake correction
as V26, with all tests and frozen evidence, without committing unless requested.
This round delivers a modest throughput/CPU improvement. It does not exhaust
the remaining performance opportunities or implement the candidate below.

## Subsequent CPU-headroom candidate, not implemented

If more work is needed, existing idle route workers could opportunistically
write-populate buffers already in the read service's pending queue. A request
would have an unprepared/preparing/ready phase, with no extra queue or buffer.
The I/O owner must still submit unprepared reads directly, skipping only buffers
temporarily owned by helpers, so preparation never becomes a mandatory new
barrier or blocks a ready read behind a preparing queue head. Population must
follow existing capacity and IoScope admission and use only the exclusive spare
buffer. Unsupported preparation falls back to ordinary submission. Helper
claims, wake hooks and teardown need explicit ownership: join helpers/detach
hooks while the read service remains alive. Existing range-worker prefaulting
is simpler but adds synchronous work to the eight parsing workers and may just
move the bottleneck. This is work distribution, not proven work elimination.

## Previous store cleanup

After V25 full EXIT0 at 10:08:37 UTC, service inactive/MainPID0/success and
both runner1038483/YCSB1038975 absent were verified. At approximately10:11 UTC
its exact `db` subdirectory was removed to fund V26. Logs, profile, frozen
binary and source patch remain; the removed store is not recoverable there.
