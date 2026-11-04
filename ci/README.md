# CI tiers

`ci/run_suite.py` runs one tier of the whole unit suite and exits non-zero on any
failure. GitHub Actions runs it (`.github/workflows/ci.yml`); any other CI service can
too, since the service only checks out the commit, runs the command and archives
`--out` (status.json, junit.xml, per-step logs).

| Tier | When | Command | Time on the 32-core host |
|---|---|---|---|
| Pre-merge | every push to any branch | `ci/run_suite.py --mode release --out OUT` | build ~2 min + 289 tests ~3 min |
| Post-merge | every push to main | `ci/run_suite.py --mode sanitizer --out OUT` | build ~2 min + 289 tests ~11 min |
| Post-merge | every push to main | `ci/run_suite.py --mode portable --out OUT` (release built for x86-64-v2, not `-march=native`) | build ~2 min + 289 tests ~3 min |
| Not a gate yet | by hand | `ci/run_suite.py --mode tsan --out OUT` (ThreadSanitizer, `tests/tsan.supp`) | build ~2 min + 289 tests ~20 min; 289/289 on 2026-11-04 (`8acfc23`, 0 reports), see `docs/production/ACTIVE.md` |

Rules it enforces (`docs/devops_checklist.md` section 0):

- `database_nowal_rotation` and zstd's `fuzzer`/`zstreamtest` are built but never run.
- Every other registered test runs. A failure fails the tier even if it passes when
  rerun alone; the alone result is only reported.
- `--lock /mnt/nvme1/.axiom-benchmark.lock` on the benchmark machine: the run holds the
  serial lock and fails at once if a benchmark or another job holds it.
- It never pushes and never inspects remotes.
- Test scratch (`/tmp/axiom-*`) created by a passing run is removed; a failing run keeps
  it and lists it in status.json.

Every tier builds with `-DAXIOM_BUILD_RELATIONAL_COMPARISON=ON`, as every whole-suite
gate run has, so the machine needs libpq. Dependencies are fetched by CMake.
Machine-specific configure arguments (libpq paths, local FetchContent source mirrors)
go in a file passed with `--cmake-args-file`, one argument per line, `#` starting a
comment line. The benchmark machine's file is `/mnt/nvme1/ci/cmake-args-benchmark-box.txt`.

On the current benchmark machine, by hand:

```
ci/run_suite.py --mode release --lock /mnt/nvme1/.axiom-benchmark.lock \
    --cmake-args-file /mnt/nvme1/ci/cmake-args-benchmark-box.txt --out /mnt/nvme1/ci/<label>
```

## GitHub Actions

`.github/workflows/ci.yml` has two jobs, both on self-hosted runners labelled
`axiom-ci`:

- `pre-merge` (release tier) on every push to any branch and on manual runs.
- `post-merge` (sanitizer tier) and `post-merge-portable` (portable release tier) on every
  push to `main`.

A newer push to a branch cancels that branch's running check; checks on `main` are never
cancelled. Only pushes and manual runs start jobs, so only people with write access can
run code on the runners; pull requests from forks never start a job. The workflow token
is read-only and is not left in the runner's checkout. Third-party actions are pinned
to commit ids.

Each job runs `ci/github_job.sh release|sanitizer`. It:

1. calls `run_suite.py` with `--lock` when the machine has the benchmark lock file, and
   with `--cmake-args-file` when the runner sets `AXIOM_CI_CMAKE_ARGS_FILE`;
2. writes a summary table to the job page (state, step times, failed tests and their
   alone result);
3. removes the build directory and keeps the results.

The workflow then uploads status.json, junit.xml and the logs as the run's artifact.

### Setting up a runner

Use one runner per machine. Two runners on one machine would run two suites at once; on
the benchmark machine the second would fail on the lock.

1. Install GCC 15, CMake 4, Python 3, git, liburing-dev, liburcu-dev and libpq. The
   benchmark machine has gcc 15.2.0, cmake 4.2.3, Python 3.14.4, liburing 2.14 and
   liburcu 0.15.6, with libpq in the 10-27 dependency sysroot.
2. In the repository's settings, go to Actions → Runners → New self-hosted runner. Run
   the download commands GitHub shows, then register:
   ```
   ./config.sh --url <repository URL> --token <token from that page> \
       --labels axiom-ci --work <directory on a large disk> --unattended
   ```
3. Create a `.env` file in the runner directory:
   ```
   AXIOM_CI_WORK=<directory on a large disk>
   AXIOM_CI_CMAKE_ARGS_FILE=<this machine's configure arguments file>
   ```
   A release build takes ~8 GB. `AXIOM_CI_WORK` defaults to the runner's temporary
   directory, which the runner empties after each job. Set it to keep each run's
   status.json, junit.xml and logs on the machine.
4. Run it as a service:
   ```
   sudo ./svc.sh install ubuntu && sudo ./svc.sh start
   ```

On the benchmark machine, every job takes the benchmark lock. A push made while a
benchmark is running fails at once (red), and must be rerun from the Actions page after
the benchmark. The root disk there has ~4 GB free, so `--work` and `AXIOM_CI_WORK` must
be on `/mnt/nvme1`.
