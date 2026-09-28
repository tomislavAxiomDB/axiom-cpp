# Partial-cohort scan admission: policy sanitizer gate

2026-09-24T11:37Z, no measured benchmark running.

```text
g++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude tests/test_scan_fold_policy.cpp -o /mnt/nvme1/axiom-oversized-build.XTR07bkE/scan-fold-policy-v4-sanitized
/mnt/nvme1/axiom-oversized-build.XTR07bkE/scan-fold-policy-v4-sanitized
```

Exit0, no sanitizer diagnostics. Output:
`whole-topology selection preserves pressure, total rewrite cost, destination capacity, headroom and counter epochs without credits/timers`.
Binary SHA256 `f8c1fef1a4419abcee48184864bceae6d1af65aeeec24b988b2145540d3d9c7a`.
This checks policy safety, not engine-wide memory safety or performance.

The separate flush coordinator test's repaired initial rendezvous passed100
consecutive executions (`v4-coordinator-repeat.log`). The executor itself was
not changed. Full qualification is recorded separately, retaining the first
failed suite output as well as the repeat/final output.
