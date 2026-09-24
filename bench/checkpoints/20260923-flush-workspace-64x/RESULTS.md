# Reserved flush workspace: completed 64x comparison

## Outcome

The requested fresh 5B load + 1B workload A + cleanup completed normally on
2026-09-23 at 03:35:21 UTC. Native exit 0, service success, run validation PASS.
Compared with the same-binary 32x run, 64x saved 23.075 seconds in load but added
135.415 seconds in A and 96.49746 seconds in cleanup: 208.83746 seconds more
overall (+14.6787%). This is a worse result for this measured full sequence,
not a database failure or a demonstrated universal steady-state regression.

## Same-binary comparison

| Metric | 32x | 64x |
|---|---:|---:|
| 5B load, M inserts/s | 5.28803 | 5.42031 |
| Load seconds | 945.532 | 922.457 |
| 1B workload A, M ops/s | 2.13722 | 1.65751 |
| A seconds | 467.898 | 603.313 |
| Cleanup seconds | 9.29854 | 105.796 |
| Load + A + cleanup seconds | 1422.72854 | 1631.566 |
| Kernel peak RSS/HWM, GiB | 26.646324 | 45.655941 |
| Whole-process CPU seconds | 32389.08 | 35574.52 |
| Sampled load CPU seconds | 22648.56 | 22111.72 |
| Sampled A CPU seconds | 9720.66 | 12464.78 |
| Whole sampled device reads, GiB | 2332.819603 | 2595.170378 |
| Whole sampled device writes, GiB | 2329.782295 | 2665.955021 |
| Load device reads / writes, GiB | 1519.501938 / 2263.472107 | 1058.411945 / 1793.430256 |
| A device reads / writes, GiB | 813.150299 / 65.153675 | 1274.808922 / 607.902012 |
| Read mean / p99, microseconds | 84.26 / 332.29 | 104.98 / 924.67 |
| Update mean / p99, microseconds | 3.73 / 35.10 | 9.05 / 235.13 |
| Negative-query FPR | 5.3123% | 3.5683% |
| False candidates / 1M negative probes | 55824 | 37151 |
| Physical routing entries | 5172909047 | 5120987005 |
| Routing bits/physical entry, excluding fences | 11.190370 | 10.217945 |
| Routing bits/physical entry, including fences | 12.068024 | 11.072987 |

Load throughput rose 2.50%, but A throughput fell 22.45%. Whole-process CPU
increased 9.83%, device reads 11.25%, writes 14.43%, and HWM 71.34%.
These are measured totals, not a claim of identical final topology or work.

HWM is the final kernel high-water measurement (47,873,724 KiB), not exit RSS.
Device counters are device-wide on the exclusively locked benchmark device.
CPU includes background work and telemetry. Enclosed-sample coverage is
99.9537% for load and 99.9432% for A. See comparison-vs-32x.json for exact bounds.

## Why the phases diverged

The doubled budgets changed batch/run populations and merge threshold timing.
32x created its new bottom during load; 64x created its new bottom during A.

- At the end of 64x load, logged disk topology was 7 L0 runs, 3 tier-1 runs,
  and 2 tier-2 runs. The bottom pair held 1,796,097,776 and 1,589,976,880 entries.
- A smaller merge into bucket-32 overlapped A for 28.084 seconds, with
  59,778,355,200 planned input bytes.
- The ordinary rolling-bottom merge into bucket-49 began at
  03:24:52.514716 UTC, about 81.5 seconds into A. It had 495,334,871,040 planned
  input bytes, 207.229 seconds of producer elapsed time, and 210.161 seconds
  from producer start through input retirement. This created tier 3; it was
  not a whole-tree rewrite or an oversized-incoming fold.
- During that merge, recent A rates fell to roughly 0.71-0.92M/s while combined
  device reads and writes were around 5.3-5.5 GiB/s. After retirement, a clean
  60-second window from 310 to 370 seconds completed 144,150,977 operations,
  or 2.4025M/s. That recovered window does NOT replace the official 1.65751M/s.
- Cleanup included another regular merge into the reused bucket-40 ID:
  237,189,832,704 planned input bytes. Producer start at 03:33:39.189638 UTC
  to retirement at 03:35:02.398020 UTC was 83.208 seconds; producers took
  81.751 seconds. Full cleanup was 105.796 seconds.

Planned input bytes are not measured total I/O. These observations identify
large work overlapping A/cleanup; they do not attribute every lost second to
one merge, prove a CPU bottleneck, or establish how a later steady-state A run
would compare. More compact final geometry is one consequence of that work.

## Final geometry and fingerprint quality

Final populations reconcile exactly with routing telemetry; no missing logged
inputs. Global fingerprint K is 37. All live runs have K=37 with no live K lag:

| Disk tier | Run ID | Physical entries | Fingerprint K |
|---|---:|---:|---:|
| L0 | 8 | 919186 | 37 |
| 1 | 32 | 114561405 | 37 |
| 2 | 40 | 1619431758 | 37 |
| 3, bottom | 49 | 3386074656 | 37 |

By contrast, 32x ended with 2,487,686,528 entries in two live K=36 runs.
The 64x final FPR and routing BPE are better, so this is not an across-the-board
regression. Fingerprint K is distinct from tier fanout. Reconstruction used
archived logs and runtime width/population diagnostics, not persistence-only
TRL files and not a database reopen. Oversized-fold claims/commits were 0/0.

## Workspace and memory validation

105/105 parseable flush admissions used parallel production; 104 exceeded the
old 512KiB allowance, zero serial fallbacks. Largest observed required workspace
was 5,232,073 bytes and largest owned reserved slice was 23,920,640 bytes.
All required estimates fit their funded allowance. All 15 complete emitted
transient-routing profiles passed; 0 incomplete lines, 0 violations.
These checks cover observed admission estimates/profiles, not unobserved peaks.

Pipeline reservations peaked at the exact 40,802,189,312-byte cap. Shutdown
reported no live reservations or immutable sets. The targeted fixed-512KiB
serial fallback remains removed; existing admission/compaction dependencies
and the full memory/performance tradeoff are not claimed solved.

Load combined bandwidth averaged 3.0930 GiB/s versus 4.0028 GiB/s for 32x.
Time below 4 GiB/s was 532.285 seconds versus 335.203; below 3 GiB/s was
372.258 versus 195.275. This is not by itself proof of device idleness:
64x did less I/O during load, then more in A/cleanup and overall.

## Identity, reproducibility, and lifecycle

- Candidate root: /home/ubuntu/axiom-flush-workspace-64x.20260923.4qjz_rki
- Baseline root: /home/ubuntu/axiom-flush-workspace-32x.20260923.2ehnuwwy
- USER unit: axiom-ycsb-postload-flush-workspace-64x-4qjz-rki.service
- Runner 979891/start_ticks 54322124; native 980057/start_ticks 54329096;
  wrapper 980054. Tracked start 03:06:59Z; native load start 03:08:09Z.
- Exact reused binary SHA256:
  b97845e6dee10ac3d87b5508da10baeafd50a962842d5c6bfc75943bb5200652
- Source base a2de03a plus the archived uncommitted reserved-workspace fix.
  No engine, harness, host-setting, or profiling changes for this arm.
- Both budgets 64x: 765,460,480 bytes/shard (730MiB),
  40,802,189,312 bytes pipeline (38GiB), adaptive 32 to 16 shards.
- 16 load / 96 A clients, WAL off, 64KiB microcache, same Zipfian workload,
  rolling bottom and oversized-incoming policy enabled, no RSS cap.
- Raw direct I/O on /dev/nvme2n1, serial AWS648C7147E0B6DA632.
  Only the guarded disposable 2TiB scratch was replaced; results preserved.
- Same qualified 19/19 engine gates reused for the unchanged binary;
  prepared-run configuration/validator tests passed 2/2.

Input, manifest, and completed-result checksums verified after exit. Service
inactive/dead, Result=success, ExecMainStatus=0, tracked processes absent, device
closed, permissions restored root:disk 0660. No stop request applied to this
run. Prior stop authority is exhausted and must never target a later launch.

Post-run evidence: comparison-vs-32x.json, load-device-bandwidth.json,
geometry.json, live-run-effective-k.json and this report, bound by
analysis-results.sha256. Native logs, telemetry, binary, source and gates
remain on the root filesystem. Geometry helpers are in
/home/ubuntu/axiom-main/bench/checkpoints/20260922-rolling-cohorts/geometry.py and
/home/ubuntu/axiom-rolling-oversized/bench/checkpoints/20260922-oversized-incoming/effective_k.py.

The requested 64x measurement and comparison are complete; no further run is
queued and no commit/push was performed. This result rejects 64x as a full-cycle
speedup over 32x for this prefix; it does not resolve the remaining bottlenecks.
