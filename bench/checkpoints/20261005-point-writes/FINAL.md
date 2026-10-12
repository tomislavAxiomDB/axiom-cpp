# Corrected point-write candidate: completed evidence

Candidate x9lk3szy completed on 2026-10-05 at 23:46:52Z; native exit 0, validation PASS, permission restoration PASS. Coordinator SEMANTICS_POINT_COMPLETE at 23:46:57Z. This completes this measurement, not M3 or the parent M3-M8 objective.

The 5B fresh load and six 20-minute phases used the unchanged offered-workload protocol, 16 load workers and 96 service workers, WAL off, shared pipeline, paced compaction and only the first 2 TiB of the raw device. All three runs have offered-stream hash 8670319918756205816. Candidate binary SHA256: `169a4c6cb81da838a0a1a07e86723fcf1c2d12bb21be0610b7abace3e77c0902`.

| Metric | Candidate | v4 clr6tdyu | v4 vdpeyybi |
|---|---:|---:|---:|
| Load inserts/s | 2721195.351 | 2712394.687 | 2686904.063 |
| Completed operations | 1,861,042,694 | 1,866,821,653 | 1,865,838,781 |
| Rejected operations | 178,981,146 | 173,202,187 | 174,185,059 |
| Peak RSS, KiB | 9,434,500 | 9,430,588 | 9,291,788 |
| Cleanup seconds | 7.624890 | 8.881320 | 8.718000 |

| Phase | Candidate mean Get, ms | Control means, ms | Candidate rejected | Control rejections |
|---|---:|---|---:|---|
| 100k | 0.251886 | 0.274174 / 0.227372 | 0 | 0 / 0 |
| 200k | 0.136043 | 0.134491 / 0.134620 | 0 | 0 / 0 |
| 350k | 19.191800 | 15.913700 / 15.360200 | 6,763,531 | 4,006,179 / 3,937,712 |
| 500k | 181.274000 | 180.762000 / 181.202000 | 165,670,141 | 164,462,489 / 165,518,566 |
| return 350k | 23.342100 | 20.145400 / 21.273000 | 6,302,085 | 4,733,519 / 4,728,781 |
| return 200k | 2.774570 | 0.164989 / 0.166855 | 245,389 | 0 / 0 |

Load and RSS meet the predeclared numerical guardrails. Total rejections exceed the largest control plus 1% guardrail. The earlier matched-time first-350k slowdown was accepted; this does not establish acceptance of the later return-200k result. That phase has mean Get 2.774570 ms versus 0.164989/0.166855 ms, p99 2.577000 ms versus 0.436000/0.435000 ms, p999 426.495000 ms versus 3.055000/2.725000 ms, and 245,389 rejections versus zero in both controls. Do not label the full performance gate accepted.

The comparison script reports routing BPE without fences within the existing spread: phase means 10.38/10.41/10.45/10.49/10.52/10.53. Including fences gives 11.37/11.40/11.44/11.49/11.53/11.55. Whole-run read amplification is 1.02 probes/Get and 2.31 pages/Get, versus 1.01 and 2.26 in both controls; false-positive probes/Get are 0.01310 versus 0.00659/0.00653, with zero stale probes. Device writes are 6,188,694,007,808 bytes versus 6,060,330,471,424 / 6,066,516,504,576 bytes. These are measured differences, not a causal attribution.

Evidence:

- [growth.growth-x9lk3szy summary](/home/ubuntu/axiom-semantics-point-run.20261005.x9lk3szy/growth.growth-x9lk3szy/runs/axiom-on-growth-x9lk3szy/summary.json)
- [growth.growth-clr6tdyu summary](/home/ubuntu/axiom-payback-run.20261003.clr6tdyu/growth.growth-clr6tdyu/runs/axiom-on-growth-clr6tdyu/summary.json)
- [growth.growth-vdpeyybi summary](/home/ubuntu/axiom-payback-repeat.20261003.vdpeyybi/growth.growth-vdpeyybi/runs/axiom-on-growth-vdpeyybi/summary.json)

Reproduce the full mean/tail, routing, amplification and selected guardrail comparison with `compare.py` in this directory and the candidate native run directory above. No new controls, profiles or repeat runs were launched.

Next implementation: finish exact-path bottom tombstone reclamation, including the recovered two-fragment and direct resident-reuse cases; qualify the separate queue/delete workload; then continue M3 atomic batches, range deletes and write stalls. Recovery atomicity, snapshots and later milestones remain open. The measured engine stayed frozen through completion; subsequent edits are a new source state.
