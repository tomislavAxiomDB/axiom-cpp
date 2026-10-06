# Axiom deployment platform plan: a MongoDB-style deployment model

Status: plan, 2026-10-05. Companion to `docs/production_readiness_plan.md` ("the engine plan").
Audience: the author and the execution agents that will build it.

**Goal.** Customers deploy Axiom the way they deploy MongoDB:
- a single server for development;
- **replica sets** for high availability;
- **sharded clusters** for scale;
- self-managed tooling (packages, Kubernetes operator, automation agent);
- eventually a **managed cloud service** (Atlas-like): drivers, a shell, backups with point-in-time
  restore, monitoring, security and rolling upgrades, all included.

This document covers everything that must exist **outside** the embedded engine to get there, the
engine capabilities that infrastructure depends on, the decisions to take first, a phased build
order, and the testing that distributed infrastructure needs.

---

## 0. Decisions to take first (author)

These shape everything else. Each has a recommendation.

### D-1 Client-facing data model and protocol

| Option | What customers get | Cost |
|---|---|---|
| A. Native KV and transaction API over gRPC | Typed SDKs generated in every major language; ordered KV, batches, snapshots, transactions | Build and maintain our own drivers; customers must learn a new API |
| B. MongoDB wire-protocol compatibility (OP_MSG, BSON, a subset of query and aggregation) | Existing MongoDB drivers, shell, Compass and many applications work unchanged | Very large surface (query planner, operators, aggregation, indexes); compatibility is never complete. Precedents: FerretDB, Amazon DocumentDB, Azure Cosmos DB for MongoDB |
| C. A then B | A first, as the platform API; a document layer and wire-compatible front end on top later | Longest total, but each step ships something |

**Recommendation: C.**
- The deployment infrastructure (replication, sharding, operations) is the same under A and B. Build
  it once, on a narrow and well-tested API (A).
- Add the document model and wire compatibility (section 8) as a layer that uses the same cluster.
- Get legal review before B. The wire protocol is publicly documented and the drivers are Apache-2.0
  licensed, but we must not use any MongoDB server code.

### D-2 Replication and partitioning architecture

| Option | Model | Notes |
|---|---|---|
| A. MongoDB-style | One Raft-replicated log per **replica set**; sharded clusters are several replica sets plus config servers and routers; data moves between shards by chunk migration | Matches the requested model and its operational vocabulary; rebalancing is coarse (chunks move between whole replica sets) |
| B. Multi-Raft ranges | Each key range is its own Raft group (TiKV, CockroachDB); a placement driver moves replicas and leaders | Finer-grained elasticity and automatic rebalancing; far more Raft groups to run (heartbeats, snapshots); harder to explain to MongoDB-minded operators |

**Recommendation: A.** It is what was asked for, it is simpler to operate and test, and chunk migration
reuses engine capabilities we need anyway (range export, ingest and delete). Keep the replication
module general enough that a later move to B stays possible.

### D-3 Time and consistency model
- **Hybrid logical clock (HLC) cluster time** on every node, gossiped on every message.
- Raft log index per replica set.
- Engine sequence numbers per node, mapped to log indexes on apply.

Guarantees:
- **Write concern:** `w:1`, `w:majority`, and `j:true` (durable WAL on the acknowledging nodes).
- **Read concern:** `local`, `majority` (read at the majority-committed snapshot), `linearizable`
  (primary plus a read barrier), and `snapshot` at a cluster time (used by distributed transactions).
- **Causal consistency** through client sessions carrying `operationTime` and `clusterTime`. Cluster
  time is signed so that clients cannot advance it.

Decision needed: snapshot reads at a cluster time across shards need each node to map a cluster
timestamp to a local snapshot.
- Option 1: record the (cluster time, log index, engine sequence) triple on every apply and keep a
  bounded history window.
- Option 2: user-defined timestamps in the engine (the version in the key, engine plan section 4.1
  variant).

**Recommendation: Option 1.** It needs no engine format change beyond the engine plan; the mapping
history is bounded by time, not by item count.

### D-4 Implementation language: C++
Everything is written in C++, as the engine is: the server, replication, routers, config servers,
automation agent, Kubernetes operator and control plane. One language, one toolchain, and the server
links the engine's C++ API directly, with no cross-language boundary.

Consequences for the design:
- **Raft:** implement it in-house in C++ against injectable network, disk and clock interfaces. That
  is what deterministic simulation (section 9) needs, and it lets the Raft log double as the engine's
  write-ahead log (section 3.3). NuRaft (Apache-2.0) is the existing C++ library to evaluate as a
  reference or a starting point.
- **RPC:** gRPC C++ with protobuf for client and node-to-node traffic.
- **Deterministic simulation:** a C++ simulation runtime (FoundationDB-style) behind the same
  injectable interfaces.
- **Kubernetes operator and control plane:** C++ using the Kubernetes REST API directly.
- The engine's C API (engine plan API-2) exists for third-party language bindings, not for the server.

### D-5 Product tiers and licensing
Decide what is open source and what is commercial, and on which licence. The common split: a
community single node plus replica sets; enterprise adds sharding, encryption, LDAP/OIDC and audit;
cloud is managed. This affects repository layout and build pipelines, so decide it early.

---

## 1. Engine prerequisites (must land in the engine first)

From `docs/production_readiness_plan.md`, with the milestone that delivers each:

| Needed by the platform for | Engine capability |
|---|---|
| Durable acknowledgement, crash safety, `j:true` | WAL replay and `sync` writes (M1) |
| Detecting bad disks and replicas | Page and WAL checksums, format versioning (M2) |
| Applying replicated operations atomically, with the applied index in the same batch | `WriteBatch`, `Delete`, `DeleteRange` (M3) |
| Majority reads, consistent backups, initial sync, change streams | Snapshots, iterators, `MultiGet` (M4) |
| Databases and collections, metadata separate from data | Column families (M5) |
| Per-shard transactions (distributed-transaction participants) | Transactions, `GetForUpdate` (M6) |
| Initial sync, chunk migration, backups | Checkpoint, ingest, backup (M7) |
| Server error handling and observability | Error model, metrics, logging, options (M7) |
| Customer client libraries in other languages | C API (M8) |

**Additional engine requirements** introduced by this plan. Add them to the engine plan as new items.

- **ENG-P1 Deterministic apply.** The engine must apply a replicated `WriteBatch` so that it produces
  the same logical state on every replica. It must also be able to store the log index and cluster
  time inside the same batch (an `applied_index` key in a system column family). Engine sequence
  numbers are local; they never need to match across nodes.
- **ENG-P2 Range size and hotness statistics.** Approximate bytes and keys per key range, for split and
  balance decisions, from per-run key ranges and page counts in `.rmeta` v4. Approximate is fine;
  memory must be bounded by runs, not keys.
- **ENG-P3 Range export and import.** Iterate a key range at a snapshot into ingestible run files (the
  `SstFileWriter` path), ingest on the destination, then `DeleteRange` on the source. This is the
  chunk-migration and initial-sync fast path.
- **ENG-P4 Encryption at rest.** Page-level encryption (for example AES-GCM or AES-CTR plus the page
  checksum) with a per-database data key wrapped by a key-management key (KMIP or cloud KMS). This
  is not in the engine plan today. Alternatively, rely on device or filesystem encryption (LUKS) for
  v1 and document that.
- **ENG-P5 An io_uring fallback.** The engine requires liburing and always uses io_uring for
  compaction reads. Docker's and some Kubernetes runtimes' default seccomp profiles block io_uring,
  and some hardened kernels disable it. Two options:
  - a pread/pwrite thread-pool fallback, selected at open when io_uring setup fails;
  - documented seccomp profiles.
  Both are needed for container deployments.
- **ENG-P6 Fast restart.** Restart time (TRL replay plus WAL replay) bounds failover recovery and the
  duration of rolling upgrades. Measure it at 5B keys (engine plan DUR-5) and set a target, for
  example under 60 s for 1B keys per node.
- **ENG-P7 Multi-tenant resource control.** Per-namespace quotas (storage bytes, write rate) and
  fair background I/O between tenants on one node, extending the existing merge pacing. Required for
  the shared tiers of the cloud service.
- **ENG-P8 Capacity model.** A sizing formula for a node. Routing memory is about 10.5-11.5 bits per
  physical entry (5B keys is about 6.6 GB at the measured 10.5). Add the memtable budget, the
  page-cache floor, and server overhead. Customers and the managed service use it to choose instance
  sizes and the point at which to shard.

---

## 2. The server (`axiomd`): single node

### 2.1 Process and configuration
- One server process per node, hosting one engine instance with namespaces (databases and
  collections) mapped to column families. Namespace metadata lives in a system column family.
- Configuration: a YAML file plus CLI overrides; runtime-adjustable settings through admin commands.
- systemd unit; signals (SIGTERM for graceful shutdown, SIGHUP for log rotation).
- Storage: Directory backend on XFS or ext4, or the raw-device backend. Document the trade-offs (the
  raw device needs the `axiom-storage` preparation tool, `O_DIRECT` and exclusive access).
- Health endpoints (liveness, readiness), and `serverStatus`-equivalent metrics.

### 2.2 Network and protocol (native API, D-1 option A)
- gRPC over HTTP/2 with TLS. Unary calls for point operations; streaming calls for scans, change
  streams and bulk load.
- Request pipeline: connection limits, an admission queue with deadlines, per-request timeouts,
  cancellation propagated into engine iterators, backpressure when the engine signals a write stall
  (engine plan WR-6).
- API surface, version 1:
  - `Get`, `MultiGet`, `Put`, `Delete`, `DeleteRange`, `Write(batch)`;
  - `Scan(range, limit, reverse, snapshot)`;
  - `Begin`, `Commit`, `Abort` with sessions;
  - namespace administration;
  - server status;
  - change-stream subscription (section 3.6).
- **Idempotency.** Every write carries a session id and transaction number, so retried writes are
  applied at most once. Retryable writes, as in MongoDB, need a deduplication table per session in a
  system column family, bounded by the number of live sessions.
- Protocol versioning: `server_api_version` in the handshake and a feature-compatibility version
  (section 6.4).

### 2.3 Security
- TLS for client-to-server and node-to-node traffic. Certificate reload without restart.
- Authentication: SCRAM-SHA-256 first, then x.509 client certificates; LDAP and OIDC in the
  enterprise tier.
- Authorization: role-based access control (built-in roles: read, readWrite, dbAdmin, clusterAdmin,
  root; custom roles), scoped to database and collection.
- Audit log: authentication events, administrative commands, configurable data access. JSON lines
  with rotation.
- Encryption at rest: ENG-P4, or device-level encryption for v1.
- Secrets: keyfile or certificates for intra-cluster authentication; a KMS integration for data keys.

### 2.4 Observability
- Prometheus metrics endpoint, mapping engine statistics (engine plan OP-3) plus server metrics:
  connections, operation latency histograms per command, queue depth, replication lag, and so on.
- Structured JSON logs with component tags and levels. A slow-operation log with a threshold.
- Diagnostic capture (FTDC-like): compact, always-on periodic snapshots of server and engine metrics,
  kept for N days and included in support bundles.
- `currentOp` / `killOp` equivalents.

### 2.5 Packaging
- deb and rpm packages, a static or mostly-static tarball, and OCI images (distroless).
- Supported kernel range for io_uring (or the ENG-P5 fallback).
- Reproducible builds and signed artifacts; an SBOM per release.

---

## 3. Replica sets (high availability)

### 3.1 Membership and roles
- 3 to 7 voting members (odd number recommended); non-voting members for read scaling and
  analytics; priority-0 and hidden members; arbiter-like witness members are optional and discouraged
  (MongoDB discourages arbiters too).
- Raft roles: leader (primary), follower (secondary), learner (initial sync, non-voting).
- Elections: Raft with pre-vote and check-quorum (avoids disruption from partitioned nodes), leader
  leases for local linearizable reads, and a priority-aware takeover after a higher-priority node
  catches up. Target: failover detected and completed within about 10 s with defaults (MongoDB's
  default election timeout is 10 s), tunable down.

### 3.2 Log and apply
- **The replicated log is a sequence of entries,** each carrying a serialized `WriteBatch` (engine
  WAL v2 frames are the natural payload), a session or transaction id, and the cluster time.
- Leader flow: the leader appends the entry to the Raft log (its own durable log; see 3.3), replicates
  it, and once a majority is durable, commits and applies it to the engine with the applied index in
  the same batch (ENG-P1).
- **Apply after commit** (standard Raft) on all nodes. This avoids MongoDB-style rollback of writes
  that were applied but never replicated. The cost is that `w:1` latency includes replication when
  the operation needs commit. Decide whether `w:1` acknowledges on leader-durable (faster, may be
  lost on failover, which is MongoDB's `w:1` semantics) or on commit.

### 3.3 Raft log storage
- **Option 1:** a separate Raft log file set (segmented, checksummed, fsync per batch group). The
  engine then runs with WAL disabled, because the Raft log is the WAL: on restart, replay from the
  engine's applied index. Write bytes go to disk once.
- **Option 2:** Raft log in a column family of the engine itself (simpler, but writes go through the
  LSM twice).
- **Recommendation: Option 1.** The engine plan's `disable_wal` mode becomes the production
  configuration under replication. An engine checkpoint (or periodic flush) bounds replay. Log
  truncation (the "oplog window") is bounded by size and time, but never truncates entries a lagging
  member still needs, within a configured window. Members beyond the window resync (3.4).

### 3.4 Initial sync and resync
- A new or stale member requests a snapshot. The leader produces an engine checkpoint (engine plan
  OPS-3), or range-export files (ENG-P3) streamed over the network with checksums, then streams log
  entries from the checkpoint's applied index.
- Throttling: the snapshot transfer is rate-limited so it does not starve foreground traffic.

### 3.5 Reads
- **Read preference:** primary, primaryPreferred, secondary, secondaryPreferred, nearest; with
  `maxStalenessSeconds` and tag sets.
- **Majority reads:** each node keeps a snapshot at the majority-commit point (engine snapshot,
  advanced as the commit index moves).
- **Linearizable reads:** a read-index barrier, or leader lease.

### 3.6 Change streams
- An ordered, resumable stream of committed changes per collection, database or cluster, built from
  the committed log.
- Resume tokens encode (log index, cluster time).
- Retention is bounded by the log window. Long-running consumers that fall behind get an explicit
  "resume token expired" error.
- Optional pre-images and post-images (needs a bounded image store, which costs storage, not memory).

### 3.7 Maintenance
- Membership reconfiguration with joint consensus or single-step changes, as Raft allows.
- `stepDown`; maintenance mode.
- Rolling restart and upgrade procedures (section 6.4).

---

## 4. Sharded clusters (scale-out)

### 4.1 Components
- **Shards:** each shard is a replica set (section 3).
- **Config servers:** a dedicated replica set storing cluster metadata: databases, collections,
  shard keys, chunk ranges with versions, zones, balancer state, and distributed-transaction
  coordinator records.
- **Routers (`axiom-router`):** stateless processes that clients connect to.
  - They cache the routing table with versions, route by shard key, scatter and gather for non-key
    queries, and merge sorted streams.
  - They refresh on a stale-config error from a shard (version mismatch), retry, and are horizontally
    scalable.

### 4.2 Partitioning
- **Shard key** per collection: range sharding (good for range scans; risk of hot spots on monotonic
  keys) or hashed sharding (even spread; no range locality). Compound shard keys are supported.
- Chunks are contiguous key ranges (range sharding) or hash ranges, with a target size (for example
  128 MB to 1 GB). Splits are driven by size and load statistics (ENG-P2).
- **Zones:** pin key ranges to shards with tags (data residency, tiering).

### 4.3 Balancer and chunk migration
- The balancer runs on the config-server primary. It evens chunk counts and data size across shards,
  respects zones and a balancing window, and throttles concurrent migrations.
- **Migration protocol** (donor shard D to recipient shard R for range X):
  1. R clones X at a snapshot from D (range export, ENG-P3, streamed).
  2. R catches up by applying D's committed log entries that touch X, from the snapshot point.
  3. **Critical section:** D briefly blocks writes to X, R applies the final delta, and the config
     servers commit the new chunk owner and version (a majority write).
  4. D rejects stale-version requests (routers refresh). D deletes X asynchronously (`DeleteRange`
     with whole-run deletion, ENG-P3).
  - Crash recovery at every step: idempotent steps, plus a migration-state document on the config
    servers.
- Draining a shard for removal, and adding a shard, use the same machinery.

### 4.4 Distributed transactions
- Single-shard transactions use the shard's own transactions (engine plan M6) under Raft.
- **Cross-shard transactions:** two-phase commit with a coordinator. The coordinator is the first
  participant shard, and its decision record is replicated in its log, as in MongoDB 4.2+.
  - Participants prepare: they validate and persist a prepare record with locks held. The
    coordinator decides; participants commit or abort.
  - A prepared transaction's locks block conflicting writes. Readers of prepared keys wait or read at
    an earlier snapshot.
  - Snapshot isolation at a cluster time (D-3).
- Transaction limits: lifetime (for example 60 s), size, and participant count.

### 4.5 Cluster-wide operations
- Consistent cluster backups (section 5.2).
- Cluster-wide change streams: merge per-shard streams by cluster time at the router.
- Online resharding (change of shard key): a later phase. Copy into a new layout, catch up from the
  logs, cut over.

---

## 5. Operations: self-managed tooling

### 5.1 Client tooling
- **Drivers or SDKs** for customer languages, starting with C++, Java, Python, Node.js and Go; others
  by demand. Generated gRPC
  stubs plus a hand-written layer providing:
  - connection pools and topology discovery (replica-set and router awareness);
  - server selection by read preference;
  - retryable reads and writes;
  - sessions with causal consistency;
  - transaction helpers with automatic retry of transient errors;
  - a shared conformance test suite run against every driver (as MongoDB's driver specs are).
- **Shell (`axiomsh`):** interactive, scriptable, with admin helpers.
- **Tools:** import and export (JSON, CSV), dump and restore (logical), bench (network YCSB), top and
  stat utilities.

### 5.2 Backup and restore
- **Physical backups:** engine checkpoints (engine plan OPS-3/OPS-4) taken from a secondary, uploaded
  to object storage (S3, GCS, Azure Blob) with checksums. Incremental, by immutable run-file
  identity.
- **Continuous log archival** of the Raft log (or change stream) to object storage gives
  **point-in-time recovery** to any second within the retention window.
- **Sharded clusters:** coordinate a cluster-wide restore point.
  - Either pause the balancer and take per-shard snapshots at a common cluster time, then replay each
    shard's log to exactly that cluster time on restore;
  - or snapshot the config servers at the same cluster time.
- Restore to a new cluster (the default), in-place restore, and queryable backups (mount a snapshot
  read-only) later.
- **Backup verification:** automatically restore samples and verify checksums and document counts.

### 5.3 Automation agent
- A per-node agent (C++) that converges the node to a desired state:
  - install and upgrade binaries;
  - write configuration;
  - start and stop processes;
  - join replica sets and add shards;
  - rotate certificates;
  - run backups;
  - report health.
- It talks to a management server (5.5) or reads a local desired-state file. It is the foundation for
  both the Kubernetes operator and the managed service.

### 5.4 Kubernetes operator
- Custom resources `AxiomReplicaSet` and `AxiomShardedCluster`; StatefulSets with stable identities;
  PodDisruptionBudgets; anti-affinity.
- **Storage:** local NVMe PersistentVolumes (Filesystem mode for the Directory backend; Block mode,
  `volumeMode: Block`, for the raw-device backend), with performance notes.
- Security contexts: io_uring needs a seccomp profile that allows it, or the ENG-P5 fallback.
  Raw block devices need the device to be exposed to the pod.
- Rolling upgrades orchestrated per member (secondaries first, then `stepDown` the primary); scaling
  members and shards; TLS through cert-manager; backups to object storage; Prometheus ServiceMonitor.
- Helm chart for installation.

### 5.5 Management server (self-hosted "Ops Manager", enterprise)
- A web UI and API for fleet management: deploy, upgrade, back up, restore, monitor, alert; driven
  through the automation agents. Shares most code with the cloud control plane (section 7).

---

## 6. Cross-cutting infrastructure

### 6.1 Cluster membership and discovery
Seed lists, a DNS seedlist format (like `mongodb+srv`), topology change notifications to drivers, and
the router's routing-table cache invalidation.

### 6.2 Time
HLC on every node. A clock-skew monitor alarms when the skew exceeds a bound; lease-based reads
depend on bounded skew, so document NTP or chrony requirements.

### 6.3 Flow control
Replication-lag-aware write throttling, as in MongoDB's flow control, keeps the majority commit point
from lagging. Admission control per tenant (cloud).

### 6.4 Versioning and upgrades
- The **feature-compatibility version (FCV)** gates new on-disk and protocol features until every
  member runs the new binary. This enables rolling upgrades and downgrades within one major version.
- On-disk format compatibility follows engine plan API-4.
- Wire-protocol versioning (`server_api_version`) with a deprecation policy.

### 6.5 Release engineering
- Continuous integration across the matrix: Linux distributions and kernels, x86-64 and arm64. The
  engine builds with `-march=native` today, so portable release builds need a baseline ISA plus
  runtime dispatch for hot paths.
- Nightly long tests (section 9), staged rollout channels, and signed releases.

---

## 7. Managed cloud service ("Atlas-like")

### 7.1 Control plane (multi-tenant, C++)
- **Organisation, project and user management;** SSO; API keys; RBAC for the console.
- **Cluster lifecycle API:** create, scale (vertical, adding shards, storage), upgrade, pause,
  terminate. A desired-state store plus reconcilers that drive automation agents or the Kubernetes
  operator in data-plane accounts.
- **Provider integration:** AWS first (EC2 with local NVMe, for example i4i or i7ie families, or
  EBS), then GCP and Azure. Regions; multi-AZ placement of replica-set members.
- **Networking:** a dedicated VPC per project, VPC peering, private endpoints (PrivateLink), IP
  access lists, TLS-only endpoints, and DNS (SRV records per cluster).
- **Backups:** scheduled snapshots plus continuous PITR into provider object storage, cross-region
  copies, restore workflows.
- **Monitoring:** per-cluster metrics pipeline, dashboards, alerting (email, PagerDuty, Slack,
  webhooks), the performance advisor (slow-operation analysis), and log download.
- **Metering and billing:** instance-hours, storage, backup storage, data transfer; usage pipeline to
  invoices; free and shared tiers (needs ENG-P7 multi-tenancy) or dedicated-only at first.
- **Support and operations tooling:** fleet health, safe automated remediation (replace failed node,
  resync), maintenance windows, incident tooling, audit trails for operator actions.
- **Compliance:** SOC 2 Type II, ISO 27001, GDPR, data residency; HIPAA and PCI later; customer-managed
  keys (bring your own key) for encryption at rest.

### 7.2 Data plane
- Customer clusters run on dedicated VMs (or Kubernetes node pools) in the provider account per
  region, with the automation agent on each node.
- Images are hardened OS images with the kernel settings io_uring needs, NVMe tuning and the
  monitoring agents.
- Node failure handling: automatic replacement and resync from peers (section 3.4) or from backup.

### 7.3 Service-level objectives
Publish availability targets per tier (for example 99.95% for multi-AZ replica sets), with RPO and RTO
for restores. The engineering targets for failover time, resync throughput and backup and restore
throughput come from these.

---

## 8. Document layer and MongoDB wire compatibility (D-1, option C, second step)

- **Document model:** BSON (or a JSON superset) documents stored as values. `_id` is the primary key.
  The collection maps to a column family with key = `encode(_id)`.
- **Secondary indexes:** index entries in index column families, maintained in the same transaction as
  the document write.
  - In sharded clusters, indexes are local to each shard: queries without the shard key scatter, as in
    MongoDB.
  - Unique indexes on non-shard-key fields are not supported across shards, as in MongoDB.
- **Query layer:** filter, projection and sort, a rule- and cost-based index selection planner,
  aggregation pipeline stages in order of demand (`$match`, `$project`, `$group`, `$sort`, `$limit`,
  `$lookup` later), and update operators (`$set`, `$inc`, `$push` and so on, which pair naturally with
  the engine's merge operator).
- **Wire front end:** OP_MSG and BSON, the handshake (`hello`), SCRAM authentication, and the
  commands drivers and tools need (CRUD, `getMore` cursors, `listCollections`, `createIndexes`,
  `serverStatus`, sessions and transactions).
  - Measure compatibility by running the official drivers' test suites and a compatibility corpus
    (FerretDB publishes one).
- Positioning: honest compatibility tables per release.

---

## 9. Testing infrastructure for the distributed system

Distributed infrastructure fails in ways unit tests do not find. Build these from the start.

1. **Deterministic simulation testing (highest priority).**
   - Run the whole cluster (servers, replication, routers, config servers, clients) in one process
     with simulated network, disk and time under a seeded scheduler (FoundationDB-style C++
     simulation runtime).
   - Inject faults: message loss, delay, duplication and reordering; partitions; process crashes and
     restarts; disk errors; torn writes (reusing the engine plan's power-loss emulation); clock skew.
   - Check invariants continuously: linearizability of single-key operations, no lost committed
     writes, snapshot and serializable isolation for transactions, chunk ownership uniqueness, and
     change-stream completeness and order.
   - Every failure reproduces from its seed. Run millions of simulated hours a week in CI.
   - This requires the server code to use injectable I/O and time from day one (design rule for every
     data-plane module).
2. **Jepsen-style tests on real clusters:** a 5-node cluster under nemeses (partitions, clock skew,
   kills, pauses), with Elle and Knossos checkers for transactional and linearizable histories. Run
   for replica sets, then sharded clusters, then transactions.
3. **Upgrade and downgrade matrix:** rolling upgrade from every supported version with FCV
   transitions, under load, verifying data and protocol compatibility.
4. **Failure drills on staging:** node loss, AZ loss, disk full, slow disk, certificate expiry,
   config-server loss, router flapping. Measure failover time, recovery time and data loss (must be
   zero for `w:majority`).
5. **Performance:**
   - a network YCSB harness (new, separate from the frozen embedded harness) at node, replica-set and
     sharded scale;
   - failover latency under load;
   - migration impact on foreground p99;
   - initial-sync and backup/restore throughput;
   - the cost of the network server path (embedded engine against the server on one node, same
     workload).
6. **Driver conformance suite:** shared specification tests every SDK must pass (topology discovery,
   server selection, retries, sessions, transactions).
7. **Soak:** 7-day clusters with mixed workload and random chaos, tracking memory, lag, log windows
   and file counts.
8. **Security testing:** TLS and authentication fuzzing, RBAC matrix tests, dependency scanning,
   external penetration test before general availability, and fuzzing the wire protocol parsers
   (gRPC and, later, OP_MSG and BSON).

---

## 10. Engineering infrastructure, DevOps and SRE

This is a large, separate body of work with its own people. Today there is one benchmark machine,
one serial lock, manual scripts and no CI. That is enough for engine research and nowhere near enough
for a database product. All product code stays C++. The tooling named below (CI services,
Terraform, Helm charts, Prometheus and Grafana) is standard operations configuration, not product
code.

### 10.1 Build and continuous integration (needed from P1)
- **CI service** with self-hosted runners. Builds need liburing, liburcu, a recent GCC and NVMe for
  the realistic tests.
- **Build matrix:**
  - GCC and Clang;
  - Release, Debug and sanitizer (ASan/UBSan, TSan) builds;
  - x86-64 and arm64;
  - a portable-ISA release build (no `-march=native`) alongside a native build for performance.
- **Build caching** (ccache or a remote compiler cache) so the full engine plus server builds in
  minutes.
- **Gating tiers:**

| Tier | Runs on | Contents | Time budget |
|---|---|---|---|
| Pre-merge | every pull request | unit tests (with the exclusion list), lint, format check, a short model-test sweep | under 20 min |
| Post-merge | every commit to main | sanitizer suites, longer model tests, crash and power-loss emulation, API conformance | under 2 h |
| Nightly | main | deterministic simulation (thousands of seed-hours), fuzzers, upgrade matrix, long crash tests | overnight |
| Weekly / release | release candidates | Jepsen suites, 5B performance protocol, soak, failure drills | days |

- **Flaky-test policy:** quarantine with an owner and deadline. A test may not stay red, as
  `young_run_fold` has.

### 10.2 Test and performance infrastructure (needed from P1)
- **Performance lab:** a pool of identical machines with dedicated NVMe devices, so performance runs
  stop queueing behind one box.
  - A job scheduler that enforces the protocol per machine: one job at a time, fio calibration
    brackets, raw-device preparation and restore, results archived with full provenance (as the
    `bench/checkpoints` scripts do today).
  - A results database and dashboards: every run is comparable to its controls across machines and
    time.
  - Device-state tracking: on today's machine, churn throughput moved 7.5% between identical
    configurations and the read ceiling spanned 265-386 MiB/s within one session, so every run must
    record its calibration.
- **Simulation farm:** CPU-heavy, highly parallel workers running deterministic simulation seeds
  around the clock, with automatic seed minimisation and bug filing on failure.
- **Jepsen and failure clusters:** dedicated 5- to 9-node VM clusters (and a bare-metal set) with
  root access for network partitions, clock skew and dm-flakey or dm-log-writes disk faults.
- **Staging environments:** a full replica-set and sharded deployment of the latest main, with
  synthetic load, used for failure drills and upgrade rehearsals.

### 10.3 Release engineering (needed from P2)
- Versioning and branching policy (release branches, long-term-support lines, backport process).
- Packaging pipelines: deb and rpm packages and their apt and yum repositories, tarballs, container
  images and a registry.
- Artifact signing, an SBOM per release, and reproducible builds.
- Release notes and compatibility tables, and the feature-compatibility-version process (6.4).
- A security response process: private disclosure, CVE handling, coordinated patch releases.

### 10.4 Cloud service infrastructure (needed from P6)
- **Infrastructure as code** for every cloud account, network, KMS key, IAM role, image pipeline and
  control-plane deployment (Terraform or equivalent), plus a golden-image pipeline for data-plane
  nodes.
- **Fleet operations:**
  - staged rollouts of new server versions (internal clusters, then canary customers, then waves),
    with automatic halt on regressions;
  - fleet-wide configuration changes;
  - maintenance windows.
- **Observability of the service itself:** metrics, logs and traces pipelines sized for thousands of
  clusters; SLO dashboards and error budgets; synthetic probes per region; customer-facing status
  page.
- **Backup operations:** continuous verification restores, retention enforcement, cross-region copy
  monitoring.
- **Disaster recovery:** documented and rehearsed region-loss and control-plane-loss procedures.
- **Capacity and cost management:** instance-pool forecasting, per-cluster cost attribution,
  reserved-capacity purchasing.

### 10.5 SRE and on-call (needed from P6; lighter version from P3 for design partners)
- On-call rotations for the data plane and the control plane, with paging policy and escalation.
- Runbooks for every alert; automated remediation for the common ones (replace node, resync member,
  expand storage).
- Incident management: severity levels, incident commander role, customer communication,
  blameless postmortems with tracked follow-ups.
- Production access controls: just-in-time access, every operator action audited (required for
  compliance).

### 10.6 Security and compliance operations (needed from P6, earlier for enterprise customers)
- Secrets management and key rotation; vulnerability scanning of dependencies and images; a patching
  cadence.
- SOC 2 Type II and ISO 27001 programmes: policy, evidence collection automation, auditors.
- Penetration tests before general availability and annually after; a bug bounty later.

### 10.7 Developer infrastructure
- A reproducible development environment (a container image with the exact compiler and libraries).
- A documentation site (user guide, operations guide, API reference, driver docs).
- Issue tracking, design-review process (spec documents in `docs/`, as with the engine plan), and
  code ownership.

### 10.8 Staffing implication
Rough orders of magnitude:
- **Build, release and test infrastructure:** 2-3 engineers from P1.
- **Performance lab:** 1 engineer from P1.
- **Cloud infrastructure and SRE:** 4-8 engineers by the managed-service beta (P6), growing with the
  fleet.
- **Security and compliance:** 1-2 engineers by P6.

These are in addition to the engine, server and driver engineers. Under-investing here is the most
common way database products slip: correctness and performance cannot be demonstrated without it.

## 11. Phased roadmap

Sizes are rough orders of magnitude for an experienced team, meant for sequencing, not commitments.
Each phase has an exit criterion.

| Phase | Builds | Depends on | Exit criterion | Size |
|---|---|---|---|---|
| P0 Decisions | D-1 to D-5; architecture specs for server, replication, sharding, time model | none | author sign-off | weeks |
| P1 Engine prerequisites | Engine plan M0-M7, plus ENG-P1, ENG-P5, ENG-P6 | P0 | engine plan acceptance; restart-time target met | large (engine plan) |
| P2 Single-node server | `axiomd`, gRPC API, sessions, idempotent writes, TLS, SCRAM, RBAC, metrics, logs, packaging, 2 SDKs (Go, Python), shell | P1 | network YCSB within an agreed overhead of embedded; security tests pass | medium |
| P3 Replica sets | Raft log, elections, write and read concerns, initial sync, change streams, majority snapshots, rolling restart, physical backup plus PITR, simulation and Jepsen | P2 | Jepsen clean for linearizable KV and SI transactions; failover ≤ 10 s; zero loss at `w:majority` | large |
| P4 Self-managed operations | Automation agent, Kubernetes operator, Helm, monitoring integration, remaining SDKs | P3 | operator manages replica-set lifecycle and upgrades in CI | medium |
| P5 Sharding | Config servers, routers, shard keys, chunk split and migration, balancer, zones, distributed transactions, cluster backups, cluster change streams | P3, ENG-P2, ENG-P3 | simulation plus Jepsen clean on sharded transactions; migration p99 impact within target | very large |
| P6 Managed cloud (single provider) | Control plane, provisioning, networking, backups, monitoring UI, alerting, billing, support tooling, SOC 2 | P4 (P5 for sharded tiers) | public beta on AWS with dedicated clusters | very large |
| P7 Document layer and wire compatibility | BSON documents, secondary indexes, query and aggregation subset, OP_MSG front end | P3 (P5 for sharded) | official driver suites pass for the supported command set | large |
| P8 Enterprise and multi-cloud | Encryption at rest (ENG-P4) with BYOK, LDAP and OIDC, audit, GCP and Azure, shared tiers (ENG-P7), online resharding | P6 | per-feature acceptance | large |

P2 can start once the engine's C API and M4 are in; it does not have to wait for all of P1. P4 and P7
can run in parallel with P5 when there are enough people.

---

## 12. Risks

1. **Scope.** MongoDB's server, drivers, tools and Atlas represent hundreds of engineer-years. The
   phases are designed so each ships something usable (single node, then HA, then scale, then cloud),
   but the full vision is a multi-year programme. Prioritise P2-P4 before committing to P6.
2. **Correctness of distributed protocols.** Raft, migration and 2PC bugs cause data loss.
   Deterministic simulation and Jepsen are mandatory gates, not optional extras.
3. **The network server path** could cost throughput relative to embedded use. Measure early in P2;
   batched requests (`MultiGet`, `WriteBatch`, streaming scans) mitigate it.
4. **io_uring availability** in containers and cloud images (ENG-P5).
5. **Memory model.** Routing memory scales with keys per node (about 10.5 bits per physical entry).
   Instance sizing and shard-split thresholds must respect it (ENG-P8). This is a selling point
   (small index footprint) but needs a clear sizing guide.
6. **Engine semantics in replication.** Apply must be deterministic and idempotent across crashes;
   the applied index must be stored atomically with the data (ENG-P1).
7. **Under-investing in DevOps and SRE** (section 10). Without CI, a performance lab and simulation
   capacity, correctness and performance cannot be demonstrated, and the managed service cannot be
   run safely.
8. **Wire compatibility expectations** (P7). Partial compatibility frustrates users if not clearly
   documented.

---

## 13. Immediate next steps

1. Author decisions on D-1 to D-5.
2. Add ENG-P1 to ENG-P8 to `docs/production_readiness_plan.md` as engine requirements, with
   milestones (P1).
3. Write the architecture specs, in this order: time and consistency model, then replication log and
   apply, then server API (protobuf definitions), then migration protocol, then distributed
   transactions.
4. Prototype the server request path on the engine's C++ API and the deterministic simulation
   harness skeleton early, because both shape all later code.
5. Stand up CI with the gating tiers (10.1) and the performance-lab scheduler (10.2) before P2.
   Every later phase depends on them to prove correctness and performance.
