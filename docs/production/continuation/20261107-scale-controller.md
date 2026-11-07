# Production scale controller

`bench/run_production_scale.py` runs the requested sequence on one existing,
verified one-billion-record database: three hours of A, ordinary inserts to five
billion, three hours at five billion when ten billion fits, then conditional
growth to ten billion and the remaining timed workload. The existing capacity
decision includes source data, projected compaction output and observed transient
allocation. The raw device, 2 TiB pool and all engine/resource settings stay fixed.

The separate `growth.records` driver emits explicit configuration, progress and
completion records. The controller accepts growth only after a zero native exit,
valid completion, exact insert count and exact resulting keyspace. It rejects
partial output, changed configuration, backwards progress and duplicate results.
A failed stage cannot advance to the next scale. Database and logs are preserved
on both success and failure; the controller has no reset, retry or machine-power
operation. Collection never authorizes machine shutdown.

Before any native launch, a fresh preflight must bind the current boot, qualified
binary, exact device identity, namespace, known contiguous initial keyspace,
hashed verification evidence and unchanged catalog. The controller also checks
that the old machine-shutdown timer is absent/disabled and no OS shutdown is
pending. The prior partial growth result cannot satisfy this preflight. A new
independent lifecycle, if needed after inspecting the remote host, still requires
the established full physical reset and empty-start evidence before loading.

Twelve local protocol/process tests passed in `production-scale-controller-v1`,
including failure exits, incomplete results, capacity branches, old-boot and
unknown-keyspace rejection, profile drift and shutdown checks. The parser also
accepted the retained successful native 131,077-insert result. No remote or
representative run is claimed by these checks.

`remote-production-v1/restart-v5` contains the qualified controller and unchanged
final native executable. It supersedes v4. Deployment remains blocked on remote
access and the verified initial-keyspace receipt. The recorded workload deadline
limits work only; it never authorizes stopping the machine.
