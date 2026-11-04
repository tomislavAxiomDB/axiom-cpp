#pragma once
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <new>
#include <sys/mman.h>
#include <thread>
#include <vector>

#include "vma_name.h"
#include <sched.h>

// One spin-wait step. Release builds: the bare pause instruction, unchanged.
// ThreadSanitizer builds also yield: under TSan every atomic access in a spin
// loop takes a lock on TSan's record for that address, and enough spinners
// starve the one thread that must store to it (2026-11-04: all 32
// rinne_donor_convoy threads waited minutes on one installing slab while its
// publishing store sat inside TSan's mutex). Not reachable without TSan.
inline void rinne_spin_pause() {
    __builtin_ia32_pause();
#if defined(__SANITIZE_THREAD__)
    sched_yield();
#endif
}

// ─── HandleTable (Slot Map) ─────────────────────────────────────────
//
// Flat indexed array: handle = index, each entry = {packed, addr_rc}.
// packed: Rinne metadata (size_class, slab, stripe) + control bits.
// addr_rc: [63:48] refcount (16 bits), [47:0] address.
//
// Bit 63 of packed = LOCK_BIT (exclusive access for compaction/realloc).
// Bit 62 of packed = RESIZE_BIT (decommit drainer hold).
//
// Pin protocol (Dekker): pinner writes addr_rc (fetch_add) then reads
// packed (LOCK_BIT check). Compactor writes packed (LOCK_BIT) then reads
// addr_rc (rc check). Both use full-barrier RMWs, so they can't miss
// each other's writes.
//
// Every operation is O(1) with a single indexed load or store.
// Memory: 24 bytes per handle, MAP_NORESERVE.

static constexpr std::uint64_t ADDR_MASK = (1ULL << 48) - 1;
static constexpr std::uint64_t RC_ONE    = 1ULL << 48;
static constexpr int RC_SHIFT = 48;

inline std::uint32_t rinne_thread_id() {
    static std::atomic<std::uint32_t> next_tid{1};
    thread_local std::uint32_t tid = next_tid.fetch_add(1, std::memory_order_relaxed);
    return tid;
}

struct HandleEntry {
    std::atomic<std::uint64_t> packed;
    std::atomic<std::uint64_t> addr_rc;   // [63:48] refcount, [47:0] address
    std::atomic<std::uint64_t> local_pins; // biased pin count, same cache line
};

class HandleTable {
public:
    static constexpr std::uint64_t LOCK_BIT   = 1ULL << 63;
    static constexpr std::uint64_t RESIZE_BIT = 1ULL << 62;
    static constexpr std::uint64_t EMPTY      = 0;
    // Public Rinne handles encode this id in 31 bits.  Crossing the limit
    // would alias an older handle in hid(), so fail allocation instead.
    static constexpr std::uint64_t MAX_HANDLE_ID = 0x7FFFFFFFULL;

    static constexpr std::size_t ARENA_SIZE =
        (MAX_HANDLE_ID + 1) * sizeof(HandleEntry);  // 48 GiB virtual

    HandleTable() {
        arena_ = static_cast<HandleEntry*>(
            ::mmap(nullptr, ARENA_SIZE, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
        if (arena_ != MAP_FAILED)
            NameAnonymousVma(arena_, ARENA_SIZE, "rinne-handle-table");
        next_handle_.store(1, std::memory_order_relaxed);
    }

    ~HandleTable() {
        if (arena_ && arena_ != MAP_FAILED)
            ::munmap(arena_, ARENA_SIZE);
    }

    HandleTable(const HandleTable&) = delete;
    HandleTable& operator=(const HandleTable&) = delete;

    // ── insert (no lock) ───────────────────────────────────────────
    // A new owner learns this index only through the rev entry published
    // with a release store. A recycled index can still be read concurrently:
    // the ghost-slab drain (and a donor scan) reads pins and packed of the
    // handle id stored in an older reverse entry, with atomic loads. Each
    // store below is one aligned 8-byte mov, which those loads see whole.
    // ThreadSanitizer builds use relaxed atomic stores so TSan checks them as
    // atomics. Release builds keep plain stores: as relaxed atomics the
    // compiler scheduled the surrounding code differently in six
    // Allocate/Reallocate functions (2026-11-04 object comparison).
    std::uint64_t insert(std::uint64_t value, std::uint8_t* addr = nullptr) {
        std::uint64_t idx = alloc_index();
#if defined(__SANITIZE_THREAD__)
        arena_[idx].addr_rc.store(reinterpret_cast<std::uint64_t>(addr) & ADDR_MASK,
                                  std::memory_order_relaxed);
        arena_[idx].local_pins.store(static_cast<std::uint64_t>(rinne_thread_id()) << 32,
                                     std::memory_order_relaxed);
        arena_[idx].packed.store(value, std::memory_order_relaxed);
#else
        *reinterpret_cast<std::uint64_t*>(&arena_[idx].addr_rc) =
            reinterpret_cast<std::uint64_t>(addr) & ADDR_MASK;
        *reinterpret_cast<std::uint64_t*>(&arena_[idx].local_pins) =
            static_cast<std::uint64_t>(rinne_thread_id()) << 32;
        *reinterpret_cast<std::uint64_t*>(&arena_[idx].packed) = value;
#endif
        return idx;
    }

    // ── insert_locked ───────────────────────────────────────────────
    std::uint64_t insert_locked(std::uint64_t value, std::uint8_t* addr = nullptr) {
        std::uint64_t idx = alloc_index();
        arena_[idx].addr_rc.store(reinterpret_cast<std::uint64_t>(addr) & ADDR_MASK,
                                  std::memory_order_relaxed);
        arena_[idx].local_pins.store(static_cast<std::uint64_t>(rinne_thread_id()) << 32,
                                     std::memory_order_relaxed);
        arena_[idx].packed.store(value | LOCK_BIT, std::memory_order_release);
        return idx;
    }

    // ── unlock_handle ───────────────────────────────────────────────
    void unlock_handle(std::uint64_t key, std::uint64_t value) {
        arena_[key].packed.store(value, std::memory_order_release);
    }

    // ── lookup_and_lock ─────────────────────────────────────────────
    bool lookup_and_lock(std::uint64_t key, std::uint64_t* value) {
#ifdef SINGLETHREAD
        std::uint64_t cur = arena_[key].packed.load(std::memory_order_relaxed);
        if (cur == EMPTY) return false;
        arena_[key].packed.store(cur | LOCK_BIT, std::memory_order_relaxed);
        *value = cur & ~LOCK_BIT;
        return true;
#else
        for (;;) {
            std::uint64_t cur = arena_[key].packed.load(std::memory_order_acquire);
            if (cur == EMPTY) return false;
            if (cur & LOCK_BIT) { rinne_spin_pause(); continue; }
            if (arena_[key].packed.compare_exchange_weak(cur, cur | LOCK_BIT,
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                *value = cur & ~RESIZE_BIT;
                return true;
            }
        }
#endif
    }

    bool lookup_and_lock(std::uint64_t key, std::uint64_t* value, std::uint64_t /*h*/) {
        return lookup_and_lock(key, value);
    }

    // ── try_lock ────────────────────────────────────────────────────
    bool try_lock(std::uint64_t key) {
#ifdef SINGLETHREAD
        std::uint64_t cur = arena_[key].packed.load(std::memory_order_relaxed);
        if (cur == EMPTY) return false;
        arena_[key].packed.store(cur | LOCK_BIT, std::memory_order_relaxed);
        return true;
#else
        std::uint64_t cur = arena_[key].packed.load(std::memory_order_acquire);
        if (cur == EMPTY || (cur & LOCK_BIT)) return false;
        return arena_[key].packed.compare_exchange_strong(cur, cur | LOCK_BIT,
            std::memory_order_acq_rel, std::memory_order_acquire);
#endif
    }

    bool try_lock(std::uint64_t key, std::uint64_t /*h*/) {
        return try_lock(key);
    }

    // ── is_locked ───────────────────────────────────────────────────
    bool is_locked(std::uint64_t key) const {
        return arena_[key].packed.load(std::memory_order_acquire) & LOCK_BIT;
    }

    // ── read_packed ─────────────────────────────────────────────────
    std::uint64_t read_packed(std::uint64_t key) const {
        return arena_[key].packed.load(std::memory_order_acquire);
    }

    // ── read_locked ─────────────────────────────────────────────────
    std::uint64_t read_locked(std::uint64_t key) const {
        return arena_[key].packed.load(std::memory_order_acquire) & ~LOCK_BIT;
    }

    // ── update_and_unlock ───────────────────────────────────────────
    // The address swap MUST be a CAS loop: rc_acquire/rc_release from the
    // atomic pin fallback mutate the same word concurrently (a pinner that
    // will recheck LOCK and back off still transiently bumps rc). A plain
    // load/store pair here loses those RMWs — a wiped increment lets the
    // block be relocated or gap-filled under a reader/writer that believes
    // it holds a pin (route corruption); a wiped decrement underflows rc
    // to 0xFFFF and the handle reads as pinned forever.
    void update_and_unlock(std::uint64_t key, std::uint64_t value,
                           std::uint8_t* addr) {
        std::uint64_t old_arc = arena_[key].addr_rc.load(std::memory_order_relaxed);
        while (!arena_[key].addr_rc.compare_exchange_weak(
                   old_arc,
                   (old_arc & ~ADDR_MASK) |
                       (reinterpret_cast<std::uint64_t>(addr) & ADDR_MASK),
                   std::memory_order_release, std::memory_order_relaxed)) {
        }
        arena_[key].packed.store(value, std::memory_order_release);
    }

    void update_and_unlock(std::uint64_t key, std::uint64_t value) {
        arena_[key].packed.store(value, std::memory_order_release);
    }

    void update_and_unlock(std::uint64_t key, std::uint64_t value, std::uint64_t /*h*/) {
        update_and_unlock(key, value);
    }

    // ── remove_locked ───────────────────────────────────────────────
    void remove_locked(std::uint64_t key) {
        arena_[key].addr_rc.store(0, std::memory_order_relaxed);
        arena_[key].packed.store(EMPTY, std::memory_order_release);
        free_index(key);
    }

    void remove_locked(std::uint64_t key, std::uint64_t /*h*/) {
        remove_locked(key);
    }

    // ── lookup_and_remove ──────────────────────────────────────────
    bool lookup_and_remove(std::uint64_t key, std::uint64_t* value) {
#ifdef SINGLETHREAD
        std::uint64_t cur = arena_[key].packed.load(std::memory_order_relaxed);
        if (cur == EMPTY) return false;
        arena_[key].addr_rc.store(0, std::memory_order_relaxed);
        arena_[key].packed.store(EMPTY, std::memory_order_relaxed);
        *value = cur;
        return true;
#else
        for (;;) {
            std::uint64_t cur = arena_[key].packed.load(std::memory_order_acquire);
            if (cur == EMPTY) return false;
            if (cur & LOCK_BIT) { rinne_spin_pause(); continue; }
            if (arena_[key].packed.compare_exchange_weak(cur, EMPTY,
                    std::memory_order_acq_rel, std::memory_order_acquire)) {
                arena_[key].addr_rc.store(0, std::memory_order_relaxed);
                *value = cur;
                return true;
            }
        }
#endif
    }

    bool lookup_and_remove(std::uint64_t key, std::uint64_t* value, std::uint64_t /*h*/) {
        return lookup_and_remove(key, value);
    }

    void recycle_index(std::uint64_t key) { free_index(key); }

    // ── lookup (non-locking) ────────────────────────────────────────
    bool lookup(std::uint64_t key, std::uint64_t* value) const {
#ifdef SINGLETHREAD
        std::uint64_t cur = arena_[key].packed.load(std::memory_order_relaxed);
        if (cur == EMPTY) return false;
        *value = cur & ~LOCK_BIT;
        return true;
#else
        for (;;) {
            std::uint64_t cur = arena_[key].packed.load(std::memory_order_acquire);
            if (cur == EMPTY) return false;
            if (cur & LOCK_BIT) {
                rinne_spin_pause();
                continue;
            }
            *value = cur;
            return true;
        }
#endif
    }

    // ── try_load (non-locking, non-spinning) ────────────────────────
    bool try_load(std::uint64_t key, std::uint64_t* value) const {
        std::uint64_t cur = arena_[key].packed.load(std::memory_order_acquire);
        if (cur == EMPTY || (cur & LOCK_BIT)) return false;
        *value = cur;
        return true;
    }

    bool lookup(std::uint64_t key, std::uint64_t* value, std::uint64_t /*h*/) const {
        return lookup(key, value);
    }

    // ── try_set_resize_bit ────────────────────────────────────────────
    bool try_set_resize_bit(std::uint64_t key) {
        std::uint64_t cur = arena_[key].packed.load(std::memory_order_acquire);
        if (cur == EMPTY || (cur & (LOCK_BIT | RESIZE_BIT))) return false;
        return arena_[key].packed.compare_exchange_strong(cur, cur | RESIZE_BIT,
            std::memory_order_acq_rel, std::memory_order_acquire);
    }

    // ── clear_resize_bit ───────────────────────────────────────────────
    void clear_resize_bit(std::uint64_t key) {
        arena_[key].packed.fetch_and(~RESIZE_BIT, std::memory_order_release);
    }

    // ── atomic_unlock ─────────────────────────────────────────────────
    void atomic_unlock(std::uint64_t key) {
        arena_[key].packed.fetch_and(~LOCK_BIT, std::memory_order_release);
    }

    // ── has_resize_bit ─────────────────────────────────────────────────
    bool has_resize_bit(std::uint64_t key) const {
        return arena_[key].packed.load(std::memory_order_acquire) & RESIZE_BIT;
    }

    // ── read_resize_locked ─────────────────────────────────────────────
    std::uint64_t read_resize_locked(std::uint64_t key) const {
        return arena_[key].packed.load(std::memory_order_acquire) & ~RESIZE_BIT;
    }

    // ── address access ─────────────────────────────────────────────────
    std::uint64_t read_addr_rc(std::uint64_t key) const {
        return arena_[key].addr_rc.load(std::memory_order_acquire);
    }

    std::uint8_t* read_address(std::uint64_t key) const {
        return reinterpret_cast<std::uint8_t*>(read_addr_rc(key) & ADDR_MASK);
    }

    // CAS for the same reason as update_and_unlock: concurrent transient
    // rc RMWs must not be wiped by a plain read-modify-write of the word.
    void set_address(std::uint64_t key, std::uint8_t* addr) {
        std::uint64_t old = arena_[key].addr_rc.load(std::memory_order_relaxed);
        while (!arena_[key].addr_rc.compare_exchange_weak(
                   old,
                   (old & ~ADDR_MASK) |
                       (reinterpret_cast<std::uint64_t>(addr) & ADDR_MASK),
                   std::memory_order_release, std::memory_order_relaxed)) {
        }
    }

    // ── refcount (top 16 bits of addr_rc) ────────────────────────────
    std::uint8_t* rc_acquire(std::uint64_t key) {
        std::uint64_t old = arena_[key].addr_rc.fetch_add(RC_ONE, std::memory_order_acq_rel);
        return reinterpret_cast<std::uint8_t*>(old & ADDR_MASK);
    }

    bool rc_release(std::uint64_t key) {
        std::uint64_t old = arena_[key].addr_rc.fetch_sub(RC_ONE, std::memory_order_acq_rel);
        return (old >> RC_SHIFT) == 1;
    }

    uint16_t rc_read(std::uint64_t key) const {
        return arena_[key].addr_rc.load(std::memory_order_acquire) >> RC_SHIFT;
    }

    // ── hash_key (identity for slot map) ────────────────────────────
    static std::uint64_t hash_key(std::uint64_t key) { return key; }

    // ── prefetch ────────────────────────────────────────────────────
    void prefetch_for_key(std::uint64_t key) const {
        __builtin_prefetch(&arena_[key], 1, 3);
    }
    void prefetch_for_key(std::uint64_t, std::uint64_t) const {}

    // ── flush_sync (no-op) ──────────────────────────────────────────
    void flush_sync() {}

    // ── arena access (for inline IR fast path) ────────────────────
    HandleEntry* get_arena() const { return arena_; }

private:
    static constexpr std::uint64_t BATCH = 64;
    // Handle retirement and replacement are intentionally allowed to happen
    // on different workers. Keeping every retired id in the retiring thread's
    // private vector stranded millions of reusable entries in long-lived
    // compaction threads: a 2B run touched 13.44M HandleEntry cells despite a
    // 2.97M peak-live population. Retain a small hot cache per thread, but
    // exchange ids through the table-wide pool in batches so the global high
    // water follows concurrent live handles rather than thread affinity.
    static constexpr std::size_t LOCAL_RECYCLE_KEEP = BATCH;
    static constexpr std::size_t LOCAL_RECYCLE_SPILL = 4 * BATCH;

    struct ThreadLocal {
        std::vector<std::uint32_t> free_list;
        std::uint64_t batch_base = 0;
        std::uint64_t batch_end  = 0;
        HandleTable*  owner      = nullptr;

        void bind(HandleTable* ht) {
            if (owner != ht) {
                free_list.clear();
                batch_base = 0;
                batch_end  = 0;
                owner = ht;
            }
        }
    };

    static ThreadLocal& tl() {
        thread_local ThreadLocal t;
        return t;
    }

    std::uint64_t alloc_index() {
        ThreadLocal& t = tl();
        t.bind(this);
        std::uint64_t idx = 0;
        if (t.free_list.empty()) refill_recycled(t);
        if (!t.free_list.empty()) {
            idx = t.free_list.back();
            t.free_list.pop_back();
            recycled_allocations_.fetch_add(1, std::memory_order_relaxed);
        } else {
            if (t.batch_base == t.batch_end) {
                t.batch_base = next_handle_.fetch_add(BATCH, std::memory_order_relaxed);
                t.batch_end  = t.batch_base + BATCH;
            }
            idx = t.batch_base++;
            if (idx > MAX_HANDLE_ID) throw std::bad_alloc();
            fresh_allocations_.fetch_add(1, std::memory_order_relaxed);
            std::uint64_t old_max = max_issued_handle_.load(std::memory_order_relaxed);
            while (old_max < idx &&
                   !max_issued_handle_.compare_exchange_weak(
                       old_max, idx, std::memory_order_relaxed,
                       std::memory_order_relaxed)) {
            }
        }
        const std::uint64_t live =
            live_handles_.fetch_add(1, std::memory_order_relaxed) + 1;
        std::uint64_t old_peak = peak_live_handles_.load(std::memory_order_relaxed);
        while (old_peak < live &&
               !peak_live_handles_.compare_exchange_weak(
                   old_peak, live, std::memory_order_relaxed,
                   std::memory_order_relaxed)) {
        }
        return idx;
    }

    void free_index(std::uint64_t idx) {
        live_handles_.fetch_sub(1, std::memory_order_relaxed);
        retired_handles_.fetch_add(1, std::memory_order_relaxed);
#ifdef RINNE_NO_HRECYCLE
        (void)idx; return;  // diagnostic: handle indices are never reused
#endif
        ThreadLocal& t = tl();
        t.bind(this);
        t.free_list.push_back(static_cast<std::uint32_t>(idx));
        if (t.free_list.size() >= LOCAL_RECYCLE_SPILL)
            spill_recycled(t);
    }

    void refill_recycled(ThreadLocal& t) {
#ifdef RINNE_NO_HRECYCLE
        (void)t;
#else
        std::lock_guard<std::mutex> lock(recycled_mutex_);
        const std::size_t take =
            std::min<std::size_t>(BATCH, recycled_indices_.size());
        if (take == 0) return;
        const auto begin = recycled_indices_.end() -
                           static_cast<std::ptrdiff_t>(take);
        t.free_list.insert(t.free_list.end(), begin,
                           recycled_indices_.end());
        recycled_indices_.resize(recycled_indices_.size() - take);
#endif
    }

    void spill_recycled(ThreadLocal& t) {
#ifndef RINNE_NO_HRECYCLE
        if (t.free_list.size() <= LOCAL_RECYCLE_KEEP) return;
        const auto begin = t.free_list.begin() +
                           static_cast<std::ptrdiff_t>(LOCAL_RECYCLE_KEEP);
        std::lock_guard<std::mutex> lock(recycled_mutex_);
        recycled_indices_.insert(recycled_indices_.end(), begin,
                                 t.free_list.end());
        t.free_list.resize(LOCAL_RECYCLE_KEEP);
#else
        (void)t;
#endif
    }

    HandleEntry*               arena_ = nullptr;
    std::mutex                 recycled_mutex_;
    std::vector<std::uint32_t> recycled_indices_;
    std::atomic<std::uint64_t> next_handle_{1};
    std::atomic<std::uint64_t> max_issued_handle_{0};
    std::atomic<std::uint64_t> live_handles_{0};
    std::atomic<std::uint64_t> peak_live_handles_{0};
    std::atomic<std::uint64_t> fresh_allocations_{0};
    std::atomic<std::uint64_t> recycled_allocations_{0};
    std::atomic<std::uint64_t> retired_handles_{0};
public:
    // High-water handle id: commit-on-touch arena footprint upper bound
    // (recycled ids stay under it). Diagnostic only.
    std::uint64_t high_water() const {
        return next_handle_.load(std::memory_order_relaxed);
    }
    std::uint64_t max_issued_handle() const {
        return max_issued_handle_.load(std::memory_order_relaxed);
    }
    std::uint64_t live_handles() const {
        return live_handles_.load(std::memory_order_relaxed);
    }
    std::uint64_t peak_live_handles() const {
        return peak_live_handles_.load(std::memory_order_relaxed);
    }
    std::uint64_t fresh_allocations() const {
        return fresh_allocations_.load(std::memory_order_relaxed);
    }
    std::uint64_t recycled_allocations() const {
        return recycled_allocations_.load(std::memory_order_relaxed);
    }
    std::uint64_t retired_handles() const {
        return retired_handles_.load(std::memory_order_relaxed);
    }
private:
};
