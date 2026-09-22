# Completed WAL-off 5B / workload A comparison

Completed 2026-09-22. All three fresh loads, workloads and normal cleanups
finished with native exit 0 and validation PASS. Queue completed at 03:04:05Z;
all individual completed-results manifests were rechecked successfully.

## Final measured results

| Engine | Load inserts/s | A transactions/s | Whole-process HWM GiB | Load seconds | A seconds | Cleanup seconds |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Axiom | 3,503,450 | 1,588,540 | 7.398827 | 1427.16 | 629.509 | 8.19129 |
| RocksDB | 1,100,040 | 731,550 | 10.384304 | 4545.29 | 1366.96 | 15.9759 |
| SplinterDB, 6 GiB cache | 4,424,720 | 841,046 | 8.365383 | 1130.02 | 1189.00 | 1.29726 |

HWM is GNU time's maximum resident set size over the whole native process,
including load, workload and cleanup, not final/current RSS. Raw HWM KiB:
Axiom 7758232, Rocks 10888732, Splinter 8771740. GiB = KiB / 1048576.
Splinter also has a separately measured 2.56258 s load-to-run close/reopen
transition (close 1.88485 s, open 0.67767 s); end-to-end timed phases 2322.87984 s.
Throughput columns are phase rates and do not absorb cleanup or transition.

Axiom measured 2.1715x Rocks and 1.8888x Splinter workload-A throughput.
Splinter measured 1.2630x Axiom load throughput. These are single completed
runs, not repeated-trial confidence intervals or durability-equivalence claims.

## Benchmark contract

- Fresh 5,000,000,000-record database per engine; 1,000,000,000 A transactions,
  approximately 50/50 Zipfian reads/updates, 142-byte logical key/value pairs.
- WAL explicitly disabled in both phases for every engine; normal shutdown
  and validation retained. This does not establish crash durability.
- 96 workload clients for all; load clients 16 for Axiom/Rocks, 20 for Splinter,
  preserving each engine's established comparison configuration.
- Axiom/Rocks 64 KiB data microcache; Splinter 6 GiB unified data/metadata/working
  page pool. These cache sizes are not equivalent cache architectures or RSS caps.
- Direct I/O; Axiom/Splinter use raw NVMe2 serially, Rocks uses NVMe1 filesystem.
  No overlapping benchmark engine runs. Rocks unlimited file descriptors.
- Splinter's 1M-load/100k-A close/reopen gate passed serially before the full run;
  its measurements are qualification only and excluded from this table.

## Saved WAL-enabled A comparisons

| Engine | Logged load inserts/s | WAL-off load change | Logged A txn/s | WAL-off A change |
| --- | ---: | ---: | ---: | ---: |
| Axiom | 3,164,030 | +10.73% | 1,541,060 | +3.08% |
| RocksDB | 962,066 | +14.34% | 751,356 | -2.64% |
| SplinterDB, 6 GiB | 3,490,520 | +26.76% | 838,335 | +0.32% |

Load improved in all three observed runs; workload-A changes were much smaller.
The small A changes, especially Splinter +0.32%, must not be asserted as a
statistically established WAL effect. Saved logged comparison source:
`/home/ubuntu/axiom-splinter-96-bf-5b.20260920.hvwwdtwt/COMPARISON.md`.

## Evidence and lifecycle

Consolidated machine-readable results:
`/home/ubuntu/axiom-wal-off-followups.20260921.o50rm_7z/results.json`.
Its sibling campaign-status.json is COMPLETE. Both are covered by
`completed-campaign.sha256` in that directory. Queue and last arm systemd units
are inactive/dead with Result=success and MainPID=0. No successor remains.

Individual roots (each retains summary.json, run.log, time.log, frozen inputs,
tracked-service.status and completed-results.sha256):

- Axiom: `/home/ubuntu/axiom-wal-off-A-5b.20260921.iqbcm8b3`.
- Rocks: `/home/ubuntu/axiom-rocks-wal-off-5b.20260921.fvi6h1c2/runs/rocks-A.Y8E3XO74`.
- Splinter: `/home/ubuntu/axiom-splinter-wal-off-A-5b.20260921.0jmn41s8`.

Final READ/UPDATE counts: Axiom 499997565/500002435;
Rocks 500002898/499997102; Splinter 499984411/500015589.

The user-approved two Bf-Tree database payloads were unlinked at 00:36:49Z to make
room for Rocks; all BF results/logs remain on root. Exact identities, consent
and retained-evidence hashes are in queue receipt
`BFTREE-DATABASE-RETIREMENT-20260922T003649Z.md`. No other database was deleted.
The earlier BF cleanup stop request was not executed: that run had already
completed normally. Neither that request nor deletion approval carries to any
new run. Full chronological handoff: WAL-OFF-CAMPAIGN.md.
