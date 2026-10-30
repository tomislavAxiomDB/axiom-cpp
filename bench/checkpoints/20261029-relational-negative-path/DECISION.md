# Negative lookup serialization

Parent objective: remove unnecessary serialization and repeated work, and verify representative relational load/mixed performance without changing resource or workload settings.

Evidence: the strict Insert snapshot lookup is absent from the hand-managed loader. The early 16-loader profile assigns 8.64% of sampled cycles to rwlock lock/unlock; recovered stacks include ResolveReadCandidates and GetOnce. Every authoritative empty candidate list nevertheless takes the metadata lock in both resolution and preleasing. These locks guard no point data on a miss. The diagnostic completed with validation and namespace/permission checks passing; its sampled tail is primarily I/O switch events, not proof that metadata locking explains the whole tail. Instrumented elapsed time is not a performance control.

Change: empty candidate resolution returns immediately. The prelease phase skips metadata ownership only for empty point candidates and no disk range publication in this open instance. A sticky atomic is published before the first range image and reconstructed during recovery; retirement never resets it. Defer the key-vector copy until there is a physical candidate. Route lifetime ownership, TRLMap chunk protection, snapshot/private writes, strict duplicate conflicts, durability, memory budgets, and all run settings remain intact.

Dependency test: hold metadata exclusively and prove a routed negative snapshot read completes before release. Then publish a range-only deletion and require its sequence for a route-negative key, preserve the earlier snapshot, and reopen. Existing range, snapshot, file-lifetime, transaction, and relational tests cover the surrounding invariants. Qualify with ASan/UBSan and release builds; compare the existing read-cache/read-reuse controls at full scale. This candidate is not a completed parent objective until end-to-end results pass.

Next action: execute qualification, prepare exact-profile full representative run, measure all phases. No stop, commit, push, or remote-URL inspection is authorized.
