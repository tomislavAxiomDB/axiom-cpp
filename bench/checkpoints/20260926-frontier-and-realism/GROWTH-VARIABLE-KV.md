# MixGraph-derived growing, variable-KV extension

Status2026-09-27T15:12Z: implementation and directed/native qualification PASS;
actual fresh5B Axiom arm launched15:11:39Z. Root
`/home/ubuntu/axiom-growth-variable.20260927.x0nnr9_k`, coordinator
`axiom-ycsb-growth-variable-x0nnr9-k.service`. Rocks/Splinter follow serially.
No5B extension result yet. Initial c0_ewuab packet failed test-source compilation
(nested includes defined two main functions); preserved and replaced after the
test correction. Exact native libraries/adapter objects unchanged. User requested
new inserts and highly variable KV sizes; this is the immediate follow-up to
the completed two-hour overwrite-only reference. No engine changes are intended.

Question: how do the same tight-memory engines handle variable physical records,
size-changing overwrites and newly inserted keys under the established locality,
scan-length and offered-rate model? This is an explicitly synthetic extension,
not an unmodified published MixGraph parameter set or a production trace.

Selected first slice:

- Preserve Prefix_dist key-range locality, 83% Gets and 3% scans. Split its14%
  Put traffic deterministically into7% overwrite and7% new insert using an
  independent seeded random domain. Keep all six20-minute offered-rate steps.
- Initial keys have coordinate (rank,0); inserts have (selected rank,arrivalID+1).
  Encode each coordinate as two unsigned64-bit big-endian words, then append
  deterministic padding. No key collides, no key changes when updated, and
  inserts sort between initial keys rather than all appending beyond scan traffic.
  Guard arrival-ID overflow. A native scan test must validate exact byte order.
- Key lengths16/24/40/72/136/256 bytes have masses32/16/8/4/2/2 out of64
  (mean35.75bytes). Choose length from a stateless hash of the full coordinate
  and seed, independent of value length and operation selection.
- Reuse the existing declared long-tail value model40/72/136/264/520/1032
  field bytes, masses32/16/8/4/2/2 out of64, mean120bytes. Apply it to initial
  load AND all new/updated values. Field serialization adds14bytes. Values can
  grow and shrink; actual distributions and bytes must be reported.
- Expected initial logical KV mean169.75bytes (about848.75GB at5B); this is a
  different byte-size dataset from the105-byte reference, not a byte-only ablation.
- Point reads/overwrites continue to select initial keys. Scans can encounter
  successful new inserts. This avoids reads of rejected/uncompleted inserts and
  an unbounded per-key acknowledgement bitmap, but does not cover latest-key
  point locality or overwriting newly inserted keys. State this limitation.
- Keep existing pipeline/FPR/cache/thread/WAL/direct-I/O settings. Resolve actual
  scratch arena headroom from the larger byte footprint before5B. Splinter's
  disk-only arena is increased from1128GiB to2048GiB within the authorized raw
  extent (Axiom already uses2048GiB), with cache/memory settings unchanged.
  Runner and native validators enforce this explicit capacity. Never change
  memory silently to pass a trial.

Invariants: immutable existing reference packets; identical offered streams on
all engines; rejected arrivals never become hidden successful writes; all native
errors fail a trial; bounded generator/telemetry memory; exact key/value byte
conservation; no per-key tracking; no DB calls to compute request shape; drain
accepted work before close; no engine guarantee changes.

Acceptance before5B: model determinism/collisions/order/bounds; driver lifecycle,
failure propagation, overload replay and accounting; exact native content,
interleaved scans, grow/shrink and clean reopen on all engines; producer headroom
above the maximum offered rate; whole-process RSS and telemetry overhead retained.
Then launch a detached serial fresh5B Axiom/Rocks/Splinter campaign and monitor it.
The older46 sensitivity trials remain deferred. This does not complete the parent
evaluation, repetitions, new-key point-locality or crash/durability coverage.
