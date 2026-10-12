# M3 batch and write-stall functional qualification

PASS at 2026-10-06T02:08:32Z. Packet:
`/mnt/nvme1/axiom-write-stalls-qual.20261006.hnww138z`.
This qualifies the source preceding range-index integration; it does not
complete M3 or establish performance acceptance.

- 68 selected engine checks passed in legacy mode (316.71 seconds).
- The same 68 checks passed in paced mode (306.84 seconds).
- The unchanged frozen adapters were recompiled against this candidate's
  headers, then linked with the candidate library and verified common objects.
- Native variable-key content, grow/shrink, scans and six reopen epochs passed.
- The existing 10M-load offered-accounting/generator gate passed; offered stream
  hash was `7023220731793515057`. No new control or 5B run was launched.

| Artifact | SHA256 |
|---|---|
| `axiom` | `a51ee76dc039793d8f45cd3e870bd84221ad9c69de6c696756542833c309aeec` |
| `native-axiom` | `cd9b95b83a99c5f18bff59258609125e0c8c64529268274bbddcade2d0ba5e2e` |
| `libaxiom_core.a` | `b5951a8409ab5ef704a9cc98c10d3bfe5fae641535bd1da72d924bdbe69873b6` |

The packet retains commands, source hashes, tracked changes, new source files,
binary hashes, database paths and all gate logs. Its finalized artifact manifest
excludes mutable status/driver output. The initial manifest, made before those
two files finished updating, is retained as `pre-finalization-artifacts.sha256`.

Functionality includes typed point reads and Delete reclamation, atomic Put/Delete
batches, no_slowdown point/batch admission, observable pressure, bounded deferred
empty-owner reclamation and clean reopen. Focused tests intentionally hold
admission resources and require Busy before WAL or record effects, then require
progress using only no_slowdown calls. Ordinary, coalesced and fused modes pass.

Limitations remain explicit: batch WAL framing/replay and sync acknowledgement
are deferred; oversized point records cannot use no_slowdown with the bounded
WAL ring. Range deletion, whole-run range reclamation, snapshots and subsequent
milestones remain open. The batch measurement's 262.820 calls/s and 4.930-second
maximum Write remain unaccepted, and its post-run calibration was invalid.
The prior complete 5B result also has unresolved final-phase performance gates.
