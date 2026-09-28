# Worker sweep: first16-worker Axiom C interpretation

Analysis2026-09-26T09:40Z. This is one completed trial, not the full sweep or a
new profiling run. Existing96-worker evidence and the queued32/64-worker arms
are the comparison; do not spend a new control run for this explanation.

Source root:
`/home/ubuntu/axiom-offered-workers.20260926.qkfq2w78/w16-c.w16-c-qkfq2w78/runs/axiom-on-w16-c-qkfq2w78`

At200k offered reads/s, all35,998,695 requests were accepted/completed;38 completed
after that phase's deadline (maximum tail373µs). Good eventual throughput does
NOT imply good latency: responsep99=152.319ms. Native Getp99=394µs, request execution
p99=395µs; queue-waitp99=152.319ms and mean8.565ms. Producerp99=1µs.

The execution mean78.8654µs and admitted/completed rate imply15.7725 equivalent
occupied service workers out of16 over180s. This is summed cohort execution
divided by phase duration, not sampled runnable/CPU time; include the negligible
post-deadline tail caveat. The largest1-second queue sample is36,011 waiting
requests at workload+274.055s (middle of this180–360s phase).

This latency episode is NOT supported as a compaction-debt explanation:

- Compaction counters have zero read/write bytes and operations across the
  sampled interior179.230s; boundary gaps0.406/0.363s are explicitly unobserved.
- Independent device counters have zero write bytes across179.735s, with boundary
  gaps0.083/0.182s; device read bytes88,929,968,128 over that interval.
- Process CPU908.52seconds in that interval, about5.055cores' worth, not16busy
  CPU cores. Request execution occupancy includes device/dependency waits and
  cannot be equated with CPU utilization.
- The only post-start flush in run.log handles897,248 residual load records,
  beginning+4.074s and committing+4.496s. It is far earlier than this200kphase.

Inference: the16 synchronous service workers operate very close to their
available service capacity during this step; temporary service-rate dips build
substantial external queueing even though no request ultimately needs rejection.
The evidence distinguishes foreground queueing from a contemporaneous compaction
episode. It does not isolate all sources of individual Get service time, prove
an exact sustainable latency threshold, or establish a CPU-bound engine.
Later higher-rate steps complete roughly215–219k/s with rejection. Do not use
their warmer, later service distribution as an exact capacity bound for this step.

Reproduce without changing any benchmark:

```sh
python3 -B bench/checkpoints/20260926-offered-load/analyze_worker_queue.py \
  /home/ubuntu/axiom-offered-workers.20260926.qkfq2w78/w16-c.w16-c-qkfq2w78/runs/axiom-on-w16-c-qkfq2w78 --slot 2
```

This differs from the original96-worker mixed first100k step: that earlier arm
really did overlap post-load compaction (see mixed-results.md). Do not generalize
one explanation to every queueing/low-rate window.

## Subsequent Rocks16-worker C: startup evidence, still provisional

Root`.../w16-c.w16-c-qkfq2w78/runs/rocks-w16-c-qkfq2w78` under the same campaign.
Fresh5B load completed in4181.059033s=1,195,869.266742inserts/s.
At workload+118.02169s:10,513,034reads completed,1,291,445rejected,
recent60s100,124.167/s, overall89,077.134/s, queue1093. Rejections had stopped
increasing by the+52s observation; they remain part of the phase/trial result.

`offered_resource_windows.py` shows29,628,554,240devicewrite bytes and
36,287,178,752read bytes across+0.185..29.769s. In+30.022..59.844s, writes
fall to3,372,032bytes, reads11,670,006,272bytes. These are device totals, not
per-compaction attribution; foregroundCissues no writes, so they substantiate
post-load/background write activity during the slow opening. Filesystem metadata
may contribute too. No claim that all startup latency has one cause.
ProcessCPU equivalent5.763cores then3.892cores across those two interiors.
Linux busy/weighted-I/O totals are preserved by the script but do NOT establish
full device-capacity utilization or accurate instantaneous queue depth.

This contrast reinforces the need to distinguish post-load maintenance from
near-capacity foreground queueing. Final Rocks phase counts/latencies and the
remaining worker sweep are pending; these are not completed-run comparisons.

## Rocks16 C final update10:09Z

All native/results/permission checks passed. Final HWM10,878,716KiB
(10.374752GiB); cleanup0.247461s. Same468,016,336offered requests and
stream hash249813661087010690 as Axiom. One trial, not repeated-trial evidence.

| Offered reads/s | Axiom16 deadline-completed/s | Rocks16 deadline-completed/s |
|---:|---:|---:|
|100,000|100,024|92,849|
|200,000|199,993|103,371|
|350,000|215,072|103,974|
|500,000|218,953|102,593|
|650,000|217,245|106,779|
|800,000|216,776|103,004|

The numerator is each admission cohort's completed work before its own deadline,
not all completions in the wall-clock window. Late accepted work is separately
retained; do not silently discard it. Startup and near-capacity latency caveats
above still apply. Later higher-rate steps are overloaded on both engines.

At800k offered, mean request execution is72.9431µs Axiom vs153.967µs Rocks;
p99376µs vs503µs. Responsep99 is346.111ms vs737.791ms, mostly queue wait,
with producerp991µs in both. Cohort execution occupancy15.839/15.915workers
out of16. This occupancy includes engine/device waits, not only CPU execution.

Read-only resource alignment via`offered_resource_windows.py --bounds900,1080`:

- Axiom: actual+900.007493..1079.995909s,924.34CPU-seconds (5.136cores),
  96,713,998,336device read bytes and0writes;23,611,816read operations.
- Rocks: actual+900.024459..1079.956283s,704.86CPU-seconds (3.917cores),
  71,247,969,792device read bytes and39,424write bytes;17,394,596read operations.

These totals include all process/background work and device traffic. The almost
write-free Rocks terminal interval rules out an ongoing large write-heavy
compaction as the sustained limit there, unlike the opening phase. It does not
prove an exact wait-site root cause. Both processes occupy far fewer CPU cores
than16 while keeping almost all synchronous workers in calls; the existing
32/64/96-worker comparisons address concurrency, with no new profiling/control.
Do not infer capacity saturation from device busy%, or use the anomalous Rocks
weighted-I/O counter as an instantaneous queue length.
