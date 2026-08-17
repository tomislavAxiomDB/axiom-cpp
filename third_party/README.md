# Vendored benchmark dependencies

This directory makes the benchmark suite reproducible from one `axiom-cpp`
checkout. It contains normal files, not Git submodules or links to sibling
repositories.

- `YCSB-cpp` is based on upstream commit
  `6c94fdb52350de66321ef5a8b529cf1b685e2338`, plus the Axiom, RocksDB, and
  SplinterDB adapters, workload definitions, lifecycle accounting, and
  benchmark instrumentation committed locally as `b8eb303` before vendoring.
- `YCSB-cpp/HdrHistogram_c` is upstream commit
  `733b470eced028fac82a3cbfd064f2dcf545c6bc`. Its optional Google Benchmark
  test dependency is intentionally omitted; YCSB only needs the histogram
  library, and the canonical build disables histogram programs and tests.
- `splinterdb` is based on upstream commit
  `938676b`, plus exact lookup/space diagnostics, explicit checkpoint support,
  and the forced-rotation safety fix committed locally as `d89b15b` before
  vendoring.

Build all three YCSB binaries with:

```bash
bench/build_ycsb_benchmarks.sh
```
