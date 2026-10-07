# M3 range-delete functional qualification

PASS at 2026-10-06T03:44:52Z. Engine packet:
`/mnt/nvme1/axiom-range-delete-qual.20261006.wtf179z6`.

- 77 selected engine checks passed in legacy mode (321.04 seconds).
- The same 77 checks passed in paced mode (328.66 seconds).
- Unchanged frozen adapters were recompiled against the candidate headers.
- Native variable-key content, grow/shrink, scans and six clean reopen epochs passed.
- The existing 10M-load accounting/generator gate passed, with offered stream
  hash `7023220731793515057`.
- All 273 engine source hashes match the independently built range-workload
  packet `axiom-range-workload-qual.20261006.xbc0ecxv`.

| Artifact | SHA256 |
|---|---|
| `axiom` | `3b81df342ba11c848ca511f1cadc2513e95515d39a88a3ed89ba9370959ea0ad` |
| `native-axiom` | `eaf815d18eba82d746adc47ebae59278243a335c4337020fe0b7217a791b1ea3` |
| Qualification `libaxiom_core.a` | `939eb6b588dceb3747f9a0738b67425ff221dfb964e87f1756050e8699da006e` |
| Uninstrumented `axiom-range-delete` | `29f2a574a380eec630f8e2cdbf2df723e2b36488c7c64c706214aa56cba48d7f` |

The workload binary passed four fixed cases: uneven ranges, empty values,
single-key ranges and 100,003 keys with compaction. Each case passed five full
Get/Scan model checks through deletion, clean reopen and reuse. These checks
establish functionality, not a performance improvement.

The first workload packet `axiom-range-workload-qual.20261006.h6fte_3e` is
retained as failed evidence. Its single-key case exposed a marker-only run with
an empty physical SST reaching a route-transfer path that required point routes.
Tests-47 reproduced the abort. Empty-stream coverage recognition fixed it;
tests-48, all four rebuilt workload cases and this full qualification passed.

Whole-run scan avoidance currently applies to fully covered ordinary cohorts.
An 8,192-key bottom fixture read three boundary records, skipped 502 merge pages
and retired 8,192 routes. Crash immediately after durable empty-output
registration recovered without resurrecting inputs. Mixed cohorts and selected
or fused inputs use the normal exact record merge. Logical emptiness alone does
not prove every historical file or marker has been reclaimed.

The separate representative range measurement passed at 03:52:19Z; see
`../../workloads/results/20261006-range-delete.md` for timings and limits. Batch
performance and the previous 5B guardrails remain unresolved. WAL batch replay,
sync acknowledgement, snapshots and later milestones are outside this result.
