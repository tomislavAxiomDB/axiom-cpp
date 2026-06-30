# Pool Allocator: Goal and Current Progress

## Goal

Build a pooled allocator that:
- uses handle-based indirection (`PoolHandleWord`) instead of exposing raw ownership directly,
- maps allocations to tiered size classes,
- grows slab storage on demand with concurrent allocation support,
- keeps slab table shape changes safe under concurrency,
- supports future head-slab reclaim/deallocation without invalidating correctness.

## Current Design Snapshot

- **Handles**
  - 64-bit packed word: `size_class` (8), `slab_index` (40), `stripe/slot` (16).
  - `size_class == 0` means invalid/unset.

- **Size classes**
  - Tiered class table (`1..255`) from 16 B up to 64512 B.
  - `smallest_class_at_least(bytes)` chooses tight upper bound class.

- **Slab policy**
  - `initSlabPolicy` computes slab geometry per class.
  - Primary policy: use smallest slab bytes in range that is a multiple of `LCM(page_size, block_size)`.
  - Fallback: least-waste page-count scan if no LCM multiple fits within bounds.

- **Slab containers**
  - `slabs`: `deque<unique_ptr<Slab>>` (stable `Slab*` / `data` addresses across deque reshaping).
  - `rev`: flat `deque<Handle>` slot owner map.
  - `locks`: flat `deque<atomic<uint8_t>>` per slot.

- **Concurrency**
  - `bump_mu` protects per-class bump cursor (`next_slab_index`, `next_stripe_offset`).
  - `slab_shape_mu` (`shared_mutex`) protects shape changes (`slabs/rev/locks`, base/max).
  - `slab_shape_writer_waiters` is a writer-intent gate to reduce writer starvation.
  - Handle spinlocks (`handle_spins_`) protect individual handle rows.

## What Is Implemented

## 1) Allocate path (functional first cut)

`Allocate(bytes)` currently:
1. maps `bytes` -> `size_class` (returns `kNull` if not poolable),
2. acquires a handle (`newHandle`) and locks that handle spin,
3. reserves `(slab_index, stripe_offset)` from bump cursor under `bump_mu`,
4. if `stripe_offset == 0`, attempts slab `mmap` with retry/backoff; after repeated failure exits process (`_Exit(87)`),
5. appends new slab and extends `rev/locks` under `slab_shape_mu` unique lock,
6. spins until the reserved slot is satisfiable under shape lock,
7. writes `rev[rev_index] = h`,
8. writes packed handle payload to `handles_[h]`,
9. unlocks handle spin and returns `h`.

## 2) Handle reuse queue

- `free_handles_` FIFO added.
- `newHandle()` reuses from `free_handles_` first; otherwise grows handle arrays.
- `recycleUnusedHandle(h)` resets handle word, pushes to `free_handles_`, unlocks spin.
- Some allocate failure paths already recycle the reserved handle.

## 3) Auxiliary slab-growth helper

- `ensurePooledSlabThrough()` exists and uses shared/unique shape locking with writer-intent gating.
- It is not currently the primary path used by `Allocate` (allocation logic is inlined in `Allocate` at this stage).

## Known Gaps / Risks (Important)

- **Deallocate/Reallocate not implemented**
  - `Deallocate` and `Reallocate` are still stubs.
  - Head-slab reclaim logic is not implemented.

- **LoadRead/LoadWrite/GetBlockSize not implemented**
  - Access APIs are placeholders.

- **`rev` and `locks` are flat per-class deques**
  - Works with current mapping, but future reclaim and lock-free ambitions may be cleaner with per-slab metadata.

- **Failure semantics after bump reservation**
  - Bump reservation happens before final commit; current behavior relies on handling/containment of rare failures.
  - This area should be revisited when hardening correctness around reclaim and all failure modes.

- **`slab_max_index` semantics**
  - Present as publish marker, but slot readiness is currently determined by shape-satisfiable checks in the spin loop.
  - Final invariant/story should be standardized.

## Head Reclaim Invariant (Required)

When reclaiming (pop-front/unmap) the head slab for a size class, all of the following must hold:

1. **No in-flight operation can still target that logical slab id**
   - No allocator thread may still be completing a reservation/commit for that slab.
   - No read/write guard may still hold or derive pointers into that slab.

2. **The slab is logically empty**
   - Every slot in that slab is free according to slot ownership/free-state accounting.

3. **Shape update is serialized under `slab_shape_mu` unique lock**
   - `slabs.pop_front`, corresponding `rev/locks` front removal, and `slab_base_index` increment happen as one shape transaction.

4. **Publication order is preserved**
   - Any metadata used by lock-free waiters/fast paths (for example `slab_max_index`/future publish markers) must be updated with release ordering after shape commit so readers do not observe torn state.

Practical interpretation: reclaim must happen only after a quiescence condition for that slab (refcount/epoch/guard-drain equivalent), not just because deallocation made it empty.

## Near-Term TODOs

1. Finalize `Allocate` invariants and failure policy (document precise guarantees).
2. Implement `GetBlockSize` from packed handle metadata.
3. Implement `LoadRead` / `LoadWrite` using handle word decode + slot lookup.
4. Implement `Deallocate` and free-path wiring into `free_handles_`.
5. Add reclaim policy for front slabs with a robust in-flight safety mechanism.
6. Add focused tests for:
   - concurrent alloc in one size class,
   - slab append races,
   - handle reuse correctness,
   - retry/exit behavior on forced `mmap` failure.

## Current Safety Backlog (Post-RCU Refactor)

- **Per-slot synchronization parity**
  - `rev_slots` ownership writes/reads must use explicit synchronization protocol.
  - Current direction: use `slot_locks` (`atomic<uint8_t>` spinlocks) for operations that mutate/read the matching `rev_slots` entry.

- **`slab_base_index` + RCU protocol integration**
  - Base/max/index-window semantics must be formally tied to RCU-published slab nodes.
  - Reclaim must only advance `slab_base_index` with a matching retire protocol (`call_rcu`/grace period) so logical indices never race stale pointers.

- **Wait-loop robustness**
  - Slot-wait loops need bounded/fail-fast policy for impossible progress states (instead of silent unbounded spin).

- **Failure safety around reservation**
  - Reserve-then-publish paths need explicit policy for bump reservation failures after reservation has advanced.

- **Complete API wiring**
  - `LoadRead`, `LoadWrite`, `GetBlockSize`, `Deallocate`, and `Reallocate` remain required for end-to-end safety.

