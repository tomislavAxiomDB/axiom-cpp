# CI tiers

`ci/run_suite.py` runs one tier of the whole unit suite and exits non-zero on any
failure. It works under any CI service: the service only checks out the commit, runs
the command and archives `--out` (status.json, junit.xml, per-step logs).

| Tier | When | Command | Time on the 32-core host |
|---|---|---|---|
| Pre-merge | every change | `ci/run_suite.py --mode release --out OUT` | build ~2 min + 289 tests ~3 min |
| Post-merge | every commit to main | `ci/run_suite.py --mode sanitizer --out OUT` | build ~2 min + 289 tests ~9 min |

Rules it enforces (`docs/devops_checklist.md` section 0):

- `database_nowal_rotation` and zstd's `fuzzer`/`zstreamtest` are built but never run.
- Every other registered test runs. A failure fails the tier even if it passes when
  rerun alone; the alone result is only reported.
- `--lock /mnt/nvme1/.axiom-benchmark.lock` on the benchmark machine: the run holds the
  serial lock and fails at once if a benchmark or another job holds it.
- It never pushes and never inspects remotes.
- Test scratch (`/tmp/axiom-*`) created by a passing run is removed; a failing run keeps
  it and lists it in status.json.

Dependencies are fetched by CMake. To reuse local source mirrors, pass them through, e.g.
`--cmake-arg=-DFETCHCONTENT_SOURCE_DIR_ABSEIL=/path/to/abseil-src`.

On the current benchmark machine (until CI runs on its own hosts):

```
MALLOC_ARENA_MAX=16 ci/run_suite.py --mode release --lock /mnt/nvme1/.axiom-benchmark.lock --out /mnt/nvme1/ci/<label>
```
