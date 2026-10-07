# Reference key encodings

Status: V1 implementation and tests passed in gate121 on 2026-10-06. This
provides the table/index and graph layouts required by M8. It does not change
the current snapshot workload or establish relational/graph performance.

`axiom::encoding::Tuple` encodes unsigned integers, signed integers and binary
strings in a form ordered by unsigned byte comparison. Type tags order unsigned
fields before signed fields before byte strings; schemas use a consistent type
at each position. Integer fields use eight big-endian bytes; signed values flip
the sign bit. Byte strings escape a zero byte as `00 ff` and end with `00 00`.
A zero type tag terminates the tuple, so tuple boundaries remain unambiguous
when composing index fields and primary keys. Strings have binary ordering;
locale, Unicode collation, nulls and floating-point ordering are not implicit.

`DecodeTuple` requires exactly one complete tuple and leaves its output unchanged
on errors. `Tuple::prefix()` omits the tuple terminator to match leading fields.
`PrefixSuccessor` produces an exclusive scan limit, or no limit for the empty
prefix and prefixes containing only `ff` bytes.

Table rows use `R | table:u32 | primary-key:tuple`. Secondary index entries use
`I | table:u32 | index:u32 | index-fields:tuple | primary-key:tuple`, preserving
primary-key order among equal index values. Identifiers are big-endian. These
are user keys inside a column family; the engine's family prefix remains separate.

Graph vertex keys use `V | vertex:u64`; directed edges use
`E | vertex:u64 | label:u32 | neighbor:u64`. Adjacency prefixes select all outgoing
edges or one label, ordered by label then neighbor. Applications choose whether
to maintain a reverse adjacency index within the same transaction.

Passing tests compare encoded tuple ordering to an independent typed-vector model,
exercise signed/unsigned boundaries, binary strings and self-referenced inputs,
reject truncation/malformed escapes, and check prefix ranges and namespace/tuple
boundary isolation. Representative workload proof remains unfinished.
