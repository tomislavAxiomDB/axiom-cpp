# Full-feeder admission sanitizer gate

2026-09-24T09:06Z, after the first measured benchmark exited and before the
next benchmark launched. No measured workload overlapped this check.

Compiled `tests/test_scan_fold_policy.cpp` with:

```text
g++ -std=c++17 -g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude tests/test_scan_fold_policy.cpp -o /mnt/nvme1/axiom-sizing-v3-sanitize.MTgo1CzV/test_scan_fold_policy
```

Executed with `ASAN_OPTIONS=detect_leaks=1`. Exit 0; stdout:

```text
whole-topology selection preserves pressure, total rewrite cost, destination capacity, headroom and counter epochs without credits/timers
```

No sanitizer diagnostics. Binary SHA256:
`40fe4ade0159385815a06dd58ff06c9150ca03d0cc7285a1343562c5c41a5d68`.
The source is preserved in the full-feeder revision's qualified source snapshot.
This is a policy-memory-safety gate, not a throughput or full-engine claim.
