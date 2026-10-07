# Persisted options and administrative commands

Public `DB::Open` validates the checksummed options record before engine startup.
Changes to persisted `k_l0`, `k_general` or `l0_generations` return
`InvalidArgument`. Unknown option format/key-space/comparator versions are
unsupported; missing, malformed or damaged referenced files fail closed.
Databases predating options records adopt one after their existing layout has
opened successfully. Internal engine defaults and benchmark profiles are unchanged.

`OPTIONS-N` records the supplied public options. A synced file is published
before `CURRENT_OPTIONS` changes. Identical options reuse the current file;
changed options retain the old record. A failed first publication that leaves
an options record without its pointer requires explicit repair, rather than
guessing a configuration. Checkpoints and backups include both the pointer and
its referenced record. Historical options are not needed in a restored copy.

`LoadOptions(directory, &options)` reads the record and current family TTLs
without opening the engine. Caller-supplied runtime merge/filter objects and
Clock are retained. Required callback implementations must still be registered;
their persisted bindings remain authoritative in `CFREGISTRY`.

The current record covers fields in the public `Options` interface. Consolidating
remaining internal/environment policy fields is still M7 work; this is not yet
a complete effective-engine-configuration export.

`axiom-tool` loads the recorded configuration before opening an existing DB:

```text
axiom-tool backup DB REPOSITORY
axiom-tool list-backups REPOSITORY
axiom-tool verify-backup REPOSITORY ID
axiom-tool restore REPOSITORY ID DESTINATION
axiom-tool checkpoint DB DESTINATION
axiom-tool verify CHECKPOINT
axiom-tool get DB KEY
axiom-tool put DB KEY VALUE
axiom-tool scan DB [PREFIX]
axiom-tool properties DB NAME
```

The tool requires persisted options and operates on Directory databases. It
does not guess missing options, instantiate application callbacks, format raw
devices or overwrite restore destinations. Dump/repair commands, generalized
properties and runtime policy consolidation remain unfinished. The options and
tool changes passed gate123 (6/6 tests,9.64 seconds) on 2026-10-07; evidence is
`/mnt/nvme1/axiom-semantic-ops-gate123.20261007.icqrnc7r`.

Gate130 passed the current options/backup/checkpoint suite (seven tests with
pool isolation): `/mnt/nvme1/axiom-semantic-ops-gate130.20261007.bvmqkx75`.
This includes the additive `routing_fill_target` field; its default zero keeps
existing behavior. The benchmark adapter explicitly reads its established
value from the frozen production profile. `DB::GetProperty` also exposes
`axiom.stats` and `axiom.runs-per-tier` as cold JSON samples without adding hot
path instrumentation. Full logging/metrics/exporter integration remains open.
