# AWS benchmark checkout

The `trl-dev` branch is self-contained: Axiom, the modified YCSB driver, the
patched SplinterDB library, HdrHistogram, workload files, and benchmark
harnesses are all tracked in this repository.

On Ubuntu, install the external system libraries:

```bash
sudo apt-get update
sudo apt-get install -y build-essential cmake libaio-dev libconfig-dev \
  libxxhash-dev librocksdb-dev zlib1g-dev
```

Then build from the repository root:

```bash
bench/build_ycsb_benchmarks.sh
```

The build produces:

- `third_party/YCSB-cpp/build-axiom/ycsb`
- `third_party/YCSB-cpp/build-rocks/ycsb`
- `third_party/YCSB-cpp/build-splinter/ycsb`

Verify all three bindings against fresh, disposable databases:

```bash
bench/smoke_ycsb_benchmarks.sh
```

The YCSB comparison harnesses resolve these paths relative to their own
checkout; they do not require sibling source trees.

For the current 100M Splinter Workload-A thread qualification:

```bash
bench/run_splinter_100m_a_thread_qualification.sh
```

For the full 500M A/B/C/D/F matrix:

```bash
bench/run_ycsb_500m_abcdf_current_matrix.sh
```
