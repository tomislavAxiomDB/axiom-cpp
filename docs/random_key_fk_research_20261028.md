# Random-key FK acceleration: research and design decision

Research date: 2026-10-28. Objective: trade small resident memory for a substantial reduction in exact FK-check cost on arbitrary binary/string keys, including high-entropy keys and mutations. Temporary construction space is acceptable. False-positive FK acceptance, a database-wide full-key cache, an assumed external key-to-ID oracle, and a zero-coverage fallback are not solutions. Existing native engine configuration remains unchanged.

The strongest defensible design is to preserve identity evidence from an authoritative lookup or insertion and use it in subsequent relationship operations. Compact routing can improve the first resolution, but does not itself establish arbitrary-key membership. This is a proposed Axiom architecture, not a measured implementation or a claim that a published filter satisfies every requirement.

## What the newest work actually provides

| Work and date | Verified capability | Applicability and limitation |
|---|---|---|
| [PHastR](https://arxiv.org/html/2610.17833v3), submitted Oct 13, revised Oct 16, 2026 | Static minimal perfect hashing at about 1.94 bits/key. The latest paper reports 34% faster queries than PHast+ in its billion-key experiment. Offline construction streams original keys once and spills hashes. | Strong newest candidate for compact immutable-run address selection. A nonmember may map to an occupied slot; full-key verification remains necessary. Rank-to-location data, mutable deltas, construction I/O and compaction must be charged separately. It does not beat an already-correct one-read path merely by using fewer routing bits. |
| [Tiny Pointer Hash Tables](https://arxiv.org/html/2607.28892v1), Jul 30, 2026, PVLDB 19(9) | Practical dynamic exact dictionaries using compressed pointers and information-preserving quotienting. Supports deletion and online resizing; released implementation handles 64-bit keys/values. | Useful for integer-specialized metadata and mutable directories. A one-byte pointer is not a one-byte arbitrary-key dictionary. Variable-length support requires access to the original keys. [Standalone artifact](https://github.com/Xilinion/TPHT). |
| [STEM²](https://arxiv.org/html/2607.16990v1), Jul 18, 2026, PVLDB 19(9) | Dynamic exact classification among disjoint sets; paper reports over 120 million lookups/s. | Its query contract promises membership in enumerated universe U. It identifies a set, but cannot validate whether a fresh arbitrary string is in U. Control-plane key indexes also consume memory. [Artifact](https://github.com/YannianNiu/STEM2_VLDB2026). |
| [Resizable Retrieval](https://arxiv.org/abs/2606.15944), Jun 14, 2026 | Resolves a theoretical resizing problem for dynamic key-to-value retrieval with space tied to current population. | Explicitly queries x already in K. The retrieved value is not a proof of membership for an unknown query. Relevant after identity is established, not a complete FK recognizer. |
| [Sphinx](https://www.vldb.org/pvldb/vol18/p4424-maghrebi.pdf), VLDB 2025 | Practical dynamic succinct disk index, including insertion, deletion, expansion, and one read for a present key. | The roughly 4-bit figure covers succinct trie metadata, not all payload/location storage. It distinguishes stored keys from one another; absent-key candidates still need verification. Practical mutable routing comparator, not zero-I/O positive certification. [Artifact](https://github.com/sfmqrb/sphinx). |
| [PtrHash](https://drops.dagstuhl.de/storage/00lipics/lipics-vol338-sea2025/html/LIPIcs.SEA.2025.21/LIPIcs.SEA.2025.21.html), SEA 2025 | Practical fast static perfect hashing, with a 2.40-bit default configuration and batched query support. | A useful implementation comparator for PHastR. Again, the output is an address rather than arbitrary-key membership proof. |

These numerical results belong to their authors' configurations, not Axiom. PHastR's latest revision differs from its earlier abstract: this note uses v3, not mixed-version speedup figures. No downloaded project was executed or integrated.

## Other promising headlines that do not meet this contract

[ZOR filters, SEA 2026](https://drops.dagstuhl.de/storage/00lipics/lipics-vol371-sea2026/html/LIPIcs.SEA.2026.24/LIPIcs.SEA.2026.24.html) improve compact approximate filters. [ChainedFilter, SIGMOD 2024](https://utns.cs.utexas.edu/assets/papers/chainedfilter-sigmod24.pdf) combines filters and can reduce unnecessary external accesses. [Mozilla Clubcard](https://github.com/mozilla/clubcard) provides exact answers within a supplied finite universe. These do not independently prove that a fresh unrestricted byte string belongs to the parent table. They remain useful for negative filtering, candidate reduction or a domain whose membership is already witnessed.

The [NDSS 2026 authenticated-dictionary survey](https://www.ndss-symposium.org/wp-content/uploads/2026-f1465-paper.pdf) distinguishes a small verifier commitment from server storage and proof-generation work. Cryptographic membership witnesses must be obtained and maintained across changes. They offer computational soundness, not unconditional byte identity; a small digest is not the memory footprint of a complete verifier/prover system. There is no evidence here that this extra machinery beats a local NVMe read for Axiom's workload.

## Why another function family is not the current recommendation

The failed polynomial experiment alone cannot rule out every learned model. There is stronger, directly relevant work: [Agarwala and Even, §3](https://arxiv.org/html/2412.19249v1) proves a space bound for static membership structures that permit false negatives but no false positives. With a nontrivial guaranteed recall and suitable construction-success conditions, space scales with set identity information, rather than only a Bloom-style error parameter. This holds even when construction time and temporary space are unrestricted. It does not rule out structured datasets, skewed query benefits, or carrying additional information with a query.

[Guo and Li, Jan 31, 2026](https://arxiv.org/html/2602.00906v1), and [Xu et al., Oct 12, 2026](https://arxiv.org/html/2610.16233v1), analyze the corresponding memory/error tradeoff for learned membership scores and random facts. Their sparse-random-set limits do not permit nonvanishing recall and vanishing false positives with a uniformly bounded information budget per fact. These are theoretical/preprint results, not database implementations. They explain why increasing training sophistication does not create missing random-key identity information.

The design consequence is constructive: retain or supply an exact identity witness, or perform the exact external verification. The witness may come from work the transaction/application already performed. Merely adding a model, fingerprint, perfect hash or universe identifier does not supply it.

## Proposed Axiom design: preserve resolved parent evidence

### First stage: transaction-local proof reuse

The current partial FK code performs `GetForUpdate` for each changed non-null reference in `src/relational.cpp::CheckParents`, then decodes the parent row or unique-index owner. Native transactions already retain exact encoded keys for conflict ownership in `src/db.cpp::Transaction::Impl::for_update`; native commit calls `HasWritesSinceLocked` under key ownership.

An existence-specific proof can attach to that existing transaction bookkeeping after a successful authoritative check. A repeated FK check of the same exact encoded key at the same fixed snapshot can reuse the proof instead of retrieving and decoding the parent again. This requires no database-sized key cache and no new externally supplied numeric-domain oracle. It works for random strings because equality was established from actual bytes. It is limited to genuinely repeated checks or references derived from reads already performed; first unique cold probes still read storage.

Required invariants: private deletes/puts/merges take precedence; absence cannot be cached as presence; rollback must not retain proof from a discarded private insertion; table/index generation and TTL semantics must remain valid; the parent-delete conflict dependency must still participate in commit validation. A successful existence proof must never erase concurrency protection. Existing commit validation I/O must be counted, not assumed to disappear. This stage is an implementation candidate, not a completed or timed optimization.

### Second stage: explicit parent references across operations

A parent lookup/insertion can produce an engine-owned immutable `ParentRef` associated with a table, stable row identity and validity context. Child construction can consume that reference. The engine verifies current/snapshot validity using compact metadata and retains the required commit dependency; it need not repeatedly establish the same random string's identity from disk.

There are two honest interfaces:

1. Carry proof with an existing immutable key-value object whose bytes were actually validated; any key modification drops the proof. Charge the lifetime of these caller/request-owned bytes. This is not a global filter retaining every original key.
2. Represent the relationship internally by stable row ID/incarnation and obtain the logical key through the relationship when needed. This changes storage/API behavior; read-time decoding and persistent reference bytes are real costs.

A `(fresh_bytes, arbitrary_handle)` pair is not a valid substitute: matching a short hash is insufficient to establish their identity. Untrusted serialized handles require explicit authentication or authoritative resolution; cryptographic authentication changes the error model. An engine-owned in-process reference must have trusted construction and lifetime rules.

The architectural precedent is [GRainDB, PVLDB 2022](https://www.vldb.org/pvldb/vol15/p1011-jin.pdf), which materializes parent RIDs for predefined joins and reports 8 bytes per RID. Its update discussion explicitly requires resolving the parent on child insertion and preserving materialized identities. This is older precedent, not a claimed new FK benchmark. The bleeding-edge dictionary/routing components above can support compact directories; they do not provide the provenance themselves.

### Deletion, reuse and memory accounting

A live bitmap alone is 0.125 bytes per allocated identity slot. That is not the complete metadata cost or necessarily bytes per live row under churn. Reused slots require protection against a stale reference accepting a different row. Dense 32-/64-bit per-slot generations add 4/8 bytes per allocated slot. A generation shared by a block can be smaller but invalidates other handles conservatively on reuse, increasing fallback rates. Non-reused logical IDs avoid that particular ambiguity, but historical ID growth, sparse directories and reclamation must be charged. No small complete bytes-per-row claim is established yet.

Snapshot visibility, parent-delete/child-insert serialization, table/index replacement, rollback and restart reconstruction are separate correctness obligations. Do not publish a live proof before durable/native publication permits it; invalidate or reject stale proofs before deletion can race a child commit. Recovery can initially discard ephemeral proofs and use exact lookup while rebuilding. [Neo4j's documented ID-reuse cautions](https://neo4j.com/docs/cypher-manual/5/functions/scalar/) illustrate why a row number by itself is insufficient.

### First-resolution path

Keep the current TRLMap as baseline. It already routes supplied full keys to candidate runs and then pages. PHastR/Sphinx should be considered only where measurement identifies extra candidate I/O or routing memory that they could reduce. No native routing/FPR/memory/storage setting is changed by this research. Batched independent checks can share work, but neither parallel I/O nor a compact router proves fewer than one disk read for unrelated keys on distinct cold pages.

A contemporary warning is PostgreSQL's [March 31, 2026 direct-index FK fast path](https://www.postgresql.org/message-id/E1w7R6y-002Fk8-1I@gemulon.postgresql.org), whose reported 1.8x improvement uses cached integer keys, and the [October 3 removal of FK batching](https://www.postgresql.org/message-id/E1xCplP-0000000066B-2POy@gemulon.postgresql.org), because delaying checks could change results when row triggers modified the parent. Efficient FK execution is a real opportunity; those reported gains are not evidence of arbitrary cold-read elimination.

## Decision and acceptance criteria

The recommended next implementation target is transaction-local existence-proof reuse, followed by explicitly propagated parent references only where the workload can actually supply them. Do not substitute PHastR/STEM² for positive verification or run another learned recognizer solely on easy structured keys.

A decisive test must include uniformly random 16-/64-/256-/4096-byte keys, truly random new-key insertion order, deletes/reinsertions, missing keys, stale/mismatched handles, savepoint rollback, concurrency and recovery. Separate: (a) fresh bare keys, (b) repeated references within a transaction, (c) references from already required reads/inserts, and (d) optionally persisted resolved relationships. Charge every first resolution and handle issuance; never hand the accelerator fixture-oracle identities. Compare total elapsed time, actual physical I/O, CPU, resident/transient memory and mutation maintenance against the same native baseline. Credit zero repeated parent reads only if commit validation also avoids them or explicitly account for the remaining commit work.

No speedup or general random-string accelerator is established by this research alone. The narrow structured-key result is no longer evidence of satisfying the random-key objective. No benchmark was launched, no native implementation or configuration was modified, and no commit/push was performed during this research turn.
