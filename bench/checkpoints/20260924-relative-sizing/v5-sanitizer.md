# All-tier growth: policy sanitizer gate

2026-09-24T13:17Z, before any candidate performance benchmark.

```text
g++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude tests/test_scan_fold_policy.cpp -o /mnt/nvme1/axiom-oversized-build.XTR07bkE/scan-fold-policy-v5-sanitized
/mnt/nvme1/axiom-oversized-build.XTR07bkE/scan-fold-policy-v5-sanitized
```

Exit 0, no sanitizer diagnostics. Binary SHA256:
`b6f98a7bcd2905c60fa320d7e9e99541496019b085a6c8334cb34c8ad70da068`.
Output: whole-topology selection preserves pressure, total rewrite cost,
destination capacity, headroom and counter epochs without credits/timers.

This tests policy safety, not engine-wide memory safety or performance. The
native 48-gate qualifications and first-disk/upper/crash tests are recorded
separately. No routing bits, workload settings or acceptance criteria changed.
