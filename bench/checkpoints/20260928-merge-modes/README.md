# Selectable optional-compaction policy checkpoint

User-authorized checkpoint after the completed fresh5B/two-hour candidate2.
This is an incremental operating mode, NOT completion of the remaining mean-
latency optimization or the broader evaluation. No push is authorized here.

## Selection

```cpp
axiom::DatabaseConfig config;
config.optional_compaction_mode = axiom::OptionalCompactionMode::kPaced;
```

Or use `AXIOM_OPTIONAL_COMPACTION_MODE=paced` when opening a database. The
environment override is strict: only `legacy` and `paced` are accepted. Invalid
values fail before storage initialization. Selection is frozen at open and
printed as `[config] optional_compaction_mode=...`. Default is `legacy`.

Legacy retains the original optional admission equations, geometric resident
exemptions, concurrency-only I/O allowance, least-active worker scheduling,
and concurrent-maintenance escapes. Paced selects the measured candidate2:
recurring cost for all resident rewrites, scan benefit discounted by competing
foreground Get/write demand, issued-byte pacing for mixed reads, reserved
required-range capacity, and only actual close/feeder/geometry escapes.

Both modes retain the first-feedback synchronization fix. Legacy is therefore
the original policy choice, not a claim of a byte-identical historical binary.
Neither mode changes the format, tier capacities, TRLMap structure, durability,
worker count, pipeline budget, shared harness or foreground queue capacity.

## Qualification

`qualify.py` builds on NVMe and preserves binaries, source hashes, commands,
logs and results on root at `/home/ubuntu/axiom-merge-modes.20260928.PxwcOcXn`.
Its paths are intentionally frozen provenance; allocate fresh output paths
before rerunning it. The script refuses to overwrite its existing evidence.

- Legacy: 27/27 engine tests PASS, 143.57s.
- Paced: 27/27 engine tests PASS, 144.98s.
- Both: existing native variable-key/value content, grow/shrink, ordered scans,
  and six reopen epochs PASS.
- Both: 10M load and exact offered accounting/generator checks PASS, identical
  stream hash 7023220731793515057. These are correctness gates, not speed claims.
- New cross-mode reopen test alternates legacy/paced on one durable database;
  no data, ordering, version or reservation loss.
- Deterministic concurrency tests hold two optional batches in admission and
  prove actual required shared-pipeline reads complete without releasing them;
  legacy also proves all existing worker lanes remain available.

DatabaseConfig/class layout changes require rebuilding the two Axiom adapter
objects. The qualification uses their exact frozen sources/compile flags and
rebuilds them; common offered generator/driver objects and dependency libraries
remain unchanged and hashed. Do not link historical adapter objects against
the new C++ layout. `qualification-result.json` and `qualified-artifacts.sha256`
are the completion/verification receipts.

Measured results, limitations and wrapper-label revalidation are in
`../20260928-merge-isolation/FINAL.md`. Historical isolation/pacing launchers
describe their frozen binaries and must not be repurposed silently for the new
default-legacy binary. Future paced arms must explicitly select `paced` and
verify the log label. No fresh full control or competitor run was needed.

Next authorized work: recover original mean latency while keeping these tails,
useful throughput, routing/memory bounds and correctness. The measured sustained
I/O interference and delayed scan coalescence motivate testing finer optional
I/O issuance, not loosening benchmark queues or claiming a win from unit tests.
