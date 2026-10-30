# WAL events: rejected on load performance

Full lifecycle PASS2026-10-30T04:12:18Z, including initial, updated and reopened validation, final close and permission restoration. Unit inactive/MainPID0/exit0. Invocation f252685dd70e4e378ac838325ec4ccb6; controller1256982/ticks374081878; native1256993/ticks374082393. All source/receipts retained in /mnt/ebs-archive/axiom-relational-wal-events.20261030. Parent remains OPEN.

| Metric | Readable-memory baseline | WAL events | Change |
|---|---:|---:|---:|
| Load seconds | 525.660606 | 584.143845 | +11.126% |
| Mixed commits/s | 51,147.319921 | 52,260.653981 | +2.177% |
| CPU us/commit | 468.768629 | 453.266400 | -3.307% |
| Peak RSS KiB | 4,987,148.000000 | 5,022,828.000000 | +0.715% |
| Read bytes/commit | 31,240.573481 | 31,602.257773 | +1.158% |
| Write bytes/commit | 16,513.910142 | 16,676.545854 | +0.985% |
| Routing bits/entry, excluding fences | 9.110670 | 8.926447 | -2.022% |
| p99 latency us | 8,650.751000 | 8,650.751000 | +0.000% |
| p999 latency us | 17,825.791000 | 17,825.791000 | +0.000% |

94,069,590 measured commits in1,800.007899514s. Same complete dataset,16loaders/96mixedcallers,600s warmup/1800s measurement and all validated engine/resource/compiler settings. No external profiler; existing recorded logs were analyzed during measurement at the user's request. Independent runs do not isolate machine variation. Mixed CPU improves but read/write bytes per commit and RSS increase; load is11.126%slower. This is not accepted.

The recorded load evidence does not support excusing58.483s as compaction timing: conservative load windows have178 completed merge-production phases each, producer interval union230.557→225.650s (not CPU or critical-path blocking), near-equal device bytes and915.03 additional CPU-seconds. Explicit flush producer CPU accounts for18.07s of that increment. The gap accumulates across load deciles. Absolute load timestamps are absent; conservative window edges and crossing work are excluded. Untimed route profiles are excluded because bucket IDs are reused. See load-recorded-analysis.json and its hashed excerpts.

Cache-line sharing between the new drainer event and WAL error flag is a hypothesis, not attribution: the baseline also shared notification state/error. Later Database fields retain the same64B offsets modulo cache-line size because CallerSlack alignment absorbs the size change. No speculative padding fix is made. Next diagnostic must locate excess nonsynchronous-load CPU versus runnable/dependency delay, reusing existing control profiles; no new control.

Native lifecycle receipt:

```json
{
  "collector": "wait4",
  "peak_client_rss_kib": 5022828,
  "returncode": 0,
  "seconds": 3111.0011442760006,
  "system_seconds": 7519.565072,
  "user_seconds": 61136.793698
}
```

Maintenance/validation:

```json
[
  {
    "event": "maintenance",
    "phase": "open",
    "seconds": 0.369585163
  },
  {
    "event": "maintenance",
    "phase": "load-flush",
    "seconds": 0.077686217
  },
  {
    "checks": 10000,
    "event": "validation",
    "stage": "initial",
    "status": "PASS"
  },
  {
    "event": "validation",
    "orders": 56655047,
    "payment_cents": 13507431446013,
    "stage": "updated",
    "status": "PASS"
  },
  {
    "event": "maintenance",
    "phase": "close",
    "seconds": 0.849041786
  },
  {
    "event": "maintenance",
    "phase": "reopen",
    "seconds": 67.143751482
  },
  {
    "event": "validation",
    "orders": 56655047,
    "payment_cents": 13507431446013,
    "stage": "reopened",
    "status": "PASS"
  },
  {
    "event": "maintenance",
    "phase": "final-close",
    "seconds": 8.983732478
  }
]
```
