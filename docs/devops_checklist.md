# Axiom DevOps, infrastructure and SRE checklist

Status: checklist, 2026-10-06. Extracted from the deployment platform plan (section 10), with the
project rules that every piece of infrastructure must encode. Companion to
`docs/production_readiness_plan.md`.

**Where we are today:** one benchmark machine, one serial lock (`/mnt/nvme1/.axiom-benchmark.lock`),
manual scripts and no CI. Tests are run by hand, and a test can sit red on main unnoticed:
`young_run_fold` was red for three days because nothing ran it.

**Ground rules:**
- All product code is C++.
- The tooling named here (CI service, Terraform, Helm, Prometheus, Grafana) is operations
  configuration, not product code.

**Phases** referenced below:
- **P1:** engine prerequisites (production readiness plan M0-M7).
- **P2:** single-node server.
- **P3:** replica sets.
- **P4:** self-managed operations: automation agent, Kubernetes operator.
- **P5:** sharding.
- **P6:** managed cloud.

---

## 0. Rules every CI job and lab scheduler must encode

- [ ] **Never execute `database_nowal_rotation`.** It may be compiled, never run.
  - Any `ctest` run not restricted with `-R` passes `-E '^(database_nowal_rotation|fuzzer|zstreamtest)$'`.
  - The last two are zstd's own slow fuzzers.
- [ ] **One job per benchmark machine at a time,** under `flock -n` on that machine's lock. Check
  `pgrep` before timed runs.
- [ ] **Performance runs use the frozen 5B harness unchanged.** The adapter is compiled against the
  candidate's headers, and the validator and log-line contracts must keep working. New workloads
  live in a separate harness.
- [ ] **Bracket every performance arm with `bench/fiocal.sh`.** Never carry a device constant across
  sessions. Never calibrate a ceiling with a rate-limited job.
- [ ] **Raw-device runs only use the authorised region:** the first 2 TiB of `/dev/nvme2n1`. Never
  discard or format the whole device.
- [ ] **Never delete run directories on `/mnt/nvme1`;** they are evidence.
- [ ] **Ship or no-ship decisions use uninstrumented builds.**
- [ ] **New controls or baselines, ABBA runs and tuning sweeps need the author's approval.**
- [ ] **Git:**
  - never run `git remote -v`;
  - CI never pushes;
  - the primary checkout stays on `main`.

---

## 1. Build and continuous integration (needed from P1, start now)

- [ ] **CI service with self-hosted runners.** Images carry liburing, liburcu, GCC 15 and Clang, and
  the FetchContent dependency mirrors. NVMe-backed runners are needed for realistic tests.
  (2026-11-03: the author chose GitHub Actions; `.github/workflows/ci.yml`, runner setup in
  `ci/README.md`. No runner is registered yet.)
- [ ] **Build matrix:**
  - [ ] GCC and Clang
  - [ ] Release, Debug, ASan/UBSan and TSan builds (`tests/tsan.supp`)
    (2026-11-03: `ci/run_suite.py --mode tsan` exists; first whole-suite run 85 of 289
    failed; 2026-11-04 with suppressions for findings that cannot happen in normal
    operation, 45 of 289; after the fixes the same day 288/289 with 0 reports, see
    `docs/production/ACTIVE.md`; not a gate.)
  - [ ] x86-64 and arm64
  - [x] a portable-ISA release build (no `-march=native`) next to the native performance build
    (2026-11-03: `-DAXIOM_MARCH=x86-64-v2`, default `native`; `--mode portable` 289/289; post-merge job.)
- [ ] **Build caching** (ccache or a remote compiler cache). Target: engine plus tests rebuild in
  minutes.
- [ ] **Gating tiers:**

| Tier | Runs on | Contents | Time budget |
|---|---|---|---|
| Pre-merge | every pull request | unit tests (with the exclusion list), lint, format check, a short model-test sweep | under 20 min |
| Post-merge | every commit to main | sanitizer suites, longer model tests, crash and power-loss emulation, API conformance | under 2 h |
| Nightly | main | deterministic simulation (thousands of seed-hours), fuzzers, upgrade matrix, long crash tests | overnight |
| Weekly / release | release candidates | Jepsen suites, 5B performance protocol, soak, failure drills | days |

- [ ] **The whole unit suite is a gate,** not a hand-picked qualification subset. That subset is how
  `young_run_fold` went unnoticed.
- [ ] **Flaky-test policy:** quarantine requires an owner and a deadline; no test stays red on main.
  - [ ] Known case: `rolling_sizing` is sensitive to parallel load (passes alone). Make it robust,
    or isolate it in its own serial job.
- [ ] **Results history:** per-test pass rate and duration over time, so new flakes are visible.

## 2. Test and performance infrastructure (needed from P1)

- [ ] **Performance lab:** a pool of identical machines with dedicated NVMe devices, replacing the
  single box.
  - [ ] A job scheduler enforcing section 0 per machine: one job at a time, fio calibration brackets,
    raw-device preparation and permission restore, provenance archive (as `bench/checkpoints` does
    today).
  - [ ] A results database and dashboards. Every run is comparable to its controls across machines
    and time (Get mean and tails per phase, rejections, load rate, RSS, routing bits per entry,
    false-positive probes, pages per Get).
  - [ ] Device-state tracking: calibration is recorded with every run. On today's machine, churn moved
    7.5% between identical configurations, and the read ceiling spanned 265-386 MiB/s within one
    session.
  - [ ] Live-run monitoring that posts progress every 40-50 s (phase, operation rates, comparison to
    control).
- [ ] **Simulation farm:** CPU-heavy parallel workers running deterministic-simulation seeds around the
  clock, with automatic seed minimisation and issue filing on failure.
- [ ] **Fuzzing infrastructure:** continuous fuzzing of the parsers (WAL, page, run metadata,
  `WriteBatch`, options, wire protocols) with corpus storage and crash triage.
- [ ] **Crash and fault-injection environments:** root-capable hosts for dm-flakey and dm-log-writes
  power-loss tests. Never on the authorised 5B pool region.
- [ ] **Jepsen and failure clusters** (from P3): dedicated 5- to 9-node VM clusters plus a bare-metal
  set, with root access for partitions, clock skew and disk faults.
- [ ] **Staging environments** (from P3): a full replica-set (later sharded) deployment of the latest
  main under synthetic load, for failure drills and upgrade rehearsals.

## 3. Release engineering (needed from P2)

- [ ] Versioning and branching policy: release branches, long-term-support lines, backport process.
- [ ] Packaging pipelines: deb and rpm packages with apt and yum repositories, tarballs, container
  images and a registry.
- [ ] Artifact signing, an SBOM per release, reproducible builds.
- [ ] Release notes, compatibility tables, and the feature-compatibility-version process for rolling
  upgrades.
- [ ] On-disk format compatibility tests in the release gate: golden databases from older releases
  open, read, write and compact correctly.
- [ ] A security response process: private disclosure, CVE handling, coordinated patch releases.

## 4. Cloud service infrastructure (needed from P6)

- [ ] **Infrastructure as code** (Terraform or equivalent) for every cloud account, network, KMS key,
  IAM role, image pipeline and control-plane deployment.
- [ ] **A golden-image pipeline** for data-plane nodes: hardened OS, kernel settings io_uring needs,
  NVMe tuning, monitoring agents.
- [ ] **Fleet operations:**
  - [ ] staged rollouts of new server versions (internal clusters, then canary customers, then
    waves), with automatic halt on regressions;
  - [ ] fleet-wide configuration changes;
  - [ ] maintenance windows.
- [ ] **Observability of the service itself:**
  - [ ] metrics, logs and traces pipelines sized for thousands of clusters;
  - [ ] SLO dashboards and error budgets;
  - [ ] synthetic probes per region;
  - [ ] a customer-facing status page.
- [ ] **Backup operations:** continuous verification restores, retention enforcement, cross-region
  copy monitoring.
- [ ] **Disaster recovery:** documented and rehearsed region-loss and control-plane-loss procedures.
- [ ] **Capacity and cost management:** instance-pool forecasting, per-cluster cost attribution,
  reserved-capacity purchasing.

## 5. SRE and on-call (needed from P6; lighter version from P3 for design partners)

- [ ] On-call rotations for the data plane and the control plane, with paging policy and escalation.
- [ ] A runbook for every alert. Automated remediation for the common ones: replace node, resync
  member, expand storage.
- [ ] Incident management: severity levels, incident-commander role, customer communication,
  blameless postmortems with tracked follow-ups.
- [ ] Production access controls: just-in-time access, every operator action audited (also required
  for compliance).

## 6. Security and compliance operations (needed from P6; earlier for enterprise customers)

- [ ] Secrets management and key rotation.
- [ ] Vulnerability scanning of dependencies and images, and a patching cadence.
- [ ] SOC 2 Type II and ISO 27001 programmes: policies, evidence-collection automation, auditors.
- [ ] Penetration tests before general availability and annually after; a bug bounty later.

## 7. Developer infrastructure (start now)

- [ ] A reproducible development environment: a container image with the exact compiler and
  libraries.
- [ ] A documentation site: user guide, operations guide, API reference, driver docs.
- [ ] Issue tracking, a design-review process (spec documents in `docs/`, as with the production
  readiness plan), and code ownership.

## 8. Staffing (rough orders of magnitude)

| Area | People | From |
|---|---|---|
| Build, release and test infrastructure | 2-3 | P1 |
| Performance lab | 1 | P1 |
| Cloud infrastructure and SRE | 4-8, growing with the fleet | managed-service beta (P6) |
| Security and compliance | 1-2 | P6 |

These are in addition to the engine, server and driver engineers. Under-investing here is the most
common way database products slip: correctness and performance cannot be demonstrated without it.

---

## First steps (in order)

1. [ ] Encode the section 0 rules in a CI script and stand up the pre-merge tier on self-hosted
   runners. (2026-11-03: `ci/run_suite.py` encodes them and runs either tier on any CI
   service. GitHub Actions workflow `.github/workflows/ci.yml` runs it on self-hosted
   runners labelled `axiom-ci`; registering a runner is open.)
2. [x] Make the whole unit suite green and gating, and fix or isolate `rolling_sizing`.
   (2026-11-03: 289/289 in release and ASan/UBSan; `rolling_sizing` runs with
   `RUN_SERIAL`, its checks unchanged.)
3. [ ] Add the post-merge sanitizer tier. (2026-11-03: the workflow's `post-merge` job runs it
   on every push to main; live once a runner is registered.)
4. [ ] Turn the existing `bench/checkpoints` launch and qualification scripts into a lab scheduler
   with a results database, starting with the current machine, then add identical machines.
5. [ ] Add nightly fuzzing and, once the engine plan's model and crash tests exist, nightly model,
   crash and power-loss runs.
