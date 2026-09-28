# Same-tier sibling candidate: policy sanitizer gate

2026-09-24T20:56Z. Exit 0, no address/undefined-behavior sanitizer diagnostics.

```sh
g++ -std=c++17 -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -Iinclude tests/test_scan_fold_policy.cpp -o /mnt/nvme1/axiom-oversized-build.XTR07bkE/scan-fold-policy-v10-sanitized
/mnt/nvme1/axiom-oversized-build.XTR07bkE/scan-fold-policy-v10-sanitized
```

Binary SHA256: `49790215ebfa4d667ddf135fcea70abf0c2e8f20a1ddd878d0e3f0ea65fae423`.
All 33 offline endpoint/runner/report guards also pass. These checks are not
database recovery or representative performance evidence; those gates remain
required. No source-policy changes occurred after this sanitizer run.
