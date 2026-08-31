#pragma once
#include <atomic>
#include <cstdint>
#include <cstring>
#include <sys/mman.h>

#include "vma_name.h"

// ─── Per-Thread Pin Hash Table ────────────────────────────────────────
//
// Open-addressing hash table: handle_id → thread-local pin count.
// Only the owning thread writes. The relocator reads (after membarrier
// or fence-based ordering). Linear probing, power-of-2 capacity.
// Initial: 512 entries (4KB page). Resizable by doubling.

struct PinEntry {
    std::uint32_t handle_id;  // 0 = empty sentinel
    std::uint32_t count;
};

class PinTable {
public:
    static constexpr std::uint32_t EMPTY = 0;  // handle IDs start at 1

    static PinTable* create(int shift) {
        std::uint32_t cap = 1u << shift;
        std::size_t bytes = sizeof(PinTable) + cap * sizeof(PinEntry);
        void* mem = ::mmap(nullptr, bytes, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (mem == MAP_FAILED) __builtin_trap();
        NameAnonymousVma(mem, bytes, "rinne-pin-table");
        auto* t = static_cast<PinTable*>(mem);
        t->capacity_ = cap;
        t->mask_ = cap - 1;
        t->used_ = 0;
        t->shift_ = shift;
        t->mmap_size_ = bytes;
        std::memset(t->entries_, 0, cap * sizeof(PinEntry));
        mapped_tables_.fetch_add(1, std::memory_order_relaxed);
        mapped_bytes_.fetch_add(PageRound(bytes), std::memory_order_relaxed);
        return t;
    }

    static void destroy(PinTable* t) {
        if (t) {
            mapped_tables_.fetch_sub(1, std::memory_order_relaxed);
            mapped_bytes_.fetch_sub(PageRound(t->mmap_size_),
                                    std::memory_order_relaxed);
            ::munmap(t, t->mmap_size_);
        }
    }

    static std::uint64_t mapped_tables() {
        return mapped_tables_.load(std::memory_order_relaxed);
    }
    static std::uint64_t mapped_bytes() {
        return mapped_bytes_.load(std::memory_order_relaxed);
    }

    // Returns pointer to entry if found (count > 0), else nullptr.
    PinEntry* find(std::uint32_t id) const {
        std::uint32_t idx = id & mask_;
        for (std::uint32_t i = 0; i < capacity_; i++) {
            std::uint32_t pos = (idx + i) & mask_;
            if (entries_[pos].handle_id == id && entries_[pos].count > 0)
                return const_cast<PinEntry*>(&entries_[pos]);
            if (entries_[pos].handle_id == EMPTY)
                return nullptr;
        }
        return nullptr;
    }

    // Pin handle. Returns true if this is a NEW entry (first pin for this id).
    bool pin(std::uint32_t id) {
        std::uint32_t idx = id & mask_;
        for (std::uint32_t i = 0; i < capacity_; i++) {
            std::uint32_t pos = (idx + i) & mask_;
            if (entries_[pos].handle_id == id && entries_[pos].count > 0) {
                entries_[pos].count++;
                return false;
            }
            if (entries_[pos].handle_id == EMPTY) {
                entries_[pos].handle_id = id;
                entries_[pos].count = 1;
                used_++;
                return true;
            }
        }
        __builtin_trap();  // table full -- should never happen after resize check
    }

    // Unpin handle. Returns true if count reached zero (last local unpin).
    bool unpin(std::uint32_t id) {
        std::uint32_t idx = id & mask_;
        for (std::uint32_t i = 0; i < capacity_; i++) {
            std::uint32_t pos = (idx + i) & mask_;
            if (entries_[pos].handle_id == id && entries_[pos].count > 0) {
                if (--entries_[pos].count == 0) {
                    used_--;
                    backward_shift_delete(pos);
                    return true;
                }
                return false;
            }
            if (entries_[pos].handle_id == EMPTY)
                return false;
        }
        return false;
    }

    bool needs_resize() const { return used_ * 4 >= capacity_ * 3; }
    int shift() const { return shift_; }
    std::uint32_t used() const { return used_; }
    std::uint32_t capacity() const { return capacity_; }

    // Rehash all entries into a new larger table.
    PinTable* grow() {
        PinTable* bigger = PinTable::create(shift_ + 1);
        for (std::uint32_t i = 0; i < capacity_; i++) {
            if (entries_[i].handle_id != EMPTY && entries_[i].count > 0) {
                bigger->insert_during_rehash(entries_[i].handle_id, entries_[i].count);
            }
        }
        return bigger;
    }

private:
    static std::size_t PageRound(std::size_t bytes) {
        constexpr std::size_t page = 4096;
        return (bytes + page - 1) & ~(page - 1);
    }

    inline static std::atomic<std::uint64_t> mapped_tables_{0};
    inline static std::atomic<std::uint64_t> mapped_bytes_{0};

    void insert_during_rehash(std::uint32_t id, std::uint32_t count) {
        std::uint32_t idx = id & mask_;
        for (std::uint32_t i = 0; i < capacity_; i++) {
            std::uint32_t pos = (idx + i) & mask_;
            if (entries_[pos].handle_id == EMPTY) {
                entries_[pos].handle_id = id;
                entries_[pos].count = count;
                used_++;
                return;
            }
        }
        __builtin_trap();
    }

    void backward_shift_delete(std::uint32_t pos) {
        entries_[pos] = {EMPTY, 0};
        for (;;) {
            std::uint32_t next = (pos + 1) & mask_;
            if (entries_[next].handle_id == EMPTY)
                break;
            std::uint32_t ideal = entries_[next].handle_id & mask_;
            bool should_move;
            if (next > pos)
                should_move = (ideal <= pos || ideal > next);
            else
                should_move = (ideal <= pos && ideal > next);
            if (!should_move) break;
            entries_[pos] = entries_[next];
            entries_[next] = {EMPTY, 0};
            pos = next;
        }
    }

    std::uint32_t capacity_;
    std::uint32_t mask_;
    std::uint32_t used_;
    int shift_;
    std::size_t mmap_size_;
    PinEntry entries_[];  // flexible array member
};

// ─── Per-Thread Pin State ───────────────────────────────────────────
//
// Owns the PinTable, handles resize with deferred free of old table.
// The registry pointer is updated atomically so the relocator always
// sees a valid table.

class PinState {
public:
    void ensure_init(std::atomic<PinTable*>* registry_slot) {
        if (__builtin_expect(!table_, 0)) {
            table_ = PinTable::create(17);  // 131072 entries, 1MB
            registry_slot_ = registry_slot;
            registry_slot_->store(table_, std::memory_order_release);
        }
    }

    // Pin handle. Returns true if this is a NEW entry (needs fence).
    bool pin(std::uint32_t id) {
        if (__builtin_expect(table_->needs_resize(), 0))
            resize();
        return table_->pin(id);
    }

    // Unpin handle. Returns true if count reached zero.
    bool unpin(std::uint32_t id) {
        return table_->unpin(id);
    }

    PinTable* table() const { return table_; }

private:
    void resize() {
        PinTable* old = table_;
        PinTable* bigger = old->grow();

        // Swap the registry pointer so the relocator sees the new table
        registry_slot_->store(bigger, std::memory_order_release);
        table_ = bigger;

        // Free the previous old table (from the last resize, if any).
        // The current old table is kept alive in case a relocator is mid-scan.
        // It will be freed on the NEXT resize or on thread exit.
        if (prev_table_)
            PinTable::destroy(prev_table_);
        prev_table_ = old;
    }

    PinTable* table_ = nullptr;
    PinTable* prev_table_ = nullptr;
    std::atomic<PinTable*>* registry_slot_ = nullptr;

public:
    ~PinState() {
        if (prev_table_) PinTable::destroy(prev_table_);
        // Don't destroy table_ here: the registry still points to it.
        // It leaks on thread exit. For long-lived threads this is fine.
        // For short-lived threads, a cleanup mechanism could be added.
    }
};

// ─── Global Pin Registry ────────────────────────────────────────────
//
// Growable array of PinTable pointers, one per thread.
// The relocator iterates this to check if a handle is pinned.
// Backed by a large virtual reservation (committed on demand).

class PinRegistry {
public:
    static constexpr std::size_t REGISTRY_VIRT_SIZE = 1ULL << 20;  // 1MB = 128K thread slots
    static constexpr int MAX_THREADS = REGISTRY_VIRT_SIZE / sizeof(std::atomic<PinTable*>);

    PinRegistry() {
        slots_ = static_cast<std::atomic<PinTable*>*>(
            ::mmap(nullptr, REGISTRY_VIRT_SIZE, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0));
        if (slots_ != MAP_FAILED)
            NameAnonymousVma(slots_, REGISTRY_VIRT_SIZE,
                             "rinne-pin-registry");
    }

    ~PinRegistry() {
        if (slots_ && slots_ != MAP_FAILED)
            ::munmap(slots_, REGISTRY_VIRT_SIZE);
    }

    // Register a new thread, returns a slot pointer for the thread to update.
    std::atomic<PinTable*>* register_thread() {
        int tid = next_tid_.fetch_add(1, std::memory_order_relaxed);
        return &slots_[tid];
    }

    // Check if handle_id is pinned by any thread.
    bool is_pinned(std::uint32_t handle_id) const {
        int n = next_tid_.load(std::memory_order_acquire);
        for (int t = 0; t < n; t++) {
            PinTable* tbl = slots_[t].load(std::memory_order_acquire);
            if (tbl && tbl->find(handle_id))
                return true;
        }
        return false;
    }

    int thread_count() const {
        return next_tid_.load(std::memory_order_acquire);
    }

private:
    std::atomic<PinTable*>* slots_ = nullptr;
    std::atomic<int> next_tid_{0};
};
